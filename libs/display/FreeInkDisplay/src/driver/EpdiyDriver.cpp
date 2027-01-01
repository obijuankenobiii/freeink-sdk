#include "EpdiyDriver.h"
#include <BoardConfig.h>
#if FREEINK_DRIVER_EPDIY
#include <MetalioPlusEpdBoard.h>
#include <Arduino.h>
#include <esp32-hal-cpu.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <esp_pm.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <Logging.h>
#include <atomic>
#include <cstring>
extern "C" {
#include <epdiy.h>
#include <epd_highlevel.h>
#include <epd_display.h>
#include <output_lcd/lcd_driver.h>
#include <waveforms/my_waveform.h>
}
#endif
namespace freeink {
#if FREEINK_DRIVER_EPDIY
namespace {
constexpr const char* TAG="epdiy_vendor";
bool g_started=false,g_glassMatchesFront=false,g_basePending=false,g_resyncPending=false;
bool g_bootCleanPending=true;
uint32_t g_idleDiagnosticAt=0;
uint8_t g_idleDiagnosticStep=0;

EpdiyHighlevelState g_hl={};
uint32_t g_expand[256];
uint8_t *g_lsb=nullptr,*g_msb=nullptr;
constexpr uint8_t kGrayDark=3,kGrayLight=5;
uint8_t g_textAaAnimation=0,g_textAaAnimationSpeed=1;
bool g_textAaWipeReverse=false;
SemaphoreHandle_t g_lock=nullptr;
struct Request {bool full;bool gray;bool spatial;const EpdRect* window=nullptr;};

struct DrawCompletion {
  const char* mode;
  const char* reason;
  int64_t powerOnStart, scanStart, scanEnd;
  EpdDrawError result;
};
TaskHandle_t g_shutdownTask=nullptr;
SemaphoreHandle_t g_shutdownDone=nullptr;
std::atomic<bool> g_shutdownBusy{false};
bool g_shutdownPending=false;
DrawCompletion g_shutdownJob{};
#if defined(CONFIG_PM_ENABLE) && CONFIG_PM_ENABLE
esp_pm_lock_handle_t g_shutdownPmLock=nullptr;
#endif
bool acquireShutdownPmLock() {
#if defined(CONFIG_PM_ENABLE) && CONFIG_PM_ENABLE
  return g_shutdownPmLock && esp_pm_lock_acquire(g_shutdownPmLock)==ESP_OK;
#else
  return true;
#endif
}
void releaseShutdownPmLock() {
#if defined(CONFIG_PM_ENABLE) && CONFIG_PM_ENABLE
  esp_pm_lock_release(g_shutdownPmLock);
#endif
}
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
uint8_t* planeBuffer(GrayPlane plane) {
  uint8_t*& buf = plane == GrayPlane::Lsb ? g_lsb : g_msb;
  if (!buf) {
    buf = static_cast<uint8_t*>(heap_caps_calloc(epdiyDriver().geometry().bufferSize, 1, MALLOC_CAP_SPIRAM));
    if (!buf) LOG_ERR(TAG, "grey plane allocation failed");
  }
  return buf;
}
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

void finish() {
  if(!g_shutdownPending)return;
  xSemaphoreTake(g_shutdownDone,portMAX_DELAY);
  g_shutdownPending=false;
}
void completeDraw(const DrawCompletion& completion) {
  const int64_t powerOffEnd=esp_timer_get_time();
  g_idleDiagnosticAt=millis();g_idleDiagnosticStep=0;
  INX_SERIAL.printf("[%lu] [METALIO-VENDOR] mode=%s reason=%s waveform_ms=%lld power_on_ms=%lld shutdown_ms=%lld total_ms=%lld result=0x%x power=off\n",millis(),
      completion.mode,completion.reason,
      static_cast<long long>((completion.scanEnd-completion.scanStart)/1000),
      static_cast<long long>((completion.scanStart-completion.powerOnStart)/1000),
      static_cast<long long>((powerOffEnd-completion.scanEnd)/1000),
      static_cast<long long>((powerOffEnd-completion.powerOnStart)/1000),unsigned(completion.result));
}
void shutdownWorker(void*) {
  for(;;) {
    ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
    // This task acquires and releases its own mutex. Never transfer a held
    // FreeRTOS mutex between tasks (priority inheritance requires its owner).
    xSemaphoreTake(g_lock,portMAX_DELAY);
    epd_poweroff();
    completeDraw(g_shutdownJob);
    xSemaphoreGive(g_lock);
    releaseShutdownPmLock();
    g_shutdownBusy.store(false,std::memory_order_release);
    xSemaphoreGive(g_shutdownDone);
  }
}
void beginShutdownWorker() {
#if defined(CONFIG_PM_ENABLE) && CONFIG_PM_ENABLE
  // The facade's per-call PM lock ends when displayStart returns. Keep the
  // same no-light-sleep protection until the deferred discharge completes.
  if(esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP,0,"epd_shutdown",&g_shutdownPmLock)!=ESP_OK)return;
#endif
  g_shutdownDone=xSemaphoreCreateBinary();
  if(!g_shutdownDone) {
#if defined(CONFIG_PM_ENABLE) && CONFIG_PM_ENABLE
    esp_pm_lock_delete(g_shutdownPmLock);g_shutdownPmLock=nullptr;
#endif
    return;
  }
  // No scan runs on this task. Audio retains its higher playback priority.
  if(xTaskCreatePinnedToCore(shutdownWorker,"epd_shutdown",6144,nullptr,3,&g_shutdownTask,0)!=pdPASS) {
    vSemaphoreDelete(g_shutdownDone);g_shutdownDone=nullptr;g_shutdownTask=nullptr;
#if defined(CONFIG_PM_ENABLE) && CONFIG_PM_ENABLE
    esp_pm_lock_delete(g_shutdownPmLock);g_shutdownPmLock=nullptr;
#endif
  }
}
// Adapt host buffers and select the vendor waveform/mode. Spatial conversion
// finishes before DMA scans; the waveform actions and band sequence stay intact.
void draw(Request request, bool deferShutdown=false) {
  INX_SERIAL.printf("[%lu] [METALIO-TRACE] request full=%d gray=%d spatial=%d aa=%u\n",
                    millis(),request.full,request.gray,request.spatial,unsigned(g_textAaAnimation));
  xSemaphoreTake(g_lock,portMAX_DELAY);
  INX_SERIAL.printf("[%lu] [METALIO-TRACE] locked power-on begin\n",millis());
  const uint32_t previousMhz=getCpuFrequencyMhz();
  if(previousMhz<320 && !setCpuFrequencyMhz(320)) {
    g_glassMatchesFront=false;
    xSemaphoreGive(g_lock);
    return;
  }
  const bool textAa=request.gray && g_textAaAnimation!=0;
  // The first physical frame must erase the retained sleep wallpaper, even
  // when that first request is text AA. Later AA/Fast draws stay differential.
  const bool bootClean=g_bootCleanPending;
  const bool full=bootClean || (!textAa && (request.full || g_resyncPending));
  // Quality gray images use full GL16, avoiding GC16's black reset of the
  // white background. Boot and explicitly requested cleanup still use GC16.
  const bool gc16=full && (!request.gray || bootClean || g_resyncPending);
  const EpdWaveform* waveform=full?&MY_WAVEFORM:
      request.gray?(request.spatial?my_waveform_wipe_gl(g_textAaAnimationSpeed):
                    textAa?my_waveform_text_aa_none():my_waveform_gray8()):my_waveform_fast_paper_finish();
  if(!waveform)waveform=&MY_WAVEFORM;
  epd_hl_waveform(&g_hl,waveform);
  const int64_t powerOnStart=esp_timer_get_time();
  epd_poweron();
  INX_SERIAL.printf("[%lu] [METALIO-TRACE] power-on done good=%d\n",millis(),metalioplus::panelPowerGood());
  EpdDrawError result=EPD_DRAW_EMPTY_LINE_QUEUE;
  const int64_t start=esp_timer_get_time();
  if(metalioplus::panelPowerGood()) {
    if(full) {
      // Dense native-gray wallpapers need the same shared row feeding as AA.
      // With fixed even/odd ownership one FIFO can empty while the other has
      // rows waiting, aborting the cached image and forcing a slow decode fallback.
      const auto mode=gc16?MODE_GC16:static_cast<EpdDrawMode>(MODE_GL16|MODE_BALANCED_FEED);
      result=epd_hl_update_screen_full(&g_hl,mode,25);
    }
    else if(request.spatial) {
      const EpdRect area=epd_full_screen();
      epd_difference_image_cropped(g_hl.front_fb,g_hl.back_fb,area,g_hl.difference_fb,
                                  g_hl.dirty_lines,g_hl.dirty_columns);
      const bool vertical=g_textAaAnimation==1;
      const unsigned orientation=vertical?(g_textAaWipeReverse?2:1):(g_textAaWipeReverse?0:3);
      result=epd_draw_base(area,g_hl.difference_fb,area,
          // Audio output also runs on core 1. After the fixed prefill, let
          // either feeder supply the next packed row instead of waiting for
          // the core temporarily servicing I2S.
          static_cast<EpdDrawMode>(MODE_GL16|MODE_SPATIAL_WIPE_GL|MODE_BALANCED_FEED|
                                   MODE_PACKING_1PPB_DIFFERENCE|(orientation<<13)),
          25,nullptr,nullptr,waveform,nullptr);
      if(result==EPD_DRAW_SUCCESS)memcpy(g_hl.back_fb,g_hl.front_fb,epd_width()*epd_height()/2);
    } else if(request.window) {
      // Keep the proven full-height gate scan. Cropped row starts can report
      // success without visibly placing a short popup on this panel. Only
      // window pixels changed in front_fb, so dirty masks still leave the
      // surrounding image undriven and retain its native gray history.
      result=epd_hl_update_screen(&g_hl,MODE_DU,25);
    } else if(!request.gray) {
      // Full coverage lets the preferred old conditioning reach unchanged
      // white backgrounds and black text; dirty masks would discard it.
      result=epd_hl_update_screen_full(&g_hl,MODE_DU,25);
    } else if(textAa) {
      // Keep same-color conditioning: dirty masks would skip white margins
      // and unchanged text. Balance post-prefill rows across the two existing
      // feeders so the core handling LCD interrupts cannot drain its own FIFO.
      result=epd_hl_update_screen_full(&g_hl,static_cast<EpdDrawMode>(MODE_GL16|MODE_BALANCED_FEED),25);
    } else result=epd_hl_update_screen(&g_hl,
            static_cast<EpdDrawMode>((request.gray?MODE_GL16:MODE_DU)),25);
    // A failed Fast/AA draw must not append a clear and GC16 waveform.
    // Keep recovery within an explicitly full/resync refresh session.
    if(result!=EPD_DRAW_SUCCESS && gc16) {
      epd_hl_waveform(&g_hl,&MY_WAVEFORM);
      result=epd_clear_checked();
      if(result!=EPD_DRAW_SUCCESS) {
        epd_poweroff();
        delay(20);
        epd_poweron();
        result=epd_clear_checked();
      }
      if(result==EPD_DRAW_SUCCESS)result=epd_hl_update_screen_from_white(&g_hl,MODE_GC16,25);
    }
  }
  const int64_t scanEnd=esp_timer_get_time();
  const DrawCompletion completion={
      gc16?"GC16":request.gray?"GL16":waveform==my_waveform_conditioned_du()?"Fast-DU20Clean":"Fast-DU20Paper4",
      bootClean?"boot":full?(request.full?"requested":"resync"):"requested",
      powerOnStart,start,scanEnd,result};
  const bool deferred=deferShutdown && g_shutdownTask && !full && !request.gray && !request.window &&
                      result==EPD_DRAW_SUCCESS && acquireShutdownPmLock();
  if(!deferred) {
    epd_poweroff();
    completeDraw(completion);
  }
#if defined(CONFIG_IDF_TARGET_ESP32S31)
  if(textAa && !full) {
    int core0=0,core1=0;epd_get_feed_balance(&core0,&core1);
    INX_SERIAL.printf("[%lu] [METALIO-FEED] core_rows=%d/%d spatial=%d result=0x%x\n",
                      millis(),core0,core1,request.spatial,unsigned(result));
  }
#endif
  g_glassMatchesFront=result==EPD_DRAW_SUCCESS;
  if(g_glassMatchesFront){g_resyncPending=false;g_bootCleanPending=false;}
  if(deferred) {
    g_shutdownJob=completion;
    g_shutdownPending=true;
    g_shutdownBusy.store(true,std::memory_order_release);
  }
  if(previousMhz<320)setCpuFrequencyMhz(previousMhz);
  xSemaphoreGive(g_lock);
  if(deferred)xTaskNotifyGive(g_shutdownTask);
}
bool prepare(const uint8_t* fb,RefreshMode mode,Request& request) {
  if(!g_started || !fb)return false;
  const uint32_t changed=expandFrame(fb);
  g_basePending=false;
  request={mode!=RefreshMode::Fast,false,false};
  return changed || request.full || g_bootCleanPending || g_resyncPending || !g_glassMatchesFront;
}
}
PanelGeometry EpdiyDriver::geometry() const {
  const uint16_t w=1216,h=684;
  return {w,h,static_cast<uint16_t>(w/8),static_cast<uint32_t>(w/8)*h};
}
void EpdiyDriver::begin(EpdBus&) {
  if(g_started)return;
  g_lock=xSemaphoreCreateMutex();
  buildExpandTable();
  // Official FreeInk SDK selects the S31 64-KB pair LUT; 1-KB underruns on this panel.
  epd_init(&metalioplus::epdBoard(),&E0470A14_AF,EPD_LUT_64K);
  epd_set_vcom(metalioplus::DEFAULT_VCOM_MV);epd_set_rotation(EPD_ROT_LANDSCAPE);
  my_waveform_init();g_hl=epd_hl_init(&MY_WAVEFORM);
  epd_hl_set_all_white(&g_hl);
  memset(g_hl.back_fb,0xFF,epd_width()*epd_height()/2);
  g_started=true;
  beginShutdownWorker();

}
void EpdiyDriver::deepSleep(EpdBus&) {
  finish();if(!g_started)return;
  xSemaphoreTake(g_lock,portMAX_DELAY);epd_poweroff();metalioplus::holdPanelBusForSleep();xSemaphoreGive(g_lock);
}
void EpdiyDriver::pollIdleDiagnostics() {
  if(!g_started || g_shutdownBusy.load(std::memory_order_acquire))return;
  if(xSemaphoreTake(g_lock,0)!=pdTRUE)return;
  const uint32_t waits[]={15000,60000,180000};
  if(g_idleDiagnosticAt && g_idleDiagnosticStep<3 && millis()-g_idleDiagnosticAt>=waits[g_idleDiagnosticStep]) {
    const uint32_t age=millis()-g_idleDiagnosticAt;
    metalioplus::logPanelIdleDiagnostics(age);
    ++g_idleDiagnosticStep;
  }
  xSemaphoreGive(g_lock);
}
void EpdiyDriver::requestResync(uint8_t){g_resyncPending=true;}
void EpdiyDriver::skipInitialResync(){}
bool EpdiyDriver::refreshRetainedFrame(){finish();if(!g_started || !g_glassMatchesFront || g_basePending)return false;draw({true,false,false});return g_glassMatchesFront;}
void EpdiyDriver::display(EpdBus&,const uint8_t* fb,const uint8_t*,RefreshMode mode,bool){finish();Request r;if(prepare(fb,mode,r))draw(r);}
void EpdiyDriver::displayWindow(EpdBus&,const uint8_t* fb,const uint8_t*,uint16_t x,uint16_t y,
                                uint16_t w,uint16_t h,bool) {
  finish();const auto geom=geometry();
  if(!g_started || !fb || !w || !h || x>=geom.width || y>=geom.height ||
      w>geom.width-x || h>geom.height-y)return;
  // A cancelled staged gray base has not reached the glass. Start from the
  // completed native image, preserving its gray pixels outside this window.
  if(g_basePending)memcpy(g_hl.front_fb,g_hl.back_fb,geom.width*geom.height/2);
  bool changed=false;
  for(uint32_t row=y;row<y+h;++row)for(uint32_t col=x;col<x+w;++col) {
    const uint32_t pixel=row*geom.width+col;
    const uint8_t level=(fb[pixel/8]&(0x80>>(pixel&7)))?15:0;
    uint8_t& pair=g_hl.front_fb[pixel/2];
    const uint8_t next=(pixel&1)?static_cast<uint8_t>((pair&15)|(level<<4)):
                                               static_cast<uint8_t>((pair&240)|level);
    changed|=pair!=next;pair=next;
  }
  g_basePending=false;
  if(!changed && g_glassMatchesFront && !g_bootCleanPending && !g_resyncPending)return;
  const EpdRect area={static_cast<int16_t>(x),static_cast<int16_t>(y),
                      static_cast<int16_t>(w),static_cast<int16_t>(h)};
  // Unknown glass must first finish a whole-frame draw. Boot/explicit resync
  // retain their existing GC16 policy; a failed Fast never adds a GC16 flash.
  const bool bounded=g_glassMatchesFront && !g_bootCleanPending && !g_resyncPending;
  INX_SERIAL.printf("[%lu] [METALIO-WINDOW] x=%u y=%u w=%u h=%u bounded=%d\n",millis(),x,y,w,h,bounded);
  draw({false,false,false,bounded?&area:nullptr});
}
// The vendor scan still completes before INX resumes SD/PSRAM work. Only
// shutdown is deferred: the next panel operation/sleep joins its full discharge.
bool EpdiyDriver::supportsAsyncDisplay() const{return g_shutdownTask!=nullptr;}
bool EpdiyDriver::asyncDisplayBusy() const{return g_shutdownBusy.load(std::memory_order_acquire);}
bool EpdiyDriver::displayStart(EpdBus&,const uint8_t* fb,const uint8_t*,RefreshMode mode,bool){
  finish();Request request;
  if(prepare(fb,mode,request))draw(request,mode==RefreshMode::Fast);
  return g_shutdownPending;
}
void EpdiyDriver::displayFinish(EpdBus&,const uint8_t*){finish();}
void EpdiyDriver::copyGrayscaleLsb(EpdBus&,const uint8_t* fb){finish();uint8_t* p=planeBuffer(GrayPlane::Lsb);if(p && fb)memcpy(p,fb,geometry().bufferSize);}
void EpdiyDriver::copyGrayscaleMsb(EpdBus&,const uint8_t* fb){finish();uint8_t* p=planeBuffer(GrayPlane::Msb);if(p && fb)memcpy(p,fb,geometry().bufferSize);}
void EpdiyDriver::writeGrayscalePlaneStrip(EpdBus&,GrayPlane plane,const uint8_t* rows,uint16_t y,uint16_t count){
  finish();if(!rows || y>=geometry().height || count>geometry().height-y)return;
  uint8_t* p=planeBuffer(plane);if(p)memcpy(p+y*geometry().widthBytes,rows,count*geometry().widthBytes);
}
void EpdiyDriver::displayGrayscaleBase(EpdBus&,const uint8_t* fb,RefreshMode,bool){
  finish();if(!g_started || !fb)return;expandFrame(fb);g_basePending=true;
  // This driver stages the base without drawing it. Its fallback mode must
  // not arm GC16 for the following gray commit or an unrelated Fast frame.
}
void EpdiyDriver::displayGray(EpdBus&,const uint8_t*,bool,const unsigned char*,bool quality){
  finish();if(!g_started)return;
  const bool any=overlayGrayArea(0,0,geometry().width,geometry().height,kGrayLight);
  if(!any && !g_basePending)return;
  g_basePending=false;draw({quality && g_textAaAnimation==0,true,g_textAaAnimation==1 || g_textAaAnimation==2});
}
void EpdiyDriver::cleanupGrayscaleBuffers(EpdBus&,const uint8_t*){
  finish();if(g_lsb)memset(g_lsb,0,geometry().bufferSize);if(g_msb)memset(g_msb,0,geometry().bufferSize);
}
bool EpdiyDriver::displayGrayBufferWindow(EpdBus&,const uint8_t*,bool,const unsigned char*,bool quality,
                                         uint16_t x,uint16_t y,uint16_t w,uint16_t h){
  finish();if(!g_started || !w || !h || x>=geometry().width || y>=geometry().height ||
              w>geometry().width-x || h>geometry().height-y)return false;
  if(!overlayGrayArea(x,y,w,h,kGrayLight))return true;
  g_basePending=false;draw({quality && g_textAaAnimation==0,true,false});return g_glassMatchesFront;
}
// Calibration is not present in the vendor waveform. Keep the SDK capability
// result honest rather than installing a local replacement waveform.
bool EpdiyDriver::setGray16Levels(EpdBus&,const uint8_t (*)[3]){return false;}
bool EpdiyDriver::getGray16Levels(uint8_t (*)[3]) const{return false;}
void EpdiyDriver::setTextAaAnimation(uint8_t mode,bool reverse){g_textAaAnimation=mode;g_textAaWipeReverse=reverse;}
void EpdiyDriver::setTextAaAnimationSpeed(uint8_t speed){g_textAaAnimationSpeed=speed>2?1:speed;}
bool EpdiyDriver::displayGray16Image(EpdBus& bus,const uint8_t* levels,bool turnOff,bool fast){
  return displayGray16ImageWindow(bus,levels,turnOff,fast,0,0,geometry().width,geometry().height);
}
bool EpdiyDriver::displayGray16ImageWindow(EpdBus&,const uint8_t* levels,bool,bool fast,uint16_t x,uint16_t y,uint16_t w,uint16_t h){
  finish();const auto geom=geometry();
  if(!g_started || !levels || !w || !h || x>=geom.width || y>=geom.height || w>geom.width-x || h>geom.height-y)return false;
  for(uint32_t row=0;row<h;++row)for(uint32_t col=0;col<w;++col){
    const uint32_t source=row*w+col;const uint8_t ink=(levels[source/2]>>(source%2?0:4))&15;
    const uint32_t dest=(row+y)*geom.width+col+x;uint8_t& byte=g_hl.front_fb[dest/2];
    const uint8_t level=15-ink;
    byte=dest%2?static_cast<uint8_t>((byte&15)|(level<<4)):static_cast<uint8_t>((byte&240)|level);
  }
  g_basePending=false;
  const bool animated=g_textAaAnimation==1 || g_textAaAnimation==2;
  const bool textAa=g_textAaAnimation!=0;
  draw({!fast && !textAa,true,animated});return g_glassMatchesFront;
}
#endif
PanelDriver& epdiyDriver(){static EpdiyDriver driver;return driver;}
}  // namespace freeink
