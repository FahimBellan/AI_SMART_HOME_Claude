/**
 * @file domi_node.h
 * @brief Device core shared by Domi Key (A), Domi Relay (B) and Domi Sense (D).
 *
 * Implements, on top of domi_hal_t:
 *  - DomiBus framing on every link, forwarding between uplink and downlinks
 *  - lifecycle: first boot, pairing, wake-up, ready, hub-lost (docs/02_Device_Core.md)
 *  - persistent profile (parameters) and the 50-entry round-robin error log
 *  - relay outputs with interlocks, auto-off timers, pulses, default/restore states
 *  - debounced inputs with press / release / click / long-press events
 *  - periodic and on-change sensor reports
 *  - offline fallback bindings (lights keep working when the hub is down)
 *  - chunked firmware update (if the platform supports it)
 *
 * No dynamic memory is used. All sizes are compile-time constants that can be
 * overridden with -D flags (see domi_config section below).
 */
#ifndef DOMI_NODE_H
#define DOMI_NODE_H

#include "domi_types.h"
#include "domi_proto.h"
#include "domi_cmd.h"
#include "domi_errors.h"
#include "domi_hal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------ */
/* Compile-time configuration                                               */
/* ------------------------------------------------------------------------ */
#ifndef DOMI_MAX_OUTPUTS
#define DOMI_MAX_OUTPUTS 64u
#endif
#ifndef DOMI_MAX_INPUTS
#define DOMI_MAX_INPUTS 16u
#endif
#ifndef DOMI_MAX_LEDS
#define DOMI_MAX_LEDS 16u
#endif
#ifndef DOMI_MAX_SENSORS
#define DOMI_MAX_SENSORS 8u
#endif
#ifndef DOMI_MAX_LINKS
#if defined(__AVR_ATmega328P__) || defined(__AVR_ATmega168__)
#define DOMI_MAX_LINKS 1u   /* Nano / Uno: one UART */
#else
#define DOMI_MAX_LINKS 4u
#endif
#endif
#define DOMI_MAX_INTERLOCKS   8u
#define DOMI_MAX_AUTO_OFF     8u
#define DOMI_MAX_FALLBACK     16u
#define DOMI_MAX_PULSES       4u
#define DOMI_MAX_ROUTES       8u
#define DOMI_PENDING_SLOTS    3u
#define DOMI_PENDING_DATA     24u
#define DOMI_ERRLOG_RECORDS   50u
#define DOMI_FIRST_BOOT_MAGIC 0xA5u
#define DOMI_PROFILE_LAYOUT   1u

/* Timing (milliseconds unless noted) */
#define DOMI_T_PAIR_FAST_MS        1000u
#define DOMI_T_PAIR_SLOW_MS        5000u
#define DOMI_T_WAKE_FAST_MS        500u
#define DOMI_T_WAKE_SLOW_MS        5000u
#define DOMI_WAKE_FAST_TRIES       20u
#define DOMI_T_WAKE_ALARM_MS       300000ul  /**< 5 min -> ERROR_MAIN_UNIT_NOT_RESPONDING */
#define DOMI_T_RETRY_MS            250u
#define DOMI_MAX_RETRIES           2u
#define DOMI_T_DEBOUNCE_MS         20u
#define DOMI_T_DUP_WINDOW_MS       2000u
#define DOMI_T_INTERLOCK_DEAD_MS   300u      /**< motor reversal dead time      */
#define DOMI_T_STATE_SAVE_DELAY_MS 5000u
#define DOMI_T_SENSOR_POLL_MS      1000u
#define DOMI_T_LED_BLINK_MS        500u

/* NVM map (offsets from desc->nvm_base). Total 800 bytes -> fits a 1 KB EEPROM. */
#define DOMI_NVM_FACTORY   0u
#define DOMI_NVM_PROFILE   16u
#define DOMI_NVM_OUTPUTS   200u
#define DOMI_NVM_FALLBACK  216u
#define DOMI_NVM_ERRLOG    344u
#define DOMI_NVM_END       800u

/* ------------------------------------------------------------------------ */
/* Parameter ids (GET_PARAM / SET_PARAM)                                    */
/* ------------------------------------------------------------------------ */
typedef enum {
    DOMI_P_DEVICE_NAME        = 0,
    DOMI_P_DEVICE_PN          = 1,
    DOMI_P_FW_VERSION         = 2,
    DOMI_P_DEVICE_ID          = 3,
    DOMI_P_PORTS_AVAILABLE    = 4,
    DOMI_P_PORT_DEFAULTS      = 5,
    DOMI_P_DEVICE_STATUS      = 6,
    DOMI_P_REMOTE_SIDE_ID     = 7,
    DOMI_P_PAIRING_RETRY      = 8,
    DOMI_P_LAST_PAIRING_TS    = 9,
    DOMI_P_ERROR_LOG_ADDR     = 10,
    DOMI_P_OPERATIONAL_MODE   = 11,
    DOMI_P_TAG                = 12,
    DOMI_P_FIRST_BOOT         = 13,
    DOMI_P_HEARTBEAT_S        = 32,
    DOMI_P_RESTORE_LAST       = 33,
    DOMI_P_INTERLOCKS         = 34,
    DOMI_P_AUTO_OFF           = 35,
    DOMI_P_LONG_PRESS_MS      = 36,
    DOMI_P_SENSOR_INTERVAL_S  = 37,
    DOMI_P_SENSOR_DELTA       = 38,
    DOMI_P_HW_REV             = 40,
    DOMI_P_DEVICE_TYPE        = 41,
    DOMI_P_SERIAL             = 42
} domi_param_t;

typedef enum {
    DOMI_MODE_NORMAL      = 0,
    DOMI_MODE_MAINTENANCE = 1, /**< outputs forced off, SET_IO denied */
    DOMI_MODE_DIAGNOSTIC  = 2  /**< normal + fast heartbeat            */
} domi_op_mode_t;

typedef enum {
    DOMI_STATE_BOOT    = 0,
    DOMI_STATE_PAIRING = 1,
    DOMI_STATE_WAKING  = 2,
    DOMI_STATE_READY   = 3,
    DOMI_STATE_FW_UPDATE = 4
} domi_node_state_t;

/** Static product description, provided by the sketch. */
typedef struct {
    uint8_t     device_type;     /**< domi_device_type_t                  */
    uint8_t     hw_rev;
    uint32_t    fw_version;      /**< DOMI_VERSION(...)                   */
    const char *part_number;     /**< up to 16 chars, e.g. "DR-MEGA-48"   */
    uint8_t     num_outputs;
    uint8_t     num_inputs;
    uint8_t     num_leds;
    uint8_t     num_sensors;
    uint8_t     num_links;       /**< 1 = uplink only                     */
    uint16_t    nvm_base;
} domi_node_desc_t;

/** Persistent profile, stored as one CRC-protected block. */
typedef struct {
    uint8_t  first_boot;
    uint8_t  layout;
    uint8_t  status;             /**< 0 not paired, 1 paired            */
    uint8_t  op_mode;
    char     name[DOMI_NAME_LEN];
    uint16_t device_id;
    uint16_t remote_id;
    uint64_t ports_available;
    uint64_t port_defaults;
    uint64_t last_pair_ts;
    uint8_t  pairing_retry;
    uint8_t  tag;
    uint8_t  restore_last;
    uint8_t  reserved0;
    uint16_t hb_interval_s;
    uint16_t long_press_ms;
    uint16_t sensor_interval_s;
    uint16_t reserved1;
    int32_t  sensor_delta;
    uint8_t  interlock[DOMI_MAX_INTERLOCKS][2]; /**< 0xFF = unused         */
    uint8_t  ao_port[DOMI_MAX_AUTO_OFF];         /**< 0xFF = unused         */
    uint32_t ao_seconds[DOMI_MAX_AUTO_OFF];
    uint32_t crc;
} domi_profile_t;

/** Fallback binding (stored in NVM, used only when the hub is unreachable). */
typedef struct {
    uint16_t src;     /**< device that produced the input event (own id = local input) */
    uint8_t  input;
    uint8_t  event;   /**< domi_input_event_t                                          */
    uint8_t  port;
    uint8_t  action;  /**< DOMI_FB_TOGGLE / ON / OFF                                   */
    uint8_t  valid;   /**< 0xA5 when used                                              */
    uint8_t  pad;
} domi_fallback_t;

typedef struct {
    uint8_t  active;
    uint8_t  seq;
    uint8_t  tries;
    uint8_t  cmd;
    uint8_t  len;
    uint32_t t_sent;
    uint8_t  data[DOMI_PENDING_DATA];
} domi_pending_t;

typedef struct {
    const domi_node_desc_t *desc;
    const domi_hal_t *hal;
    void *ctx;
    domi_parser_t *parsers;       /**< array of desc->num_links, owned by caller */

    domi_profile_t prof;
    uint32_t serial;
    uint8_t  state;
    uint8_t  hub_lost;            /**< 1 while the hub is not confirmed alive     */
    uint8_t  tx_seq;
    uint8_t  last_error;
    uint32_t temp_id;
    uint32_t t_state;             /**< when the current state was entered         */
    uint32_t t_last_tx;           /**< last PAIRING / WAKE_UP / HEARTBEAT         */
    uint32_t t_last_hub_rx;
    uint16_t attempts;
    uint8_t  wake_alarm_logged;
    uint8_t  pair_fail_logged;
    uint16_t hub_lost_count;

    /* time: unix_ms = millis + offset when time_valid */
    int64_t  time_offset_ms;
    uint8_t  time_valid;

    /* outputs */
    uint64_t outputs;
    uint64_t save_pending_mask;
    uint32_t t_output_changed;
    uint32_t ao_deadline[DOMI_MAX_AUTO_OFF];      /**< 0 = not running            */
    struct { uint8_t port; uint8_t on_after; uint32_t at; } pulse[DOMI_MAX_PULSES];

    /* inputs */
    uint16_t in_raw;
    uint16_t in_stable;
    uint16_t in_long_sent;
    uint32_t in_t_change[DOMI_MAX_INPUTS];
    uint32_t in_t_press[DOMI_MAX_INPUTS];

    /* leds */
    uint16_t led_on;
    uint16_t led_blink;
    uint32_t t_led;
    uint8_t  led_phase;

    /* sensors */
    int32_t  sensor_last[DOMI_MAX_SENSORS];
    uint8_t  sensor_valid;        /**< bitmask                                    */
    uint32_t t_sensor_poll;
    uint32_t t_sensor_report;

    /* reliability */
    domi_pending_t pending[DOMI_PENDING_SLOTS];
    uint8_t  hub_last_seq;
    uint32_t hub_last_seq_t;

    /* forwarding */
    struct { uint16_t addr; uint8_t link; uint8_t age; } routes[DOMI_MAX_ROUTES];

    /* firmware update */
    uint32_t fw_size;
    uint32_t fw_crc;
    uint32_t fw_received;
    uint8_t  reboot_pending;
    uint32_t t_reboot;

    /* error log */
    uint8_t  el_head;
    uint8_t  el_count;
    uint8_t  el_last_code;
    uint32_t el_last_t;

    /* statistics */
    uint16_t rx_frames;
    uint16_t fwd_frames;

    domi_frame_t tx;              /**< scratch frame for replies / events         */
} domi_node_t;

/* ------------------------------------------------------------------------ */
/* Public API used by product sketches                                      */
/* ------------------------------------------------------------------------ */

/** Initialise, load NVM, apply default output states. Call once in setup(). */
void domi_node_init(domi_node_t *n, const domi_node_desc_t *desc, const domi_hal_t *hal,
                    void *ctx, domi_parser_t *parsers);

/** Run the core. Call as often as possible from loop(); never blocks. */
void domi_node_poll(domi_node_t *n);

/** Set an output from local product code (e.g. a hard-wired switch on the relay board). */
bool domi_node_set_output(domi_node_t *n, uint8_t port, uint8_t state, uint8_t source);

/** Record an error: stored in NVM (rate limited) and reported to the hub. */
void domi_node_error(domi_node_t *n, uint8_t code);

/**
 * Tell the core that the uplink was (re)established (e.g. Wi-Fi TCP connected).
 * A paired device immediately starts the wake-up handshake.
 */
void domi_node_uplink_up(domi_node_t *n);

/**
 * Tell the core that the uplink was lost (e.g. Wi-Fi TCP connection closed).
 * A ready device treats the hub as lost immediately instead of waiting for
 * the heartbeat timeout, so fallback bindings work at once.
 */
void domi_node_uplink_down(domi_node_t *n);

/** Factory reset: clears pairing and configuration (keeps serial + error log). */
void domi_node_factory_reset(domi_node_t *n);

/** Current unix time in ms if synchronised by the hub, otherwise 0. */
uint64_t domi_node_unix_ms(const domi_node_t *n);

/* ---- internal modules, exposed for unit tests ---- */
void domi_store_load(domi_node_t *n);
bool domi_store_save(domi_node_t *n);
void domi_store_defaults(domi_node_t *n);
bool domi_store_fallback_get(domi_node_t *n, uint8_t slot, domi_fallback_t *out);
bool domi_store_fallback_set(domi_node_t *n, uint8_t slot, const domi_fallback_t *fb);
void domi_store_outputs_save(domi_node_t *n);
bool domi_store_outputs_load(domi_node_t *n, uint64_t *out);

void domi_errlog_init(domi_node_t *n);
void domi_errlog_add(domi_node_t *n, uint8_t code);
/** Read record i (0 = oldest). Returns false if out of range. */
bool domi_errlog_get(domi_node_t *n, uint8_t i, uint8_t *code, uint64_t *ts);
void domi_errlog_clear(domi_node_t *n);

#ifdef __cplusplus
}
#endif

#endif /* DOMI_NODE_H */
