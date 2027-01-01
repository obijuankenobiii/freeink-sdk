# Testing FreeInk SDK

Run these commands from the repository root. Host tests use production code
with desktop adapters or hardware stubs; they do not require a device or PlatformIO.
You need a C/C++ compiler with C++17 support, Python 3, and a POSIX shell.

## Serial transport

```sh
python3 libs/hardware/BoardConfig/test/host/run_serial.py
```

Checks that native USB Serial/JTAG output is serviced without a blocking flush,
and that UART, TinyUSB, Sticky's UART bridge, and simulator builds remain no-ops.
Device tests must also verify timely acknowledgements and intact transfer data.

## Paper Mono bring-up

```sh
python3 libs/hardware/BoardConfig/test/host/run_papermono_boot.py
```

Runs `PaperMonoBoard.h` against a model PMIC and IO expander. An expander that
misses its first probes after a PMIC restart must still come up within the boot
wait, whichever manager starts first. A failed setup must stay cached, so no rail
in use is switched off later, and the power button must keep working. A failed
expander read or mode write must not leave the touch controller in reset.

## UI, books, credentials, and input

```sh
sh libs/ui/FreeInkUI/test/host/run.sh  # runs twice: without and with FREEINK_UI_GRAY16
sh libs/book/FreeInkBook/test/host/run.sh
sh libs/book/ContentProtection/test/host/run.sh
sh libs/hardware/InputManager/test/host/run.sh
sh libs/hardware/InputManager/test/host/run_metalio.sh
sh libs/hardware/InputManager/test/host/run_metalioplus_touch.sh
sh libs/hardware/InputManager/test/host/run_buffered_touch.sh
sh libs/hardware/InputManager/test/host/run_papermono.sh
sh libs/hardware/HapticManager/test/host/run.sh
```

The Paper Mono input suite disables touch and models PMIC click reports. It checks
that delayed polling does not lengthen clicks and that two-button Power chords
retain their hold duration, including clicks that overlap a chord.

The book suite also needs `zip`. It uses `sips` or ImageMagick's `convert` for
JPEG fixtures and optionally Pillow for progressive JPEG fixtures; the related
checks skip when those converters are unavailable. It builds layout tests for
the default, SMALL, and LARGE memory profiles. Build outputs go under the system
temporary directory.

## Progressive JPEG

```sh
python3 libs/assets/ProgressiveJpeg/test/host/run.py
```

Needs Pillow, `cjpeg` and `djpeg`. Decodes generated progressive JPEGs (4:2:0,
4:2:2, 4:4:4, grayscale, restart intervals, odd sizes) and compares the luma
with `djpeg -grayscale`; also checks that baseline files are refused and that
a truncated stream decodes without failing. Set `PJ_EXTRA_JPEGS` to a
colon-separated list of files to check real-world images too.

## Battery gauge

```sh
sh libs/hardware/BatteryMonitor/test/host/run.sh
```

Compiles `BatteryMonitor` and the real X3 board profile against a model BQ27220
that holds the Design Capacity load to TRM SLUUBD4A 6.1: key timing, CONFIG
UPDATE, checksummed Data Memory writes, and the X3's block re-select. Every
refused I2C transaction must still leave the gauge out of CONFIG UPDATE and
sealed, and the next start must finish the load. It also compiles the EEGO A4
profile against a model CW2015: the battery-profile check and upload sequence,
the voltage and percentage conversion, and the ADC fallback when no gauge
answers.

The battery suite also covers Picco's SGM41562 status as a single register
snapshot, three-conversion ADC median, charging endpoint and completion state,
and the allocation-free `BatteryEstimate` presentation filter. The estimator
checks include unplug settling, low-voltage correction, failed samples, sleep
reconciliation and retained-state validation.
The flash-at-near-full regression covers a 4.340 V cell still reporting active
charging: its stock voltage estimate can reach 100% without inventing charger
completion. Lower voltage held on USB alone does not become full over time.
These are model checks; actual voltage calibration, charge termination and power
usage still need a Picco.

## Motion sensors

```sh
sh libs/hardware/Imu/test/host/run.sh
```

Compiles `Imu` with the Metalio EInk4 profile against a model SC7A20H (and
the QMI8658 and LSM6DS3 scaling), once more with `FREEINK_CAP_IMU=0`, and with
the Paper Mono profile against a model BMI270: `begin()` must only identify
the part, the first `wake()` or `read()` must stream the whole configuration
file through the INIT window in order with a longer bus timeout, a warm part
must skip the upload, and the board's axis flips apply. The model does not run
the configuration file, so the sensor's data path still needs a device.

## Fonts

```sh
sh libs/font/FreeInkFont/test/host/run.sh
sh libs/font/FreeInkFont/test/host/run_ligature.sh
sh libs/font/FreeInkFont/test/host/run_gpos.sh
```

Covers `FtFont::RenderOptions` (every `HintingMode` plus monochrome) against a
real bundled font, plus a minimal build with none of the three
`FREEINK_FONT_ENABLE_*` flags set to confirm existing consumers see no change
in output and unsupported requests are reported rather than silently degraded.

Covers `FtFont::ligature()`/`ligatureGlyphId()` (GSUB-based) against a real
bundled font: exact-value assertions for the five standard Latin ligatures,
the codepoint-vs-glyph-ID contract boundary, deinit()/re-init cache
invalidation, and a null-pointer safety check on `Gsub::LigatureGlyphId`.

The GPOS suite covers pair formats and extension lookups, GDEF-based LookupFlag
filtering (glyph classes, mark attachment classes, and mark filtering sets), and
truncated/corrupt tables under ASan/UBSan. It checks resident and streamed kerning,
the combined GPOS/GDEF stream budget, and cache release/reinitialization.

## BLE HID host

```sh
sh libs/network/BleKeyboardHost/test/host/run.sh
```

Compiles `BleKeyboardHost` with `FREEINK_CAP_BLE_HID_HOST=1` against a fake
NimBLE and FreeRTOS layer, with the connection task on a real thread. Covers
report decode into key events, auto-reconnect, scanning and teardown order.
The fake has no radio, so pairing, link timing and memory use still need a
device.

## Frontlight driver

```sh
sh libs/hardware/FrontlightManager/test/host/run.sh
```

Compiles the Picco frontlight backend and real board profile against a register
model with a wake-settling interval. Covers the first nonzero brightness write,
off/on level restoration, warm/cool channels, slider updates without repeated
wake delays, and retry after a failed wake transaction. Sweeps brightness in both
directions at all 101 warmth settings, checking fine PWM steps, minimum and maximum
output, disabled channels at zero PWM, and restoration after off/on. Physical light
output and the actual controller settling time still require a device check.

## Display drivers

```sh
python3 libs/display/FreeInkDisplay/test/host/run_bus.py
python3 libs/display/FreeInkDisplay/test/host/run_pro.py
python3 libs/display/FreeInkDisplay/test/host/run_uc8279.py
python3 libs/display/FreeInkDisplay/test/host/run_uc8279c_a4.py
python3 libs/display/FreeInkDisplay/test/host/run_uc8253_power.py
python3 libs/display/FreeInkDisplay/test/host/run_picco.py
python3 libs/display/FreeInkDisplay/test/host/run_e1001.py
python3 libs/display/FreeInkDisplay/test/host/run_epdiy_handoff.py
python3 libs/display/FreeInkDisplay/test/host/run_epdiy_vendor_du.py
python3 libs/display/FreeInkDisplay/test/host/run_epdiy_submission.py
python3 libs/display/FreeInkDisplay/test/host/run_epdiy_window.py
python3 libs/display/epdiy/test/host/test_fast_du_closure.py
python3 libs/display/epdiy/test/host/test_fast_du24.py
python3 libs/display/epdiy/test/host/test_fast_du_vendor.py
python3 libs/display/epdiy/test/host/test_fast_du_conditioning.py
python3 libs/display/epdiy/test/host/test_fast_white_repeat.py
python3 libs/display/epdiy/test/host/test_lcd_idle_pads.py
python3 libs/display/epdiy/test/host/test_animation_speed.py
```

These compile production drivers against recording buses. The Pro suite also
compiles the facade in single- and dual-buffer modes, checks every concrete driver
header against the shared interface, and verifies selected controller identity
independently of board metadata. The Picco suite builds the
SSD1677/SSD2677 drivers as a Picco and as a Sticky, including each board's
bit-banged panel probe. The checks cover transfer
sequences, grayscale uploads, refresh lifecycle, and power-state behavior for
the drivers included in each harness.

The EPDiy adapter suites exercise the production refresh planner, scan-complete
handoff, native frame handling, vendor waveform calls, power-off, CPU restoration,
error recovery and final sleep ordering. The window suite checks bounded native
conversion, retained grays, odd bit/nibble edges, repeated updates, unchanged and
invalid inputs, staged-base cancellation and fallback policies. It also checks
facade baseline updates in dual-buffer mode and shadow invalidation in single-
buffer mode. Metalio window requests retain the full-height gate scan with
dirty-pixel DU masks; the vendor-call test must not route them through cropped
row-start scanning. Physical retention and concurrent audio still need device checks.
The handoff suite runs the production Fast draw and shutdown worker on two real
host threads. The complete scan still runs before return; only the unchanged
power-off/discharge is deferred. It checks 25 cycles, native frame ownership,
task-owned mutexes, next-frame and sleep joins, no duplicate completion, boot,
Full, failed Fast and blocking fallbacks, plus semaphore/task/PM-lock failures.
No-light-sleep protection spans the handoff when power management is enabled.
The worker has a 6 KiB internal task stack and is confined to the EPDiy driver;
other display backends allocate no worker. This can overlap host rendering/input
with discharge, but does not shorten the waveform or the physical power cycle.
The waveform/packing suites compile
actual vendor routines under ASan/UBSan and check every DU transition, all GC16
packing combinations, GL white-tick preservation and all recovery-clear abort
points. `test_vendor_source.py` checks all 81 installed files (62 SDK engine and 19 CloudZao waveform files) against the pinned
vendor manifest and confirms that local timer paths are absent. The conditioning
suite checks the selected Fast table against a frozen hash of the original
mac-ganibo/epdiy c61789a table; GC/GL/AA profiles remain separate.
A Fast-only bounded-paper diagnostic preserves all 255 other transitions
from that preferred table and uses four white-to-white pulses at 12/14/16/18
instead of ten. Its
suite checks every action, both device flags, immutable AA reference, cached
PSRAM allocation and allocation-failure fallback. It does not establish that
white reinforcement causes the physical drift.
The AA speed suite checks the native two-transition waveform, pulse counts,
16 target sequences and neutral release scans; original source tables reproduce
the frozen animation hash. Spatial packing checks dense, text-like and all-white
input against the scalar waveform across all speeds, both axes/directions,
release scans and panel-size repeated/reversed frames. Dense, sparse and white
patterns remain covered after reverting the white-block packing shortcut: it
passed scalar equivalence and improved timing but the user reported minor gray
drift. Equal pixel actions do not establish equal physical retention when real
phase cadence changes. Device timing and optical checks remain required.
The scalar rollback was rejected for latency. The current trial restores fast
white-word/block packing while disabling XOE between physical spatial scans.
The frame-output test checks production GPIO hook, scan-end/abort ordering,
late-IRQ idempotence and both start sites. The board hook uses only an ISR-safe
GPIO register write. No ISR I2C/locks/delays or waveform changes are introduced.
Only Metalio spatial GL enables it. Parallel cached spatial packing is compared
against scalar output and sequential preparation for every tested phase, axis,
direction and dense/sparse/white pattern, with two actual host threads. Workers
claim cache-line-aligned row tiles; a delayed-worker case lets the other worker
pack the entire frame. The job test checks the production
prep/scan barrier and both timeout owners. Tests do not establish retention;
device speed, gray stability and AA appearance remain required.
The submission and vendor-call checks cover native/overlay text AA with quality
flags, staged grayscale cancellation, and failed Fast/AA draws: none may append
an automatic clear/GC16 pass or promote the following Fast draw to GC16.

Additional checks:

```sh
python3 libs/display/epdiy/test/host/test_vendor_source.py
python3 libs/display/epdiy/test/host/test_s31_transitions.py
python3 libs/display/epdiy/test/host/test_spatial_prepared.py
python3 libs/display/epdiy/test/host/test_balanced_feed.py
python3 libs/display/epdiy/test/host/test_balanced_validation.py
python3 libs/display/epdiy/test/host/test_frame_output.py
python3 libs/display/epdiy/test/host/test_spatial_jobs.py
python3 libs/display/epdiy/test/host/test_spatial_memory.py
python3 libs/display/epdiy/test/host/test_queue_lease.py
python3 libs/display/epdiy/test/host/test_single_clear.py
python3 libs/display/epdiy/test/host/test_same_color.py
python3 libs/hardware/MetalioPlusBoard/test/host/run_vendor_sleep.py
python3 libs/hardware/MetalioPlusBoard/test/host/run_idle_diagnostics.py
```

The balanced-feed test runs production row-claim helpers, ring-queue operations
and ISR reads in a discrete-event scan model. It checks exact row order, bounded
fixed prefill and shared post-start ownership. Synthetic asymmetric-load cases
reproduce fixed-ownership underruns and complete with shared claims, while real
aggregate overload still fails. These load profiles are test scenarios, not
measurements of hardware timing. Device speed, input and retention remain required.
The vendor adapter check requires balanced feeding for animated AA in both axes,
both directions and all three speeds, while preserving its waveform and shutdown
calls. Full-quality GL16 images also require balanced feeding: dense cached
wallpapers can otherwise empty one FIFO while the other has rows waiting, aborting
the scan and triggering the consumer's slow image-decode fallback. Boot GC16
and plain Fast retain their existing routing. This keeps these gray paths on
the same shared-row policy as non-animated AA when one feeder's core is busy.
The draw-entry test exercises the production request validator too: spatial and
balanced flags may be combined, while cropped, offset, windowed and incorrectly
packed balanced requests remain rejected.
The spatial-memory test compiles production allocation and release for Metalio
and generic targets, checking LUT reset on reuse, no heap fallback for the
Metalio hot tables, dimension bounds, and frame-allocation failure cleanup.
On S31, verify the linked/live hot-table pointers are in HP SRAM (`0x2f…`),
not LP SRAM (`0x2e…`); both satisfy the broad internal-memory capability.
The spatial pixel test also runs production tile dispatch with a delayed second
worker, comparing all output pixels across speeds,
axes, directions and neutral release phases. These checks preserve unchanged
bands but do not establish physical performance or retention.

The Metalio queue-lease test compiles the production allocator, queue operations
and update-entry rollback. It checks no retained idle scan rows, 100 complete
lease cycles, exact row data through ring wrap, either queue allocation failing,
cleanup/recovery and release ordering after callbacks/output stop and feeder
joins. Real-device checks must include repeated Fast/AA updates with audio and
internal free-heap readings while idle and during refresh.

The idle-diagnostic test checks read-only PMIC/expander/GPIO snapshots at
15/60/180 seconds after a draw, nonblocking display-lock acquisition, per-draw
schedule reset and failed-read behavior. These are software state/readbacks,
not physical rail measurements or a gray-retention test.

The Metalio board shutdown test covers full discharge and all-low pad parking
before panel-logic cutoff, retained LCD/RMT resources across 25 restart cycles,
logic restoration and pad reconnect before HV, failed read/write and live-rail
guards, repeated power-off and sleep-only resource teardown.

Source and host verification do not establish physical gray retention. A real
Metalio build and serial/device validation are also required.

For the board-profile and display-probe regression test, follow the
[XteinkDetect host instructions](../libs/hardware/XteinkDetect/test/host/README.md).

## Validation limits

Host suites cover only the code and configurations each harness compiles. Run
consumer firmware builds for affected device and capability combinations, then
validate relevant refresh quality, peripheral behavior, and sleep/wake on hardware.
This SDK supplies sample PlatformIO configurations; firmware entry points belong
to the consumer project.

When checking dead code, distinguish private implementation details from public
SDK APIs. A public method, board profile, compatibility wrapper, or capability-gated
driver can have no in-repository callers and still be used by downstream firmware.
Check references across all configurations before removing internal symbols, and
exclude vendored dependencies and generated assets from routine source cleanup.

## SecureNet bulk transfers

```sh
sh libs/network/SecureNet/test/host/run.sh
WOLFSSL_INTERNAL_SOURCE=/path/to/Arduino-wolfSSL/src/src/internal.c \
  python3 libs/network/SecureNet/test/host/test_record_reservation.py
```

The shell suite exercises HTTP control flow with scripted transports, including
reservation timing after the request, cancellation, and resumed transfers. The
Python harness compiles the production reservation/stop methods and the
consumer's pinned wolfSSL buffer functions with a bounded allocator, sanitizers,
and competing clients. It requires the consumer's verified input-retention and
empty-buffer-release patches. It covers both allocation failure before the fix
and retained medium/full records afterward; it does not perform TLS handshakes
or measure device heap. Consumers without `FREEINK_WOLFSSL_RETAIN_INPUT_BUFFER`
use ordinary on-demand record growth without proactive reservation. Reservations
use wolfSSL's own connection-owned buffer and allocator, with no global allocator
replacement or cross-client loan.

## Streaming JSON previews

```sh
sh libs/network/JsonSax/test/host/run.sh
```

Checks optional bounded string prefixes, unchanged default overflow handling,
continued parsing after long strings, and rejection of oversized keys under ASan/UBSan.

## Buffered Metalio touch

`run_buffered_touch.sh` compiles both Metalio profiles with ASan/UBSan. It
captures controller samples independently of UI updates and checks 1.2-second
UI stalls, ordered taps, original gesture timestamps, swipes/holds, single-sample
taps, bezel keys, overflow cancellation, screen-transition discard,
internal/PSRAM allocation failure, allocation placement, cleanup, and sampler
start/stop. The desktop task/queue adapters
cannot prove ESP32 scheduling, I2C contention or stack headroom.

## OPDS authentication

```sh
sh libs/network/Opds/test/host/run.sh
```

Requires host Expat headers and library. Runs the production OPDS client and
parsers with a scripted transport under ASan/UBSan. Covers guest-view catalogs
that need the login sent first, protected acquisitions, Basic challenge headers
and OPDS documents, rejected credentials, OAuth login/refresh (including after
a rejected first Basic), and cross-origin challenge rejection. Device
tests must still verify the consumer's download retry, cancellation, and heap.

## SD save recovery and USB Drive

```sh
sh libs/hardware/SDCardManager/test/host/run.sh
sh libs/hardware/UsbMassStorage/test/host/run.sh
```

The SD suite interrupts every save mutation and injects short writes, failed
sync/close, failed publication and failed recovery. It checks the previous
contents, unrelated files and successful retry. Its in-memory filesystem models
individual operations, so power interruption inside FAT sector updates still
requires device validation.

The USB suite runs production callbacks with a model card and USB stack. It
checks partial-sector writes and one multi-sector device call plus one checked
sync for each aligned write buffer. Invalid ranges and read/write/sync failures
latch `IoError` and reject subsequent I/O until a successful end/begin cycle.
It also checks failed-eject and shutdown retry, host suspend, teardown concurrent
with an active write, and rejection of a changed card capacity with restart
guidance followed by successful matching-capacity retry. Late callbacks must be
rejected before touching the card.

The checked write sync is retained because Arduino USBMSC exposes no
SYNCHRONIZE CACHE callback. Current SDCardManager transports use shared SPI
(which already stops each multi-sector write) or synchronous SDMMC, making this
sync a no-op. A future dedicated-SPI or buffered block device must finish each
USB write buffer before acknowledging it; deferring sync until eject would
weaken the write-through contract. Eject and teardown also check sync before
releasing storage ownership.

Real-device checks must include host sleep/resume, clean eject, slow writes and
SPI/SDMMC card flush failures.

The INX Metalio native-page regression suites also verify that tight window
inversion uses the window byte count, and check the consumer's full-panel to
window cropping and single-commit text/image composition. Run
`test/metalio_gray16_page/run.py` and `pipeline.py` from the INX repository.
