/**
 * @file domi_crc.h
 * @brief CRC algorithms used by DomiBus and by firmware images.
 *
 *  - CRC-16/CCITT-FALSE : poly 0x1021, init 0xFFFF, no reflection, xorout 0   -> L2 header checksum
 *  - CRC-24/OPENPGP     : poly 0x864CFB, init 0xB704CE, no reflection, xorout 0 -> L3 payload checksum
 *  - CRC-32/ISO-HDLC    : poly 0x04C11DB7 reflected, init/xorout 0xFFFFFFFF -> NVM blocks, firmware images
 *
 * Bitwise implementations are used on purpose: they need no lookup tables,
 * which keeps flash usage small on the ATmega328P (Arduino Nano).
 */
#ifndef DOMI_CRC_H
#define DOMI_CRC_H

#include "domi_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DOMI_CRC16_INIT 0xFFFFu
#define DOMI_CRC24_INIT 0xB704CEul
#define DOMI_CRC32_INIT 0xFFFFFFFFul

uint16_t domi_crc16_update(uint16_t crc, const uint8_t *data, size_t len);
uint32_t domi_crc24_update(uint32_t crc, const uint8_t *data, size_t len);
/** Incremental CRC-32. Start with DOMI_CRC32_INIT, finish with domi_crc32_final(). */
uint32_t domi_crc32_update(uint32_t crc, const uint8_t *data, size_t len);
static inline uint32_t domi_crc32_final(uint32_t crc) { return crc ^ 0xFFFFFFFFul; }

static inline uint16_t domi_crc16(const uint8_t *d, size_t n) { return domi_crc16_update(DOMI_CRC16_INIT, d, n); }
static inline uint32_t domi_crc24(const uint8_t *d, size_t n) { return domi_crc24_update(DOMI_CRC24_INIT, d, n); }
static inline uint32_t domi_crc32(const uint8_t *d, size_t n) { return domi_crc32_final(domi_crc32_update(DOMI_CRC32_INIT, d, n)); }

#ifdef __cplusplus
}
#endif

#endif /* DOMI_CRC_H */
