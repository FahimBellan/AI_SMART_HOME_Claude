# 09 · Install and test

Everything goes through one tool, `tools/domi.py` (Python 3, standard library
only). The `Makefile` wraps its most common commands. Run
`tools/domi.py doctor` first to see what is missing.

## 1. Build and test on a PC (no hardware)

```bash
sudo apt install cmake build-essential libssl-dev python3
make test          # build + 17 core tests + 9 hub tests + 12 end-to-end scenarios
make sanitize      # the same under AddressSanitizer/UBSan
make demo          # hub + 2 relays + 2 keys + 1 sensor, simulated: http://localhost:8080
make avr-check     # compiles the Nano/Mega firmware with avr-gcc (sudo apt install gcc-avr avr-libc)
```

The end-to-end test (`tests/integration/test_system.py`) starts a real `domid`
and simulated devices that run the real device core. It covers adoption,
switching, button bindings with LED feedback, scenes, automations, interlocks,
auto-off, firmware update over the bus, offline detection, hub restart, the
fallback while the hub is down, and device removal.

## 2. Install the Domi Hub on the Raspberry Pi 4

Prepare the SD card with **Raspberry Pi OS Lite (64-bit)**. In Raspberry Pi
Imager, set the hostname (`domi`), your user, SSH and Wi-Fi. Give the Pi a
fixed address in your router.

From your PC:

```bash
tools/domi.py hub deploy pi@domi.local --config main_unit/config/domid.house.json
```

This copies the sources and, on the Pi, installs the build tools, builds in
Release, installs `domid`, `domictl`, the web UI and the systemd service,
creates the `domi` user (groups `dialout`, `gpio`), installs the config to
`/etc/domi/domid.json`, checks it and starts the service. To do the same
directly on the Pi: `sudo tools/domi.py hub install --config <file>`.

Useful afterwards:

```bash
sudo systemctl status domid          # running?
journalctl -u domid -f               # live log
sudo domid -c /etc/domi/domid.json --print-token   # API token for the tablet
sudo domictl status
```

## 3. Flash the devices

Install arduino-cli once on the machine that has the USB cable (PC or Pi):

```bash
curl -fsSL https://raw.githubusercontent.com/arduino/arduino-cli/master/install.sh | sh
tools/domi.py fw setup              # installs the AVR, ESP32 and RP2040 cores
tools/domi.py fw boards             # supported boards
```

Then, for each board:

```bash
tools/domi.py fw flash <key|relay|sense> --board <nano|mega|esp32|pico|pico_w> --port /dev/ttyUSB0 [options]
```

Options are listed in [03](03_Firmware.md). Use `--old-bootloader` for Nano
clones that fail to upload, and `--version 1.0.1` to stamp a version.

A new device blinks fast and appears in the web UI under **Devices → New
device found**. Press **Add**, give it a name and a room, then name its relays
and buttons with **Edit**.

## 4. Moving the existing house to Domi

The existing boards keep their wiring and get new firmware. The old ASCII
protocol is not used anymore.

| Today | Becomes | Flash with |
|-------|---------|-----------|
| Uno + Ethernet server | **removed**: the Raspberry Pi 4 hub replaces it | — |
| Nextion display | **removed**: a tablet shows the web UI (`http://domi.local:8080`) | — |
| Mega, 1st floor (relays on D22–D57) | Domi Relay, uplink = USB to the Pi | `fw flash relay --board mega --baud 9600` |
| Mega, 2nd floor | Domi Relay, uplink = the SerialN wired to the 1st-floor Mega | `fw flash relay --board mega --baud 9600 --uplink-port N` |
| Each Nano (11 buttons D2–D12, pull-downs) | Domi Key, 11 buttons | `fw flash key --board nano --baud 9600 --pulldown-11` |

### Step by step

1. **Write down the wiring before you start.** For each Mega, note which port
   (Serial = D0/D1, Serial1 = D18/D19, Serial2 = D16/D17, Serial3 = D14/D15)
   goes to which Nano, to the other Mega, to the Nextion and to the Uno.
2. **Baud rate.** The house cables ran reliably at 9600 baud, so start with
   `--baud 9600` on every board and `"baud": 9600` in `domid.house.json`. All
   boards on one wire must use the same rate. You can raise it later (38400,
   then 115200) one segment at a time, and watch *CRC errors* on the System
   page.
3. **Connect the Pi to the 1st-floor Mega with a USB cable.** Do not wire the
   Pi's GPIO UART straight to the Mega: the Pi is 3.3 V and the Mega is 5 V.
   USB also powers the link cleanly. The Mega's USB port shares Serial (D0/D1),
   so **disconnect anything that was wired to D0/D1** on that Mega (usually the
   Uno or the Nextion). The device appears as `/dev/ttyACM0` (or `/dev/ttyUSB0`
   on clones; `ls /dev/serial/by-id/` shows a stable name you can put in the
   config).
4. **Flash the 1st-floor Mega** over that USB cable: from the Pi, with
   `sudo systemctl stop domid` first, then
   `tools/domi.py fw flash relay --board mega --port /dev/ttyACM0 --baud 9600`,
   then `sudo systemctl start domid`. Add it in the UI.
5. **Flash the 2nd-floor Mega** from a laptop with `--uplink-port N`, where N is
   the port wired to the 1st-floor Mega. Its uplink and downlinks then follow
   the old wiring. Add it in the UI.
6. **Flash each Nano** from a laptop with `--pulldown-11` (unplug its bus wires
   while flashing, because D0/D1 are shared with USB). Plug it back in and add it.
7. **Name everything.** Relays: Devices → Edit. Set the pump to *kind pump,
   auto-off 300 s* and the boiler to *kind boiler, auto-off 7200 s*. These are
   the timers from the old code, and the relay enforces them by itself.
8. **Bind the buttons** (Buttons → Add binding). Each old Nano button becomes
   *click → toggle* on the relay it controlled.
9. **Test the fallback.** Stop the hub (`sudo systemctl stop domid`) and press a
   button on a Nano wired to the 2nd-floor Mega: its lights still switch.
   Start the hub again: the UI shows the states that changed while it was
   down.

If a board stays in fast blink, it is not reaching the hub. The usual causes
are a wrong `--uplink-port`, a baud mismatch, or swapped TX/RX. `sudo domictl
status` shows the frame and CRC error counters per link.

## 5. Wi-Fi devices (ESP32 / Pico W)

```bash
tools/domi.py fw flash key --board esp32 --port /dev/ttyUSB0 --wifi "MyWiFi" "password"
```

The device finds the hub on the same LAN by the UDP beacon (port 47800). No
address is configured. The hub's firewall, if any, must allow UDP 47800 out
and TCP 47801 in.

## 6. The hub's own GPIO (optional)

Relays or buttons wired straight to the Pi appear as device `61696` (`0xF100`)
when listed in the config:

```json
"local_gpio": { "chip": "/dev/gpiochip0",
  "outputs": [ { "line": 17, "active_high": false, "name": "Gate" } ],
  "inputs":  [ { "line": 27, "active_high": false, "name": "Gate button" } ] }
```

Use a relay board with an optocoupler or transistor input that switches from 3.3 V.

## 7. Updating

* Hub: `tools/domi.py hub deploy pi@domi.local` (the configuration and state are kept).
* Devices: [07](07_Firmware_Update.md).

## 8. Backup and restore

Back up `/etc/domi/domid.json` and `/var/lib/domi/state.json`. To restore on a
new SD card, install the hub, copy both files back and restart `domid`. The
devices keep their addresses and reconnect by themselves.
