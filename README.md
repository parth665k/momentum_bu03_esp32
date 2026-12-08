# Momentum BU03 ESP32 POC

Proof-of-concept firmware that brings up the Ai-Thinker **BU03** UWB module
(Qorvo **DW3000**) from an **ESP32** over SPI and measures distance between two
boards using **double-sided two-way ranging (DS-TWR)**.

The ranging task is **interrupt-driven**: it sleeps until the DW3000 raises its
IRQ line instead of polling the status register on a timer.

## Scope

- ESP32 host MCU, BU03 over SPI
- DW3000 driver integration (Qorvo driver, vendored)
- Device ID read and DW3000 initialization
- DS-TWR ranging, **one tag + one anchor**
- IRQ-driven event handling

## Not in scope

- AT commands / BU03-Kit UART workflow
- Multi-anchor localization
- ROS / cloud / robot navigation integration
- Production antenna-delay calibration

## Requirements

- ESP-IDF **v5.5.1**, target `esp32` (dev boards) or `esp32s3` (LLC board)
- Two ESP32 boards, each wired to a BU03 (see [Wiring](#wiring))
- A 3.3 V supply that can deliver at least 200 mA peak per module

## Wiring (ESP32 dev board)

Pins are defined in `components/uwb_poc/include/uwb_poc_config.h`.

| Function | ESP32 GPIO | BU03 pin | Notes |
|---|---:|---|---|
| CSN | 5 | 17 | SPI chip select, active low |
| MOSI | 23 | 18 | |
| MISO | 19 | 19 | |
| SCLK | 18 | 20 | |
| RSTN | 27 | 3 | Driven low only, then released. Never drive it high |
| IRQ | 34 | 22 | **Required.** Input-only GPIO, no internal pulls |
| VDD / VCC | 3.3 V | 5, 6, 7 | Supply must support >= 200 mA peak |
| GND | GND | 8, 16, 24 | Common ground with the ESP32 |
| WAKEUP | GND | 2 | Ground it if unused |

See [`docs/pin_mapping.md`](docs/pin_mapping.md) for details. Keep the ceramic
antenna area free of metal (see section 6.5 of the BU03 specification).

## Wiring (LLC board, ESP32-S3)

The pins are selected automatically when the target is `esp32s3`. The BU03 is
hand-wired to the motor and LED strip connectors. See the LLC section of
[`docs/pin_mapping.md`](docs/pin_mapping.md) for the full table and warnings
(motor connector pins 1 and 6 carry up to 12 V).

## Build and flash

```bash
idf.py set-target esp32      # ESP32 dev board
# or
idf.py set-target esp32s3    # LLC board
idf.py build
idf.py -p <PORT> flash monitor
```

`set-target` regenerates `sdkconfig` (not tracked by git), so re-enter the Wi-Fi settings in
`idf.py menuconfig` (UWB report) on the anchor after switching. Set the flash
size in menuconfig to match your module if the build complains.

On Windows, open an ESP-IDF PowerShell first, for example `COM5`:

```powershell
idf.py -p COM5 flash monitor
```

Exit the monitor with `Ctrl+]`.

## Role selection

Flash one board as **tag** and the other as **anchor**. Set the role in:

```text
components/uwb_poc/include/uwb_poc_config.h
```

```c
#define UWB_POC_DEFAULT_ROLE UWB_ROLE_TAG      // or UWB_ROLE_ANCHOR
```

Build and flash once per board, changing the role between builds. Both boards
must use the same PHY settings (the defaults below).

## Default configuration

| Setting | Value |
|---|---|
| Channel | 5 |
| Data rate | 6.8 Mbps |
| Preamble length / PAC / code | 64 / 8 / 9 |
| SPI clock | `UWB_POC_SPI_CLOCK_HZ` (2 MHz during init) |
| TX / RX antenna delay | 16365 each (tuned on dev boards, recalibrate per board) |

## How ranging works

1. **Poll**: the tag transmits a Poll and the radio switches to RX automatically.
2. **Response**: the anchor receives the Poll and replies immediately.
3. **Final**: the tag schedules a delayed Final transmission carrying its three
   timestamps. The anchor receives it and computes the time of flight:

   `ToF = (Ra * Rb - Da * Db) / (Ra + Rb + Da + Db)`

   Distance = ToF x speed of light. Results outside 0-200 m are rejected, and a
   result is treated as stale after 200 ms.

Timing constants (in `components/uwb_poc/source/uwb_poc_ranging.c`):

| Constant | Value | Meaning |
|---|---|---|
| `UWB_RX_TIMEOUT_UUS` | 10000 | Hardware RX timeout (about 10 ms) |
| `UWB_RX_AFTER_TX_DELAY_UUS` | 150 | RX turn-on delay after a TX |
| `UWB_TAG_FINAL_DELAY_US` | 5000 | Delay from Response RX to Final TX |
| `UWB_RANGE_WAIT_MAX_MS` | 50 | Safety timeout on the IRQ wait |

**Keep logging out of the path between receiving the Response and transmitting
the Final.** The UART is slow enough to make the delayed transmission miss its
slot.

## Interrupt-driven design

- BU03 pin 22 (DW3000 GPIO8/IRQ) is routed to `UWB_POC_PIN_IRQ` (GPIO34 on the
  dev board, GPIO7 on the LLC board) with a rising-edge interrupt.
- The DW3000 raises IRQ for TX done, RX good frame, RX timeout and RX error.
- The ISR only gives a binary semaphore. All SPI access and status clearing
  happen in the ranging task.
- The task reads `SYS_STATUS_LO` before sleeping, so an event that has already
  happened is never missed.
- IRQ is a level signal: an uncleared status bit holds it high, so no new edge
  arrives. The firmware clears each handled event, and the 50 ms wait guard
  bounds any miss.
- If the radio stops responding, the task forces the transceiver off and clears
  events. After 3 consecutive failures it resets and reconfigures the chip.

More detail: [`docs/interrupt_driven_ranging.md`](docs/interrupt_driven_ranging.md).

## Bring-up gates

1. **Device ID**: a successful SPI read of the DW3000 ID.

   ```text
   UWB_POC_CONFIG: DW3000 device ID read: 0xdeca0302
   ```

2. **IRQ**: the interrupt is installed.

   ```text
   UWB_PORT_IRQ: IRQ interrupt initialized GPIO=<34 or 7> edge=positive
   ```

3. **DS-TWR**: the anchor prints a distance and `range_ok` increases.

   ```text
   UWB_RANGE: range tag=<id> anchor=<id> distance=<x.xx> m
   ```

## Reading the diagnostics

Both boards print a line once per second:

```text
Diag: dev=0xdeca0302 state=2 role=<0|1> tx=.. rx_ok=.. rx_to=.. rx_err=.. range_ok=.. range_bad=..
```

`role` is 0 for the tag and 1 for the anchor.

| Field | Meaning |
|---|---|
| `tx` | Frames transmitted |
| `rx_ok` | Good frames received |
| `rx_to` | RX timeouts |
| `rx_err` | RX errors or unexpected frames |
| `range_ok` / `range_bad` | Valid / invalid range results |

`Range: not valid yet` only means no distance has been computed. Only the
**anchor** produces distances, so the tag keeps printing it even when ranging
works.

## Troubleshooting

| Symptom | Likely cause |
|---|---|
| Device ID read fails | SPI wiring, RSTN, WAKEUP not grounded, or an unstable 3.3 V supply |
| `Brownout detector was triggered` | 3.3 V rail dropping (check supply, shorts, BU03 start-up current). Do not disable the detector |
| `TX done wait timeout`, or repeated 50 ms waits | IRQ wire missing or on the wrong pin (BU03 pin 22 to `UWB_POC_PIN_IRQ`) |
| `radio stuck #N` | The recovery path ran. Check the supply and the IRQ wire |
| Tag `rx_to` keeps rising, anchor `rx_ok` stays 0 | Anchor not running, antenna problem, or PHY mismatch between boards |
| `FINAL late` | The delayed TX missed its slot. Remove logging in that path or raise `UWB_TAG_FINAL_DELAY_US` |
| `BAD RESP` / `BAD FINAL` | Sequence number or frame mismatch between the two boards |
| Distance has a constant offset | Antenna delay not calibrated (`UWB_POC_TX_ANT_DLY` / `UWB_POC_RX_ANT_DLY`) |

Track further findings in [`docs/known_issues.md`](docs/known_issues.md).

## DW3000 driver integration

The Qorvo-compatible DW3000 driver is vendored under
`components/dw3000_driver/upstream`. The Momentum adapter binds the driver
probe interface to `components/uwb_port`.

Integration entry points:

- `components/dw3000_driver/CMakeLists.txt`
- `components/dw3000_driver/source/dw3000_momentum_port.c`
- `components/uwb_poc/source/uwb_poc_config.c`
- `components/uwb_poc/source/uwb_poc_ranging.c`

Keep raw `dwt_*` usage inside `components/uwb_poc` and `components/uwb_port`.
`main/app_main.c` must only use the public `uwb_poc` API.

## Documentation

- [`docs/pin_mapping.md`](docs/pin_mapping.md): wiring
- [`docs/interrupt_driven_ranging.md`](docs/interrupt_driven_ranging.md): IRQ design
- [`docs/bringup_checklist.md`](docs/bringup_checklist.md): bring-up checklist
- [`docs/ranging_test_plan.md`](docs/ranging_test_plan.md): test plan
- [`docs/known_issues.md`](docs/known_issues.md): known issues
