/**
 * @file config.hpp
 * @brief Static hub configuration (/etc/domi/domid.json). See docs/04_Main_Unit.md.
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace domi {

struct SerialBusConfig {
    std::string path;      /**< e.g. /dev/ttyAMA0, /dev/ttyUSB0, /dev/pts/3   */
    int baud = 115200;
};

struct LocalGpioConfig {
    std::string chip = "/dev/gpiochip0";
    struct Line { int line; bool active_high; std::string name; };
    std::vector<Line> outputs;
    std::vector<Line> inputs;
};

struct HubConfig {
    uint16_t hub_id = 1;
    std::string data_dir = "/var/lib/domi";
    std::string web_root = "/usr/share/domi/www";
    std::string log_file = "/var/log/domi/domid.log";
    std::string log_level = "info";

    std::string http_bind = "0.0.0.0";
    uint16_t http_port = 8080;
    std::string api_token;                 /**< empty = read data_dir/api_token          */
    bool require_auth = true;

    std::vector<SerialBusConfig> serial_buses;
    bool wifi_enabled = true;
    uint16_t tcp_port = 47801;
    uint16_t discovery_port = 47800;

    LocalGpioConfig local_gpio;

    bool auto_adopt = false;               /**< adopt new devices without asking the user */
    int offline_after_s = 100;             /**< no frame for this long -> device offline  */
    std::string timezone;                  /**< empty = system local time                 */
    double latitude = 0, longitude = 0;    /**< reserved for sunrise/sunset triggers      */

    std::string update_url;                /**< firmware manifest URL, empty = disabled   */
    int update_check_hours = 24;

    /** Loads @p path. Throws std::runtime_error with a readable message on error. */
    static HubConfig load(const std::string &path);
};

} // namespace domi
