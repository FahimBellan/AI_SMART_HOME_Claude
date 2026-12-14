/**
 * @file domi_proto.c
 * @brief DomiBus encoder and streaming parser. See domi_proto.h.
 */
#include "domi_proto.h"
#include "domi_crc.h"
#include <string.h>

enum { ST_WAIT_START = 0, ST_HEADER, ST_L3, ST_END };

void domi_parser_init(domi_parser_t *p)
{
    memset(p, 0, sizeof(*p));
    p->state = ST_WAIT_START;
}

static void parser_reset(domi_parser_t *p)
{
    p->state = ST_WAIT_START;
    p->hdr_pos = 0;
    p->l3_pos = 0;
    p->l3_len = 0;
}

/*
 * Header CRC failed: the 0x7E we synchronised on was probably a data byte.
 * Look for another 0x7E inside the header bytes we already consumed and
 * restart parsing from there so that no real frame start is lost.
 */
static void parser_resync(domi_parser_t *p, uint32_t now_ms)
{
    uint8_t copy[DOMI_HEADER_SIZE];
    uint8_t n = p->hdr_pos;
    memcpy(copy, p->hdr, n);
    parser_reset(p);
    for (uint8_t i = 1; i < n; i++) {
        if (p->state == ST_WAIT_START && copy[i] != DOMI_START_BYTE) {
            continue;
        }
        /* Re-feeding cannot complete a frame (fewer bytes than a header). */
        (void)domi_parser_feed(p, copy[i], now_ms);
    }
}

domi_parse_result_t domi_parser_feed(domi_parser_t *p, uint8_t b, uint32_t now_ms)
{
    p->last_byte_ms = now_ms;

    switch (p->state) {
    case ST_WAIT_START:
        if (b == DOMI_START_BYTE) {
            p->hdr[0] = b;
            p->hdr_pos = 1;
            p->state = ST_HEADER;
        }
        return DOMI_PARSE_NONE;

    case ST_HEADER: {
        p->hdr[p->hdr_pos++] = b;
        if (p->hdr_pos < DOMI_HEADER_SIZE) {
            return DOMI_PARSE_NONE;
        }
        const uint16_t want = domi_get_u16(&p->hdr[13]);
        const uint16_t got = domi_crc16(&p->hdr[1], 12);
        if (want != got) {
            p->cnt_crc_err++;
            parser_resync(p, now_ms);
            return DOMI_PARSE_ERR_HDR_CRC;
        }
        const uint8_t ver = (uint8_t)(p->hdr[7] >> DOMI_CTL_VER_SHIFT);
        p->l3_len = domi_get_u16(&p->hdr[8]);
        if (ver != DOMI_PROTOCOL_VERSION || p->l3_len == 0) {
            p->cnt_fmt_err++;
            parser_reset(p);
            return DOMI_PARSE_ERR_FORMAT;
        }
        if (p->l3_len > (uint16_t)(DOMI_MAX_DATA + 1u)) {
            p->cnt_fmt_err++;
            parser_reset(p);
            return DOMI_PARSE_ERR_OVERFLOW;
        }
        p->frame.src = domi_get_u16(&p->hdr[1]);
        p->frame.tag = p->hdr[3];
        p->frame.dst = domi_get_u16(&p->hdr[4]);
        p->frame.seq = p->hdr[6];
        p->frame.ctl = p->hdr[7];
        p->frame.len = (uint16_t)(p->l3_len - 1u);
        p->l3_pos = 0;
        p->crc24 = DOMI_CRC24_INIT;
        p->state = ST_L3;
        return DOMI_PARSE_NONE;
    }

    case ST_L3:
        if (p->l3_pos == 0) {
            p->frame.cmd = b;
        } else {
            p->frame.data[p->l3_pos - 1u] = b;
        }
        p->crc24 = domi_crc24_update(p->crc24, &b, 1);
        p->l3_pos++;
        if (p->l3_pos >= p->l3_len) {
            p->state = ST_END;
        }
        return DOMI_PARSE_NONE;

    case ST_END:
    default: {
        const uint32_t want = domi_get_u24(&p->hdr[10]);
        parser_reset(p);
        if (b != DOMI_END_BYTE) {
            p->cnt_fmt_err++;
            /* The byte might be the start of the next frame. */
            if (b == DOMI_START_BYTE) {
                (void)domi_parser_feed(p, b, now_ms);
            }
            return DOMI_PARSE_ERR_FORMAT;
        }
        if (want != p->crc24) {
            p->cnt_crc_err++;
            return DOMI_PARSE_ERR_L3_CRC;
        }
        p->cnt_ok++;
        return DOMI_PARSE_FRAME;
    }
    }
}

bool domi_parser_check_timeout(domi_parser_t *p, uint32_t now_ms)
{
    if (p->state != ST_WAIT_START && (uint32_t)(now_ms - p->last_byte_ms) > DOMI_PARSER_TIMEOUT_MS) {
        parser_reset(p);
        p->cnt_fmt_err++;
        return true;
    }
    return false;
}

static void build_header(const domi_frame_t *f, uint8_t *h)
{
    const uint16_t l3_len = (uint16_t)(f->len + 1u);
    uint32_t crc24 = domi_crc24_update(DOMI_CRC24_INIT, &f->cmd, 1);
    crc24 = domi_crc24_update(crc24, f->data, f->len);
    h[0] = DOMI_START_BYTE;
    domi_put_u16(&h[1], f->src);
    h[3] = f->tag;
    domi_put_u16(&h[4], f->dst);
    h[6] = f->seq;
    h[7] = f->ctl;
    domi_put_u16(&h[8], l3_len);
    domi_put_u24(&h[10], crc24);
    domi_put_u16(&h[13], domi_crc16(&h[1], 12));
}

size_t domi_frame_encode(const domi_frame_t *f, uint8_t *out, size_t cap)
{
    if (f->len > DOMI_MAX_DATA || cap < (size_t)(DOMI_OVERHEAD + f->len)) {
        return 0;
    }
    build_header(f, out);
    out[DOMI_HEADER_SIZE] = f->cmd;
    memcpy(&out[DOMI_HEADER_SIZE + 1u], f->data, f->len);
    out[DOMI_HEADER_SIZE + 1u + f->len] = DOMI_END_BYTE;
    return (size_t)DOMI_OVERHEAD + f->len;
}

bool domi_frame_write(const domi_frame_t *f, domi_write_fn write, void *ctx)
{
    uint8_t h[DOMI_HEADER_SIZE + 1u];
    const uint8_t end = DOMI_END_BYTE;
    if (f->len > DOMI_MAX_DATA || write == NULL) {
        return false;
    }
    build_header(f, h);
    h[DOMI_HEADER_SIZE] = f->cmd;
    write(ctx, h, (uint16_t)sizeof(h));
    if (f->len) {
        write(ctx, f->data, f->len);
    }
    write(ctx, &end, 1);
    return true;
}

void domi_frame_init(domi_frame_t *f, uint16_t src, uint16_t dst, uint8_t tag,
                     uint8_t seq, uint8_t ctl_flags, uint8_t cmd)
{
    f->src = src;
    f->dst = dst;
    f->tag = tag;
    f->seq = seq;
    f->ctl = DOMI_CTL_MAKE(ctl_flags);
    f->cmd = cmd;
    f->len = 0;
}

bool domi_frame_append(domi_frame_t *f, const void *d, uint16_t n)
{
    if (n == 0u) {
        return true;
    }
    if (d == NULL || (uint32_t)f->len + n > DOMI_MAX_DATA) {
        return false;
    }
    memcpy(&f->data[f->len], d, n);
    f->len = (uint16_t)(f->len + n);
    return true;
}

bool domi_frame_append_u8(domi_frame_t *f, uint8_t v) { return domi_frame_append(f, &v, 1); }
bool domi_frame_append_u16(domi_frame_t *f, uint16_t v) { uint8_t b[2]; domi_put_u16(b, v); return domi_frame_append(f, b, 2); }
bool domi_frame_append_u32(domi_frame_t *f, uint32_t v) { uint8_t b[4]; domi_put_u32(b, v); return domi_frame_append(f, b, 4); }
bool domi_frame_append_u64(domi_frame_t *f, uint64_t v) { uint8_t b[8]; domi_put_u64(b, v); return domi_frame_append(f, b, 8); }
