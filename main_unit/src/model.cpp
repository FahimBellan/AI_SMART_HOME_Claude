/**
 * @file model.cpp
 * @brief JSON (de)serialisation and validation of the hub data model.
 */
#include "model.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <stdexcept>

extern "C" {
#include "domi_cmd.h"
#include "domi_types.h"
}

namespace domi {

const char *driverName(Driver d)
{
    switch (d) {
    case Driver::DomiBus: return "domibus";
    case Driver::LocalGpio: return "local_gpio";
    }
    return "?";
}

static Driver parseDriver(const std::string &s)
{
    if (s == "local_gpio") return Driver::LocalGpio;
    return Driver::DomiBus;
}

const char *deviceTypeName(uint8_t t)
{
    switch (t) {
    case DOMI_DEV_KEY: return "key";
    case DOMI_DEV_RELAY: return "relay";
    case DOMI_DEV_HUB: return "hub";
    case DOMI_DEV_SENSE: return "sense";
    case DOMI_DEV_HUB_LOCAL_IO: return "hub_local_io";
    default: return "unknown";
    }
}

const char *sensorKindName(int k)
{
    switch (k) {
    case DOMI_SENSOR_LIGHT: return "light";
    case DOMI_SENSOR_MOTION: return "motion";
    case DOMI_SENSOR_TEMPERATURE: return "temperature";
    case DOMI_SENSOR_HUMIDITY: return "humidity";
    case DOMI_SENSOR_CONTACT: return "contact";
    case DOMI_SENSOR_ANALOG: return "analog";
    case DOMI_SENSOR_POWER: return "power";
    default: return "generic";
    }
}

const char *inputEventName(int ev)
{
    switch (ev) {
    case DOMI_EV_PRESS: return "press";
    case DOMI_EV_RELEASE: return "release";
    case DOMI_EV_CLICK: return "click";
    case DOMI_EV_LONG_PRESS: return "long_press";
    case DOMI_EV_DOUBLE: return "double";
    default: return "unknown";
    }
}

int parseInputEvent(const std::string &s)
{
    if (s == "press") return DOMI_EV_PRESS;
    if (s == "release") return DOMI_EV_RELEASE;
    if (s == "click") return DOMI_EV_CLICK;
    if (s == "long_press") return DOMI_EV_LONG_PRESS;
    if (s == "double") return DOMI_EV_DOUBLE;
    throw std::invalid_argument("unknown input event '" + s + "'");
}

std::string versionString(uint32_t v)
{
    char b[16];
    std::snprintf(b, sizeof(b), "%u.%u.%u", DOMI_VERSION_MAJOR(v), DOMI_VERSION_MINOR(v), DOMI_VERSION_PATCH(v));
    return b;
}

uint32_t parseVersion(const std::string &s)
{
    unsigned a = 0, b = 0, c = 0;
    if (std::sscanf(s.c_str(), "%u.%u.%u", &a, &b, &c) < 2 || a > 255 || b > 255 || c > 255) {
        throw std::invalid_argument("invalid version '" + s + "' (expected X.Y.Z)");
    }
    return DOMI_VERSION(a, b, c);
}

int64_t unixMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

double Sensor::scaled() const { return static_cast<double>(value) * std::pow(10.0, scale); }

Output *Device::output(int port)
{
    for (auto &o : outputs) if (o.port == port) return &o;
    return nullptr;
}

Sensor *Device::sensor(int index)
{
    for (auto &s : sensors) if (s.index == index) return &s;
    return nullptr;
}

/* ------------------------------------------------------------------------ */
/* to JSON                                                                  */
/* ------------------------------------------------------------------------ */

json toJson(const Output &o)
{
    return {{"port", o.port}, {"name", o.name}, {"room", o.room}, {"kind", o.kind}, {"state", o.state},
            {"hidden", o.hidden}, {"default_on", o.default_on}, {"auto_off_s", o.auto_off_s},
            {"interlock_with", o.interlock_with}};
}

json toJson(const Sensor &s)
{
    json j = {{"index", s.index}, {"kind", sensorKindName(s.kind)}, {"kind_id", s.kind}, {"scale", s.scale},
              {"name", s.name}, {"valid", s.valid}};
    if (s.valid) {
        j["value"] = s.scaled();
        j["raw"] = s.value;
        j["updated_ms"] = s.updated_ms;
    }
    return j;
}

json toJson(const Device &d, bool runtime)
{
    char serial[12];
    std::snprintf(serial, sizeof(serial), "%08X", d.serial);
    json j = {{"id", d.id},
              {"driver", driverName(d.driver)},
              {"type", deviceTypeName(d.type)},
              {"type_id", d.type},
              {"name", d.name},
              {"room", d.room},
              {"fw_version", versionString(d.fw_version)},
              {"core_version", versionString(d.core_version)},
              {"hw_rev", d.hw_rev},
              {"serial", serial},
              {"part_number", d.part_number},
              {"num_leds", d.num_leds},
              {"tag", d.tag}};
    json outs = json::array(), ins = json::array(), sens = json::array();
    for (const auto &o : d.outputs) outs.push_back(toJson(o));
    for (const auto &i : d.inputs) ins.push_back({{"index", i.index}, {"name", i.name}});
    for (const auto &s : d.sensors) sens.push_back(toJson(s));
    j["outputs"] = outs;
    j["inputs"] = ins;
    j["sensors"] = sens;
    if (runtime) {
        j["online"] = d.online;
        j["last_seen_ms"] = d.last_seen_ms;
        j["link"] = d.link;
        j["uptime_s"] = d.uptime_s;
        j["last_error"] = d.last_error;
        j["error_events"] = d.error_events;
    }
    return j;
}

json toJson(const Room &r) { return {{"id", r.id}, {"name", r.name}, {"floor", r.floor}}; }

json toJson(const Binding &b)
{
    return {{"id", b.id}, {"enabled", b.enabled},
            {"source", {{"device", b.src_device}, {"input", b.input}, {"event", inputEventName(b.event)}}},
            {"target", {{"device", b.dst_device}, {"port", b.port}}},
            {"action", b.action}, {"pulse_ms", b.pulse_ms}, {"led", b.led}};
}

json toJson(const Scene &s)
{
    json a = json::array();
    for (const auto &x : s.actions) a.push_back({{"device", x.device}, {"port", x.port}, {"state", x.state}});
    return {{"id", s.id}, {"name", s.name}, {"actions", a}};
}

json toJson(const Automation &a)
{
    return {{"id", a.id}, {"name", a.name}, {"enabled", a.enabled}, {"trigger", a.trigger},
            {"conditions", a.conditions}, {"actions", a.actions}, {"cooldown_s", a.cooldown_s},
            {"last_fired_ms", a.last_fired_ms}};
}

/* ------------------------------------------------------------------------ */
/* from JSON                                                                */
/* ------------------------------------------------------------------------ */

template <typename T>
static T get(const json &j, const char *k, T def)
{
    if (!j.contains(k) || j.at(k).is_null()) return def;
    try {
        return j.at(k).get<T>();
    } catch (const json::exception &) {
        throw std::invalid_argument(std::string("field '") + k + "' has the wrong type");
    }
}

static uint16_t deviceRef(const json &j, const char *k)
{
    const int v = get<int>(j, k, -1);
    if (v <= 0 || v > 0xFFFF) throw std::invalid_argument(std::string("field '") + k + "' must be a device id");
    return static_cast<uint16_t>(v);
}

static void checkState(const std::string &s)
{
    if (s != "on" && s != "off" && s != "toggle") throw std::invalid_argument("state must be on, off or toggle");
}

Device deviceFromJson(const json &j)
{
    Device d;
    d.id = static_cast<uint16_t>(get<int>(j, "id", 0));
    d.driver = parseDriver(get<std::string>(j, "driver", "domibus"));
    d.type = static_cast<uint8_t>(get<int>(j, "type_id", 0));
    d.name = get<std::string>(j, "name", "");
    d.room = get<std::string>(j, "room", "");
    d.fw_version = parseVersion(get<std::string>(j, "fw_version", "0.0.0"));
    d.core_version = parseVersion(get<std::string>(j, "core_version", "0.0.0"));
    d.hw_rev = static_cast<uint8_t>(get<int>(j, "hw_rev", 0));
    d.serial = static_cast<uint32_t>(std::stoul(get<std::string>(j, "serial", "0"), nullptr, 16));
    d.part_number = get<std::string>(j, "part_number", "");
    d.num_leds = get<int>(j, "num_leds", 0);
    d.tag = static_cast<uint8_t>(get<int>(j, "tag", 1));
    if (j.contains("outputs")) {
        for (const auto &o : j["outputs"]) {
            Output x;
            x.port = get<int>(o, "port", 0);
            x.name = get<std::string>(o, "name", "");
            x.room = get<std::string>(o, "room", "");
            x.kind = get<std::string>(o, "kind", "light");
            x.state = get<bool>(o, "state", false);
            x.hidden = get<bool>(o, "hidden", false);
            x.default_on = get<bool>(o, "default_on", false);
            x.auto_off_s = get<int>(o, "auto_off_s", 0);
            x.interlock_with = get<int>(o, "interlock_with", -1);
            d.outputs.push_back(x);
        }
    }
    if (j.contains("inputs")) {
        for (const auto &i : j["inputs"]) d.inputs.push_back({get<int>(i, "index", 0), get<std::string>(i, "name", "")});
    }
    if (j.contains("sensors")) {
        for (const auto &s : j["sensors"]) {
            Sensor x;
            x.index = get<int>(s, "index", 0);
            x.kind = get<int>(s, "kind_id", 0);
            x.scale = get<int>(s, "scale", 0);
            x.name = get<std::string>(s, "name", "");
            d.sensors.push_back(x);
        }
    }
    return d;
}

Room roomFromJson(const json &j)
{
    Room r;
    r.id = get<std::string>(j, "id", "");
    r.name = get<std::string>(j, "name", "");
    r.floor = get<int>(j, "floor", 0);
    if (r.name.empty()) throw std::invalid_argument("room needs a name");
    return r;
}

Binding bindingFromJson(const json &j)
{
    Binding b;
    b.id = get<int>(j, "id", 0);
    b.enabled = get<bool>(j, "enabled", true);
    if (!j.contains("source") || !j.contains("target")) throw std::invalid_argument("binding needs source and target");
    const auto &s = j["source"];
    const auto &t = j["target"];
    b.src_device = deviceRef(s, "device");
    b.input = get<int>(s, "input", 0);
    b.event = parseInputEvent(get<std::string>(s, "event", "click"));
    b.dst_device = deviceRef(t, "device");
    b.port = get<int>(t, "port", -1);
    if (b.input < 0 || b.input > 15) throw std::invalid_argument("source.input must be 0..15");
    if (b.port < 0 || b.port > 63) throw std::invalid_argument("target.port must be 0..63");
    b.action = get<std::string>(j, "action", "toggle");
    if (b.action != "toggle" && b.action != "on" && b.action != "off" && b.action != "pulse") {
        throw std::invalid_argument("action must be toggle, on, off or pulse");
    }
    b.pulse_ms = get<int>(j, "pulse_ms", 1000);
    b.led = get<int>(j, "led", -1);
    return b;
}

Scene sceneFromJson(const json &j)
{
    Scene s;
    s.id = get<int>(j, "id", 0);
    s.name = get<std::string>(j, "name", "");
    if (s.name.empty()) throw std::invalid_argument("scene needs a name");
    if (j.contains("actions")) {
        for (const auto &a : j["actions"]) {
            SceneAction x;
            x.device = deviceRef(a, "device");
            x.port = get<int>(a, "port", -1);
            x.state = get<std::string>(a, "state", "on");
            if (x.port < 0 || x.port > 63) throw std::invalid_argument("scene action port must be 0..63");
            checkState(x.state);
            s.actions.push_back(x);
        }
    }
    return s;
}

Automation automationFromJson(const json &j)
{
    Automation a;
    a.id = get<int>(j, "id", 0);
    a.name = get<std::string>(j, "name", "");
    a.enabled = get<bool>(j, "enabled", true);
    a.trigger = j.value("trigger", json::object());
    a.conditions = j.value("conditions", json::array());
    a.actions = j.value("actions", json::array());
    a.cooldown_s = get<int>(j, "cooldown_s", 0);
    a.last_fired_ms = get<int64_t>(j, "last_fired_ms", 0);
    validateAutomation(a);
    return a;
}

static void validateCompare(const json &c, const char *what)
{
    const std::string op = c.value("op", "");
    if (op != "<" && op != ">" && op != "<=" && op != ">=" && op != "==" && op != "!=") {
        throw std::invalid_argument(std::string(what) + ".op must be one of < > <= >= == !=");
    }
    if (!c.contains("value") || !c["value"].is_number()) throw std::invalid_argument(std::string(what) + ".value must be a number");
    deviceRef(c, "device");
    if (!c.contains("sensor") || !c["sensor"].is_number_integer()) throw std::invalid_argument(std::string(what) + ".sensor must be an index");
}

static void validateTime(const std::string &t, const char *what)
{
    int h = -1, m = -1;
    if (std::sscanf(t.c_str(), "%d:%d", &h, &m) != 2 || h < 0 || h > 23 || m < 0 || m > 59) {
        throw std::invalid_argument(std::string(what) + " must be HH:MM");
    }
}

void validateAutomation(const Automation &a)
{
    if (a.name.empty()) throw std::invalid_argument("automation needs a name");
    if (!a.trigger.is_object()) throw std::invalid_argument("trigger must be an object");
    const std::string tt = a.trigger.value("type", "");
    if (tt == "sensor") {
        validateCompare(a.trigger, "trigger");
    } else if (tt == "time") {
        validateTime(a.trigger.value("at", ""), "trigger.at");
        if (a.trigger.contains("days")) {
            for (const auto &d : a.trigger["days"]) {
                if (!d.is_number_integer() || d.get<int>() < 0 || d.get<int>() > 6) throw std::invalid_argument("trigger.days must be 0 (Sunday)..6");
            }
        }
    } else if (tt == "input") {
        deviceRef(a.trigger, "device");
        parseInputEvent(a.trigger.value("event", "click"));
    } else if (tt == "output") {
        deviceRef(a.trigger, "device");
        if (!a.trigger.contains("port")) throw std::invalid_argument("trigger.port missing");
    } else if (tt == "device_offline") {
        deviceRef(a.trigger, "device");
    } else {
        throw std::invalid_argument("trigger.type must be sensor, time, input, output or device_offline");
    }
    if (!a.conditions.is_array()) throw std::invalid_argument("conditions must be an array");
    for (const auto &c : a.conditions) {
        const std::string ct = c.value("type", "");
        if (ct == "sensor") validateCompare(c, "condition");
        else if (ct == "time_between") {
            validateTime(c.value("from", ""), "condition.from");
            validateTime(c.value("to", ""), "condition.to");
        } else if (ct == "output") {
            deviceRef(c, "device");
            if (!c.contains("port") || !c.contains("state")) throw std::invalid_argument("output condition needs port and state");
        } else throw std::invalid_argument("condition.type must be sensor, time_between or output");
    }
    if (!a.actions.is_array() || a.actions.empty()) throw std::invalid_argument("actions must be a non-empty array");
    for (const auto &x : a.actions) {
        const std::string at = x.value("type", "");
        if (at == "set") {
            deviceRef(x, "device");
            if (!x.contains("port")) throw std::invalid_argument("set action needs port");
            checkState(x.value("state", ""));
        } else if (at == "pulse") {
            deviceRef(x, "device");
            if (!x.contains("port") || x.value("ms", 0) <= 0) throw std::invalid_argument("pulse action needs port and ms");
        } else if (at == "scene") {
            if (x.value("scene", 0) <= 0) throw std::invalid_argument("scene action needs scene id");
        } else if (at == "delay") {
            const int ms = x.value("ms", 0);
            if (ms <= 0 || ms > 24 * 3600 * 1000) throw std::invalid_argument("delay ms must be 1..86400000");
        } else if (at == "notify") {
            if (x.value("message", "").empty()) throw std::invalid_argument("notify action needs message");
        } else {
            throw std::invalid_argument("action.type must be set, pulse, scene, delay or notify");
        }
    }
}

} // namespace domi
