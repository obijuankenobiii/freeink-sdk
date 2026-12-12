#pragma once

// Shared by AudioManager and Microphone. Only include in Metalio audio paths.
// Lifecycle calls belong to one hardware/control task. One reader and one
// writer may stream concurrently; end/powerDown must not race their own I/O.
#include <BoardConfig.h>
#include <HardwareSerial.h>
#if defined(FREEINK_METALIO_BLUETOOTH_AUDIO) && FREEINK_METALIO_BLUETOOTH_AUDIO
#include <atomic>
#include <mutex>
#endif
#include <driver/i2s_std.h>
#include <detail/MetalioPcm.h>

namespace freeink { namespace metalio {
constexpr uint32_t AUDIO_RATE = 16000;

#if FREEINK_DEVICE_METALIO_EINK4_PLUS
constexpr int AUDIO_UART = 1;
constexpr int AUDIO_UART_RX = 38;
constexpr int AUDIO_UART_TX = 39;
constexpr int AUDIO_DIN = 45;
#else
constexpr int AUDIO_UART = 2;
constexpr int AUDIO_UART_RX = 47;
constexpr int AUDIO_UART_TX = 48;
constexpr int AUDIO_DIN = 17;
#endif

inline bool boardAudioReady();
inline bool boardSetAmplifier(bool enabled);

struct AudioBus {
  i2s_chan_handle_t tx = nullptr;
  i2s_chan_handle_t rx = nullptr;
  const void* speaker = nullptr;
  const void* microphone = nullptr;
  bool txEnabled = false;
  bool rxEnabled = false;
  HardwareSerial uart{AUDIO_UART};
#if defined(FREEINK_METALIO_BLUETOOTH_AUDIO) && FREEINK_METALIO_BLUETOOTH_AUDIO
  // A consumer controlling the external Bluetooth chip keeps UART alive across
  // I2S lifetimes. Playback must preserve its selected output mode.
  bool uartControlled = false;
  std::atomic<bool> externalOutput{false};
  std::atomic<bool> modeReady{false};
  std::mutex amplifierMutex;
  bool amplifierRequested = false;
#endif
};

inline AudioBus& audioBus() {
  static AudioBus bus;
  return bus;
}

inline void destroyAudioBus() {
  auto& b = audioBus();
  if (b.txEnabled) i2s_channel_disable(b.tx);
  if (b.rxEnabled) i2s_channel_disable(b.rx);
  b.txEnabled = b.rxEnabled = false;
  if (b.tx) i2s_del_channel(b.tx);
  if (b.rx) i2s_del_channel(b.rx);
  b.tx = b.rx = nullptr;
#if defined(FREEINK_METALIO_BLUETOOTH_AUDIO) && FREEINK_METALIO_BLUETOOTH_AUDIO
  if (!b.uartControlled) b.uart.end();
#else
  b.uart.end();
#endif
}

inline bool acquireAudio(const void* owner, bool input) {
  auto& b = audioBus();
  const void*& slot = input ? b.microphone : b.speaker;
  if (slot) return slot == owner;
  if (!b.tx) {
    if (!boardAudioReady() || !boardSetAmplifier(false)) return false;
#if defined(FREEINK_METALIO_BLUETOOTH_AUDIO) && FREEINK_METALIO_BLUETOOTH_AUDIO
    if (b.uartControlled && !b.modeReady.load()) return false;
    if (!b.uartControlled) {
#endif
    // The documented local-speaker mode supplies the shared I2S clocks.
    b.uart.begin(115200, SERIAL_8N1, AUDIO_UART_RX, AUDIO_UART_TX);
    if (b.uart.print("AT+RX=2\r\n") != 9) { b.uart.end(); return false; }
    b.uart.flush();
    delay(700);
    if (b.uart.print("AT+MODE=1\r\n") != 11) { b.uart.end(); return false; }
    b.uart.flush();

#if defined(FREEINK_METALIO_BLUETOOTH_AUDIO) && FREEINK_METALIO_BLUETOOTH_AUDIO
    }
#endif
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_SLAVE);
    chan.auto_clear = true;
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
    // The Plus audio module is the I2S clock source. Keep the paired RX
    // channel alive even for speaker-only playback so TX receives clocks.
    chan.dma_desc_num = 4;
    chan.dma_frame_num = 240;
    chan.auto_clear_after_cb = true;
    chan.auto_clear_before_cb = false;
    chan.allow_pd = false;
    chan.intr_priority = 0;
    chan.tx_destination = I2S_DESTINATION_DMA;
    chan.rx_destination = I2S_DESTINATION_DMA;
#endif
    if (i2s_new_channel(&chan, &b.tx, &b.rx) != ESP_OK) {
      destroyAudioBus();
      return false;
    }
    i2s_std_config_t cfg = {};
    cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_RATE);
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
    cfg.clk_cfg.clk_src = I2S_CLK_SRC_DEFAULT;
#if SOC_I2S_HW_VERSION_2
    cfg.clk_cfg.ext_clk_freq_hz = 0;
#endif
    cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
    cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    cfg.slot_cfg.data_bit_width = I2S_DATA_BIT_WIDTH_32BIT;
    cfg.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO;
    cfg.slot_cfg.slot_mode = I2S_SLOT_MODE_STEREO;
    cfg.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
    cfg.slot_cfg.ws_width = I2S_DATA_BIT_WIDTH_32BIT;
    cfg.slot_cfg.ws_pol = false;
    cfg.slot_cfg.bit_shift = true;
#if SOC_I2S_HW_VERSION_2
    // Match CloudZao's Plus driver: the 16-bit PCM value is left-aligned
    // inside each 32-bit Philips slot.
    cfg.slot_cfg.left_align = true;
    cfg.slot_cfg.big_endian = false;
    cfg.slot_cfg.bit_order_lsb = false;
#endif
#else
    cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
#endif
    cfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    cfg.gpio_cfg.bclk = static_cast<gpio_num_t>(BoardConfig::ACTIVE.audio.bclk);
    cfg.gpio_cfg.ws = static_cast<gpio_num_t>(BoardConfig::ACTIVE.audio.lrclk);
    cfg.gpio_cfg.dout = static_cast<gpio_num_t>(BoardConfig::ACTIVE.audio.dout);
    cfg.gpio_cfg.din = static_cast<gpio_num_t>(AUDIO_DIN);
    if (i2s_channel_init_std_mode(b.tx, &cfg) != ESP_OK ||
        i2s_channel_init_std_mode(b.rx, &cfg) != ESP_OK) {
      destroyAudioBus();
      return false;
    }
  }
  slot = owner;
  return true;
}

inline bool boardAudioReady() {
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  return freeink::metalioplus::ensureBooted();
#else
  return freeink::metalio::ensureBooted();
#endif
}

#if defined(FREEINK_METALIO_BLUETOOTH_AUDIO) && FREEINK_METALIO_BLUETOOTH_AUDIO
// Caller holds amplifierMutex. Route changes preserve the playback task's
// amplifier request, and restore it only after local-mode acknowledgement.
inline bool applyAmplifierLocked() {
  auto& b = audioBus();
  const bool localEnabled = b.amplifierRequested && !b.externalOutput.load() &&
                            (!b.uartControlled || b.modeReady.load());
  return freeink::metalioplus::setOutput(freeink::metalioplus::PIN_AMP_ENABLE, localEnabled);
}
inline bool boardRefreshAmplifier() {
  std::lock_guard<std::mutex> lock(audioBus().amplifierMutex);
  return applyAmplifierLocked();
}
#endif

inline bool boardSetAmplifier(const bool enabled) {
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
#if defined(FREEINK_METALIO_BLUETOOTH_AUDIO) && FREEINK_METALIO_BLUETOOTH_AUDIO
  auto& b = audioBus();
  std::lock_guard<std::mutex> lock(b.amplifierMutex);
  b.amplifierRequested = enabled;
  return applyAmplifierLocked();
#else
  return freeink::metalioplus::setOutput(freeink::metalioplus::PIN_AMP_ENABLE, enabled);
#endif
#else
  return freeink::metalio::setAmplifier(enabled);
#endif
}

inline bool startAudio(const void* owner, bool input) {
  auto& b = audioBus();
  if ((input ? b.microphone : b.speaker) != owner) return false;
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  // TX and RX are a clocked pair on the Plus module. Enabling only TX leaves
  // the speaker write waiting forever for a BCLK/WS edge.
  if (!b.txEnabled && i2s_channel_enable(b.tx) != ESP_OK) return false;
  if (!b.rxEnabled && i2s_channel_enable(b.rx) != ESP_OK) {
    if (!b.txEnabled) i2s_channel_disable(b.tx);
    return false;
  }
  b.txEnabled = true;
  b.rxEnabled = true;
  return true;
#else
  bool& enabled = input ? b.rxEnabled : b.txEnabled;
  if (enabled) return true;
  if (i2s_channel_enable(input ? b.rx : b.tx) != ESP_OK) return false;
  enabled = true;
  return true;
#endif
}

inline void stopAudio(const void* owner, bool input) {
  auto& b = audioBus();
  if ((input ? b.microphone : b.speaker) != owner) return;
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  const bool otherOwner = input ? (b.speaker != nullptr) : (b.microphone != nullptr);
  if (otherOwner) return;
  if (b.txEnabled) i2s_channel_disable(b.tx);
  if (b.rxEnabled) i2s_channel_disable(b.rx);
  b.txEnabled = b.rxEnabled = false;
#else
  bool& enabled = input ? b.rxEnabled : b.txEnabled;
  if (enabled) i2s_channel_disable(input ? b.rx : b.tx);
  enabled = false;
#endif
}

inline void releaseAudio(const void* owner, bool input) {
  auto& b = audioBus();
  const void*& slot = input ? b.microphone : b.speaker;
  if (slot != owner) return;
  stopAudio(owner, input);
  slot = nullptr;
  if (!b.speaker && !b.microphone) destroyAudioBus();
}
} }  // namespace freeink::metalio
