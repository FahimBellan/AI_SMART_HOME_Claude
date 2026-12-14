/**
 * @file domi_types.h
 * @brief Basic constants shared by every Domi product (Key, Relay, Hub, Sense).
 *
 * This header is plain C99 and is compiled for AVR (Arduino Nano/Mega),
 * ESP32, RP2040 (Pico) and Linux (Domi Hub, simulator, unit tests).
 * See docs/01_DomiBus_Protocol.md for the full protocol description.
 */
#ifndef DOMI_TYPES_H
#define DOMI_TYPES_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------ */
/* Addresses (16 bit, see docs/01_DomiBus_Protocol.md section "Addressing")  */
/* ------------------------------------------------------------------------ */
#define DOMI_ADDR_NONE          0x0000u /**< Invalid / not assigned            */
#define DOMI_ADDR_HUB_DEFAULT   0x0001u /**< Default Domi Hub address          */
#define DOMI_ADDR_HUB_LAST      0x000Fu /**< 0x0001..0x000F reserved for hubs  */
#define DOMI_ADDR_DEVICE_FIRST  0x0010u /**< First address given to devices    */
#define DOMI_ADDR_DEVICE_LAST   0xFFEFu /**< Last address given to devices     */
#define DOMI_ADDR_PAIRING       0xFFFEu /**< Source/destination while pairing  */
#define DOMI_ADDR_BROADCAST     0xFFFFu /**< Every device on the bus           */

/* ------------------------------------------------------------------------ */
/* TAG values (traffic class, assigned at pairing)                           */
/* ------------------------------------------------------------------------ */
#define DOMI_TAG_UNICAST        0x00u
#define DOMI_TAG_CONTROL        0x01u   /**< Default TAG given at pairing      */
#define DOMI_TAG_BROADCAST      0xFFu

/* ------------------------------------------------------------------------ */
/* Device types (product families)                                          */
/* ------------------------------------------------------------------------ */
typedef enum {
    DOMI_DEV_UNKNOWN      = 0x00,
    DOMI_DEV_KEY          = 0x01, /**< Product A: Domi Key  - buttons + LEDs   */
    DOMI_DEV_RELAY        = 0x02, /**< Product B: Domi Relay - relay actuator  */
    DOMI_DEV_HUB          = 0x03, /**< Product C: Domi Hub  - main unit        */
    DOMI_DEV_SENSE        = 0x04, /**< Product D: Domi Sense - sensor node     */
    DOMI_DEV_LEGACY_MEGA  = 0x10, /**< Hub-side view of a legacy Arduino Mega  */
    DOMI_DEV_HUB_LOCAL_IO = 0x11  /**< Hub-side view of the hub's own GPIOs    */
} domi_device_type_t;

/* ------------------------------------------------------------------------ */
/* Firmware version: packed 0x00MMmmpp (major, minor, patch)                 */
/* ------------------------------------------------------------------------ */
#define DOMI_VERSION(maj, min, pat) \
    ((((uint32_t)(maj) & 0xFFu) << 16) | (((uint32_t)(min) & 0xFFu) << 8) | ((uint32_t)(pat) & 0xFFu))
#define DOMI_VERSION_MAJOR(v)  ((uint8_t)(((v) >> 16) & 0xFFu))
#define DOMI_VERSION_MINOR(v)  ((uint8_t)(((v) >> 8) & 0xFFu))
#define DOMI_VERSION_PATCH(v)  ((uint8_t)((v) & 0xFFu))

/** Version of the shared core / protocol implementation in this repository. */
#define DOMI_CORE_VERSION      DOMI_VERSION(1, 0, 0)
/** DomiBus protocol version carried in every frame header. */
#define DOMI_PROTOCOL_VERSION  1u

/* ------------------------------------------------------------------------ */
/* Big-endian (network order) helpers used for every multi-byte field       */
/* ------------------------------------------------------------------------ */
static inline void domi_put_u16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline void domi_put_u24(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 16); p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)v; }
static inline void domi_put_u32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static inline void domi_put_u64(uint8_t *p, uint64_t v) { domi_put_u32(p, (uint32_t)(v >> 32)); domi_put_u32(p + 4, (uint32_t)v); }
static inline uint16_t domi_get_u16(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static inline uint32_t domi_get_u24(const uint8_t *p) { return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2]; }
static inline uint32_t domi_get_u32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static inline uint64_t domi_get_u64(const uint8_t *p) { return ((uint64_t)domi_get_u32(p) << 32) | domi_get_u32(p + 4); }

#ifdef __cplusplus
}
#endif

#endif /* DOMI_TYPES_H */
