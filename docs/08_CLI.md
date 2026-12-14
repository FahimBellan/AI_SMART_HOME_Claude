# 08 · Command line: `domictl`

`domictl` is installed on the hub next to `domid`. Use it over SSH
(`ssh pi@domi.local`), from scripts, or from any Linux PC with `--host`.

```
domictl [--host H] [--port P] [--token T] [--json] <command>
```

* `--host` / `--port`: default `127.0.0.1:8080`.
* Token lookup order: `--token`, `$DOMI_TOKEN`, `/var/lib/domi/api_token`
  (readable by root only, so use `sudo domictl …` on the hub), then `~/.config/domi/token`.
* `--json` prints raw API JSON (for scripts and `jq`).
* The exit code is 0 on success and 1 on an error; the error message goes to stderr.

## Commands

| Command | What it does |
|---------|--------------|
| `status` | hub version, uptime, devices online, bus statistics |
| `devices` | table of devices: id, type, name, room, part number, firmware, online, link |
| `device <id>` | outputs with states, buttons, sensors, firmware, serial |
| `on\|off\|toggle <id> <port>` | switch an output |
| `pulse <id> <port> <ms>` | momentary output |
| `pending` | devices waiting to be added |
| `adopt <temp_id> [name] [room]` | add one |
| `reject <temp_id>` | ignore one |
| `rename <id> <name> [room]` | |
| `output <id> <port> key=value…` | configure: `name=`, `room=`, `kind=`, `auto_off_s=`, `interlock_with=`, `default_on=`, `hidden=` |
| `input <id> <index> <name>` | name a button |
| `remove <id> [--keep-config]` | remove (factory-resets the device unless `--keep-config`) |
| `identify\|reboot\|diag <id>` | blink / reboot / diagnostics |
| `errors <id> [--clear]` | the device's stored error log |
| `faults [--all]` · `ack <id\|all>` | fault register |
| `logs [lines] [level]` · `loglevel <level>` | hub log |
| `rooms` · `room add <name> [floor]` · `room rm <id>` | |
| `bindings` · `bind <src> <input> <event> <dst> <port> [toggle\|on\|off\|pulse] [led]` · `unbind <id>` | |
| `scenes` · `scene run <id>` · `scene add '<json>'` · `scene rm <id>` | |
| `automations` · `automation add '<json>'` · `automation rm <id>` | ([05](05_Automations.md)) |
| `fw list\|jobs\|check` · `fw upload <file.dfw>` · `fw update <id> [version]` · `fw cancel <id>` | ([07](07_Firmware_Update.md)) |
| `events` | stream live events until Ctrl-C |
| `api <METHOD> <path> [json]` | any API call, e.g. `domictl api GET /api/v1/system` |

## Examples

```bash
domictl devices
domictl adopt 1554772447 "Panel 1st floor" living_room
domictl output 19 6 name=Pump kind=pump auto_off_s=300
domictl bind 18 3 click 19 7 toggle 0
domictl automation add '{"name":"Night","trigger":{"type":"time","at":"23:30"},"actions":[{"type":"scene","scene":2}]}'
domictl events | grep output
```
