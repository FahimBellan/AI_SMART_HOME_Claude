# 00 · System overview

## Products

| Product | Role | Talks to | Keeps working without the hub? |
|---------|------|----------|--------------------------------|
| **Domi Key** (A) | Buttons and LEDs in the wall. Sends `INPUT_EVENT` (press, release, click, long press). Lights its LEDs on command. | Hub, through a Domi Relay when wired to one | Its button events still reach a Domi Relay upstream, which runs its stored fallback bindings |
| **Domi Relay** (B) | Relays in the electrical panel. Executes `SET_IO`/`PULSE_IO`, enforces interlocks and auto-off timers, and forwards frames for downstream devices. | Hub (uplink), Keys and other Relays (downlinks) | Yes: local buttons and fallback bindings, timers, interlocks |
| **Domi Hub** (C) | The brain. It keeps the registry of devices, rooms, bindings, scenes and automations, serves the web UI and API, and updates firmware. | Every device, tablet, phone, other apps | n/a |
| **Domi Sense** (D) | Reports sensor values on change and periodically. | Hub | Reports wait until the hub is back |

## Architecture

```
            tablet / phone / other apps            SSH: domictl
                     │ HTTP + SSE (REST API)          │
            ┌────────┴──────────────────────────────┴──────┐
            │  Domi Hub (Raspberry Pi 4, domid)            │
            │  registry · bindings · scenes · automations  │
            │  firmware store · faults · logs · web UI     │
            └──┬──────────────┬──────────────────┬─────────┘
   USB/UART/RS-485│        TCP (Wi-Fi)       GPIO (hub's own relays/buttons)
               │              │
     ┌─────────┴───────┐   ┌──┴─────────────┐
     │ Domi Relay      │   │ Domi Key ESP32 │  (Wi-Fi devices find the hub by a UDP beacon)
     │ Mega, 1st floor │   └────────────────┘
     └─┬──────┬────────┘
       │      │ Serial1..3 (downlinks)
       │   ┌──┴──────────────┐
       │   │ Domi Relay      │──── Domi Key (Nano) ×n
       │   │ Mega, 2nd floor │
       │   └─────────────────┘
       └── Domi Key (Nano) ×n
```

* **One protocol everywhere.** Every frame is a DomiBus frame
  ([01](01_DomiBus_Protocol.md)), on UART, RS-485 or TCP alike.
* **One device core.** Every product runs `common/src/domi_node.c`
  ([02](02_Device_Core.md)). A product sketch only describes its pins. The same
  core runs in the unit tests and in the PC simulator.
* **Tree topology.** A Relay with several UARTs forwards frames between its
  uplink (towards the hub) and its downlinks. It learns where each address
  lives, so the hub does not have to know the wiring.
* **The hub decides, devices execute.** Keys do not know which light a button
  controls. The hub owns the bindings, and stores a copy of the ones that can
  work locally in the relay (*fallback bindings*), so the lights still work
  when the hub is down.

## Life of a button press

1. A Nano Key debounces button 3 and sends `INPUT_EVENT(input=3, CLICK)` to the hub.
2. The 2nd-floor Mega forwards it up and learns the Key's address. The 1st-floor Mega forwards it to the Pi.
3. `domid` finds the binding *Key 18 / button 3 / click → Relay 19 / port 7 / toggle*
   and sends `SET_IO(7, TOGGLE)` with ACK_REQ. Every Relay knows the route down.
4. The Relay switches the relay, replies `RESULT(OK)` and reports `IO_CHANGED`.
5. The hub updates the state, sends the new state to every open web UI over
   server-sent events, lights the Key's LED if the binding has one, and runs any
   automation triggered by that output.

If the hub is down, step 3 happens inside the Relay that sees the event go past
([02 · Fallback](02_Device_Core.md#fallback-bindings)).

## Where things are stored

| What | Where |
|------|-------|
| Device address, profile, interlocks, timers, fallback bindings, error log | Device EEPROM/flash (CRC protected) |
| Registry, names, rooms, bindings, scenes, automations, faults | Hub `/var/lib/domi/state.json` (atomic write, hourly backup) |
| Firmware images | Hub `/var/lib/domi/firmware/*.dfw` |
| Hub configuration | `/etc/domi/domid.json` |
| Logs | `/var/log/domi/domid.log` (rotated) and journald |
