/**
 * @file engine.cpp
 * @brief Automation engine of the Domi Hub: button bindings, scenes,
 *        sensor / time / input / output / offline triggers, conditions and
 *        action sequences with delays. Schema: docs/05_Automations.md.
 */
#include "domi_errors.h"
#include "hub.hpp"
#include "log.hpp"

#include <ctime>

namespace domi {

/* ------------------------------------------------------------------------ */
/* Inputs and bindings                                                      */
/* ------------------------------------------------------------------------ */

void Hub::onInputEvent(uint16_t dev, int input, int event)
{
    Device *d = device(dev);
    std::string iname = "input " + std::to_string(input);
    if (d) {
        for (const auto &i : d->inputs) if (i.index == input && !i.name.empty()) iname = i.name;
    }
    LOGI("input", "%04X %s %s", dev, iname.c_str(), inputEventName(event));
    publish("input", {{"device", dev}, {"input", input}, {"event", inputEventName(event)}});
    runBindings(dev, input, event);
    evalAutomations("input", {{"device", dev}, {"input", input}, {"event", inputEventName(event)}});
}

void Hub::runBindings(uint16_t dev, int input, int event)
{
    for (const auto &kv : bindings_) {
        const Binding &b = kv.second;
        if (!b.enabled || b.src_device != dev || b.input != input || b.event != event) continue;
        const std::string src = "button:" + std::to_string(dev) + "/" + std::to_string(input);
        if (b.action == "pulse") {
            pulseOutput(b.dst_device, b.port, b.pulse_ms, src, nullptr);
        } else {
            setOutput(b.dst_device, b.port, b.action, src, [b](bool ok, const json &r) {
                if (!ok) LOGW("binding", "binding %d failed: %s", b.id, r.dump().c_str());
            });
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Conditions                                                               */
/* ------------------------------------------------------------------------ */

static bool compare(double a, const std::string &op, double b)
{
    if (op == "<") return a < b;
    if (op == ">") return a > b;
    if (op == "<=") return a <= b;
    if (op == ">=") return a >= b;
    if (op == "==") return a == b;
    if (op == "!=") return a != b;
    return false;
}

bool Hub::sensorCompare(const json &c) const
{
    auto it = devices_.find(static_cast<uint16_t>(c.value("device", 0)));
    if (it == devices_.end()) return false;
    for (const auto &s : it->second.sensors) {
        if (s.index == c.value("sensor", -1)) {
            return s.valid && compare(s.scaled(), c.value("op", ""), c.value("value", 0.0));
        }
    }
    return false;
}

static int minutesOf(const std::string &hhmm)
{
    int h = 0, m = 0;
    std::sscanf(hhmm.c_str(), "%d:%d", &h, &m);
    return h * 60 + m;
}

static std::tm localNow()
{
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    return tm;
}

bool Hub::checkConditions(const Automation &a) const
{
    for (const auto &c : a.conditions) {
        const std::string t = c.value("type", "");
        if (t == "sensor") {
            if (!sensorCompare(c)) return false;
        } else if (t == "time_between") {
            const std::tm tm = localNow();
            const int now = tm.tm_hour * 60 + tm.tm_min;
            const int from = minutesOf(c.value("from", "00:00"));
            const int to = minutesOf(c.value("to", "23:59"));
            const bool in = from <= to ? (now >= from && now < to) : (now >= from || now < to); /* overnight */
            if (!in) return false;
        } else if (t == "output") {
            auto it = devices_.find(static_cast<uint16_t>(c.value("device", 0)));
            if (it == devices_.end()) return false;
            bool found = false;
            for (const auto &o : it->second.outputs) {
                if (o.port == c.value("port", -1)) {
                    found = true;
                    if (o.state != (c.value("state", "on") == std::string("on"))) return false;
                }
            }
            if (!found) return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------------ */
/* Triggers                                                                 */
/* ------------------------------------------------------------------------ */

void Hub::evalAutomations(const std::string &type, const json &ctx)
{
    for (auto &kv : automations_) {
        Automation &a = kv.second;
        if (!a.enabled) continue;
        const json &t = a.trigger;
        if (t.value("type", "") != type) continue;
        if (t.value("device", 0) != ctx.value("device", -1)) continue;

        if (type == "sensor") {
            if (t.value("sensor", -1) != ctx.value("sensor", -2)) continue;
            /* Edge triggered: fire when the comparison becomes true, not on every report. */
            const bool match = sensorCompare(t);
            const bool rising = match && !a.last_match;
            a.last_match = match;
            if (!rising) continue;
        } else if (type == "input") {
            if (t.value("input", 0) != ctx.value("input", -1)) continue;
            if (t.value("event", "click") != ctx.value("event", "")) continue;
        } else if (type == "output") {
            if (t.value("port", -1) != ctx.value("port", -2)) continue;
            if (t.contains("state") && (t["state"].get<std::string>() == "on") != ctx.value("state", false)) continue;
        }
        if (!checkConditions(a)) continue;
        fire(a, type);
    }
}

void Hub::timeTick()
{
    const std::tm tm = localNow();
    char key[32];
    std::snprintf(key, sizeof(key), "%04d%02d%02d%02d%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
    for (auto &kv : automations_) {
        Automation &a = kv.second;
        if (!a.enabled || a.trigger.value("type", "") != "time") continue;
        if (minutesOf(a.trigger.value("at", "")) != tm.tm_hour * 60 + tm.tm_min) continue;
        if (a.last_minute_key == key) continue; /* once per minute */
        if (a.trigger.contains("days") && !a.trigger["days"].empty()) {
            bool today = false;
            for (const auto &d : a.trigger["days"]) today |= d.get<int>() == tm.tm_wday;
            if (!today) continue;
        }
        a.last_minute_key = key;
        if (checkConditions(a)) fire(a, "time");
    }
}

void Hub::fire(Automation &a, const std::string &reason)
{
    const int64_t now = unixMs();
    if (a.cooldown_s > 0 && now - a.last_fired_ms < static_cast<int64_t>(a.cooldown_s) * 1000) return;
    a.last_fired_ms = now;
    LOGI("automation", "'%s' fired (%s)", a.name.c_str(), reason.c_str());
    publish("automation", {{"id", a.id}, {"name", a.name}, {"reason", reason}});
    runActions(a.id, a.actions, 0);
}

/* ------------------------------------------------------------------------ */
/* Actions                                                                  */
/* ------------------------------------------------------------------------ */

void Hub::runActions(int automation_id, const json &actions, size_t index)
{
    for (size_t i = index; i < actions.size(); i++) {
        const json &x = actions[i];
        const std::string t = x.value("type", "");
        const std::string src = "automation:" + std::to_string(automation_id);
        if (t == "delay") {
            /* continue the remaining actions later; copy them since the automation may be edited meanwhile */
            loop_.after(std::chrono::milliseconds(x.value("ms", 0)), [this, automation_id, actions, i] {
                runActions(automation_id, actions, i + 1);
            });
            return;
        }
        if (t == "set") {
            setOutput(static_cast<uint16_t>(x.value("device", 0)), x.value("port", 0), x.value("state", "on"), src,
                      [this, automation_id](bool ok, const json &r) {
                          if (!ok) faults_.add(0, DOMI_ERR_HUB_AUTOMATION, "automation " + std::to_string(automation_id) + ": " + r.value("error", "failed"));
                      });
        } else if (t == "pulse") {
            pulseOutput(static_cast<uint16_t>(x.value("device", 0)), x.value("port", 0), x.value("ms", 1000), src, nullptr);
        } else if (t == "scene") {
            runScene(x.value("scene", 0), src, nullptr);
        } else if (t == "notify") {
            LOGI("automation", "notification: %s", x.value("message", "").c_str());
            publish("notification", {{"automation", automation_id}, {"message", x.value("message", "")}});
        }
    }
}

} // namespace domi
