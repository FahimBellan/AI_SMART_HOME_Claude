/**
 * @file domi_cmd.h
 * @brief DomiBus command identifiers, status codes and payload definitions.
 *
 * Command IDs 0x01..0x12 keep the numbers of the original
 * "Actuator Architecture" document. 0x13 and up are extensions.
 * Full payload documentation: docs/01_DomiBus_Protocol.md
 */
#ifndef DOMI_CMD_H
#define DOMI_CMD_H

#include "domi_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DOMI_CMD_RESULT            = 0x01, /**< status(u8) req_cmd(u8) data...                 */
    DOMI_CMD_ERROR_EVENT       = 0x02, /**< code(u8) timestamp(u64)                        */
    DOMI_CMD_PAIRING           = 0x03, /**< temp_id(u32) + domi_dev_info_t                 */
    DOMI_CMD_WAKE_UP           = 0x04, /**< last_error(u8) + domi_dev_info_t               */
    DOMI_CMD_READY             = 0x05, /**< (none)                                         */
    DOMI_CMD_HEARTBEAT         = 0x06, /**< uptime_s(u32) state(u8) err_count(u8)          */
    DOMI_CMD_SET_PARAM         = 0x07, /**< param_id(u8) value...                          */
    DOMI_CMD_GET_PARAM         = 0x08, /**< param_id(u8) -> value                          */
    DOMI_CMD_SET_IO            = 0x09, /**< port(u8) state(u8: 0 off,1 on,2 toggle)        */
    DOMI_CMD_GET_IO            = 0x0A, /**< port(u8) -> state(u8)                          */
    DOMI_CMD_SET_ALL_IO        = 0x0B, /**< mask(u64) state(u8)                            */
    DOMI_CMD_GET_ALL_IO        = 0x0C, /**< mask(u64) -> states(u64)                       */
    DOMI_CMD_ACK_PAIR          = 0x0D, /**< temp_id(u32) hub_id(u16) dev_id(u16) tag(u8)  */
    /* 0x0E reserved (gap kept from the original document) */
    DOMI_CMD_RESET             = 0x0F, /**< factory reset                                  */
    DOMI_CMD_DIAGNOSTICS       = 0x10, /**< -> domi_diag_t                                 */
    DOMI_CMD_PING              = 0x11, /**< echo data back                                 */
    DOMI_CMD_FIRMWARE_UPDATE   = 0x12, /**< sub(u8) ... see domi_fw_sub_t                  */
    /* ---- extensions ---- */
    DOMI_CMD_GET_INFO          = 0x13, /**< -> domi_dev_info_t                             */
    DOMI_CMD_INPUT_EVENT       = 0x14, /**< input(u8) event(u8) count(u8)                  */
    DOMI_CMD_SENSOR_REPORT     = 0x15, /**< n x {idx(u8) kind(u8) scale(i8) value(i32)}    */
    DOMI_CMD_IO_CHANGED        = 0x16, /**< states(u64) changed_mask(u64) source(u8)       */
    DOMI_CMD_SET_LED           = 0x17, /**< led(u8) mode(u8: 0 off,1 on,2 blink)           */
    DOMI_CMD_GET_ERROR_LOG     = 0x18, /**< start(u8) -> total(u8) n x {code u8, ts u64}   */
    DOMI_CMD_CLEAR_ERROR_LOG   = 0x19,
    DOMI_CMD_SET_FALLBACK      = 0x1A, /**< slot(u8) src(u16) input(u8) event(u8) port(u8) action(u8) */
    DOMI_CMD_REBOOT            = 0x1B,
    DOMI_CMD_PULSE_IO          = 0x1C, /**< port(u8) duration_ms(u32)                      */
    DOMI_CMD_TIME_SYNC         = 0x1D, /**< unix_ms(u64)                                   */
    DOMI_CMD__COUNT
} domi_cmd_t;

/** RESULT status codes */
typedef enum {
    DOMI_ST_OK               = 0x00,
    DOMI_ST_ERROR            = 0x01,
    DOMI_ST_INVALID_PARAM    = 0x02,
    DOMI_ST_UNKNOWN_CMD      = 0x03,
    DOMI_ST_PORT_UNAVAILABLE = 0x04,
    DOMI_ST_BUSY             = 0x05,
    DOMI_ST_NOT_SUPPORTED    = 0x06,
    DOMI_ST_DENIED           = 0x07, /**< e.g. maintenance mode, not paired          */
    DOMI_ST_FLASH_ERROR      = 0x08,
    DOMI_ST_CRC_ERROR        = 0x09,
    DOMI_ST_PENDING          = 0x0A, /**< pairing request seen, waiting for user     */
    DOMI_ST_TIMEOUT          = 0x80  /**< local only: never sent on the wire          */
} domi_status_t;

/** SET_IO / SET_ALL_IO states */
#define DOMI_IO_OFF    0u
#define DOMI_IO_ON     1u
#define DOMI_IO_TOGGLE 2u

/** INPUT_EVENT event types */
typedef enum {
    DOMI_EV_PRESS      = 1,
    DOMI_EV_RELEASE    = 2,
    DOMI_EV_CLICK      = 3, /**< short press + release                      */
    DOMI_EV_LONG_PRESS = 4, /**< held for long_press_ms                      */
    DOMI_EV_DOUBLE     = 5  /**< reserved: not generated (would delay every click) */
} domi_input_event_t;

/** SENSOR_REPORT kinds */
typedef enum {
    DOMI_SENSOR_GENERIC     = 0,
    DOMI_SENSOR_LIGHT       = 1, /**< lux or raw 0..1023                    */
    DOMI_SENSOR_MOTION      = 2, /**< 0 / 1 (PIR)                           */
    DOMI_SENSOR_TEMPERATURE = 3, /**< degrees C x 10^scale                  */
    DOMI_SENSOR_HUMIDITY    = 4, /**< %RH x 10^scale                        */
    DOMI_SENSOR_CONTACT     = 5, /**< door/window 0 closed 1 open           */
    DOMI_SENSOR_ANALOG      = 6, /**< raw ADC                               */
    DOMI_SENSOR_POWER       = 7  /**< watts                                 */
} domi_sensor_kind_t;

/** IO_CHANGED source */
#define DOMI_IO_SRC_COMMAND  0u
#define DOMI_IO_SRC_FALLBACK 1u
#define DOMI_IO_SRC_TIMER    2u
#define DOMI_IO_SRC_LOCAL    3u
#define DOMI_IO_SRC_BOOT     4u

/** FIRMWARE_UPDATE sub-commands */
typedef enum {
    DOMI_FW_BEGIN = 0x00, /**< size(u32) crc32(u32) version(u32) device_type(u8)      */
    DOMI_FW_CHUNK = 0x01, /**< offset(u32) bytes...                                   */
    DOMI_FW_END   = 0x02, /**< (none) -> device verifies CRC, replies, then reboots     */
    DOMI_FW_ABORT = 0x03
} domi_fw_sub_t;

#define DOMI_FW_CHUNK_MAX 128u /**< data bytes per FW chunk                       */

/** Fallback binding actions */
#define DOMI_FB_TOGGLE 0u
#define DOMI_FB_ON     1u
#define DOMI_FB_OFF    2u

/**
 * Device information block (sent in PAIRING, WAKE_UP and GET_INFO), 38 bytes:
 * | type u8 | hw_rev u8 | fw_version u32 | serial u32 | outputs u8 | inputs u8 |
 * | leds u8 | sensors u8 | part_number char[16] | core_version u32 | uptime_s u32 |
 */
#define DOMI_INFO_SIZE 38u
#define DOMI_PN_LEN    16u
#define DOMI_NAME_LEN  20u

#ifdef __cplusplus
}
#endif

#endif /* DOMI_CMD_H */
