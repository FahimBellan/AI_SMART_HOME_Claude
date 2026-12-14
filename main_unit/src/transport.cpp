/**
 * @file transport.cpp
 * @brief Serial, TCP and UDP discovery implementations (Linux).
 */
#include "transport.hpp"
#include "log.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>

namespace domi {

/* ======================================================================== */
/* Serial                                                                   */
/* ======================================================================== */

static speed_t baudConst(int baud)
{
    switch (baud) {
    case 9600: return B9600;
    case 19200: return B19200;
    case 38400: return B38400;
    case 57600: return B57600;
    case 115200: return B115200;
    case 230400: return B230400;
    case 460800: return B460800;
    case 500000: return B500000;
    case 921600: return B921600;
    case 1000000: return B1000000;
    default: return 0;
    }
}

bool SerialLink::configureRaw(int fd, int baud)
{
    struct termios tio{};
    if (tcgetattr(fd, &tio) != 0) return false;
    cfmakeraw(&tio);
    tio.c_cflag |= CLOCAL | CREAD;
    tio.c_cflag &= ~(CSTOPB | PARENB | CRTSCTS);
    tio.c_cflag = (tio.c_cflag & ~CSIZE) | CS8;
    tio.c_cc[VMIN] = 0;
    tio.c_cc[VTIME] = 0;
    const speed_t sp = baudConst(baud);
    if (sp == 0) return false;
    cfsetispeed(&tio, sp);
    cfsetospeed(&tio, sp);
    if (tcsetattr(fd, TCSANOW, &tio) != 0) return false;
    tcflush(fd, TCIOFLUSH);
    return true;
}

int SerialLink::openRaw(const std::string &path, int baud)
{
    const int fd = ::open(path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    if (!configureRaw(fd, baud)) {
        /* Pseudo terminals accept termios too; anything else is an error. */
        ::close(fd);
        return -1;
    }
    return fd;
}

SerialLink::SerialLink(std::string path, int baud, RxCallback rx, LinkStateCallback st)
    : path_(std::move(path)), baud_(baud), rx_(std::move(rx)), st_(std::move(st))
{
}

SerialLink::~SerialLink() { stop(); }

void SerialLink::start() { th_ = std::thread(&SerialLink::run, this); }

void SerialLink::stop()
{
    stop_ = true;
    if (th_.joinable() && std::this_thread::get_id() != th_.get_id()) th_.join();
    const int fd = fd_.exchange(-1);
    if (fd >= 0) ::close(fd);
}

bool SerialLink::write(const uint8_t *data, size_t len)
{
    std::lock_guard<std::mutex> lk(wmu_);
    const int fd = fd_;
    if (fd < 0) return false;
    size_t off = 0;
    int spins = 0;
    while (off < len) {
        const ssize_t n = ::write(fd, data + off, len - off);
        if (n > 0) {
            off += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EINTR) && spins++ < 200) {
            struct pollfd p{fd, POLLOUT, 0};
            ::poll(&p, 1, 10);
            continue;
        }
        LOGW("uart", "%s write failed: %s", path_.c_str(), std::strerror(errno));
        return false;
    }
    tx_bytes_ += len;
    return true;
}

void SerialLink::run()
{
    auto self = shared_from_this();
    bool logged_missing = false;
    while (!stop_) {
        if (fd_ < 0) {
            const int fd = openRaw(path_, baud_);
            if (fd < 0) {
                if (!logged_missing) {
                    LOGW("uart", "cannot open %s (%s), retrying every 2 s", path_.c_str(), std::strerror(errno));
                    logged_missing = true;
                }
                for (int i = 0; i < 20 && !stop_; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }
            logged_missing = false;
            fd_ = fd;
            LOGI("uart", "%s opened at %d baud", path_.c_str(), baud_);
            if (st_) st_(self, true);
        }
        struct pollfd p{fd_, POLLIN, 0};
        const int r = ::poll(&p, 1, 200);
        if (r < 0 && errno != EINTR) {
            LOGE("uart", "poll on %s: %s", path_.c_str(), std::strerror(errno));
        }
        if (r <= 0) continue;
        if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            LOGW("uart", "%s disconnected", path_.c_str());
            const int fd = fd_.exchange(-1);
            if (fd >= 0) ::close(fd);
            if (st_) st_(self, false);
            continue;
        }
        uint8_t buf[512];
        const ssize_t n = ::read(fd_, buf, sizeof(buf));
        if (n > 0) {
            rx_bytes_ += static_cast<uint64_t>(n);
            rx_(self, buf, static_cast<size_t>(n));
        } else if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
            LOGW("uart", "%s read error, reopening", path_.c_str());
            const int fd = fd_.exchange(-1);
            if (fd >= 0) ::close(fd);
            if (st_) st_(self, false);
        }
    }
}

/* ======================================================================== */
/* TCP                                                                      */
/* ======================================================================== */

TcpLink::TcpLink(int fd, std::string peer, RxCallback rx, LinkStateCallback st)
    : fd_(fd), peer_(std::move(peer)), rx_(std::move(rx)), st_(std::move(st))
{
}

TcpLink::~TcpLink() { stop(); }

void TcpLink::start() { th_ = std::thread(&TcpLink::run, this); }

void TcpLink::stop()
{
    stop_ = true;
    const int fd = fd_.exchange(-1);
    if (fd >= 0) {
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
    }
    if (th_.joinable() && std::this_thread::get_id() != th_.get_id()) th_.join();
    else if (th_.joinable()) th_.detach();
}

bool TcpLink::write(const uint8_t *data, size_t len)
{
    std::lock_guard<std::mutex> lk(wmu_);
    const int fd = fd_;
    if (fd < 0) return false;
    size_t off = 0;
    while (off < len) {
        const ssize_t n = ::send(fd, data + off, len - off, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        off += static_cast<size_t>(n);
    }
    tx_bytes_ += len;
    return true;
}

void TcpLink::run()
{
    auto self = shared_from_this();
    if (st_) st_(self, true);
    while (!stop_) {
        const int fd = fd_;
        if (fd < 0) break;
        struct pollfd p{fd, POLLIN, 0};
        const int r = ::poll(&p, 1, 500);
        if (r <= 0) continue;
        uint8_t buf[1024];
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        rx_bytes_ += static_cast<uint64_t>(n);
        rx_(self, buf, static_cast<size_t>(n));
    }
    const int fd = fd_.exchange(-1);
    if (fd >= 0) ::close(fd);
    LOGI("tcp", "device connection %s closed", peer_.c_str());
    if (st_) st_(self, false);
}

TcpServer::TcpServer(std::string bind_addr, uint16_t port, RxCallback rx, LinkStateCallback st, NewLinkCallback nl)
    : bind_(std::move(bind_addr)), port_(port), rx_(std::move(rx)), st_(std::move(st)), nl_(std::move(nl))
{
}

TcpServer::~TcpServer() { stop(); }

bool TcpServer::start()
{
    fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd_ < 0) return false;
    int one = 1;
    ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port_);
    a.sin_addr.s_addr = bind_.empty() ? htonl(INADDR_ANY) : inet_addr(bind_.c_str());
    if (::bind(fd_, reinterpret_cast<sockaddr *>(&a), sizeof(a)) != 0 || ::listen(fd_, 16) != 0) {
        LOGE("tcp", "cannot listen on %s:%u: %s", bind_.c_str(), port_, std::strerror(errno));
        ::close(fd_);
        fd_ = -1;
        return false;
    }
    if (port_ == 0) {
        socklen_t l = sizeof(a);
        ::getsockname(fd_, reinterpret_cast<sockaddr *>(&a), &l);
        port_ = ntohs(a.sin_port);
    }
    LOGI("tcp", "listening for Wi-Fi devices on port %u", port_);
    th_ = std::thread(&TcpServer::run, this);
    return true;
}

void TcpServer::stop()
{
    stop_ = true;
    if (fd_ >= 0) {
        ::shutdown(fd_, SHUT_RDWR);
        ::close(fd_);
        fd_ = -1;
    }
    if (th_.joinable()) th_.join();
}

void TcpServer::run()
{
    while (!stop_) {
        struct pollfd p{fd_, POLLIN, 0};
        if (::poll(&p, 1, 500) <= 0) continue;
        sockaddr_in peer{};
        socklen_t l = sizeof(peer);
        const int c = ::accept4(fd_, reinterpret_cast<sockaddr *>(&peer), &l, SOCK_CLOEXEC);
        if (c < 0) continue;
        int one = 1;
        ::setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        ::setsockopt(c, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
        char ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
        const std::string name = std::string(ip) + ":" + std::to_string(ntohs(peer.sin_port));
        LOGI("tcp", "device connected from %s", name.c_str());
        auto link = std::make_shared<TcpLink>(c, name, rx_, st_);
        nl_(link);
        link->start();
    }
}

/* ======================================================================== */
/* Discovery beacon                                                         */
/* ======================================================================== */

Discovery::Discovery(uint16_t udp_port, uint16_t tcp_port, uint16_t hub_id, int interval_ms)
    : udp_port_(udp_port), tcp_port_(tcp_port), hub_id_(hub_id), interval_ms_(interval_ms)
{
}

Discovery::~Discovery() { stop(); }

void Discovery::start() { th_ = std::thread(&Discovery::run, this); }

void Discovery::stop()
{
    stop_ = true;
    if (th_.joinable()) th_.join();
}

void Discovery::run()
{
    const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        LOGE("discovery", "socket: %s", std::strerror(errno));
        return;
    }
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(udp_port_);
    a.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    char msg[48];
    const int n = std::snprintf(msg, sizeof(msg), "DOMIHUB1 %u %u", tcp_port_, hub_id_);
    bool warned = false;
    while (!stop_) {
        if (::sendto(fd, msg, static_cast<size_t>(n), 0, reinterpret_cast<sockaddr *>(&a), sizeof(a)) < 0 && !warned) {
            LOGW("discovery", "broadcast failed: %s (Wi-Fi devices will not find the hub)", std::strerror(errno));
            warned = true;
        }
        for (int i = 0; i < interval_ms_ / 100 && !stop_; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    ::close(fd);
}

} // namespace domi
