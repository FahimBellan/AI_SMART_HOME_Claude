/**
 * @file domi_errlog.c
 * @brief Round-robin error log in NVM (50 records of 9 bytes: code u8 + timestamp u64).
 *
 * Timestamp: unix time in ms when the hub has synchronised the clock,
 * otherwise uptime in ms with bit 63 set (DOMI_TS_UPTIME_FLAG).
 *
 * To protect the EEPROM from wear, the same error code is written at most
 * once every 10 seconds (it is still reported to the hub every time).
 */
#include "domi_node.h"
#include <string.h>

#define EL_MAGIC        0xE1u
#define EL_HDR_SIZE     4u
#define EL_REC_SIZE     9u
#define EL_REPEAT_MS    10000ul
#define DOMI_TS_UPTIME_FLAG (((uint64_t)1) << 63)

typedef char domi_errlog_fits_nvm[(DOMI_NVM_ERRLOG + EL_HDR_SIZE + DOMI_ERRLOG_RECORDS * EL_REC_SIZE <= DOMI_NVM_END) ? 1 : -1];

static bool rd(domi_node_t *n, uint16_t off, void *d, uint16_t len)
{
    return n->hal->nvm_read(n->ctx, (uint16_t)(n->desc->nvm_base + DOMI_NVM_ERRLOG + off), d, len);
}

static bool wr(domi_node_t *n, uint16_t off, const void *d, uint16_t len)
{
    return n->hal->nvm_write(n->ctx, (uint16_t)(n->desc->nvm_base + DOMI_NVM_ERRLOG + off), d, len);
}

static void write_header(domi_node_t *n)
{
    uint8_t h[EL_HDR_SIZE];
    h[0] = EL_MAGIC;
    h[1] = n->el_head;
    h[2] = n->el_count;
    h[3] = (uint8_t)(EL_MAGIC ^ n->el_head ^ n->el_count);
    (void)wr(n, 0, h, sizeof(h));
}

void domi_errlog_init(domi_node_t *n)
{
    uint8_t h[EL_HDR_SIZE];
    n->el_last_code = 0;
    n->el_last_t = 0;
    if (rd(n, 0, h, sizeof(h)) && h[0] == EL_MAGIC && h[3] == (uint8_t)(EL_MAGIC ^ h[1] ^ h[2]) &&
        h[1] < DOMI_ERRLOG_RECORDS && h[2] <= DOMI_ERRLOG_RECORDS) {
        n->el_head = h[1];
        n->el_count = h[2];
        return;
    }
    n->el_head = 0;
    n->el_count = 0;
    write_header(n);
    if (n->hal->nvm_commit) {
        n->hal->nvm_commit(n->ctx);
    }
}

void domi_errlog_add(domi_node_t *n, uint8_t code)
{
    const uint32_t now = n->hal->millis(n->ctx);
    if (code == n->el_last_code && (uint32_t)(now - n->el_last_t) < EL_REPEAT_MS && n->el_count) {
        return; /* rate limited: same code very recently */
    }
    n->el_last_code = code;
    n->el_last_t = now;

    uint8_t rec[EL_REC_SIZE];
    uint64_t ts = domi_node_unix_ms(n);
    if (ts == 0u) {
        ts = DOMI_TS_UPTIME_FLAG | (uint64_t)now;
    }
    rec[0] = code;
    domi_put_u64(&rec[1], ts);
    (void)wr(n, (uint16_t)(EL_HDR_SIZE + n->el_head * EL_REC_SIZE), rec, sizeof(rec));
    n->el_head = (uint8_t)((n->el_head + 1u) % DOMI_ERRLOG_RECORDS);
    if (n->el_count < DOMI_ERRLOG_RECORDS) {
        n->el_count++;
    }
    write_header(n);
    if (n->hal->nvm_commit) {
        n->hal->nvm_commit(n->ctx);
    }
}

bool domi_errlog_get(domi_node_t *n, uint8_t i, uint8_t *code, uint64_t *ts)
{
    uint8_t rec[EL_REC_SIZE];
    if (i >= n->el_count) {
        return false;
    }
    /* oldest record index */
    const uint8_t oldest = (uint8_t)((n->el_head + DOMI_ERRLOG_RECORDS - n->el_count) % DOMI_ERRLOG_RECORDS);
    const uint8_t idx = (uint8_t)((oldest + i) % DOMI_ERRLOG_RECORDS);
    if (!rd(n, (uint16_t)(EL_HDR_SIZE + idx * EL_REC_SIZE), rec, sizeof(rec))) {
        return false;
    }
    *code = rec[0];
    *ts = domi_get_u64(&rec[1]);
    return true;
}

void domi_errlog_clear(domi_node_t *n)
{
    n->el_head = 0;
    n->el_count = 0;
    n->el_last_code = 0;
    write_header(n);
    if (n->hal->nvm_commit) {
        n->hal->nvm_commit(n->ctx);
    }
}
