# Known Issues

Track all observed issues here.

## Design constraints found during bring-up

- **The Final must be sent before the anchor stops listening.** The anchor's RX
  window after its Response is about 10 ms (`UWB_RX_TIMEOUT_UUS`). The tag's
  Final delay (`UWB_TAG_FINAL_DELAY_US`) must stay well inside that window.
- **No logging between receiving the Response and transmitting the Final.** UART
  output at 115200 baud takes several milliseconds per line, which can make the
  delayed TX miss its slot (`FINAL late`).
- **IRQ is a level signal.** An uncleared status bit holds it high, so no new
  rising edge is generated. Always clear handled events (TXFRS, RX good, RX
  timeout, RX error). The 50 ms wait guard only bounds a missed edge.
- **A polling loop on the 10 ms FreeRTOS tick leaves the receiver off for part
  of each cycle.** This is why the ranging task waits on the IRQ semaphore
  instead of polling with `vTaskDelay(1)`.
- **GPIO34 is input-only and has no internal pull-up or pull-down.** The IRQ
  line is left unpulled by firmware.

## LLC board (ESP32-S3) notes

- The BU03 is hand-wired to the motor and LED strip connectors, so those
  encoders and strips are unavailable while it is connected.
- Hand-wired SPI can be marginal. If device ID reads are unreliable, lower
  `UWB_POC_SPI_CLOCK_HZ` (the code probes at 2 MHz first).
- The antenna delay (16365) was tuned on the dev boards. Recalibrate on this
  board.
- Boards with octal PSRAM (R8 modules) cannot use IO35-IO37. The BU03 pins avoid
  that range.

## Protocol limits

- **One tag + one anchor only.** The Poll is a broadcast, anchors do not filter\
  by ID, and tag and anchor share node ID 1. Two anchors would reply at the same\
  time and collide. The dashboard and position map already assume several\
  anchors, so addressing or time slots are needed first.

## Build notes

- `sdkconfig` is generated and not tracked. After `idf.py set-target`, re-enter\
  the Wi-Fi settings and set the flash size to match the module (the LLC board\
  has 16 MB).

## Open risks

- invalid or unstable device ID
- SPI mode mismatch
- reset sequencing issue (RSTN must only be pulled low, never driven high)
- IRQ wire missing or on the wrong GPIO
- RX timeout
- RX frame errors
- poor antenna orientation
- large ranging error before antenna-delay calibration (the antenna delays are
  an uncalibrated default of 16365)
- robot body obstruction
- supply droop: the module needs at least 200 mA peak at 3.3 V
