# 01 · DomiBus protocol (version 1)

DomiBus is the single protocol between the Domi Hub and every device. It is
based on the L1–L4 frame of the *Actuator Architecture* document. I added two
header bytes: SEQ for reliable delivery, and CTL for acknowledgements and the
protocol version. The same bytes travel over UART, RS-485 and TCP. Source code:
`common/src/domi_proto.[ch]`, `domi_cmd.h`, `domi_types.h`.

## Physical layer

| Transport | Default | Notes |
|-----------|---------|-------|
| UART (TTL) | 115200 8N1 | Short runs inside a box. Use `DOMI_BAUD` 38400 or 9600 for long cables. |
| RS-485 | 115200 8N1 half duplex | `DOMI_RS485_DE=<pin>` drives the transceiver. Recommended for new wiring between floors. |
| USB serial | 115200 | Mega to Raspberry Pi: no 5 V / 3.3 V level problem. |
| TCP (Wi-Fi) | port 47801 | The stream is identical to UART. The hub broadcasts `DOMIHUB1 <tcp_port> <hub_id>` on UDP 47800 every 2 s, and Wi-Fi devices connect to the sender. |

## Frame

All multi-byte fields are big-endian.

| Offset | Size | Field | Description |
|-------:|-----:|-------|-------------|
| 0 | 1 | START | `0x7E` |
| 1 | 2 | SRC | sender address |
| 3 | 1 | TAG | traffic class given at pairing (`0x01` control, `0xFF` broadcast) |
| 4 | 2 | DST | receiver address |
| 6 | 1 | SEQ | sender's sequence number, `0` = untracked |
| 7 | 1 | CTL | bits 7–6 protocol version (1), bit 0 `ACK_REQ`, bit 1 `REPLY`, other bits 0 |
| 8 | 2 | L3_LEN | length of CMD + DATA (1…256) |
| 10 | 3 | L3_CRC | CRC-24/OpenPGP over CMD + DATA |
| 13 | 2 | L2_CRC | CRC-16/CCITT-FALSE over bytes 1…12 |
| 15 | 1 | CMD | command id |
| 16 | n | DATA | 0…255 bytes (128 on ATmega328P builds) |
| 16+n | 1 | END | `0x7F` |

The overhead is 17 bytes. The parser (`domi_parser_feed`) resynchronises on the
next `0x7E` after any error. It checks the header CRC before it trusts L3_LEN,
so a corrupted length cannot make it wait for a huge frame. It drops a frame
that stalls for more than 200 ms between bytes, and it counts OK, CRC and
format errors. The counters show up in diagnostics.

### CRCs

| CRC | Polynomial | Init | Reflect | XorOut | Check ("123456789") |
|-----|-----------|------|---------|--------|---------------------|
| CRC-16/CCITT-FALSE | 0x1021 | 0xFFFF | no | 0 | 0x29B1 |
| CRC-24/OpenPGP | 0x864CFB | 0xB704CE | no | 0 | 0x21CF02 |
| CRC-32 (ISO-HDLC), NVM and firmware | 0x04C11DB7 | 0xFFFFFFFF | yes | 0xFFFFFFFF | 0xCBF43926 |

## Addressing

| Address | Meaning |
|---------|---------|
| `0x0000` | none / not assigned |
| `0x0001` | Domi Hub (default; `0x0001`–`0x000F` are reserved for hubs) |
| `0x0010`–`0xEFFF` | devices, assigned by the hub at pairing |
| `0xF000`–`0xFFEF` | reserved; `0xF100` is the hub's own GPIO, as a virtual device in the API only |
| `0xFFFE` | pairing: source of an unpaired device, destination of `ACK_PAIR` |
| `0xFFFF` | broadcast |

## Reliability

* A sender that needs confirmation sets `ACK_REQ` and a non-zero `SEQ`. The
  receiver answers with `RESULT`, with `REPLY` set and the same `SEQ`.
* Hub → device: one request in flight per device, with a 400 ms timeout
  (longer for firmware chunks) and 2 retries. Then the request fails with
  `TIMEOUT`.
* Device → hub events (`INPUT_EVENT`, `IO_CHANGED`, `SENSOR_REPORT`,
  `ERROR_EVENT`) are retried twice after 250 ms if no `RESULT` comes back. Up to
  3 events can be pending at the same time.
* Both sides drop duplicates: the same (SRC, SEQ) within 2 s is answered again
  but not executed twice, so a toggle never runs twice.

## Commands

IDs `0x01`–`0x12` are the original document's numbers (`0x0E` stays reserved).
`0x13` and up are additions.

| ID | Name | Direction | DATA | Reply DATA (after status, req_cmd) |
|----|------|-----------|------|------------------------------------|
| 01 | RESULT | both | status u8, req_cmd u8, data… | — |
| 02 | ERROR_EVENT | dev→hub | code u8, timestamp u64 (unix ms, 0 = unknown) | — |
| 03 | PAIRING | dev→hub (broadcast) | temp_id u32, info block | — |
| 04 | WAKE_UP | dev→hub | last_error u8, info block | hub: unix_ms u64 |
| 05 | READY | dev→hub | — | — |
| 06 | HEARTBEAT | dev→hub | uptime_s u32, state u8, error_count u8 | — |
| 07 | SET_PARAM | hub→dev | param u8, value… | — |
| 08 | GET_PARAM | hub→dev | param u8 | value… |
| 09 | SET_IO | hub→dev | port u8, state u8 (0 off, 1 on, 2 toggle) | port u8, state u8 |
| 0A | GET_IO | hub→dev | port u8 | port u8, state u8 |
| 0B | SET_ALL_IO | hub→dev | mask u64, state u8 | states u64 |
| 0C | GET_ALL_IO | hub→dev | mask u64 (optional) | states u64 |
| 0D | ACK_PAIR | hub→0xFFFE | temp_id u32, hub_id u16, dev_id u16, tag u8, unix_ms u64 | (device replies from its new address) |
| 0F | RESET | hub→dev | — | factory reset, then pairing |
| 10 | DIAGNOSTICS | hub→dev | — | 34 bytes, see below |
| 11 | PING | hub→dev | any (`"identify"` blinks the status LED) | echo |
| 12 | FIRMWARE_UPDATE | hub→dev | sub u8 … ([07](07_Firmware_Update.md)) | — |
| 13 | GET_INFO | hub→dev | — | info block |
| 14 | INPUT_EVENT | dev→hub | input u8, event u8 (1 press, 2 release, 3 click, 4 long press), count u8 | — |
| 15 | SENSOR_REPORT | dev→hub | n × {index u8, kind u8, scale i8, value i32} | — |
| 16 | IO_CHANGED | dev→hub | states u64, changed u64, source u8 (0 command, 1 fallback, 2 timer, 3 local, 4 boot) | — |
| 17 | SET_LED | hub→dev | led u8, mode u8 (0 off, 1 on, 2 blink) | — |
| 18 | GET_ERROR_LOG | hub→dev | start u8 | total u8, n × {code u8, ts u64} |
| 19 | CLEAR_ERROR_LOG | hub→dev | — | — |
| 1A | SET_FALLBACK | hub→dev | slot u8 (0xFF = clear all), src u16, input u8, event u8, port u8, action u8 (0 toggle, 1 on, 2 off) | — |
| 1B | REBOOT | hub→dev | — | reply, then reboot |
| 1C | PULSE_IO | hub→dev | port u8, duration_ms u32 | — |
| 1D | TIME_SYNC | hub→broadcast | unix_ms u64 | — |

### RESULT status codes

`00` OK · `01` ERROR · `02` INVALID_PARAM · `03` UNKNOWN_CMD · `04` PORT_UNAVAILABLE ·
`05` BUSY · `06` NOT_SUPPORTED · `07` DENIED (maintenance mode, not paired, interlock dead time) ·
`08` FLASH_ERROR · `09` CRC_ERROR · `0A` PENDING. `80` TIMEOUT exists only inside the hub.

### Info block (38 bytes)

| Off | Size | Field |
|----:|-----:|-------|
| 0 | 1 | device type (1 Key, 2 Relay, 3 Hub, 4 Sense) |
| 1 | 1 | hardware revision |
| 2 | 4 | firmware version `0x00MMmmpp` |
| 6 | 4 | serial number (random, created at first boot, survives factory reset) |
| 10 | 4 | outputs, inputs, LEDs, sensors (u8 each) |
| 14 | 16 | part number, e.g. `DR-MEGA-36`, zero padded |
| 30 | 4 | DomiCore version |
| 34 | 4 | uptime seconds |

### Diagnostics (34 bytes)

uptime_s u32 · state u8 · op_mode u8 · outputs u64 · free_ram u16 · temperature
(0.1 °C, `0x8000` unknown) i16 · reset_reason u8 · frames_ok u16 · crc_errors u16 ·
format_errors u16 · error_log_count u8 · last_error u8 · hub_lost_count u16 ·
forwarded_frames u16 · links u8 · input_states u16.

### Parameters (SET_PARAM / GET_PARAM)

| ID | Name | Type | R/W | Default |
|----|------|------|-----|---------|
| 0 | DEVICE_NAME | char[20] | RW | "" |
| 1 | DEVICE_PN | char[16] | R | from firmware |
| 2 | FW_VERSION | u32 | R | |
| 3 | DEVICE_ID | u16 | R | |
| 4 | PORTS_AVAILABLE | u64 mask | RW | all outputs |
| 5 | PORT_DEFAULTS | u64 mask | RW | 0 (all off at power-up) |
| 6 | DEVICE_STATUS | u8 0/1 paired | R | |
| 7 | REMOTE_SIDE_ID | u16 hub | R | |
| 8 | PAIRING_RETRY | u8 fast attempts | RW | 60 |
| 9 | LAST_PAIRING_TS | u64 | R | |
| 10 | ERROR_LOG_ADDR | u16 | R | |
| 11 | OPERATIONAL_MODE | u8 0 normal, 1 maintenance (outputs off, SET_IO denied), 2 diagnostic | RW | 0 |
| 12 | TAG | u8 | RW | 1 |
| 13 | FIRST_BOOT | u8 | R | |
| 32 | HEARTBEAT_S | u16 (5…3600) | RW | 30 |
| 33 | RESTORE_LAST | u8 (restore last states instead of defaults at power-up) | RW | 0 |
| 34 | INTERLOCKS | 8 × {a u8, b u8}, 0xFF = unused | RW | none |
| 35 | AUTO_OFF | 8 × {port u8, seconds u32} | RW | none |
| 36 | LONG_PRESS_MS | u16 | RW | 800 |
| 37 | SENSOR_INTERVAL_S | u16 | RW | 60 |
| 38 | SENSOR_DELTA | i32 | RW | 10 |
| 40 | HW_REV | u8 | R | |
| 41 | DEVICE_TYPE | u8 | R | |
| 42 | SERIAL | u32 | R | |

## Device lifecycle

```
          power-up
             │
   paired? ──no──► PAIRING: broadcast PAIRING(temp_id, info) every 1 s
     │                       (after PAIRING_RETRY tries: every 5 s)
    yes                         │ hub user clicks "Add" → ACK_PAIR(temp_id, id…)
     │                          ▼
     ▼                   store id → reply OK → READY
   WAKING: WAKE_UP every 500 ms ×20, then every 5 s
     │     (after 5 min: log MAIN_UNIT_NOT_RESPONDING, keep trying, never reset)
     │  hub replies RESULT(OK, unix_ms)
     ▼
   READY: send READY + IO_CHANGED(boot); HEARTBEAT every HEARTBEAT_S with ACK
     │  no frame from hub for 3×HEARTBEAT_S + 5 s, or Wi-Fi TCP closed
     └──────────► WAKING (hub lost; fallback bindings active)

   Hub answers WAKE_UP/HEARTBEAT with DENIED (device unknown) → factory reset → PAIRING
```

When the hub sees `PAIRING` from a serial number it already knows (for
example a device that was factory reset by mistake), it offers the old address
back. Adding the device restores its name, outputs and bindings.

## Forwarding (relays with downlinks)

Link 0 is the uplink. Frames from a downlink that are not for the device go up
the uplink. The device learns the route for the sender (8 entries, least
recently used). Frames from the uplink that are not for the device go down to
the learned link, or to every downlink when the route is unknown or the frame
is a broadcast or pairing frame. A Key on the 2nd-floor Mega therefore reaches
the hub through two Megas with no configuration.

## Versioning rules

* CTL bits 7–6 carry the protocol version. A receiver drops frames with an
  unknown major version and counts them as format errors.
* New commands get new IDs. A device answers `UNKNOWN_CMD` to IDs it does not know.
* New fields go at the end of a payload. Receivers ignore extra bytes and
  check the minimum length.
