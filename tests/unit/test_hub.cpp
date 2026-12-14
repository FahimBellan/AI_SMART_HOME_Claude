/**
 * @file test_hub.cpp
 * @brief Unit tests of the Domi Hub building blocks that do not need a bus:
 *        data model + validation, firmware image headers, fault register,
 *        event loop. The full hub is exercised end-to-end by
 *        tests/integration/test_system.py with simulated devices.
 */
#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "domi_crc.h"
#include "domi_errors.h"
#include "event_loop.hpp"
#include "faults.hpp"
#include "firmware.hpp"
#include "model.hpp"

using namespace domi;
using nlohmann::json;

static int g_fail = 0, g_run = 0;
#define CHECK(c)                                                                         \
    do {                                                                                 \
        if (!(c)) {                                                                      \
            std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                   \
            g_fail++;                                                                    \
        }                                                                                \
    } while (0)
#define CHECK_THROWS(expr)                                                               \
    do {                                                                                 \
        bool thrown = false;                                                             \
        try { expr; } catch (const std::invalid_argument &) { thrown = true; }           \
        if (!thrown) { std::printf("  FAIL %s:%d: no exception: %s\n", __FILE__, __LINE__, #expr); g_fail++; } \
    } while (0)

static void run(const char *name, const std::function<void()> &fn)
{
    g_run++;
    const int before = g_fail;
    try {
        fn();
    } catch (const std::exception &e) {
        std::printf("  FAIL %s: exception %s\n", name, e.what());
        g_fail++;
    }
    std::printf("%s %s\n", g_fail == before ? "ok  " : "FAIL", name);
}

static void put32(std::vector<uint8_t> &b, size_t off, uint32_t v)
{
    b[off] = static_cast<uint8_t>(v >> 24); b[off + 1] = static_cast<uint8_t>(v >> 16);
    b[off + 2] = static_cast<uint8_t>(v >> 8); b[off + 3] = static_cast<uint8_t>(v);
}

static std::vector<uint8_t> makeImage(uint8_t type, uint32_t version, const std::vector<uint8_t> &payload, const char *pn)
{
    std::vector<uint8_t> b(64, 0);
    std::memcpy(b.data(), "DOMIFW1\0", 8);
    b[8] = type;
    b[9] = 1;
    put32(b, 12, version);
    put32(b, 16, static_cast<uint32_t>(payload.size()));
    put32(b, 20, domi_crc32(payload.data(), payload.size()));
    std::strncpy(reinterpret_cast<char *>(&b[24]), pn, 16);
    put32(b, 40, 1700000000u);
    put32(b, 60, domi_crc32(b.data(), 60));
    b.insert(b.end(), payload.begin(), payload.end());
    return b;
}

int main()
{
    run("version strings", [] {
        CHECK(versionString(DOMI_VERSION(1, 2, 3)) == "1.2.3");
        CHECK(parseVersion("1.2.3") == DOMI_VERSION(1, 2, 3));
        CHECK(parseVersion("10.0.255") == DOMI_VERSION(10, 0, 255));
    });

    run("firmware header ok", [] {
        std::vector<uint8_t> payload(1000);
        for (size_t i = 0; i < payload.size(); i++) payload[i] = static_cast<uint8_t>(i * 7);
        const auto img = makeImage(DOMI_DEV_RELAY, DOMI_VERSION(1, 0, 4), payload, "DR-ESP32");
        const FirmwareImage f = parseFirmwareHeader(img);
        CHECK(f.device_type == DOMI_DEV_RELAY);
        CHECK(f.version == DOMI_VERSION(1, 0, 4));
        CHECK(f.size == 1000);
        CHECK(f.pn_prefix == "DR-ESP32");
    });

    run("firmware header rejects corruption", [] {
        std::vector<uint8_t> payload(300, 0xAB);
        auto img = makeImage(DOMI_DEV_KEY, DOMI_VERSION(1, 1, 0), payload, "");
        auto bad = img;
        bad[0] = 'X';
        CHECK_THROWS(parseFirmwareHeader(bad));
        bad = img;
        bad[70] ^= 0xFF; /* payload byte -> image CRC mismatch */
        CHECK_THROWS(parseFirmwareHeader(bad));
        bad = img;
        bad[13] ^= 0x01; /* header byte -> header CRC mismatch */
        CHECK_THROWS(parseFirmwareHeader(bad));
        bad = img;
        bad.resize(200); /* truncated */
        CHECK_THROWS(parseFirmwareHeader(bad));
        CHECK_THROWS(parseFirmwareHeader(std::vector<uint8_t>(10)));
    });

    run("binding validation", [] {
        json ok = {{"source", {{"device", 17}, {"input", 2}, {"event", "long_press"}}},
                   {"target", {{"device", 16}, {"port", 5}}}, {"action", "on"}, {"led", 1}};
        const Binding b = bindingFromJson(ok);
        CHECK(b.src_device == 17 && b.input == 2 && b.dst_device == 16 && b.port == 5 && b.action == "on" && b.led == 1);
        const json back = toJson(b);
        CHECK(back["source"]["event"] == "long_press");
        json bad = ok;
        bad["action"] = "explode";
        CHECK_THROWS(bindingFromJson(bad));
        bad = ok;
        bad["target"]["port"] = 64;
        CHECK_THROWS(bindingFromJson(bad));
        bad = ok;
        bad["source"]["device"] = 0;
        CHECK_THROWS(bindingFromJson(bad));
        bad = ok;
        bad["source"]["event"] = "wiggle";
        CHECK_THROWS(bindingFromJson(bad));
        CHECK_THROWS(bindingFromJson(json{{"source", ok["source"]}}));
    });

    run("scene validation", [] {
        const Scene s = sceneFromJson({{"name", "Night"}, {"actions", {{{"device", 16}, {"port", 0}, {"state", "off"}}}}});
        CHECK(s.actions.size() == 1 && s.actions[0].state == "off");
        CHECK_THROWS(sceneFromJson({{"name", ""}}));
        CHECK_THROWS(sceneFromJson({{"name", "x"}, {"actions", {{{"device", 16}, {"port", 0}, {"state", "maybe"}}}}}));
    });

    run("automation validation", [] {
        json a = {{"name", "motion"},
                  {"trigger", {{"type", "sensor"}, {"device", 20}, {"sensor", 1}, {"op", "=="}, {"value", 1}}},
                  {"conditions", {{{"type", "time_between"}, {"from", "18:00"}, {"to", "06:00"}}}},
                  {"actions", {{{"type", "set"}, {"device", 16}, {"port", 0}, {"state", "on"}},
                               {{"type", "delay"}, {"ms", 60000}},
                               {{"type", "set"}, {"device", 16}, {"port", 0}, {"state", "off"}}}}};
        const Automation x = automationFromJson(a);
        CHECK(x.enabled && x.actions.size() == 3);
        json bad = a;
        bad["trigger"]["op"] = "~";
        CHECK_THROWS(automationFromJson(bad));
        bad = a;
        bad["conditions"][0]["from"] = "25:00";
        CHECK_THROWS(automationFromJson(bad));
        bad = a;
        bad["actions"] = json::array();
        CHECK_THROWS(automationFromJson(bad));
        bad = a;
        bad["trigger"] = {{"type", "time"}, {"at", "07:30"}, {"days", {1, 9}}};
        CHECK_THROWS(automationFromJson(bad));
        bad["trigger"] = {{"type", "time"}, {"at", "07:30"}, {"days", {1, 5}}};
        automationFromJson(bad);
        bad["trigger"] = {{"type", "moon"}};
        CHECK_THROWS(automationFromJson(bad));
    });

    run("device json roundtrip", [] {
        Device d;
        d.id = 0x0010;
        d.type = DOMI_DEV_RELAY;
        d.name = "Panel 1";
        d.room = "basement";
        d.serial = 0xDEADBEEF;
        d.fw_version = DOMI_VERSION(1, 0, 2);
        d.part_number = "DR-MEGA-36";
        Output o;
        o.port = 3;
        o.name = "Pump";
        o.kind = "pump";
        o.auto_off_s = 300;
        o.interlock_with = 4;
        d.outputs.push_back(o);
        const Device e = deviceFromJson(toJson(d, false));
        CHECK(e.id == d.id && e.name == d.name && e.serial == d.serial && e.fw_version == d.fw_version);
        CHECK(e.outputs.size() == 1 && e.outputs[0].auto_off_s == 300 && e.outputs[0].interlock_with == 4 && e.outputs[0].kind == "pump");
    });

    run("fault register folds repeats and acks", [] {
        FaultLog f;
        int notified = 0;
        f.setListener([&](const Fault &) { notified++; });
        const uint64_t a = f.add(16, DOMI_ERR_RELAY_FAILURE, "port 3");
        const uint64_t b = f.add(16, DOMI_ERR_RELAY_FAILURE, "port 3");
        CHECK(a == b);
        CHECK(f.activeCount() == 1);
        CHECK(f.toJson()[0]["count"] == 2);
        f.add(17, DOMI_ERR_HEARTBEAT_LOST, "");
        CHECK(f.activeCount() == 2);
        CHECK(f.ack(a));
        CHECK(f.activeCount() == 1);
        CHECK(!f.ack(9999));
        /* a new occurrence after ack is a new fault */
        CHECK(f.add(16, DOMI_ERR_RELAY_FAILURE, "again") != a);
        FaultLog g;
        g.load(f.toJson());
        CHECK(g.activeCount() == f.activeCount());
        CHECK(notified >= 3);
    });

    run("event loop timers and call", [] {
        EventLoop loop;
        std::thread th([&] { loop.run(); });
        std::atomic<int> once{0}, rep{0};
        loop.call([&] {
            loop.after(std::chrono::milliseconds(20), [&] { once++; });
            loop.every(std::chrono::milliseconds(10), [&] { rep++; });
            const auto id = loop.after(std::chrono::milliseconds(30), [&] { once += 100; });
            loop.cancel(id);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        CHECK(loop.call([] { return 42; }) == 42);
        bool caught = false;
        try {
            loop.call([]() -> int { throw std::runtime_error("boom"); });
        } catch (const std::runtime_error &) {
            caught = true;
        }
        CHECK(caught);
        loop.post([] { throw std::runtime_error("task error must not kill the loop"); });
        CHECK(loop.call([] { return 1; }) == 1);
        loop.stop();
        th.join();
        CHECK(once == 1);
        CHECK(rep >= 5);
    });

    std::printf("\n%d tests, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
