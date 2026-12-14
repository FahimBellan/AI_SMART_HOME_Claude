# 05 · Bindings, scenes and automations

There are three ways to make things happen. They are listed from the simplest
to the most flexible. All of them are edited in the web UI, through the API
([06](06_REST_API.md)) or with `domictl` ([08](08_CLI.md)).

Devices are named by id (see *Devices*). Ports, buttons and sensors count from **0**
in the API (the UI shows them from 1).

## Bindings: button → output

```json
{
  "source": { "device": 18, "input": 3, "event": "click" },
  "target": { "device": 19, "port": 7 },
  "action": "toggle",
  "pulse_ms": 1000,
  "led": 0,
  "enabled": true
}
```

| Field | Values |
|-------|--------|
| `source.event` | `click`, `long_press`, `press`, `release` |
| `action` | `toggle`, `on`, `off`, `pulse` (`pulse_ms`) |
| `led` | LED index on the source Key that mirrors the output, -1 = none |

One button can have several bindings (for example click toggles the ceiling
light and long press turns off the whole floor), and one output can be bound
to many buttons. The hub also pushes non-pulse bindings into the target relay
as **fallback bindings** (16 per relay), so they keep working while the hub is
down. Which buttons can do this depends on the wiring:
[02 · Fallback](02_Device_Core.md#fallback-bindings).

## Scenes: many outputs at once

```json
{ "name": "Good night",
  "actions": [ { "device": 19, "port": 0, "state": "off" },
               { "device": 19, "port": 7, "state": "on" } ] }
```

`state` is `on`, `off` or `toggle`. A scene runs from the UI, the API
(`POST /scenes/{id}/run`), an automation, or a long press through an automation.

## Automations: trigger → conditions → actions

```json
{
  "name": "Hall light on motion at night",
  "enabled": true,
  "trigger":    { "type": "sensor", "device": 20, "sensor": 1, "op": "==", "value": 1 },
  "conditions": [ { "type": "time_between", "from": "18:00", "to": "06:00" },
                  { "type": "sensor", "device": 20, "sensor": 0, "op": "<", "value": 80 } ],
  "actions":    [ { "type": "set", "device": 19, "port": 4, "state": "on" },
                  { "type": "delay", "ms": 120000 },
                  { "type": "set", "device": 19, "port": 4, "state": "off" } ],
  "cooldown_s": 0
}
```

### Triggers

| `type` | Fields | Fires when |
|--------|--------|-----------|
| `sensor` | `device`, `sensor`, `op` (`< > <= >= == !=`), `value` | the comparison **becomes** true. It is edge triggered, so it fires once per crossing and not on every report |
| `time` | `at` "HH:MM", optional `days` [0 = Sunday … 6] | that minute, local time (`timezone` in the config) |
| `input` | `device`, `input`, `event` | a button event; it can be combined with bindings |
| `output` | `device`, `port`, optional `state` "on"/"off" | an output changes, whatever caused the change |
| `device_offline` | `device` | the hub loses contact with the device |

### Conditions (all must hold)

| `type` | Fields |
|--------|--------|
| `sensor` | `device`, `sensor`, `op`, `value`, using the last known value |
| `time_between` | `from`, `to` "HH:MM"; ranges past midnight work (`22:00`–`06:00`) |
| `output` | `device`, `port`, `state` "on"/"off" |

### Actions (run in order)

| `type` | Fields |
|--------|--------|
| `set` | `device`, `port`, `state` (`on`/`off`/`toggle`) |
| `pulse` | `device`, `port`, `ms` |
| `scene` | `scene` (id) |
| `delay` | `ms` (1 … 86 400 000). The remaining actions run later and are not lost while waiting |
| `notify` | `message`. It is logged and pushed to every open UI as a notification event |

`cooldown_s` is the minimum time between two runs. A failed action raises a
`HUB_AUTOMATION` fault that names the automation.

### Examples

*Boiler on weekdays at 06:30 for one hour* (the relay's auto-off is the safety net):

```json
{ "name": "Boiler morning", "trigger": { "type": "time", "at": "06:30", "days": [1,2,3,4,5] },
  "actions": [ { "type": "set", "device": 19, "port": 2, "state": "on" },
               { "type": "delay", "ms": 3600000 },
               { "type": "set", "device": 19, "port": 2, "state": "off" } ] }
```

*Porch light when it gets dark* (photocell on sensor 0):

```json
{ "name": "Porch at dusk", "trigger": { "type": "sensor", "device": 20, "sensor": 0, "op": "<", "value": 50 },
  "actions": [ { "type": "set", "device": 19, "port": 9, "state": "on" } ], "cooldown_s": 3600 }
```

*Warn when the 2nd floor panel drops off the bus:*

```json
{ "name": "Panel 2 offline", "trigger": { "type": "device_offline", "device": 21 },
  "actions": [ { "type": "notify", "message": "2nd floor relay panel is offline" } ] }
```

## Validation

The hub checks every binding, scene and automation before it saves it, and
rejects bad input with HTTP 400 and a message that names the field, for
example `trigger.at must be HH:MM`. Nothing invalid is ever stored.
