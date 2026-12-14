/**
 * @file domi_errors.h
 * @brief Error codes shared by devices and the hub.
 *
 * Codes 0x01..0x13 are the codes of the original design document.
 * 0x20..0x3F are device extensions, 0x80..0xFF are reserved for the hub.
 * Severity drives fault reporting on the hub (docs/10_Logging_and_Faults.md).
 */
#ifndef DOMI_ERRORS_H
#define DOMI_ERRORS_H

#include "domi_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DOMI_ERR_NONE                        = 0x00,
    DOMI_ERR_COMM_TIMEOUT                = 0x01,
    DOMI_ERR_COMM_CRC_MISMATCH           = 0x02,
    DOMI_ERR_COMM_INVALID_FORMAT         = 0x03,
    DOMI_ERR_PAIRING_FAILED              = 0x04,
    DOMI_ERR_MAIN_UNIT_NOT_RESPONDING    = 0x05,
    DOMI_ERR_FLASH_WRITE_FAILURE         = 0x06,
    DOMI_ERR_FLASH_READ_FAILURE          = 0x07,
    DOMI_ERR_GPIO_FAILURE                = 0x08,
    DOMI_ERR_POWER_PORT_UNAVAILABLE      = 0x09,
    DOMI_ERR_INVALID_COMMAND_ID          = 0x0A,
    DOMI_ERR_INVALID_PARAM               = 0x0B,
    DOMI_ERR_HEARTBEAT_LOST              = 0x0C,
    DOMI_ERR_RELAY_FAILURE               = 0x0D,
    DOMI_ERR_TEMPERATURE_THRESHOLD       = 0x0E,
    DOMI_ERR_FIRMWARE_UPDATE_FAILED      = 0x0F,
    DOMI_ERR_OPERATIONAL_MODE_INVALID    = 0x10,
    DOMI_ERR_TAG_MISMATCH                = 0x11,
    DOMI_ERR_BUFFER_OVERFLOW             = 0x12,
    DOMI_ERR_MEMORY_ALLOCATION_FAILURE   = 0x13,
    /* device extensions */
    DOMI_ERR_WATCHDOG_RESET              = 0x20,
    DOMI_ERR_BROWNOUT_RESET              = 0x21,
    DOMI_ERR_NVM_CORRUPTED               = 0x22,
    DOMI_ERR_SENSOR_FAILURE              = 0x23,
    DOMI_ERR_FORWARD_FAILED              = 0x24,
    DOMI_ERR_INTERLOCK_BLOCKED           = 0x25,
    DOMI_ERR_WIFI_LOST                   = 0x26,
    /* hub-side codes */
    DOMI_ERR_HUB_DEVICE_OFFLINE          = 0x80,
    DOMI_ERR_HUB_COMMAND_FAILED          = 0x81,
    DOMI_ERR_HUB_BUS_ERROR               = 0x82,
    DOMI_ERR_HUB_LEGACY_NO_REPLY         = 0x83,
    DOMI_ERR_HUB_STORAGE                 = 0x84,
    DOMI_ERR_HUB_FW_UPDATE               = 0x85,
    DOMI_ERR_HUB_AUTOMATION              = 0x86,
    DOMI_ERR_HUB_INTERNAL                = 0x87
} domi_error_t;

typedef enum {
    DOMI_SEV_INFO = 0,
    DOMI_SEV_LOW,
    DOMI_SEV_MEDIUM,
    DOMI_SEV_HIGH,
    DOMI_SEV_CRITICAL
} domi_severity_t;

/** Severity of an error code (table lookup, cheap enough for AVR). */
domi_severity_t domi_error_severity(uint8_t code);

#if defined(DOMI_WITH_STRINGS)
/** Human readable name, e.g. "ERROR_COMM_TIMEOUT". Host builds only. */
const char *domi_error_name(uint8_t code);
const char *domi_severity_name(domi_severity_t s);
#endif

#ifdef __cplusplus
}
#endif

#endif /* DOMI_ERRORS_H */
