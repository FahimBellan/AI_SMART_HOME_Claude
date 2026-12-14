# 07 · Firmware updates

The web UI (*Firmware* tab) shows the running version of every device and the
newest image the hub has for it. How an update reaches a device depends on the
microcontroller:

| Board | Update path | Why |
|-------|-------------|-----|
| ESP32, Raspberry Pi Pico / Pico W | **over the bus** from the hub (UART, RS-485 or Wi-Fi), started in the web UI | dual-bank flash with the Arduino `Update` library: a failed or interrupted update leaves the old firmware running |
| Arduino Nano, Uno, Mega (AVR) | **USB**, with `tools/domi.py fw flash` from a laptop or from the Pi | the stock AVR bootloaders can only load over their own serial port and cannot verify an image; doing it over the bus would need a custom bootloader (roadmap) |

When an AVR device is asked to update over the bus, it answers `NOT_SUPPORTED`,
and the job fails with the message *use 'domi.py fw flash' over USB*.

## Image format (`.dfw`)

A 64-byte header followed by the raw application binary (the `.bin` that
arduino-cli produces):

| Offset | Size | Field |
|-------:|-----:|-------|
| 0 | 8 | magic `DOMIFW1\0` |
| 8 | 1 | device type (1 Key, 2 Relay, 4 Sense) |
| 9 | 1 | minimum hardware revision |
| 10 | 2 | reserved |
| 12 | 4 | version `0x00MMmmpp` (big-endian) |
| 16 | 4 | image size |
| 20 | 4 | CRC-32 of the image |
| 24 | 16 | part-number prefix this image fits (empty = any of the type), e.g. `DR-ESP32` |
| 40 | 4 | build time (unix seconds) |
| 44 | 16 | reserved |
| 60 | 4 | CRC-32 of bytes 0…59 |

Create one with
`tools/domi.py fw package <file.bin> --type relay --version 1.0.1 --pn DR-ESP32`.
`fw build` does this automatically for ESP32/Pico when `--version` is given.

The hub rejects uploads with a bad magic, a bad header CRC, a bad image CRC or
a size mismatch. It matches images to devices by type, part-number prefix and
hardware revision.

## Update job

```
starting ──BEGIN(size, crc32, version, type)──► transferring ──CHUNK(offset, 128 B) × n──►
finishing ──END──► device verifies CRC-32, replies OK, reboots ──► rebooting ──►
WAKE_UP with the new version ──► done
```

* Chunks are acknowledged one by one. A lost reply is retried and the device
  ignores duplicate chunks. A chunk that still fails after three more
  attempts fails the job.
* A device that is not back with the new version within 2 minutes marks the
  job `failed`.
* A device that comes back with a different version marks the job `failed`:
  the bootloader rejected the image and the old firmware kept running.
* Progress is published as `firmware_job` events, and the UI shows a bar.
* Only one job runs per device. Cancelling sends `ABORT`, and the device
  discards the partial image.

Transfer time: about 2–3 min for a 1 MB ESP32 image over 115200 baud UART, and a
few seconds over Wi-Fi.

## Online updates

Set `updates.url` in the config to a manifest:

```json
{ "images": [ { "url": "https://example.com/domi/relay-esp32-1.0.2.dfw", "version": "1.0.2" } ] }
```

The hub checks every `updates.check_hours` (and on *Check online*), downloads
images it does not have yet, verifies them and announces them in the UI. **It
never installs anything by itself.** A person starts each update.

## Updating the hub itself

```bash
tools/domi.py hub deploy pi@<pi>      # rebuild and reinstall from your PC
```

`state.json` and the configuration are kept, and the service restarts in about 2 s.
