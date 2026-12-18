# Momentum BU03 ESP32 POC

Firmware and dashboard for measuring distance with the Ai-Thinker **BU03** UWB
module (Qorvo **DW3000**) on an **ESP32** over SPI, using **double-sided
two-way ranging (DS-TWR)**. The anchor polls, the tag computes every range and
reports it over Wi-Fi to a laptop dashboard, and the dashboard can calibrate the
antenna delay live.

Two boards are supported: a plain ESP32 dev board and the LLC board (ESP32-S3).

```text
  anchor --UWB--> tag --Wi-Fi UDP 4210 (JSON)--> dashboard/server.py --WebSocket--> browser
                   ^                                       |
                   +------ Wi-Fi UDP 4211 (commands) ------+
```

The ranging task is **interrupt-driven**: it sleeps until the DW3000 raises its
IRQ line instead of polling the status register on a timer.

## Status

- **Working (reported by the author, 2026-12-10):** the anchor polls, the tag
  computes the distance and reports it over Wi-Fi, and the dashboard shows it.
- **Not yet verified after the role change:** live delay calibration from the
  dashboard (the controller now runs on the tag), long-run stability, and the
  antenna delay on the LLC board (the default 16365 was tuned on the dev boards).
- **Two anchors (ESP32-C3 SuperMini):** implemented, not yet built or tested on
  hardware.
- **Not supported:** more than one tag in firmware (see
  [`docs/known_issues.md`](docs/known_issues.md)).

**Roles changed compared with earlier versions.** Before this change the tag
sent Poll and Final and the anchor computed and reported the distance. Now the
anchor sends Poll and Final and the **tag** computes and reports. Firmware from
the two versions does not interoperate, so flash both boards from the same
version.

## Scope

- ESP32 / ESP32-S3 host MCU, BU03 over SPI
- DW3000 driver integration (Qorvo driver, vendored)
- DS-TWR ranging, **one tag + up to 8 anchors** (default 2), tag asks each in turn
- IRQ-driven event handling
- Wi-Fi UDP reporting from the tag to a laptop dashboard (the anchor has no Wi-Fi)
- Live antenna-delay calibration started from the dashboard

## Not in scope

- AT commands / BU03-Kit UART workflow
- Multi-tag ranging
- ROS / cloud / robot navigation integration
- A production calibration process (calibration is done per board, by hand, from the dashboard)

## Requirements

- ESP-IDF **v5.5.1**, target `esp32` (dev boards) or `esp32s3` (LLC board)
- Two boards, each wired to a BU03 (see [Wiring](#wiring-esp32-dev-board))
- A 3.3 V supply that can deliver at least 200 mA peak per module
- For the dashboard: Python 3 on a laptop on the same 2.4 GHz Wi-Fi network as the tag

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

On Windows, open an **ESP-IDF PowerShell** first (a normal PowerShell does not
have `idf.py`), then for example:

```powershell
idf.py -p COM5 flash monitor
```

Exit the monitor with `Ctrl+]`. Set the flash size in menuconfig to match your
module if the build complains.

Notes when switching boards:

- `idf.py set-target esp32s3` (LLC board) or `esp32` (dev board) regenerates
  `sdkconfig` and saves the old one as `sdkconfig.old`. Re-check the flash size
  and, on the tag build, the Wi-Fi settings.
- If `set-target` says the target is "not consistent with target ... in the
  environment", the shell has `IDF_TARGET` set. Clear it for this session with
  `Remove-Item Env:IDF_TARGET` and run `set-target` again.
- If `fullclean` says the `build` folder is not a CMake build directory, delete
  the `build` folder manually and run `set-target` again.

### Wi-Fi settings and secrets

`sdkconfig` is generated per target and is **not tracked by git**. Keep your own
Wi-Fi details in a git-ignored file so they survive `idf.py set-target`:

1. Copy `sdkconfig.defaults.local.example` to `sdkconfig.defaults.local`.
2. Fill in your network:

   ```text
   CONFIG_UWB_REPORT_WIFI_SSID="your-network-name"
   CONFIG_UWB_REPORT_WIFI_PASSWORD="your-password"
   ```

3. Run `idf.py set-target ...` and build. The file is applied automatically
   whenever `sdkconfig` is generated (see `CMakeLists.txt`).

Shared settings belong in `sdkconfig.defaults`. Never commit
`sdkconfig.defaults.local` or `sdkconfig`.

The remaining settings are under **UWB report (Wi-Fi to dashboard)** in
`idf.py menuconfig`:

| Setting | Default | Notes |
|---|---|---|
| Wi-Fi SSID / password | `myssid` / empty | 2.4 GHz network only |
| Dashboard server IPv4 address | `192.168.1.16` | The laptop's Wi-Fi IPv4 address (`ipconfig` on Windows). Change it to yours |
| Dashboard server UDP port | 4210 | The tag sends reports here |
| UDP port the tag listens on for dashboard commands | 4211 | Must match `--cmd-port` of `dashboard/server.py` |

## Anchors (ESP32-C3 SuperMini)

Pins: MOSI 6, MISO 5, SCLK 4, CSN 7, RSTN 10, IRQ 3. Build with
`idf.py set-target esp32c3`, then pick the node in `uwb_poc_config.h` (see below).

## Role selection

Flash one board as **tag** and the others as **anchors**. Set what the board is
in:

```text
components/uwb_poc/include/uwb_poc_config.h
```

```c
#define UWB_POC_NODE UWB_NODE_TAG      // or UWB_NODE_ANCHOR1, UWB_NODE_ANCHOR2
```

Role and node id follow from that one line (tag id 1, anchors 1 and 2). The tag
ranges two anchors.

Build and flash once per board, changing `UWB_POC_NODE` between builds. Both boards
must use the same PHY settings (the defaults below). Only the **tag** joins
Wi-Fi.

| | Anchor (`UWB_ROLE_ANCHOR`) | Tag (`UWB_ROLE_TAG`) |
|---|---|---|
| UWB frames | Sends Poll and Final, receives Resp | Receives Poll and Final, sends Resp |
| Computes distance | No | **Yes** |
| Wi-Fi and dashboard link | No | **Yes** (UDP 4210 out, 4211 commands in) |
| Delay calibration | Follows the delay the tag sends in Resp | Controller: tunes its own delay and the anchor's |
| Radio | Mostly transmits, polls continuously | Stays in receive until a Poll arrives |
| Needs Wi-Fi settings in its build | No | Yes |

## Dashboard

After every range attempt the tag sends one JSON UDP packet to the laptop.
Run the server on the laptop:

```bash
cd dashboard
pip install -r requirements.txt
python server.py
```

Open <http://localhost:8080>. On Windows, allow Python through the firewall for
UDP 4210. Nothing is simulated: an anchor appears when the tag first reports a
range to it and shows OFFLINE when that stops. Server options: `--udp-port` (default 4210),
`--http-port` (8080), `--cmd-port` (4211).

What the page shows:

- **Anchor cards**: live distance, packet rate, lost packets, ok / bad counts and
  the IP of the tag that reports it. Anchor 1 is always enabled; anchors 2 and 3 are switched on
  and off with the buttons at the top.
- **Average distance**: mean, spread, min / max and sample count over a
  selectable window (0.25, 0.5, 1, 2 or 5 s). The default 0.25 s keeps the lag
  small for a robot moving at 0.8 m/s.
- **Position map**: type each anchor's real x / y (metres, one common origin).
  Two anchors give two mirror-image candidate points, three or more give one
  position.
- **Distance history**: the last 30 seconds per anchor.
- **Delay calibration**: opens in a popup from the header button, so the delay
  controls are only touched when you want to correct the values.

Packet fields (one JSON object per datagram): `anchor`, `tag`, `seq`, `dist`
(null when the exchange failed), `range_ok`, `range_bad`, `dly_a`, `dly_t`,
`cal`, `target`, `cal_avg`. More detail in
[`dashboard/README.md`](dashboard/README.md).

Good tag log lines:

```text
UWB_REPORT: Wi-Fi started, joining "<ssid>"
UWB_REPORT: listening for dashboard commands on UDP 4211
UWB_REPORT: got IP <board ip>, sending to <server ip>:4210
```

## Antenna delay calibration

Uncalibrated boards show a constant distance offset. To fix it:

1. Place the tag at a distance you measured yourself.
2. Click **Delay calibration** on the dashboard, type the true distance for the
   anchor and press **Set**.
3. The tag compares its measured average (batches of 40 valid samples) with
   the true distance and adjusts its own antenna delay and the anchor's by the same
   total amount until the error is under 8 mm (status **Locked**). It retunes
   only if the error later grows past 20 mm.
4. Press **Stop** to freeze the delays. Each node's value is saved in flash
   (NVS) once locked and reused after a reboot.

Delays are limited to 15000-18000 (status **Delay limit reached** if it hits
that). Only the sum of the two delays changes the distance, so the tag keeps
the two values equal. The delay columns on the dashboard are read-only. The
tag listens for the command on UDP 4211 and accepts it only from the
dashboard server IP set in menuconfig.

## Default configuration

| Setting | Value |
|---|---|
| Channel | 5 |
| Data rate | 6.8 Mbps |
| Preamble length / PAC / code | 64 / 8 / 9 |
| SPI clock | `UWB_POC_SPI_CLOCK_HZ` (2 MHz during init) |
| TX / RX antenna delay | 16365 each by default, replaced by the calibrated value saved in flash |

## How ranging works

1. **Poll**: the anchor transmits a Poll and the radio switches to RX automatically.
2. **Response**: the tag receives the Poll and replies immediately.
3. **Final**: the anchor schedules a delayed Final transmission carrying its three
   timestamps. The tag receives it and computes the time of flight:

   `ToF = (Ra * Rb - Da * Db) / (Ra + Rb + Da + Db)`

   Distance = ToF x speed of light. Results outside 0-200 m are rejected, and a
   result is treated as stale after 200 ms.

Which node measures what: the anchor measures `Ra = resp_rx - poll_tx` and
`Da = final_tx - resp_rx` and sends them in the Final together with the raw
timestamps. The tag measures `Db = resp_tx - poll_rx` and
`Rb = final_rx - resp_tx` itself, then applies the formula.

### Frame format

All frames start with an 8-byte header. Multi-byte fields are little endian.

| Offset | Size | Field |
|---:|---:|---|
| 0-1 | 2 | Magic `0x4D 0x55` |
| 2 | 1 | Type: 1 Poll, 2 Resp, 3 Final, 4 Req |
| 3 | 1 | Sequence number (set by the anchor, echoed by the tag) |
| 4-5 | 2 | Tag ID (0 in the broadcast Poll) |
| 6-7 | 2 | Anchor ID |

| Frame | Sent by | Length | Extra fields |
|---|---|---:|---|
| Req | Tag | 8 | none (anchor ID = the anchor being asked) |
| Poll | Anchor | 8 | none |
| Resp | Tag | 11 | 8-9 antenna delay the anchor must use, 10 flags (1 apply, 2 save) |
| Final | Anchor | 22 | 8 `poll_tx`, 12 `resp_rx`, 16 `final_tx` (32-bit timestamps), 20 antenna delay the anchor used |

The tag takes the anchor ID from the Poll, so it can report which anchor a
distance belongs to. Until the first Poll arrives it reports nothing.

Timing constants (in `components/uwb_poc/source/uwb_poc_ranging.c`):

| Constant | Value | Meaning |
|---|---|---|
| `UWB_RX_TIMEOUT_UUS` | 10000 | Hardware RX timeout (about 10 ms) |
| `UWB_RX_AFTER_TX_DELAY_UUS` | 150 | RX turn-on delay after a TX |
| `UWB_ANCHOR_FINAL_DELAY_US` | 5000 | Delay from Response RX to Final TX |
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

3. **DS-TWR**: the tag prints a distance and `range_ok` increases.

   ```text
   UWB_RANGE: range tag=<id> anchor=<id> distance=<x.xx> m
   ```

4. **Wi-Fi** (tag): the `got IP` line appears and the anchor shows up on the
   dashboard.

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

The tag also prints `TAG range: anchor=.. distance=.. m` and a calibration
line, `Delay: own=.. peer=.. target=.. avg=.. state=..` (state 0 idle, 1 tuning,
2 locked, 3 limit; on the tag `own` is the tag's delay and `peer` the anchor's).
The anchor prints its exchange counters. Only the **tag** produces distances, so
the anchor never prints a distance even when ranging works. On the tag `rx_ok`
is normally twice `tx` (it receives Poll and Final for every Response).

## Troubleshooting

| Symptom | Likely cause |
|---|---|
| `idf.py` is not recognized | You are in a normal PowerShell. Open the ESP-IDF PowerShell |
| Device ID read fails | SPI wiring, RSTN, WAKEUP not grounded, or an unstable 3.3 V supply |
| `Brownout detector was triggered` | 3.3 V rail dropping (check supply, shorts, BU03 start-up current). Do not disable the detector |
| `TX done wait timeout`, or repeated 50 ms waits | IRQ wire missing or on the wrong pin (BU03 pin 22 to `UWB_POC_PIN_IRQ`) |
| `radio stuck #N` | The recovery path ran. Check the supply and the IRQ wire |
| Anchor `rx_to` keeps rising, tag `rx_ok` stays 0 | Tag not running, antenna problem, or PHY mismatch between boards |
| `FINAL late` | The delayed TX missed its slot. Remove logging in that path or raise `UWB_ANCHOR_FINAL_DELAY_US` |
| `BAD RESP` / `BAD FINAL` | Sequence number or frame mismatch between the two boards |
| Dashboard shows nothing but ranging works | No `got IP` line (wrong SSID/password, or 5 GHz only), wrong server IP in menuconfig, or the firewall blocks UDP 4210 |
| Dashboard receives data but Set (calibration) does nothing | See below |
| Distance has a constant offset | Antenna delay not calibrated: use the dashboard's Delay calibration |
| Dashboard shows nothing, anchor log shows completed exchanges | The **tag** build is missing the Wi-Fi settings, or it is not the board with role TAG |
| Boards flashed from different versions | Roles differ (older firmware has the tag as initiator). Reflash both |

**Commands from the dashboard do not reach the tag.** The tag logs every
command it receives (`command from <ip>: ...`) and every one it rejects
(`command ignored: sender <ip> is not the dashboard server <ip>`). If nothing is
logged at all, the packet is not arriving. The usual cause is a VPN on the
laptop: for example **Tailscale** with *accept routes* enabled sends traffic for
`192.168.x.x` into the tailnet instead of the local Wi-Fi. Turn the VPN off or
run `tailscale set --accept-routes=false`, then check that the route uses Wi-Fi:

```powershell
Find-NetRoute -RemoteIPAddress <tag ip> | Select-Object InterfaceAlias,IPAddress
```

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
- [`dashboard/README.md`](dashboard/README.md): running the dashboard
