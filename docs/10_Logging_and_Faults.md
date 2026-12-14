# 10 · Logging and faults

Problems are caught at three levels, and every one ends up where a person can
see it: the **Faults** list in the web UI (badge on the System tab), `domictl
faults`, and the `fault` event for other apps.

| Level | Where it is caught | Where it is kept |
|-------|--------------------|------------------|
| Device | bad frames, NVM corruption, watchdog/brownout resets, sensor failures, hub lost | device error log (50 entries in EEPROM), reported to the hub as `ERROR_EVENT` |
| Bus | timeouts, retries, CRC and format errors per link, serial port lost | hub bus statistics (`/system`), faults |
| Hub | device offline, failed commands, storage errors, failed automations, failed updates, crashes | fault register, log file, journald, `crash.log` |

## Hub log

* File `/var/log/domi/domid.log`, rotated at 2 MB with 5 files kept, plus
  stderr, which goes to journald (`journalctl -u domid`).
* Format: `2026-12-14T19:31:21.391Z INFO  [io] 0010 port 2 (Output 3) -> ON by button:17/0`.
  The time is UTC, then the level and a component tag (`hub`, `bus`, `io`,
  `input`, `api`, `fw`, `fault`, `automation`, `uart`, `tcp`, `gpio`, `loop`).
* Levels `debug`, `info`, `warn`, `error`, `fatal`. Change the level at runtime
  with `domictl loglevel debug` or the System page. It is reset to the config
  value on restart.
* The last 2000 lines are also kept in memory for the UI and `domictl logs`.
* Every switch is logged with its cause (API, button, scene, automation,
  device fallback, device timer…), so "why did the light turn on?" can always be
  answered.

## Fault register

A fault has an id, a severity, a device (0 = hub), a code, a message, first and
last time, a count and an *acknowledged* flag. A repeat of an unacknowledged
fault (same device and code) increases the count instead of adding a row. The
register keeps the last 500 faults and survives restarts. Acknowledging a fault
hides it from the active list; if it happens again, it becomes a new fault.

## Error codes

Codes `0x01`–`0x13` come from the *Actuator Architecture* document. `0x20`+
are device additions, `0x80`+ are raised by the hub.

| Code | Name | Severity | Meaning / what to do |
|------|------|----------|----------------------|
| 01 | ERROR_COMM_TIMEOUT | high | no reply on the bus; check the cable |
| 02 | ERROR_COMM_CRC_MISMATCH | medium | corrupted frames: noise, bad ground, baud too high for the cable |
| 03 | ERROR_COMM_INVALID_FORMAT | medium | truncated or garbage frames |
| 04 | ERROR_PAIRING_FAILED | high | the device could not store its address |
| 05 | ERROR_MAIN_UNIT_NOT_RESPONDING | high | the device has not reached the hub for 5 minutes |
| 06 | ERROR_FLASH_WRITE_FAILURE | high | EEPROM write failed (worn out?) |
| 07 | ERROR_FLASH_READ_FAILURE | high | |
| 08 | ERROR_GPIO_FAILURE | medium | |
| 09 | ERROR_POWER_PORT_UNAVAILABLE | medium | command for a port that is disabled or missing |
| 0A | ERROR_INVALID_COMMAND_ID | low | firmware older than the hub; update it |
| 0B | ERROR_INVALID_PARAM | low | |
| 0C | ERROR_HEARTBEAT_LOST | high | the device lost the hub and ran on fallback bindings |
| 0D | ERROR_RELAY_FAILURE | medium | |
| 0E | ERROR_TEMPERATURE_THRESHOLD_EXCEEDED | critical | board too hot (ESP32/RP2040 internal sensor) |
| 0F | ERROR_FIRMWARE_UPDATE_FAILED | high | image rejected (CRC); the old firmware still runs |
| 10 | ERROR_OPERATIONAL_MODE_INVALID | low | |
| 11 | ERROR_TAG_MISMATCH | medium | |
| 12 | ERROR_BUFFER_OVERFLOW | medium | frame longer than the device supports |
| 13 | ERROR_MEMORY_ALLOCATION_FAILURE | high | |
| 20 | ERROR_WATCHDOG_RESET | high | the device hung and was reset by its watchdog: report it as a bug |
| 21 | ERROR_BROWNOUT_RESET | medium | supply voltage dropped: check the power supply |
| 22 | ERROR_NVM_CORRUPTED | high | settings were corrupted and reset to defaults; the hub pushes them again |
| 23 | ERROR_SENSOR_FAILURE | medium | e.g. DHT22 not answering |
| 24 | ERROR_FORWARD_FAILED | medium | a relay could not forward a frame |
| 25 | ERROR_INTERLOCK_BLOCKED | medium | |
| 26 | ERROR_WIFI_LOST | medium | |
| 80 | HUB_DEVICE_OFFLINE | high | device silent for `offline_after_s`, or its link closed |
| 81 | HUB_COMMAND_FAILED | medium | a command failed after its retries |
| 82 | HUB_BUS_ERROR | medium | serial port lost (USB unplugged); it is reopened every 2 s |
| 84 | HUB_STORAGE | high | could not write `state.json` (disk full or read-only?) or restored from backup |
| 85 | HUB_FW_UPDATE | high | update job failed |
| 86 | HUB_AUTOMATION | medium | an automation action failed |
| 87 | HUB_INTERNAL | high | unexpected exception; details in the log |

## Device error log

Each device keeps its last 50 errors with timestamps in EEPROM, even across
power cuts and factory resets. Read it with *Devices → Edit → Error log* or
`domictl errors <id>`. The hub also reads diagnostics on demand
(`domictl diag <id>`): CRC/format error counters, hub-lost count, free RAM,
reset reason, temperature.

## Crashes

If `domid` crashes, the backtrace goes to the journal and to
`/var/lib/domi/crash.log`, and systemd restarts it within 2 s. A hang is caught
by the systemd watchdog (30 s). Devices restart through their hardware
watchdogs and report `ERROR_WATCHDOG_RESET`.
