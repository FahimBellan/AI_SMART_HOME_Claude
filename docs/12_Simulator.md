# 12 · Simulator (`domi-sim`)

`domi-sim` runs the **real device core** (`common/src/domi_node.c`) on a PC,
with a POSIX HAL (`sim/sim_hal.c`). It behaves exactly like a board: it pairs,
wakes up, forwards, handles fallback, updates its firmware and keeps its
"EEPROM" in a file. The end-to-end tests and `make demo` use it, and you can
use it to try automations before touching the house.

```
domi-sim [--type key|relay|sense] [--outputs N] [--inputs N] [--leds N] [--sensors N]
         [--tcp HOST:PORT | --discover [UDP_PORT] | --serial PATH [--baud B]]
         [--nvm FILE] [--fw X.Y.Z] [--pn PART] [--quiet]
```

| Option | Default |
|--------|---------|
| `--type` | `relay` (8 outputs, 2 inputs); `key` = 6 inputs, 6 LEDs; `sense` = 4 sensors |
| `--tcp` | `127.0.0.1:47801` (the Wi-Fi path of the hub) |
| `--discover` | wait for the hub's UDP beacon, as an ESP32 does |
| `--serial` | a serial port or a pty (`socat -d -d pty,raw,echo=0 pty,raw,echo=0`) to test the wired path |
| `--nvm` | `domi-sim-<type>.nvm` in the current directory; delete it to factory-reset |
| `--fw` | `1.0.0`; an over-the-bus update changes it after the reboot |

## Interactive commands (stdin)

| Command | Effect |
|---------|--------|
| `press <i>` / `release <i>` | button i down / up |
| `click <i>` | press for 120 ms |
| `hold <i> <ms>` | press for ms, e.g. `hold 0 1500` for a long press |
| `sensor <i> <value>` | set a sensor's raw value (light 0…1023, motion 0/1, temperature and humidity × 10) |
| `status` | state, address, serial, firmware, output bits |
| `reboot` · `factory-reset` · `quit` | |

## Output (stdout, one event per line)

`SIM …` start · `STATE PAIRING|WAKING|READY|FW_UPDATE` · `PAIRED 0x0010` ·
`UNPAIRED` · `OUT <port> <0|1>` · `LED <i> <0|1>` · `ERROR 0x0c` · `IDENTIFY` ·
`FW BEGIN|OK|FAIL` · `REBOOT fw=x.y.z` · `UPLINK up|down`.

These lines are stable: the end-to-end test parses them.

## Example session

```bash
make hub && make demo &                       # hub on :8080 with auto-adopt
build/domi-sim --type key --inputs 4 --tcp 127.0.0.1:8081 --nvm /tmp/k.nvm
click 0
hold 1 1500
```

`make demo` (`tools/domi.py sim demo`) starts a hub with `auto_adopt` on and
five simulated devices. Their logs are in the printed work directory.
