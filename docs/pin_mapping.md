# ESP32 To BU03 Pin Mapping

Two boards are supported. The target selects the pin set in
`uwb_poc_config.h`: `esp32` uses the dev-board table below, `esp32s3` uses the
[LLC board](#llc-board-esp32-s3-wroom-1) table.

## ESP32 dev board

GPIO numbers come from `components/uwb_poc/include/uwb_poc_config.h`. BU03 pin
numbers come from the BU03 specification (V1.1.1, section 4).

| Function | ESP32 GPIO | BU03 pin | Notes |
|---|---:|---|---|
| CSN | 5 | 17 (CSN) | SPI chip select, active low |
| MOSI | 23 | 18 (MOSI) | SPI data to the module |
| MISO | 19 | 19 (MISO) | SPI data from the module |
| SCLK | 18 | 20 (CLK) | SPI clock, 8 MHz (2 MHz during init) |
| RSTN | 27 | 3 (RSTN) | Active low. Driven low only, then released. Do not drive it high |
| IRQ | 34 | 22 (IRQ / GPIO8) | Input to the ESP32, rising edge. GPIO34 is input-only with no internal pulls |
| VDD | 3.3 V | 5 | |
| VCC | 3.3 V | 6, 7 | Supply must support >= 200 mA peak |
| GND | GND | 8, 16, 24 | Common ground with the ESP32 |
| WAKEUP | GND | 2 | Ground it if unused |
| EXTON | not connected | 1 | |
| NC | not connected | 21, 23 | |

## Notes

- The IRQ wire from BU03 pin 22 to ESP32 GPIO34 is **required** for the
  interrupt-driven ranging task. Without it the task falls back to its 50 ms
  wait guard on every event.
- The BU03 specification recommends an external 100 kOhm pull-down on IRQ if the
  line must stay defined while the module is in SLEEP or DEEPSLEEP.
- The module I/O is 3.3 V. The ESP32 is 3.3 V, so no level shifting is needed.
- Keep the ceramic antenna area free of metal (specification section 6.5).

## LLC board (ESP32-S3-WROOM-1)

Schematic: `Schematic_V2_1_0` (board 2.1). The BU03 is not on the PCB. It is
hand-wired to spare connectors.

| BU03 signal | BU03 pin | ESP32-S3 GPIO | Where on the LLC board |
|---|---|---:|---|
| CSN | 17 | 10 | MOTOR_R pin 3 |
| MOSI | 18 | 11 | MOTOR_R pin 4 |
| SCLK | 20 | 12 | MOTOR_L pin 3 |
| MISO | 19 | 38 | MOTOR_L pin 4 |
| RSTN | 3 | 21 | LedStrip2, middle pin |
| IRQ | 22 | 7 | LedStrip1, middle pin |
| VDD / VCC | 5, 6, 7 | 3.3 V | MOTOR_R pin 5 |
| GND | 8, 16, 24 | GND | MOTOR_R pin 2 |
| WAKEUP | 2 | GND | Ground it (sleep is not used) |

Connector pinout (from the schematic, verify against the silkscreen):

| Pin | MOTOR_R | MOTOR_L | LedStrip1 / 2 |
|---|---|---|---|
| 1 | AO1 (motor out) | BO1 (motor out) | +5 V |
| 2 | GND | GND | IO7 / IO21 |
| 3 | IO10 | IO12 | GND |
| 4 | IO11 | IO38 | |
| 5 | +3V3 | +3V3 | |
| 6 | AO2 (motor out) | BO2 (motor out) | |

Warnings:

- **Never connect the BU03 to MOTOR_x pins 1 or 6.** They are motor driver
  outputs and can carry up to 12 V.
- **Never connect the BU03 to the LedStrip +5 V pin.**
- This takes over the motor encoder inputs (IO10/11/12/38) and both LED strip
  outputs (IO7, IO21). Do not plug a motor into a connector the BU03 uses.
- Keep the BU03 ceramic antenna away from motors, the buck converter and metal
  (BU03 specification, section 6.5).
- The 3.3 V rail comes from the AMS1117. The BU03 adds up to 200 mA peak (spec
  section 6.6). Check the margin and heat.
- SPI starts at 4 MHz for hand wiring. Raise `UWB_POC_SPI_CLOCK_HZ` to 8 MHz once
  device ID reads are stable.
- Other free pins, if you need to move something: IO36, IO40, IO41, IO42, IO45
  (no consumer on the schematic, but no connector either). IO45 is a strapping
  pin.
