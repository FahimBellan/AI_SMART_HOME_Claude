/**
 * @file api.cpp
 * @brief HTTP API of the Domi Hub. Every handler runs its logic on the event
 *        loop (EventLoop::call) so there are no data races with the bus.
 */
#include "api.hpp"
#include "domi_errors.h"

#include <future>

#include "firmware.hpp"
#include "httplib.h"
#include "hub.hpp"
#include "log.hpp"
#include "version.hpp"

extern "C" {
#include "domi_node.h"
}

namespace domi {

using httplib::Request;
using httplib::Response;

namespace {

void sendJson(Response &res, const json &j, int status = 200)
{
    res.status = status;
    res.set_content(j.dump(), "application/json");
}

void sendError(Response &res, int status, const std::string &msg) { sendJson(res, {{"error", msg}}, status); }

json body(const Request &req)
{
    if (req.body.empty()) return json::object();
    try {
        return json::parse(req.body);
    } catch (const std::exception &e) {
        throw std::invalid_argument(std::string("invalid JSON body: ") + e.what());
    }
}

int intParam(const Request &req, size_t i)
{
    try {
        return std::stoi(req.matches[i].str());
    } catch (...) {
        throw std::invalid_argument("invalid number in URL");
    }
}

bool constTimeEq(const std::string &a, const std::string &b)
{
    if (a.size() != b.size()) return false;
    unsigned char d = 0;
    for (size_t i = 0; i < a.size(); i++) d |= static_cast<unsigned char>(a[i] ^ b[i]);
    return d == 0;
}

} // namespace

ApiServer::ApiServer(Hub &hub, FirmwareManager &fw, std::string token)
    : hub_(hub), fw_(fw), token_(std::move(token)), srv_(std::make_unique<httplib::Server>())
{
}

ApiServer::~ApiServer() { stop(); }

void ApiServer::stop()
{
    if (srv_) srv_->stop();
    if (th_.joinable()) th_.join();
}

bool ApiServer::start(const std::string &bind, uint16_t port, const std::string &web_root)
{
    routes();
    if (!web_root.empty() && !srv_->set_mount_point("/", web_root)) {
        LOGW("api", "web root %s not found, web UI disabled", web_root.c_str());
    }
    if (!srv_->bind_to_port(bind, port)) {
        LOGE("api", "cannot listen on %s:%u", bind.c_str(), port);
        return false;
    }
    th_ = std::thread([this] { srv_->listen_after_bind(); });
    LOGI("api", "HTTP API and web UI on http://%s:%u", bind.c_str(), port);
    return true;
}

void ApiServer::routes()
{
    auto &s = *srv_;
    s.set_payload_max_length(8 * 1024 * 1024); /* firmware uploads */
    s.set_read_timeout(30, 0);
    /* Each open event stream (tablet, phone, CLI "events") holds one worker
     * thread, so the pool is sized for several dashboards plus API calls. */
    s.new_task_queue = [] { return new httplib::ThreadPool(32); };

    /* ---- security headers + authentication ---- */
    s.set_pre_routing_handler([this](const Request &req, Response &res) {
        res.set_header("X-Content-Type-Options", "nosniff");
        res.set_header("Cache-Control", "no-store");
        res.set_header("X-Frame-Options", "DENY");
        res.set_header("Referrer-Policy", "no-referrer");
        if (req.path.rfind("/api/", 0) != 0 || req.path == "/api/v1/health" || !hub_.config().require_auth) {
            return httplib::Server::HandlerResponse::Unhandled;
        }
        std::string tok;
        const std::string auth = req.get_header_value("Authorization");
        if (auth.rfind("Bearer ", 0) == 0) tok = auth.substr(7);
        else if (req.has_param("token")) tok = req.get_param_value("token");
        if (!token_.empty() && constTimeEq(tok, token_)) return httplib::Server::HandlerResponse::Unhandled;
        LOGW("api", "rejected unauthenticated request %s %s from %s", req.method.c_str(), req.path.c_str(), req.remote_addr.c_str());
        sendError(res, 401, "missing or invalid API token");
        return httplib::Server::HandlerResponse::Handled;
    });

    s.set_exception_handler([this](const Request &req, Response &res, std::exception_ptr ep) {
        try {
            std::rethrow_exception(ep);
        } catch (const std::invalid_argument &e) {
            sendError(res, 400, e.what());
        } catch (const json::exception &e) {
            sendError(res, 400, std::string("bad request: ") + e.what());
        } catch (const std::exception &e) {
            LOGE("api", "%s %s failed: %s", req.method.c_str(), req.path.c_str(), e.what());
            const std::string msg = req.method + " " + req.path + ": " + e.what();
            Hub *hub = &hub_;
            hub_.loop().post([hub, msg] { hub->faults().add(0, DOMI_ERR_HUB_INTERNAL, msg); });
            sendError(res, 500, e.what());
        }
    });

    s.set_logger([](const Request &req, const Response &res) {
        if (req.path.rfind("/api/", 0) == 0 && req.path != "/api/v1/events") {
            LOGD("api", "%s %s -> %d", req.method.c_str(), req.path.c_str(), res.status);
        }
    });

    Hub *const H = &hub_;
    EventLoop *const L = &hub_.loop();
    FirmwareManager *const FW = &fw_;

    /** Runs an asynchronous hub operation and waits for its Done callback. */
    auto wait = [L](std::function<void(Done)> op, Response &res, int timeout_s = 10) {
        auto p = std::make_shared<std::promise<std::pair<bool, json>>>();
        auto f = p->get_future();
        auto fired = std::make_shared<std::atomic<bool>>(false);
        L->post([op, p, fired] {
            op([p, fired](bool ok, const json &r) {
                if (!fired->exchange(true)) p->set_value({ok, r});
            });
        });
        if (f.wait_for(std::chrono::seconds(timeout_s)) != std::future_status::ready) {
            sendError(res, 504, "device did not answer in time");
            return;
        }
        auto r = f.get();
        sendJson(res, r.second, r.first ? 200 : 502);
    };

    /* ---- system ---- */
    s.Get("/api/v1/health", [](const Request &, Response &res) { sendJson(res, {{"ok", true}, {"version", DOMI_HUB_VERSION}}); });
    s.Get("/api/v1/system", [=](const Request &, Response &res) { sendJson(res, L->call([&] { return H->systemInfo(); })); });
    s.Get("/api/v1/logs", [](const Request &req, Response &res) {
        const size_t n = req.has_param("lines") ? static_cast<size_t>(std::stoul(req.get_param_value("lines"))) : 200;
        const LogLevel lvl = parseLogLevel(req.has_param("level") ? req.get_param_value("level") : "debug", LogLevel::Debug);
        sendJson(res, Logger::instance().tail(std::min<size_t>(n, 2000), lvl));
    });
    s.Put("/api/v1/logs/level", [](const Request &req, Response &res) {
        const json b = body(req);
        Logger::instance().setLevel(parseLogLevel(b.value("level", "info")));
        sendJson(res, {{"level", logLevelName(Logger::instance().level())}});
    });

    /* ---- devices ---- */
    s.Get("/api/v1/devices", [=](const Request &, Response &res) { sendJson(res, L->call([&] { return H->devicesJson(); })); });
    s.Get(R"(/api/v1/devices/(\d+))", [=](const Request &req, Response &res) {
        const uint16_t id = static_cast<uint16_t>(intParam(req, 1));
        json j = L->call([&] { return H->deviceJson(id); });
        if (j.is_null()) sendError(res, 404, "unknown device");
        else sendJson(res, j);
    });
    s.Patch(R"(/api/v1/devices/(\d+))", [=](const Request &req, Response &res) {
        const uint16_t id = static_cast<uint16_t>(intParam(req, 1));
        const json b = body(req);
        sendJson(res, L->call([&] { return H->updateDevice(id, b); }));
    });
    s.Delete(R"(/api/v1/devices/(\d+))", [=](const Request &req, Response &res) {
        const uint16_t id = static_cast<uint16_t>(intParam(req, 1));
        const bool reset = !req.has_param("reset") || req.get_param_value("reset") != "0";
        L->call([&] { H->removeDevice(id, reset); });
        sendJson(res, {{"removed", id}});
    });
    s.Post(R"(/api/v1/devices/(\d+)/outputs/(\d+))", [=](const Request &req, Response &res) {
        const uint16_t id = static_cast<uint16_t>(intParam(req, 1));
        const int port = intParam(req, 2);
        const json b = body(req);
        if (b.contains("pulse_ms")) {
            const int ms = b["pulse_ms"].get<int>();
            wait([H, id, port, ms](Done d) { H->pulseOutput(id, port, ms, "api", d); }, res);
            return;
        }
        const std::string st = b.value("state", "toggle");
        wait([H, id, port, st](Done d) { H->setOutput(id, port, st, "api", d); }, res);
    });
    s.Patch(R"(/api/v1/devices/(\d+)/outputs/(\d+))", [=](const Request &req, Response &res) {
        const uint16_t id = static_cast<uint16_t>(intParam(req, 1));
        const int port = intParam(req, 2);
        const json b = body(req);
        sendJson(res, L->call([&] { return H->updateOutput(id, port, b); }));
    });
    s.Patch(R"(/api/v1/devices/(\d+)/inputs/(\d+))", [=](const Request &req, Response &res) {
        const uint16_t id = static_cast<uint16_t>(intParam(req, 1));
        const int idx = intParam(req, 2);
        const json b = body(req);
        sendJson(res, L->call([&] { return H->updateInput(id, idx, b); }));
    });
    s.Patch(R"(/api/v1/devices/(\d+)/sensors/(\d+))", [=](const Request &req, Response &res) {
        const uint16_t id = static_cast<uint16_t>(intParam(req, 1));
        const int idx = intParam(req, 2);
        const json b = body(req);
        sendJson(res, L->call([&] { return H->updateSensor(id, idx, b); }));
    });
    s.Post(R"(/api/v1/devices/(\d+)/leds/(\d+))", [=](const Request &req, Response &res) {
        const uint16_t id = static_cast<uint16_t>(intParam(req, 1));
        const int led = intParam(req, 2);
        const std::string m = body(req).value("mode", "on");
        const int mode = m == "blink" ? 2 : (m == "on" ? 1 : 0);
        wait([H, id, led, mode](Done d) { H->setLed(id, led, mode, d); }, res);
    });
    s.Post(R"(/api/v1/devices/(\d+)/identify)", [=](const Request &req, Response &res) {
        const uint16_t id = static_cast<uint16_t>(intParam(req, 1));
        wait([H, id](Done d) { H->identify(id, d); }, res);
    });
    s.Post(R"(/api/v1/devices/(\d+)/reboot)", [=](const Request &req, Response &res) {
        const uint16_t id = static_cast<uint16_t>(intParam(req, 1));
        wait([H, id](Done d) { H->reboot(id, d); }, res);
    });
    s.Get(R"(/api/v1/devices/(\d+)/diagnostics)", [=](const Request &req, Response &res) {
        const uint16_t id = static_cast<uint16_t>(intParam(req, 1));
        wait([H, id](Done d) { H->diagnostics(id, d); }, res);
    });
    s.Get(R"(/api/v1/devices/(\d+)/errors)", [=](const Request &req, Response &res) {
        const uint16_t id = static_cast<uint16_t>(intParam(req, 1));
        wait([H, id](Done d) { H->deviceErrorLog(id, d); }, res, 20);
    });
    s.Delete(R"(/api/v1/devices/(\d+)/errors)", [=](const Request &req, Response &res) {
        const uint16_t id = static_cast<uint16_t>(intParam(req, 1));
        wait([H, id](Done d) { H->clearDeviceErrorLog(id, d); }, res);
    });
    s.Put(R"(/api/v1/devices/(\d+)/params/(\d+))", [=](const Request &req, Response &res) {
        /* raw parameter write for service technicians: {"hex": "0a1b..."} */
        const uint16_t id = static_cast<uint16_t>(intParam(req, 1));
        const int p = intParam(req, 2);
        const std::string hex = body(req).value("hex", "");
        if (hex.size() % 2 || p < 0 || p > 255) throw std::invalid_argument("hex must have an even length, param 0..255");
        Bytes v;
        for (size_t i = 0; i < hex.size(); i += 2) v.push_back(static_cast<uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
        wait([H, id, p, v](Done d) { H->setDeviceParam(id, static_cast<uint8_t>(p), v, d); }, res);
    });

    /* ---- pairing ---- */
    s.Get("/api/v1/pending", [=](const Request &, Response &res) { sendJson(res, L->call([&] { return H->pendingJson(); })); });
    s.Post(R"(/api/v1/pending/(\d+)/adopt)", [=](const Request &req, Response &res) {
        const uint32_t temp = static_cast<uint32_t>(std::stoul(req.matches[1].str()));
        const json b = body(req);
        const std::string name = b.value("name", ""), room = b.value("room", "");
        wait([H, temp, name, room](Done d) { H->adopt(temp, name, room, d); }, res, 35);
    });
    s.Delete(R"(/api/v1/pending/(\d+))", [=](const Request &req, Response &res) {
        const uint32_t temp = static_cast<uint32_t>(std::stoul(req.matches[1].str()));
        L->call([&] { H->rejectPending(temp); });
        sendJson(res, {{"rejected", temp}});
    });

    /* ---- rooms, bindings, scenes, automations (CRUD) ---- */
    s.Get("/api/v1/rooms", [=](const Request &, Response &res) { sendJson(res, L->call([&] { return H->roomsJson(); })); });
    s.Post("/api/v1/rooms", [=](const Request &req, Response &res) { const json b = body(req); sendJson(res, L->call([&] { return H->upsertRoom(b); }), 201); });
    s.Delete(R"(/api/v1/rooms/([\w-]+))", [=](const Request &req, Response &res) {
        const std::string id = req.matches[1].str();
        L->call([&] { H->deleteRoom(id); });
        sendJson(res, {{"deleted", id}});
    });

#define DOMI_CRUD(path, list, upsert, del)                                                                     \
    s.Get("/api/v1/" path, [=](const Request &, Response &res) { sendJson(res, L->call([&] { return H->list(); })); }); \
    s.Post("/api/v1/" path, [=](const Request &req, Response &res) {                                           \
        json b = body(req);                                                                                    \
        b.erase("id");                                                                                         \
        sendJson(res, L->call([&] { return H->upsert(b); }), 201);                                          \
    });                                                                                                        \
    s.Put(R"(/api/v1/)" path R"(/(\d+))", [=](const Request &req, Response &res) {                             \
        json b = body(req);                                                                                    \
        b["id"] = intParam(req, 1);                                                                            \
        sendJson(res, L->call([&] { return H->upsert(b); }));                                               \
    });                                                                                                        \
    s.Delete(R"(/api/v1/)" path R"(/(\d+))", [=](const Request &req, Response &res) {                          \
        const int id = intParam(req, 1);                                                                       \
        L->call([&] { H->del(id); });                                                                       \
        sendJson(res, {{"deleted", id}});                                                                      \
    });

    DOMI_CRUD("bindings", bindingsJson, upsertBinding, deleteBinding)
    DOMI_CRUD("scenes", scenesJson, upsertScene, deleteScene)
    DOMI_CRUD("automations", automationsJson, upsertAutomation, deleteAutomation)
#undef DOMI_CRUD

    s.Post(R"(/api/v1/scenes/(\d+)/run)", [=](const Request &req, Response &res) {
        const int id = intParam(req, 1);
        wait([H, id](Done d) { H->runScene(id, "api", d); }, res);
    });

    /* ---- faults ---- */
    s.Get("/api/v1/faults", [=](const Request &req, Response &res) {
        const bool active = req.has_param("active") && req.get_param_value("active") == "1";
        sendJson(res, L->call([&] { return H->faults().toJson(active); }));
    });
    s.Post(R"(/api/v1/faults/(\d+)/ack)", [=](const Request &req, Response &res) {
        const uint64_t id = std::stoull(req.matches[1].str());
        const bool ok = L->call([&] { H->saveSoon(); return H->faults().ack(id); });
        if (ok) sendJson(res, {{"acked", id}});
        else sendError(res, 404, "unknown fault");
    });
    s.Post("/api/v1/faults/ack_all", [=](const Request &, Response &res) {
        L->call([&] { H->faults().ackAll(); H->saveSoon(); });
        sendJson(res, {{"ok", true}});
    });

    /* ---- firmware ---- */
    s.Get("/api/v1/firmware", [=](const Request &, Response &res) { sendJson(res, L->call([&] { return FW->imagesJson(); })); });
    s.Get("/api/v1/firmware/jobs", [=](const Request &, Response &res) { sendJson(res, L->call([&] { return FW->jobsJson(); })); });
    s.Post("/api/v1/firmware", [=](const Request &req, Response &res) {
        const std::vector<uint8_t> data(req.body.begin(), req.body.end());
        sendJson(res, L->call([&] { return FW->importImage(data); }), 201);
    });
    s.Post("/api/v1/firmware/check", [=](const Request &, Response &res) {
        L->call([&] { FW->checkOnline(); });
        sendJson(res, {{"started", true}});
    });
    s.Post(R"(/api/v1/devices/(\d+)/firmware)", [=](const Request &req, Response &res) {
        const uint16_t id = static_cast<uint16_t>(intParam(req, 1));
        const std::string v = body(req).value("version", "");
        sendJson(res, L->call([&] { return FW->startUpdate(id, v); }), 202);
    });
    s.Delete(R"(/api/v1/devices/(\d+)/firmware)", [=](const Request &req, Response &res) {
        const uint16_t id = static_cast<uint16_t>(intParam(req, 1));
        L->call([&] { FW->cancel(id); });
        sendJson(res, {{"cancelled", id}});
    });

    /* ---- simple API for shortcuts / other apps: GET /api/v1/simple/<device>/<port>/<on|off|toggle> ---- */
    s.Get(R"(/api/v1/simple/(\d+)/(\d+)/(on|off|toggle|state))", [=](const Request &req, Response &res) {
        const uint16_t id = static_cast<uint16_t>(intParam(req, 1));
        const int port = intParam(req, 2);
        const std::string st = req.matches[3].str();
        if (st == "state") {
            json j = L->call([&]() -> json {
                Device *d = H->device(id);
                Output *o = d ? d->output(port) : nullptr;
                return o ? json{{"device", id}, {"port", port}, {"state", o->state}} : json();
            });
            if (j.is_null()) sendError(res, 404, "unknown device or port");
            else sendJson(res, j);
            return;
        }
        wait([H, id, port, st](Done d) { H->setOutput(id, port, st, "simple-api", d); }, res);
    });

    /* ---- live events (server-sent events) ---- */
    s.Get("/api/v1/events", [=](const Request &, Response &res) {
        auto sub = H->subscribe();
        res.set_header("X-Accel-Buffering", "no");
        res.set_chunked_content_provider(
            "text/event-stream",
            [sub](size_t, httplib::DataSink &sink) {
                std::unique_lock<std::mutex> lk(sub->mu);
                sub->cv.wait_for(lk, std::chrono::seconds(15), [&] { return sub->closed || !sub->queue.empty(); });
                if (sub->closed) return false;
                if (sub->queue.empty()) {
                    const std::string ka = ": keepalive\n\n";
                    return sink.write(ka.data(), ka.size());
                }
                while (!sub->queue.empty()) {
                    const std::string m = std::move(sub->queue.front());
                    sub->queue.pop_front();
                    if (!sink.write(m.data(), m.size())) return false;
                }
                return true;
            },
            [H, sub](bool) { H->unsubscribe(sub); });
    });
}

} // namespace domi
