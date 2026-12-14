/**
 * @file bus.hpp
 * @brief Hub side of DomiBus: links, framing, routing, reliable requests.
 *
 * - Every link (UART, TCP) gets its own parser on its I/O thread; complete
 *   frames are posted to the event loop.
 * - The bus learns which link each device address was last heard on.
 * - request(): one request in flight per device (small MCUs have a single
 *   receive buffer), per-device sequence numbers, timeout + retries with
 *   the same sequence number (devices de-duplicate), completion callback.
 * - Device-initiated tracked messages are de-duplicated by (source, seq).
 */
#pragma once

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "event_loop.hpp"
#include "json.hpp"
#include "transport.hpp"

extern "C" {
#include "domi_proto.h"
#include "domi_cmd.h"
}

namespace domi {

using Bytes = std::vector<uint8_t>;

class Bus {
public:
    using FrameHandler = std::function<void(const LinkPtr &, const domi_frame_t &)>;
    using LinkHandler = std::function<void(const LinkPtr &, bool up)>;
    /** status = domi_status_t (DOMI_ST_TIMEOUT when no reply); data = RESULT payload after status/req_cmd. */
    using Reply = std::function<void(uint8_t status, const Bytes &data)>;

    Bus(EventLoop &loop, uint16_t hub_id);
    ~Bus();

    void onFrame(FrameHandler h) { frame_handler_ = std::move(h); }
    void onLink(LinkHandler h) { link_handler_ = std::move(h); }

    void addSerial(const std::string &path, int baud);
    bool startTcp(const std::string &bind, uint16_t port, uint16_t discovery_port);
    void stop();

    /* ---- loop thread only ---- */
    void request(uint16_t dst, uint8_t tag, uint8_t cmd, Bytes data, Reply cb, int timeout_ms = 400, int retries = 2);
    void send(uint16_t dst, uint8_t tag, uint8_t cmd, const Bytes &data, const LinkPtr &via = nullptr);
    void reply(const LinkPtr &link, const domi_frame_t &req, uint8_t status, const Bytes &data = {});
    /** Returns true if (src, seq) was already seen recently (device retry). */
    bool isDuplicate(uint16_t src, uint8_t seq);
    void learnRoute(uint16_t addr, const LinkPtr &link);
    void forgetDevice(uint16_t addr);
    LinkPtr routeOf(uint16_t addr) const;
    nlohmann::json stats() const;
    uint16_t hubId() const { return hub_id_; }

private:
    struct Pending {
        uint16_t dst;
        uint8_t seq;
        uint8_t tag;
        uint8_t cmd;
        Bytes data;
        Reply cb;
        int timeout_ms;
        int retries_left;
        TimerId timer = 0;
    };
    struct LinkCtx {
        LinkPtr link;
        domi_parser_t parser;
    };

    void onBytes(const LinkPtr &link, const uint8_t *d, size_t n); /* I/O thread */
    void onLinkState(const LinkPtr &link, bool up);                /* I/O thread */
    void registerLink(const LinkPtr &link);
    void transmit(const domi_frame_t &f, const LinkPtr &via);
    void startNext(uint16_t dst);
    void sendPending(Pending &p);
    void onTimeout(uint16_t dst);
    void handleResult(const domi_frame_t &f);
    uint8_t nextSeq(uint16_t dst);

    EventLoop &loop_;
    uint16_t hub_id_;
    FrameHandler frame_handler_;
    LinkHandler link_handler_;

    mutable std::mutex links_mu_;
    std::map<Link *, std::unique_ptr<LinkCtx>> links_;
    int next_link_id_ = 1;
    std::vector<std::shared_ptr<SerialLink>> serials_;
    std::unique_ptr<TcpServer> tcp_;
    std::unique_ptr<Discovery> discovery_;

    /* loop-thread state */
    std::map<uint16_t, std::weak_ptr<Link>> routes_;
    std::map<uint16_t, uint8_t> seq_;
    std::map<uint16_t, std::unique_ptr<Pending>> inflight_;
    std::map<uint16_t, std::deque<std::unique_ptr<Pending>>> queue_;
    std::map<uint16_t, std::pair<uint8_t, uint64_t>> dedup_;
    uint64_t frames_rx_ = 0, frames_tx_ = 0, timeouts_ = 0, retries_ = 0;
    std::atomic<uint64_t> crc_errors_{0}, format_errors_{0};
};

} // namespace domi
