/**
 * @file main.cpp
 * @brief domid - the Domi Hub daemon (product C).
 *
 *   domid [-c /etc/domi/domid.json] [--check-config] [--version] [--print-token]
 *
 * Runs under systemd (Type=notify, WatchdogSec). The watchdog ping is sent
 * from the event-loop thread, so a stuck loop makes systemd restart the hub.
 */
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <execinfo.h>
#include <fcntl.h>
#include <fstream>
#include <random>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "api.hpp"
#include "bus.hpp"
#include "config.hpp"
#include "event_loop.hpp"
#include "firmware.hpp"
#include "hub.hpp"
#include "local_gpio.hpp"
#include "log.hpp"
#include "version.hpp"

using namespace domi;

static EventLoop *g_loop = nullptr;

static void onSignal(int) { if (g_loop) g_loop->stop(); }

/** Fatal signal: dump a backtrace to stderr (journald) and to the crash file, then die. */
static void onCrash(int sig)
{
    void *frames[64];
    const int n = backtrace(frames, 64);
    char head[96];
    const int len = std::snprintf(head, sizeof(head), "\nFATAL: domid crashed with signal %d, backtrace:\n", sig);
    if (len > 0) {
        ssize_t r = ::write(STDERR_FILENO, head, static_cast<size_t>(len));
        (void)r;
    }
    backtrace_symbols_fd(frames, n, STDERR_FILENO);
    const int fd = ::open("/var/lib/domi/crash.log", O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0640);
    if (fd >= 0) {
        if (len > 0) {
            ssize_t r = ::write(fd, head, static_cast<size_t>(len));
            (void)r;
        }
        backtrace_symbols_fd(frames, n, fd);
        ::close(fd);
    }
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}

/** Minimal sd_notify() so we do not depend on libsystemd. */
static void sdNotify(const char *msg)
{
    const char *path = std::getenv("NOTIFY_SOCKET");
    if (!path || !*path) return;
    const int fd = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::strncpy(a.sun_path, path, sizeof(a.sun_path) - 1);
    if (a.sun_path[0] == '@') a.sun_path[0] = 0; /* abstract namespace */
    const socklen_t l = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + std::strlen(path));
    ::sendto(fd, msg, std::strlen(msg), MSG_NOSIGNAL, reinterpret_cast<sockaddr *>(&a), l);
    ::close(fd);
}

static void mkdirs(const std::string &path)
{
    std::string cur;
    for (size_t i = 0; i < path.size(); i++) {
        cur += path[i];
        if (path[i] == '/' && cur.size() > 1) ::mkdir(cur.c_str(), 0750);
    }
    ::mkdir(path.c_str(), 0750);
}

/** API token: from config, else data_dir/api_token, generated on first start (mode 0600). */
static std::string loadToken(const HubConfig &cfg)
{
    if (!cfg.api_token.empty()) return cfg.api_token;
    const std::string path = cfg.data_dir + "/api_token";
    std::ifstream in(path);
    std::string tok;
    if (in >> tok && tok.size() >= 16) return tok;
    unsigned char raw[24];
    std::ifstream ur("/dev/urandom", std::ios::binary);
    if (!ur.read(reinterpret_cast<char *>(raw), sizeof(raw))) {
        std::random_device rd;
        for (auto &b : raw) b = static_cast<unsigned char>(rd());
    }
    static const char *hex = "0123456789abcdef";
    tok.clear();
    for (unsigned char b : raw) {
        tok += hex[b >> 4];
        tok += hex[b & 15];
    }
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        const std::string line = tok + "\n";
        ssize_t r = ::write(fd, line.data(), line.size());
        (void)r;
        ::close(fd);
        LOGI("main", "generated a new API token in %s", path.c_str());
    } else {
        LOGE("main", "cannot write %s: %s", path.c_str(), std::strerror(errno));
    }
    return tok;
}

static void usage()
{
    std::printf("Domi Hub daemon %s\n"
                "usage: domid [-c config.json] [--check-config] [--print-token] [--version]\n",
                DOMI_HUB_VERSION);
}

int main(int argc, char **argv)
{
    std::string cfg_path = "/etc/domi/domid.json";
    bool check_only = false, print_token = false;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if ((a == "-c" || a == "--config") && i + 1 < argc) cfg_path = argv[++i];
        else if (a == "--check-config") check_only = true;
        else if (a == "--print-token") print_token = true;
        else if (a == "--version" || a == "-v") {
            std::printf("%s\n", DOMI_HUB_VERSION);
            return 0;
        } else {
            usage();
            return a == "-h" || a == "--help" ? 0 : 2;
        }
    }

    HubConfig cfg;
    try {
        cfg = HubConfig::load(cfg_path);
    } catch (const std::exception &e) {
        std::fprintf(stderr, "domid: %s\n", e.what());
        return 1;
    }
    if (check_only) {
        std::printf("configuration OK: %zu serial bus(es), wifi %s, http port %u\n", cfg.serial_buses.size(),
                    cfg.wifi_enabled ? "on" : "off", cfg.http_port);
        return 0;
    }

    mkdirs(cfg.data_dir);
    if (!cfg.log_file.empty()) mkdirs(cfg.log_file.substr(0, cfg.log_file.rfind('/')));
    Logger::instance().configure(parseLogLevel(cfg.log_level), cfg.log_file, 2 * 1024 * 1024, 5, true);
    if (!cfg.timezone.empty()) {
        setenv("TZ", cfg.timezone.c_str(), 1);
        tzset();
    }
    const std::string token = loadToken(cfg);
    if (print_token) {
        std::printf("%s\n", token.c_str());
        return 0;
    }

    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    std::signal(SIGSEGV, onCrash);
    std::signal(SIGABRT, onCrash);
    std::signal(SIGBUS, onCrash);
    std::signal(SIGFPE, onCrash);

    LOGI("main", "Domi Hub %s starting (config %s)", DOMI_HUB_VERSION, cfg_path.c_str());

    EventLoop loop;
    g_loop = &loop;
    Bus bus(loop, cfg.hub_id);
    Hub hub(cfg, loop, bus);
    FirmwareManager fw(hub, cfg.data_dir + "/firmware", cfg.update_url);
    LocalGpio gpio(hub, cfg.local_gpio);
    hub.setFirmwareManager(&fw);
    hub.setLocalGpio(&gpio);

    hub.start();
    fw.start();
    if (gpio.start()) LOGI("main", "hub GPIO enabled");
    for (const auto &s : cfg.serial_buses) bus.addSerial(s.path, s.baud);
    if (cfg.wifi_enabled && !bus.startTcp("0.0.0.0", cfg.tcp_port, cfg.discovery_port)) {
        LOGE("main", "Wi-Fi device server could not start");
    }
    ApiServer api(hub, fw, token);
    if (!api.start(cfg.http_bind, cfg.http_port, cfg.web_root)) {
        LOGF("main", "HTTP API could not start, exiting");
        return 1;
    }

    sdNotify("READY=1");
    if (const char *wd = std::getenv("WATCHDOG_USEC")) {
        const long usec = std::atol(wd);
        if (usec > 0) {
            loop.every(std::chrono::milliseconds(usec / 2000), [] { sdNotify("WATCHDOG=1"); });
            LOGI("main", "systemd watchdog enabled (%ld ms)", usec / 1000);
        }
    }

    loop.run();

    LOGI("main", "shutting down");
    sdNotify("STOPPING=1");
    api.stop();
    bus.stop();
    gpio.stop();
    hub.shutdown();
    LOGI("main", "bye");
    return 0;
}
