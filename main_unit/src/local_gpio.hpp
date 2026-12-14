/**
 * @file local_gpio.hpp
 * @brief The hub's own relays and buttons (Raspberry Pi header), exposed as
 *        a normal device (id 0xF100) so bindings / scenes / automations work
 *        the same as for a Domi Relay. Uses the Linux GPIO character device
 *        (uAPI v2), no extra library needed.
 */
#pragma once

#include <atomic>
#include <thread>
#include <vector>

#include "config.hpp"

namespace domi {

class Hub;

class LocalGpio {
public:
    LocalGpio(Hub &hub, const LocalGpioConfig &cfg);
    ~LocalGpio();
    /** Opens the chip and registers device 0xF100. Returns false if not available. */
    bool start();
    void stop();
    bool write(int port, bool on);

private:
    void inputThread();
    void onEdge(int index, bool pressed, uint64_t ts_ns);

    Hub &hub_;
    LocalGpioConfig cfg_;
    int out_fd_ = -1;
    int in_fd_ = -1;
    std::vector<bool> out_state_;
    std::vector<bool> pressed_;
    std::vector<uint64_t> press_ms_;
    std::vector<uint64_t> long_timer_;
    std::atomic<bool> stop_{false};
    std::thread th_;
};

} // namespace domi
