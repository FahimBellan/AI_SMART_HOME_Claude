/**
 * @file domi_hal.h
 * @brief Hardware abstraction used by the device core (domi_node).
 *
 * Every platform (Arduino AVR, ESP32, RP2040, the Linux simulator and the
 * unit tests) provides one constant domi_hal_t. Optional callbacks may be
 * NULL. The core never touches hardware directly, which is what allows the
 * exact same firmware logic to be unit-tested on a PC.
 *
 * "Links" are byte streams. Link 0 is always the uplink towards the hub
 * (UART, RS-485 or a TCP socket over Wi-Fi). Links 1..n are downlinks to
 * which other Domi devices are connected (for example a Domi Relay on an
 * Arduino Mega with Domi Keys on Serial1..Serial3). See docs/02_Device_Core.md.
 */
#ifndef DOMI_HAL_H
#define DOMI_HAL_H

#include "domi_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** One sensor sample: value x 10^scale in the unit of @ref domi_sensor_kind_t. */
typedef struct {
    uint8_t kind;
    int8_t  scale;
    int32_t value;
} domi_sensor_sample_t;

/** Notifications from the core to the product sketch (status LED, display...). */
typedef enum {
    DOMI_NOTIFY_STATE   = 1, /**< arg = new domi_node_state_t                   */
    DOMI_NOTIFY_PAIRED  = 2, /**< arg = new device id                           */
    DOMI_NOTIFY_UNPAIRED= 3,
    DOMI_NOTIFY_ERROR   = 4, /**< arg = error code                              */
    DOMI_NOTIFY_IDENTIFY= 5  /**< PING with "identify" payload: blink something */
} domi_notify_t;

typedef struct domi_hal {
    /* ---- mandatory ---- */
    uint32_t (*millis)(void *ctx);
    void     (*link_write)(void *ctx, uint8_t link, const uint8_t *data, uint16_t len);
    int      (*link_read)(void *ctx, uint8_t link);              /**< -1 = no byte   */
    bool     (*nvm_read)(void *ctx, uint16_t addr, void *data, uint16_t len);
    bool     (*nvm_write)(void *ctx, uint16_t addr, const void *data, uint16_t len);
    uint32_t (*random32)(void *ctx);
    void     (*reboot)(void *ctx);
    /* ---- optional (may be NULL) ---- */
    void     (*nvm_commit)(void *ctx);                           /**< flash-emulated EEPROM */
    void     (*output_write)(void *ctx, uint8_t port, bool on);
    bool     (*input_read)(void *ctx, uint8_t idx);              /**< true = pressed  */
    void     (*led_write)(void *ctx, uint8_t idx, bool on);
    bool     (*sensor_read)(void *ctx, uint8_t idx, domi_sensor_sample_t *out);
    void     (*watchdog_kick)(void *ctx);
    uint8_t  (*reset_reason)(void *ctx);                         /**< domi_error_t or 0 */
    int16_t  (*temperature_dC)(void *ctx);                       /**< INT16_MIN unknown */
    uint16_t (*free_ram)(void *ctx);
    uint8_t  (*fw_begin)(void *ctx, uint32_t size, uint32_t version);   /**< domi_status_t */
    uint8_t  (*fw_write)(void *ctx, uint32_t offset, const uint8_t *data, uint16_t len);
    uint8_t  (*fw_finish)(void *ctx, uint32_t crc32);            /**< verify + arm new image */
    void     (*fw_abort)(void *ctx);
    void     (*notify)(void *ctx, uint8_t what, uint32_t arg);
} domi_hal_t;

#ifdef __cplusplus
}
#endif

#endif /* DOMI_HAL_H */
