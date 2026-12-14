/**
 * @file domi_sim.c
 * @brief Domi device simulator: runs the real device core on a PC.
 *
 * Simulates a Domi Key, Domi Relay or Domi Sense so the hub, the web UI and
 * automations can be tested without hardware. It connects to the hub over
 * TCP (like a Wi-Fi device) or a serial port / pseudo terminal (like a wired
 * device), prints every output/LED/state change on stdout and accepts
 * commands on stdin:
 *
 *   press <i> | release <i> | click <i> | hold <i> <ms>   - button input i
 *   sensor <i> <value>                                    - set sensor reading
 *   status                                                - print node state
 *   factory-reset | reboot | quit
 *
 * Usage examples (see docs/12_Simulator.md):
 *   domi-sim --type relay --outputs 8 --tcp 127.0.0.1:47801 --nvm /tmp/relay.nvm
 *   domi-sim --type key --inputs 4 --discover
 */
#define _DEFAULT_SOURCE
#include "sim_hal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>

typedef struct {
    char tcp_host[256];
    unsigned tcp_port;
    char serial[256];
    unsigned baud;
    int discover;
    unsigned discover_port;
} uplink_cfg_t;

static volatile sig_atomic_t g_stop;
static void on_signal(int s) { (void)s; g_stop = 1; }

static void usage(void)
{
    fprintf(stderr,
        "usage: domi-sim [options]\n"
        "  --type key|relay|sense   product to simulate (default relay)\n"
        "  --outputs N --inputs N --leds N --sensors N   override I/O counts\n"
        "  --tcp HOST:PORT          connect to the hub over TCP (Wi-Fi path)\n"
        "  --discover [PORT]        find the hub by its UDP beacon (default 47800)\n"
        "  --serial PATH [--baud B] use a serial port or pty (wired path)\n"
        "  --nvm FILE               EEPROM image (default ./domi-sim-<type>.nvm)\n"
        "  --fw X.Y.Z               firmware version to report (default 1.0.0)\n"
        "  --pn PART                part number (default SIM-<TYPE>)\n"
        "  --quiet                  only print changes\n");
}

static int set_nonblock(int fd)
{
    const int fl = fcntl(fd, F_GETFL, 0);
    return fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

static int tcp_connect(const char *host, unsigned port)
{
    char ps[16];
    snprintf(ps, sizeof(ps), "%u", port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, ps, &hints, &res) != 0 || !res) return -1;
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd >= 0 && connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd >= 0) {
        const int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        set_nonblock(fd);
    }
    return fd;
}

static speed_t baud_const(unsigned b)
{
    switch (b) {
    case 9600: return B9600;
    case 19200: return B19200;
    case 38400: return B38400;
    case 57600: return B57600;
    case 230400: return B230400;
    default: return B115200;
    }
}

static int serial_open(const char *path, unsigned baud)
{
    const int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) return -1;
    struct termios t;
    if (tcgetattr(fd, &t) == 0) {
        cfmakeraw(&t);
        cfsetispeed(&t, baud_const(baud));
        cfsetospeed(&t, baud_const(baud));
        tcsetattr(fd, TCSANOW, &t);
    }
    return fd;
}

/** Wait up to @p timeout_ms for a "DOMIHUB1 <tcp_port> <hub_id>" beacon. */
static bool discover_hub(unsigned udp_port, char *host, size_t hl, unsigned *tcp_port, int timeout_ms)
{
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return false;
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)udp_port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    bool ok = false;
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) == 0) {
        struct pollfd p = {fd, POLLIN, 0};
        if (poll(&p, 1, timeout_ms) > 0) {
            char buf[128];
            struct sockaddr_in from;
            socklen_t fl = sizeof(from);
            const ssize_t r = recvfrom(fd, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&from, &fl);
            unsigned port = 0, hub = 0;
            if (r > 0) {
                buf[r] = 0;
                if (sscanf(buf, "DOMIHUB1 %u %u", &port, &hub) == 2 && port > 0 && port < 65536) {
                    inet_ntop(AF_INET, &from.sin_addr, host, (socklen_t)hl);
                    *tcp_port = port;
                    ok = true;
                }
            }
        }
    }
    close(fd);
    return ok;
}

static int uplink_open(const uplink_cfg_t *u)
{
    if (u->serial[0]) return serial_open(u->serial, u->baud);
    if (u->discover) {
        char host[64];
        unsigned port = 0;
        if (!discover_hub(u->discover_port, host, sizeof(host), &port, 1000)) return -1;
        return tcp_connect(host, port);
    }
    return tcp_connect(u->tcp_host, u->tcp_port);
}

static uint32_t parse_version(const char *s)
{
    unsigned a = 1, b = 0, c = 0;
    sscanf(s, "%u.%u.%u", &a, &b, &c);
    return DOMI_VERSION(a & 0xFFu, b & 0xFFu, c & 0xFFu);
}

typedef struct {
    int idx;
    uint32_t release_at;
} hold_t;

static void handle_cmd(char *line, domi_node_t *n, sim_ctx_t *s, hold_t *hold)
{
    char cmd[32] = {0};
    long a = 0, b = 0;
    const int k = sscanf(line, "%31s %ld %ld", cmd, &a, &b);
    if (k < 1) return;
    const uint32_t now = SIM_HAL.millis(s);
    const bool in_ok = a >= 0 && a < (long)DOMI_MAX_INPUTS;
    if (!strcmp(cmd, "press") && k >= 2 && in_ok) {
        s->inputs[a] = true;
    } else if (!strcmp(cmd, "release") && k >= 2 && in_ok) {
        s->inputs[a] = false;
    } else if ((!strcmp(cmd, "click") || !strcmp(cmd, "hold")) && k >= 2 && in_ok) {
        s->inputs[a] = true;
        hold->idx = (int)a;
        hold->release_at = now + (uint32_t)(!strcmp(cmd, "hold") && k >= 3 ? b : 120);
    } else if (!strcmp(cmd, "sensor") && k >= 3 && a >= 0 && a < (long)DOMI_MAX_SENSORS) {
        s->sensors[a].value = (int32_t)b;
    } else if (!strcmp(cmd, "status")) {
        printf("STATUS state=%u id=0x%04x serial=%08x fw=%u.%u.%u outputs=", n->state,
               n->prof.device_id, n->serial, DOMI_VERSION_MAJOR(s->fw_version),
               DOMI_VERSION_MINOR(s->fw_version), DOMI_VERSION_PATCH(s->fw_version));
        for (uint8_t i = 0; i < n->desc->num_outputs; i++) putchar(s->outputs[i] ? '1' : '0');
        putchar('\n');
    } else if (!strcmp(cmd, "factory-reset")) {
        domi_node_factory_reset(n);
    } else if (!strcmp(cmd, "reboot")) {
        s->reboot_requested = 1;
    } else if (!strcmp(cmd, "quit") || !strcmp(cmd, "exit")) {
        g_stop = 1;
    } else {
        printf("ERR unknown command: %s\n", line);
    }
    fflush(stdout);
}

int main(int argc, char **argv)
{
    static sim_ctx_t s;
    static domi_node_t node;
    static domi_parser_t parsers[1];
    static domi_node_desc_t desc;
    uplink_cfg_t up;
    memset(&up, 0, sizeof(up));
    strcpy(up.tcp_host, "127.0.0.1");
    up.tcp_port = 47801;
    up.baud = 115200;
    up.discover_port = 47800;

    const char *type = "relay";
    int outputs = -1, inputs = -1, leds = -1, sensors = -1;
    const char *nvm = NULL, *pn = NULL, *fw = "1.0.0";
    for (int i = 1; i < argc; i++) {
        const char *o = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(o, "--type") && v) { type = v; i++; }
        else if (!strcmp(o, "--outputs") && v) { outputs = atoi(v); i++; }
        else if (!strcmp(o, "--inputs") && v) { inputs = atoi(v); i++; }
        else if (!strcmp(o, "--leds") && v) { leds = atoi(v); i++; }
        else if (!strcmp(o, "--sensors") && v) { sensors = atoi(v); i++; }
        else if (!strcmp(o, "--tcp") && v) {
            const char *c = strrchr(v, ':');
            if (!c) { usage(); return 2; }
            snprintf(up.tcp_host, sizeof(up.tcp_host), "%.*s", (int)(c - v), v);
            up.tcp_port = (unsigned)atoi(c + 1);
            i++;
        }
        else if (!strcmp(o, "--discover")) {
            up.discover = 1;
            if (v && v[0] != '-') { up.discover_port = (unsigned)atoi(v); i++; }
        }
        else if (!strcmp(o, "--serial") && v) { snprintf(up.serial, sizeof(up.serial), "%s", v); i++; }
        else if (!strcmp(o, "--baud") && v) { up.baud = (unsigned)atoi(v); i++; }
        else if (!strcmp(o, "--nvm") && v) { nvm = v; i++; }
        else if (!strcmp(o, "--fw") && v) { fw = v; i++; }
        else if (!strcmp(o, "--pn") && v) { pn = v; i++; }
        else if (!strcmp(o, "--quiet")) { s.quiet = true; }
        else { usage(); return 2; }
    }

    static char pn_buf[17];
    memset(&desc, 0, sizeof(desc));
    desc.hw_rev = 1;
    desc.num_links = 1;
    if (!strcmp(type, "key")) {
        desc.device_type = DOMI_DEV_KEY;
        desc.num_inputs = 6; desc.num_leds = 6;
    } else if (!strcmp(type, "sense")) {
        desc.device_type = DOMI_DEV_SENSE;
        desc.num_sensors = 4;
    } else if (!strcmp(type, "relay")) {
        desc.device_type = DOMI_DEV_RELAY;
        desc.num_outputs = 8; desc.num_inputs = 2;
    } else {
        usage();
        return 2;
    }
    if (outputs >= 0) desc.num_outputs = (uint8_t)(outputs > (int)DOMI_MAX_OUTPUTS ? DOMI_MAX_OUTPUTS : (unsigned)outputs);
    if (inputs >= 0) desc.num_inputs = (uint8_t)(inputs > (int)DOMI_MAX_INPUTS ? DOMI_MAX_INPUTS : (unsigned)inputs);
    if (leds >= 0) desc.num_leds = (uint8_t)(leds > (int)DOMI_MAX_LEDS ? DOMI_MAX_LEDS : (unsigned)leds);
    if (sensors >= 0) desc.num_sensors = (uint8_t)(sensors > 4 ? 4 : sensors);
    if (!pn) {
        snprintf(pn_buf, sizeof(pn_buf), "SIM-%s", type);
        for (char *p = pn_buf; *p; p++) if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
        pn = pn_buf;
    }
    desc.part_number = pn;
    s.fw_version = parse_version(fw);

    /* default sensor kinds: light, motion, temperature (0.1 C), humidity (0.1 %) */
    s.sensors[0] = (domi_sensor_sample_t){DOMI_SENSOR_LIGHT, 0, 500};
    s.sensors[1] = (domi_sensor_sample_t){DOMI_SENSOR_MOTION, 0, 0};
    s.sensors[2] = (domi_sensor_sample_t){DOMI_SENSOR_TEMPERATURE, -1, 215};
    s.sensors[3] = (domi_sensor_sample_t){DOMI_SENSOR_HUMIDITY, -1, 450};

    if (nvm) snprintf(s.nvm_path, sizeof(s.nvm_path), "%s", nvm);
    else snprintf(s.nvm_path, sizeof(s.nvm_path), "domi-sim-%s.nvm", type);
    sim_nvm_load(&s);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);

    s.fd = uplink_open(&up);
    desc.fw_version = s.fw_version;
    domi_node_init(&node, &desc, &SIM_HAL, &s, parsers);
    printf("SIM type=%s serial=%08x fw=%s uplink=%s\n", type, node.serial, fw, s.fd >= 0 ? "up" : "down");

    hold_t hold = {-1, 0};
    uint32_t next_reconnect = 0;
    char line[256];
    size_t ll = 0;
    while (!g_stop) {
        struct pollfd p[2] = {{STDIN_FILENO, POLLIN, 0}, {s.fd, POLLIN, 0}};
        poll(p, s.fd >= 0 ? 2 : 1, 5);
        if (p[0].revents & (POLLIN | POLLHUP)) {
            char c;
            const ssize_t r = read(STDIN_FILENO, &c, 1);
            if (r == 0) {
                p[0].fd = -1; /* stdin closed: keep running (daemon-like) */
                close(STDIN_FILENO);
            } else if (r == 1) {
                if (c == '\n' || ll == sizeof(line) - 1) {
                    line[ll] = 0;
                    ll = 0;
                    handle_cmd(line, &node, &s, &hold);
                } else {
                    line[ll++] = c;
                }
            }
        }
        const uint32_t now = SIM_HAL.millis(&s);
        if (hold.idx >= 0 && (int32_t)(now - hold.release_at) >= 0) {
            s.inputs[hold.idx] = false;
            hold.idx = -1;
        }
        if (s.fd < 0 && (int32_t)(now - next_reconnect) >= 0) {
            next_reconnect = now + 1000;
            s.fd = uplink_open(&up);
            if (s.fd >= 0) {
                printf("UPLINK up\n");
                domi_node_uplink_up(&node);
            }
        }
        domi_node_poll(&node);
        if (s.link_lost) {
            s.link_lost = 0;
            next_reconnect = SIM_HAL.millis(&s) + 1000;
            printf("UPLINK down\n");
            domi_node_uplink_down(&node);
        }
        if (s.reboot_requested) {
            s.reboot_requested = 0;
            if (s.fw_armed) {
                s.fw_version = s.fw_new_version;
                s.fw_armed = 0;
            }
            desc.fw_version = s.fw_version;
            printf("REBOOT fw=%u.%u.%u\n", DOMI_VERSION_MAJOR(s.fw_version),
                   DOMI_VERSION_MINOR(s.fw_version), DOMI_VERSION_PATCH(s.fw_version));
            memset(s.outputs, 0, sizeof(s.outputs));
            domi_node_init(&node, &desc, &SIM_HAL, &s, parsers);
        }
    }
    if (s.fd >= 0) close(s.fd);
    return 0;
}
