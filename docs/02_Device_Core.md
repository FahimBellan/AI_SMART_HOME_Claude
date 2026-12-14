# 02 · Device core (DomiCore)

`common/src/` is a portable C99 library that holds all device logic. It is
the same code in the Arduino firmware, the unit tests (`tests/unit/test_common.c`)
and the PC simulator (`sim/`). It uses no heap and makes no blocking calls,
and every buffer is static. On an ATmega328P it needs about 18 KB flash and
1.2 KB RAM with a 128-byte frame payload.

| File | Content |
|------|---------|
| `domi_types.h` | addresses, device types, version macros, big-endian helpers |
| `domi_crc.[ch]` | CRC-16, CRC-24, CRC-32 (bitwise, small flash) |
| `domi_proto.[ch]` | frame encoder, streaming parser |
| `domi_cmd.h` | command IDs, status codes, payload constants |
| `domi_errors.[ch]` | error codes, severities, names (host only) |
| `domi_hal.h` | hardware abstraction table |
| `domi_node.[ch]` | the device: lifecycle, commands, I/O, timers, forwarding, fallback |
| `domi_store.c` | NVM: factory block, profile, outputs, fallback table |
| `domi_errlog.c` | 50-entry error log ring in NVM |

## Using it

```c
static domi_node_t node;
static domi_parser_t parsers[2];          // one per link
static const domi_node_desc_t desc = {
    DOMI_DEV_RELAY, /*hw_rev*/1, DOMI_VERSION(1,0,0), "DR-MEGA-36",
    /*outputs*/36, /*inputs*/2, /*leds*/0, /*sensors*/0, /*links*/2, /*nvm_base*/0 };

void setup(void) { domi_node_init(&node, &desc, &MY_HAL, &my_ctx, parsers); }
void loop(void)  { domi_node_poll(&node); }    // call as often as possible
```

`domi_node_set_output()` switches an output from product code.
`domi_node_error()` records an error. `domi_node_uplink_up()` and
`domi_node_uplink_down()` report Wi-Fi connection changes.
`domi_node_factory_reset()` clears the pairing.

## HAL (`domi_hal.h`)

Mandatory: `millis`, `link_write`, `link_read`, `nvm_read`, `nvm_write`,
`random32`, `reboot`.

Optional (NULL when absent): `nvm_commit` (flash-emulated EEPROM),
`output_write`, `input_read` (true = pressed, already corrected for the active
level), `led_write`, `sensor_read`, `watchdog_kick`, `reset_reason`,
`temperature_dC`, `free_ram`, `fw_begin`/`fw_write`/`fw_finish`/`fw_abort`
(OTA), and `notify` (state changes for a status LED).

Implementations: `firmware/libraries/DomiPlatform` (Arduino AVR/ESP32/RP2040),
`sim/sim_hal.c` (Linux) and `tests/unit/fake_hal.h` (virtual clock).

## NVM layout (800 bytes from `nvm_base`)

| Offset | Size | Content | Survives factory reset |
|-------:|-----:|---------|:----------------------:|
| 0 | 16 | factory block: magic, serial number, CRC | yes |
| 16 | 184 | profile (`domi_profile_t`): pairing, params, interlocks, auto-off, CRC-32 | no |
| 200 | 16 | last output states + CRC (only with RESTORE_LAST, written 5 s after the last change to spare the EEPROM) | no |
| 216 | 128 | 16 fallback bindings × 8 bytes | no |
| 344 | 456 | error log: header + 50 × {code u8, ts u64} | yes |

A profile with a bad CRC or an unknown layout is replaced by defaults, and the
device logs `NVM_CORRUPTED`. A blank EEPROM (first boot) loads the defaults
without an error.

## Outputs

* `SET_IO`, `SET_ALL_IO`, `PULSE_IO` and local code all go through one
  function. It checks PORTS_AVAILABLE, maintenance mode and interlocks, writes
  the pin and reports `IO_CHANGED` with the source.
* **Interlocks** (8 pairs) are for motors such as shutters (up/down) or a pump
  with two directions. Switching one side on switches the other side off first
  and turns the requested side on after 300 ms of dead time, so a motor is
  never driven both ways.
* **Auto-off** (8 ports) switches the port off N seconds after it turned on,
  for example a pump after 5 min or a boiler after 2 h. This matches the timers
  in today's code. It runs in the relay, so it works without the hub.
* **Pulses** (4 at once) are momentary outputs, for example a gate opener.
* **Power-up**: PORT_DEFAULTS, or the last saved states with RESTORE_LAST.

## Inputs

Inputs are debounced (20 ms) and produce `PRESS`, `RELEASE` and either `CLICK`
(released before LONG_PRESS_MS) or `LONG_PRESS` (held for LONG_PRESS_MS,
default 800 ms). I left double click out on purpose, because it would delay
every single click.

## Sensors

Each sensor is polled every second. It is reported at once when the value
changes by at least SENSOR_DELTA (motion and contact: any change), and every
SENSOR_INTERVAL_S in any case.

## LEDs

`SET_LED` turns an LED off, on or blinking (500 ms). The hub mirrors bound
outputs on Key LEDs.

## Fallback bindings

The hub pushes up to 16 bindings into each relay: *(source device, input,
event) → (port, toggle/on/off)*. They only run while the relay is not READY,
which means the hub is unreachable. Sources are:

* the relay's own inputs, and
* `INPUT_EVENT` frames from Keys **below** the relay. The relay sees them pass
  on their way up.

So on the house wiring, a Nano on the 2nd-floor Mega can still switch the 2nd
and the 1st floor relays when the Pi is down. A Key on the 1st-floor Mega
cannot reach the 2nd-floor relays in fallback, because its frames never go
through the 2nd-floor Mega. When the hub comes back, the relay sends
`IO_CHANGED(boot)` and the hub picks up every change made in the meantime.

## Error log

`domi_node_error(code)` writes `{code, unix_ms}` to the NVM ring (50 entries,
oldest overwritten) and sends `ERROR_EVENT` to the hub when READY. To protect
the EEPROM, the same code is stored at most once every 10 seconds. Communication
errors such as CRC or format errors are only counted and stored, never
reported one by one. The hub reads the log with `GET_ERROR_LOG`. Timestamps
come from `ACK_PAIR`, `WAKE_UP` replies and the hourly `TIME_SYNC`; before the
first sync they are 0.

## Watchdog and reset reasons

The Arduino HAL enables the hardware watchdog (AVR 2 s, ESP32 5 s, RP2040 4 s)
and kicks it in every poll. After a reset caused by the watchdog or a brownout,
the core logs `WATCHDOG_RESET` or `BROWNOUT_RESET` and reports it in `WAKE_UP`.

## Factory reset

There are three ways: the hub sends `RESET` (when you remove a device), the
hub answers `DENIED` to a device it does not know, or the reset pin is held low
for 5 s at power-up. A factory reset keeps the serial number and the error log.
