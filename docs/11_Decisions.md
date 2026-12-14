# 11 · Decisions and roadmap

The brief left these points open, so I decided them. Each line says what I
chose and why. All of them can be changed.

## Decisions

| # | Topic | Decision | Why |
|---|-------|----------|-----|
| 1 | Names | **Domi** family: Domi Key (A), Domi Relay (B), Domi Hub (C), Domi Sense (D); protocol **DomiBus** | short, works in English and Hebrew, one brand for all products |
| 2 | Frame | Kept the document's L1–L4 frame, command IDs `0x01`–`0x12` and error codes `0x01`–`0x13`. **Added** a SEQ byte and a CTL byte (version + ACK/REPLY flags) | without SEQ, a retried "toggle" could toggle twice; without a version field, the protocol could never change safely |
| 3 | CRCs | CRC-16/CCITT-FALSE on the header, CRC-24/OpenPGP on the payload, CRC-32 for NVM and firmware | standard, well-tested polynomials with published check values |
| 4 | Extra commands | `0x13`–`0x1D`: GET_INFO, INPUT_EVENT, SENSOR_REPORT, IO_CHANGED, SET_LED, error log read/clear, fallback, reboot, pulse, time sync | needed for keys, sensors, state sync and diagnostics |
| 5 | Hub timeout | **Devices never factory-reset because the hub is silent.** The document said reset after 5 minutes. I log `MAIN_UNIT_NOT_RESPONDING` instead and keep trying | otherwise a Pi reboot, a power cut or an SD card failure longer than 5 minutes would erase every device in the house |
| 6 | Hub down | Relays store up to 16 **fallback bindings** and run them while the hub is unreachable. Auto-off timers and interlocks also live in the relay | the lights must work without the Pi |
| 7 | Legacy | **No old-protocol bridge**: every existing board is reflashed (your clarification) | |
| 8 | AVR updates | Nano/Mega update over **USB** (`domi.py fw flash`); ESP32/Pico update **over the bus** from the web UI | stock AVR bootloaders cannot update over a chained UART safely, and a bricked Mega in the panel is worse than a USB cable |
| 9 | House link | Pi ↔ 1st-floor Mega over **USB**, not the Pi's GPIO UART | 5 V Mega vs 3.3 V Pi; USB needs no level shifter |
| 10 | Baud | 115200 by default, **9600 for the existing house** at first | your cables are proven at 9600; it can be raised segment by segment |
| 11 | Adding devices | A new device must be **approved** in the UI (`auto_adopt` exists for first installs) | a neighbour's device or a test board must not join by itself |
| 12 | Removing devices | Removal factory-resets the device and deletes its bindings | no half-paired devices left on the bus |
| 13 | Hub software | C++17, one event-loop thread owns all state, cpp-httplib and nlohmann/json vendored (MIT), JSON state file with atomic writes and a backup | no locks in business logic; no external services; easy to back up and inspect |
| 14 | Web UI | Plain HTML/JS/CSS served by the hub, dark tablet layout, live updates by server-sent events | no build step, nothing to install on the tablet, works offline on the LAN |
| 15 | Security | One API token (generated, file mode 0600), constant-time compare, systemd sandbox, service user `domi` | right for a LAN appliance in v1; see the roadmap for more |
| 16 | Buttons | Events: press, release, click, long press (800 ms). **No double click** | double click would add a delay to every single click |
| 17 | Limits | 64 outputs, 16 inputs, 16 LEDs, 8 sensors per device; 8 interlocks, 8 auto-off timers, 16 fallback bindings per relay; 50-entry device error log | fits the Nano's 2 KB RAM and the Mega's EEPROM with headroom |
| 18 | Wi-Fi | Devices find the hub by a UDP beacon and keep one TCP connection with the same byte stream as UART | zero configuration apart from SSID and password |
| 19 | Firmware images | `.dfw` = 64-byte header (type, version, part-number prefix, CRC-32) + binary. Online check downloads only; **a person starts every update** | no surprise reboots of the panel |
| 20 | Timezone | Schedules use `timezone` from the config (example: Asia/Jerusalem) | |

## Roadmap (not in v1)

| Item | Plan |
|------|------|
| Apple HomeKit / Google Home | A bridge on the hub: a Homebridge plugin, or a Matter bridge with the CHIP SDK. The REST API and events already provide what it needs ([06](06_REST_API.md)) |
| Remote access subscription | An outbound tunnel from the hub to a small cloud relay, with per-user accounts. Nothing is exposed on the home router |
| Security | HTTPS on the hub, user accounts and roles, a PSK handshake for Wi-Fi devices, signed firmware images (Ed25519) |
| AVR updates over the bus | A small custom bootloader that accepts DomiBus `FIRMWARE_UPDATE` |
| Automations | Sunrise/sunset triggers (lat/long), variables, a visual editor in the UI (the JSON editor and templates are there today) |
| Wiring | Automatic uplink detection on the Mega, so `--uplink-port` is not needed; RS-485 recommended for new runs between floors |
| Scale | Several hubs (addresses `0x0001`–`0x000F` are reserved for this) |

## Verified in this version

* Core: 17 unit tests (CRC vectors, framing, noise and corruption, pairing,
  wake-up, retries, interlocks, auto-off, debounce, fallback, error log, NVM
  corruption, forwarding, sensors, firmware update), also under ASan/UBSan.
* Hub: 9 unit tests, plus 12 end-to-end scenarios with simulated devices
  ([09](09_Install_and_Test.md)), also under ASan/UBSan.
* Firmware: Nano and Mega targets compiled with avr-gcc (sizes in [03](03_Firmware.md)).
  The GitHub Actions workflow compiles every board (AVR, ESP32, RP2040) with arduino-cli.
* Web UI: driven in headless Chrome (adopt, edit outputs, binding, scene,
  automation, switching).
* **Not yet tested:** real hardware. The first run on the house follows
  [09 · Moving the existing house](09_Install_and_Test.md#4-moving-the-existing-house-to-domi).
