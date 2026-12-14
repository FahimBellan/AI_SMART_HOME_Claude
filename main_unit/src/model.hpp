/**
 * @file model.hpp
 * @brief Hub data model: devices, outputs, rooms, bindings, scenes, automations.
 *        Everything is (de)serialised to /var/lib/domi/state.json.
 */
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "json.hpp"

namespace domi {

using json = nlohmann::json;

/** How the hub talks to a device. */
enum class Driver { DomiBus, LocalGpio };

const char *driverName(Driver d);
const char *deviceTypeName(uint8_t type);
const char *sensorKindName(int kind);
const char *inputEventName(int ev);
int parseInputEvent(const std::string &s);
std::string versionString(uint32_t v);
uint32_t parseVersion(const std::string &s);
int64_t unixMs();

/* Reserved address for the hub's own GPIOs (not on DomiBus). */
constexpr uint16_t kLocalGpioId = 0xF100;   /**< the hub's own GPIOs                         */
constexpr uint16_t kAllocLast = 0xEFFF;     /**< last address handed out at pairing          */

struct Output {
    int port = 0;
    std::string name;
    std::string room;
    std::string kind = "light";   /**< light, socket, blind_up, blind_down, pump, boiler, door, other */
    bool state = false;
    bool hidden = false;
    bool default_on = false;
    int auto_off_s = 0;           /**< 0 = never                                    */
    int interlock_with = -1;      /**< partner port that must never be on together  */
};

struct Input {
    int index = 0;
    std::string name;
};

struct Sensor {
    int index = 0;
    int kind = 0;
    int scale = 0;
    int64_t value = 0;
    int64_t updated_ms = 0;
    bool valid = false;
    std::string name;
    double scaled() const;
};

struct Device {
    uint16_t id = 0;
    Driver driver = Driver::DomiBus;
    uint8_t type = 0;
    std::string name;
    std::string room;
    uint32_t fw_version = 0;
    uint32_t core_version = 0;
    uint8_t hw_rev = 0;
    uint32_t serial = 0;
    std::string part_number;
    int num_leds = 0;
    std::vector<Output> outputs;
    std::vector<Input> inputs;
    std::vector<Sensor> sensors;
    uint8_t tag = 1;

    /* runtime (not persisted) */
    bool online = false;
    int64_t last_seen_ms = 0;
    uint64_t last_seen_mono = 0;
    std::string link;
    uint32_t uptime_s = 0;
    uint8_t last_error = 0;
    int error_events = 0;
    bool needs_sync = true;       /**< push parameters / fallback bindings on next wake */

    Output *output(int port);
    Sensor *sensor(int index);
};

struct Room {
    std::string id;
    std::string name;
    int floor = 0;
};

struct Binding {
    int id = 0;
    bool enabled = true;
    uint16_t src_device = 0;
    int input = 0;
    int event = 3;                /**< domi_input_event_t, default CLICK            */
    uint16_t dst_device = 0;
    int port = 0;
    std::string action = "toggle"; /**< toggle, on, off, pulse                       */
    int pulse_ms = 1000;
    int led = -1;                 /**< key LED that mirrors the output, -1 = none    */
};

struct SceneAction {
    uint16_t device = 0;
    int port = 0;
    std::string state = "on";     /**< on, off, toggle                               */
};

struct Scene {
    int id = 0;
    std::string name;
    std::vector<SceneAction> actions;
};

/**
 * Automation: trigger + optional conditions + actions, kept as validated JSON.
 * See docs/05_Automations.md for the full schema.
 */
struct Automation {
    int id = 0;
    std::string name;
    bool enabled = true;
    json trigger;
    json conditions = json::array();
    json actions = json::array();
    int cooldown_s = 0;
    /* runtime */
    bool last_match = false;
    int64_t last_fired_ms = 0;
    std::string last_minute_key;
};

/* JSON conversion (persistence and REST API share the same format). */
json toJson(const Output &o);
json toJson(const Sensor &s);
json toJson(const Device &d, bool runtime = true);
json toJson(const Room &r);
json toJson(const Binding &b);
json toJson(const Scene &s);
json toJson(const Automation &a);

/** Parsers throw std::invalid_argument with a readable message. */
Device deviceFromJson(const json &j);
Room roomFromJson(const json &j);
Binding bindingFromJson(const json &j);
Scene sceneFromJson(const json &j);
Automation automationFromJson(const json &j);

/** Validates an automation definition; throws std::invalid_argument. */
void validateAutomation(const Automation &a);

} // namespace domi
