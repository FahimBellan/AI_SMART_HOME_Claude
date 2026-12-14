/**
 * @file domi_node.c
 * @brief Device core: lifecycle, command handling, I/O, forwarding, fallback.
 *        Behaviour is specified in docs/02_Device_Core.md.
 */
#include "domi_node.h"
#include "domi_crc.h"
#include <string.h>

/* ======================================================================== */
/* Small helpers                                                            */
/* ======================================================================== */

static uint32_t now_ms(const domi_node_t *n) { return n->hal->millis(n->ctx); }
static bool elapsed(uint32_t now, uint32_t since, uint32_t ms) { return (uint32_t)(now - since) >= ms; }
static bool is_paired(const domi_node_t *n) { return n->prof.status == 1u && n->prof.device_id != DOMI_ADDR_NONE; }
static uint16_t my_addr(const domi_node_t *n) { return is_paired(n) ? n->prof.device_id : DOMI_ADDR_PAIRING; }
static uint64_t bit64(uint8_t i) { return ((uint64_t)1) << i; }

static void notify(domi_node_t *n, uint8_t what, uint32_t arg)
{
    if (n->hal->notify) {
        n->hal->notify(n->ctx, what, arg);
    }
}

static void set_state(domi_node_t *n, uint8_t st)
{
    if (n->state != st) {
        n->state = st;
        n->t_state = now_ms(n);
        n->attempts = 0;
        notify(n, DOMI_NOTIFY_STATE, st);
    }
}

uint64_t domi_node_unix_ms(const domi_node_t *n)
{
    if (!n->time_valid) {
        return 0;
    }
    return (uint64_t)((int64_t)n->hal->millis(n->ctx) + n->time_offset_ms);
}

static void time_sync(domi_node_t *n, uint64_t unix_ms)
{
    if (unix_ms == 0u) {
        return;
    }
    n->time_offset_ms = (int64_t)unix_ms - (int64_t)now_ms(n);
    n->time_valid = 1;
}

static uint8_t next_seq(domi_node_t *n)
{
    n->tx_seq = (uint8_t)(n->tx_seq == 255u ? 1u : n->tx_seq + 1u);
    return n->tx_seq;
}

/* ======================================================================== */
/* Transmit                                                                 */
/* ======================================================================== */

typedef struct { domi_node_t *n; uint8_t link; } wctx_t;

static void link_writer(void *ctx, const uint8_t *d, uint16_t len)
{
    wctx_t *w = (wctx_t *)ctx;
    w->n->hal->link_write(w->n->ctx, w->link, d, len);
}

static void send_on(domi_node_t *n, uint8_t link, const domi_frame_t *f)
{
    wctx_t w;
    w.n = n;
    w.link = link;
    (void)domi_frame_write(f, link_writer, &w);
}

/** Sends a frame towards the hub (uplink 0). */
static void send_up(domi_node_t *n, const domi_frame_t *f) { send_on(n, 0, f); }

static void begin_tx(domi_node_t *n, uint16_t dst, uint8_t seq, uint8_t flags, uint8_t cmd)
{
    const uint8_t tag = is_paired(n) ? n->prof.tag : DOMI_TAG_BROADCAST;
    domi_frame_init(&n->tx, my_addr(n), dst, tag, seq, flags, cmd);
}

/** Sends a RESULT reply for request @p req (on the link it came from). */
static void reply(domi_node_t *n, uint8_t link, const domi_frame_t *req, uint8_t status,
                  const uint8_t *data, uint16_t len)
{
    begin_tx(n, req->src, req->seq, DOMI_CTL_REPLY, DOMI_CMD_RESULT);
    domi_frame_append_u8(&n->tx, status);
    domi_frame_append_u8(&n->tx, req->cmd);
    if (data && len) {
        domi_frame_append(&n->tx, data, len);
    }
    send_on(n, link, &n->tx);
}

/**
 * Device-initiated message to the hub. Tracked messages (ACK_REQ) are kept in
 * a small pending table and resent up to DOMI_MAX_RETRIES times.
 */
static void send_event(domi_node_t *n, uint8_t cmd, const uint8_t *data, uint8_t len, bool tracked)
{
    if (!is_paired(n)) {
        return;
    }
    uint8_t seq = 0;
    if (tracked && len <= DOMI_PENDING_DATA) {
        domi_pending_t *slot = NULL;
        for (uint8_t i = 0; i < DOMI_PENDING_SLOTS; i++) {
            if (!n->pending[i].active) {
                slot = &n->pending[i];
                break;
            }
        }
        if (slot == NULL) {
            /* Table full: drop the oldest message (the newest state matters most). */
            slot = &n->pending[0];
            for (uint8_t i = 1; i < DOMI_PENDING_SLOTS; i++) {
                if ((int32_t)(n->pending[i].t_sent - slot->t_sent) < 0) {
                    slot = &n->pending[i];
                }
            }
        }
        seq = next_seq(n);
        slot->active = 1;
        slot->seq = seq;
        slot->tries = 0;
        slot->cmd = cmd;
        slot->len = len;
        slot->t_sent = now_ms(n);
        memcpy(slot->data, data, len);
    }
    begin_tx(n, n->prof.remote_id, seq, seq ? DOMI_CTL_ACK_REQ : 0u, cmd);
    domi_frame_append(&n->tx, data, len);
    send_up(n, &n->tx);
}

static void pending_service(domi_node_t *n)
{
    const uint32_t t = now_ms(n);
    for (uint8_t i = 0; i < DOMI_PENDING_SLOTS; i++) {
        domi_pending_t *p = &n->pending[i];
        if (!p->active || !elapsed(t, p->t_sent, DOMI_T_RETRY_MS)) {
            continue;
        }
        if (p->tries >= DOMI_MAX_RETRIES || n->state != DOMI_STATE_READY) {
            p->active = 0;
            if (n->state == DOMI_STATE_READY) {
                domi_errlog_add(n, DOMI_ERR_COMM_TIMEOUT);
            }
            continue;
        }
        p->tries++;
        p->t_sent = t;
        begin_tx(n, n->prof.remote_id, p->seq, DOMI_CTL_ACK_REQ, p->cmd);
        domi_frame_append(&n->tx, p->data, p->len);
        send_up(n, &n->tx);
    }
}

static void pending_ack(domi_node_t *n, uint8_t seq)
{
    for (uint8_t i = 0; i < DOMI_PENDING_SLOTS; i++) {
        if (n->pending[i].active && n->pending[i].seq == seq) {
            n->pending[i].active = 0;
        }
    }
}

/* ======================================================================== */
/* Errors                                                                   */
/* ======================================================================== */

void domi_node_error(domi_node_t *n, uint8_t code)
{
    uint8_t d[9];
    n->last_error = code;
    domi_errlog_add(n, code);
    notify(n, DOMI_NOTIFY_ERROR, code);
    if (n->state == DOMI_STATE_READY) {
        uint64_t ts = domi_node_unix_ms(n);
        d[0] = code;
        domi_put_u64(&d[1], ts);
        send_event(n, DOMI_CMD_ERROR_EVENT, d, sizeof(d), true);
    }
}

/* ======================================================================== */
/* Outputs                                                                  */
/* ======================================================================== */

static bool port_valid(const domi_node_t *n, uint8_t port)
{
    return port < n->desc->num_outputs && port < DOMI_MAX_OUTPUTS && (n->prof.ports_available & bit64(port));
}

static void hw_output(domi_node_t *n, uint8_t port, bool on)
{
    if (on) {
        n->outputs |= bit64(port);
    } else {
        n->outputs &= ~bit64(port);
    }
    if (n->hal->output_write) {
        n->hal->output_write(n->ctx, port, on);
    }
}

static int8_t interlock_partner(const domi_node_t *n, uint8_t port)
{
    for (uint8_t i = 0; i < DOMI_MAX_INTERLOCKS; i++) {
        if (n->prof.interlock[i][0] == port && n->prof.interlock[i][1] != 0xFFu) {
            return (int8_t)n->prof.interlock[i][1];
        }
        if (n->prof.interlock[i][1] == port && n->prof.interlock[i][0] != 0xFFu) {
            return (int8_t)n->prof.interlock[i][0];
        }
    }
    return -1;
}

static void schedule_pulse(domi_node_t *n, uint8_t port, uint8_t on_after, uint32_t delay_ms)
{
    uint8_t free_slot = 0xFF;
    for (uint8_t i = 0; i < DOMI_MAX_PULSES; i++) {
        if (n->pulse[i].port == port) {
            free_slot = i;
            break;
        }
        if (n->pulse[i].port == 0xFFu && free_slot == 0xFFu) {
            free_slot = i;
        }
    }
    if (free_slot == 0xFFu) {
        free_slot = 0; /* overwrite: last command wins */
    }
    n->pulse[free_slot].port = port;
    n->pulse[free_slot].on_after = on_after;
    n->pulse[free_slot].at = now_ms(n) + (delay_ms ? delay_ms : 1u);
}

static void cancel_pulse(domi_node_t *n, uint8_t port)
{
    for (uint8_t i = 0; i < DOMI_MAX_PULSES; i++) {
        if (n->pulse[i].port == port) {
            n->pulse[i].port = 0xFF;
        }
    }
}

static void arm_auto_off(domi_node_t *n, uint8_t port, bool on)
{
    for (uint8_t i = 0; i < DOMI_MAX_AUTO_OFF; i++) {
        if (n->prof.ao_port[i] == port && n->prof.ao_seconds[i]) {
            n->ao_deadline[i] = on ? ((uint32_t)(now_ms(n) + n->prof.ao_seconds[i] * 1000u) | 1u) : 0u;
        }
    }
}

/** Notify the hub about state changes it did not command itself. */
static void report_io(domi_node_t *n, uint64_t before, uint8_t source)
{
    uint8_t d[17];
    if (before == n->outputs) {
        return;
    }
    n->save_pending_mask |= before ^ n->outputs;
    n->t_output_changed = now_ms(n);
    if (source == DOMI_IO_SRC_COMMAND) {
        return; /* the RESULT reply carries the new state */
    }
    domi_put_u64(d, n->outputs);
    domi_put_u64(&d[8], before ^ n->outputs);
    d[16] = source;
    send_event(n, DOMI_CMD_IO_CHANGED, d, sizeof(d), true);
}

/**
 * Applies a state to one port, honouring maintenance mode and interlocks.
 * Interlocked pairs (e.g. blind up/down) are never on together: switching
 * one on switches the partner off first and waits DOMI_T_INTERLOCK_DEAD_MS.
 */
static uint8_t apply_output(domi_node_t *n, uint8_t port, uint8_t state)
{
    if (!port_valid(n, port)) {
        return DOMI_ST_PORT_UNAVAILABLE;
    }
    if (n->prof.op_mode == DOMI_MODE_MAINTENANCE) {
        return DOMI_ST_DENIED;
    }
    bool on;
    if (state == DOMI_IO_TOGGLE) {
        on = (n->outputs & bit64(port)) == 0u;
    } else if (state <= DOMI_IO_ON) {
        on = state == DOMI_IO_ON;
    } else {
        return DOMI_ST_INVALID_PARAM;
    }
    cancel_pulse(n, port);
    if (on) {
        const int8_t partner = interlock_partner(n, port);
        if (partner >= 0 && (n->outputs & bit64((uint8_t)partner))) {
            hw_output(n, (uint8_t)partner, false);
            arm_auto_off(n, (uint8_t)partner, false);
            schedule_pulse(n, port, 1, DOMI_T_INTERLOCK_DEAD_MS);
            return DOMI_ST_OK;
        }
    }
    hw_output(n, port, on);
    arm_auto_off(n, port, on);
    return DOMI_ST_OK;
}

bool domi_node_set_output(domi_node_t *n, uint8_t port, uint8_t state, uint8_t source)
{
    const uint64_t before = n->outputs;
    const uint8_t st = apply_output(n, port, state);
    report_io(n, before, source);
    return st == DOMI_ST_OK;
}

static void outputs_service(domi_node_t *n)
{
    const uint32_t t = now_ms(n);
    const uint64_t before = n->outputs;
    uint8_t source = DOMI_IO_SRC_TIMER;

    for (uint8_t i = 0; i < DOMI_MAX_PULSES; i++) {
        if (n->pulse[i].port != 0xFFu && (int32_t)(t - n->pulse[i].at) >= 0) {
            const uint8_t port = n->pulse[i].port;
            n->pulse[i].port = 0xFF;
            if (port_valid(n, port)) {
                hw_output(n, port, n->pulse[i].on_after != 0u);
                arm_auto_off(n, port, n->pulse[i].on_after != 0u);
            }
        }
    }
    for (uint8_t i = 0; i < DOMI_MAX_AUTO_OFF; i++) {
        if (n->ao_deadline[i] && (int32_t)(t - n->ao_deadline[i]) >= 0) {
            n->ao_deadline[i] = 0;
            if (port_valid(n, n->prof.ao_port[i])) {
                hw_output(n, n->prof.ao_port[i], false);
            }
        }
    }
    report_io(n, before, source);

    /* Deferred save of the output state (only when restore_last is enabled). */
    if (n->save_pending_mask && elapsed(t, n->t_output_changed, DOMI_T_STATE_SAVE_DELAY_MS)) {
        n->save_pending_mask = 0;
        if (n->prof.restore_last) {
            domi_store_outputs_save(n);
        }
    }
}

static void apply_boot_outputs(domi_node_t *n)
{
    uint64_t want = n->prof.port_defaults;
    uint64_t saved;
    if (n->prof.restore_last && domi_store_outputs_load(n, &saved)) {
        want = saved;
    }
    if (n->prof.op_mode == DOMI_MODE_MAINTENANCE) {
        want = 0;
    }
    for (uint8_t p = 0; p < n->desc->num_outputs && p < DOMI_MAX_OUTPUTS; p++) {
        hw_output(n, p, port_valid(n, p) && (want & bit64(p)));
    }
}

/* ======================================================================== */
/* Fallback bindings (hub unreachable)                                      */
/* ======================================================================== */

static bool fallback_active(const domi_node_t *n)
{
    return is_paired(n) && n->state != DOMI_STATE_READY;
}

static void fallback_execute(domi_node_t *n, uint16_t src, uint8_t input, uint8_t event)
{
    domi_fallback_t fb;
    const uint64_t before = n->outputs;
    for (uint8_t s = 0; s < DOMI_MAX_FALLBACK; s++) {
        if (!domi_store_fallback_get(n, s, &fb)) {
            continue;
        }
        if (fb.src == src && fb.input == input && fb.event == event) {
            const uint8_t st = fb.action == DOMI_FB_ON ? DOMI_IO_ON : (fb.action == DOMI_FB_OFF ? DOMI_IO_OFF : DOMI_IO_TOGGLE);
            (void)apply_output(n, fb.port, st);
        }
    }
    report_io(n, before, DOMI_IO_SRC_FALLBACK);
}

/* ======================================================================== */
/* Inputs and LEDs                                                          */
/* ======================================================================== */

static void input_event(domi_node_t *n, uint8_t idx, uint8_t ev)
{
    uint8_t d[3];
    d[0] = idx;
    d[1] = ev;
    d[2] = 1;
    if (fallback_active(n)) {
        fallback_execute(n, n->prof.device_id, idx, ev);
    }
    /* Keys always report (a relay upstream may run fallback for us); tracked only when the hub is alive. */
    if (ev != DOMI_EV_PRESS && ev != DOMI_EV_RELEASE) {
        send_event(n, DOMI_CMD_INPUT_EVENT, d, sizeof(d), n->state == DOMI_STATE_READY);
    }
}

static void inputs_service(domi_node_t *n)
{
    if (!n->hal->input_read) {
        return;
    }
    const uint32_t t = now_ms(n);
    const uint8_t cnt = n->desc->num_inputs < DOMI_MAX_INPUTS ? n->desc->num_inputs : DOMI_MAX_INPUTS;
    for (uint8_t i = 0; i < cnt; i++) {
        const uint16_t b = (uint16_t)(1u << i);
        const bool raw = n->hal->input_read(n->ctx, i);
        if (raw != ((n->in_raw & b) != 0u)) {
            n->in_raw ^= b;
            n->in_t_change[i] = t;
            continue;
        }
        const bool stable = (n->in_stable & b) != 0u;
        if (raw != stable && elapsed(t, n->in_t_change[i], DOMI_T_DEBOUNCE_MS)) {
            n->in_stable ^= b;
            if (raw) {
                n->in_t_press[i] = t;
                n->in_long_sent &= (uint16_t)~b;
                input_event(n, i, DOMI_EV_PRESS);
            } else {
                input_event(n, i, DOMI_EV_RELEASE);
                if (!(n->in_long_sent & b)) {
                    input_event(n, i, DOMI_EV_CLICK);
                }
            }
        }
        if ((n->in_stable & b) && !(n->in_long_sent & b) &&
            elapsed(t, n->in_t_press[i], n->prof.long_press_ms ? n->prof.long_press_ms : 800u)) {
            n->in_long_sent |= b;
            input_event(n, i, DOMI_EV_LONG_PRESS);
        }
    }
}

static void leds_service(domi_node_t *n)
{
    if (!n->hal->led_write || n->desc->num_leds == 0u) {
        return;
    }
    const uint32_t t = now_ms(n);
    if (!elapsed(t, n->t_led, DOMI_T_LED_BLINK_MS)) {
        return;
    }
    n->t_led = t;
    n->led_phase ^= 1u;
    for (uint8_t i = 0; i < n->desc->num_leds && i < DOMI_MAX_LEDS; i++) {
        const uint16_t b = (uint16_t)(1u << i);
        if (n->led_blink & b) {
            n->hal->led_write(n->ctx, i, n->led_phase != 0u);
        }
    }
}

static void set_led(domi_node_t *n, uint8_t idx, uint8_t mode)
{
    const uint16_t b = (uint16_t)(1u << idx);
    n->led_blink &= (uint16_t)~b;
    n->led_on &= (uint16_t)~b;
    if (mode == 2u) {
        n->led_blink |= b;
    } else if (mode == 1u) {
        n->led_on |= b;
    }
    if (n->hal->led_write) {
        n->hal->led_write(n->ctx, idx, mode != 0u);
    }
}

/* ======================================================================== */
/* Sensors                                                                  */
/* ======================================================================== */

static void sensors_service(domi_node_t *n)
{
    if (!n->hal->sensor_read || n->desc->num_sensors == 0u || n->state != DOMI_STATE_READY) {
        return;
    }
    const uint32_t t = now_ms(n);
    if (!elapsed(t, n->t_sensor_poll, DOMI_T_SENSOR_POLL_MS)) {
        return;
    }
    n->t_sensor_poll = t;
    const bool periodic = elapsed(t, n->t_sensor_report, (uint32_t)n->prof.sensor_interval_s * 1000ul);
    uint8_t d[DOMI_PENDING_DATA];
    uint8_t len = 0;
    for (uint8_t i = 0; i < n->desc->num_sensors && i < DOMI_MAX_SENSORS; i++) {
        domi_sensor_sample_t s;
        if (!n->hal->sensor_read(n->ctx, i, &s)) {
            continue;
        }
        const uint8_t b = (uint8_t)(1u << i);
        int32_t diff = s.value - n->sensor_last[i];
        if (diff < 0) {
            diff = -diff;
        }
        const bool binary = s.kind == DOMI_SENSOR_MOTION || s.kind == DOMI_SENSOR_CONTACT;
        const bool changed = !(n->sensor_valid & b) || (binary ? diff != 0 : diff >= n->prof.sensor_delta);
        if (!(changed || periodic)) {
            continue;
        }
        if (len + 7u > sizeof(d)) {
            send_event(n, DOMI_CMD_SENSOR_REPORT, d, len, true);
            len = 0;
        }
        d[len++] = i;
        d[len++] = s.kind;
        d[len++] = (uint8_t)s.scale;
        domi_put_u32(&d[len], (uint32_t)s.value);
        len = (uint8_t)(len + 4u);
        n->sensor_last[i] = s.value;
        n->sensor_valid |= b;
    }
    if (len) {
        send_event(n, DOMI_CMD_SENSOR_REPORT, d, len, true);
    }
    if (periodic) {
        n->t_sensor_report = t;
    }
}

/* ======================================================================== */
/* Info / diagnostics payloads                                              */
/* ======================================================================== */

static uint16_t build_info(const domi_node_t *n, uint8_t *d)
{
    const char *pn = n->desc->part_number ? n->desc->part_number : "";
    d[0] = n->desc->device_type;
    d[1] = n->desc->hw_rev;
    domi_put_u32(&d[2], n->desc->fw_version);
    domi_put_u32(&d[6], n->serial);
    d[10] = n->desc->num_outputs;
    d[11] = n->desc->num_inputs;
    d[12] = n->desc->num_leds;
    d[13] = n->desc->num_sensors;
    memset(&d[14], 0, DOMI_PN_LEN);
    for (uint8_t i = 0; i < DOMI_PN_LEN && pn[i]; i++) {
        d[14 + i] = (uint8_t)pn[i];
    }
    domi_put_u32(&d[30], DOMI_CORE_VERSION);
    domi_put_u32(&d[34], now_ms(n) / 1000u);
    return DOMI_INFO_SIZE;
}

static uint16_t build_diag(domi_node_t *n, uint8_t *d)
{
    uint16_t crc_err = 0, fmt_err = 0, ok = 0;
    for (uint8_t l = 0; l < n->desc->num_links; l++) {
        crc_err = (uint16_t)(crc_err + n->parsers[l].cnt_crc_err);
        fmt_err = (uint16_t)(fmt_err + n->parsers[l].cnt_fmt_err);
        ok = (uint16_t)(ok + n->parsers[l].cnt_ok);
    }
    domi_put_u32(&d[0], now_ms(n) / 1000u);
    d[4] = n->state;
    d[5] = n->prof.op_mode;
    domi_put_u64(&d[6], n->outputs);
    domi_put_u16(&d[14], n->hal->free_ram ? n->hal->free_ram(n->ctx) : 0u);
    domi_put_u16(&d[16], (uint16_t)(n->hal->temperature_dC ? n->hal->temperature_dC(n->ctx) : INT16_MIN));
    d[18] = n->hal->reset_reason ? n->hal->reset_reason(n->ctx) : 0u;
    domi_put_u16(&d[19], ok);
    domi_put_u16(&d[21], crc_err);
    domi_put_u16(&d[23], fmt_err);
    d[25] = n->el_count;
    d[26] = n->last_error;
    domi_put_u16(&d[27], n->hub_lost_count);
    domi_put_u16(&d[29], n->fwd_frames);
    d[31] = n->desc->num_links;
    domi_put_u16(&d[32], n->in_stable);
    return 34;
}

/* ======================================================================== */
/* Parameters                                                               */
/* ======================================================================== */

static uint8_t get_param(domi_node_t *n, uint8_t id, uint8_t *d, uint16_t *len)
{
    domi_profile_t *p = &n->prof;
    switch (id) {
    case DOMI_P_DEVICE_NAME: memcpy(d, p->name, DOMI_NAME_LEN); *len = DOMI_NAME_LEN; break;
    case DOMI_P_DEVICE_PN: {
        uint8_t info[DOMI_INFO_SIZE];
        build_info(n, info);
        memcpy(d, &info[14], DOMI_PN_LEN);
        *len = DOMI_PN_LEN;
        break;
    }
    case DOMI_P_FW_VERSION: domi_put_u32(d, n->desc->fw_version); *len = 4; break;
    case DOMI_P_DEVICE_ID: domi_put_u16(d, p->device_id); *len = 2; break;
    case DOMI_P_PORTS_AVAILABLE: domi_put_u64(d, p->ports_available); *len = 8; break;
    case DOMI_P_PORT_DEFAULTS: domi_put_u64(d, p->port_defaults); *len = 8; break;
    case DOMI_P_DEVICE_STATUS: d[0] = p->status; *len = 1; break;
    case DOMI_P_REMOTE_SIDE_ID: domi_put_u16(d, p->remote_id); *len = 2; break;
    case DOMI_P_PAIRING_RETRY: d[0] = p->pairing_retry; *len = 1; break;
    case DOMI_P_LAST_PAIRING_TS: domi_put_u64(d, p->last_pair_ts); *len = 8; break;
    case DOMI_P_ERROR_LOG_ADDR: domi_put_u16(d, (uint16_t)(n->desc->nvm_base + DOMI_NVM_ERRLOG)); *len = 2; break;
    case DOMI_P_OPERATIONAL_MODE: d[0] = p->op_mode; *len = 1; break;
    case DOMI_P_TAG: d[0] = p->tag; *len = 1; break;
    case DOMI_P_FIRST_BOOT: d[0] = p->first_boot; *len = 1; break;
    case DOMI_P_HEARTBEAT_S: domi_put_u16(d, p->hb_interval_s); *len = 2; break;
    case DOMI_P_RESTORE_LAST: d[0] = p->restore_last; *len = 1; break;
    case DOMI_P_INTERLOCKS: memcpy(d, p->interlock, sizeof(p->interlock)); *len = sizeof(p->interlock); break;
    case DOMI_P_AUTO_OFF:
        for (uint8_t i = 0; i < DOMI_MAX_AUTO_OFF; i++) {
            d[i * 5u] = p->ao_port[i];
            domi_put_u32(&d[i * 5u + 1u], p->ao_seconds[i]);
        }
        *len = DOMI_MAX_AUTO_OFF * 5u;
        break;
    case DOMI_P_LONG_PRESS_MS: domi_put_u16(d, p->long_press_ms); *len = 2; break;
    case DOMI_P_SENSOR_INTERVAL_S: domi_put_u16(d, p->sensor_interval_s); *len = 2; break;
    case DOMI_P_SENSOR_DELTA: domi_put_u32(d, (uint32_t)p->sensor_delta); *len = 4; break;
    case DOMI_P_HW_REV: d[0] = n->desc->hw_rev; *len = 1; break;
    case DOMI_P_DEVICE_TYPE: d[0] = n->desc->device_type; *len = 1; break;
    case DOMI_P_SERIAL: domi_put_u32(d, n->serial); *len = 4; break;
    default: return DOMI_ST_INVALID_PARAM;
    }
    return DOMI_ST_OK;
}

static uint8_t set_param(domi_node_t *n, uint8_t id, const uint8_t *v, uint16_t len)
{
    domi_profile_t *p = &n->prof;
    switch (id) {
    case DOMI_P_DEVICE_NAME:
        if (len > DOMI_NAME_LEN) return DOMI_ST_INVALID_PARAM;
        memset(p->name, 0, DOMI_NAME_LEN);
        memcpy(p->name, v, len);
        break;
    case DOMI_P_PORTS_AVAILABLE:
        if (len != 8) return DOMI_ST_INVALID_PARAM;
        p->ports_available = domi_get_u64(v);
        break;
    case DOMI_P_PORT_DEFAULTS:
        if (len != 8) return DOMI_ST_INVALID_PARAM;
        p->port_defaults = domi_get_u64(v);
        break;
    case DOMI_P_PAIRING_RETRY:
        if (len != 1 || v[0] == 0u) return DOMI_ST_INVALID_PARAM;
        p->pairing_retry = v[0];
        break;
    case DOMI_P_OPERATIONAL_MODE:
        if (len != 1) return DOMI_ST_INVALID_PARAM;
        if (v[0] > DOMI_MODE_DIAGNOSTIC) {
            domi_node_error(n, DOMI_ERR_OPERATIONAL_MODE_INVALID);
            return DOMI_ST_INVALID_PARAM;
        }
        p->op_mode = v[0];
        if (p->op_mode == DOMI_MODE_MAINTENANCE) {
            const uint64_t before = n->outputs;
            for (uint8_t i = 0; i < n->desc->num_outputs && i < DOMI_MAX_OUTPUTS; i++) {
                hw_output(n, i, false);
            }
            report_io(n, before, DOMI_IO_SRC_LOCAL);
        }
        break;
    case DOMI_P_TAG:
        if (len != 1 || v[0] == DOMI_TAG_BROADCAST) return DOMI_ST_INVALID_PARAM;
        p->tag = v[0];
        break;
    case DOMI_P_HEARTBEAT_S: {
        if (len != 2) return DOMI_ST_INVALID_PARAM;
        const uint16_t s = domi_get_u16(v);
        if (s < 5u || s > 3600u) return DOMI_ST_INVALID_PARAM;
        p->hb_interval_s = s;
        break;
    }
    case DOMI_P_RESTORE_LAST:
        if (len != 1 || v[0] > 1u) return DOMI_ST_INVALID_PARAM;
        p->restore_last = v[0];
        if (p->restore_last) domi_store_outputs_save(n);
        break;
    case DOMI_P_INTERLOCKS:
        if (len != sizeof(p->interlock)) return DOMI_ST_INVALID_PARAM;
        memcpy(p->interlock, v, sizeof(p->interlock));
        break;
    case DOMI_P_AUTO_OFF:
        if (len != DOMI_MAX_AUTO_OFF * 5u) return DOMI_ST_INVALID_PARAM;
        for (uint8_t i = 0; i < DOMI_MAX_AUTO_OFF; i++) {
            p->ao_port[i] = v[i * 5u];
            p->ao_seconds[i] = domi_get_u32(&v[i * 5u + 1u]);
            n->ao_deadline[i] = 0;
        }
        break;
    case DOMI_P_LONG_PRESS_MS:
        if (len != 2 || domi_get_u16(v) < 200u) return DOMI_ST_INVALID_PARAM;
        p->long_press_ms = domi_get_u16(v);
        break;
    case DOMI_P_SENSOR_INTERVAL_S:
        if (len != 2 || domi_get_u16(v) < 1u) return DOMI_ST_INVALID_PARAM;
        p->sensor_interval_s = domi_get_u16(v);
        break;
    case DOMI_P_SENSOR_DELTA:
        if (len != 4) return DOMI_ST_INVALID_PARAM;
        p->sensor_delta = (int32_t)domi_get_u32(v);
        break;
    default:
        /* unknown or read-only */
        domi_node_error(n, DOMI_ERR_INVALID_PARAM);
        return DOMI_ST_INVALID_PARAM;
    }
    return domi_store_save(n) ? DOMI_ST_OK : DOMI_ST_FLASH_ERROR;
}

/* ======================================================================== */
/* Lifecycle                                                                */
/* ======================================================================== */

static void send_lifecycle(domi_node_t *n, uint8_t cmd)
{
    uint8_t d[5 + DOMI_INFO_SIZE];
    uint16_t len = 0;
    if (cmd == DOMI_CMD_PAIRING) {
        domi_frame_init(&n->tx, DOMI_ADDR_PAIRING, DOMI_ADDR_BROADCAST, DOMI_TAG_BROADCAST, 0, 0, cmd);
        domi_put_u32(d, n->temp_id);
        len = 4;
    } else {
        begin_tx(n, n->prof.remote_id, next_seq(n), DOMI_CTL_ACK_REQ, cmd);
        if (cmd == DOMI_CMD_WAKE_UP) {
            d[0] = n->last_error;
            len = 1;
        } else if (cmd == DOMI_CMD_HEARTBEAT) {
            domi_put_u32(d, now_ms(n) / 1000u);
            d[4] = n->state;
            domi_frame_append(&n->tx, d, 5);
            domi_frame_append_u8(&n->tx, n->el_count);
            send_up(n, &n->tx);
            n->t_last_tx = now_ms(n);
            return;
        }
    }
    if (cmd == DOMI_CMD_PAIRING || cmd == DOMI_CMD_WAKE_UP) {
        len = (uint16_t)(len + build_info(n, &d[len]));
    }
    domi_frame_append(&n->tx, d, len);
    send_up(n, &n->tx);
    n->t_last_tx = now_ms(n);
}

static void enter_waking(domi_node_t *n, bool hub_lost)
{
    if (hub_lost && !n->hub_lost) {
        n->hub_lost_count++;
        domi_node_error(n, DOMI_ERR_HEARTBEAT_LOST);
    }
    n->hub_lost = 1;
    n->wake_alarm_logged = 0;
    set_state(n, DOMI_STATE_WAKING);
    send_lifecycle(n, DOMI_CMD_WAKE_UP);
}

static void enter_ready(domi_node_t *n)
{
    n->hub_lost = 0;
    n->t_last_hub_rx = now_ms(n);
    set_state(n, DOMI_STATE_READY);
    begin_tx(n, n->prof.remote_id, 0, 0, DOMI_CMD_READY);
    send_up(n, &n->tx);
    n->t_last_tx = now_ms(n);
    /* Tell the hub the real output state (it may have changed while offline). */
    uint8_t d[17];
    domi_put_u64(d, n->outputs);
    domi_put_u64(&d[8], n->outputs);
    d[16] = DOMI_IO_SRC_BOOT;
    if (n->desc->num_outputs) {
        send_event(n, DOMI_CMD_IO_CHANGED, d, sizeof(d), true);
    }
}

static void enter_pairing(domi_node_t *n)
{
    n->temp_id = n->hal->random32(n->ctx) | 1u;
    n->pair_fail_logged = 0;
    set_state(n, DOMI_STATE_PAIRING);
    notify(n, DOMI_NOTIFY_UNPAIRED, 0);
}

void domi_node_factory_reset(domi_node_t *n)
{
    domi_store_defaults(n);
    (void)domi_store_save(n);
    for (uint8_t s = 0; s < DOMI_MAX_FALLBACK; s++) {
        (void)domi_store_fallback_set(n, s, NULL);
    }
    apply_boot_outputs(n);
    enter_pairing(n);
}

void domi_node_uplink_down(domi_node_t *n)
{
    if (is_paired(n) && n->state == DOMI_STATE_READY) {
        enter_waking(n, true); /* hub lost now: fallback bindings take over */
    }
}

void domi_node_uplink_up(domi_node_t *n)
{
    if (is_paired(n) && n->state != DOMI_STATE_FW_UPDATE) {
        enter_waking(n, false);
    }
}

static void lifecycle_service(domi_node_t *n)
{
    const uint32_t t = now_ms(n);
    switch (n->state) {
    case DOMI_STATE_PAIRING: {
        const bool fast = n->attempts < n->prof.pairing_retry;
        if (n->attempts == 0u || elapsed(t, n->t_last_tx, fast ? DOMI_T_PAIR_FAST_MS : DOMI_T_PAIR_SLOW_MS)) {
            if (!fast && !n->pair_fail_logged) {
                n->pair_fail_logged = 1;
                domi_errlog_add(n, DOMI_ERR_PAIRING_FAILED);
            }
            if (n->attempts < 0xFFFFu) n->attempts++;
            send_lifecycle(n, DOMI_CMD_PAIRING);
        }
        break;
    }
    case DOMI_STATE_WAKING: {
        const bool fast = n->attempts < DOMI_WAKE_FAST_TRIES;
        if (elapsed(t, n->t_last_tx, fast ? DOMI_T_WAKE_FAST_MS : DOMI_T_WAKE_SLOW_MS)) {
            if (n->attempts < 0xFFFFu) n->attempts++;
            send_lifecycle(n, DOMI_CMD_WAKE_UP);
        }
        if (!n->wake_alarm_logged && elapsed(t, n->t_state, DOMI_T_WAKE_ALARM_MS)) {
            /* Original design factory-reset here; we keep the pairing so a long hub
             * outage never wipes the installation. See docs/11_Decisions.md (D7). */
            n->wake_alarm_logged = 1;
            domi_errlog_add(n, DOMI_ERR_MAIN_UNIT_NOT_RESPONDING);
        }
        break;
    }
    case DOMI_STATE_READY: {
        const uint32_t hb = (n->prof.op_mode == DOMI_MODE_DIAGNOSTIC ? 5u : n->prof.hb_interval_s) * 1000ul;
        if (elapsed(t, n->t_last_tx, hb)) {
            send_lifecycle(n, DOMI_CMD_HEARTBEAT);
        }
        if (elapsed(t, n->t_last_hub_rx, hb * 3u + 5000u)) {
            enter_waking(n, true);
        }
        break;
    }
    default:
        break;
    }
}

/* ======================================================================== */
/* Firmware update                                                          */
/* ======================================================================== */

static uint8_t handle_fw(domi_node_t *n, const domi_frame_t *f)
{
    const domi_hal_t *h = n->hal;
    if (f->len < 1u) return DOMI_ST_INVALID_PARAM;
    if (!h->fw_begin || !h->fw_write || !h->fw_finish) return DOMI_ST_NOT_SUPPORTED;
    switch (f->data[0]) {
    case DOMI_FW_BEGIN: {
        if (f->len < 14u) return DOMI_ST_INVALID_PARAM;
        if (f->data[13] != n->desc->device_type) return DOMI_ST_INVALID_PARAM;
        n->fw_size = domi_get_u32(&f->data[1]);
        n->fw_crc = domi_get_u32(&f->data[5]);
        n->fw_received = 0;
        const uint8_t st = h->fw_begin(n->ctx, n->fw_size, domi_get_u32(&f->data[9]));
        if (st == DOMI_ST_OK) set_state(n, DOMI_STATE_FW_UPDATE);
        return st;
    }
    case DOMI_FW_CHUNK: {
        if (n->state != DOMI_STATE_FW_UPDATE || f->len < 5u) return DOMI_ST_DENIED;
        const uint32_t off = domi_get_u32(&f->data[1]);
        const uint16_t len = (uint16_t)(f->len - 5u);
        if (off == n->fw_received - len && off + len == n->fw_received) {
            return DOMI_ST_OK; /* duplicate chunk after a lost reply */
        }
        if (off != n->fw_received || off + len > n->fw_size) return DOMI_ST_INVALID_PARAM;
        const uint8_t st = h->fw_write(n->ctx, off, &f->data[5], len);
        if (st == DOMI_ST_OK) n->fw_received += len;
        return st;
    }
    case DOMI_FW_END: {
        if (n->state != DOMI_STATE_FW_UPDATE || n->fw_received != n->fw_size) return DOMI_ST_DENIED;
        const uint8_t st = h->fw_finish(n->ctx, n->fw_crc);
        if (st == DOMI_ST_OK) {
            n->reboot_pending = 1;
            n->t_reboot = now_ms(n);
        } else {
            domi_node_error(n, DOMI_ERR_FIRMWARE_UPDATE_FAILED);
            set_state(n, DOMI_STATE_READY);
        }
        return st;
    }
    case DOMI_FW_ABORT:
        if (h->fw_abort) h->fw_abort(n->ctx);
        if (n->state == DOMI_STATE_FW_UPDATE) set_state(n, DOMI_STATE_READY);
        return DOMI_ST_OK;
    default:
        return DOMI_ST_INVALID_PARAM;
    }
}

/* ======================================================================== */
/* Command dispatch                                                         */
/* ======================================================================== */

static void handle_result(domi_node_t *n, const domi_frame_t *f)
{
    if (f->len < 2u) return;
    const uint8_t status = f->data[0];
    const uint8_t req = f->data[1];
    pending_ack(n, f->seq);
    if (req == DOMI_CMD_WAKE_UP) {
        if (status == DOMI_ST_OK) {
            if (f->len >= 10u) time_sync(n, domi_get_u64(&f->data[2]));
            enter_ready(n);
        } else if (status == DOMI_ST_DENIED) {
            /* The hub no longer knows this device (removed by the user): pair again. */
            domi_node_factory_reset(n);
        }
    } else if (req == DOMI_CMD_HEARTBEAT && status == DOMI_ST_DENIED) {
        domi_node_factory_reset(n);
    }
}

static void handle_ack_pair(domi_node_t *n, uint8_t link, const domi_frame_t *f)
{
    if (n->state != DOMI_STATE_PAIRING || f->len < 9u || domi_get_u32(&f->data[0]) != n->temp_id) {
        return;
    }
    const uint16_t hub = domi_get_u16(&f->data[4]);
    const uint16_t id = domi_get_u16(&f->data[6]);
    if (id < DOMI_ADDR_DEVICE_FIRST || id > DOMI_ADDR_DEVICE_LAST || hub == DOMI_ADDR_NONE) {
        domi_node_error(n, DOMI_ERR_PAIRING_FAILED);
        return;
    }
    n->prof.remote_id = hub;
    n->prof.device_id = id;
    n->prof.tag = f->data[8];
    n->prof.status = 1;
    if (f->len >= 17u) {
        time_sync(n, domi_get_u64(&f->data[9]));
    }
    n->prof.last_pair_ts = domi_node_unix_ms(n);
    const bool ok = domi_store_save(n);
    domi_frame_t req = *f;
    req.src = hub; /* reply to the hub from our new address */
    reply(n, link, &req, ok ? DOMI_ST_OK : DOMI_ST_FLASH_ERROR, NULL, 0);
    notify(n, DOMI_NOTIFY_PAIRED, id);
    enter_ready(n);
}

static void handle_command(domi_node_t *n, uint8_t link, const domi_frame_t *f)
{
    uint8_t d[DOMI_MAX_DATA < 200u ? DOMI_MAX_DATA : 200u];
    uint16_t len = 0;
    uint8_t st = DOMI_ST_OK;
    const bool from_hub = f->src == n->prof.remote_id;

    if (f->cmd == DOMI_CMD_RESULT) {
        if (from_hub) handle_result(n, f);
        return;
    }
    if (f->cmd == DOMI_CMD_ACK_PAIR) {
        handle_ack_pair(n, link, f);
        return;
    }
    if (!is_paired(n)) {
        return; /* an unpaired device only listens for ACK_PAIR */
    }
    if (!from_hub) {
        if (f->dst != DOMI_ADDR_BROADCAST && (f->ctl & DOMI_CTL_ACK_REQ)) {
            reply(n, link, f, DOMI_ST_DENIED, NULL, 0);
        }
        return;
    }
    if (f->tag != n->prof.tag && f->tag != DOMI_TAG_BROADCAST) {
        domi_node_error(n, DOMI_ERR_TAG_MISMATCH);
        return;
    }

    n->t_last_hub_rx = now_ms(n);
    if (n->state == DOMI_STATE_WAKING && f->cmd != DOMI_CMD_TIME_SYNC) {
        /* The hub is talking to us again: complete the handshake quickly. */
        send_lifecycle(n, DOMI_CMD_WAKE_UP);
    }

    /* Duplicate request (our reply was lost): answer, but never execute twice. */
    if (f->seq != 0u && f->seq == n->hub_last_seq && !elapsed(now_ms(n), n->hub_last_seq_t, DOMI_T_DUP_WINDOW_MS)) {
        if (f->cmd == DOMI_CMD_SET_IO || f->cmd == DOMI_CMD_SET_ALL_IO || f->cmd == DOMI_CMD_PULSE_IO) {
            domi_put_u64(d, n->outputs);
            reply(n, link, f, DOMI_ST_OK, d, 8);
            return;
        }
    }
    if (f->seq != 0u) {
        n->hub_last_seq = f->seq;
        n->hub_last_seq_t = now_ms(n);
    }

    const uint64_t before = n->outputs;
    switch (f->cmd) {
    case DOMI_CMD_PING:
        if (f->len == 1u && f->data[0] == 0x1Du) notify(n, DOMI_NOTIFY_IDENTIFY, 0);
        len = f->len < sizeof(d) ? f->len : (uint16_t)sizeof(d);
        memcpy(d, f->data, len);
        break;
    case DOMI_CMD_GET_INFO:
        len = build_info(n, d);
        memcpy(&d[len], n->prof.name, DOMI_NAME_LEN);
        len = (uint16_t)(len + DOMI_NAME_LEN);
        break;
    case DOMI_CMD_DIAGNOSTICS:
        len = build_diag(n, d);
        break;
    case DOMI_CMD_SET_PARAM:
        st = f->len >= 1u ? set_param(n, f->data[0], &f->data[1], (uint16_t)(f->len - 1u)) : DOMI_ST_INVALID_PARAM;
        break;
    case DOMI_CMD_GET_PARAM:
        if (f->len < 1u) { st = DOMI_ST_INVALID_PARAM; break; }
        d[0] = f->data[0];
        st = get_param(n, f->data[0], &d[1], &len);
        len = (uint16_t)(len + 1u);
        break;
    case DOMI_CMD_SET_IO:
        if (f->len < 2u) { st = DOMI_ST_INVALID_PARAM; break; }
        st = apply_output(n, f->data[0], f->data[1]);
        if (st == DOMI_ST_PORT_UNAVAILABLE) domi_node_error(n, DOMI_ERR_POWER_PORT_UNAVAILABLE);
        domi_put_u64(d, n->outputs);
        len = 8;
        break;
    case DOMI_CMD_GET_IO:
        if (f->len < 1u || !port_valid(n, f->data[0])) { st = DOMI_ST_PORT_UNAVAILABLE; break; }
        d[0] = f->data[0];
        d[1] = (n->outputs & bit64(f->data[0])) ? 1u : 0u;
        len = 2;
        break;
    case DOMI_CMD_SET_ALL_IO: {
        if (f->len < 9u) { st = DOMI_ST_INVALID_PARAM; break; }
        const uint64_t mask = domi_get_u64(f->data);
        for (uint8_t p = 0; p < n->desc->num_outputs && p < DOMI_MAX_OUTPUTS; p++) {
            if (mask & bit64(p)) {
                const uint8_t r = apply_output(n, p, f->data[8]);
                if (r != DOMI_ST_OK) st = r;
            }
        }
        domi_put_u64(d, n->outputs);
        len = 8;
        break;
    }
    case DOMI_CMD_GET_ALL_IO: {
        const uint64_t mask = f->len >= 8u ? domi_get_u64(f->data) : ~(uint64_t)0;
        domi_put_u64(d, n->outputs & mask & n->prof.ports_available);
        len = 8;
        break;
    }
    case DOMI_CMD_PULSE_IO: {
        if (f->len < 5u) { st = DOMI_ST_INVALID_PARAM; break; }
        const uint32_t ms = domi_get_u32(&f->data[1]);
        st = apply_output(n, f->data[0], DOMI_IO_ON);
        if (st == DOMI_ST_OK && ms) schedule_pulse(n, f->data[0], 0, ms);
        domi_put_u64(d, n->outputs);
        len = 8;
        break;
    }
    case DOMI_CMD_SET_LED:
        if (f->len < 2u || f->data[0] >= n->desc->num_leds) { st = DOMI_ST_INVALID_PARAM; break; }
        set_led(n, f->data[0], f->data[1]);
        break;
    case DOMI_CMD_GET_ERROR_LOG: {
        const uint8_t start = f->len ? f->data[0] : 0u;
        d[0] = n->el_count;
        len = 1;
        for (uint8_t i = start; i < n->el_count && len + 9u <= sizeof(d) && len + 9u <= 181u; i++) {
            uint64_t ts;
            if (!domi_errlog_get(n, i, &d[len], &ts)) break;
            domi_put_u64(&d[len + 1u], ts);
            len = (uint16_t)(len + 9u);
        }
        break;
    }
    case DOMI_CMD_CLEAR_ERROR_LOG:
        domi_errlog_clear(n);
        break;
    case DOMI_CMD_SET_FALLBACK: {
        if (f->len < 1u) { st = DOMI_ST_INVALID_PARAM; break; }
        if (f->data[0] == 0xFFu) {
            for (uint8_t s = 0; s < DOMI_MAX_FALLBACK; s++) (void)domi_store_fallback_set(n, s, NULL);
            break;
        }
        if (f->len == 1u) {
            st = domi_store_fallback_set(n, f->data[0], NULL) ? DOMI_ST_OK : DOMI_ST_INVALID_PARAM;
            break;
        }
        if (f->len < 7u) { st = DOMI_ST_INVALID_PARAM; break; }
        domi_fallback_t fb;
        fb.src = domi_get_u16(&f->data[1]);
        fb.input = f->data[3];
        fb.event = f->data[4];
        fb.port = f->data[5];
        fb.action = f->data[6];
        fb.valid = 0xA5u;
        fb.pad = 0;
        st = domi_store_fallback_set(n, f->data[0], &fb) ? DOMI_ST_OK : DOMI_ST_INVALID_PARAM;
        break;
    }
    case DOMI_CMD_TIME_SYNC:
        if (f->len >= 8u) time_sync(n, domi_get_u64(f->data));
        break;
    case DOMI_CMD_RESET:
        reply(n, link, f, DOMI_ST_OK, NULL, 0);
        domi_node_factory_reset(n);
        return;
    case DOMI_CMD_REBOOT:
        n->reboot_pending = 1;
        n->t_reboot = now_ms(n);
        break;
    case DOMI_CMD_FIRMWARE_UPDATE:
        st = handle_fw(n, f);
        break;
    case DOMI_CMD_HEARTBEAT:
        break; /* hub keep-alive, nothing else to do */
    default:
        st = DOMI_ST_UNKNOWN_CMD;
        domi_node_error(n, DOMI_ERR_INVALID_COMMAND_ID);
        break;
    }
    report_io(n, before, DOMI_IO_SRC_COMMAND);
    if (f->dst != DOMI_ADDR_BROADCAST && (f->ctl & DOMI_CTL_ACK_REQ)) {
        reply(n, link, f, st, d, len);
    }
}

/* ======================================================================== */
/* Receive and forwarding                                                   */
/* ======================================================================== */

static void route_learn(domi_node_t *n, uint16_t addr, uint8_t link)
{
    uint8_t victim = 0;
    if (addr == DOMI_ADDR_PAIRING || addr == DOMI_ADDR_BROADCAST || addr == DOMI_ADDR_NONE) {
        return;
    }
    for (uint8_t i = 0; i < DOMI_MAX_ROUTES; i++) {
        if (n->routes[i].addr == addr) {
            n->routes[i].link = link;
            n->routes[i].age = 0;
            return;
        }
        if (n->routes[i].age > n->routes[victim].age || n->routes[i].addr == DOMI_ADDR_NONE) {
            victim = i;
            if (n->routes[i].addr == DOMI_ADDR_NONE) break;
        }
    }
    for (uint8_t i = 0; i < DOMI_MAX_ROUTES; i++) {
        if (n->routes[i].age < 255u) n->routes[i].age++;
    }
    n->routes[victim].addr = addr;
    n->routes[victim].link = link;
    n->routes[victim].age = 0;
}

static int8_t route_find(const domi_node_t *n, uint16_t addr)
{
    for (uint8_t i = 0; i < DOMI_MAX_ROUTES; i++) {
        if (n->routes[i].addr == addr) return (int8_t)n->routes[i].link;
    }
    return -1;
}

static void forward_up(domi_node_t *n, uint8_t from, const domi_frame_t *f)
{
    route_learn(n, f->src, from);
    /* Fallback snooping: a key below us pressed a button while the hub is unreachable. */
    if (f->cmd == DOMI_CMD_INPUT_EVENT && f->len >= 2u && fallback_active(n)) {
        fallback_execute(n, f->src, f->data[0], f->data[1]);
    }
    send_on(n, 0, f);
    n->fwd_frames++;
}

static void forward_down(domi_node_t *n, const domi_frame_t *f)
{
    if (n->desc->num_links < 2u) {
        return;
    }
    /* Unicast to the learned link, flood when unknown, broadcast or pairing. */
    const int8_t l = (f->dst == DOMI_ADDR_BROADCAST || f->dst == DOMI_ADDR_PAIRING) ? -1 : route_find(n, f->dst);
    if (l > 0) {
        send_on(n, (uint8_t)l, f);
    } else {
        for (uint8_t k = 1; k < n->desc->num_links; k++) {
            send_on(n, k, f);
        }
    }
    n->fwd_frames++;
}

/*
 * Link 0 is the uplink. Frames from a downlink are never commands for this
 * device: everything not addressed to us is relayed up. Frames from the
 * uplink are handled when addressed to us and relayed down otherwise.
 */
static void on_frame(domi_node_t *n, uint8_t link, const domi_frame_t *f)
{
    const bool paired = is_paired(n);
    const bool to_me = paired && f->dst == n->prof.device_id;
    const bool bcast = f->dst == DOMI_ADDR_BROADCAST;
    const bool pair_ack = f->dst == DOMI_ADDR_PAIRING && !paired && f->cmd == DOMI_CMD_ACK_PAIR;

    n->rx_frames++;
    if (link != 0u) {
        if (!to_me) {
            forward_up(n, link, f);
        }
        return;
    }
    if (!to_me) {
        forward_down(n, f);
    }
    if (to_me || bcast || pair_ack) {
        handle_command(n, 0, f);
    }
}

static void parse_error(domi_node_t *n, domi_parse_result_t r)
{
    switch (r) {
    case DOMI_PARSE_ERR_HDR_CRC:
    case DOMI_PARSE_ERR_L3_CRC: domi_errlog_add(n, DOMI_ERR_COMM_CRC_MISMATCH); break;
    case DOMI_PARSE_ERR_OVERFLOW: domi_errlog_add(n, DOMI_ERR_BUFFER_OVERFLOW); break;
    case DOMI_PARSE_ERR_FORMAT:
    case DOMI_PARSE_ERR_TIMEOUT: domi_errlog_add(n, DOMI_ERR_COMM_INVALID_FORMAT); break;
    default: break;
    }
}

static void rx_service(domi_node_t *n)
{
    for (uint8_t l = 0; l < n->desc->num_links; l++) {
        /* bounded per poll so one chatty link cannot starve the rest */
        for (uint16_t k = 0; k < 64u; k++) {
            const int c = n->hal->link_read(n->ctx, l);
            if (c < 0) break;
            const domi_parse_result_t r = domi_parser_feed(&n->parsers[l], (uint8_t)c, now_ms(n));
            if (r == DOMI_PARSE_FRAME) {
                on_frame(n, l, &n->parsers[l].frame);
            } else if (r != DOMI_PARSE_NONE) {
                parse_error(n, r);
            }
        }
        if (domi_parser_check_timeout(&n->parsers[l], now_ms(n))) {
            parse_error(n, DOMI_PARSE_ERR_TIMEOUT);
        }
    }
}

/* ======================================================================== */
/* Public entry points                                                      */
/* ======================================================================== */

void domi_node_init(domi_node_t *n, const domi_node_desc_t *desc, const domi_hal_t *hal,
                    void *ctx, domi_parser_t *parsers)
{
    memset(n, 0, sizeof(*n));
    n->desc = desc;
    n->hal = hal;
    n->ctx = ctx;
    n->parsers = parsers;
    n->state = DOMI_STATE_BOOT;
    for (uint8_t l = 0; l < desc->num_links; l++) {
        domi_parser_init(&parsers[l]);
    }
    for (uint8_t i = 0; i < DOMI_MAX_PULSES; i++) {
        n->pulse[i].port = 0xFF;
    }

    domi_errlog_init(n);
    domi_store_load(n);
    if (hal->reset_reason) {
        const uint8_t rr = hal->reset_reason(ctx);
        if (rr) domi_node_error(n, rr);
    }
    apply_boot_outputs(n);

    if (is_paired(n)) {
        enter_waking(n, false);
    } else {
        enter_pairing(n);
    }
}

void domi_node_poll(domi_node_t *n)
{
    if (n->hal->watchdog_kick) {
        n->hal->watchdog_kick(n->ctx);
    }
    rx_service(n);
    lifecycle_service(n);
    inputs_service(n);
    outputs_service(n);
    sensors_service(n);
    leds_service(n);
    pending_service(n);
    if (n->reboot_pending && elapsed(now_ms(n), n->t_reboot, 200u)) {
        n->reboot_pending = 0;
        n->hal->reboot(n->ctx);
    }
}
