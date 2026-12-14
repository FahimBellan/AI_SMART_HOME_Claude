# Domi smart home system

Domi is a wired-first smart home system for houses with relays in the
electrical panel and keypads in the walls. Everything is written in C and C++,
and every product runs the same protocol core.

| Product | Code name | What it is | Hardware |
|---------|-----------|------------|----------|
| **Domi Key** | A | Wall keypad: buttons and indicator LEDs. Reports button events and never switches a light itself. | Arduino Nano, ESP32, Raspberry Pi Pico (W) |
| **Domi Relay** | B | Relay actuator in the electrical panel, up to 64 relays. It also forwards frames for the Keys wired to it. | Arduino Mega 2560, ESP32, Pico |
| **Domi Hub** | C | Main unit. Hosts the tablet web UI, the HTTP API, the CLI over SSH, automations, schedules and firmware updates. | Raspberry Pi 4 (any Linux) |
| **Domi Sense** | D | Sensor node: light, motion, temperature and humidity. | Nano, ESP32, Pico |

All devices talk **DomiBus**, one framed protocol that works over UART,
RS-485 or Wi-Fi (TCP). A new device asks to join, and the hub lists it under
*New devices* until you add it, whether it is wired or wireless.

![Web UI](docs/images/web_home.png)

## Quick start (no hardware needed)

```bash
sudo apt install cmake build-essential libssl-dev python3
make test          # builds everything, runs unit + end-to-end tests
make demo          # simulated house on http://localhost:8080
```

## On the real house

```bash
# Raspberry Pi 4 (from your PC):
tools/domi.py hub deploy pi@<pi-address> --config main_unit/config/domid.house.json

# Reflash the existing boards over USB (arduino-cli, see docs/09):
tools/domi.py fw setup
tools/domi.py fw flash relay --board mega --port /dev/ttyACM0                 # 1st floor Mega
tools/domi.py fw flash relay --board mega --port /dev/ttyACM0 --uplink-port 1 # 2nd floor Mega
tools/domi.py fw flash key   --board nano --port /dev/ttyUSB0 --pulldown-11   # each Nano
```

Then open `http://<pi-address>:8080` on the tablet, add the devices, name the
relays and bind the buttons. The full guide is in
[docs/09_Install_and_Test.md](docs/09_Install_and_Test.md).

## Repository layout

```
common/src/          DomiCore: protocol, CRCs, device core (C99, also an Arduino library)
firmware/            Arduino sketches DomiKey, DomiRelay, DomiSense + DomiPlatform HAL library
main_unit/src/       Domi Hub daemon "domid" (C++17)
main_unit/cli/       "domictl" command line tool
main_unit/web/       tablet web UI (plain HTML/JS/CSS, served by domid)
main_unit/systemd/   service unit;  main_unit/config/  example configurations
sim/                 "domi-sim" device simulator (the real device core on a PC)
tests/               unit tests (C and C++) and the end-to-end test
tools/domi.py        build / install / deploy / flash / package / simulate
docs/                documentation (start with docs/README.md)
third_party/         cpp-httplib 0.18.3, nlohmann/json 3.11.3 (MIT)
```

## Documentation

See [docs/README.md](docs/README.md). The decisions I took where the brief left
room are in [docs/11_Decisions.md](docs/11_Decisions.md).

## License

Proprietary. Copyright the repository owner. Third-party code keeps its own
license (see `third_party/`).
