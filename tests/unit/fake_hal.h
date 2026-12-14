/**
 * @file fake_hal.h
 * @brief In-memory domi_hal_t for unit tests: virtual clock, NVM, links, I/O.
 */
#ifndef DOMI_FAKE_HAL_H
#define DOMI_FAKE_HAL_H

#include "domi_node.h"
#include <stdlib.h>

#define FAKE_MAX_OUT_FRAMES 128

typedef struct {
    uint8_t buf[8192];
    size_t head, tail;
} fake_queue_t;

typedef struct {
    uint32_t now;
    uint32_t rnd;
    uint8_t nvm[1024];
    fake_queue_t rx[DOMI_MAX_LINKS];
    domi_parser_t txp[DOMI_MAX_LINKS];
    domi_frame_t out[FAKE_MAX_OUT_FRAMES];
    uint8_t out_link[FAKE_MAX_OUT_FRAMES];
    int nout;
    bool outputs[64];
    bool inputs[16];
    bool leds[16];
    int32_t sensor_value[8];
    int reboots;
    bool fw_supported;
    uint32_t fw_bytes;
} fake_t;

static uint32_t f_millis(void *c) { return ((fake_t *)c)->now; }
static void f_link_write(void *c, uint8_t link, const uint8_t *d, uint16_t n)
{
    fake_t *f = (fake_t *)c;
    for (uint16_t i = 0; i < n; i++) {
        if (domi_parser_feed(&f->txp[link], d[i], f->now) == DOMI_PARSE_FRAME && f->nout < FAKE_MAX_OUT_FRAMES) {
            f->out[f->nout] = f->txp[link].frame;
            f->out_link[f->nout] = link;
            f->nout++;
        }
    }
}
static int f_link_read(void *c, uint8_t link)
{
    fake_queue_t *q = &((fake_t *)c)->rx[link];
    if (q->head == q->tail) return -1;
    return q->buf[q->head++];
}
static bool f_nvm_read(void *c, uint16_t a, void *d, uint16_t n)
{
    if ((size_t)a + n > 1024) return false;
    memcpy(d, &((fake_t *)c)->nvm[a], n);
    return true;
}
static bool f_nvm_write(void *c, uint16_t a, const void *d, uint16_t n)
{
    if ((size_t)a + n > 1024) return false;
    memcpy(&((fake_t *)c)->nvm[a], d, n);
    return true;
}
static uint32_t f_random(void *c) { fake_t *f = (fake_t *)c; f->rnd = f->rnd * 1103515245u + 12345u; return f->rnd; }
static void f_reboot(void *c) { ((fake_t *)c)->reboots++; }
static void f_output(void *c, uint8_t p, bool on) { ((fake_t *)c)->outputs[p] = on; }
static bool f_input(void *c, uint8_t i) { return ((fake_t *)c)->inputs[i]; }
static void f_led(void *c, uint8_t i, bool on) { ((fake_t *)c)->leds[i] = on; }
static bool f_sensor(void *c, uint8_t i, domi_sensor_sample_t *s)
{
    s->kind = i == 0 ? DOMI_SENSOR_LIGHT : DOMI_SENSOR_MOTION;
    s->scale = 0;
    s->value = ((fake_t *)c)->sensor_value[i];
    return true;
}
static uint8_t f_fw_begin(void *c, uint32_t size, uint32_t v) { (void)v; (void)size; fake_t *f = (fake_t *)c; f->fw_bytes = 0; return f->fw_supported ? DOMI_ST_OK : DOMI_ST_NOT_SUPPORTED; }
static uint8_t f_fw_write(void *c, uint32_t off, const uint8_t *d, uint16_t n) { (void)off; (void)d; ((fake_t *)c)->fw_bytes += n; return DOMI_ST_OK; }
static uint8_t f_fw_finish(void *c, uint32_t crc) { (void)crc; (void)c; return DOMI_ST_OK; }

static const domi_hal_t FAKE_HAL = {
    f_millis, f_link_write, f_link_read, f_nvm_read, f_nvm_write, f_random, f_reboot,
    NULL, f_output, f_input, f_led, f_sensor, NULL, NULL, NULL, NULL,
    f_fw_begin, f_fw_write, f_fw_finish, NULL, NULL
};

static void fake_init(fake_t *f)
{
    memset(f, 0, sizeof(*f));
    memset(f->nvm, 0xFF, sizeof(f->nvm)); /* blank EEPROM */
    f->now = 1000;
    f->rnd = 42;
    f->fw_supported = true;
    for (unsigned i = 0; i < DOMI_MAX_LINKS; i++) domi_parser_init(&f->txp[i]);
}

/** Queue a frame for the device to receive on @p link. */
static void fake_inject(fake_t *f, uint8_t link, const domi_frame_t *fr)
{
    uint8_t b[DOMI_MAX_FRAME];
    size_t n = domi_frame_encode(fr, b, sizeof(b));
    fake_queue_t *q = &f->rx[link];
    if (q->head == q->tail) q->head = q->tail = 0;
    memcpy(&q->buf[q->tail], b, n);
    q->tail += n;
}

/** Find the last frame the device sent with @p cmd (optionally on a link). Returns NULL if none. */
static const domi_frame_t *fake_find(const fake_t *f, uint8_t cmd, int link)
{
    for (int i = f->nout - 1; i >= 0; i--) {
        if (f->out[i].cmd == cmd && (link < 0 || f->out_link[i] == link)) return &f->out[i];
    }
    return NULL;
}

static int fake_count(const fake_t *f, uint8_t cmd)
{
    int c = 0;
    for (int i = 0; i < f->nout; i++) c += f->out[i].cmd == cmd;
    return c;
}

static void fake_clear(fake_t *f) { f->nout = 0; }

/** Advance virtual time in steps of 10 ms, polling the node. */
static void fake_run(fake_t *f, domi_node_t *n, uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 10) {
        f->now += 10;
        domi_node_poll(n);
    }
    domi_node_poll(n);
}

#endif
