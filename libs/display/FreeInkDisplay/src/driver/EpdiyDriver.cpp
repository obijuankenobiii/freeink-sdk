#include "EpdiyDriver.h"

#include <BoardConfig.h>

#if FREEINK_DRIVER_EPDIY
#include <MetalioPlusEpdBoard.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

// Use the firmware serial logger when available; IDF logs may use another console.
#if __has_include(<Logging.h>)
#include <Logging.h>
#else
#define LOG_INF ESP_LOGI
#define LOG_ERR ESP_LOGE
#endif

#include <cstring>

extern "C" {
#include <epd_display.h>
#include <epd_highlevel.h>
#include <epdiy.h>
#include <output_lcd/lcd_driver.h>
#include <waveforms/my_waveform.h>
}
#endif

namespace freeink {

#if FREEINK_DRIVER_EPDIY
namespace {

constexpr const char* TAG = "epdiy_drv";

EpdiyHighlevelState g_hl;
bool g_started = false;
bool g_resyncPending = false;
bool g_forceAllPixels = false;
// After a manual resync, consume one full GC16 transition on the next page so
// residual ink from the preceding grayscale page cannot survive the turn.
bool g_forceNextFrameFull = false;
// The glass still holds whatever was on it before begin() (the sleep cover, or
// the last frame before a restart), and a differential frame never drives the
// pixels that stay white. So the first frame after begin() drives every pixel
// whatever the wake reason; skipInitialResync() does not cancel it.
bool g_firstFrameAllPixels = false;
// False after a failed draw: the glass then differs from the front buffer, so
// an unchanged next frame must still be drawn.
bool g_glassMatchesFront = false;
// Native text AA leaves intermediate gray ink on the panel.  The framebuffer
// is still valid, but the physical panel needs one clean-from-white handoff
// before the next ordinary page; otherwise gray residue can accumulate while
// the logical baseline incorrectly says the glass is already clean.
bool g_grayOnPanel = false;
// A grayscale base staged by displayGrayscaleBase() and not drawn yet, and the
// refresh mode it asked for.
bool g_basePending = false;
RefreshMode g_baseMode = RefreshMode::Fast;
// Uses the vendor's non-flashing GL16 waveform for the text-AA overlay only.
// Image quality and normal page refreshes remain on their existing paths.
uint8_t g_textAaAnimation = 0;
bool g_textAaWipeReverse = false;
uint8_t g_textAaAnimationSpeed = 1;

// Keep the TPS65185 rails up while the device is awake.  The raw EPDiy panel
// needs its LCD bus parked before the rails are removed; deepSleep() is the
// only normal power-down boundary that performs that sequence.
bool g_powered = false;
esp_timer_handle_t g_powerOffTimer = nullptr;
SemaphoreHandle_t g_powerLock = nullptr;
TaskHandle_t g_asyncTask = nullptr;
SemaphoreHandle_t g_asyncDone = nullptr;
volatile bool g_asyncInFlight = false;
// Keep the rails on only briefly after a frame. This preserves quick adjacent
// updates while preventing a completed HQ waveform from drifting gray while
// VCOM remains powered at idle.
constexpr uint64_t kPowerHoldUs = 1000 * 1000;

void powerOffLocked() {
  if (g_powerOffTimer) esp_timer_stop(g_powerOffTimer);
  if (g_powered) epd_poweroff();
  g_powered = false;
}

void powerOffTimerFired(void*) {
  // A frame in progress holds the lock and re-arms the timer when it ends.
  if (xSemaphoreTake(g_powerLock, 0) != pdTRUE) return;
  powerOffLocked();
  xSemaphoreGive(g_powerLock);
}

// One 1-bpp byte (MSB = leftmost pixel, set = white) as four 4-bpp bytes.
// EPDiy stores the even pixel in the low nibble.
uint32_t g_expand[256];

void buildExpandTable() {
  for (int b = 0; b < 256; ++b) {
    uint32_t out = 0;
    for (int pair = 0; pair < 4; ++pair) {
      const uint8_t even = (b & (0x80 >> (2 * pair))) ? 0x0F : 0x00;
      const uint8_t odd = (b & (0x40 >> (2 * pair))) ? 0xF0 : 0x00;
      out |= static_cast<uint32_t>(even | odd) << (8 * pair);
    }
    g_expand[b] = out;
  }
}

// Returns how many 8-pixel groups differ from the frame EPDiy last drew. The
// front buffer still holds that frame until it is overwritten here.
uint32_t expandFrame(const uint8_t* fb) {
  const PanelGeometry geom = epdiyDriver().geometry();
  auto* front = reinterpret_cast<uint32_t*>(epd_hl_get_framebuffer(&g_hl));
  const uint32_t total = geom.bufferSize;
  uint32_t changed = 0;
  for (uint32_t i = 0; i < total; ++i) {
    const uint32_t next = g_expand[fb[i]];
    changed += front[i] != next;
    front[i] = next;
  }
  return changed;
}

// Overlay image tones on EPDiy's 0 (black) .. 15 (white) scale. The facade
// sends two 1-bpp selector planes (PSRAM, allocated on first use): one plane
// selects dark gray, the other light gray, and both together select black.
// A flatbed scan of a 16-level ramp drawn with MY_WAVEFORM's GC16 put level 3
// at about 22% of the way from black to the paper, 5 at 40%, 7 at 62% and 10 at
// 86%. With 0x5/0xA the light grey nearly matched the paper and text looked
// aliased. 3 and 5 are slightly bold; 4 and 7 would split the range evenly, but
// the difference needs a magnifier.
constexpr uint8_t kGrayDark = 0x3;
constexpr uint8_t kGrayLight = 0x5;
// High-quality image passes use the full image waveform rather than the
// compact anti-aliasing tone pair. Keep this tone farther from the dark gray
// so photographic images retain a visible light-gray level.
constexpr uint8_t kHighQualityGrayLight = 0xA;
uint8_t* g_lsb = nullptr;
uint8_t* g_msb = nullptr;

uint8_t* planeBuffer(GrayPlane plane) {
  uint8_t*& buf = plane == GrayPlane::Lsb ? g_lsb : g_msb;
  if (!buf) {
    buf = static_cast<uint8_t*>(heap_caps_calloc(epdiyDriver().geometry().bufferSize, 1, MALLOC_CAP_SPIRAM));
    if (!buf) LOG_ERR(TAG, "grey plane allocation failed");
  }
  return buf;
}

// Paint the planes' grey pixels over the B/W base the last display() left in
// the front buffer. The facade's framebuffer holds the last plane by now, not
// the page (see LgfxEpdDriver's overlayCanvasGray), so it is not used.
// Returns false when the planes select no pixel.
bool overlayGrayArea(uint16_t x, uint16_t y, uint16_t width, uint16_t height, const uint8_t lightLevel) {
  if (!g_lsb || !g_msb) return false;
  const PanelGeometry geom = epdiyDriver().geometry();
  if (!width || !height || x >= geom.width || y >= geom.height || width > geom.width - x || height > geom.height - y) {
    return false;
  }
  bool any = false;
  uint8_t* front = epd_hl_get_framebuffer(&g_hl);
  const uint16_t firstByte = x / 8;
  const uint16_t lastByte = static_cast<uint16_t>((x + width - 1) / 8);
  const uint8_t firstMask = static_cast<uint8_t>(0xFFu >> (x & 7));
  const uint8_t lastMask = static_cast<uint8_t>(0xFFu << (7 - ((x + width - 1) & 7)));
  for (uint16_t row = y; row < y + height; ++row) {
    const uint32_t rowOffset = static_cast<uint32_t>(row) * geom.widthBytes;
    for (uint16_t byte = firstByte; byte <= lastByte; ++byte) {
      uint8_t mask = 0xFF;
      if (byte == firstByte) mask &= firstMask;
      if (byte == lastByte) mask &= lastMask;
      const uint32_t i = rowOffset + byte;
      const uint8_t l = g_lsb[i] & mask;
      const uint8_t m = g_msb[i] & mask;
    if ((l | m) == 0) continue;
    any = true;
    uint8_t* px = front + i * 4;
    for (uint8_t bit = 0; bit < 8; ++bit) {
      const uint8_t mask = 0x80 >> bit;
      if (((l | m) & mask) == 0) continue;
      const uint8_t level = (m & mask) && (l & mask)
                                ? 0x00
                                : ((m & mask) ? lightLevel : kGrayDark);
      uint8_t& pair = px[bit / 2];
      pair = (bit & 1) ? static_cast<uint8_t>((pair & 0x0F) | (level << 4)) : static_cast<uint8_t>((pair & 0xF0) | level);
    }
  }
  }
  return any;
}

bool overlayGray() {
  const PanelGeometry geom = epdiyDriver().geometry();
  return overlayGrayArea(0, 0, geom.width, geom.height, kGrayLight);
}

// 16-level images use the native EPDiy 4bpp layout with this measured curve;
// an explicit tuned table installed with setGray16Levels() overrides it.
constexpr uint8_t kInkLevel[16] = {15, 14, 13, 12, 10, 9, 8, 7, 6, 5, 4, 3, 2, 2, 1, 0};
bool g_tuned = false;
uint8_t g_tunedPaths[16][3] = {};
// The glass holds ink from an every-pixel pass of the built-in table. It is
// driven deeper than the calibration table's clearing reaches, so the next
// calibrated frame starts from a clear.
bool g_deepInk = false;
// The glass holds a frame of a built-in table (every pixel or changed pixels);
// its ink is deeper than the calibration table's clearing reaches.
bool g_builtinInk = false;
// How a frame reaches the glass.
enum class Draw : uint8_t {
  FastDu,        // differential DU waveform on changed pixels
  Gray8Gl,       // vendor 30-phase non-flashing GL waveform for AA overlays
  TextWipe,      // native gray16 text turn with spatial left/right band reveal
  TextGl16,       // native gray16 text turn without spatial animation
  GrayCleanup,    // clear residual native-AA gray before the next page
  Gc16Reinforced,  // trimmed transitions with gentle black/white same-color reinforcement
  Gc16ReinforcedDiff,  // trimmed GC16 waveform on changed pixels
  Gc16QualityWindow,  // full-quality GC16 waveform restricted to an image window
  Gc16All,      // every pixel, unchanged ones included: each is driven through black and back
  Gc16Half,     // stock Half refresh: full GC16 conditioning, isolated from trimmed paths
  Tuned,        // calibration table: changed pixels cleared to white, then driven to their level
  TunedClean,   // one black/white clear cycle, then every pixel from white with the calibration table
  TunedCleanFromFront,  // one black/white clear cycle, then every pixel from white, except that a pixel
                        // turning white is cleared from its recorded level
};

struct AsyncDrawRequest {
  Draw how;
  uint32_t changedGroups;
};

AsyncDrawRequest g_asyncRequest = {Draw::FastDu, 0};

// Expand the host frame and choose the same waveform that the blocking path
// uses. The expansion happens before displayStart() returns: EPDiy's PSRAM
// front/back buffers then own the frame, so the host can redraw its facade
// framebuffer while the scan is running on the worker task.
bool prepareFrame(const uint8_t* fb, RefreshMode mode, Draw& how, uint32_t& changed) {
  if (!g_started || !fb) return false;
  changed = expandFrame(fb);
  const bool resyncNow = g_forceAllPixels || g_resyncPending;
  // Keep the real old levels for DU as well as GC16. Inverting this history
  // turns unchanged white into a fabricated black->white transition, giving
  // the static page background another 14 white pulses on every fast turn.
  // Gray->white pixels already differ in the retained 4-bpp history.
  if (resyncNow) g_forceAllPixels = false;
  g_basePending = false;  // a plain frame replaces any staged grayscale base

  how = Draw::Gc16All;
  if (mode == RefreshMode::Fast) {
    // Preserve the original fast reader path. HQ/grayscale settling is
    // handled separately below and must not change ordinary page turns.
    how = Draw::FastDu;
  }
  if (g_firstFrameAllPixels || resyncNow || g_forceNextFrameFull) {
    how = Draw::Gc16All;
  } else if (g_grayOnPanel) {
    how = Draw::GrayCleanup;
  } else if (mode == RefreshMode::Half) {
    // Metalio's vendor Half mode is a full GC16 conditioning pass. Do not use
    // the trimmed reader waveform here: its shorter endpoint drive can leave
    // charge that reappears as stale UI after the panel idles.
    how = Draw::Gc16Half;
  } else if (mode == RefreshMode::Fast && changed == 0 && g_glassMatchesFront) {
    return false;  // nothing to drive; skip the TPS65185 power-up
  }
  g_resyncPending = false;
  g_firstFrameAllPixels = false;
  if (!resyncNow) g_forceNextFrameFull = false;
  return true;
}

EpdDrawError updateQualityWindow(const EpdRect& area, int temperature) {
  const EpdRect full = epd_full_screen();
  epd_difference_image_cropped(g_hl.front_fb, g_hl.back_fb, full, g_hl.difference_fb,
                               g_hl.dirty_lines, g_hl.dirty_columns);
  memset(g_hl.dirty_lines, 0, full.height * sizeof(bool));
  memset(g_hl.dirty_columns, 0, full.width / 2);
  for (int y = area.y; y < area.y + area.height; ++y) g_hl.dirty_lines[y] = true;
  for (int x = area.x; x < area.x + area.width; ++x)
    g_hl.dirty_columns[x / 2] |= static_cast<uint8_t>((x & 1) ? 0xF0 : 0x0F);
  // Include GC16's equal-color conditioning inside the image rectangle.
  // The ordinary area API always adds MODE_SKIP_UNCHANGED.
  const EpdDrawError result = epd_draw_base(full, g_hl.difference_fb, full,
      static_cast<EpdDrawMode>(MODE_PACKING_1PPB_DIFFERENCE | MODE_GC16), temperature,
      g_hl.dirty_lines, g_hl.dirty_columns, g_hl.waveform);
  if (result == EPD_DRAW_SUCCESS) {
    const int rowBytes = full.width / 2;
    for (int y = area.y; y < area.y + area.height; ++y) {
      for (int x = area.x; x < area.x + area.width; ++x) {
        const int offset = y * rowBytes + x / 2;
        const uint8_t mask = (x & 1) ? 0xF0 : 0x0F;
        g_hl.back_fb[offset] = static_cast<uint8_t>((g_hl.back_fb[offset] & ~mask) |
                                                  (g_hl.front_fb[offset] & mask));
      }
    }
  }
  return result;
}

// The vendor's animated gray page path packs every old->new pair before the
// spatial wipe.  It must not use the ordinary skipped-difference helper:
// unchanged-looking gray pixels inside dirty bands still need their complete
// pair available to the wipe waveform so stale AA residue is actually driven.
EpdDrawError updateSpatialText(const EpdDrawMode mode, int temperature) {
  const EpdRect full = epd_full_screen();
  const EpdRect diff = epd_difference_image_cropped(
      g_hl.front_fb, g_hl.back_fb, full, g_hl.difference_fb,
      g_hl.dirty_lines, g_hl.dirty_columns);
  if (diff.width == 0 || diff.height == 0) {
    epd_leading_skip_discard();
    return EPD_DRAW_SUCCESS;
  }

  const EpdDrawError result = epd_draw_base(
      full, g_hl.difference_fb, full,
      static_cast<EpdDrawMode>(MODE_PACKING_1PPB_DIFFERENCE | mode),
      temperature, nullptr, nullptr, g_hl.waveform);
  if (result == EPD_DRAW_SUCCESS) {
    memcpy(g_hl.back_fb, g_hl.front_fb,
           static_cast<size_t>(epd_width() / 2) * epd_height());
  }
  return result;
}

void drawFront(Draw how, const uint32_t changedGroups = 0xFFFFFFFFu, const EpdRect* updateArea = nullptr) {
  xSemaphoreTake(g_powerLock, portMAX_DELAY);
  const int64_t startUs = esp_timer_get_time();
  esp_timer_stop(g_powerOffTimer);
  if (!g_powered) {
    epd_poweron();
    g_powered = true;
  }
  const int64_t poweredUs = esp_timer_get_time();
  if (!metalioplus::panelPowerGood()) {
    const int64_t failedUs = esp_timer_get_time();
    LOG_ERR(TAG, "panel power failed; frame not drawn");
    LOG_INF(TAG, "timing mode=%s status=panel-power-failed prep+scan=0ms total=%lldms",
            how == Draw::FastDu ? "DU fast" : "full/GC16",
            static_cast<long long>((failedUs - startUs) / 1000));
    powerOffLocked();
    g_glassMatchesFront = false;
    xSemaphoreGive(g_powerLock);
    return;
  }
  const int temperature = static_cast<int>(epd_ambient_temperature());
  // The trimmed table reinforces same-color endpoints; cleanup keeps the full erase/redraw table.
  const EpdWaveform* fast = my_waveform_fast();
  const EpdWaveform* fastDu = my_waveform_fast_du_clean();
  const EpdWaveform* gray8 = my_waveform_gray8();
  const int wipeProfile = g_textAaAnimationSpeed == 0 ? 0 : (g_textAaAnimationSpeed == 2 ? 3 : 1);
  const EpdWaveform* textWipe = my_waveform_wipe_gl(wipeProfile);
  const EpdWaveform* matrix = my_waveform_matrix();
  const bool useFastDu = (how == Draw::FastDu || how == Draw::GrayCleanup) && fastDu;
  const bool useGray8Gl = how == Draw::Gray8Gl && gray8;
  const bool useTextWipe = how == Draw::TextWipe && textWipe;
  const bool useTextGl16 = how == Draw::TextGl16 && textWipe;
  const bool useTrimmedGc = (how == Draw::Gc16Reinforced || how == Draw::Gc16ReinforcedDiff) && fast;
  const bool useMatrix = matrix && (how == Draw::Gc16All || how == Draw::Gc16QualityWindow || how == Draw::Tuned ||
                                    how == Draw::TunedClean || how == Draw::TunedCleanFromFront);
  const EpdWaveform* waveform = useMatrix ? matrix :
                                 (useFastDu ? fastDu : (useGray8Gl ? gray8 :
                                 (useTextWipe ? textWipe :
                                 (useTextGl16 ? textWipe : (useTrimmedGc ? fast : &MY_WAVEFORM)))));
#ifdef MY_WAVEFORM_HAS_TUNED
  if ((how == Draw::Tuned || how == Draw::TunedClean || how == Draw::TunedCleanFromFront) && my_waveform_tuned())
    waveform = my_waveform_tuned();
#endif
  epd_hl_waveform(&g_hl, waveform);
  const bool completeQuality = how == Draw::Gc16All || how == Draw::Gc16Half || how == Draw::Gc16QualityWindow ||
                               how == Draw::Tuned || how == Draw::TunedClean || how == Draw::TunedCleanFromFront;
  const bool phaseSkipping = epd_get_leading_skip();
  if (completeQuality) epd_set_leading_skip(false);
  const auto run = [&]() -> enum EpdDrawError {
    switch (how) {
      case Draw::Tuned:
        return epd_hl_update_screen_full(&g_hl, MODE_GC16, temperature);
      case Draw::TunedClean: {
        const enum EpdDrawError cleared = epd_clear_once_checked();
        return cleared == EPD_DRAW_SUCCESS ? epd_hl_update_screen_from_white(&g_hl, MODE_GC16, temperature) : cleared;
      }
      case Draw::TunedCleanFromFront: {
        const enum EpdDrawError cleared = epd_clear_once_checked();
        if (cleared != EPD_DRAW_SUCCESS) return cleared;
        // The clear cycle left the glass near white, so a pixel with ink to
        // show is drawn from white; one turning white keeps its recorded level
        // as the start, so old ink gets the table's clearing frames as well.
        const uint8_t* fr = g_hl.front_fb;
        uint8_t* bk = g_hl.back_fb;
        const uint32_t n = static_cast<uint32_t>(epd_width()) * epd_height() / 2;
        for (uint32_t i = 0; i < n; ++i) {
          const uint8_t keepLow = (fr[i] & 0x0F) == 0x0F ? (bk[i] & 0x0F) : 0x0F;
          const uint8_t keepHigh = (fr[i] & 0xF0) == 0xF0 ? (bk[i] & 0xF0) : 0xF0;
          bk[i] = keepHigh | keepLow;
        }
        return epd_hl_update_screen_full(&g_hl, MODE_GC16, temperature);
      }
      case Draw::Gc16Reinforced:
        // Only the trimmed table has gentle diagonals; retain differential fallback on allocation failure.
        if (updateArea) return epd_hl_update_area(&g_hl, MODE_GC16, temperature, *updateArea);
        return fast ? epd_hl_update_screen_full(&g_hl, MODE_GC16, temperature)
                    : epd_hl_update_screen(&g_hl, MODE_GC16, temperature);
      case Draw::Gc16Half:
        // Stock Half is deliberately full GC16: every pixel, including
        // unchanged white/black pixels, receives complete conditioning.
        return epd_hl_update_screen_full(&g_hl, MODE_GC16, temperature);
      case Draw::Gc16ReinforcedDiff:
        return updateArea ? epd_hl_update_area(&g_hl, MODE_GC16, temperature, *updateArea)
                          : epd_hl_update_screen(&g_hl, MODE_GC16, temperature);
      case Draw::Gc16QualityWindow:
        return updateArea ? updateQualityWindow(*updateArea, temperature)
                          : epd_hl_update_screen_full(&g_hl, MODE_GC16, temperature);
      case Draw::FastDu:
        // All rows/columns participate so the closing neutral scan and the
        // table's retained-black reinforcement reach the whole page. Real
        // old/new pairs keep unchanged white neutral throughout the update.
        return epd_hl_update_screen_full(&g_hl, MODE_DU, temperature);
      case Draw::Gray8Gl:
        // The Plus vendor path uses the 30-phase GL table for reader AA. It
        // is differential and does not force the same-color GC16 pulses that
        // made the combined text frame visibly flash.
        // Full-page AA uses the vendor differential GL16 cleanup; windowed
        // image AA keeps its area-limited update below.
        return updateArea ? epd_hl_update_area(&g_hl, static_cast<EpdDrawMode>(MODE_GL16 | MODE_EQUALIZE_BLACK), temperature, *updateArea)
                          : epd_hl_update_screen(&g_hl, static_cast<EpdDrawMode>(MODE_GL16 | MODE_EQUALIZE_BLACK), temperature);
      case Draw::TextWipe: {
        // The panel is rotated in the UI. Its existing orientation 1/2 pair
        // appears top-to-bottom on the reader, so keep that as the first
        // setting. The perpendicular 3/0 pair produces the new left/right
        // reader animation.
        const bool topToBottom = g_textAaAnimation == 1;
        const uint16_t orientation = topToBottom
                                         ? (g_textAaWipeReverse ? 2u : 1u)
                                         : (g_textAaWipeReverse ? 0u : 3u);
        const EpdDrawMode mode = static_cast<EpdDrawMode>(MODE_GL16 | MODE_SPATIAL_WIPE_GL |
                                                          (orientation << 13));
        // The animated vendor path explicitly packs every old/new gray pair;
        // it is not the ordinary skipped differential path.
        return updateSpatialText(mode, temperature);
      }
      case Draw::TextGl16:
        // Non-animated native text uses the exact same cleaned GL16 table as
        // the animated path; only the spatial band scheduling is omitted.
        return epd_hl_update_screen(&g_hl, MODE_GL16, temperature);
      case Draw::GrayCleanup: {
        // Reuse the existing fast-pixel cleanup waveform. GC16 is a
        // black-conditioning waveform and is the source of the visible flash.
        return epd_hl_update_screen_full(&g_hl, MODE_DU, temperature);
      }
      case Draw::Gc16All:
        return epd_hl_update_screen_full(&g_hl, MODE_GC16, temperature);
    }
    return EPD_DRAW_SUCCESS;
  };
  const int64_t waveformStartUs = esp_timer_get_time();
  enum EpdDrawError err = run();
  if (err & EPD_DRAW_EMPTY_LINE_QUEUE) {
    // A line-stream fault aborts the waveform partway, leaving pixels half
    // driven. EPDiy only records a frame as drawn when it succeeds, so running
    // it again drives the same pixels from their recorded level to the target.
    LOG_ERR(TAG, "line stream fault; redrawing frame");
    err = run();
    // Still failing: drive every pixel on the next frame.
    if (err != EPD_DRAW_SUCCESS) g_resyncPending = true;
  }
  if (completeQuality) epd_set_leading_skip(phaseSkipping);
  const int64_t waveformEndUs = esp_timer_get_time();
  // Keep the rails powered between normal frames.  deepSleep() owns the
  // explicit power-down so normal page turns do not pay the TPS65185 startup.
  static const char* const kDrawNames[] = {"DU fast", "GL16 gray8", "spatial wipe", "text GL16", "gray cleanup", "GC16 reinforced", "GC16 reinforced diff",
                                           "GC16 quality window", "GC16 all", "GC16 half",
                                           "tuned", "tuned clean", "tuned clean from front"};
  const int64_t endUs = esp_timer_get_time();
  int phaseAverageUs = 0;
  int phaseMinimumUs = 0;
  int phaseMaximumUs = 0;
  epd_lcd_get_timing(&phaseAverageUs, &phaseMinimumUs, &phaseMaximumUs);
  const int scanUs = epd_lcd_get_scan_time_us();
  const uint32_t totalGroups = epdiyDriver().geometry().bufferSize;
  const char* changedText = changedGroups == 0xFFFFFFFFu ? "unknown" : "measured";
  const char* waveformName = useMatrix ? "experimental matrix" :
                             useFastDu ? "DU" :
                             useGray8Gl ? "gray8 GL16" :
                             useTextWipe ? "spatial wipe GL16" :
                             useTextGl16 ? "gray8 GL16" :
                             how == Draw::TextGl16 ? "full GL16" :
                             useTrimmedGc ? "trimmed GC16" : "full GC16";
  const int waveformPhases = useMatrix ? matrix->mode_data[0]->range_data[0]->phases :
                              useFastDu ? 26 :
                              useGray8Gl ? 30 :
                              useTextWipe ? (textWipe->mode_data[0]->range_data[0]->phases + 9) :
                              useTextGl16 ? textWipe->mode_data[0]->range_data[0]->phases :
                              how == Draw::TextGl16 ? 48 :
                              useTrimmedGc ? 36 : 48;
  INX_SERIAL.printf("[%lu] [METALIO_PLUS][DISPLAY-TIMING] %s frame: %lld ms (power on %lld, waveform %lld) "
                    "waveform=%s skipped=%d+%d result=0x%x\n",
                    millis(), kDrawNames[static_cast<uint8_t>(how)], static_cast<long long>((endUs - startUs) / 1000),
                    static_cast<long long>((poweredUs - startUs) / 1000),
                    static_cast<long long>((waveformEndUs - waveformStartUs) / 1000),
                    waveformName,
                    epd_last_leading_skip(),
                    epd_last_trailing_skip(), static_cast<unsigned>(err));
  INX_SERIAL.printf("[%lu] [METALIO_PLUS][DISPLAY-TIMING] mode=%s window=%d rect=%d,%d %dx%d changed=%u/%u(%s) "
                    "phases=%d cadence=%dus/%d..%dus scan=%dus prep+scan=%lldms total=%lldms\n",
                    millis(), kDrawNames[static_cast<uint8_t>(how)], updateArea ? 1 : 0, updateArea ? updateArea->x : 0,
                    updateArea ? updateArea->y : 0, updateArea ? updateArea->width : 0, updateArea ? updateArea->height : 0,
                    static_cast<unsigned>(changedGroups), static_cast<unsigned>(totalGroups), changedText,
                    waveformPhases, phaseAverageUs, phaseMinimumUs,
                    phaseMaximumUs, scanUs,
                    static_cast<long long>((waveformEndUs - waveformStartUs) / 1000),
                    static_cast<long long>((endUs - startUs) / 1000));
  g_glassMatchesFront = err == EPD_DRAW_SUCCESS;
  if (how == Draw::GrayCleanup && err == EPD_DRAW_SUCCESS) g_grayOnPanel = false;
  if (err == EPD_DRAW_SUCCESS) {
    // A full-screen quality window runs the same complete GC16 conditioning
    // as Gc16All. Count it as finished so deepSleep() does not repeat it.
    const bool fullQualityWindow = how == Draw::Gc16QualityWindow &&
        (!updateArea || (updateArea->x == 0 && updateArea->y == 0 &&
                         updateArea->width == epd_width() && updateArea->height == epd_height()));
    g_deepInk = how == Draw::Gc16All || how == Draw::Gc16Half || fullQualityWindow;
    g_builtinInk = how == Draw::FastDu || how == Draw::Gc16All || how == Draw::Gc16Half || how == Draw::Gc16Reinforced ||
                   how == Draw::Gc16ReinforcedDiff;
  }
  // Sleep owns the explicit power-down boundary; normal book frames keep the
  // pre-commit rail timing.
  // Keep TPS65185/VCOM powered while the device is awake. Dropping the rails
  // after a completed waveform lets older ink charge reappear a few seconds
  // later (the next frame then shows an unnecessary 85 ms power-up). The
  // actual sleep path owns powerOffLocked(), so normal refreshes never enter
  // this delayed shutdown path.
  if (err != EPD_DRAW_SUCCESS) LOG_ERR(TAG, "EPDiy update failed: 0x%x", static_cast<unsigned>(err));
  xSemaphoreGive(g_powerLock);
}

void completeAsyncDraw() {
  if (!g_asyncInFlight || !g_asyncDone) return;
  // Keep the in-flight flag set until the caller consumes this fence. A fast
  // completion must not leave a stale semaphore token for the next frame.
  xSemaphoreTake(g_asyncDone, portMAX_DELAY);
  g_asyncInFlight = false;
}

void asyncDrawTask(void*) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (!g_asyncInFlight) continue;
    const AsyncDrawRequest request = g_asyncRequest;
    drawFront(request.how, request.changedGroups);
    xSemaphoreGive(g_asyncDone);
  }
}

}  // namespace

PanelGeometry EpdiyDriver::geometry() const {
  // Metalio's EPDiy bus is fixed at 1216x684. Keep a valid geometry even if
  // runtime board selection has not populated ACTIVE yet; a zero geometry
  // makes the first Home redraw allocate a zero-sized framebuffer and panic.
  uint16_t w = BoardConfig::ACTIVE.displayWidth;
  uint16_t h = BoardConfig::ACTIVE.displayHeight;
  if (!w || !h) {
    w = 1216;
    h = 684;
  }
  const uint16_t wb = w / 8;
  return {w, h, wb, static_cast<uint32_t>(wb) * h};
}

void EpdiyDriver::begin(EpdBus& bus) {
  (void)bus;
  if (g_started) return;
  g_started = true;
  buildExpandTable();
  g_powerLock = xSemaphoreCreateMutex();
  const esp_timer_create_args_t timerArgs = {.callback = powerOffTimerFired, .name = "epd_power_off"};
  esp_timer_create(&timerArgs, &g_powerOffTimer);
  // EPD_LUT_64K selects the S31 pixel-pair lookup; the 1K lookup underruns the
  // LCD stream on this panel (see libs/display/Epdiy/NOTICE.md).
  epd_init(&metalioplus::epdBoard(), &E0470A14_AF, EPD_LUT_64K);
  epd_set_vcom(metalioplus::DEFAULT_VCOM_MV);
  epd_set_rotation(EPD_ROT_LANDSCAPE);
  my_waveform_init();
  g_hl = epd_hl_init(&MY_WAVEFORM);
  // These staging planes live for the lifetime of the process and can retain
  // the previous grayscale page across a driver reinitialization.  They are
  // only inputs to the next grayscale pass, never a display baseline, so start
  // them empty and keep old AA/image pixels out of the first page.
  const uint32_t grayBytes = geometry().bufferSize;
  if (g_lsb) memset(g_lsb, 0, grayBytes);
  if (g_msb) memset(g_msb, 0, grayBytes);
  // Skip leading phases only when none of the selected transitions drive a pixel.
  epd_set_leading_skip(true);
  // The glass is not cleared here: the first frame drives every pixel (see
  // g_firstFrameAllPixels), and a pixel that stays white is driven through
  // black and back.
  epd_hl_set_all_white(&g_hl);
  // epd_hl_set_all_white() initializes only EPDiy's front target.  The back
  // differential baseline must be white too; otherwise a stale control from a
  // previous retained frame can be treated as an old pixel on the first page.
  const uint32_t panelBytes = static_cast<uint32_t>(epd_width() / 2) * epd_height();
  if (g_hl.back_fb) memset(g_hl.back_fb, 0xFF, panelBytes);
  g_firstFrameAllPixels = true;

  // EPDiy's high-level update waits for the entire LCD_CAM waveform. Keep
  // that wait off the UI/render task: displayStart() only expands into EPDiy's
  // PSRAM framebuffer and wakes this worker.
  g_asyncDone = xSemaphoreCreateBinary();
  if (g_asyncDone) {
    // The refresh worker only coordinates the PSRAM-backed EPDiy framebuffers
    // and the LCD feed tasks.  Keeping its 4 KiB stack in the default heap
    // needlessly consumes the S31's scarce internal RAM; the task API keeps
    // the TCB internal while placing just the stack in PSRAM.
    const BaseType_t taskResult = xTaskCreateWithCaps(
        asyncDrawTask, "epd_refresh", 4096, nullptr, configMAX_PRIORITIES - 2, &g_asyncTask,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (taskResult != pdPASS) {
      g_asyncTask = nullptr;
      vSemaphoreDelete(g_asyncDone);
      g_asyncDone = nullptr;
      LOG_ERR(TAG, "async refresh worker could not be created; using blocking refreshes");
    }
  }
}

void EpdiyDriver::requestResync(uint8_t settlePasses) {
  // One full GC16 pass already drives every pixel to its target here.
  (void)settlePasses;
  g_resyncPending = true;
  g_forceAllPixels = true;
  g_forceNextFrameFull = true;
}

void EpdiyDriver::skipInitialResync() { g_resyncPending = false; }

void EpdiyDriver::deepSleep(EpdBus& bus) {
  (void)bus;
  completeAsyncDraw();
  // SleepActivity has already rendered the target sleep frame. Do not add a
  // second full waveform here: it only lengthens sleep entry.
  if (g_started && g_glassMatchesFront && !g_deepInk) drawFront(Draw::Gc16All);
  if (!g_started) return;
  xSemaphoreTake(g_powerLock, portMAX_DELAY);
  powerOffLocked();
  xSemaphoreGive(g_powerLock);
}

bool EpdiyDriver::refreshRetainedFrame() {
  completeAsyncDraw();
  if (!g_started || !g_glassMatchesFront || g_basePending) return false;
  // front_fb still contains the displayed AA/image levels; the facade has
  // only the B/W base. Refresh these native pixels instead of expanding B/W.
  drawFront(Draw::Gc16All);
  if (!g_glassMatchesFront) return false;
  g_resyncPending = g_forceAllPixels = g_forceNextFrameFull = false;
  g_firstFrameAllPixels = false;
  return true;
}

void EpdiyDriver::display(EpdBus& bus, const uint8_t* fb, const uint8_t* prev, RefreshMode mode, bool turnOff) {
  (void)bus;
  (void)prev;
  (void)turnOff;  // the rails are always dropped below
  completeAsyncDraw();
  Draw how;
  uint32_t changed = 0;
  if (prepareFrame(fb, mode, how, changed)) drawFront(how, changed);
}

bool EpdiyDriver::supportsAsyncDisplay() const { return g_asyncTask != nullptr && g_asyncDone != nullptr; }

bool EpdiyDriver::asyncDisplayBusy() const { return g_asyncInFlight; }

bool EpdiyDriver::displayStart(EpdBus& bus, const uint8_t* fb, const uint8_t* prev, RefreshMode mode, bool turnOff) {
  (void)bus;
  (void)prev;
  (void)turnOff;
  if (!supportsAsyncDisplay()) return false;

  // FreeInkDisplay normally drains before starting another frame. Keep this
  // guard here as well so a direct driver caller cannot overwrite EPDiy's
  // front buffer while the worker is scanning it.
  completeAsyncDraw();

  Draw how;
  uint32_t changed = 0;
  if (!prepareFrame(fb, mode, how, changed)) return false;
  g_asyncRequest = {how, changed};
  g_asyncInFlight = true;
  xTaskNotifyGive(g_asyncTask);
  return true;
}

void EpdiyDriver::displayFinish(EpdBus& bus, const uint8_t* fb) {
  (void)bus;
  (void)fb;
  completeAsyncDraw();
}

void EpdiyDriver::copyGrayscaleLsb(EpdBus& bus, const uint8_t* lsb) {
  (void)bus;
  uint8_t* dst = planeBuffer(GrayPlane::Lsb);
  if (dst && lsb) memcpy(dst, lsb, geometry().bufferSize);
}

void EpdiyDriver::copyGrayscaleMsb(EpdBus& bus, const uint8_t* msb) {
  (void)bus;
  uint8_t* dst = planeBuffer(GrayPlane::Msb);
  if (dst && msb) memcpy(dst, msb, geometry().bufferSize);
}

void EpdiyDriver::writeGrayscalePlaneStrip(EpdBus& bus, GrayPlane plane, const uint8_t* rows, uint16_t yStart,
                                           uint16_t numRows) {
  (void)bus;
  uint8_t* dst = planeBuffer(plane);
  if (!dst || !rows) return;
  const PanelGeometry geom = geometry();
  memcpy(dst + static_cast<uint32_t>(yStart) * geom.widthBytes, rows, static_cast<size_t>(numRows) * geom.widthBytes);
}

void EpdiyDriver::displayGray(EpdBus& bus, const uint8_t* fb, bool turnOff, const unsigned char* lut,
                              bool factoryMode) {
  (void)bus;
  (void)fb;
  (void)turnOff;
  (void)lut;
  if (!g_started) return;
  const bool grey = overlayGrayArea(0, 0, geometry().width, geometry().height,
                                    factoryMode ? kHighQualityGrayLight : kGrayLight);
  if (!grey && !g_basePending) return;
  // A staged base is submitted together with the gray overlay in this one
  // driver activation. Keep the normal trimmed waveform for a FAST base;
  // promote only when the caller explicitly requested a non-fast fallback or
  // the driver has an unknown baseline.
  // The quality/factory request must select the same full GC16 waveform used
  // by the native 16-level image path.  Previously this flag only changed the
  // overlay tone while the refresh still used GL16, so book images flashed with
  // the fast waveform even when Ultra requested quality.
  Draw how = factoryMode ? Draw::Gc16All : (g_textAaAnimation ? Draw::Gray8Gl : Draw::Gc16Reinforced);
  LOG_INF(TAG, "text-AA commit animation=%d factory=%d basePending=%d draw=%s",
          g_textAaAnimation ? 1 : 0, factoryMode ? 1 : 0, g_basePending ? 1 : 0,
          how == Draw::Gray8Gl ? "GL16" : (how == Draw::Gc16All ? "GC16-all" : "GC16-reinforced"));
  if (g_basePending) {
    if (g_baseMode != RefreshMode::Fast || g_firstFrameAllPixels || g_resyncPending || g_forceNextFrameFull) {
      how = Draw::Gc16All;
      g_forceNextFrameFull = false;
    }
    g_resyncPending = false;
    g_firstFrameAllPixels = false;
    g_basePending = false;
  }
  drawFront(how);
}

void EpdiyDriver::setTextAaAnimation(const uint8_t mode, const bool reverse) {
  g_textAaAnimation = mode;
  g_textAaWipeReverse = reverse;
  LOG_INF(TAG, "text-AA animation setting=%u direction=%s", static_cast<unsigned>(mode),
          reverse ? "right-to-left" : "left-to-right");
}

void EpdiyDriver::setTextAaAnimationSpeed(const uint8_t speed) {
  g_textAaAnimationSpeed = speed > 2 ? 1 : speed;
  LOG_INF(TAG, "text-AA animation speed=%u", static_cast<unsigned>(g_textAaAnimationSpeed));
}

void EpdiyDriver::cleanupGrayscaleBuffers(EpdBus& bus, const uint8_t* bw) {
  (void)bus;
  (void)bw;
  if (!g_started || !bw) return;
  // Keep EPDiy's 4-bpp front buffer as the image that was actually shown.
  // The public FreeInk buffer is restored to B/W by FreeInkDisplay, but the
  // glass still contains the grayscale image. Replacing EPDiy's front buffer
  // with `bw` here makes the next DU refresh believe gray-over-white pixels
  // are unchanged and leaves the previous image behind.
  g_basePending = false;
  g_builtinInk = false;
  // A successful grayscale pass already made the panel match this retained
  // front buffer. Preserve a failed-draw mismatch so the normal resync path
  // can handle it instead of claiming the glass is clean.
  if (!g_glassMatchesFront) g_resyncPending = true;
  // The grayscale image has now been merged into EPDiy's retained front
  // buffer.  Do not leave the source planes armed for the next B/W page.
  const uint32_t grayBytes = geometry().bufferSize;
  if (g_lsb) memset(g_lsb, 0, grayBytes);
  if (g_msb) memset(g_msb, 0, grayBytes);
}

bool EpdiyDriver::displayGrayBufferWindow(EpdBus& bus, const uint8_t* fb, bool turnOff,
                                          const unsigned char* lut, bool factoryMode, uint16_t x, uint16_t y,
                                          uint16_t w, uint16_t h) {
  (void)bus;
  (void)fb;
  (void)turnOff;
  (void)lut;
  (void)factoryMode;
  completeAsyncDraw();
  const PanelGeometry geom = geometry();
  if (!g_started || !w || !h || x >= geom.width || y >= geom.height || w > geom.width - x || h > geom.height - y ||
      g_firstFrameAllPixels || g_resyncPending || g_basePending) {
    return false;
  }
  // The windowed High image pass needs the measured light-gray level.  Keep
  // its fast GL waveform, but do not collapse the light selector to 0x05;
  // that made High images lose their light gray tones.
  if (!overlayGrayArea(x, y, w, h, kHighQualityGrayLight)) return false;
  if (factoryMode) {
    // Keep the same windowed reinforced waveform as the normal High path;
    // the custom quality-window dirty-line mask produces white bands.
    const EpdRect area = {static_cast<int16_t>(x), static_cast<int16_t>(y), static_cast<int16_t>(w),
                          static_cast<int16_t>(h)};
    drawFront(Draw::Gc16Reinforced, 0xFFFFFFFFu, &area);
    return g_glassMatchesFront;
  }
  const EpdRect area = {static_cast<int16_t>(x), static_cast<int16_t>(y), static_cast<int16_t>(w),
                        static_cast<int16_t>(h)};
  // EPDiy's area update compares and copies only this rectangle while its
  // waveform masks unchanged pixels.  This preserves the existing image
  // outside the high-quality image region.
  // Use the pre-dd8fb24f reinforced waveform, constrained to the image
  // rectangle so the surrounding book text does not flash.
  drawFront(Draw::Gc16Reinforced, 0xFFFFFFFFu, &area);
  return g_glassMatchesFront;
}

void EpdiyDriver::displayGrayscaleBase(EpdBus& bus, const uint8_t* fb, RefreshMode fallback, bool turnOff) {
  (void)bus;
  (void)turnOff;
  if (!g_started || !fb) return;
  expandFrame(fb);
  g_basePending = true;
  g_baseMode = fallback;
  // Until displayGray() draws it, the glass no longer matches the front buffer.
  g_glassMatchesFront = false;
}

bool EpdiyDriver::setGray16Levels(EpdBus& bus, const uint8_t (*paths)[3]) {
  (void)bus;
#ifdef MY_WAVEFORM_HAS_TUNED
  if (!g_started) return false;
  if (!paths) {
    g_tuned = false;
    return true;
  }
  // The image's level l is EPDiy level 15 - l.
  my_tuned_level_t levels[16];
  for (int ink = 0; ink < 16; ++ink) levels[15 - ink] = {paths[ink][0], paths[ink][1], paths[ink][2]};
  if (my_waveform_tuned_set(levels) == 0) return false;
  memcpy(g_tunedPaths, paths, sizeof(g_tunedPaths));
  g_tuned = true;
  return true;
#else
  (void)paths;
  return false;
#endif
}

bool EpdiyDriver::getGray16Levels(uint8_t (*paths)[3]) const {
#ifdef MY_WAVEFORM_HAS_TUNED
  if (!g_started || !paths) return false;
  if (!g_tuned) {
    my_tuned_level_t levels[16];
    my_waveform_tuned_defaults(levels);
    for (int ink = 0; ink < 16; ++ink) {
      paths[ink][0] = levels[15 - ink].black;
      paths[ink][1] = levels[15 - ink].pull;
      paths[ink][2] = levels[15 - ink].clear;
    }
    return true;
  }
  memcpy(paths, g_tunedPaths, sizeof(g_tunedPaths));
  return true;
#else
  (void)paths;
  return false;
#endif
}

bool EpdiyDriver::displayGray16Image(EpdBus& bus, const uint8_t* levels, bool turnOff, bool fast) {
  (void)bus;
  (void)turnOff;  // the rails are always dropped after a frame
  // A page base is submitted asynchronously immediately before the native
  // image pass.  Drain it before changing EPDiy's front buffer; otherwise the
  // refresh worker can read the buffer while this path is rewriting it and
  // the native image silently falls back or becomes indistinguishable from
  // the generic quality pass.
  completeAsyncDraw();
  if (!g_started || !levels) return false;
  // The image has the left pixel in the high nibble; EPDiy in the low one.
  uint8_t* front = epd_hl_get_framebuffer(&g_hl);
  const uint32_t total = geometry().bufferSize * 4;
  uint32_t changed = 0;
  if (g_tuned) {
    // Level 15 - ink with the nibbles swapped is ~byte with the nibbles
    // swapped, four bytes at a time.
    uint32_t* frontWords = reinterpret_cast<uint32_t*>(front);
    for (uint32_t i = 0; i < total / 4; ++i) {
      uint32_t word;
      memcpy(&word, levels + i * 4, 4);
      word = ~word;
      const uint32_t next = ((word >> 4) & 0x0F0F0F0Fu) | ((word << 4) & 0xF0F0F0F0u);
      changed |= frontWords[i] ^ next;
      frontWords[i] = next;
    }
  }
  for (uint32_t i = g_tuned ? total : 0; i < total; ++i) {
    const uint8_t left = levels[i] >> 4, right = levels[i] & 0x0F;
    // FreeInk's public image API is 0=white..15=black. EPDiy's native
    // framebuffer is the inverse: 0=black..15=white, with the even pixel in
    // the low nibble and the odd pixel in the high nibble. Use the measured
    // Metalio curve for the untuned waveform; the tuned path is direct.
    const uint8_t next = g_tuned ? static_cast<uint8_t>((15 - left) | ((15 - right) << 4))
                                 : static_cast<uint8_t>(kInkLevel[left] | (kInkLevel[right] << 4));
    changed += front[i] != next;
    front[i] = next;
  }
  g_basePending = false;  // the image replaces any staged grayscale base
  // With the calibration table a clean (not fast) image is drawn from a
  // cleared screen, so its levels are the table's own.
  const bool forcedFullFrame = g_firstFrameAllPixels || g_resyncPending;
  Draw how = g_tuned ? (fast ? Draw::Tuned : Draw::TunedClean) : (fast ? Draw::Gc16Reinforced : Draw::Gc16All);
  if (g_firstFrameAllPixels) {
    how = g_tuned ? Draw::TunedClean : Draw::Gc16All;
    g_resyncPending = false;
    g_firstFrameAllPixels = false;
  } else if (g_resyncPending) {
    how = Draw::Gc16All;
    g_resyncPending = false;
  } else if (g_tuned && g_builtinInk) {
    // The glass holds a frame of a built-in table (boot splash, book page,
    // sleep image), exactly as recorded. Its ink is deeper than the
    // calibration table's clearing reaches, so this frame, fast or clean, runs
    // one clear cycle and then clears the old ink from its recorded level (a
    // plain redraw from white left a book page's text behind; the calibrated
    // change without the cycle left it darker still).
    how = g_glassMatchesFront ? Draw::TunedCleanFromFront : Draw::TunedClean;
  } else if (fast && changed == 0 && g_glassMatchesFront) {
    return true;  // already on the glass
  }
  // RickyOS's native text-AA path commits a complete 4bpp frame using the
  // held-diagonal gray16 profile.  It is a one-shot hint, so forced first
  // frames/resyncs above still win and the caller clears the hint afterwards.
  if ((g_textAaAnimation == 1 || g_textAaAnimation == 2) && !forcedFullFrame && !g_tuned) {
    // Native text-AA uses EPDiy's spatial GL wipe: each horizontal band starts
    // one waveform phase after the preceding band, creating RickyOS's visible
    // left/right page-turn animation instead of a simultaneous gray flash.
    const int wipeProfile = g_textAaAnimationSpeed == 0 ? 0 : (g_textAaAnimationSpeed == 2 ? 3 : 1);
    if (my_waveform_wipe_gl(wipeProfile)) how = Draw::TextWipe;
  } else if (g_textAaAnimation == 3 && !forcedFullFrame && !g_tuned) {
    how = Draw::TextGl16;
  }
  drawFront(how);
  if (g_textAaAnimation != 0 && g_glassMatchesFront) g_grayOnPanel = true;
  return g_glassMatchesFront;
}

bool EpdiyDriver::displayGray16ImageWindow(EpdBus& bus, const uint8_t* levels, bool turnOff, bool fast,
                                           uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
  (void)bus;
  (void)turnOff;
  // The page base is normally submitted with displayBufferAsync().  The
  // native Ultra image must not touch EPDiy front RAM until that worker has
  // finished scanning it.
  completeAsyncDraw();
  if (!g_started || !levels || !w || !h || x >= geometry().width || y >= geometry().height ||
      w > geometry().width - x || h > geometry().height - y || g_firstFrameAllPixels || g_resyncPending ||
      g_basePending || (x & 1u) || (w & 1u)) {
    INX_SERIAL.printf("[%lu] [METALIO_PLUS][GRAY16] window rejected started=%d levels=%d rect=%u,%u %ux%u first=%d resync=%d base=%d aligned=%d\n",
                      millis(), g_started ? 1 : 0, levels ? 1 : 0, x, y, w, h, g_firstFrameAllPixels ? 1 : 0,
                      g_resyncPending ? 1 : 0, g_basePending ? 1 : 0, ((x & 1u) || (w & 1u)) ? 0 : 1);
    return false;
  }

  // Keep the native 4bpp image path identical to displayGray16Image(), but
  // replace only the requested panel-native rectangle in EPDiy's front RAM.
  // This is what lets an EPUB image use the sleep waveform without flashing
  // the surrounding page.
  uint8_t* front = epd_hl_get_framebuffer(&g_hl);
  const uint16_t rowBytes = static_cast<uint16_t>(geometry().width / 2);
  uint32_t changed = 0;
  for (uint16_t py = y; py < static_cast<uint16_t>(y + h); ++py) {
    const size_t row = static_cast<size_t>(py) * rowBytes;
    for (uint16_t px = x; px < static_cast<uint16_t>(x + w); px += 2) {
      const uint8_t packed = levels[row + px / 2u];
      const uint8_t left = static_cast<uint8_t>(packed >> 4);
      const uint8_t right = static_cast<uint8_t>(packed & 0x0F);
      const uint8_t next = g_tuned ? static_cast<uint8_t>((15 - left) | ((15 - right) << 4))
                                   : static_cast<uint8_t>(kInkLevel[left] | (kInkLevel[right] << 4));
      changed += front[row + px / 2u] != next;
      front[row + px / 2u] = next;
    }
  }
  if (fast && changed == 0 && g_glassMatchesFront) return true;

  g_basePending = false;
  Draw how = g_tuned ? (fast ? Draw::Tuned : Draw::TunedClean)
                     : Draw::Gc16Reinforced;
  // Native Ultra is still a windowed update.  Use the clean quality waveform
  // only inside the mapped image rectangle; submitting Draw::Gc16All here
  // refreshed the entire page and made the image appear at the wrong origin.
  const EpdRect area = {static_cast<int16_t>(x), static_cast<int16_t>(y), static_cast<int16_t>(w),
                        static_cast<int16_t>(h)};
  drawFront(how, 0xFFFFFFFFu, &area);
  return g_glassMatchesFront;
}

PanelDriver& epdiyDriver() {
  static EpdiyDriver instance;
  return instance;
}

#endif  // FREEINK_DRIVER_EPDIY

}  // namespace freeink
