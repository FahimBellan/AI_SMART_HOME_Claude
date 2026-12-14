/**
 * @file transport.hpp
 * @brief Byte-stream links between the hub and devices.
 *
 *  - SerialLink : UART / USB-serial / RS-485 adapter / pseudo terminal (simulator)
 *  - TcpServer  : accepts Wi-Fi devices (ESP32, Pico W); each socket is a TcpLink
 *  - Discovery  : UDP broadcast beacon so Wi-Fi devices find the hub
 *
 * Every link delivers raw bytes to a callback on its own I/O thread. The Bus
 * turns them into frames and posts them to the event loop.
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace domi {

class Link;
using LinkPtr = std::shared_ptr<Link>;
using RxCallback = std::function<void(const LinkPtr &, const uint8_t *, size_t)>;
using LinkStateCallback = std::function<void(const LinkPtr &, bool up)>;

class Link : public std::enable_shared_from_this<Link> {
public:
    virtual ~Link() = default;
    virtual std::string name() const = 0;
    virtual bool write(const uint8_t *data, size_t len) = 0; /**< thread safe */
    virtual bool isUp() const = 0;
    virtual void stop() = 0;
    int id() const { return id_; }
    void setId(int id) { id_ = id; }
    uint64_t rxBytes() const { return rx_bytes_; }
    uint64_t txBytes() const { return tx_bytes_; }

protected:
    int id_ = -1;
    std::atomic<uint64_t> rx_bytes_{0};
    std::atomic<uint64_t> tx_bytes_{0};
};

/** Serial port with automatic re-open (USB adapters can disappear). */
class SerialLink : public Link {
public:
    SerialLink(std::string path, int baud, RxCallback rx, LinkStateCallback st);
    ~SerialLink() override;
    void start();
    std::string name() const override { return "uart:" + path_; }
    bool write(const uint8_t *data, size_t len) override;
    bool isUp() const override { return fd_ >= 0; }
    void stop() override;

    /** Configure an already open fd as raw 8N1 at @p baud. */
    static bool configureRaw(int fd, int baud);
    static int openRaw(const std::string &path, int baud);

private:
    void run();
    std::string path_;
    int baud_;
    RxCallback rx_;
    LinkStateCallback st_;
    std::atomic<int> fd_{-1};
    std::atomic<bool> stop_{false};
    std::mutex wmu_;
    std::thread th_;
};

class TcpLink : public Link {
public:
    TcpLink(int fd, std::string peer, RxCallback rx, LinkStateCallback st);
    ~TcpLink() override;
    void start();
    std::string name() const override { return "tcp:" + peer_; }
    bool write(const uint8_t *data, size_t len) override;
    bool isUp() const override { return fd_ >= 0; }
    void stop() override;

private:
    void run();
    std::atomic<int> fd_;
    std::string peer_;
    RxCallback rx_;
    LinkStateCallback st_;
    std::atomic<bool> stop_{false};
    std::mutex wmu_;
    std::thread th_;
};

/** Accepts device connections over TCP and hands out TcpLinks. */
class TcpServer {
public:
    using NewLinkCallback = std::function<void(const std::shared_ptr<TcpLink> &)>;
    TcpServer(std::string bind_addr, uint16_t port, RxCallback rx, LinkStateCallback st, NewLinkCallback nl);
    ~TcpServer();
    bool start();
    void stop();
    uint16_t port() const { return port_; }

private:
    void run();
    std::string bind_;
    uint16_t port_;
    RxCallback rx_;
    LinkStateCallback st_;
    NewLinkCallback nl_;
    int fd_ = -1;
    std::atomic<bool> stop_{false};
    std::thread th_;
};

/** Periodic UDP broadcast: "DOMIHUB1 <tcp_port> <hub_id>". */
class Discovery {
public:
    Discovery(uint16_t udp_port, uint16_t tcp_port, uint16_t hub_id, int interval_ms = 2000);
    ~Discovery();
    void start();
    void stop();

private:
    void run();
    uint16_t udp_port_, tcp_port_, hub_id_;
    int interval_ms_;
    std::atomic<bool> stop_{false};
    std::thread th_;
};

} // namespace domi
