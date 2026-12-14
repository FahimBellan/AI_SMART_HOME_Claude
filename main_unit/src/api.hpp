/**
 * @file api.hpp
 * @brief REST API + server-sent events + static web UI (docs/06_REST_API.md).
 */
#pragma once

#include <memory>
#include <string>
#include <thread>

namespace httplib {
class Server;
}

namespace domi {

class Hub;
class FirmwareManager;

class ApiServer {
public:
    ApiServer(Hub &hub, FirmwareManager &fw, std::string token);
    ~ApiServer();
    bool start(const std::string &bind, uint16_t port, const std::string &web_root);
    void stop();

private:
    void routes();
    Hub &hub_;
    FirmwareManager &fw_;
    std::string token_;
    std::unique_ptr<httplib::Server> srv_;
    std::thread th_;
};

} // namespace domi
