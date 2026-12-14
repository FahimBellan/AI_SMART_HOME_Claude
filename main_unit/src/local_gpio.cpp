/**
 * @file local_gpio.cpp
 * @brief Raspberry Pi GPIO relays/buttons through /dev/gpiochipN (uAPI v2).
 */
#include "local_gpio.hpp"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/gpio.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "hub.hpp"
#include "log.hpp"
#include "version.hpp"

extern "C" {
#include "domi_cmd.h"
#include "domi_types.h"
}

namespace domi {

static constexpr int kLongPressMs = 800;

LocalGpio::LocalGpio(Hub &hub, const LocalGpioConfig &cfg) : hub_(hub), cfg_(cfg) {}

LocalGpio::~LocalGpio() { stop(); }

bool LocalGpio::start()
{
    if (cfg_.outputs.empty() && cfg_.inputs.empty()) return false;
#ifdef GPIO_V2_GET_LINE_IOCTL
    const int chip = ::open(cfg_.chip.c_str(), O_RDWR | O_CLOEXEC);
    if (chip < 0) {
        LOGW("gpio", "cannot open %s: %s (hub GPIOs disabled)", cfg_.chip.c_str(), std::strerror(errno));
        return false;
    }
    if (!cfg_.outputs.empty()) {
        gpio_v2_line_request req{};
        req.num_lines = static_cast<uint32_t>(cfg_.outputs.size());
        std::snprintf(req.consumer, sizeof(req.consumer), "domid-relays");
        req.config.flags = GPIO_V2_LINE_FLAG_OUTPUT;
        for (size_t i = 0; i < cfg_.outputs.size(); i++) {
            req.offsets[i] = static_cast<uint32_t>(cfg_.outputs[i].line);
        }
        /* all relays start inactive */
        req.config.num_attrs = 1;
        req.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
        uint64_t bits = 0;
        for (size_t i = 0; i < cfg_.outputs.size(); i++) if (!cfg_.outputs[i].active_high) bits |= 1ull << i;
        req.config.attrs[0].attr.values = bits;
        req.config.attrs[0].mask = (cfg_.outputs.size() >= 64) ? ~0ull : ((1ull << cfg_.outputs.size()) - 1);
        if (::ioctl(chip, GPIO_V2_GET_LINE_IOCTL, &req) < 0) {
            LOGE("gpio", "cannot request output lines: %s", std::strerror(errno));
        } else {
            out_fd_ = req.fd;
        }
    }
    if (!cfg_.inputs.empty()) {
        gpio_v2_line_request req{};
        req.num_lines = static_cast<uint32_t>(cfg_.inputs.size());
        std::snprintf(req.consumer, sizeof(req.consumer), "domid-buttons");
        req.config.flags = GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_EDGE_RISING | GPIO_V2_LINE_FLAG_EDGE_FALLING |
                           GPIO_V2_LINE_FLAG_BIAS_PULL_UP;
        for (size_t i = 0; i < cfg_.inputs.size(); i++) req.offsets[i] = static_cast<uint32_t>(cfg_.inputs[i].line);
        req.config.num_attrs = 1;
        req.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_DEBOUNCE;
        req.config.attrs[0].attr.debounce_period_us = 20000;
        req.config.attrs[0].mask = (1ull << cfg_.inputs.size()) - 1;
        if (::ioctl(chip, GPIO_V2_GET_LINE_IOCTL, &req) < 0) {
            LOGE("gpio", "cannot request input lines: %s", std::strerror(errno));
        } else {
            in_fd_ = req.fd;
        }
    }
    ::close(chip);
#else
    LOGW("gpio", "kernel headers without GPIO uAPI v2, hub GPIOs disabled");
    return false;
#endif
    if (out_fd_ < 0 && in_fd_ < 0) return false;

    out_state_.assign(cfg_.outputs.size(), false);
    pressed_.assign(cfg_.inputs.size(), false);
    press_ms_.assign(cfg_.inputs.size(), 0);
    long_timer_.assign(cfg_.inputs.size(), 0);

    Device d;
    d.id = kLocalGpioId;
    d.driver = Driver::LocalGpio;
    d.type = DOMI_DEV_HUB_LOCAL_IO;
    d.name = "Hub GPIO";
    d.part_number = "RPI-GPIO";
    d.fw_version = parseVersion(DOMI_HUB_VERSION);
    for (size_t i = 0; i < cfg_.outputs.size(); i++) {
        Output o;
        o.port = static_cast<int>(i);
        o.name = cfg_.outputs[i].name.empty() ? "Hub relay " + std::to_string(i + 1) : cfg_.outputs[i].name;
        d.outputs.push_back(o);
    }
    for (size_t i = 0; i < cfg_.inputs.size(); i++) {
        d.inputs.push_back({static_cast<int>(i), cfg_.inputs[i].name.empty() ? "Hub button " + std::to_string(i + 1) : cfg_.inputs[i].name});
    }
    hub_.registerVirtualDevice(d);
    if (in_fd_ >= 0) th_ = std::thread(&LocalGpio::inputThread, this);
    LOGI("gpio", "hub GPIO: %zu relays, %zu buttons", cfg_.outputs.size(), cfg_.inputs.size());
    return true;
}

void LocalGpio::stop()
{
    stop_ = true;
    if (th_.joinable()) th_.join();
    if (out_fd_ >= 0) ::close(out_fd_);
    if (in_fd_ >= 0) ::close(in_fd_);
    out_fd_ = in_fd_ = -1;
}

bool LocalGpio::write(int port, bool on)
{
#ifdef GPIO_V2_LINE_SET_VALUES_IOCTL
    if (out_fd_ < 0 || port < 0 || static_cast<size_t>(port) >= cfg_.outputs.size()) return false;
    const bool level = on == cfg_.outputs[static_cast<size_t>(port)].active_high;
    gpio_v2_line_values v{};
    v.mask = 1ull << port;
    v.bits = level ? (1ull << port) : 0;
    if (::ioctl(out_fd_, GPIO_V2_LINE_SET_VALUES_IOCTL, &v) < 0) return false;
    out_state_[static_cast<size_t>(port)] = on;
    return true;
#else
    (void)port;
    (void)on;
    return false;
#endif
}

void LocalGpio::inputThread()
{
#ifdef GPIO_V2_LINE_EVENT_RISING_EDGE
    while (!stop_) {
        pollfd p{in_fd_, POLLIN, 0};
        if (::poll(&p, 1, 300) <= 0) continue;
        gpio_v2_line_event ev{};
        if (::read(in_fd_, &ev, sizeof(ev)) != static_cast<ssize_t>(sizeof(ev))) continue;
        for (size_t i = 0; i < cfg_.inputs.size(); i++) {
            if (static_cast<int>(ev.offset) != cfg_.inputs[i].line) continue;
            const bool high = ev.id == GPIO_V2_LINE_EVENT_RISING_EDGE;
            const bool pressed = high == cfg_.inputs[i].active_high;
            const int idx = static_cast<int>(i);
            const uint64_t ts = ev.timestamp_ns;
            hub_.loop().post([this, idx, pressed, ts] { onEdge(idx, pressed, ts); });
        }
    }
#endif
}

/* Runs on the loop thread: turns edges into click / long_press events. */
void LocalGpio::onEdge(int index, bool pressed, uint64_t)
{
    const size_t i = static_cast<size_t>(index);
    if (pressed == pressed_[i]) return;
    pressed_[i] = pressed;
    if (pressed) {
        press_ms_[i] = EventLoop::nowMs();
        hub_.onInputEvent(kLocalGpioId, index, DOMI_EV_PRESS);
        long_timer_[i] = hub_.loop().after(std::chrono::milliseconds(kLongPressMs), [this, index] {
            const size_t k = static_cast<size_t>(index);
            if (pressed_[k]) {
                long_timer_[k] = 0;
                hub_.onInputEvent(kLocalGpioId, index, DOMI_EV_LONG_PRESS);
            }
        });
    } else {
        hub_.onInputEvent(kLocalGpioId, index, DOMI_EV_RELEASE);
        if (long_timer_[i]) {
            hub_.loop().cancel(long_timer_[i]);
            long_timer_[i] = 0;
            hub_.onInputEvent(kLocalGpioId, index, DOMI_EV_CLICK);
        }
    }
}

} // namespace domi
