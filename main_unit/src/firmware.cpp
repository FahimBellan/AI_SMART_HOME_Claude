/**
 * @file firmware.cpp
 * @brief Firmware store, update jobs and online update check.
 */
#include "firmware.hpp"

#include <algorithm>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <sys/stat.h>
#include <thread>

#include "httplib.h"
#include "hub.hpp"
#include "log.hpp"

extern "C" {
#include "domi_crc.h"
#include "domi_errors.h"
}

namespace domi {

static constexpr size_t kHeader = 64;

FirmwareImage parseFirmwareHeader(const std::vector<uint8_t> &b)
{
    if (b.size() < kHeader) throw std::invalid_argument("file too small for a Domi firmware image");
    if (std::memcmp(b.data(), "DOMIFW1\0", 8) != 0) throw std::invalid_argument("not a Domi firmware image (bad magic)");
    if (domi_get_u32(&b[60]) != domi_crc32(b.data(), 60)) throw std::invalid_argument("firmware header checksum mismatch");
    FirmwareImage img;
    img.device_type = b[8];
    img.hw_rev_min = b[9];
    img.version = domi_get_u32(&b[12]);
    img.size = domi_get_u32(&b[16]);
    img.crc32 = domi_get_u32(&b[20]);
    char pn[17] = {0};
    std::memcpy(pn, &b[24], 16);
    img.pn_prefix = pn;
    img.build_time = domi_get_u32(&b[40]);
    if (b.size() != kHeader + img.size) throw std::invalid_argument("firmware size does not match header");
    if (domi_crc32(&b[kHeader], img.size) != img.crc32) throw std::invalid_argument("firmware image CRC mismatch (corrupted file)");
    return img;
}

FirmwareManager::FirmwareManager(Hub &hub, std::string dir, std::string update_url)
    : hub_(hub), dir_(std::move(dir)), url_(std::move(update_url))
{
}

void FirmwareManager::start()
{
    ::mkdir(dir_.c_str(), 0750);
    scan();
    const int hours = hub_.config().update_check_hours;
    if (!url_.empty() && hours > 0) {
        hub_.loop().after(std::chrono::seconds(60), [this] { checkOnline(); });
        hub_.loop().every(std::chrono::hours(hours), [this] { checkOnline(); });
    }
}

static std::vector<uint8_t> readFile(const std::string &p)
{
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void FirmwareManager::scan()
{
    images_.clear();
    DIR *d = ::opendir(dir_.c_str());
    if (!d) return;
    while (dirent *e = ::readdir(d)) {
        const std::string n = e->d_name;
        if (n.size() < 5 || n.substr(n.size() - 4) != ".dfw") continue;
        try {
            FirmwareImage img = parseFirmwareHeader(readFile(dir_ + "/" + n));
            img.file = n;
            images_.push_back(img);
        } catch (const std::exception &ex) {
            LOGW("fw", "ignoring %s: %s", n.c_str(), ex.what());
        }
    }
    ::closedir(d);
    std::sort(images_.begin(), images_.end(), [](const FirmwareImage &a, const FirmwareImage &b) { return a.version > b.version; });
}

nlohmann::json FirmwareManager::imagesJson() const
{
    nlohmann::json a = nlohmann::json::array();
    for (const auto &i : images_) {
        a.push_back({{"file", i.file}, {"device_type", deviceTypeName(i.device_type)}, {"part_number", i.pn_prefix},
                     {"version", versionString(i.version)}, {"size", i.size}, {"build_time", i.build_time}});
    }
    return a;
}

nlohmann::json FirmwareManager::jobsJson() const
{
    nlohmann::json a = nlohmann::json::array();
    for (const auto &kv : jobs_) {
        const Job &j = kv.second;
        a.push_back({{"device", j.device}, {"version", versionString(j.image.version)}, {"state", j.state},
                     {"message", j.error}, {"progress", j.image.size ? (100.0 * j.offset / j.image.size) : 0.0},
                     {"started_ms", j.started_ms}, {"finished_ms", j.finished_ms}});
    }
    return a;
}

nlohmann::json FirmwareManager::importImage(const std::vector<uint8_t> &buf)
{
    FirmwareImage img = parseFirmwareHeader(buf);
    char name[96];
    std::snprintf(name, sizeof(name), "%s-%s.dfw", img.pn_prefix.empty() ? deviceTypeName(img.device_type) : img.pn_prefix.c_str(),
                  versionString(img.version).c_str());
    for (char *c = name; *c; c++) if (*c == '/' || *c == ' ') *c = '_';
    const std::string path = dir_ + "/" + name;
    std::ofstream f(path + ".tmp", std::ios::binary);
    f.write(reinterpret_cast<const char *>(buf.data()), static_cast<std::streamsize>(buf.size()));
    f.close();
    if (!f || std::rename((path + ".tmp").c_str(), path.c_str()) != 0) throw std::runtime_error("cannot store firmware in " + dir_);
    LOGI("fw", "stored firmware %s (%u bytes)", name, img.size);
    scan();
    return {{"file", name}, {"version", versionString(img.version)}, {"device_type", deviceTypeName(img.device_type)}};
}

const FirmwareImage *FirmwareManager::bestFor(uint16_t device) const
{
    Device *d = hub_.device(device);
    if (!d) return nullptr;
    for (const auto &i : images_) { /* sorted newest first */
        if (i.device_type != d->type || d->hw_rev < i.hw_rev_min) continue;
        if (!i.pn_prefix.empty() && d->part_number.rfind(i.pn_prefix, 0) != 0) continue;
        return &i;
    }
    return nullptr;
}

nlohmann::json FirmwareManager::startUpdate(uint16_t device, const std::string &version)
{
    Device *d = hub_.device(device);
    if (!d) throw std::invalid_argument("unknown device");
    if (d->driver != Driver::DomiBus) throw std::invalid_argument("this device is not updated over the bus");
    if (!d->online) throw std::invalid_argument("device is offline");
    auto it = jobs_.find(device);
    if (it != jobs_.end() && it->second.state != "done" && it->second.state != "failed" && it->second.state != "cancelled") {
        throw std::invalid_argument("an update is already running for this device");
    }
    const FirmwareImage *img = nullptr;
    if (version.empty()) {
        img = bestFor(device);
    } else {
        const uint32_t v = parseVersion(version);
        for (const auto &i : images_) {
            if (i.version == v && i.device_type == d->type && (i.pn_prefix.empty() || d->part_number.rfind(i.pn_prefix, 0) == 0)) img = &i;
        }
    }
    if (!img) throw std::invalid_argument("no firmware image for this device (upload one first)");
    Job j;
    j.device = device;
    j.image = *img;
    std::vector<uint8_t> all = readFile(dir_ + "/" + img->file);
    if (all.size() != kHeader + img->size) throw std::runtime_error("firmware file changed on disk");
    j.data.assign(all.begin() + kHeader, all.end());
    j.state = "starting";
    j.started_ms = unixMs();
    jobs_[device] = std::move(j);
    LOGI("fw", "updating %04X '%s' %s -> %s", device, d->name.c_str(), versionString(d->fw_version).c_str(),
         versionString(img->version).c_str());
    step(device);
    return {{"device", device}, {"version", versionString(img->version)}, {"state", "starting"}};
}

void FirmwareManager::cancel(uint16_t device)
{
    auto it = jobs_.find(device);
    if (it == jobs_.end()) return;
    hub_.request(device, DOMI_CMD_FIRMWARE_UPDATE, {DOMI_FW_ABORT}, nullptr);
    finish(it->second, "cancelled", "cancelled by user");
}

void FirmwareManager::publishProgress(const Job &j)
{
    hub_.publish("firmware_job", {{"device", j.device}, {"state", j.state}, {"message", j.error},
                                  {"progress", j.image.size ? (100.0 * j.offset / j.image.size) : 0.0}});
}

void FirmwareManager::finish(Job &j, const std::string &state, const std::string &error)
{
    j.state = state;
    j.error = error;
    j.finished_ms = unixMs();
    j.data.clear();
    j.data.shrink_to_fit();
    if (state == "failed") {
        hub_.faults().add(j.device, DOMI_ERR_HUB_FW_UPDATE, error);
    } else {
        LOGI("fw", "update of %04X %s %s", j.device, state.c_str(), error.c_str());
    }
    publishProgress(j);
}

/** One step of the state machine; every reply schedules the next step. */
void FirmwareManager::step(uint16_t device)
{
    auto it = jobs_.find(device);
    if (it == jobs_.end()) return;
    Job &j = it->second;
    auto onReply = [this, device](const char *phase) {
        return [this, device, phase](uint8_t st, const Bytes &) {
            auto jt = jobs_.find(device);
            if (jt == jobs_.end() || jt->second.state == "cancelled") return;
            Job &job = jt->second;
            if (st == DOMI_ST_NOT_SUPPORTED) {
                finish(job, "failed", "device cannot update over the bus (AVR boards): use 'domi.py fw flash' over USB");
                return;
            }
            if (st != DOMI_ST_OK) {
                if (++job.failures <= 3 && std::string(phase) == "chunk") {
                    hub_.loop().after(std::chrono::milliseconds(500), [this, device] { step(device); });
                    return;
                }
                finish(job, "failed", std::string(phase) + " failed: " + Hub::statusName(st));
                return;
            }
            job.failures = 0;
            if (std::string(phase) == "begin") {
                job.state = "transferring";
            } else if (std::string(phase) == "chunk") {
                job.offset = std::min<uint32_t>(job.image.size, job.offset + DOMI_FW_CHUNK_MAX);
                if (job.offset % (DOMI_FW_CHUNK_MAX * 32) == 0) publishProgress(job);
                if (job.offset >= job.image.size) job.state = "finishing";
            } else if (std::string(phase) == "end") {
                job.state = "rebooting";
                publishProgress(job);
                hub_.loop().after(std::chrono::seconds(120), [this, device] {
                    auto j2 = jobs_.find(device);
                    if (j2 != jobs_.end() && j2->second.state == "rebooting") {
                        finish(j2->second, "failed", "device did not come back with the new version within 2 minutes");
                    }
                });
                return;
            }
            step(device);
        };
    };

    if (j.state == "starting") {
        Bytes b(14);
        b[0] = DOMI_FW_BEGIN;
        domi_put_u32(&b[1], j.image.size);
        domi_put_u32(&b[5], j.image.crc32);
        domi_put_u32(&b[9], j.image.version);
        b[13] = j.image.device_type;
        /* erasing flash can take a while on ESP32 */
        hub_.request(device, DOMI_CMD_FIRMWARE_UPDATE, b, onReply("begin"), 5000, 1);
    } else if (j.state == "transferring") {
        const uint32_t n = std::min<uint32_t>(DOMI_FW_CHUNK_MAX, j.image.size - j.offset);
        Bytes b(5 + n);
        b[0] = DOMI_FW_CHUNK;
        domi_put_u32(&b[1], j.offset);
        std::memcpy(&b[5], &j.data[j.offset], n);
        hub_.request(device, DOMI_CMD_FIRMWARE_UPDATE, b, onReply("chunk"), 1000, 3);
    } else if (j.state == "finishing") {
        hub_.request(device, DOMI_CMD_FIRMWARE_UPDATE, {DOMI_FW_END}, onReply("end"), 5000, 1);
    }
}

void FirmwareManager::onDeviceVersion(uint16_t device, uint32_t version)
{
    auto it = jobs_.find(device);
    if (it == jobs_.end() || it->second.state != "rebooting") return;
    if (version == it->second.image.version) finish(it->second, "done", "now running " + versionString(version));
    else finish(it->second, "failed", "device rebooted with version " + versionString(version) + " (update rejected by bootloader?)");
}

/* ------------------------------------------------------------------------ */
/* Online check: manifest {"images":[{"url": "...", "version": "1.2.0"}]}    */
/* ------------------------------------------------------------------------ */
static bool httpGet(const std::string &url, std::string &body, std::string &err)
{
    const auto p = url.find("://");
    if (p == std::string::npos) {
        err = "invalid url";
        return false;
    }
    const auto slash = url.find('/', p + 3);
    const std::string base = url.substr(0, slash);
    const std::string path = slash == std::string::npos ? "/" : url.substr(slash);
#ifndef CPPHTTPLIB_OPENSSL_SUPPORT
    if (url.rfind("https", 0) == 0) {
        err = "hub built without TLS support";
        return false;
    }
#endif
    httplib::Client cli(base);
    cli.set_connection_timeout(10);
    cli.set_read_timeout(60);
    cli.set_follow_location(true);
    auto res = cli.Get(path);
    if (!res) {
        err = httplib::to_string(res.error());
        return false;
    }
    if (res->status != 200) {
        err = "HTTP " + std::to_string(res->status);
        return false;
    }
    body = res->body;
    return true;
}

void FirmwareManager::checkOnline()
{
    if (url_.empty()) return;
    if (checking_.exchange(true)) return; /* one check at a time */
    if (check_thread_.joinable()) check_thread_.join();
    const std::string url = url_;
    check_thread_ = std::thread([this, url] {
        struct ClearFlag { std::atomic<bool> &f; ~ClearFlag() { f = false; } } clear_flag{checking_};
        std::string body, err;
        if (!httpGet(url, body, err)) {
            LOGW("fw", "update check failed: %s", err.c_str());
            return;
        }
        std::vector<std::vector<uint8_t>> downloads;
        try {
            const auto m = nlohmann::json::parse(body);
            for (const auto &e : m.at("images")) {
                std::string img;
                if (!httpGet(e.at("url").get<std::string>(), img, err)) {
                    LOGW("fw", "download failed: %s", err.c_str());
                    continue;
                }
                downloads.emplace_back(img.begin(), img.end());
            }
        } catch (const std::exception &ex) {
            LOGW("fw", "bad update manifest: %s", ex.what());
            return;
        }
        hub_.loop().post([this, downloads] {
            int added = 0;
            for (const auto &d : downloads) {
                try {
                    const FirmwareImage img = parseFirmwareHeader(d);
                    bool have = false;
                    for (const auto &i : images_) have |= i.device_type == img.device_type && i.pn_prefix == img.pn_prefix && i.version >= img.version;
                    if (!have) {
                        importImage(d);
                        added++;
                    }
                } catch (const std::exception &ex) {
                    LOGW("fw", "rejected downloaded image: %s", ex.what());
                }
            }
            last_check_ = isoNow();
            if (added) hub_.publish("firmware_available", {{"new_images", added}});
            LOGI("fw", "update check done, %d new image(s)", added);
        });
    });
}

FirmwareManager::~FirmwareManager()
{
    if (check_thread_.joinable()) check_thread_.join();
}

} // namespace domi
