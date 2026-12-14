/**
 * @file domi_crc.c
 * @brief Table-less CRC implementations. See domi_crc.h for parameters.
 */
#include "domi_crc.h"

uint16_t domi_crc16_update(uint16_t crc, const uint8_t *data, size_t len)
{
    while (len--) {
        crc ^= (uint16_t)((uint16_t)(*data++) << 8);
        for (uint8_t i = 0; i < 8; i++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

uint32_t domi_crc24_update(uint32_t crc, const uint8_t *data, size_t len)
{
    while (len--) {
        crc ^= (uint32_t)(*data++) << 16;
        for (uint8_t i = 0; i < 8; i++) {
            crc <<= 1;
            if (crc & 0x1000000ul) {
                crc ^= 0x864CFBul;
            }
        }
    }
    return crc & 0xFFFFFFul;
}

uint32_t domi_crc32_update(uint32_t crc, const uint8_t *data, size_t len)
{
    while (len--) {
        crc ^= *data++;
        for (uint8_t i = 0; i < 8; i++) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320ul) : (crc >> 1);
        }
    }
    return crc;
}
