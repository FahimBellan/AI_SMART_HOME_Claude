# 04 · Domi Hub (main unit)

`domid` is a C++17 daemon for any Linux machine. The reference platform is a
Raspberry Pi 4 with Raspberry Pi OS. Next to it are `domictl` (CLI,
[08](08_CLI.md)) and the web UI in `main_unit/web/`, which `domid` serves
itself.

## Design

```
 serial threads ─┐                           ┌─ HTTP worker threads (cpp-httplib, 32)
 TCP server ─────┼──► EventLoop (one thread) ◄┤   call() into the loop, wait for result
 discovery beacon┘    owns ALL state          └─ SSE streams (one queue per client)
                      Bus · Hub · Engine · FirmwareManager · LocalGpio
                      timers: offline check 5 s, time tick 1 s, TIME_SYNC 1 h,
                              save debounce, update check, watchdog ping
```

* **One owner thread.** All state (devices, bindings, jobs) is touched only
  from the event loop, so there are no locks in the business logic. I/O threads
  `post()` bytes into the loop. HTTP handlers use `call()` and wait for the
  result. Requests that wait for a device (switching, adopting) finish
  asynchronously, and the HTTP thread waits on a future with a timeout.
* **Exceptions never kill the loop.** A task that throws is logged and the loop
  carries on. Invalid API input throws `std::invalid_argument` and becomes HTTP 400.
* **Crash handling.** SIGSEGV and SIGABRT write a backtrace to the journal and
  to `/var/lib/domi/crash.log`. systemd restarts the daemon (`Restart=always`),
  and the systemd watchdog (`WatchdogSec=30`) restarts it if the loop hangs.

| Source | Responsibility |
|--------|----------------|
| `main.cpp` | arguments, config, signals, crash handler, sd_notify, wiring |
| `event_loop.*` | task queue and timers |
| `transport.*` | `SerialLink` (termios, auto-reopen every 2 s), `TcpLink`/`TcpServer`, `Discovery` beacon |
| `bus.*` | frame routing per link, request/reply tracking, retries, dedup, statistics |
| `hub.*` | registry, pairing/adoption, wake/ready/sync, control, CRUD, persistence, events |
| `engine.cpp` | bindings, scenes and automations runtime |
| `model.*` | data structures, JSON (de)serialisation, validation |
| `faults.*` | fault register |
| `firmware.*` | `.dfw` store, update jobs, online check |
| `local_gpio.*` | the Pi's own GPIO relays and buttons (Linux GPIO uAPI v2), shown as device `0xF100` |
| `api.*` | REST API, auth, SSE |
| `log.*` | logger: file with rotation, ring buffer for the API, stderr for journald |

## Configuration (`/etc/domi/domid.json`)

| Key | Default | Meaning |
|-----|---------|---------|
| `hub_id` | 1 | hub address on the bus (1–15) |
| `data_dir` | `/var/lib/domi` | state, firmware images, token, crash log |
| `web_root` | `/usr/share/domi/www` | web UI files ("" = no UI) |
| `log_file` | `/var/log/domi/domid.log` | rotated at 2 MB, 5 files kept |
| `log_level` | `info` | `debug`, `info`, `warn`, `error` (can be changed at runtime) |
| `http.bind` / `http.port` | `0.0.0.0` / 8080 | API and UI listener |
| `http.require_auth` | true | require the API token for `/api/*` (`/api/v1/health` is always open) |
| `http.api_token` | generated | fixed token; otherwise one is generated into `data_dir/api_token` (mode 0600) |
| `bus.serial[]` | [] | `{ "path": "/dev/ttyACM0", "baud": 115200 }` per wired line |
| `bus.wifi_enabled` | true | TCP server + UDP discovery beacon for Wi-Fi devices |
| `bus.tcp_port` / `bus.discovery_port` | 47801 / 47800 | |
| `bus.auto_adopt` | false | add new devices without asking (handy for a first install) |
| `bus.offline_after_s` | 100 | a device is offline when silent this long (heartbeat is 30 s) |
| `local_gpio.chip` | `/dev/gpiochip0` | |
| `local_gpio.outputs[]` / `inputs[]` | [] | `{ "line": 17, "active_high": false, "name": "Gate" }` |
| `timezone` | system | IANA name for schedules, e.g. `Asia/Jerusalem` |
| `updates.url` | "" | firmware manifest URL ([07](07_Firmware_Update.md)) |
| `updates.check_hours` | 24 | |

`domid -c file --check-config` validates a file without starting the daemon.
`domid -c file --print-token` prints the API token.

## Files in `data_dir`

| File | Content |
|------|---------|
| `state.json` | registry, rooms, bindings, scenes, automations, faults. Written atomically (temp file, fsync, rename) 1 s after a change. After a failed write it is retried every 30 s, and a `HUB_STORAGE` fault is raised |
| `state.backup.json` | last good state, refreshed hourly. Loaded automatically if `state.json` is corrupted |
| `api_token` | generated API token |
| `firmware/*.dfw` | firmware images |
| `crash.log` | backtraces of crashes |

## Device handling

* **Pairing.** A `PAIRING` broadcast creates a *pending* entry (UI: *New
  devices*), which is dropped after 2 min of silence. Adopting it picks the
  lowest free address, or the old address if the serial number is known, and
  sends `ACK_PAIR`. The device must confirm within 30 s.
* **Wake-up.** The hub answers `WAKE_UP` with the time and refreshes the info
  block, so firmware version and uptime are always current.
* **Ready → sync.** After `READY` the hub reads the real relay states
  (`GET_ALL_IO`) and pushes the configuration it owns: power-up defaults,
  interlocks, auto-off timers, fallback bindings and LED states. A failed push
  is retried on the next sync.
* **Offline.** No frame for `offline_after_s` seconds, or the TCP or serial
  link closed, marks the device offline, raises a `HUB_DEVICE_OFFLINE` fault and
  fires `device_offline` automations.
* **Removal** sends `RESET` (unless `?reset=0`) and deletes its bindings and
  scene actions.

## Security

* The API needs a bearer token (`Authorization: Bearer …`, or `?token=` for
  EventSource), compared in constant time. Refused requests are logged.
* Responses carry `X-Content-Type-Options`, `X-Frame-Options` and `Referrer-Policy`.
* The service runs as user `domi` with systemd sandboxing (`ProtectSystem=strict`,
  `NoNewPrivileges`, device allow-list for tty and gpiochip).
* Known gaps, on the roadmap ([11](11_Decisions.md)): plain HTTP on the LAN, no
  per-user accounts, unencrypted Wi-Fi device links.
