/**
 * @file domi_proto.h
 * @brief DomiBus frame format, encoder and streaming parser.
 *
 * Frame layout (all multi-byte fields big-endian). Based on the L1..L4 layout
 * of the original "Actuator Architecture" document, with two additions
 * (SEQ and CTL) that were needed for reliable delivery and protocol versioning:
 *
 * | Off | Size | Field        | Layer | Notes                                         |
 * |-----|------|--------------|-------|-----------------------------------------------|
 * | 0   | 1    | START 0x7E   | L1    |                                               |
 * | 1   | 2    | SRC          | L2    | sender address                                |
 * | 3   | 1    | TAG          | L2    | traffic class assigned at pairing             |
 * | 4   | 2    | DST          | L2    | receiver address, 0xFFFF = broadcast          |
 * | 6   | 1    | SEQ          | L2    | sequence number, 0 = untracked                |
 * | 7   | 1    | CTL          | L2    | bits7..6 protocol version, bit0 ACK_REQ, bit1 REPLY |
 * | 8   | 2    | L3_LEN       | L2    | length of CMD + DATA (1..256)                 |
 * | 10  | 3    | L3_CRC       | L2    | CRC-24/OPENPGP over CMD + DATA                |
 * | 13  | 2    | L2_CRC       | L2    | CRC-16/CCITT-FALSE over bytes 1..12           |
 * | 15  | 1    | CMD          | L3    | command id (domi_cmd.h)                       |
 * | 16  | n    | DATA         | L3    | 0..255 bytes                                  |
 * | ..  | 1    | END 0x7F     | L4    |                                               |
 */
#ifndef DOMI_PROTO_H
#define DOMI_PROTO_H

#include "domi_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef DOMI_MAX_DATA
#if defined(__AVR_ATmega328P__) || defined(__AVR_ATmega168__)
#define DOMI_MAX_DATA 128u            /**< 2 KB RAM parts (Nano/Uno): smaller frames         */
#else
#define DOMI_MAX_DATA 255u            /**< Max DATA bytes in one frame (protocol limit 255) */
#endif
#endif

#define DOMI_START_BYTE   0x7Eu
#define DOMI_END_BYTE     0x7Fu
#define DOMI_HEADER_SIZE  15u         /**< START .. L2_CRC                           */
#define DOMI_OVERHEAD     17u         /**< header + CMD + END                         */
#define DOMI_MAX_FRAME    (DOMI_OVERHEAD + DOMI_MAX_DATA)

/** CTL byte flags */
#define DOMI_CTL_ACK_REQ  0x01u       /**< Sender expects a RESULT frame              */
#define DOMI_CTL_REPLY    0x02u       /**< This frame is a reply to SEQ               */
#define DOMI_CTL_VER_SHIFT 6u
#define DOMI_CTL_MAKE(flags) ((uint8_t)((DOMI_PROTOCOL_VERSION << DOMI_CTL_VER_SHIFT) | ((flags) & 0x3Fu)))

/** Parser inter-byte timeout: a frame that stalls longer than this is dropped. */
#ifndef DOMI_PARSER_TIMEOUT_MS
#define DOMI_PARSER_TIMEOUT_MS 200u
#endif

/** One decoded DomiBus frame. */
typedef struct {
    uint16_t src;
    uint16_t dst;
    uint8_t  tag;
    uint8_t  seq;
    uint8_t  ctl;
    uint8_t  cmd;
    uint16_t len;                     /**< number of valid bytes in data[]           */
    uint8_t  data[DOMI_MAX_DATA];
} domi_frame_t;

/** Result of feeding a byte to the parser. */
typedef enum {
    DOMI_PARSE_NONE = 0,     /**< need more bytes                                  */
    DOMI_PARSE_FRAME,        /**< a complete valid frame is available              */
    DOMI_PARSE_ERR_HDR_CRC,  /**< header CRC mismatch, parser resynchronised       */
    DOMI_PARSE_ERR_L3_CRC,   /**< payload CRC mismatch, frame dropped              */
    DOMI_PARSE_ERR_FORMAT,   /**< bad length / end byte / version                  */
    DOMI_PARSE_ERR_OVERFLOW, /**< L3_LEN larger than DOMI_MAX_DATA + 1             */
    DOMI_PARSE_ERR_TIMEOUT   /**< partial frame timed out                          */
} domi_parse_result_t;

typedef struct {
    uint8_t  state;
    uint8_t  hdr[DOMI_HEADER_SIZE];
    uint8_t  hdr_pos;
    uint16_t l3_len;
    uint16_t l3_pos;
    uint32_t crc24;
    uint32_t last_byte_ms;
    domi_frame_t frame;               /**< valid after DOMI_PARSE_FRAME              */
    /* statistics */
    uint16_t cnt_ok;
    uint16_t cnt_crc_err;
    uint16_t cnt_fmt_err;
} domi_parser_t;

void domi_parser_init(domi_parser_t *p);

/**
 * Feed one byte. When DOMI_PARSE_FRAME is returned p->frame holds the frame
 * until the next call.
 * @param now_ms monotonic milliseconds, used for the inter-byte timeout.
 */
domi_parse_result_t domi_parser_feed(domi_parser_t *p, uint8_t byte, uint32_t now_ms);

/** Returns true when a frame is partially received and has stalled. Resets the parser. */
bool domi_parser_check_timeout(domi_parser_t *p, uint32_t now_ms);

/** Writes an encoded frame. Returns number of bytes written or 0 on error. */
size_t domi_frame_encode(const domi_frame_t *f, uint8_t *out, size_t cap);

/** Streaming writer: emits the frame through @p write in up to three chunks (no big buffer needed). */
typedef void (*domi_write_fn)(void *ctx, const uint8_t *data, uint16_t len);
bool domi_frame_write(const domi_frame_t *f, domi_write_fn write, void *ctx);

/** Helper to initialise a frame header. */
void domi_frame_init(domi_frame_t *f, uint16_t src, uint16_t dst, uint8_t tag,
                     uint8_t seq, uint8_t ctl_flags, uint8_t cmd);

/** Appends bytes to frame data. Returns false if it does not fit. */
bool domi_frame_append(domi_frame_t *f, const void *d, uint16_t n);
bool domi_frame_append_u8(domi_frame_t *f, uint8_t v);
bool domi_frame_append_u16(domi_frame_t *f, uint16_t v);
bool domi_frame_append_u32(domi_frame_t *f, uint32_t v);
bool domi_frame_append_u64(domi_frame_t *f, uint64_t v);

#ifdef __cplusplus
}
#endif

#endif /* DOMI_PROTO_H */
