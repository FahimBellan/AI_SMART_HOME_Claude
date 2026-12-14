/**
 * @file bus.cpp
 * @brief Hub side of DomiBus. See bus.hpp.
 */
#include "bus.hpp"
#include "log.hpp"

namespace domi {

Bus::Bus(EventLoop &loop, uint16_t hub_id) : loop_(loop), hub_id_(hub_id) {}

Bus::~Bus() { stop(); }

void Bus::stop()
{
    if (discovery_) discovery_->stop();
    if (tcp_) tcp_->stop();
    for (auto &s : serials_) s->stop();
    std::vector<LinkPtr> all;
    {
        std::lock_guard<std::mutex> lk(links_mu_);
        for (auto &kv : links_) all.push_back(kv.second->link);
    }
    for (auto &l : all) l->stop();
}

void Bus::registerLink(const LinkPtr &link)
{
    std::lock_guard<std::mutex> lk(links_mu_);
    auto ctx = std::make_unique<LinkCtx>();
    ctx->link = link;
    domi_parser_init(&ctx->parser);
    link->setId(next_link_id_++);
    links_[link.get()] = std::move(ctx);
}

void Bus::addSerial(const std::string &path, int baud)
{
    auto rx = [this](const LinkPtr &l, const uint8_t *d, size_t n) { onBytes(l, d, n); };
    auto st = [this](const LinkPtr &l, bool up) { onLinkState(l, up); };
    auto link = std::make_shared<SerialLink>(path, baud, rx, st);
    registerLink(link);
    serials_.push_back(link);
    link->start();
}

bool Bus::startTcp(const std::string &bind, uint16_t port, uint16_t discovery_port)
{
    auto rx = [this](const LinkPtr &l, const uint8_t *d, size_t n) { onBytes(l, d, n); };
    auto st = [this](const LinkPtr &l, bool up) { onLinkState(l, up); };
    auto nl = [this](const std::shared_ptr<TcpLink> &l) { registerLink(l); };
    tcp_ = std::make_unique<TcpServer>(bind, port, rx, st, nl);
    if (!tcp_->start()) return false;
    if (discovery_port) {
        discovery_ = std::make_unique<Discovery>(discovery_port, tcp_->port(), hub_id_);
        discovery_->start();
    }
    return true;
}

void Bus::onLinkState(const LinkPtr &link, bool up)
{
    if (!up) {
        std::lock_guard<std::mutex> lk(links_mu_);
        auto it = links_.find(link.get());
        if (it != links_.end()) {
            domi_parser_init(&it->second->parser);
            /* TCP links are not reused: drop them. Serial links reconnect. */
            if (dynamic_cast<TcpLink *>(link.get())) links_.erase(it);
        }
    }
    LinkPtr l = link;
    loop_.post([this, l, up] {
        if (link_handler_) link_handler_(l, up);
    });
}

void Bus::onBytes(const LinkPtr &link, const uint8_t *d, size_t n)
{
    std::vector<domi_frame_t> frames;
    {
        std::lock_guard<std::mutex> lk(links_mu_);
        auto it = links_.find(link.get());
        if (it == links_.end()) return;
        domi_parser_t &p = it->second->parser;
        const uint32_t now = static_cast<uint32_t>(EventLoop::nowMs());
        domi_parser_check_timeout(&p, now);
        for (size_t i = 0; i < n; i++) {
            switch (domi_parser_feed(&p, d[i], now)) {
            case DOMI_PARSE_FRAME: frames.push_back(p.frame); break;
            case DOMI_PARSE_ERR_HDR_CRC:
            case DOMI_PARSE_ERR_L3_CRC: crc_errors_++; break;
            case DOMI_PARSE_ERR_FORMAT:
            case DOMI_PARSE_ERR_OVERFLOW:
            case DOMI_PARSE_ERR_TIMEOUT: format_errors_++; break;
            default: break;
            }
        }
    }
    for (auto &f : frames) {
        LinkPtr l = link;
        loop_.post([this, l, f] {
            frames_rx_++;
            if (f.dst != hub_id_ && f.dst != DOMI_ADDR_BROADCAST) return; /* not for the hub */
            learnRoute(f.src, l);
            if (f.cmd == DOMI_CMD_RESULT && (f.ctl & DOMI_CTL_REPLY)) handleResult(f);
            if (frame_handler_) frame_handler_(l, f);
        });
    }
}

void Bus::learnRoute(uint16_t addr, const LinkPtr &link)
{
    if (addr == DOMI_ADDR_PAIRING || addr == DOMI_ADDR_BROADCAST || addr == DOMI_ADDR_NONE) return;
    routes_[addr] = link;
}

LinkPtr Bus::routeOf(uint16_t addr) const
{
    auto it = routes_.find(addr);
    return it == routes_.end() ? nullptr : it->second.lock();
}

void Bus::forgetDevice(uint16_t addr)
{
    routes_.erase(addr);
    dedup_.erase(addr);
}

void Bus::transmit(const domi_frame_t &f, const LinkPtr &via)
{
    uint8_t buf[DOMI_MAX_FRAME];
    const size_t n = domi_frame_encode(&f, buf, sizeof(buf));
    if (!n) {
        LOGE("bus", "frame for %04X too large (%u bytes)", f.dst, f.len);
        return;
    }
    frames_tx_++;
    /* explicit link (e.g. ACK_PAIR goes back where the PAIRING came from) > learned route > flood */
    LinkPtr target = via;
    if (!target && f.dst != DOMI_ADDR_BROADCAST && f.dst != DOMI_ADDR_PAIRING) target = routeOf(f.dst);
    if (target) {
        if (!target->write(buf, n)) LOGW("bus", "write to %s failed", target->name().c_str());
        return;
    }
    /* unknown route / broadcast: flood every link */
    std::vector<LinkPtr> all;
    {
        std::lock_guard<std::mutex> lk(links_mu_);
        for (auto &kv : links_) all.push_back(kv.second->link);
    }
    for (auto &l : all) {
        if (l->isUp()) l->write(buf, n);
    }
}

uint8_t Bus::nextSeq(uint16_t dst)
{
    uint8_t &s = seq_[dst];
    s = static_cast<uint8_t>(s == 255 ? 1 : s + 1);
    return s;
}

void Bus::send(uint16_t dst, uint8_t tag, uint8_t cmd, const Bytes &data, const LinkPtr &via)
{
    domi_frame_t f;
    domi_frame_init(&f, hub_id_, dst, tag, 0, 0, cmd);
    domi_frame_append(&f, data.data(), static_cast<uint16_t>(data.size()));
    transmit(f, via);
}

void Bus::reply(const LinkPtr &link, const domi_frame_t &req, uint8_t status, const Bytes &data)
{
    domi_frame_t f;
    domi_frame_init(&f, hub_id_, req.src, req.tag, req.seq, DOMI_CTL_REPLY, DOMI_CMD_RESULT);
    domi_frame_append_u8(&f, status);
    domi_frame_append_u8(&f, req.cmd);
    domi_frame_append(&f, data.data(), static_cast<uint16_t>(data.size()));
    transmit(f, link);
}

bool Bus::isDuplicate(uint16_t src, uint8_t seq)
{
    if (seq == 0) return false;
    const uint64_t now = EventLoop::nowMs();
    auto it = dedup_.find(src);
    if (it != dedup_.end() && it->second.first == seq && now - it->second.second < 2000) return true;
    dedup_[src] = {seq, now};
    return false;
}

void Bus::request(uint16_t dst, uint8_t tag, uint8_t cmd, Bytes data, Reply cb, int timeout_ms, int retries)
{
    if (data.size() > DOMI_MAX_DATA) {
        if (cb) cb(DOMI_ST_INVALID_PARAM, {});
        return;
    }
    auto p = std::make_unique<Pending>();
    p->dst = dst;
    p->tag = tag;
    p->cmd = cmd;
    p->data = std::move(data);
    p->cb = std::move(cb);
    p->timeout_ms = timeout_ms;
    p->retries_left = retries;
    auto &q = queue_[dst];
    if (q.size() >= 64) {
        LOGW("bus", "request queue for %04X full, dropping", dst);
        if (p->cb) p->cb(DOMI_ST_BUSY, {});
        return;
    }
    q.push_back(std::move(p));
    if (!inflight_.count(dst)) startNext(dst);
}

void Bus::startNext(uint16_t dst)
{
    auto qit = queue_.find(dst);
    if (qit == queue_.end() || qit->second.empty()) return;
    auto p = std::move(qit->second.front());
    qit->second.pop_front();
    p->seq = nextSeq(dst);
    Pending &ref = *p;
    inflight_[dst] = std::move(p);
    sendPending(ref);
}

void Bus::sendPending(Pending &p)
{
    domi_frame_t f;
    domi_frame_init(&f, hub_id_, p.dst, p.tag, p.seq, DOMI_CTL_ACK_REQ, p.cmd);
    domi_frame_append(&f, p.data.data(), static_cast<uint16_t>(p.data.size()));
    transmit(f, nullptr);
    const uint16_t dst = p.dst;
    p.timer = loop_.after(std::chrono::milliseconds(p.timeout_ms), [this, dst] { onTimeout(dst); });
}

void Bus::onTimeout(uint16_t dst)
{
    auto it = inflight_.find(dst);
    if (it == inflight_.end()) return;
    Pending &p = *it->second;
    if (p.retries_left-- > 0) {
        retries_++;
        sendPending(p); /* same seq: the device answers without executing twice */
        return;
    }
    timeouts_++;
    auto done = std::move(it->second);
    inflight_.erase(it);
    LOGD("bus", "request cmd 0x%02X to %04X timed out", done->cmd, dst);
    if (done->cb) done->cb(DOMI_ST_TIMEOUT, {});
    startNext(dst);
}

void Bus::handleResult(const domi_frame_t &f)
{
    auto it = inflight_.find(f.src);
    if (it == inflight_.end() || it->second->seq != f.seq || f.len < 2) return;
    auto done = std::move(it->second);
    inflight_.erase(it);
    loop_.cancel(done->timer);
    Bytes data(f.data + 2, f.data + f.len);
    if (done->cb) done->cb(f.data[0], data);
    startNext(f.src);
}

nlohmann::json Bus::stats() const
{
    nlohmann::json links = nlohmann::json::array();
    {
        std::lock_guard<std::mutex> lk(links_mu_);
        for (auto &kv : links_) {
            const auto &l = kv.second->link;
            links.push_back({{"id", l->id()}, {"name", l->name()}, {"up", l->isUp()}, {"rx_bytes", l->rxBytes()},
                             {"tx_bytes", l->txBytes()}});
        }
    }
    return {{"frames_rx", frames_rx_}, {"frames_tx", frames_tx_}, {"timeouts", timeouts_}, {"retries", retries_},
            {"crc_errors", crc_errors_.load()}, {"format_errors", format_errors_.load()}, {"links", links},
            {"tcp_port", tcp_ ? tcp_->port() : 0}};
}

} // namespace domi
