/**
 * @file hub.hpp
 * @brief Domi Hub core: device registry, pairing, output control, bindings,
 *        scenes, automations, persistence and live events.
 *
 * All methods run on the EventLoop thread (see event_loop.hpp). The HTTP API
 * reaches them through EventLoop::call(). See docs/04_Main_Unit.md.
 */
#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>

#include "bus.hpp"
#include "config.hpp"
#include "event_loop.hpp"
#include "faults.hpp"
#include "model.hpp"

namespace domi {

class FirmwareManager;
class LocalGpio;

/** Result callback used by asynchronous hub operations. */
using Done = std::function<void(bool ok, const json &result)>;

/** One server-sent-events subscriber (web UI, apps). */
struct EventSubscriber {
    std::mutex mu;
    std::condition_variable cv;
    std::deque<std::string> queue;
    bool closed = false;
};

struct PendingDevice {
    uint32_t temp_id = 0;
    uint8_t type = 0;
    uint8_t hw_rev = 0;
    uint32_t fw_version = 0;
    uint32_t core_version = 0;
    uint32_t serial = 0;
    int outputs = 0, inputs = 0, leds = 0, sensors = 0;
    std::string part_number;
    std::string link;
    LinkPtr via;
    int64_t first_seen_ms = 0;
    int64_t last_seen_ms = 0;
    /* adoption in progress */
    uint16_t assigned_id = 0;
    std::string name, room;
    Done done;
};

class Hub {
public:
    Hub(const HubConfig &cfg, EventLoop &loop, Bus &bus);
    ~Hub();

    void start();       /**< load state, register handlers, start timers */
    void shutdown();    /**< flush state to disk                          */

    void setFirmwareManager(FirmwareManager *fw) { fw_ = fw; }
    void setLocalGpio(LocalGpio *g) { gpio_ = g; }

    /* ---- queries ---- */
    json systemInfo() const;
    json devicesJson() const;
    json deviceJson(uint16_t id) const;
    json pendingJson() const;
    json roomsJson() const;
    json bindingsJson() const;
    json scenesJson() const;
    json automationsJson() const;
    Device *device(uint16_t id);
    const std::map<uint16_t, Device> &devices() const { return devices_; }
    FaultLog &faults() { return faults_; }
    const HubConfig &config() const { return cfg_; }
    Bus &bus() { return bus_; }
    EventLoop &loop() { return loop_; }

    /* ---- control ---- */
    void setOutput(uint16_t dev, int port, const std::string &state, const std::string &source, Done done);
    void pulseOutput(uint16_t dev, int port, int ms, const std::string &source, Done done);
    void runScene(int id, const std::string &source, Done done);
    void identify(uint16_t dev, Done done);
    void reboot(uint16_t dev, Done done);
    void diagnostics(uint16_t dev, Done done);
    void deviceErrorLog(uint16_t dev, Done done);
    void clearDeviceErrorLog(uint16_t dev, Done done);
    void setLed(uint16_t dev, int led, int mode, Done done);
    void setDeviceParam(uint16_t dev, uint8_t param, const Bytes &value, Done done);

    /* ---- configuration (throw std::invalid_argument on bad input) ---- */
    void adopt(uint32_t temp_id, const std::string &name, const std::string &room, Done done);
    void rejectPending(uint32_t temp_id);
    void removeDevice(uint16_t id, bool factory_reset);
    json updateDevice(uint16_t id, const json &patch);
    json updateOutput(uint16_t id, int port, const json &patch);
    json updateSensor(uint16_t id, int index, const json &patch);
    json updateInput(uint16_t id, int index, const json &patch);
    json upsertRoom(const json &j);
    void deleteRoom(const std::string &id);
    json upsertBinding(const json &j);
    void deleteBinding(int id);
    json upsertScene(const json &j);
    void deleteScene(int id);
    json upsertAutomation(const json &j);
    void deleteAutomation(int id);

    /* ---- events ---- */
    std::shared_ptr<EventSubscriber> subscribe();
    void unsubscribe(const std::shared_ptr<EventSubscriber> &s);
    void publish(const std::string &type, const json &data);

    /* ---- used by drivers (local GPIO, firmware manager) ---- */
    void registerVirtualDevice(const Device &d);
    void onInputEvent(uint16_t dev, int input, int event);
    void onOutputsChanged(uint16_t dev, uint64_t states, uint64_t mask, const std::string &source);
    void request(uint16_t dev, uint8_t cmd, const Bytes &data, Bus::Reply cb, int timeout_ms = 400, int retries = 2);
    void saveSoon();

    static const char *statusName(uint8_t st);

private:
    /* protocol handlers */
    void onFrame(const LinkPtr &link, const domi_frame_t &f);
    void onPairing(const LinkPtr &link, const domi_frame_t &f);
    void onPairConfirmed(const domi_frame_t &f);
    void sendAckPair(PendingDevice &p);
    void onWake(const LinkPtr &link, const domi_frame_t &f, Device &d);
    void onReady(Device &d);
    void onSensorReport(Device &d, const domi_frame_t &f);
    void onErrorEvent(Device &d, const domi_frame_t &f);
    void applyInfo(Device &d, const uint8_t *info, size_t len);
    void touch(Device &d, const LinkPtr &link);
    void checkOffline();
    void markOffline(Device &d, const std::string &why);
    void syncDevice(Device &d);
    void mirrorLeds(uint16_t dev, int port, bool state);
    uint16_t allocateId() const;

    /* automations (engine.cpp) */
    void runBindings(uint16_t dev, int input, int event);
    void evalAutomations(const std::string &trigger_type, const json &ctx);
    bool checkConditions(const Automation &a) const;
    void fire(Automation &a, const std::string &reason);
    void runActions(int automation_id, const json &actions, size_t index);
    void timeTick();
    bool sensorCompare(const json &c) const;

    /* persistence */
    void load();
    void save();

    HubConfig cfg_;
    EventLoop &loop_;
    Bus &bus_;
    FaultLog faults_;
    FirmwareManager *fw_ = nullptr;
    LocalGpio *gpio_ = nullptr;

    std::map<uint16_t, Device> devices_;
    std::map<uint32_t, PendingDevice> pending_;
    std::map<std::string, Room> rooms_;
    std::map<int, Binding> bindings_;
    std::map<int, Scene> scenes_;
    std::map<int, Automation> automations_;
    int next_binding_ = 1, next_scene_ = 1, next_automation_ = 1;

    std::mutex subs_mu_;
    std::set<std::shared_ptr<EventSubscriber>> subs_;

    TimerId save_timer_ = 0;
    bool dirty_ = false;
    bool save_failed_ = false;
    int64_t started_ms_ = 0;
    uint64_t events_published_ = 0;
};

} // namespace domi
