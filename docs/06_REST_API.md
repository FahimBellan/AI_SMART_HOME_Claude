# 06 · REST API (v1)

Base URL: `http://<hub>:8080/api/v1`. JSON in and out (UTF-8).

**Authentication.** Send `Authorization: Bearer <token>`. EventSource and
simple links can use `?token=<token>` instead. Get the token on the hub with
`sudo domid -c /etc/domi/domid.json --print-token`. `GET /health` needs no token.

**Errors.** Errors come back as `{"error": "message"}` with one of these statuses:

| Status | Meaning |
|--------|---------|
| 400 | invalid input; the message names the field |
| 401 | missing or wrong token |
| 404 | unknown id |
| 502 | the device answered with an error status, e.g. `{"error": "DENIED"}` |
| 504 | the device did not answer in time (offline, or a cable problem) |
| 500 | internal error (logged with details) |

Calls that talk to a device (switching, identify, diagnostics…) return once
the device has confirmed, which normally takes 20–100 ms.

## System

| Method | Path | Description |
|--------|------|-------------|
| GET | `/health` | `{"ok": true, "version": "1.0.0"}`, no auth (for monitoring) |
| GET | `/system` | version, hub id, uptime, device and fault counts, bus statistics per link |
| GET | `/logs?lines=200&level=info` | last log lines (up to 2000) |
| PUT | `/logs/level` | `{"level": "debug"}`, changes the log level at runtime |

## Devices

| Method | Path | Body / query | Description |
|--------|------|--------------|-------------|
| GET | `/devices` | | all devices with outputs, inputs, sensors, firmware, online state |
| GET | `/devices/{id}` | | one device |
| PATCH | `/devices/{id}` | `{"name", "room"}` | rename or move |
| DELETE | `/devices/{id}` | `?reset=0` keeps the device paired | remove (factory-resets it and deletes its bindings) |
| POST | `/devices/{id}/outputs/{port}` | `{"state": "on"\|"off"\|"toggle"}` or `{"pulse_ms": 500}` | switch |
| PATCH | `/devices/{id}/outputs/{port}` | `{"name", "room", "kind", "hidden", "default_on", "auto_off_s", "interlock_with"}` | configure (pushed to the relay) |
| PATCH | `/devices/{id}/inputs/{index}` | `{"name"}` | name a button |
| PATCH | `/devices/{id}/sensors/{index}` | `{"name"}` | name a sensor |
| POST | `/devices/{id}/leds/{index}` | `{"mode": "on"\|"off"\|"blink"}` | Key LED |
| POST | `/devices/{id}/identify` | | blink the status LED for 5 s |
| POST | `/devices/{id}/reboot` | | |
| GET | `/devices/{id}/diagnostics` | | uptime, free RAM, temperature, CRC/format errors, hub-lost count… |
| GET | `/devices/{id}/errors` | | the device's stored error log |
| DELETE | `/devices/{id}/errors` | | clear it |
| PUT | `/devices/{id}/params/{param}` | `{"hex": "001e"}` | raw parameter write (service use, see [01](01_DomiBus_Protocol.md#parameters-set_param--get_param)) |

Output `kind` is used for the icon only: `light`, `socket`, `fan`, `pump`,
`boiler`, `shutter_up`, `shutter_down`, `door`, `other`.

## Adding devices

| Method | Path | Body | Description |
|--------|------|------|-------------|
| GET | `/pending` | | devices asking to be added: `temp_id`, type, part number, serial, firmware, I/O counts, link |
| POST | `/pending/{temp_id}/adopt` | `{"name", "room"}` | add; returns the new device (waits up to 30 s for the device to confirm) |
| DELETE | `/pending/{temp_id}` | | ignore this request |

## Rooms, bindings, scenes, automations

| Method | Path | Description |
|--------|------|-------------|
| GET / POST | `/rooms` | list / create `{"name", "floor"}` (id is derived from the name) |
| DELETE | `/rooms/{id}` | |
| GET / POST | `/bindings` | list / create ([05](05_Automations.md)) |
| PUT / DELETE | `/bindings/{id}` | replace / delete |
| GET / POST | `/scenes` | |
| PUT / DELETE | `/scenes/{id}` | |
| POST | `/scenes/{id}/run` | |
| GET / POST | `/automations` | |
| PUT / DELETE | `/automations/{id}` | |

## Faults

| Method | Path | Description |
|--------|------|-------------|
| GET | `/faults?active=1` | fault register, newest first (`active=1`: not acknowledged only) |
| POST | `/faults/{id}/ack` | acknowledge one fault |
| POST | `/faults/ack_all` | |

## Firmware ([07](07_Firmware_Update.md))

| Method | Path | Body | Description |
|--------|------|------|-------------|
| GET | `/firmware` | | images stored on the hub |
| POST | `/firmware` | raw `.dfw` bytes (`application/octet-stream`, max 8 MB) | upload and verify |
| POST | `/firmware/check` | | download new images from `updates.url` now |
| GET | `/firmware/jobs` | | update jobs: state, progress %, message |
| POST | `/devices/{id}/firmware` | `{"version": "1.0.1"}` (optional; default newest) | start an update |
| DELETE | `/devices/{id}/firmware` | | cancel |

## Simple API (shortcuts, voice assistants, other apps)

`GET /simple/{device}/{port}/{on|off|toggle|state}?token=…` returns
`{"device", "port", "state"}`. It uses GET on purpose, so an iOS Shortcut, a
browser bookmark or a `curl` one-liner can use it.

## Live events (server-sent events)

`GET /events` (`text/event-stream`). Each message is `event: <type>` plus `data: <json>`:

| Event | Data |
|-------|------|
| `output` | `{"device", "port", "state", "source"}`; source is `api`, `button:<dev>/<input>`, `scene:<name>`, `automation:<id>`, `device:fallback`, `device:timer`, `device:sync`… |
| `input` | `{"device", "input", "event"}` |
| `sensor` | `{"device", "index", "kind", "value"}` |
| `device` | `{"id", "online", …}` |
| `device_added`, `device_removed` | device object / `{"id"}` |
| `pairing_request` | `{"temp_id", "type", "part_number"}` |
| `fault` | fault object |
| `firmware_job`, `firmware`, `firmware_available` | job progress, image list change, new online images |
| `automation` | `{"id", "name", "reason"}` when one fires |
| `notification` | `{"automation", "message"}` from a `notify` action |
| `link` | `{"link", "up"}` |

A keepalive comment is sent every 15 s.

## Examples

```bash
T=$(sudo cat /var/lib/domi/api_token); H=http://domi.local:8080/api/v1
curl -s -H "Authorization: Bearer $T" $H/devices | jq '.[] | {id, name, fw_version, online}'
curl -s -H "Authorization: Bearer $T" -X POST $H/devices/19/outputs/7 -d '{"state":"toggle"}'
curl -s -N "$H/events?token=$T"
```

## Smart-home platforms

Apple HomeKit, Google Home and Matter are not built into v1 (see
[11](11_Decisions.md)). This API is designed so a bridge can be added without
changes in the hub: a Homebridge plugin or a Matter bridge needs `GET /devices`
to discover the outputs, the `output` events for state, and
`POST /devices/{id}/outputs/{port}` to switch.
