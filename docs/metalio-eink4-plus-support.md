# Metalio E-Ink4-Plus

Select `-DFREEINK_DEVICE_METALIO_EINK4_PLUS=1`, or copy the `metalio_eink4_plus`
environment from [platformio.sample.ini](../platformio.sample.ini).
The board uses an ESP32-S31 with 16 MB flash and 16 MB octal PSRAM, and needs
pioarduino's ESP-IDF 6.1 platform (61.04.00-RC1 or later). Pins follow the
vendor's `config.h` for board rev 1.3/1.4 in
[CloudZao/Metalio-E-INK4-Plus](https://github.com/CloudZao/Metalio-E-INK4-Plus).
The peripherals below were checked on a physical unit with CrossPoint, except
where [Verification](#verification) says otherwise.

## Supported peripherals

| Peripheral | SDK support |
|---|---|
| E0470A14-AF, 1216×684, no on-glass controller | `EpdiyDriver`: full, half and fast B/W refresh, grayscale overlay (anti-aliasing and images) |
| TPS65185 panel PMIC, 0x68 | Rails and VCOM through the EPDiy board glue (`MetalioPlusBoard`) |
| FT6336U touch, 0x38 | Tap, swipe, hold, two-contact gestures (pinch, rotate, two-finger swipe) and the HOME/PREV/NEXT bezel keys |
| TCA9555, 0x20 | Rails, touch reset, volume and power keys, vibration motor, power-off pulse |
| microSD | Native 4-bit SDMMC through SDCardManager |
| BQ27220, 0x55 | Battery percentage, voltage and charge direction via BatteryMonitor |
| CX25601N charger, 0x6B | Charging state and USB-input presence (read only) |
| PCF8563, 0x51 | Rtc |
| SC7A20H, 0x19 | [Imu](metalio-accelerometer.md): XYZ acceleration; accelerometer only, no gyroscope |
| Warm/cool frontlight | FrontlightManager: two 10-bit LEDC channels, full duty range and vendor warm/cool mix |
| Motor on TCA9555 P0.3 | [HapticManager](haptics.md): three software PWM drive levels, pulses and patterns |

Touch, RTC, haptics, IMU, frontlight, the battery gauge and SDMMC enable
automatically. Set `USE_BLOCK_DEVICE_INTERFACE=1` for SdFat's SDMMC
block-device interface and `BOARD_HAS_PSRAM`; the panel buffers live in PSRAM.

USB mass storage (`UsbMassStorage`) is opt-in with `FREEINK_CAP_USB_MSC=1`. The
S31's OTG controller has its own high-speed UTMI PHY, separate from USB
Serial/JTAG, so no PHY handoff is needed: while the drive is up, GPIO36 (the
ANA_SW analog switch) is driven low to route the USB-C port to the OTG PHY, and
high again afterwards, as the vendor does.

Not supported yet: the BH1098G Bluetooth audio module (speaker and microphone),
the 4G modem and the camera connector. The charger is left as the hardware
configures it.

## Pins

| Function | Wiring |
|---|---|
| EPD data | D0–D7 = GPIO8–15 (8-bit bus on the LCD peripheral) |
| EPD control | XCL16, XLE17, XOE18, XSTL4, MODE19, SPV35, CKV40, BORDER37 |
| TPS65185 control | Expander P0.0 VCOM_CTRL, P0.1 PWRUP, P0.2 WAKEUP, P0.7 PWR_GOOD (input) |
| Shared I²C | SDA0, SCL1, 400 kHz: expander, touch, TPS65185, gauge, charger, RTC, IMU |
| Touch | 0x38, INT GPIO5, reset on expander P1.2 |
| SDMMC | CLK24, CMD25, D0–D3 = GPIO20–23; 4-bit |
| Keys | BOOT GPIO61 → confirm; expander P1.0 volume up, P1.1 volume down, P1.7 power (all active low) |
| Frontlight | Cool GPIO6, warm GPIO7 |
| Expander outputs | P0.3 motor, P0.4 amplifier, P0.5 screen power, P1.3 power-switch pulse, P1.4 radio rail |

Expander pin names such as P1.2 mean bit 10, not ESP GPIO numbers. The panel
power line on P0.5 is shared with the camera, and touch reset on P1.2 with the
4G modem.

## Startup and power

`BoardConfig::holdPowerRails()`, the EPDiy board glue, InputManager,
HapticManager and Imu call the idempotent `metalioplus::ensureBooted()`. It
enables the I²C bus lock, powers the screen rail (P0.5) and the radio rail
(P1.4), leaves the TPS65185 asleep and gives the FT6336U a clean reset, then
waits the 300 ms the touch controller needs. The radio rail must stay on:
besides the 4G modem, Bluetooth audio module and amplifier, which the SDK does
not drive, it supplies the TPS65185, which stops answering at 0x68 when the
rail is low. The idle modem on it costs about 11 mA.

To sleep, finish display and storage work, call `display.deepSleep()`, then
`metalioplus::powerOff()`. `deepSleep()` redraws the sleep image with GC16 on
every pixel unless it was already drawn that way (a Full or Half frame, or a
16-level image drawn with `fast` false and no calibration table). As in the
vendor firmware, `powerOff()` toggles the power-switch line until the switch chip cuts power, with USB connected too; a
power-key press then cold-boots the board, so after a successful cut every wake
is a power-on reset. Plugging USB in does not turn it back on.

If `powerOff()` returns, the switch did not respond. The fallback is a deep
sleep woken by the expander's INT line (GPIO2, shared with the SC7A20H INT1):
`metalioplus::prepareKeyWake()` waits for the power key to be released, reads
the input port to release INT and reports whether INT idles high; then arm
`PowerManager::armWakeOnPins(1ULL << EXPANDER_INT_GPIO, true)` (which keeps the
pull-up powered) and call `PowerManager::deepSleep()`. If INT is held low, stay
awake with `metalioplus::waitForPowerKeyThenRestart()`. Any expander input can
pull INT, so early after a deep-sleep wake, check `metalioplus::powerKeyHeld()`
and sleep again if it is not the power key (CrossPoint does this at the top of
`setup()`).

Light sleep is not usable yet: on the ESP-IDF 6.1 snapshot in pioarduino
61.04.00-RC1 the panel's PSRAM frame buffers come back corrupted. The vendor
firmware backports S31 fixes for this (PSRAM clock handoff to XTAL before
sleep, MPLL recalibration on wake). Measured with the gauge: awake idle about
59 mA at 80 MHz with the light off; light sleep about 19 mA, measured on a
test build in which that corruption occurred, so not an available mode.

## Display

The Metalio path restores the complete official SDK-pinned EPDiy engine at
`76d3793abf81f0bf9a7c1818495cd76d7679314f`, with its full waveform directory
replaced by CloudZao's original 19-file set at `8c3359f45a3ce88080d84ea584dce69afa112ff4`.
The original and installed hashes for all 81 source files are recorded in
`libs/display/epdiy/vendor-metalio.json`. Waveform include paths are relocated;
the data and algorithms are unchanged. The library build settings match the pinned SDK dependency. Spatial GL prepares
packed rows before each scan in a temporary PSRAM frame to avoid an observed
scalar-feed underrun. Its waveform actions, phase count and band delays remain
unchanged; feeders only copy the packed rows during DMA. Preparation reuses
cached band pixels when all 256 old/new waveform actions are unchanged. New
spatial buffers start zeroed; changed bands are converted before their scan.
Horizontal band spans are calculated once per phase and preparation uses O3. INX uses `EPD_LUT_64K`,
as the official SDK driver requires for S31; the 1-KB path underruns on this panel.
INX retains its buffer/API facade and shared I2C owner.

| Request | Vendor implementation |
| --- | --- |
| Full / Half / resync | Complete GC16 |
| Fast | Preferred old 20-phase cleanup, full-frame DU coverage |
| Gray overlay | Vendor gray GL16 profile |
| Spatial text | Vendor spatial GL profile |
| Native 16-level image | Full 16-level GL16 for quality; vendor GL for fast gray requests |

The vendor engine includes the 192-row prefill, phase scheduler,
alternating feeder ownership, RISC-V LUT conversion and LCD/DMA handlers.
Every draw closes its panel power session. The facade waits for the scan before
INX resumes font/image SD and PSRAM work. The shutdown diagnostic reads TPS65185
DWNSEQ1 and waits for all configured down strobes plus 100 ms of discharge and
a 20-ms guard before returning (201 ms for default 0xE0). It logs whether the
chip's REVID/ENABLE/PG/VCOM registers and expander control inputs afterward;
these are not analog rail-voltage measurements. STV is explicitly pulled low
before the TPS rails fall; the scan preamble remains responsible for raising it
on the next draw. Longer testing still showed drift. A combined complete-bus
reinit/V3P3-cutoff trial then caused hardware power-up failures and was reverted.
The current trial parks only the completed-scan GPIO pads low, retaining all
LCD/RMT/DMA resources and the logic supply. Original pad routes reconnect before
the TPS power-up sequence, matching the vendor start order. Sleep-only resource teardown is unchanged. Long-duration
physical retention remains under test.
On the corrected reconnect-before-power build, repeated Fast/GC16/GL16 draws
succeed and the user confirms clear white throughout a full two-minute idle
test after browsing and manual refresh. This is the current validated baseline;
longer-duration and sleep retention remain separate physical checks.

Animated text-AA speed slots use the former Fast profile as the new Slow.
Slow/Normal/Fast run 45/39/34 local phases (54/48/43 scans with ten-band
staggering). Normal/Fast omit six/eleven all-neutral leading phases from the
from-white GL section, retaining every erase/gray drive action and all closing
holds. Slow matches the previous Fast table byte-for-byte. The subsequent
shorter-erase/wider-band speed trial was reverted after reported text ghosting.
Ordinary B/W Fast cleanup, per-phase scan timing and working power/GPIO shutdown
behavior stay unchanged.

Text-AA modes use the vendor 16-level GL16/spatial GL tables, rather than the
8-gray image profile, even when the native image API is called with
`fast=false`. Staging a combined grayscale base does not request a resync. A
failed Fast/AA draw reports the error and powers off, without automatically
clearing the panel or switching to GC16 on the next Fast draw. GC16 recovery
remains part of explicit full/resync sessions; startup and requested Full/Half
refreshes retain GC16. The reader's refresh policy is unchanged.

The user preferred the original mac-ganibo/epdiy `c61789a` cleanup over the
weaker original vendor DU20 and transition-only DU24 alternatives. Fast again
uses that exact 20-phase conditioning table with full-frame MODE_DU coverage:
white-ending transitions gain drive in neutral even phases, unchanged white
receives ten white pulses and unchanged black receives five black pulses.
An appended-neutral-phase trial was removed after the user reported a light-gray
texture. Fast again selects `my_waveform_conditioned_du()` with exactly the old
20 phases. There is one waveform run and no separate cleanup render. GC/GL/AA
profiles and sleep bus parking remain unchanged. The light-gray drift
and texture also occurred after manual GC16 without another refresh. With the
complete-discharge wait above installed, the user confirms the white background
stays clear for a 20-second idle observation following Fast browsing and manual
refresh, then reports very light residual haze. On the subsequent STV-idle-low
build the user confirms clear white, with the faint haze gone, after Fast
browsing, manual refresh and 30 seconds untouched. This preserves the preferred
cleanup; the diagnostic currently adds
about 0.2 seconds per completed refresh. An I2C response after the wait remains
recorded and is not interpreted as an analog rail-voltage measurement.

The first successful physical frame after boot always uses full GC16, including
a native/animated text-AA first frame, to erase the retained sleep wallpaper.
The boot flag is consumed only after success and is never rearmed by later
Fast/AA failures. Ordinary quality image requests use full GL16; they do not
select GC16 merely because `fast=false`. Boot/manual/resync cleanup remains
GC16. No separate blank-screen render is added: GC16 presents the
requested first frame directly, then subsequent text AA uses GL16/spatial GL.

Sleep stops touch/storage users before the display adapter parks the bus and
removes P05 then P14, following the current vendor's standby sequence. Physical gray
retention still needs assessment on the device; a source match does not prove
retention quality.

## Touch and keys

The FT6336U sends the same 0x02 point frame as the CST816S, so it runs that
driver's poll path in polling mode (register 0xA4 = 0, as the vendor). The
digitizer is portrait (684×1216 raw) and maps onto the landscape panel as
`x = rawY`, `y = 683 - rawX`. The second contact (registers 0x09–0x0C, ID in
YH[7:4]) feeds the shared multi-touch tracker, so `supportsMultiTouch()` is
true and its pinch, rotate and two-finger swipe classifiers run on this board
(pinch was checked on the device).

Periodic reads recover from missed interrupts and failed first reads.
`touchContactPending()` also reports the initial IRQ and held contacts so idle
loops can keep sampling promptly. The first valid sample accepts a screen
contact, including taps reported in only one sample. The vendor firmware
uses a separate touch task; synchronous consumers can still miss taps during
long main-loop stalls, even when rendering runs on another task.

The bezel keys below the glass report at raw y ≈ 1600:

- HOME (x ≈ 100) emits `wasHomeKeyPressed()`, `wasHomeKeyTapped()` and
  `wasHomeKeyLongPressed()`.
- PREV (x ≈ 200) emits `BTN_UP`; NEXT (x ≈ 300) emits `BTN_DOWN`.
- The volume keys also emit `BTN_UP`/`BTN_DOWN`; the power key is `BTN_POWER`.

## Battery and charger

The BQ27220 gauge reports percentage, voltage and charge direction. The
CX25601N charger is only read. CHG_STAT in register 0x1E bits [4:3] gives the
charging state (01 constant current, 10 constant voltage, 11 top-off). Its
VBUS_STAT field (0x1E bits [2:0]) reads 0 with USB connected, because the vendor
setup turns off D+/D- detection, so USB presence comes from register 0x1F
bit 7, which is set exactly while the cable is out. No charger datasheet is
public: the CHG_STAT and VBUS_STAT layout comes from the vendor's driver, and
the 0x1F bit was found by logging the registers across an unplug.

## Frontlight

Two LEDC channels drive the warm and cool strings at the vendor's 20 kHz,
10-bit PWM settings, over the full duty range. The percent slider follows the SDK's perceptual
curve. At neutral warmth, 0% turns both strings off, 1% requests one PWM count
per string, and 100% requests all 1023 counts per string. Moving toward warm
or cool fades the opposite string. Minimum visible output and sustained
full-brightness operation need hardware verification.
`FREEINK_FRONTLIGHT_LS` is not supported here
yet: the S31's LEDC has no RC_FAST source, and light sleep is not usable.

## Wi-Fi

At the radio's default transmit power the access point dropped the board for
missing acknowledgements (802.11 reason 34) seconds after it joined, although
it received the AP at about −40 dBm, and NTP replies went missing. The profile
caps transmit power at 15 dBm (`wifiMaxTxPower = 60`). CrossPoint also turns
modem sleep off from station start and limits the station to 802.11b/g/n;
consumers should do the same until the S31's ESP-IDF Wi-Fi driver is final.

## Verification

Checked on a physical unit with CrossPoint: panel quality and grey levels,
grayscale anti-aliasing and images, ghost-free wake, all touch corners,
two-finger pinch, bezel, volume, confirm and power keys, SD access, battery
percentage, charging state and USB presence across unplug and replug, RTC and
NTP, frontlight steps and colour (and restore after wake), vibration,
power-off and wake on battery and on USB (no boot screen on wake), auto-sleep,
a ghost-free Home after leaving a book, and Wi-Fi file transfer.

Not yet checked: the power-off fallback (`prepareKeyWake()`, the INT wake and
the `powerKeyHeld()` re-sleep), which runs only if the switch fails to cut
power; GPIO2's idle level with the accelerometer present; current while powered
off; accelerometer readings and axis orientation (CrossPoint does not use an
accelerometer without a gyroscope); the rotate and two-finger swipe gestures.
FreeInk's existing host suites pass with these changes; no host tests exist yet
for this board.

## Touch capture during UI stalls

After `begin()`, Metalio consumers can call `beginBufferedTouch()` and keep
calling `update()` and the existing gesture queries on their main thread.
The SDK task polls the controller every 10 ms through the shared I2C lock;
only the main thread decodes gestures. Capture timestamps, rather than replay
time, determine tap/hold/swipe duration. Downstream gesture timers (such as
HOME double-tap classification) must use `touchFrameTime()` rather than
`millis()`. Idle reports do not count as pending touch activity. This mode is
mutually exclusive with
`beginAsync()`, whose task owns the whole input state and exposes gesture queues.

The bounded queue holds 256 reports in PSRAM (5,120 bytes), covering at least
2.56 seconds at the nominal sample rate. The queue control structure, task
bookkeeping and 4,096-byte task stack stay in internal RAM. Only enabled
Metalio consumers allocate them. Failure returns `false` and leaves synchronous
polling available; unavailable PSRAM does not consume internal RAM as a fallback.
Overflow cancels
pending input and waits for release rather than delivering a partial gesture.

Call `discardBufferedTouch()` when changing screen ownership: queued input and
in-flight old reports are discarded, and a held contact must release before
it can act on the new screen. Regular `suppressTouchContact()` still suppresses
only the current gesture. Stop with `endBufferedTouch()` before changing the
active board or reinitializing its bus. `prepareForDeepSleep()` and destruction
also stop the sampler, allowing its last I2C transfer to finish before cleanup.

Validate short taps during a full refresh, long presses, swipes, two-contact
gestures where supported, HOME/page keys and screen transitions on hardware.
Check all four orientations, free internal heap/largest block, and task stack
headroom during repeated refreshes. Hardware bus/scheduler delays can still
miss a contact that begins and ends between successful reads.
