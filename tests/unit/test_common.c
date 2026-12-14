/**
 * @file test_common.c
 * @brief Unit tests for the shared C core: CRC, DomiBus framing, device core.
 */
#include "test_framework.h"
#include "fake_hal.h"
#include "domi_crc.h"

#define HUB 0x0001
#define DEV 0x0123

static const domi_node_desc_t RELAY_DESC = {DOMI_DEV_RELAY, 1, DOMI_VERSION(1, 2, 3), "DR-TEST", 8, 2, 0, 0, 1, 0};
static const domi_node_desc_t ROUTER_DESC = {DOMI_DEV_RELAY, 1, DOMI_VERSION(1, 0, 0), "DR-ROUTER", 4, 0, 0, 0, 2, 0};
static const domi_node_desc_t SENSE_DESC = {DOMI_DEV_SENSE, 1, DOMI_VERSION(1, 0, 0), "DS-TEST", 0, 0, 0, 2, 1, 0};

/* ---------------------------------------------------------------- CRC */
static void test_crc_vectors(void)
{
    const uint8_t s[] = "123456789";
    CHECK_EQ(domi_crc16(s, 9), 0x29B1);
    CHECK_EQ(domi_crc24(s, 9), 0x21CF02);
    CHECK_EQ(domi_crc32(s, 9), 0xCBF43926u);
}

/* ---------------------------------------------------------------- framing */
static int feed_all(domi_parser_t *p, const uint8_t *b, size_t n, domi_frame_t *out)
{
    int frames = 0;
    for (size_t i = 0; i < n; i++) {
        if (domi_parser_feed(p, b[i], 0) == DOMI_PARSE_FRAME) {
            *out = p->frame;
            frames++;
        }
    }
    return frames;
}

static void test_frame_roundtrip(void)
{
    domi_frame_t f, g;
    uint8_t buf[DOMI_MAX_FRAME];
    domi_parser_t p;
    domi_frame_init(&f, 0x1234, 0xABCD, 7, 42, DOMI_CTL_ACK_REQ, DOMI_CMD_SET_IO);
    for (int i = 0; i < 255; i++) CHECK(domi_frame_append_u8(&f, (uint8_t)(i ^ 0x7E)));
    CHECK(!domi_frame_append_u8(&f, 1)); /* full */
    size_t n = domi_frame_encode(&f, buf, sizeof(buf));
    CHECK_EQ(n, DOMI_OVERHEAD + 255);
    domi_parser_init(&p);
    CHECK_EQ(feed_all(&p, buf, n, &g), 1);
    CHECK_EQ(g.src, 0x1234);
    CHECK_EQ(g.dst, 0xABCD);
    CHECK_EQ(g.tag, 7);
    CHECK_EQ(g.seq, 42);
    CHECK_EQ(g.cmd, DOMI_CMD_SET_IO);
    CHECK_EQ(g.len, 255);
    CHECK(memcmp(g.data, f.data, 255) == 0);
    CHECK(g.ctl & DOMI_CTL_ACK_REQ);
}

static void test_frame_noise_and_resync(void)
{
    domi_frame_t f, g;
    uint8_t buf[600];
    domi_parser_t p;
    size_t n = 0;
    /* garbage containing start bytes, then a valid frame */
    const uint8_t noise[] = {0x00, 0x7E, 0x7E, 0x11, 0x7F, 0x7E, 0x01, 0x02, 0x03};
    memcpy(buf, noise, sizeof(noise));
    n = sizeof(noise);
    domi_frame_init(&f, 0x10, 0x01, 1, 0, 0, DOMI_CMD_PING);
    domi_frame_append_u32(&f, 0x7E7F7E7Fu);
    n += domi_frame_encode(&f, &buf[n], sizeof(buf) - n);
    domi_parser_init(&p);
    CHECK_EQ(feed_all(&p, buf, n, &g), 1);
    CHECK_EQ(g.len, 4);
    CHECK_EQ(domi_get_u32(g.data), 0x7E7F7E7Fu);
}

static void test_frame_corruption(void)
{
    domi_frame_t f, g;
    uint8_t buf[64];
    domi_parser_t p;
    domi_frame_init(&f, 0x10, 0x01, 1, 0, 0, DOMI_CMD_PING);
    domi_frame_append_u8(&f, 0x55);
    size_t n = domi_frame_encode(&f, buf, sizeof(buf));
    buf[16] ^= 0x01; /* payload bit flip */
    domi_parser_init(&p);
    CHECK_EQ(feed_all(&p, buf, n, &g), 0);
    CHECK_EQ(p.cnt_crc_err, 1);
    buf[16] ^= 0x01;
    buf[2] ^= 0x80; /* header bit flip */
    CHECK_EQ(feed_all(&p, buf, n, &g), 0);
    CHECK_EQ(p.cnt_crc_err, 2);
    buf[2] ^= 0x80;
    CHECK_EQ(feed_all(&p, buf, n, &g), 1); /* parser recovered */
}

static void test_parser_timeout(void)
{
    domi_parser_t p;
    domi_parser_init(&p);
    domi_parser_feed(&p, 0x7E, 100);
    domi_parser_feed(&p, 0x00, 110);
    CHECK(!domi_parser_check_timeout(&p, 150));
    CHECK(domi_parser_check_timeout(&p, 1000));
}

/* ---------------------------------------------------------------- device core helpers */
static domi_node_t g_node;
static domi_parser_t g_parsers[DOMI_MAX_LINKS];
static fake_t g_fake;
static uint8_t g_hub_seq = 1;

static void hub_cmd(uint8_t cmd, const uint8_t *data, uint16_t len)
{
    domi_frame_t f;
    domi_frame_init(&f, HUB, DEV, DOMI_TAG_CONTROL, g_hub_seq++, DOMI_CTL_ACK_REQ, cmd);
    domi_frame_append(&f, data, len);
    fake_inject(&g_fake, 0, &f);
}

static void hub_reply(uint16_t dst, uint8_t seq, uint8_t status, uint8_t req, const uint8_t *data, uint16_t len)
{
    domi_frame_t f;
    domi_frame_init(&f, HUB, dst, DOMI_TAG_CONTROL, seq, DOMI_CTL_REPLY, DOMI_CMD_RESULT);
    domi_frame_append_u8(&f, status);
    domi_frame_append_u8(&f, req);
    domi_frame_append(&f, data, len);
    fake_inject(&g_fake, 0, &f);
}

/** Boots a relay and pairs it as DEV. */
static void boot_and_pair(const domi_node_desc_t *desc)
{
    fake_init(&g_fake);
    domi_node_init(&g_node, desc, &FAKE_HAL, &g_fake, g_parsers);
    fake_run(&g_fake, &g_node, 20);
    const domi_frame_t *pr = fake_find(&g_fake, DOMI_CMD_PAIRING, 0);
    CHECK(pr != NULL);
    if (!pr) return;
    uint8_t ack[17];
    memcpy(ack, pr->data, 4); /* temp id */
    domi_put_u16(&ack[4], HUB);
    domi_put_u16(&ack[6], DEV);
    ack[8] = DOMI_TAG_CONTROL;
    domi_put_u64(&ack[9], 1700000000000ull);
    domi_frame_t f;
    domi_frame_init(&f, HUB, DOMI_ADDR_PAIRING, DOMI_TAG_BROADCAST, 0, 0, DOMI_CMD_ACK_PAIR);
    domi_frame_append(&f, ack, sizeof(ack));
    fake_clear(&g_fake);
    fake_inject(&g_fake, 0, &f);
    fake_run(&g_fake, &g_node, 20);
}

static const domi_frame_t *last_result(void) { return fake_find(&g_fake, DOMI_CMD_RESULT, 0); }

/* ---------------------------------------------------------------- device core tests */
static void test_pairing_and_wake(void)
{
    boot_and_pair(&RELAY_DESC);
    const domi_frame_t *r = last_result();
    CHECK(r != NULL);
    if (r) {
        CHECK_EQ(r->src, DEV);
        CHECK_EQ(r->data[0], DOMI_ST_OK);
        CHECK_EQ(r->data[1], DOMI_CMD_ACK_PAIR);
    }
    CHECK(fake_find(&g_fake, DOMI_CMD_READY, 0) != NULL);
    CHECK_EQ(g_node.state, DOMI_STATE_READY);
    CHECK(domi_node_unix_ms(&g_node) >= 1700000000000ull);

    /* reboot: profile persisted, device sends WAKE_UP */
    fake_clear(&g_fake);
    domi_node_init(&g_node, &RELAY_DESC, &FAKE_HAL, &g_fake, g_parsers);
    CHECK_EQ(g_node.state, DOMI_STATE_WAKING);
    const domi_frame_t *w = fake_find(&g_fake, DOMI_CMD_WAKE_UP, 0);
    CHECK(w != NULL);
    if (!w) return;
    CHECK_EQ(w->src, DEV);
    CHECK_EQ(w->data[1], DOMI_DEV_RELAY);
    CHECK_EQ(domi_get_u32(&w->data[3]), DOMI_VERSION(1, 2, 3));
    uint8_t ts[8];
    domi_put_u64(ts, 1800000000000ull);
    hub_reply(DEV, w->seq, DOMI_ST_OK, DOMI_CMD_WAKE_UP, ts, 8);
    fake_run(&g_fake, &g_node, 20);
    CHECK_EQ(g_node.state, DOMI_STATE_READY);
    CHECK(domi_node_unix_ms(&g_node) >= 1800000000000ull);
}

static void test_wake_retries_without_reset(void)
{
    boot_and_pair(&RELAY_DESC);
    domi_node_init(&g_node, &RELAY_DESC, &FAKE_HAL, &g_fake, g_parsers);
    fake_clear(&g_fake);
    fake_run(&g_fake, &g_node, 6 * 60 * 1000); /* 6 minutes without hub */
    CHECK_EQ(g_node.state, DOMI_STATE_WAKING);
    CHECK_EQ(g_node.prof.status, 1); /* still paired: never factory reset */
    CHECK(fake_count(&g_fake, DOMI_CMD_WAKE_UP) > 20);
    uint8_t code; uint64_t ts; bool found = false;
    for (uint8_t i = 0; domi_errlog_get(&g_node, i, &code, &ts); i++) found |= code == DOMI_ERR_MAIN_UNIT_NOT_RESPONDING;
    CHECK(found);
}

static void test_set_io_and_duplicate(void)
{
    boot_and_pair(&RELAY_DESC);
    uint8_t d[2] = {3, DOMI_IO_TOGGLE};
    fake_clear(&g_fake);
    hub_cmd(DOMI_CMD_SET_IO, d, 2);
    fake_run(&g_fake, &g_node, 10);
    CHECK(g_fake.outputs[3]);
    const domi_frame_t *r = last_result();
    CHECK(r && r->data[0] == DOMI_ST_OK && (domi_get_u64(&r->data[2]) & 8u));
    /* same seq again (lost reply): must not toggle back */
    g_hub_seq--;
    hub_cmd(DOMI_CMD_SET_IO, d, 2);
    fake_run(&g_fake, &g_node, 10);
    CHECK(g_fake.outputs[3]);
    CHECK_EQ(fake_count(&g_fake, DOMI_CMD_RESULT), 2);
    /* invalid port */
    uint8_t bad[2] = {20, 1};
    hub_cmd(DOMI_CMD_SET_IO, bad, 2);
    fake_run(&g_fake, &g_node, 10);
    r = last_result();
    CHECK(r && r->data[0] == DOMI_ST_PORT_UNAVAILABLE);
}

static void test_interlock_and_auto_off(void)
{
    boot_and_pair(&RELAY_DESC);
    uint8_t il[17];
    memset(il, 0xFF, sizeof(il));
    il[0] = DOMI_P_INTERLOCKS;
    il[1] = 0; il[2] = 1;
    hub_cmd(DOMI_CMD_SET_PARAM, il, 17);
    uint8_t ao[41];
    memset(ao, 0xFF, sizeof(ao));
    ao[0] = DOMI_P_AUTO_OFF;
    ao[1] = 5; domi_put_u32(&ao[2], 10);
    for (int i = 1; i < 8; i++) domi_put_u32(&ao[1 + i * 5 + 1], 0);
    hub_cmd(DOMI_CMD_SET_PARAM, ao, 41);
    fake_run(&g_fake, &g_node, 10);
    CHECK(last_result() && last_result()->data[0] == DOMI_ST_OK);

    uint8_t on0[2] = {0, 1}, on1[2] = {1, 1}, on5[2] = {5, 1};
    hub_cmd(DOMI_CMD_SET_IO, on0, 2);
    fake_run(&g_fake, &g_node, 10);
    CHECK(g_fake.outputs[0]);
    hub_cmd(DOMI_CMD_SET_IO, on1, 2);
    fake_run(&g_fake, &g_node, 10);
    CHECK(!g_fake.outputs[0]);
    CHECK(!g_fake.outputs[1]); /* dead time */
    fake_run(&g_fake, &g_node, 400);
    CHECK(g_fake.outputs[1]);
    CHECK(!g_fake.outputs[0]);

    hub_cmd(DOMI_CMD_SET_IO, on5, 2);
    fake_run(&g_fake, &g_node, 9000);
    CHECK(g_fake.outputs[5]);
    fake_clear(&g_fake);
    fake_run(&g_fake, &g_node, 2000);
    CHECK(!g_fake.outputs[5]);
    CHECK(fake_find(&g_fake, DOMI_CMD_IO_CHANGED, 0) != NULL);
}

static void test_inputs_debounce_click(void)
{
    boot_and_pair(&RELAY_DESC);
    fake_clear(&g_fake);
    /* bouncing contact */
    for (int i = 0; i < 6; i++) {
        g_fake.inputs[0] = (i % 2) == 0;
        fake_run(&g_fake, &g_node, 5);
    }
    g_fake.inputs[0] = true;
    fake_run(&g_fake, &g_node, 100);
    g_fake.inputs[0] = false;
    fake_run(&g_fake, &g_node, 100);
    CHECK_EQ(fake_count(&g_fake, DOMI_CMD_INPUT_EVENT), 1);
    const domi_frame_t *e = fake_find(&g_fake, DOMI_CMD_INPUT_EVENT, 0);
    CHECK(e && e->data[0] == 0 && e->data[1] == DOMI_EV_CLICK);
    /* long press */
    fake_clear(&g_fake);
    g_fake.inputs[1] = true;
    fake_run(&g_fake, &g_node, 1000);
    g_fake.inputs[1] = false;
    fake_run(&g_fake, &g_node, 100);
    e = fake_find(&g_fake, DOMI_CMD_INPUT_EVENT, 0);
    CHECK(e && e->data[0] == 1 && e->data[1] == DOMI_EV_LONG_PRESS);
}

static void test_fallback_when_hub_lost(void)
{
    boot_and_pair(&RELAY_DESC);
    uint8_t fb[7] = {0, 0, 0, 0, DOMI_EV_CLICK, 4, DOMI_FB_TOGGLE};
    domi_put_u16(&fb[1], DEV);
    hub_cmd(DOMI_CMD_SET_FALLBACK, fb, 7);
    fake_run(&g_fake, &g_node, 10);
    CHECK(last_result() && last_result()->data[0] == DOMI_ST_OK);

    /* hub alive: click does not toggle locally */
    g_fake.inputs[0] = true; fake_run(&g_fake, &g_node, 50);
    g_fake.inputs[0] = false; fake_run(&g_fake, &g_node, 50);
    CHECK(!g_fake.outputs[4]);

    /* hub silent for > 3 heartbeats -> waking + fallback */
    fake_run(&g_fake, &g_node, 100000);
    CHECK_EQ(g_node.state, DOMI_STATE_WAKING);
    g_fake.inputs[0] = true; fake_run(&g_fake, &g_node, 50);
    g_fake.inputs[0] = false; fake_run(&g_fake, &g_node, 50);
    CHECK(g_fake.outputs[4]);
}

static void test_errlog_wraps(void)
{
    boot_and_pair(&RELAY_DESC);
    domi_errlog_clear(&g_node);
    for (int i = 0; i < 60; i++) {
        g_fake.now += 20000;
        domi_errlog_add(&g_node, (uint8_t)(i + 1));
    }
    CHECK_EQ(g_node.el_count, 50);
    uint8_t code; uint64_t ts;
    CHECK(domi_errlog_get(&g_node, 0, &code, &ts));
    CHECK_EQ(code, 11);
    CHECK(domi_errlog_get(&g_node, 49, &code, &ts));
    CHECK_EQ(code, 60);
    /* survives reboot */
    domi_errlog_init(&g_node);
    CHECK_EQ(g_node.el_count, 50);
    /* rate limit of identical codes */
    domi_errlog_clear(&g_node);
    domi_errlog_add(&g_node, 5);
    domi_errlog_add(&g_node, 5);
    CHECK_EQ(g_node.el_count, 1);
}

static void test_nvm_corruption(void)
{
    boot_and_pair(&RELAY_DESC);
    g_fake.nvm[DOMI_NVM_PROFILE + 10] ^= 0xFF;
    domi_node_init(&g_node, &RELAY_DESC, &FAKE_HAL, &g_fake, g_parsers);
    CHECK_EQ(g_node.state, DOMI_STATE_PAIRING); /* defaults: unpaired */
    uint8_t code; uint64_t ts; bool found = false;
    for (uint8_t i = 0; domi_errlog_get(&g_node, i, &code, &ts); i++) found |= code == DOMI_ERR_NVM_CORRUPTED;
    CHECK(found);
}

static void test_maintenance_and_unknown(void)
{
    boot_and_pair(&RELAY_DESC);
    uint8_t m[2] = {DOMI_P_OPERATIONAL_MODE, DOMI_MODE_MAINTENANCE};
    hub_cmd(DOMI_CMD_SET_PARAM, m, 2);
    uint8_t on[2] = {0, 1};
    hub_cmd(DOMI_CMD_SET_IO, on, 2);
    fake_run(&g_fake, &g_node, 10);
    CHECK(last_result() && last_result()->data[0] == DOMI_ST_DENIED);
    hub_cmd(0x77, NULL, 0);
    fake_run(&g_fake, &g_node, 10);
    CHECK(last_result() && last_result()->data[0] == DOMI_ST_UNKNOWN_CMD);
    uint8_t p = DOMI_P_FW_VERSION;
    hub_cmd(DOMI_CMD_GET_PARAM, &p, 1);
    fake_run(&g_fake, &g_node, 10);
    const domi_frame_t *r = last_result();
    CHECK(r && r->data[0] == DOMI_ST_OK && r->data[2] == DOMI_P_FW_VERSION && domi_get_u32(&r->data[3]) == DOMI_VERSION(1, 2, 3));
}

static void test_forwarding(void)
{
    fake_init(&g_fake);
    domi_node_init(&g_node, &ROUTER_DESC, &FAKE_HAL, &g_fake, g_parsers);
    /* pair the router itself */
    fake_run(&g_fake, &g_node, 20);
    const domi_frame_t *pr = fake_find(&g_fake, DOMI_CMD_PAIRING, 0);
    CHECK(pr != NULL);
    if (!pr) return;
    uint8_t ack[9];
    memcpy(ack, pr->data, 4);
    domi_put_u16(&ack[4], HUB); domi_put_u16(&ack[6], DEV); ack[8] = 1;
    domi_frame_t f;
    domi_frame_init(&f, HUB, DOMI_ADDR_PAIRING, 0xFF, 0, 0, DOMI_CMD_ACK_PAIR);
    domi_frame_append(&f, ack, 9);
    fake_inject(&g_fake, 0, &f);
    fake_run(&g_fake, &g_node, 20);
    CHECK_EQ(g_node.state, DOMI_STATE_READY);
    fake_clear(&g_fake);

    /* key below on link 1 sends a pairing broadcast -> relayed up */
    domi_frame_init(&f, DOMI_ADDR_PAIRING, DOMI_ADDR_BROADCAST, 0xFF, 0, 0, DOMI_CMD_PAIRING);
    domi_frame_append_u32(&f, 0xCAFE);
    fake_inject(&g_fake, 1, &f);
    fake_run(&g_fake, &g_node, 20);
    CHECK(fake_find(&g_fake, DOMI_CMD_PAIRING, 0) != NULL);
    /* hub acks to 0xFFFE -> flooded down */
    domi_frame_init(&f, HUB, DOMI_ADDR_PAIRING, 0xFF, 0, 0, DOMI_CMD_ACK_PAIR);
    domi_frame_append_u32(&f, 0xCAFE);
    fake_inject(&g_fake, 0, &f);
    fake_run(&g_fake, &g_node, 20);
    CHECK(fake_find(&g_fake, DOMI_CMD_ACK_PAIR, 1) != NULL);
    /* key (0x0200) reports; route learned; hub command for 0x0200 goes to link 1 only */
    domi_frame_init(&f, 0x0200, HUB, 1, 0, 0, DOMI_CMD_READY);
    fake_inject(&g_fake, 1, &f);
    fake_run(&g_fake, &g_node, 20);
    CHECK(fake_find(&g_fake, DOMI_CMD_READY, 0) != NULL);
    domi_frame_init(&f, HUB, 0x0200, 1, 9, DOMI_CTL_ACK_REQ, DOMI_CMD_SET_LED);
    fake_inject(&g_fake, 0, &f);
    fake_run(&g_fake, &g_node, 20);
    CHECK(fake_find(&g_fake, DOMI_CMD_SET_LED, 1) != NULL);
    /* the router itself must not answer a command for someone else */
    CHECK(fake_find(&g_fake, DOMI_CMD_RESULT, 0) == NULL || fake_find(&g_fake, DOMI_CMD_RESULT, 0)->src != DEV);
}

static void test_sensor_reports(void)
{
    boot_and_pair(&SENSE_DESC);
    fake_clear(&g_fake);
    g_fake.sensor_value[0] = 500;
    fake_run(&g_fake, &g_node, 1100);
    CHECK(fake_find(&g_fake, DOMI_CMD_SENSOR_REPORT, 0) != NULL);
    fake_run(&g_fake, &g_node, 1000); /* let unacknowledged retries finish */
    fake_clear(&g_fake);
    g_fake.sensor_value[0] = 503; /* below delta (10) */
    fake_run(&g_fake, &g_node, 1100);
    CHECK(fake_find(&g_fake, DOMI_CMD_SENSOR_REPORT, 0) == NULL);
    g_fake.sensor_value[1] = 1;   /* motion: any change */
    fake_run(&g_fake, &g_node, 1100);
    const domi_frame_t *r = fake_find(&g_fake, DOMI_CMD_SENSOR_REPORT, 0);
    CHECK(r && r->data[0] == 1 && r->data[1] == DOMI_SENSOR_MOTION && domi_get_u32(&r->data[3]) == 1);
}

static void test_firmware_update(void)
{
    boot_and_pair(&RELAY_DESC);
    uint8_t b[14] = {DOMI_FW_BEGIN};
    domi_put_u32(&b[1], 256); domi_put_u32(&b[5], 0x1234); domi_put_u32(&b[9], DOMI_VERSION(2, 0, 0));
    b[13] = DOMI_DEV_RELAY;
    hub_cmd(DOMI_CMD_FIRMWARE_UPDATE, b, 14);
    fake_run(&g_fake, &g_node, 10);
    CHECK(last_result() && last_result()->data[0] == DOMI_ST_OK);
    uint8_t c[5 + 128];
    memset(c, 0xAB, sizeof(c));
    c[0] = DOMI_FW_CHUNK;
    for (uint32_t off = 0; off < 256; off += 128) {
        domi_put_u32(&c[1], off);
        hub_cmd(DOMI_CMD_FIRMWARE_UPDATE, c, sizeof(c));
        fake_run(&g_fake, &g_node, 50);
        CHECK(last_result() && last_result()->data[0] == DOMI_ST_OK);
    }
    CHECK_EQ(g_fake.fw_bytes, 256);
    uint8_t e = DOMI_FW_END;
    hub_cmd(DOMI_CMD_FIRMWARE_UPDATE, &e, 1);
    fake_run(&g_fake, &g_node, 500);
    CHECK_EQ(g_fake.reboots, 1);
}

int main(void)
{
    RUN_TEST(test_crc_vectors);
    RUN_TEST(test_frame_roundtrip);
    RUN_TEST(test_frame_noise_and_resync);
    RUN_TEST(test_frame_corruption);
    RUN_TEST(test_parser_timeout);
    RUN_TEST(test_pairing_and_wake);
    RUN_TEST(test_wake_retries_without_reset);
    RUN_TEST(test_set_io_and_duplicate);
    RUN_TEST(test_interlock_and_auto_off);
    RUN_TEST(test_inputs_debounce_click);
    RUN_TEST(test_fallback_when_hub_lost);
    RUN_TEST(test_errlog_wraps);
    RUN_TEST(test_nvm_corruption);
    RUN_TEST(test_maintenance_and_unknown);
    RUN_TEST(test_forwarding);
    RUN_TEST(test_sensor_reports);
    RUN_TEST(test_firmware_update);
    return TEST_SUMMARY();
}
