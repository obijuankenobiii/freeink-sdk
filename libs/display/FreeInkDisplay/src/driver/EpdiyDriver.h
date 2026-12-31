#pragma once

// INX facade for the official SDK-pinned S31 engine and CloudZao waveforms.
// The engine owns waveform/LUT generation, queue scheduling and LCD/DMA output.
// This class converts facade buffers, waits for each vendor scan and selects the
// Full GC16, restored 20-phase conditioned Fast DU, gray GL16 and spatial profiles. Every
// completed draw ends the vendor panel power session. Async Fast returns after
// scanning and finishes the unchanged shutdown on a dedicated task; the next
// panel operation and sleep join it before touching panel state. No SD/host
// rendering overlaps an active scan. Sleep parks the bus and
// removes P05/P14 after touch/SD consumers stop. Fast conditioning is confined
// to its separate waveform; display power-off timers are not used.
// The first successful frame after boot uses full GC16 to erase sleep wallpaper,
// including when the first submitted frame is text AA. It is not repeated later.

#include "PanelDriver.h"

namespace freeink {

class EpdiyDriver : public PanelDriver {
 public:
  uint32_t spiHz() const override { return 0; }  // EPDiy owns the bus
  BusyPolarity busyPolarity() const override { return BusyPolarity::ActiveLow; }
  bool usesExternalBus() const override { return true; }
  const char* controllerName() const override { return "EPDiy"; }
  PanelGeometry geometry() const override;

  void begin(EpdBus& bus) override;
  void deepSleep(EpdBus& bus) override;
  // Recondition the completed native image without replacing its AA pixels
  // with the facade's 1-bpp frame. False when no completed image is retained.
  bool refreshRetainedFrame();
  // Read-only diagnostic at 15/60/180 seconds after a completed refresh.
  void pollIdleDiagnostics();
  void display(EpdBus& bus, const uint8_t* fb, const uint8_t* prev, RefreshMode mode, bool turnOff) override;
  void displayWindow(EpdBus& bus, const uint8_t* fb, const uint8_t* prev, uint16_t x, uint16_t y,
                     uint16_t w, uint16_t h, bool turnOff) override;
  bool supportsAsyncDisplay() const override;
  bool asyncDisplayBusy() const override;
  bool displayStart(EpdBus& bus, const uint8_t* fb, const uint8_t* prev, RefreshMode mode, bool turnOff) override;
  void displayFinish(EpdBus& bus, const uint8_t* fb) override;

  GrayscaleCapabilities grayscaleCapabilities(GrayscaleMode mode = GrayscaleMode::Overlay) const override {
    if (mode != GrayscaleMode::Overlay) return {};
    return {GrayscaleEncoding::OverlayMasks, GrayscaleBase::Combined, true, false, false};
  }
  // Stages the base in the front buffer without drawing; displayGray() then
  // draws the base and the grey planes in one waveform.
  void displayGrayscaleBase(EpdBus& bus, const uint8_t* fb, RefreshMode fallback, bool turnOff) override;
  void copyGrayscaleLsb(EpdBus& bus, const uint8_t* lsb) override;
  void copyGrayscaleMsb(EpdBus& bus, const uint8_t* msb) override;
  void writeGrayscalePlaneStrip(EpdBus& bus, GrayPlane plane, const uint8_t* rows, uint16_t yStart,
                                uint16_t numRows) override;
  void displayGray(EpdBus& bus, const uint8_t* fb, bool turnOff, const unsigned char* lut, bool factoryMode) override;
  void cleanupGrayscaleBuffers(EpdBus& bus, const uint8_t* bw) override;
  bool canUpdateGrayBufferWindow() const override { return true; }
  bool displayGrayBufferWindow(EpdBus& bus, const uint8_t* fb, bool turnOff, const unsigned char* lut,
                               bool factoryMode, uint16_t x, uint16_t y, uint16_t w, uint16_t h) override;

  // fast drives the changed pixels; otherwise every pixel (as Half).
  // Active text-AA modes always use GL16/spatial GL, including quality calls.
  // Quality gray images use full 16-level GL16 without the GC16 black reset.
  bool supportsGray16Image() const override { return true; }
  bool displayGray16Image(EpdBus& bus, const uint8_t* levels, bool turnOff, bool fast = false) override;
  bool displayGray16ImageWindow(EpdBus& bus, const uint8_t* levels, bool turnOff, bool fast,
                                uint16_t x, uint16_t y, uint16_t w, uint16_t h) override;
  // Compatibility API: the unmodified vendor waveforms do not implement the
  // former local calibration tables, so both methods return false.
  bool setGray16Levels(EpdBus& bus, const uint8_t (*paths)[3]) override;
  bool getGray16Levels(uint8_t (*paths)[3]) const override;

  // The next frame drives every pixel with GC16 (as Half).
  void requestResync(uint8_t settlePasses) override;
  void skipInitialResync() override;
  void setTextAaAnimation(uint8_t mode, bool reverse = false) override;
  void setTextAaAnimationSpeed(uint8_t speed) override;
};

PanelDriver& epdiyDriver();

}  // namespace freeink
