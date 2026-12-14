/**
 * @file domi_store.c
 * @brief Persistent storage of the device profile, factory block, saved
 *        output states and fallback bindings. See docs/02_Device_Core.md.
 *
 * Every block carries a checksum, so a corrupted or blank EEPROM is detected
 * and replaced by defaults instead of producing random behaviour.
 */
#include "domi_node.h"
#include "domi_crc.h"
#include <string.h>

typedef char domi_profile_fits_nvm[(DOMI_NVM_PROFILE + sizeof(domi_profile_t) <= DOMI_NVM_OUTPUTS) ? 1 : -1];
typedef char domi_fallback_fits_nvm[(DOMI_NVM_FALLBACK + DOMI_MAX_FALLBACK * sizeof(domi_fallback_t) <= DOMI_NVM_ERRLOG) ? 1 : -1];

#define FACTORY_MAGIC 0xD0F1u

static uint16_t base(const domi_node_t *n) { return n->desc->nvm_base; }

static bool nvm_read(domi_node_t *n, uint16_t off, void *d, uint16_t len)
{
    return n->hal->nvm_read(n->ctx, (uint16_t)(base(n) + off), d, len);
}

static bool nvm_write(domi_node_t *n, uint16_t off, const void *d, uint16_t len)
{
    const bool ok = n->hal->nvm_write(n->ctx, (uint16_t)(base(n) + off), d, len);
    if (n->hal->nvm_commit) {
        n->hal->nvm_commit(n->ctx);
    }
    return ok;
}

static uint32_t profile_crc(const domi_profile_t *p)
{
    return domi_crc32((const uint8_t *)p, offsetof(domi_profile_t, crc));
}

/* Factory block: serial number generated on the very first boot, survives factory reset. */
static void factory_load(domi_node_t *n)
{
    uint8_t blk[8];
    if (nvm_read(n, DOMI_NVM_FACTORY, blk, sizeof(blk)) &&
        domi_get_u16(&blk[0]) == FACTORY_MAGIC &&
        domi_get_u16(&blk[6]) == domi_crc16(blk, 6)) {
        n->serial = domi_get_u32(&blk[2]);
        return;
    }
    n->serial = n->hal->random32(n->ctx);
    if (n->serial == 0u || n->serial == 0xFFFFFFFFul) {
        n->serial = 0x5EED0001ul;
    }
    domi_put_u16(&blk[0], FACTORY_MAGIC);
    domi_put_u32(&blk[2], n->serial);
    domi_put_u16(&blk[6], domi_crc16(blk, 6));
    (void)nvm_write(n, DOMI_NVM_FACTORY, blk, sizeof(blk));
}

void domi_store_defaults(domi_node_t *n)
{
    domi_profile_t *p = &n->prof;
    memset(p, 0, sizeof(*p));
    p->first_boot = DOMI_FIRST_BOOT_MAGIC;
    p->layout = DOMI_PROFILE_LAYOUT;
    p->status = 0;
    p->op_mode = DOMI_MODE_NORMAL;
    p->device_id = DOMI_ADDR_NONE;
    p->remote_id = DOMI_ADDR_NONE;
    if (n->desc->num_outputs >= 64u) {
        p->ports_available = ~(uint64_t)0;
    } else {
        p->ports_available = (((uint64_t)1) << n->desc->num_outputs) - 1u;
    }
    p->port_defaults = 0;
    p->pairing_retry = 60;
    p->tag = DOMI_TAG_CONTROL;
    p->hb_interval_s = 30;
    p->long_press_ms = 800;
    p->sensor_interval_s = 60;
    p->sensor_delta = 10;
    memset(p->interlock, 0xFF, sizeof(p->interlock));
    memset(p->ao_port, 0xFF, sizeof(p->ao_port));
}

void domi_store_load(domi_node_t *n)
{
    factory_load(n);
    if (!nvm_read(n, DOMI_NVM_PROFILE, &n->prof, (uint16_t)sizeof(n->prof))) {
        domi_store_defaults(n);
        domi_node_error(n, DOMI_ERR_FLASH_READ_FAILURE);
        return;
    }
    if (n->prof.first_boot != DOMI_FIRST_BOOT_MAGIC) {
        /* First boot (blank EEPROM): defaults, no error. */
        domi_store_defaults(n);
        (void)domi_store_save(n);
        return;
    }
    if (n->prof.layout != DOMI_PROFILE_LAYOUT || n->prof.crc != profile_crc(&n->prof)) {
        domi_store_defaults(n);
        (void)domi_store_save(n);
        domi_node_error(n, DOMI_ERR_NVM_CORRUPTED);
    }
}

bool domi_store_save(domi_node_t *n)
{
    domi_profile_t check;
    n->prof.crc = profile_crc(&n->prof);
    if (!nvm_write(n, DOMI_NVM_PROFILE, &n->prof, (uint16_t)sizeof(n->prof)) ||
        !nvm_read(n, DOMI_NVM_PROFILE, &check, (uint16_t)sizeof(check)) ||
        memcmp(&check, &n->prof, sizeof(check)) != 0) {
        domi_node_error(n, DOMI_ERR_FLASH_WRITE_FAILURE);
        return false;
    }
    return true;
}

void domi_store_outputs_save(domi_node_t *n)
{
    uint8_t blk[10];
    domi_put_u64(blk, n->outputs);
    domi_put_u16(&blk[8], domi_crc16(blk, 8));
    if (!nvm_write(n, DOMI_NVM_OUTPUTS, blk, sizeof(blk))) {
        domi_node_error(n, DOMI_ERR_FLASH_WRITE_FAILURE);
    }
}

bool domi_store_outputs_load(domi_node_t *n, uint64_t *out)
{
    uint8_t blk[10];
    if (!nvm_read(n, DOMI_NVM_OUTPUTS, blk, sizeof(blk)) || domi_get_u16(&blk[8]) != domi_crc16(blk, 8)) {
        return false;
    }
    *out = domi_get_u64(blk);
    return true;
}

bool domi_store_fallback_get(domi_node_t *n, uint8_t slot, domi_fallback_t *out)
{
    if (slot >= DOMI_MAX_FALLBACK) {
        return false;
    }
    if (!nvm_read(n, (uint16_t)(DOMI_NVM_FALLBACK + slot * sizeof(domi_fallback_t)), out, (uint16_t)sizeof(*out))) {
        return false;
    }
    return out->valid == 0xA5u;
}

bool domi_store_fallback_set(domi_node_t *n, uint8_t slot, const domi_fallback_t *fb)
{
    domi_fallback_t empty;
    if (slot >= DOMI_MAX_FALLBACK) {
        return false;
    }
    if (fb == NULL) {
        memset(&empty, 0, sizeof(empty));
        fb = &empty;
    }
    return nvm_write(n, (uint16_t)(DOMI_NVM_FALLBACK + slot * sizeof(domi_fallback_t)), fb, (uint16_t)sizeof(*fb));
}
