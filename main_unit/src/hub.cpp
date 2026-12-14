/**
 * @file hub.cpp
 * @brief Domi Hub core: devices, pairing, control, persistence, events.
 *        Automations live in engine.cpp.
 */
#include "hub.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>

#include "firmware.hpp"
#include "local_gpio.hpp"
#include "log.hpp"
#include "version.hpp"

extern "C" {
#include "domi_errors.h"
#include "domi_node.h"
}

namespace domi {

static Bytes u8s(std::initializer_list<uint8_t> l) { return Bytes(l); }

const char *Hub::statusName(uint8_t st)
{
    switch (st) {
    case DOMI_ST_OK: return "ok";
    case DOMI_ST_ERROR: return "error";
    case DOMI_ST_INVALID_PARAM: return "invalid_param";
    case DOMI_ST_UNKNOWN_CMD: return "unknown_command";
    case DOMI_ST_PORT_UNAVAILABLE: return "port_unavailable";
    case DOMI_ST_BUSY: return "busy";
    case DOMI_ST_NOT_SUPPORTED: return "not_supported";
    case DOMI_ST_DENIED: return "denied";
    case DOMI_ST_FLASH_ERROR: return "flash_error";
    case DOMI_ST_CRC_ERROR: return "crc_error";
    case DOMI_ST_PENDING: return "pending";
    case DOMI_ST_TIMEOUT: return "timeout";
    default: return "unknown_status";
    }
}

static json fail(const std::string &msg) { return {{"error", msg}}; }

Hub::Hub(const HubConfig &cfg, EventLoop &loop, Bus &bus) : cfg_(cfg), loop_(loop), bus_(bus) {}

Hub::~Hub() = default;

void Hub::start()
{
    started_ms_ = unixMs();
    faults_.setListener([this](const Fault &f) {
        publish("fault", {{"id", f.id}, {"severity", f.severity}, {"device", f.device}, {"name", f.name},
                          {"message", f.message}, {"count", f.count}});
        saveSoon();
    });
    load();
    bus_.onFrame([this](const LinkPtr &l, const domi_frame_t &f) { onFrame(l, f); });
    bus_.onLink([this](const LinkPtr &l, bool up) {
        publish("link", {{"link", l->name()}, {"up", up}});
        if (up) return;
        if (dynamic_cast<SerialLink *>(l.get())) {
            faults_.add(0, DOMI_ERR_HUB_BUS_ERROR, "serial link " + l->name() + " lost");
        }
        /* Everything reached through this link is unreachable now (a Wi-Fi
         * device closing its TCP connection, a USB adapter unplugged). */
        for (auto &kv : devices_) {
            if (kv.second.link == l->name()) markOffline(kv.second, kv.second.name + " disconnected (" + l->name() + ")");
        }
    });
    loop_.every(std::chrono::seconds(5), [this] { checkOffline(); });
    loop_.every(std::chrono::seconds(1), [this] { timeTick(); });
    /* Time sync broadcast every hour keeps device error-log timestamps correct. */
    loop_.every(std::chrono::hours(1), [this] {
        Bytes t(8);
        domi_put_u64(t.data(), static_cast<uint64_t>(unixMs()));
        bus_.send(DOMI_ADDR_BROADCAST, DOMI_TAG_BROADCAST, DOMI_CMD_TIME_SYNC, t);
    });
    LOGI("hub", "Domi Hub %s started, hub id %u, %zu devices", DOMI_HUB_VERSION, cfg_.hub_id, devices_.size());
}

void Hub::shutdown()
{
    if (dirty_) save();
    std::lock_guard<std::mutex> lk(subs_mu_);
    for (auto &s : subs_) {
        std::lock_guard<std::mutex> l2(s->mu);
        s->closed = true;
        s->cv.notify_all();
    }
}

/* ======================================================================== */
/* Events                                                                   */
/* ======================================================================== */

std::shared_ptr<EventSubscriber> Hub::subscribe()
{
    auto s = std::make_shared<EventSubscriber>();
    std::lock_guard<std::mutex> lk(subs_mu_);
    subs_.insert(s);
    return s;
}

void Hub::unsubscribe(const std::shared_ptr<EventSubscriber> &s)
{
    std::lock_guard<std::mutex> lk(subs_mu_);
    subs_.erase(s);
}

void Hub::publish(const std::string &type, const json &data)
{
    events_published_++;
    const std::string msg = "event: " + type + "\ndata: " + data.dump() + "\n\n";
    std::lock_guard<std::mutex> lk(subs_mu_);
    for (auto &s : subs_) {
        std::lock_guard<std::mutex> l2(s->mu);
        if (s->queue.size() < 500) s->queue.push_back(msg); /* slow client: drop, it will resync */
        s->cv.notify_all();
    }
}

/* ======================================================================== */
/* Queries                                                                  */
/* ======================================================================== */

Device *Hub::device(uint16_t id)
{
    auto it = devices_.find(id);
    return it == devices_.end() ? nullptr : &it->second;
}

json Hub::systemInfo() const
{
    size_t online = 0;
    for (const auto &kv : devices_) online += kv.second.online ? 1 : 0;
    return {{"product", "Domi Hub"},
            {"version", DOMI_HUB_VERSION},
            {"protocol_version", DOMI_PROTOCOL_VERSION},
            {"hub_id", cfg_.hub_id},
            {"started_ms", started_ms_},
            {"uptime_s", (unixMs() - started_ms_) / 1000},
            {"time_ms", unixMs()},
            {"devices", devices_.size()},
            {"devices_online", online},
            {"pending", pending_.size()},
            {"active_faults", faults_.activeCount()},
            {"bus", bus_.stats()},
            {"events_published", events_published_}};
}

json Hub::devicesJson() const
{
    json a = json::array();
    for (const auto &kv : devices_) a.push_back(toJson(kv.second));
    return a;
}

json Hub::deviceJson(uint16_t id) const
{
    auto it = devices_.find(id);
    return it == devices_.end() ? json() : toJson(it->second);
}

json Hub::pendingJson() const
{
    json a = json::array();
    for (const auto &kv : pending_) {
        const auto &p = kv.second;
        char serial[12];
        std::snprintf(serial, sizeof(serial), "%08X", p.serial);
        a.push_back({{"temp_id", p.temp_id}, {"type", deviceTypeName(p.type)}, {"part_number", p.part_number},
                     {"serial", serial}, {"fw_version", versionString(p.fw_version)}, {"outputs", p.outputs},
                     {"inputs", p.inputs}, {"leds", p.leds}, {"sensors", p.sensors}, {"link", p.link},
                     {"first_seen_ms", p.first_seen_ms}, {"last_seen_ms", p.last_seen_ms},
                     {"adopting", p.assigned_id != 0}});
    }
    return a;
}

json Hub::roomsJson() const
{
    json a = json::array();
    for (const auto &kv : rooms_) a.push_back(toJson(kv.second));
    return a;
}

json Hub::bindingsJson() const
{
    json a = json::array();
    for (const auto &kv : bindings_) a.push_back(toJson(kv.second));
    return a;
}

json Hub::scenesJson() const
{
    json a = json::array();
    for (const auto &kv : scenes_) a.push_back(toJson(kv.second));
    return a;
}

json Hub::automationsJson() const
{
    json a = json::array();
    for (const auto &kv : automations_) a.push_back(toJson(kv.second));
    return a;
}

/* ======================================================================== */
/* Protocol                                                                 */
/* ======================================================================== */

void Hub::touch(Device &d, const LinkPtr &link)
{
    d.last_seen_ms = unixMs();
    d.last_seen_mono = EventLoop::nowMs();
    if (link) d.link = link->name();
    if (!d.online) {
        d.online = true;
        LOGI("hub", "device %04X '%s' online via %s", d.id, d.name.c_str(), d.link.c_str());
        publish("device", {{"id", d.id}, {"online", true}});
    }
}

void Hub::applyInfo(Device &d, const uint8_t *info, size_t len)
{
    if (len < DOMI_INFO_SIZE) return;
    const uint32_t old_fw = d.fw_version;
    d.type = info[0];
    d.hw_rev = info[1];
    d.fw_version = domi_get_u32(&info[2]);
    d.serial = domi_get_u32(&info[6]);
    char pn[DOMI_PN_LEN + 1] = {0};
    std::memcpy(pn, &info[14], DOMI_PN_LEN);
    d.part_number = pn;
    d.core_version = domi_get_u32(&info[30]);
    d.uptime_s = domi_get_u32(&info[34]);
    const int outs = info[10], ins = info[11], sens = info[13];
    d.num_leds = info[12];
    for (int p = static_cast<int>(d.outputs.size()); p < outs; p++) {
        Output o;
        o.port = p;
        o.name = "Output " + std::to_string(p + 1);
        o.room = d.room;
        d.outputs.push_back(o);
    }
    for (int i = static_cast<int>(d.inputs.size()); i < ins; i++) d.inputs.push_back({i, "Button " + std::to_string(i + 1)});
    for (int s = static_cast<int>(d.sensors.size()); s < sens; s++) {
        Sensor x;
        x.index = s;
        x.name = "Sensor " + std::to_string(s + 1);
        d.sensors.push_back(x);
    }
    if (old_fw && old_fw != d.fw_version) {
        LOGI("hub", "device %04X firmware %s -> %s", d.id, versionString(old_fw).c_str(), versionString(d.fw_version).c_str());
        publish("firmware", {{"device", d.id}, {"version", versionString(d.fw_version)}});
        if (fw_) fw_->onDeviceVersion(d.id, d.fw_version);
        saveSoon();
    }
}

void Hub::onFrame(const LinkPtr &link, const domi_frame_t &f)
{
    if (f.cmd == DOMI_CMD_PAIRING && f.src == DOMI_ADDR_PAIRING) {
        onPairing(link, f);
        return;
    }
    if (f.cmd == DOMI_CMD_RESULT && f.len >= 2 && f.data[1] == DOMI_CMD_ACK_PAIR) {
        onPairConfirmed(f);
        return;
    }
    Device *d = device(f.src);
    const bool ack = (f.ctl & DOMI_CTL_ACK_REQ) != 0;
    if (!d || d->driver != Driver::DomiBus) {
        /* Unknown address (removed from the hub): tell it to pair again. */
        if (ack && (f.cmd == DOMI_CMD_WAKE_UP || f.cmd == DOMI_CMD_HEARTBEAT)) {
            LOGW("hub", "unknown device %04X sent %s, asking it to re-pair", f.src,
                 f.cmd == DOMI_CMD_WAKE_UP ? "WAKE_UP" : "HEARTBEAT");
            bus_.reply(link, f, DOMI_ST_DENIED);
        }
        return;
    }
    touch(*d, link);
    if (f.cmd == DOMI_CMD_RESULT) return; /* replies are handled by the bus */

    if (f.cmd == DOMI_CMD_WAKE_UP) {
        onWake(link, f, *d);
        return;
    }
    const bool dup = bus_.isDuplicate(f.src, f.seq);
    if (ack && f.dst != DOMI_ADDR_BROADCAST) bus_.reply(link, f, DOMI_ST_OK);
    if (dup) return; /* device retry of something we already processed */

    switch (f.cmd) {
    case DOMI_CMD_READY:
        onReady(*d);
        break;
    case DOMI_CMD_HEARTBEAT:
        if (f.len >= 4) d->uptime_s = domi_get_u32(f.data);
        break;
    case DOMI_CMD_INPUT_EVENT:
        if (f.len >= 2) onInputEvent(d->id, f.data[0], f.data[1]);
        break;
    case DOMI_CMD_SENSOR_REPORT:
        onSensorReport(*d, f);
        break;
    case DOMI_CMD_IO_CHANGED:
        if (f.len >= 17) {
            static const char *src[] = {"command", "fallback", "timer", "local", "boot"};
            const uint8_t s = f.data[16];
            onOutputsChanged(d->id, domi_get_u64(f.data), domi_get_u64(&f.data[8]),
                             std::string("device:") + (s < 5 ? src[s] : "?"));
        }
        break;
    case DOMI_CMD_ERROR_EVENT:
        onErrorEvent(*d, f);
        break;
    default:
        LOGD("hub", "device %04X sent unexpected command 0x%02X", d->id, f.cmd);
        break;
    }
}

void Hub::onPairing(const LinkPtr &link, const domi_frame_t &f)
{
    if (f.len < 4 + DOMI_INFO_SIZE) return;
    const uint32_t temp = domi_get_u32(f.data);
    const uint8_t *info = &f.data[4];
    const uint32_t serial = domi_get_u32(&info[6]);

    /* A known device that lost its pairing (factory reset): give back its old address. */
    auto pit = pending_.find(temp);
    if (pit == pending_.end()) {
        for (auto &kv : devices_) {
            if (kv.second.driver == Driver::DomiBus && kv.second.serial == serial && serial != 0) {
                PendingDevice p;
                p.temp_id = temp;
                p.via = link;
                p.link = link->name();
                p.assigned_id = kv.first;
                p.first_seen_ms = p.last_seen_ms = unixMs();
                LOGI("hub", "device %04X (serial %08X) re-pairing, restoring its address", kv.first, serial);
                pit = pending_.emplace(temp, std::move(p)).first;
                break;
            }
        }
    }
    if (pit == pending_.end()) {
        PendingDevice p;
        p.temp_id = temp;
        p.type = info[0];
        p.hw_rev = info[1];
        p.fw_version = domi_get_u32(&info[2]);
        p.serial = serial;
        p.outputs = info[10];
        p.inputs = info[11];
        p.leds = info[12];
        p.sensors = info[13];
        char pn[DOMI_PN_LEN + 1] = {0};
        std::memcpy(pn, &info[14], DOMI_PN_LEN);
        p.part_number = pn;
        p.core_version = domi_get_u32(&info[30]);
        p.first_seen_ms = unixMs();
        pit = pending_.emplace(temp, std::move(p)).first;
        LOGI("hub", "new %s '%s' (serial %08X) waiting for adoption", deviceTypeName(info[0]), pn, serial);
        publish("pairing_request", {{"temp_id", temp}, {"type", deviceTypeName(info[0])}, {"part_number", pn}});
        if (cfg_.auto_adopt) {
            loop_.post([this, temp] { adopt(temp, "", "", nullptr); });
        }
    }
    PendingDevice &p = pit->second;
    p.via = link;
    p.link = link->name();
    p.last_seen_ms = unixMs();
    if (p.assigned_id) sendAckPair(p); /* adoption running: (re)send the address */
}

void Hub::sendAckPair(PendingDevice &p)
{
    Bytes d(17);
    domi_put_u32(&d[0], p.temp_id);
    domi_put_u16(&d[4], cfg_.hub_id);
    domi_put_u16(&d[6], p.assigned_id);
    d[8] = DOMI_TAG_CONTROL;
    domi_put_u64(&d[9], static_cast<uint64_t>(unixMs()));
    bus_.send(DOMI_ADDR_PAIRING, DOMI_TAG_BROADCAST, DOMI_CMD_ACK_PAIR, d, p.via);
}

void Hub::adopt(uint32_t temp_id, const std::string &name, const std::string &room, Done done)
{
    auto it = pending_.find(temp_id);
    if (it == pending_.end()) {
        if (done) done(false, fail("no pending device with this temp_id"));
        return;
    }
    PendingDevice &p = it->second;
    if (!p.assigned_id) p.assigned_id = allocateId();
    if (!p.assigned_id) {
        if (done) done(false, fail("no free device address"));
        return;
    }
    p.name = name;
    p.room = room;
    p.done = std::move(done);
    LOGI("hub", "adopting %s '%s' as %04X", deviceTypeName(p.type), p.part_number.c_str(), p.assigned_id);
    sendAckPair(p);
    /* The device keeps broadcasting PAIRING until it gets the ACK; we resend on each one.
       Give up after 30 s so the HTTP request does not hang forever. */
    loop_.after(std::chrono::seconds(30), [this, temp_id] {
        auto it2 = pending_.find(temp_id);
        if (it2 != pending_.end() && it2->second.done) {
            auto cb = std::move(it2->second.done);
            it2->second.done = nullptr;
            cb(false, fail("device did not confirm pairing (is it still powered and connected?)"));
        }
    });
}

void Hub::onPairConfirmed(const domi_frame_t &f)
{
    for (auto it = pending_.begin(); it != pending_.end(); ++it) {
        PendingDevice &p = it->second;
        if (p.assigned_id != f.src) continue;
        if (f.data[0] != DOMI_ST_OK) {
            faults_.add(f.src, DOMI_ERR_PAIRING_FAILED, std::string("device refused pairing: ") + statusName(f.data[0]));
            return;
        }
        Device &d = devices_[p.assigned_id];
        const bool existed = d.id != 0;
        d.id = p.assigned_id;
        d.driver = Driver::DomiBus;
        if (!existed) {
            d.type = p.type;
            d.name = p.name.empty() ? std::string(deviceTypeName(p.type)) + " " + std::to_string(d.id) : p.name;
            d.room = p.room;
            d.fw_version = p.fw_version;
            d.core_version = p.core_version;
            d.serial = p.serial;
            d.hw_rev = p.hw_rev;
            d.part_number = p.part_number;
            d.num_leds = p.leds;
            for (int i = 0; i < p.outputs; i++) {
                Output o;
                o.port = i;
                o.name = "Output " + std::to_string(i + 1);
                o.room = p.room;
                d.outputs.push_back(o);
            }
            for (int i = 0; i < p.inputs; i++) d.inputs.push_back({i, "Button " + std::to_string(i + 1)});
            for (int i = 0; i < p.sensors; i++) {
                Sensor s;
                s.index = i;
                s.name = "Sensor " + std::to_string(i + 1);
                d.sensors.push_back(s);
            }
        }
        d.needs_sync = true;
        touch(d, p.via);
        LOGI("hub", "device %04X '%s' paired", d.id, d.name.c_str());
        publish("device_added", toJson(d));
        auto cb = std::move(p.done);
        pending_.erase(it);
        saveSoon();
        if (cb) cb(true, toJson(d));
        return;
    }
}

void Hub::rejectPending(uint32_t temp_id) { pending_.erase(temp_id); }

uint16_t Hub::allocateId() const
{
    std::set<uint16_t> used;
    for (const auto &kv : devices_) used.insert(kv.first);
    for (const auto &kv : pending_) if (kv.second.assigned_id) used.insert(kv.second.assigned_id);
    for (uint32_t id = DOMI_ADDR_DEVICE_FIRST; id <= kAllocLast; id++) {
        if (!used.count(static_cast<uint16_t>(id))) return static_cast<uint16_t>(id);
    }
    return 0;
}

void Hub::onWake(const LinkPtr &link, const domi_frame_t &f, Device &d)
{
    Bytes t(8);
    domi_put_u64(t.data(), static_cast<uint64_t>(unixMs()));
    bus_.reply(link, f, DOMI_ST_OK, t);
    if (bus_.isDuplicate(f.src, f.seq)) return;
    if (f.len >= 1 + DOMI_INFO_SIZE) applyInfo(d, &f.data[1], f.len - 1u);
    if (f.len >= 1 && f.data[0]) {
        d.last_error = f.data[0];
        LOGI("hub", "device %04X woke up, last error %s", d.id, domi_error_name(f.data[0]));
    } else {
        LOGI("hub", "device %04X woke up (fw %s)", d.id, versionString(d.fw_version).c_str());
    }
}

void Hub::onReady(Device &d)
{
    d.needs_sync = true;
    syncDevice(d);
    publish("device", {{"id", d.id}, {"online", true}, {"ready", true}});
}

void Hub::onSensorReport(Device &d, const domi_frame_t &f)
{
    for (uint16_t off = 0; off + 7 <= f.len; off = static_cast<uint16_t>(off + 7)) {
        const int idx = f.data[off];
        Sensor *s = d.sensor(idx);
        if (!s) {
            Sensor ns;
            ns.index = idx;
            ns.name = "Sensor " + std::to_string(idx + 1);
            d.sensors.push_back(ns);
            s = &d.sensors.back();
        }
        s->kind = f.data[off + 1];
        s->scale = static_cast<int8_t>(f.data[off + 2]);
        s->value = static_cast<int32_t>(domi_get_u32(&f.data[off + 3]));
        s->updated_ms = unixMs();
        s->valid = true;
        publish("sensor", {{"device", d.id}, {"index", idx}, {"kind", sensorKindName(s->kind)}, {"value", s->scaled()}});
        evalAutomations("sensor", {{"device", d.id}, {"sensor", idx}});
    }
}

void Hub::onErrorEvent(Device &d, const domi_frame_t &f)
{
    if (f.len < 1) return;
    d.last_error = f.data[0];
    d.error_events++;
    const int64_t ts = f.len >= 9 ? static_cast<int64_t>(domi_get_u64(&f.data[1])) : 0;
    faults_.add(d.id, f.data[0], "reported by " + d.name, ts > 0 ? ts : 0);
}

void Hub::markOffline(Device &d, const std::string &why)
{
    if (!d.online) return;
    d.online = false;
    faults_.add(d.id, DOMI_ERR_HUB_DEVICE_OFFLINE, why);
    publish("device", {{"id", d.id}, {"online", false}});
    evalAutomations("device_offline", {{"device", d.id}});
}

void Hub::checkOffline()
{
    const uint64_t now = EventLoop::nowMs();
    for (auto &kv : devices_) {
        Device &d = kv.second;
        if (d.driver != Driver::DomiBus || !d.online) continue;
        if (now - d.last_seen_mono > static_cast<uint64_t>(cfg_.offline_after_s) * 1000u) {
            markOffline(d, d.name + " stopped responding");
        }
    }
    /* forget stale pairing requests (device unplugged before adoption) */
    const int64_t t = unixMs();
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (!it->second.assigned_id && t - it->second.last_seen_ms > 120000) it = pending_.erase(it);
        else ++it;
    }
}

/* ======================================================================== */
/* Device configuration push                                                */
/* ======================================================================== */

void Hub::request(uint16_t dev, uint8_t cmd, const Bytes &data, Bus::Reply cb, int timeout_ms, int retries)
{
    Device *d = device(dev);
    bus_.request(dev, d ? d->tag : DOMI_TAG_CONTROL, cmd, data, std::move(cb), timeout_ms, retries);
}

/**
 * Pushes everything the device stores itself: default states, interlocks,
 * auto-off timers and offline fallback bindings. Sent after every READY so
 * a replaced or reset device always gets the current configuration.
 */
void Hub::syncDevice(Device &d)
{
    if (d.driver != Driver::DomiBus || !d.needs_sync) return;
    d.needs_sync = false;
    const uint16_t id = d.id;
    auto check = [this, id](const char *what) {
        return [this, id, what](uint8_t st, const Bytes &) {
            if (st != DOMI_ST_OK) {
                LOGW("hub", "sync %s to %04X failed: %s", what, id, statusName(st));
                if (Device *x = device(id)) x->needs_sync = true;
            }
        };
    };
    if (d.type == DOMI_DEV_RELAY && !d.outputs.empty()) {
        /* The device is the source of truth for its relays (it may have rebooted,
         * applied its defaults or run fallback bindings while the hub was away). */
        Bytes all(8, 0xFF);
        request(id, DOMI_CMD_GET_ALL_IO, all, [this, id](uint8_t st, const Bytes &r) {
            if (st == DOMI_ST_OK && r.size() >= 8) onOutputsChanged(id, domi_get_u64(r.data()), ~0ull, "device:sync");
            else if (Device *x = device(id)) x->needs_sync = true;
        });
        uint64_t defaults = 0;
        uint8_t il[1 + 16];
        uint8_t ao[1 + 40];
        il[0] = DOMI_P_INTERLOCKS;
        std::memset(&il[1], 0xFF, 16);
        ao[0] = DOMI_P_AUTO_OFF;
        std::memset(&ao[1], 0, 40);
        for (int i = 0; i < 8; i++) ao[1 + i * 5] = 0xFF;
        int nil = 0, nao = 0;
        for (const auto &o : d.outputs) {
            if (o.default_on && o.port < 64) defaults |= 1ull << o.port;
            if (o.interlock_with > o.port && nil < 8) {
                il[1 + nil * 2] = static_cast<uint8_t>(o.port);
                il[2 + nil * 2] = static_cast<uint8_t>(o.interlock_with);
                nil++;
            }
            if (o.auto_off_s > 0 && nao < 8) {
                ao[1 + nao * 5] = static_cast<uint8_t>(o.port);
                domi_put_u32(&ao[2 + nao * 5], static_cast<uint32_t>(o.auto_off_s));
                nao++;
            }
        }
        Bytes def(9);
        def[0] = DOMI_P_PORT_DEFAULTS;
        domi_put_u64(&def[1], defaults);
        request(id, DOMI_CMD_SET_PARAM, def, check("defaults"));
        request(id, DOMI_CMD_SET_PARAM, Bytes(il, il + sizeof(il)), check("interlocks"));
        request(id, DOMI_CMD_SET_PARAM, Bytes(ao, ao + sizeof(ao)), check("auto-off"));

        /* Fallback bindings: buttons on this relay or on keys behind the same hub port. */
        request(id, DOMI_CMD_SET_FALLBACK, u8s({0xFF}), check("fallback clear"));
        int slot = 0;
        for (const auto &kv : bindings_) {
            const Binding &b = kv.second;
            if (!b.enabled || b.dst_device != id || b.action == "pulse" || slot >= static_cast<int>(DOMI_MAX_FALLBACK)) continue;
            const Device *src = device(b.src_device);
            if (!src || src->driver != Driver::DomiBus) continue;
            if (b.src_device != id && src->link != d.link) continue;
            Bytes fb(7);
            fb[0] = static_cast<uint8_t>(slot++);
            domi_put_u16(&fb[1], b.src_device);
            fb[3] = static_cast<uint8_t>(b.input);
            fb[4] = static_cast<uint8_t>(b.event);
            fb[5] = static_cast<uint8_t>(b.port);
            fb[6] = b.action == "on" ? DOMI_FB_ON : (b.action == "off" ? DOMI_FB_OFF : DOMI_FB_TOGGLE);
            request(id, DOMI_CMD_SET_FALLBACK, fb, check("fallback"));
        }
    }
    if (d.type == DOMI_DEV_KEY && d.num_leds > 0) {
        for (const auto &kv : bindings_) {
            const Binding &b = kv.second;
            if (b.src_device != id || b.led < 0) continue;
            Device *t = device(b.dst_device);
            const Output *o = t ? t->output(b.port) : nullptr;
            if (o) request(id, DOMI_CMD_SET_LED, u8s({static_cast<uint8_t>(b.led), static_cast<uint8_t>(o->state ? 1 : 0)}), nullptr, 300, 1);
        }
    }
}

void Hub::mirrorLeds(uint16_t dev, int port, bool state)
{
    for (const auto &kv : bindings_) {
        const Binding &b = kv.second;
        if (b.dst_device != dev || b.port != port || b.led < 0 || !b.enabled) continue;
        Device *k = device(b.src_device);
        if (!k || !k->online || k->driver != Driver::DomiBus) continue;
        request(b.src_device, DOMI_CMD_SET_LED, u8s({static_cast<uint8_t>(b.led), static_cast<uint8_t>(state ? 1 : 0)}), nullptr, 300, 1);
    }
}

/* ======================================================================== */
/* Control                                                                  */
/* ======================================================================== */

void Hub::onOutputsChanged(uint16_t dev, uint64_t states, uint64_t mask, const std::string &source)
{
    Device *d = device(dev);
    if (!d) return;
    bool changed = false;
    for (auto &o : d->outputs) {
        if (o.port >= 64 || !(mask & (1ull << o.port))) continue;
        const bool st = (states >> o.port) & 1u;
        if (o.state == st) continue;
        o.state = st;
        changed = true;
        LOGI("io", "%04X port %d (%s) -> %s by %s", dev, o.port, o.name.c_str(), st ? "ON" : "OFF", source.c_str());
        publish("output", {{"device", dev}, {"port", o.port}, {"state", st}, {"source", source}});
        mirrorLeds(dev, o.port, st);
        evalAutomations("output", {{"device", dev}, {"port", o.port}, {"state", st}});
    }
    if (changed) saveSoon();
}

void Hub::setOutput(uint16_t dev, int port, const std::string &state, const std::string &source, Done done)
{
    Device *d = device(dev);
    if (!d) {
        if (done) done(false, fail("unknown device"));
        return;
    }
    Output *o = d->output(port);
    if (!o) {
        if (done) done(false, fail("unknown port"));
        return;
    }
    uint8_t st;
    if (state == "on") st = DOMI_IO_ON;
    else if (state == "off") st = DOMI_IO_OFF;
    else if (state == "toggle") st = DOMI_IO_TOGGLE;
    else {
        if (done) done(false, fail("state must be on, off or toggle"));
        return;
    }
    if (d->driver == Driver::LocalGpio) {
        if (!gpio_) {
            if (done) done(false, fail("local GPIO not available"));
            return;
        }
        const bool on = st == DOMI_IO_TOGGLE ? !o->state : st == DOMI_IO_ON;
        /* hub-side interlock for local outputs */
        if (on && o->interlock_with >= 0) {
            if (Output *p = d->output(o->interlock_with); p && p->state) {
                gpio_->write(p->port, false);
                onOutputsChanged(dev, 0, 1ull << p->port, source);
            }
        }
        if (!gpio_->write(port, on)) {
            faults_.add(dev, DOMI_ERR_GPIO_FAILURE, "local GPIO write failed on port " + std::to_string(port));
            if (done) done(false, fail("GPIO write failed"));
            return;
        }
        onOutputsChanged(dev, on ? (1ull << port) : 0, 1ull << port, source);
        if (on && o->auto_off_s > 0) {
            loop_.after(std::chrono::seconds(o->auto_off_s), [this, dev, port] { setOutput(dev, port, "off", "auto_off", nullptr); });
        }
        if (done) done(true, {{"device", dev}, {"port", port}, {"state", on}});
        return;
    }
    if (!d->online) LOGW("io", "sending command to offline device %04X", dev);
    request(dev, DOMI_CMD_SET_IO, u8s({static_cast<uint8_t>(port), st}), [this, dev, port, source, done](uint8_t status, const Bytes &data) {
        if (status == DOMI_ST_OK && data.size() >= 8) {
            onOutputsChanged(dev, domi_get_u64(data.data()), ~0ull, source);
            Device *dd = device(dev);
            const Output *oo = dd ? dd->output(port) : nullptr;
            if (done) done(true, {{"device", dev}, {"port", port}, {"state", oo ? oo->state : false}});
            return;
        }
        if (status == DOMI_ST_TIMEOUT) faults_.add(dev, DOMI_ERR_HUB_COMMAND_FAILED, "no answer to switch command");
        if (done) done(false, fail(std::string("device answered: ") + statusName(status)));
    });
}

void Hub::pulseOutput(uint16_t dev, int port, int ms, const std::string &source, Done done)
{
    Device *d = device(dev);
    if (!d || !d->output(port) || ms <= 0) {
        if (done) done(false, fail("unknown device/port or invalid duration"));
        return;
    }
    if (d->driver != Driver::DomiBus) {
        setOutput(dev, port, "on", source, [this, dev, port, ms, source, done](bool ok, const json &r) {
            if (ok) loop_.after(std::chrono::milliseconds(ms), [this, dev, port, source] { setOutput(dev, port, "off", source, nullptr); });
            if (done) done(ok, r);
        });
        return;
    }
    Bytes b(5);
    b[0] = static_cast<uint8_t>(port);
    domi_put_u32(&b[1], static_cast<uint32_t>(ms));
    request(dev, DOMI_CMD_PULSE_IO, b, [this, dev, port, source, done](uint8_t st, const Bytes &data) {
        if (st == DOMI_ST_OK && data.size() >= 8) onOutputsChanged(dev, domi_get_u64(data.data()), ~0ull, source);
        if (done) done(st == DOMI_ST_OK, st == DOMI_ST_OK ? json{{"device", dev}, {"port", port}} : fail(statusName(st)));
    });
}

void Hub::runScene(int id, const std::string &source, Done done)
{
    auto it = scenes_.find(id);
    if (it == scenes_.end()) {
        if (done) done(false, fail("unknown scene"));
        return;
    }
    LOGI("hub", "running scene '%s' (%s)", it->second.name.c_str(), source.c_str());
    auto remaining = std::make_shared<size_t>(it->second.actions.size());
    auto failed = std::make_shared<int>(0);
    if (*remaining == 0 && done) done(true, {{"scene", id}});
    for (const auto &a : it->second.actions) {
        setOutput(a.device, a.port, a.state, "scene:" + it->second.name, [remaining, failed, done, id](bool ok, const json &) {
            if (!ok) (*failed)++;
            if (--(*remaining) == 0 && done) done(*failed == 0, {{"scene", id}, {"failed_actions", *failed}});
        });
    }
}

static void simpleStatus(Hub *h, uint16_t dev, uint8_t cmd, const Bytes &data, Done done, int timeout = 500)
{
    h->request(dev, cmd, data, [done](uint8_t st, const Bytes &) {
        if (done) done(st == DOMI_ST_OK, {{"status", Hub::statusName(st)}});
    }, timeout);
}

void Hub::identify(uint16_t dev, Done done) { simpleStatus(this, dev, DOMI_CMD_PING, u8s({0x1D}), std::move(done)); }
void Hub::reboot(uint16_t dev, Done done) { simpleStatus(this, dev, DOMI_CMD_REBOOT, {}, std::move(done)); }
void Hub::clearDeviceErrorLog(uint16_t dev, Done done) { simpleStatus(this, dev, DOMI_CMD_CLEAR_ERROR_LOG, {}, std::move(done)); }

void Hub::setLed(uint16_t dev, int led, int mode, Done done)
{
    simpleStatus(this, dev, DOMI_CMD_SET_LED, u8s({static_cast<uint8_t>(led), static_cast<uint8_t>(mode)}), std::move(done));
}

void Hub::setDeviceParam(uint16_t dev, uint8_t param, const Bytes &value, Done done)
{
    Bytes b;
    b.push_back(param);
    b.insert(b.end(), value.begin(), value.end());
    simpleStatus(this, dev, DOMI_CMD_SET_PARAM, b, std::move(done));
}

void Hub::diagnostics(uint16_t dev, Done done)
{
    request(dev, DOMI_CMD_DIAGNOSTICS, {}, [done](uint8_t st, const Bytes &d) {
        if (st != DOMI_ST_OK || d.size() < 34) {
            if (done) done(false, fail(std::string("diagnostics failed: ") + statusName(st)));
            return;
        }
        static const char *states[] = {"boot", "pairing", "waking", "ready", "fw_update"};
        const int16_t temp = static_cast<int16_t>(domi_get_u16(&d[16]));
        json j = {{"uptime_s", domi_get_u32(&d[0])},
                  {"state", d[4] < 5 ? states[d[4]] : "?"},
                  {"op_mode", d[5]},
                  {"outputs", domi_get_u64(&d[6])},
                  {"free_ram", domi_get_u16(&d[14])},
                  {"temperature_c", temp == INT16_MIN ? json() : json(temp / 10.0)},
                  {"reset_reason", domi_error_name(d[18])},
                  {"rx_frames_ok", domi_get_u16(&d[19])},
                  {"rx_crc_errors", domi_get_u16(&d[21])},
                  {"rx_format_errors", domi_get_u16(&d[23])},
                  {"error_log_count", d[25]},
                  {"last_error", domi_error_name(d[26])},
                  {"hub_lost_count", domi_get_u16(&d[27])},
                  {"forwarded_frames", domi_get_u16(&d[29])},
                  {"links", d[31]},
                  {"inputs", domi_get_u16(&d[32])}};
        if (done) done(true, j);
    }, 600);
}

void Hub::deviceErrorLog(uint16_t dev, Done done)
{
    /* Records come in pages; fetch until we have them all. */
    auto out = std::make_shared<json>(json::array());
    auto fetch = std::make_shared<std::function<void(uint8_t)>>();
    *fetch = [this, dev, out, fetch, done](uint8_t start) {
        request(dev, DOMI_CMD_GET_ERROR_LOG, u8s({start}), [out, fetch, done, start](uint8_t st, const Bytes &d) {
            if (st != DOMI_ST_OK || d.empty()) {
                if (done) done(false, fail(std::string("error log read failed: ") + statusName(st)));
                *fetch = nullptr;
                return;
            }
            const uint8_t total = d[0];
            size_t n = 0;
            for (size_t off = 1; off + 9 <= d.size(); off += 9, n++) {
                const uint64_t ts = domi_get_u64(&d[off + 1]);
                const bool uptime = (ts >> 63) != 0;
                out->push_back({{"code", d[off]}, {"name", domi_error_name(d[off])},
                                {"severity", domi_severity_name(domi_error_severity(d[off]))},
                                {uptime ? "uptime_ms" : "time_ms", ts & ~(1ull << 63)}});
            }
            const size_t next = start + n;
            if (n == 0 || next >= total) {
                if (done) done(true, {{"total", total}, {"records", *out}});
                *fetch = nullptr;
                return;
            }
            (*fetch)(static_cast<uint8_t>(next));
        }, 600);
    };
    (*fetch)(0);
}

/* ======================================================================== */
/* Configuration                                                            */
/* ======================================================================== */

void Hub::registerVirtualDevice(const Device &d)
{
    Device &x = devices_[d.id];
    const Device old = x;
    x = d;
    /* keep user-given names from the saved state */
    if (old.id == d.id) {
        x.name = old.name.empty() ? d.name : old.name;
        x.room = old.room;
        for (auto &o : x.outputs) if (const Output *po = const_cast<Device &>(old).output(o.port)) { o.name = po->name; o.room = po->room; o.kind = po->kind; o.auto_off_s = po->auto_off_s; o.interlock_with = po->interlock_with; o.hidden = po->hidden; }
        for (auto &i : x.inputs) for (const auto &pi : old.inputs) if (pi.index == i.index && !pi.name.empty()) i.name = pi.name;
    }
    x.online = true;
    x.last_seen_ms = unixMs();
    x.last_seen_mono = EventLoop::nowMs();
}

void Hub::removeDevice(uint16_t id, bool factory_reset)
{
    Device *d = device(id);
    if (!d) throw std::invalid_argument("unknown device");
    if (d->driver != Driver::DomiBus) throw std::invalid_argument("built-in devices cannot be removed");
    if (factory_reset) request(id, DOMI_CMD_RESET, {}, nullptr, 400, 1);
    for (auto it = bindings_.begin(); it != bindings_.end();) {
        if (it->second.src_device == id || it->second.dst_device == id) it = bindings_.erase(it);
        else ++it;
    }
    for (auto &kv : scenes_) {
        auto &a = kv.second.actions;
        a.erase(std::remove_if(a.begin(), a.end(), [id](const SceneAction &x) { return x.device == id; }), a.end());
    }
    LOGI("hub", "device %04X '%s' removed", id, d->name.c_str());
    devices_.erase(id);
    bus_.forgetDevice(id);
    publish("device_removed", {{"id", id}});
    saveSoon();
}

json Hub::updateDevice(uint16_t id, const json &p)
{
    Device *d = device(id);
    if (!d) throw std::invalid_argument("unknown device");
    if (p.contains("name")) d->name = p["name"].get<std::string>();
    if (p.contains("room")) d->room = p["room"].get<std::string>();
    saveSoon();
    publish("device", {{"id", id}});
    return toJson(*d);
}

json Hub::updateOutput(uint16_t id, int port, const json &p)
{
    Device *d = device(id);
    Output *o = d ? d->output(port) : nullptr;
    if (!o) throw std::invalid_argument("unknown device or port");
    bool push = false;
    if (p.contains("name")) o->name = p["name"].get<std::string>();
    if (p.contains("room")) o->room = p["room"].get<std::string>();
    if (p.contains("kind")) o->kind = p["kind"].get<std::string>();
    if (p.contains("hidden")) o->hidden = p["hidden"].get<bool>();
    if (p.contains("default_on")) { o->default_on = p["default_on"].get<bool>(); push = true; }
    if (p.contains("auto_off_s")) {
        const int v = p["auto_off_s"].get<int>();
        if (v < 0 || v > 7 * 24 * 3600) throw std::invalid_argument("auto_off_s must be 0..604800");
        o->auto_off_s = v;
        push = true;
    }
    if (p.contains("interlock_with")) {
        const int v = p["interlock_with"].get<int>();
        if (v != -1 && (v == port || !d->output(v))) throw std::invalid_argument("interlock_with must be another port or -1");
        /* keep the relation symmetric */
        if (o->interlock_with >= 0) if (Output *old = d->output(o->interlock_with)) old->interlock_with = -1;
        o->interlock_with = v;
        if (v >= 0) d->output(v)->interlock_with = port;
        push = true;
    }
    if (push) {
        d->needs_sync = true;
        if (d->online) syncDevice(*d);
    }
    saveSoon();
    return toJson(*o);
}

json Hub::updateSensor(uint16_t id, int index, const json &p)
{
    Device *d = device(id);
    Sensor *s = d ? d->sensor(index) : nullptr;
    if (!s) throw std::invalid_argument("unknown device or sensor");
    if (p.contains("name")) s->name = p["name"].get<std::string>();
    saveSoon();
    return toJson(*s);
}

json Hub::updateInput(uint16_t id, int index, const json &p)
{
    Device *d = device(id);
    if (!d) throw std::invalid_argument("unknown device");
    for (auto &i : d->inputs) {
        if (i.index == index) {
            if (p.contains("name")) i.name = p["name"].get<std::string>();
            saveSoon();
            return {{"index", i.index}, {"name", i.name}};
        }
    }
    throw std::invalid_argument("unknown input");
}

json Hub::upsertRoom(const json &j)
{
    Room r = roomFromJson(j);
    if (r.id.empty()) {
        for (char c : r.name) r.id += std::isalnum(static_cast<unsigned char>(c)) ? static_cast<char>(std::tolower(c)) : '_';
    }
    rooms_[r.id] = r;
    saveSoon();
    return toJson(r);
}

void Hub::deleteRoom(const std::string &id)
{
    if (!rooms_.erase(id)) throw std::invalid_argument("unknown room");
    saveSoon();
}

static void requireDevice(Hub &h, uint16_t id, const char *what)
{
    if (!h.device(id)) throw std::invalid_argument(std::string(what) + " device " + std::to_string(id) + " does not exist");
}

json Hub::upsertBinding(const json &j)
{
    Binding b = bindingFromJson(j);
    requireDevice(*this, b.src_device, "source");
    requireDevice(*this, b.dst_device, "target");
    if (!device(b.dst_device)->output(b.port)) throw std::invalid_argument("target port does not exist");
    if (b.id == 0) b.id = next_binding_++;
    else if (!bindings_.count(b.id)) throw std::invalid_argument("unknown binding id");
    bindings_[b.id] = b;
    if (Device *t = device(b.dst_device)) {
        t->needs_sync = true;
        if (t->online) syncDevice(*t);
    }
    if (Device *s = device(b.src_device)) {
        s->needs_sync = true;
        if (s->online) syncDevice(*s);
    }
    saveSoon();
    return toJson(b);
}

void Hub::deleteBinding(int id)
{
    auto it = bindings_.find(id);
    if (it == bindings_.end()) throw std::invalid_argument("unknown binding");
    const uint16_t t = it->second.dst_device;
    bindings_.erase(it);
    if (Device *d = device(t)) {
        d->needs_sync = true;
        if (d->online) syncDevice(*d);
    }
    saveSoon();
}

json Hub::upsertScene(const json &j)
{
    Scene s = sceneFromJson(j);
    for (const auto &a : s.actions) {
        requireDevice(*this, a.device, "scene");
        if (!device(a.device)->output(a.port)) throw std::invalid_argument("scene action port does not exist");
    }
    if (s.id == 0) s.id = next_scene_++;
    else if (!scenes_.count(s.id)) throw std::invalid_argument("unknown scene id");
    scenes_[s.id] = s;
    saveSoon();
    return toJson(s);
}

void Hub::deleteScene(int id)
{
    if (!scenes_.erase(id)) throw std::invalid_argument("unknown scene");
    saveSoon();
}

json Hub::upsertAutomation(const json &j)
{
    Automation a = automationFromJson(j);
    if (a.id == 0) a.id = next_automation_++;
    else if (!automations_.count(a.id)) throw std::invalid_argument("unknown automation id");
    for (const auto &x : a.actions) {
        if (x.value("type", "") == "scene" && !scenes_.count(x.value("scene", 0))) throw std::invalid_argument("action refers to unknown scene");
    }
    automations_[a.id] = a;
    saveSoon();
    return toJson(a);
}

void Hub::deleteAutomation(int id)
{
    if (!automations_.erase(id)) throw std::invalid_argument("unknown automation");
    saveSoon();
}

/* ======================================================================== */
/* Persistence                                                              */
/* ======================================================================== */

void Hub::saveSoon()
{
    dirty_ = true;
    if (save_timer_) return;
    /* back off while the disk is failing so we do not hammer it */
    save_timer_ = loop_.after(std::chrono::milliseconds(save_failed_ ? 30000 : 1000), [this] {
        save_timer_ = 0;
        save();
    });
}

/** Atomic write: temp file + fsync + rename, so a power cut never leaves a half file. */
static bool writeAtomic(const std::string &path, const std::string &data)
{
    const std::string tmp = path + ".tmp";
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0640);
    if (fd < 0) return false;
    size_t off = 0;
    while (off < data.size()) {
        const ssize_t n = ::write(fd, data.data() + off, data.size() - off);
        if (n <= 0) {
            ::close(fd);
            return false;
        }
        off += static_cast<size_t>(n);
    }
    ::fsync(fd);
    ::close(fd);
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

void Hub::save()
{
    json j;
    j["format"] = 1;
    j["saved_ms"] = unixMs();
    json devs = json::array();
    for (const auto &kv : devices_) devs.push_back(toJson(kv.second, false));
    j["devices"] = devs;
    j["rooms"] = roomsJson();
    j["bindings"] = bindingsJson();
    j["scenes"] = scenesJson();
    j["automations"] = automationsJson();
    j["next"] = {{"binding", next_binding_}, {"scene", next_scene_}, {"automation", next_automation_}};
    j["faults"] = faults_.toJson();
    const std::string path = cfg_.data_dir + "/state.json";
    if (!writeAtomic(path, j.dump(1))) {
        LOGE("hub", "cannot write %s: %s", path.c_str(), std::strerror(errno));
        save_failed_ = true;
        faults_.add(0, DOMI_ERR_HUB_STORAGE, "cannot write " + path); /* schedules a retry via saveSoon() */
        return;
    }
    save_failed_ = false;
    dirty_ = false;
    /* keep one backup of the previous good state */
    static int64_t last_backup = 0;
    if (unixMs() - last_backup > 3600 * 1000) {
        last_backup = unixMs();
        writeAtomic(cfg_.data_dir + "/state.backup.json", j.dump(1));
    }
}

void Hub::load()
{
    const std::string path = cfg_.data_dir + "/state.json";
    std::ifstream f(path);
    if (!f) {
        LOGI("hub", "no saved state at %s, starting empty", path.c_str());
        return;
    }
    json j;
    try {
        j = json::parse(f);
    } catch (const std::exception &e) {
        LOGE("hub", "state file %s is corrupted (%s), trying backup", path.c_str(), e.what());
        std::ifstream b(cfg_.data_dir + "/state.backup.json");
        try {
            j = json::parse(b);
        } catch (...) {
            faults_.add(0, DOMI_ERR_HUB_STORAGE, "state file and backup unreadable, starting empty");
            return;
        }
        faults_.add(0, DOMI_ERR_HUB_STORAGE, "state file was corrupted, restored from backup");
    }
    auto each = [&](const char *key, auto fn) {
        if (!j.contains(key)) return;
        for (const auto &x : j[key]) {
            try {
                fn(x);
            } catch (const std::exception &e) {
                LOGE("hub", "skipping invalid %s entry: %s", key, e.what());
            }
        }
    };
    each("devices", [&](const json &x) { Device d = deviceFromJson(x); devices_[d.id] = d; });
    each("rooms", [&](const json &x) { Room r = roomFromJson(x); rooms_[r.id] = r; });
    each("bindings", [&](const json &x) { Binding b = bindingFromJson(x); bindings_[b.id] = b; });
    each("scenes", [&](const json &x) { Scene s = sceneFromJson(x); scenes_[s.id] = s; });
    each("automations", [&](const json &x) { Automation a = automationFromJson(x); automations_[a.id] = a; });
    if (j.contains("next")) {
        next_binding_ = j["next"].value("binding", 1);
        next_scene_ = j["next"].value("scene", 1);
        next_automation_ = j["next"].value("automation", 1);
    }
    for (const auto &kv : bindings_) next_binding_ = std::max(next_binding_, kv.first + 1);
    for (const auto &kv : scenes_) next_scene_ = std::max(next_scene_, kv.first + 1);
    for (const auto &kv : automations_) next_automation_ = std::max(next_automation_, kv.first + 1);
    if (j.contains("faults")) faults_.load(j["faults"]);
    LOGI("hub", "loaded %zu devices, %zu bindings, %zu scenes, %zu automations", devices_.size(), bindings_.size(),
         scenes_.size(), automations_.size());
}

} // namespace domi
