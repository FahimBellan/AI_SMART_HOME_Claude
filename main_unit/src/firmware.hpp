/**
 * @file firmware.hpp
 * @brief Firmware image store and over-the-bus update jobs (docs/07_Firmware_Update.md).
 *
 * Image file format ".dfw" = 64-byte header + raw application binary:
 * | off | size | field                                         |
 * |-----|------|-----------------------------------------------|
 * | 0   | 8    | magic "DOMIFW1\0"                             |
 * | 8   | 1    | device type (domi_device_type_t)              |
 * | 9   | 1    | minimum hardware revision                     |
 * | 10  | 2    | reserved                                      |
 * | 12  | 4    | version (0x00MMmmpp, big-endian)              |
 * | 16  | 4    | image size                                    |
 * | 20  | 4    | CRC-32 of the image                           |
 * | 24  | 16   | part-number prefix the image is built for     |
 * | 40  | 4    | build time (unix seconds)                     |
 * | 44  | 16   | reserved                                      |
 * | 60  | 4    | CRC-32 of bytes 0..59                         |
 * tools/domi.py fw package creates these files.
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <thread>
#include <map>
#include <string>
#include <vector>

#include "json.hpp"

namespace domi {

class Hub;

struct FirmwareImage {
    std::string file;
    uint8_t device_type = 0;
    uint8_t hw_rev_min = 0;
    uint32_t version = 0;
    uint32_t size = 0;
    uint32_t crc32 = 0;
    std::string pn_prefix;
    uint32_t build_time = 0;
};

/** Parses and validates a .dfw buffer. Throws std::invalid_argument. */
FirmwareImage parseFirmwareHeader(const std::vector<uint8_t> &buf);

class FirmwareManager {
public:
    FirmwareManager(Hub &hub, std::string dir, std::string update_url);
    ~FirmwareManager();
    FirmwareManager(const FirmwareManager &) = delete;
    FirmwareManager &operator=(const FirmwareManager &) = delete;

    void start();
    nlohmann::json imagesJson() const;
    nlohmann::json jobsJson() const;

    /** Stores an uploaded image. Throws std::invalid_argument. Loop thread. */
    nlohmann::json importImage(const std::vector<uint8_t> &buf);
    /** Starts an update job; empty version = newest matching image. Throws std::invalid_argument. */
    nlohmann::json startUpdate(uint16_t device, const std::string &version);
    void cancel(uint16_t device);
    /** Called by the hub when a device reports its firmware version after a reboot. */
    void onDeviceVersion(uint16_t device, uint32_t version);
    /** Downloads the manifest and new images in the background. */
    void checkOnline();
    /** Newest image that fits this device, nullptr if none. */
    const FirmwareImage *bestFor(uint16_t device) const;

private:
    struct Job {
        uint16_t device = 0;
        FirmwareImage image;
        std::vector<uint8_t> data;
        std::string state;   /**< starting, transferring, finishing, rebooting, done, failed, cancelled */
        std::string error;   /**< result message: failure reason, or "now running x.y.z" */
        uint32_t offset = 0;
        int64_t started_ms = 0;
        int64_t finished_ms = 0;
        int failures = 0;
    };
    void scan();
    void step(uint16_t device);
    void finish(Job &j, const std::string &state, const std::string &error);
    void publishProgress(const Job &j);

    Hub &hub_;
    std::string dir_;
    std::string url_;
    std::vector<FirmwareImage> images_;
    std::map<uint16_t, Job> jobs_;
    std::string last_check_;
    std::thread check_thread_;            /**< online check (joined on destruction) */
    std::atomic<bool> checking_{false};
};

} // namespace domi
