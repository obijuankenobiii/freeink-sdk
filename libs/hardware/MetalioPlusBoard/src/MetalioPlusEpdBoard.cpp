#include "MetalioPlusEpdBoard.h"

#include <Arduino.h>
#include <I2cBusLock.h>
#include <Wire.h>
#include <driver/gpio.h>
#include <esp_log.h>
#include <esp_rom_sys.h>
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
#include <hal/gpio_ll.h>
#include <soc/gpio_struct.h>
#endif

extern "C" {
#include <epd_display.h>
#include <epdiy.h>
#include <output_lcd/lcd_driver.h>
}

namespace freeink {
namespace metalioplus {
namespace {

constexpr const char* TAG = "metalioplus";

// TPS65185 registers.
constexpr uint8_t TPS_ENABLE = 0x01;
constexpr uint8_t TPS_VCOM1 = 0x03;
constexpr uint8_t TPS_VCOM2 = 0x04;
constexpr uint8_t TPS_UPSEQ0 = 0x09;
constexpr uint8_t TPS_UPSEQ1 = 0x0A;
constexpr uint8_t TPS_DWNSEQ1 = 0x0C;
constexpr uint8_t TPS_PG = 0x0F;
constexpr uint8_t TPS_REVID = 0x10;
constexpr uint8_t TPS_ENABLE_ALL_RAILS = 0x3F;
constexpr uint8_t TPS_ENABLE_LOGIC = 0x20;
constexpr uint8_t TPS_PG_ALL_GOOD = 0xFA;
// Power-up order and delays used by the vendor firmware.
constexpr uint8_t TPS_UPSEQ0_VALUE = 0xE4;
constexpr uint8_t TPS_UPSEQ1_VALUE = 0x55;

constexpr uint16_t TPS_LINES = (1u << PIN_TPS_VCOM_CTRL) | (1u << PIN_TPS_PWRUP) | (1u << PIN_TPS_WAKEUP);

// Parallel bus, board rev 1.3/1.4.
constexpr gpio_num_t PIN_DATA[8] = {GPIO_NUM_8,  GPIO_NUM_9,  GPIO_NUM_10, GPIO_NUM_11,
                                    GPIO_NUM_12, GPIO_NUM_13, GPIO_NUM_14, GPIO_NUM_15};
constexpr gpio_num_t PIN_XCL = GPIO_NUM_16;
constexpr gpio_num_t PIN_XLE = GPIO_NUM_17;
constexpr gpio_num_t PIN_XOE = GPIO_NUM_18;
constexpr gpio_num_t PIN_XSTL = GPIO_NUM_4;
constexpr gpio_num_t PIN_MODE = GPIO_NUM_19;
constexpr gpio_num_t PIN_SPV = GPIO_NUM_35;
constexpr gpio_num_t PIN_BORDER = GPIO_NUM_37;
constexpr gpio_num_t PIN_CKV = GPIO_NUM_40;

constexpr gpio_num_t BUS_PINS[] = {PIN_DATA[0], PIN_DATA[1], PIN_DATA[2], PIN_DATA[3], PIN_DATA[4], PIN_DATA[5],
                                   PIN_DATA[6], PIN_DATA[7], PIN_XCL,     PIN_XLE,     PIN_XOE,     PIN_XSTL,
                                   PIN_SPV,     PIN_CKV,     PIN_MODE,    PIN_BORDER};

bool expanderOk = false;
bool tpsOk = false;
int vcomMv = DEFAULT_VCOM_MV;
// Requested TPS65185 control lines; written by boardSetCtrl().
bool tpsWakeup = false;
bool tpsPwrup = false;
bool tpsVcomCtrl = false;

bool tpsWrite(uint8_t reg, uint8_t value) {
  const I2cBusLock lock;
  Wire.beginTransmission(TPS65185_ADDR);
  Wire.write(reg);
  Wire.write(value);
  return Wire.endTransmission() == 0;
}

bool tpsRead(uint8_t reg, uint8_t& value) {
  const I2cBusLock lock;
  Wire.beginTransmission(TPS65185_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(TPS65185_ADDR, static_cast<uint8_t>(1)) != 1) return false;
  value = Wire.read();
  return true;
}

// EPDiy calls set_ctrl around every frame; setOutputs() skips unchanged lines.
// Retried because a lost write while powering down would leave VCOM on the glass.
bool writeTpsLines() {
  if (!expanderOk) return false;
  const uint16_t value = (tpsWakeup ? 1u << PIN_TPS_WAKEUP : 0) | (tpsPwrup ? 1u << PIN_TPS_PWRUP : 0) |
                         (tpsVcomCtrl ? 1u << PIN_TPS_VCOM_CTRL : 0);
  for (int attempt = 0; attempt < 3; ++attempt) {
    if (setOutputs(TPS_LINES, value)) return true;
    delay(2);
  }
  ESP_LOGE(TAG, "TPS65185 control lines not written");
  return false;
}

bool waitPowerGoodPin(uint32_t timeoutMs) {
  const uint32_t start = millis();
  do {
    uint16_t inputs = 0;
    if (readInputs(inputs) && (inputs & (1u << PIN_TPS_PWR_GOOD))) return true;
    delay(1);
  } while (millis() - start < timeoutMs);
  return false;
}

bool waitRailsGood(uint32_t timeoutMs) {
  const uint32_t start = millis();
  do {
    uint8_t pg = 0;
    if (tpsRead(TPS_PG, pg) && (pg & TPS_PG_ALL_GOOD) == TPS_PG_ALL_GOOD) return true;
    delay(1);
  } while (millis() - start < timeoutMs);
  return false;
}

void driveLow(gpio_num_t pin) {
  gpio_reset_pin(pin);
  gpio_set_direction(pin, GPIO_MODE_OUTPUT);
  gpio_set_level(pin, 0);
}

void startLcdBus() {
  const EpdDisplay_t* display = epd_get_display();
  lcd_bus_config_t bus = {};
  // 8-bit panel: the unused upper lanes repeat D7, as in the vendor firmware.
  for (int i = 0; i < 16; ++i) bus.data[i] = PIN_DATA[i < 8 ? i : 7];
  bus.clock = PIN_XCL;
  bus.ckv = PIN_CKV;
  bus.start_pulse = PIN_XSTL;
  bus.leh = PIN_XLE;
  bus.stv = PIN_SPV;
  // Timing from the vendor firmware; dummy clocks per E0470A14-AF section 6.3.1.
  const LcdEpdConfig_t config = {
      .pixel_clock = static_cast<size_t>(display->bus_speed) * 1000 * 1000,
      .ckv_high_time = 60,
      .line_front_porch = 4,
      .le_high_time = 9,
      .bus_width = display->bus_width,
      .bus = bus,
      .dummy_clocks_after_data = 10,
      .white_border_pixels = 0,
  };
  epd_lcd_init(&config, display->width, display->height);
}

void boardInit(uint32_t rowWidth) {
  (void)rowWidth;
  // Holds latched for deep sleep survive a CPU reset and would pin the bus low.
  for (gpio_num_t pin : BUS_PINS) gpio_hold_dis(pin);

  // Normally already done by BoardConfig::holdPowerRails() early in setup().
  expanderOk = ensureBooted(2000);
  Serial.printf("[%lu] [METALIO][DISPLAY] board init tca=%d tps=%d\n", millis(), expanderOk ? 1 : 0, tpsOk ? 1 : 0);
  if (!expanderOk) ESP_LOGE(TAG, "TCA9555 not found at 0x%02X; panel power unavailable", EXPANDER_ADDR);

  driveLow(PIN_XOE);
  driveLow(PIN_MODE);
  driveLow(PIN_BORDER);
  startLcdBus();
}

void boardSetCtrl(epd_ctrl_state_t* state, const epd_ctrl_state_t* const mask) {
  if (mask->ep_output_enable) gpio_set_level(PIN_XOE, state->ep_output_enable ? 1 : 0);
  if (mask->ep_mode) gpio_set_level(PIN_MODE, state->ep_mode ? 1 : 0);
  if (mask->ep_output_enable || mask->ep_mode || mask->ep_stv) writeTpsLines();
}

// TPS65185 sections 8.3.1/8.3.4: all four down strobes precede a further
// 100-ms active-discharge interval. Do not cut VIN or restart the panel during it.
uint32_t powerDownWaitMs(uint8_t sequence) {
  const uint32_t factor = (sequence & 1u) ? 16u : 1u;
  const uint32_t first = (sequence & 2u) ? 6u : 3u;
  const uint32_t remaining = (6u << ((sequence >> 2) & 3u)) +
                             (6u << ((sequence >> 4) & 3u)) +
                             (6u << ((sequence >> 6) & 3u));
  return first + factor * remaining + 100u + 20u;
}

void logPowerDownState(uint8_t sequence, bool sequenceRead, uint32_t waitMs) {
  uint8_t revision = 0, enable = 0, powerGood = 0, vcomLow = 0, vcomHigh = 0;
  const bool responded = tpsRead(TPS_REVID, revision);
  const bool registersRead = responded && tpsRead(TPS_ENABLE, enable) && tpsRead(TPS_PG, powerGood) &&
                             tpsRead(TPS_VCOM1, vcomLow) && tpsRead(TPS_VCOM2, vcomHigh);
  uint16_t inputs = 0;
  const bool inputsRead = readInputs(inputs);
  // ACK alone does not distinguish standby from active rails. These are
  // register/pin readbacks, not measurements of the actual panel voltages.
  Serial.printf("[%lu] [METALIO][POWER-DOWN] downseq1=0x%02x read=%d wait_ms=%lu responded=%d "
                "revid=0x%02x regs_read=%d enable=0x%02x pg=0x%02x vcom_code=0x%03x "
                "io_read=%d controls=0x%04x pg_pin=%d supply_pin=%d\n",
                millis(), sequence, sequenceRead ? 1 : 0, static_cast<unsigned long>(waitMs), responded ? 1 : 0,
                revision, registersRead ? 1 : 0, enable, powerGood, ((vcomHigh & 1u) << 8) | vcomLow,
                inputsRead ? 1 : 0, inputs & TPS_LINES, (inputs >> PIN_TPS_PWR_GOOD) & 1u,
                (inputs >> PIN_SCREEN_POWER) & 1u);
}

void disablePanelLogicAfterDischarge() {
  uint8_t enable = 0, powerGood = 0;
  // Called only after the configured HV discharge and all-low pad parking.
  // An already sleeping TPS needs no write. Never cut logic on unknown/live HV.
  if (!tpsRead(TPS_ENABLE, enable) || !tpsRead(TPS_PG, powerGood)) return;
  if ((enable & 0x1F) != 0 || (powerGood & TPS_PG_ALL_GOOD) != 0) return;
  if ((enable & TPS_ENABLE_LOGIC) != 0 &&
      !tpsWrite(TPS_ENABLE, enable & ~TPS_ENABLE_LOGIC)) {
    ESP_LOGE(TAG, "TPS65185 logic switch disable failed");
  }
}

void boardPowerOff(epd_ctrl_state_t* state) {
  const bool hadPower = tpsWakeup || tpsPwrup || tpsVcomCtrl || tpsOk;
  uint8_t downSequence = 0xFF;  // Longest sequence if the configured value cannot be read.
  const bool sequenceRead = hadPower && tpsRead(TPS_DWNSEQ1, downSequence);
  const epd_ctrl_state_t mask = {.ep_output_enable = true, .ep_mode = true, .ep_stv = true};
  state->ep_stv = false;
  state->ep_output_enable = false;
  state->ep_mode = false;
  boardSetCtrl(state, &mask);
  // LCD scans finish with STV high. boardSetCtrl does not own that GPIO;
  // park it explicitly so the unpowered gate driver is not left with a high input.
  gpio_set_level(PIN_SPV, 0);
  esp_rom_delay_us(12);  // E0470A14-AF 6.1: XOE low at least 12 us before the rails drop
  tpsVcomCtrl = false;
  tpsPwrup = false;
  boardSetCtrl(state, &mask);
  delay(1);
  tpsWakeup = false;
  boardSetCtrl(state, &mask);
  if (hadPower) {
    const uint32_t waitMs = powerDownWaitMs(downSequence);
    delay(waitMs);
    epd_lcd_park_io(true);
    disablePanelLogicAfterDischarge();
    logPowerDownState(downSequence, sequenceRead, waitMs);
  } else {
    epd_lcd_park_io(true);
  }
  tpsOk = false;
}

bool powerOnOnce(epd_ctrl_state_t* state) {
  const epd_ctrl_state_t mask = {.ep_output_enable = true, .ep_mode = true, .ep_stv = true};
  if (!setOutput(PIN_SCREEN_POWER, true)) return false;
  gpio_set_level(PIN_BORDER, 0);
  state->ep_output_enable = false;
  state->ep_stv = true;
  state->ep_mode = false;

  // WAKEUP high with PWRUP low puts the TPS65185 in standby, where I2C works.
  tpsWakeup = true;
  tpsPwrup = false;
  tpsVcomCtrl = false;
  boardSetCtrl(state, &mask);
  delay(50);

  uint8_t revision = 0;
  if (!tpsRead(TPS_REVID, revision)) {
    ESP_LOGE(TAG, "TPS65185 does not answer at 0x%02X", TPS65185_ADDR);
    return false;
  }
  // Restore panel logic while HV is still off, then reconnect the retained
  // LCD/RMT pad routes before PWRUP. Do not wait until after HV power-good.
  if (!tpsWrite(TPS_ENABLE, TPS_ENABLE_LOGIC)) return false;
  epd_lcd_park_io(false);
  if (!tpsWrite(TPS_UPSEQ0, TPS_UPSEQ0_VALUE) || !tpsWrite(TPS_UPSEQ1, TPS_UPSEQ1_VALUE)) {
    ESP_LOGE(TAG, "TPS65185 power-up sequence write failed");
    return false;
  }

  // The rising edge of PWRUP starts the boost converters.
  tpsPwrup = true;
  tpsVcomCtrl = true;
  boardSetCtrl(state, &mask);
  if (!waitPowerGoodPin(200)) {
    ESP_LOGE(TAG, "TPS65185 PWR_GOOD did not rise (REVID 0x%02X)", revision);
    return false;
  }

  const unsigned vcomCode = static_cast<unsigned>(vcomMv) / 10;  // 10 mV steps
  if (!tpsWrite(TPS_ENABLE, TPS_ENABLE_ALL_RAILS) || !tpsWrite(TPS_VCOM2, (vcomCode >> 8) & 0x01) ||
      !tpsWrite(TPS_VCOM1, vcomCode & 0xFF)) {
    ESP_LOGE(TAG, "TPS65185 enable/VCOM write failed");
    return false;
  }

  state->ep_sth = true;
  const epd_ctrl_state_t sthMask = {.ep_sth = true};
  boardSetCtrl(state, &sthMask);
  if (!waitRailsGood(200)) {
    ESP_LOGE(TAG, "TPS65185 rails not good");
    return false;
  }

  state->ep_output_enable = true;
  const epd_ctrl_state_t oeMask = {.ep_output_enable = true};
  boardSetCtrl(state, &oeMask);
  return true;
}

void boardPowerOn(epd_ctrl_state_t* state) {
  tpsOk = false;
  if (!expanderOk) expanderOk = ensureBooted();  // it may have answered since boot
  if (!expanderOk) {
    Serial.printf("[%lu] [METALIO][DISPLAY] panel power skipped: tca unavailable\n", millis());
    return;
  }
  // One attempt plus three full power-cycle retries, as in the vendor firmware.
  for (int attempt = 0; attempt <= 3; ++attempt) {
    if (powerOnOnce(state)) {
      tpsOk = true;
      return;
    }
    boardPowerOff(state);
    delay(100);
  }
  ESP_LOGE(TAG, "panel power-on failed after retries");
  Serial.printf("[%lu] [METALIO][DISPLAY] panel power failed: tps unavailable\n", millis());
}

void boardDeinit() {
  gpio_set_level(PIN_XOE, 0);
  gpio_set_level(PIN_MODE, 0);
  epd_lcd_deinit();
  tpsVcomCtrl = false;
  tpsPwrup = false;
  tpsWakeup = false;
  writeTpsLines();
  tpsOk = false;
}

void holdPanelBusForSleepImpl() {
  // CloudZao PMIC standby: after normal frame power-off, allow the vendor's
  // 120-ms discharge interval before parking the bus and cutting P05.
  delay(120);
  // Match the vendor Plus standby sequence: release the LCD peripheral first,
  // then drive every panel bus/control line low and latch it there. Normal
  // awake updates retain the live LCD bus for the next power-on.
  for (gpio_num_t pin : BUS_PINS) gpio_hold_dis(pin);
  epd_lcd_deinit();
  for (gpio_num_t pin : BUS_PINS) {
    gpio_reset_pin(pin);
    gpio_set_direction(pin, GPIO_MODE_OUTPUT);
    gpio_set_pull_mode(pin, GPIO_FLOATING);
    gpio_set_level(pin, 0);
    gpio_hold_en(pin);
  }
  if (!setOutput(PIN_SCREEN_POWER, false)) { ESP_LOGE(TAG, "vendor sleep P05 cut failed"); return; }
  if (!setOutput(PIN_RADIO_POWER, false)) ESP_LOGE(TAG, "vendor sleep P14 cut failed");
}

void boardMeasureVcom(epd_ctrl_state_t* state) { (void)state; }

float boardTemperature() { return 25.0f; }  // the vendor firmware also assumes 25 C

void boardSetVcom(int value) { vcomMv = value; }

const EpdBoardDefinition BOARD = {
    .init = boardInit,
    .deinit = boardDeinit,
    .set_ctrl = boardSetCtrl,
    .poweron = boardPowerOn,
    .measure_vcom = boardMeasureVcom,
    .poweroff = boardPowerOff,
    .set_vcom = boardSetVcom,
    .get_temperature = boardTemperature,
    .gpio_set_direction = nullptr,
    .gpio_read = nullptr,
    .gpio_write = nullptr,
};

}  // namespace

const EpdBoardDefinition& epdBoard() { return BOARD; }

bool panelPowerGood() { return tpsOk; }


void logPanelIdleDiagnostics(uint32_t ageMs) {
  uint8_t enable=0,pg=0;
  uint16_t inputs=0,latch=0,config=0;
  // An idle TPS can stop acknowledging after WAKEUP drops. Do not probe or
  // wake it for diagnostics: the expander latch is authoritative for requests.
  const bool e=tpsWakeup && tpsRead(TPS_ENABLE,enable);
  const bool p=tpsWakeup && tpsRead(TPS_PG,pg);
  const bool i=readInputs(inputs),l=readRegister(2,latch),c=readRegister(6,config);
  // Output-latch register bits, not input samples (some outputs disable input).
  const uint64_t pins=static_cast<uint64_t>(GPIO.out.val) |
                      (static_cast<uint64_t>(GPIO.out1.val)<<32);
  const uint64_t directions=static_cast<uint64_t>(GPIO.enable.val) |
                            (static_cast<uint64_t>(GPIO.enable1.val)<<32);
  uint64_t mask=0;for(gpio_num_t pin:BUS_PINS)mask|=uint64_t(1)<<pin;
  Serial.printf("[%lu] [METALIO-IDLE] age_ms=%lu tps_read=%d/%d enable=0x%02x pg=0x%02x "
      "tca_read=%d/%d/%d inputs=0x%04x latch=0x%04x config=0x%04x "
      "pins_high=0x%llx pins_output=0x%llx requested=%d%d%d\n",
      millis(),static_cast<unsigned long>(ageMs),e,p,enable,pg,i,l,c,inputs,latch,config,
      static_cast<unsigned long long>(pins&mask),static_cast<unsigned long long>(directions&mask),
      tpsWakeup,tpsPwrup,tpsVcomCtrl);
}

void holdPanelBusForSleep() { holdPanelBusForSleepImpl(); }

}  // namespace metalioplus
}  // namespace freeink

#if FREEINK_DEVICE_METALIO_EINK4_PLUS
extern "C" void IRAM_ATTR epd_metalio_frame_output(bool active) {
  gpio_ll_set_level(&GPIO, freeink::metalioplus::PIN_XOE, active ? 1 : 0);
}
#endif
