/**
 * @file faults.cpp
 * @brief Fault register implementation.
 */
#include "faults.hpp"
#include "log.hpp"
#include "model.hpp"

extern "C" {
#include "domi_errors.h"
}

namespace domi {

uint64_t FaultLog::add(uint16_t device, uint8_t code, const std::string &message, int64_t device_ts_ms)
{
    const int64_t now = unixMs();
    for (auto &f : faults_) {
        if (!f.acked && f.device == device && f.code == code) {
            f.count++;
            f.last_ms = now;
            f.message = message;
            if (device_ts_ms) f.device_ts_ms = device_ts_ms;
            if (listener_) listener_(f);
            return f.id;
        }
    }
    Fault f;
    f.id = next_id_++;
    f.first_ms = f.last_ms = now;
    f.device_ts_ms = device_ts_ms;
    f.device = device;
    f.code = code;
    f.severity = domi_severity_name(domi_error_severity(code));
    f.name = domi_error_name(code);
    f.message = message;
    const LogLevel lvl = domi_error_severity(code) >= DOMI_SEV_HIGH ? LogLevel::Error : LogLevel::Warn;
    Logger::instance().log(lvl, "fault", "%s device=%04X %s: %s", f.severity.c_str(), device, f.name.c_str(),
                           message.c_str());
    faults_.push_back(f);
    while (faults_.size() > kMax) faults_.pop_front();
    if (listener_) listener_(faults_.back());
    return f.id;
}

bool FaultLog::ack(uint64_t id)
{
    for (auto &f : faults_) {
        if (f.id == id) {
            f.acked = true;
            return true;
        }
    }
    return false;
}

void FaultLog::ackAll()
{
    for (auto &f : faults_) f.acked = true;
}

void FaultLog::clear() { faults_.clear(); }

size_t FaultLog::activeCount() const
{
    size_t n = 0;
    for (const auto &f : faults_) n += f.acked ? 0 : 1;
    return n;
}

nlohmann::json FaultLog::toJson(bool only_active) const
{
    nlohmann::json a = nlohmann::json::array();
    for (auto it = faults_.rbegin(); it != faults_.rend(); ++it) {
        const Fault &f = *it;
        if (only_active && f.acked) continue;
        a.push_back({{"id", f.id}, {"first_ms", f.first_ms}, {"last_ms", f.last_ms}, {"device_ts_ms", f.device_ts_ms},
                     {"severity", f.severity}, {"device", f.device}, {"code", f.code}, {"name", f.name},
                     {"message", f.message}, {"count", f.count}, {"acked", f.acked}});
    }
    return a;
}

void FaultLog::load(const nlohmann::json &j)
{
    faults_.clear();
    if (!j.is_array()) return;
    for (auto it = j.rbegin(); it != j.rend(); ++it) {
        const auto &x = *it;
        Fault f;
        f.id = x.value("id", 0ull);
        f.first_ms = x.value("first_ms", 0ll);
        f.last_ms = x.value("last_ms", 0ll);
        f.device_ts_ms = x.value("device_ts_ms", 0ll);
        f.severity = x.value("severity", "medium");
        f.device = x.value("device", 0);
        f.code = x.value("code", 0);
        f.name = x.value("name", "");
        f.message = x.value("message", "");
        f.count = x.value("count", 1);
        f.acked = x.value("acked", false);
        if (f.id >= next_id_) next_id_ = f.id + 1;
        faults_.push_back(f);
    }
}

} // namespace domi
