/**
 * @file config.cpp
 * @brief Parses /etc/domi/domid.json into HubConfig.
 */
#include "config.hpp"

#include <fstream>
#include <stdexcept>

#include "json.hpp"

namespace domi {

using nlohmann::json;

template <typename T>
static void opt(const json &j, const char *key, T &out)
{
    if (j.contains(key) && !j.at(key).is_null()) out = j.at(key).get<T>();
}

HubConfig HubConfig::load(const std::string &path)
{
    std::ifstream f(path);
    if (!f) throw std::runtime_error("cannot open config file " + path);
    json j;
    try {
        j = json::parse(f, nullptr, true, true /* allow comments */);
    } catch (const std::exception &e) {
        throw std::runtime_error("config " + path + ": " + e.what());
    }
    HubConfig c;
    try {
        opt(j, "hub_id", c.hub_id);
        opt(j, "data_dir", c.data_dir);
        opt(j, "web_root", c.web_root);
        opt(j, "log_file", c.log_file);
        opt(j, "log_level", c.log_level);
        if (j.contains("http")) {
            const auto &h = j["http"];
            opt(h, "bind", c.http_bind);
            opt(h, "port", c.http_port);
            opt(h, "api_token", c.api_token);
            opt(h, "require_auth", c.require_auth);
        }
        if (j.contains("bus")) {
            const auto &b = j["bus"];
            if (b.contains("serial")) {
                for (const auto &s : b["serial"]) {
                    SerialBusConfig sc;
                    opt(s, "path", sc.path);
                    opt(s, "baud", sc.baud);
                    if (sc.path.empty()) throw std::runtime_error("bus.serial entry without path");
                    c.serial_buses.push_back(sc);
                }
            }
            opt(b, "wifi_enabled", c.wifi_enabled);
            opt(b, "tcp_port", c.tcp_port);
            opt(b, "discovery_port", c.discovery_port);
            opt(b, "auto_adopt", c.auto_adopt);
            opt(b, "offline_after_s", c.offline_after_s);
        }
        if (j.contains("local_gpio")) {
            const auto &g = j["local_gpio"];
            opt(g, "chip", c.local_gpio.chip);
            auto lines = [](const json &arr, std::vector<LocalGpioConfig::Line> &out) {
                for (const auto &x : arr) {
                    LocalGpioConfig::Line ln{x.value("line", -1), x.value("active_high", true), x.value("name", std::string())};
                    if (ln.line < 0) throw std::runtime_error("local_gpio line missing");
                    out.push_back(ln);
                }
            };
            if (g.contains("outputs")) lines(g["outputs"], c.local_gpio.outputs);
            if (g.contains("inputs")) lines(g["inputs"], c.local_gpio.inputs);
        }
        opt(j, "timezone", c.timezone);
        opt(j, "latitude", c.latitude);
        opt(j, "longitude", c.longitude);
        if (j.contains("updates")) {
            opt(j["updates"], "url", c.update_url);
            opt(j["updates"], "check_hours", c.update_check_hours);
        }
    } catch (const json::exception &e) {
        throw std::runtime_error("config " + path + ": " + e.what());
    }
    if (c.hub_id == 0 || c.hub_id > 0x000F) throw std::runtime_error("hub_id must be 1..15");
    return c;
}

} // namespace domi
