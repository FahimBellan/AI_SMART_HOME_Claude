/**
 * @file faults.hpp
 * @brief Fault register: every error reported by a device or detected by the
 *        hub becomes a fault the user can see (web UI, CLI, API) and acknowledge.
 *        Repeated identical faults are folded into one entry with a counter.
 */
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <string>

#include "json.hpp"

namespace domi {

struct Fault {
    uint64_t id = 0;
    int64_t first_ms = 0;
    int64_t last_ms = 0;
    int64_t device_ts_ms = 0;  /**< timestamp reported by the device (0 = none)      */
    std::string severity;      /**< info, low, medium, high, critical                 */
    uint16_t device = 0;       /**< 0 = the hub itself                                */
    uint8_t code = 0;
    std::string name;
    std::string message;
    int count = 1;
    bool acked = false;
};

class FaultLog {
public:
    using Listener = std::function<void(const Fault &)>;

    void setListener(Listener l) { listener_ = std::move(l); }
    /** Adds (or folds into an existing unacknowledged) fault. Returns its id. */
    uint64_t add(uint16_t device, uint8_t code, const std::string &message, int64_t device_ts_ms = 0);
    bool ack(uint64_t id);
    void ackAll();
    void clear();
    size_t activeCount() const;

    nlohmann::json toJson(bool only_active = false) const;
    void load(const nlohmann::json &j);

private:
    std::deque<Fault> faults_;
    uint64_t next_id_ = 1;
    Listener listener_;
    static constexpr size_t kMax = 500;
};

} // namespace domi
