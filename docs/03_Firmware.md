# 03 · Device firmware

Three Arduino sketches share the DomiCore library (`common/`, published as an
Arduino library) and the `DomiPlatform` library (`firmware/libraries/`), which
implements the HAL for AVR, ESP32 and RP2040. Each sketch only lists its pins.

Build and flash with `tools/domi.py fw build|flash` ([09](09_Install_and_Test.md)).
For a quick compile check without arduino-cli, run `tools/domi.py fw avr-check`.

## Status LED (all products)

| Pattern | Meaning |
|---------|---------|
| fast blink (150 ms) | not paired: waiting to be added in the web UI |
| slow blink (1 s) | paired, looking for the hub (hub down or cable problem) |
| very fast flicker | firmware update in progress |
| solid on | connected and ready |
| fast blink for 5 s | *Identify* pressed in the web UI |

Factory reset: on a Domi Key, hold the reset pin (below) to GND while powering
up, and keep holding it for 5 s. Domi Relay and Domi Sense have no reset pin,
because relay boards use nearly every pin. Reset them from the hub
(*Remove device*). A paired device that talks to a hub which does not know it
resets itself and asks to be added again.

## Domi Relay (`firmware/DomiRelay`)

| Board | Part number | Relays | Local buttons | Links |
|-------|-------------|--------|---------------|-------|
| Arduino Mega 2560 | `DR-MEGA-36` | 36: D22…D53, A0…A3 (D54…D57), the same pins as today's panel | D2, D3 (to GND) | Serial (USB), Serial1, Serial2, Serial3. One is the uplink, the others are downlinks |
| ESP32 | `DR-ESP32-16` | 16: 13 14 16 17 18 19 21 22 23 25 26 27 32 33 4 5 | 34, 35 (external pull-up) | Wi-Fi or Serial1 uplink, Serial2 downlink |
| Raspberry Pi Pico / Pico W | `DR-PICO-16` | 16: GP2…GP17 | GP20, GP21 | Serial1 (GP0/GP1) or Wi-Fi uplink, Serial2 downlink |

Relays are **active LOW** by default, like the relay boards in the house.

| Option | Effect |
|--------|--------|
| `--uplink-port N` (`DOMI_UPLINK_PORT`) | Mega: which SerialN goes towards the hub (default 0 = USB) |
| `--relay-active-high` | relay modules that switch on HIGH |
| `--rs485-de PIN` | drive an RS-485 transceiver's DE/RE pin on the uplink |
| `--baud B` | wired baud rate (default 115200). It must match the hub and the other devices on the same wire |
| `--wifi SSID PASS` | ESP32 / Pico W: Wi-Fi uplink, finds the hub by its UDP beacon |

## Domi Key (`firmware/DomiKey`)

| Board | Part number | Buttons | LEDs | Reset pin |
|-------|-------------|---------|------|-----------|
| Nano (default) | `DK-NANO-6` | 6: D2…D7 to GND (internal pull-up) | 5: D8…D12 | A0 |
| Nano `--pulldown-11` | `DK-NANO-11` | 11: D2…D12 active HIGH with external pull-downs. This is **the existing house wiring** | none (D13 = status LED) | A0 |
| ESP32 | `DK-ESP32-8` | 8: 13 14 16 17 18 19 21 22 | 8: 23 25 26 27 32 33 4 5 | 0 (BOOT) |
| Pico / Pico W | `DK-PICO-8` | 8: GP2…GP9 | 8: GP10…GP17 | GP22 |

The Nano uses `Serial` (D0/D1) as its uplink. Disconnect the bus wires while
you flash it over USB.

## Domi Sense (`firmware/DomiSense`)

| Index | Kind | Nano | ESP32 | Pico |
|------:|------|------|-------|------|
| 0 | LIGHT (photocell divider, raw ADC) | A0 | 36 | GP26 |
| 1 | MOTION (PIR output, 1 = presence) | D2 | 27 | GP15 |
| 2 | TEMPERATURE 0.1 °C (`--dht22`) | D3 | 26 | GP14 |
| 3 | HUMIDITY 0.1 % (`--dht22`) | D3 | 26 | GP14 |

Part numbers: `DS-NANO`, `DS-ESP32`, `DS-PICO`. The DHT22 driver is built in
(bit-banged), so no extra library is needed.

## Adding a new board or product

1. Copy a sketch, change the pin tables, part number and `num_*` counts.
2. If the core (`ARDUINO_ARCH_*`) is new, add its watchdog, NVM and OTA code to
   `DomiPlatform.cpp`. Everything else is shared.
3. Add the board to `BOARDS` in `tools/domi.py`, and to
   `tools/ci/avr_compile_check.sh` if it is AVR.
4. Run it under the simulator first if you can (`sim/`). The same core runs there.

## Resource use (avr-gcc 7.3, -Os, LTO)

| Target | Flash | RAM (static) |
|--------|------:|-------------:|
| Domi Relay, Mega 2560 | 23.8 KB / 248 KB | 2.96 KB / 8 KB |
| Domi Key, Nano (6 buttons) | 21.1 KB / 30 KB | 1.25 KB / 2 KB |
| Domi Key, Nano (11 buttons, house) | 21.1 KB / 30 KB | 1.25 KB / 2 KB |
| Domi Sense, Nano | 22.2 KB / 30 KB | 1.23 KB / 2 KB |
