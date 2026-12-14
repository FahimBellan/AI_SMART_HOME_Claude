/**
 * @file sim_hal.h
 * @brief POSIX implementation of domi_hal_t used by the device simulator (domi-sim).
 *
 * The simulator runs the real device core (common/src/domi_node.c) on a PC.
 * Link 0 (uplink) is either a TCP connection to the Domi Hub (same path a
 * Wi-Fi ESP32 uses) or a serial device / pseudo terminal. NVM is a file, so
 * pairing survives a simulator restart exactly like EEPROM on a real board.
 * See docs/12_Simulator.md.
 */
#ifndef DOMI_SIM_HAL_H
#define DOMI_SIM_HAL_H

#include "domi_node.h"
#include <stdio.h>

#define SIM_NVM_SIZE 1024u

typedef struct {
    int fd;                       /**< uplink file descriptor, -1 = down          */
    char nvm_path[512];
    uint8_t nvm[SIM_NVM_SIZE];
    bool outputs[DOMI_MAX_OUTPUTS];
    bool inputs[DOMI_MAX_INPUTS];
    bool leds[DOMI_MAX_LEDS];
    domi_sensor_sample_t sensors[DOMI_MAX_SENSORS];
    uint32_t fw_version;          /**< running "firmware" version                 */
    /* OTA staging */
    uint32_t fw_new_version;
    uint32_t fw_size;
    uint32_t fw_crc;
    uint32_t fw_written;
    uint8_t fw_armed;
    int reboot_requested;
    int link_lost;                /**< set by the HAL when the uplink closes      */
    bool quiet;
} sim_ctx_t;

extern const domi_hal_t SIM_HAL;

/** Load NVM from file (or blank 0xFF if the file does not exist). */
void sim_nvm_load(sim_ctx_t *s);

#endif
