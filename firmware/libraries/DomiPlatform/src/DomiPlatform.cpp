/**
 * @file DomiPlatform.cpp
 * @brief domi_hal_t on Arduino AVR / ESP32 / RP2040. See DomiPlatform.h.
 */
#include "DomiPlatform.h"
#include <EEPROM.h>
#include <domi_crc.h>

#if defined(__AVR__)
#include <avr/wdt.h>
#elif defined(ARDUINO_ARCH_ESP32)
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <Update.h>
#elif defined(ARDUINO_ARCH_RP2040)
#include <LittleFS.h>
#include <Updater.h>
#endif

#if DOMI_HAS_WIFI
#include <WiFi.h>
#include <WiFiUdp.h>
static WiFiClient s_client;
static WiFiUDP s_udp;
static uint32_t s_wifiRetry = 0;
static bool s_udpStarted = false;
#endif

static const uint16_t kNvmSize = 1024;

/* ------------------------------------------------------------------------ */
/* AVR reset cause (captured before the Arduino core clears it)             */
/* ------------------------------------------------------------------------ */
#if defined(__AVR__)
uint8_t domi_mcusr_mirror __attribute__((section(".noinit")));
void domi_save_mcusr(void) __attribute__((naked, used, section(".init3")));
void domi_save_mcusr(void)
{
    /* Optiboot passes the reset flags in r2 and clears MCUSR. */
    __asm__ __volatile__("sts %0, r2\n" : "=m"(domi_mcusr_mirror) :);
    domi_mcusr_mirror |= MCUSR;
    MCUSR = 0;
    wdt_disable();
}
#endif

/* ------------------------------------------------------------------------ */
/* C callbacks -> DomiPlatform                                              */
/* ------------------------------------------------------------------------ */
#define SELF(ctx) (static_cast<DomiPlatform *>(ctx))

static uint32_t hal_millis(void *) { return millis(); }
static void hal_link_write(void *c, uint8_t l, const uint8_t *d, uint16_t n) { SELF(c)->linkWrite(l, d, n); }
static int hal_link_read(void *c, uint8_t l) { return SELF(c)->linkRead(l); }

static bool hal_nvm_read(void *, uint16_t a, void *d, uint16_t n)
{
    if ((uint32_t)a + n > kNvmSize) return false;
    uint8_t *p = static_cast<uint8_t *>(d);
    for (uint16_t i = 0; i < n; i++) p[i] = EEPROM.read(a + i);
    return true;
}

static bool hal_nvm_write(void *, uint16_t a, const void *d, uint16_t n)
{
    if ((uint32_t)a + n > kNvmSize) return false;
    const uint8_t *p = static_cast<const uint8_t *>(d);
    for (uint16_t i = 0; i < n; i++) {
#if defined(__AVR__)
        EEPROM.update(a + i, p[i]); /* only writes changed cells: less wear */
#else
        EEPROM.write(a + i, p[i]);
#endif
    }
    return true;
}

static void hal_nvm_commit(void *)
{
#if !defined(__AVR__)
    EEPROM.commit();
#endif
}

static uint32_t hal_random(void *)
{
#if defined(ARDUINO_ARCH_ESP32)
    return esp_random();
#elif defined(ARDUINO_ARCH_RP2040)
    return rp2040.hwrand32();
#else
    /* AVR: mix floating analog pins and timing jitter */
    uint32_t r = micros();
    for (uint8_t i = 0; i < 32; i++) {
        r = (r << 1) ^ (uint32_t)(analogRead(A6) ^ analogRead(A7) ^ micros());
    }
    return r;
#endif
}

static void hal_reboot(void *c) { SELF(c)->reboot(); }
static void hal_output(void *c, uint8_t p, bool on) { SELF(c)->outputWrite(p, on); }
static bool hal_input(void *c, uint8_t i) { return SELF(c)->inputRead(i); }
static void hal_led(void *c, uint8_t i, bool on) { SELF(c)->ledWrite(i, on); }
static bool hal_sensor(void *c, uint8_t i, domi_sensor_sample_t *s) { return SELF(c)->sensorRead(i, s); }
static void hal_notify(void *c, uint8_t w, uint32_t a) { SELF(c)->notify(w, a); }
static uint8_t hal_reset_reason(void *c) { return SELF(c)->resetReason(); }

static void hal_wdt(void *)
{
#if defined(__AVR__)
    wdt_reset();
#elif defined(ARDUINO_ARCH_ESP32)
    esp_task_wdt_reset();
#elif defined(ARDUINO_ARCH_RP2040)
    rp2040.wdt_reset();
#endif
}

static uint16_t hal_free_ram(void *)
{
#if defined(__AVR__)
    extern int __heap_start, *__brkval;
    int v;
    return (uint16_t)((int)&v - (__brkval == 0 ? (int)&__heap_start : (int)__brkval));
#elif defined(ARDUINO_ARCH_ESP32)
    const uint32_t f = ESP.getFreeHeap();
    return f > 0xFFFFu ? 0xFFFFu : (uint16_t)f;
#elif defined(ARDUINO_ARCH_RP2040)
    const int f = rp2040.getFreeHeap();
    return f > 0xFFFF ? 0xFFFFu : (uint16_t)f;
#else
    return 0;
#endif
}

static int16_t hal_temperature(void *)
{
#if defined(ARDUINO_ARCH_RP2040)
    return (int16_t)(analogReadTemp() * 10.0f);
#else
    return INT16_MIN;
#endif
}

#if DOMI_HAS_OTA
static uint8_t hal_fw_begin(void *c, uint32_t s, uint32_t v) { return SELF(c)->fwBegin(s, v); }
static uint8_t hal_fw_write(void *c, uint32_t o, const uint8_t *d, uint16_t n) { return SELF(c)->fwWrite(o, d, n); }
static uint8_t hal_fw_finish(void *c, uint32_t crc) { return SELF(c)->fwFinish(crc); }
static void hal_fw_abort(void *c) { SELF(c)->fwAbort(); }
#define FW_CB hal_fw_begin, hal_fw_write, hal_fw_finish, hal_fw_abort
#else
/* AVR: no self-programming without a custom bootloader. The hub reports
 * NOT_SUPPORTED and the device is updated over USB (tools/domi.py fw flash). */
#define FW_CB NULL, NULL, NULL, NULL
#endif

static const domi_hal_t kHal = {
    hal_millis, hal_link_write, hal_link_read, hal_nvm_read, hal_nvm_write, hal_random, hal_reboot,
    hal_nvm_commit, hal_output, hal_input, hal_led, hal_sensor, hal_wdt, hal_reset_reason,
    hal_temperature, hal_free_ram, FW_CB, hal_notify,
};

/* ------------------------------------------------------------------------ */
/* DomiPlatform                                                             */
/* ------------------------------------------------------------------------ */

void DomiPlatform::begin(const DomiConfig &cfg)
{
    cfg_ = cfg;
    const domi_node_desc_t *d = cfg_.desc;

    /* Outputs first, inactive, so relays never click at power-up. */
    for (uint8_t i = 0; i < d->num_outputs; i++) {
        digitalWrite(cfg_.outputs[i].pin, cfg_.outputs[i].active_high ? LOW : HIGH);
        pinMode(cfg_.outputs[i].pin, OUTPUT);
    }
    for (uint8_t i = 0; i < d->num_inputs; i++) {
        pinMode(cfg_.inputs[i].pin, cfg_.inputs[i].active_high ? INPUT : INPUT_PULLUP);
    }
    for (uint8_t i = 0; i < d->num_leds; i++) {
        pinMode(cfg_.leds[i].pin, OUTPUT);
        ledWrite(i, false);
    }
    if (cfg_.status_led >= 0) {
        pinMode(cfg_.status_led, OUTPUT);
    }
    for (uint8_t l = 0; l < d->num_links && l < DOMI_MAX_LINKS; l++) {
        if (cfg_.links[l].de_pin >= 0) {
            pinMode(cfg_.links[l].de_pin, OUTPUT);
            digitalWrite(cfg_.links[l].de_pin, LOW);
        }
    }

#if !defined(__AVR__)
    EEPROM.begin(kNvmSize);
#endif

#if defined(__AVR__)
    wdt_enable(WDTO_2S);
#elif defined(ARDUINO_ARCH_ESP32)
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
    esp_task_wdt_config_t wdt = {5000, 0, true};
    esp_task_wdt_reconfigure(&wdt);
#else
    esp_task_wdt_init(5, true);
#endif
    esp_task_wdt_add(NULL);
#elif defined(ARDUINO_ARCH_RP2040)
    rp2040.wdt_begin(4000);
#endif

#if DOMI_HAS_WIFI
    if (cfg_.use_wifi) {
        WiFi.mode(WIFI_STA);
        WiFi.begin(cfg_.wifi_ssid, cfg_.wifi_pass);
        s_wifiRetry = millis();
    }
#endif

    domi_node_init(&node_, d, &kHal, this, parsers_);
    checkFactoryReset();
}

void DomiPlatform::checkFactoryReset()
{
    if (cfg_.factory_reset_pin < 0) return;
    pinMode(cfg_.factory_reset_pin, INPUT_PULLUP);
    const uint32_t t0 = millis();
    while (digitalRead(cfg_.factory_reset_pin) == LOW) {
        hal_wdt(nullptr);
        if (cfg_.status_led >= 0) digitalWrite(cfg_.status_led, (millis() / 100) & 1);
        if (millis() - t0 > 5000ul) {
            domi_node_factory_reset(&node_);
            break;
        }
    }
}

void DomiPlatform::loop()
{
#if DOMI_HAS_WIFI
    if (cfg_.use_wifi) wifiService();
#endif
    domi_node_poll(&node_);
    statusLed();
    /* RP2040: the Updater has no abort(); a discarded image is dropped by a
     * restart (the old firmware keeps running, nothing was committed). */
    if (discardRebootAt_ && (int32_t)(millis() - discardRebootAt_) >= 0) reboot();
}

void DomiPlatform::statusLed()
{
    if (cfg_.status_led < 0) return;
    const uint32_t now = millis();
    uint16_t period;
    if ((int32_t)(identifyUntil_ - now) > 0) {
        period = 60;
    } else {
        switch (node_.state) {
        case DOMI_STATE_PAIRING: period = 150; break;
        case DOMI_STATE_WAKING: period = 1000; break;
        case DOMI_STATE_FW_UPDATE: period = 50; break;
        default: digitalWrite(cfg_.status_led, HIGH); return; /* ready: solid */
        }
    }
    if (now - tLed_ >= period) {
        tLed_ = now;
        ledPhase_ = !ledPhase_;
        digitalWrite(cfg_.status_led, ledPhase_ ? HIGH : LOW);
    }
}

void DomiPlatform::linkWrite(uint8_t link, const uint8_t *d, uint16_t n)
{
#if DOMI_HAS_WIFI
    if (link == 0 && cfg_.use_wifi) {
        if (s_client.connected()) s_client.write(d, n);
        return;
    }
#endif
    if (link >= DOMI_MAX_LINKS || cfg_.links[link].stream == nullptr) return;
    const int8_t de = cfg_.links[link].de_pin;
    if (de >= 0) digitalWrite(de, HIGH);
    cfg_.links[link].stream->write(d, n);
    if (de >= 0) {
        cfg_.links[link].stream->flush(); /* wait until the last bit left the UART */
        digitalWrite(de, LOW);
    }
}

int DomiPlatform::linkRead(uint8_t link)
{
#if DOMI_HAS_WIFI
    if (link == 0 && cfg_.use_wifi) {
        return s_client.connected() && s_client.available() ? s_client.read() : -1;
    }
#endif
    if (link >= DOMI_MAX_LINKS || cfg_.links[link].stream == nullptr) return -1;
    return cfg_.links[link].stream->available() ? cfg_.links[link].stream->read() : -1;
}

void DomiPlatform::outputWrite(uint8_t port, bool on)
{
    if (port >= cfg_.desc->num_outputs) return;
    const DomiPin &p = cfg_.outputs[port];
    digitalWrite(p.pin, (on == p.active_high) ? HIGH : LOW);
}

bool DomiPlatform::inputRead(uint8_t idx)
{
    if (idx >= cfg_.desc->num_inputs) return false;
    const DomiPin &p = cfg_.inputs[idx];
    return (digitalRead(p.pin) == HIGH) == p.active_high;
}

void DomiPlatform::ledWrite(uint8_t idx, bool on)
{
    if (idx >= cfg_.desc->num_leds) return;
    const DomiPin &p = cfg_.leds[idx];
    digitalWrite(p.pin, (on == p.active_high) ? HIGH : LOW);
}

bool DomiPlatform::sensorRead(uint8_t idx, domi_sensor_sample_t *out)
{
    return cfg_.sensor_fn ? cfg_.sensor_fn(idx, out) : false;
}

void DomiPlatform::notify(uint8_t what, uint32_t arg)
{
    (void)arg;
    if (what == DOMI_NOTIFY_IDENTIFY) identifyUntil_ = millis() + 5000ul;
}

void DomiPlatform::reboot()
{
#if defined(__AVR__)
    wdt_enable(WDTO_15MS);
    for (;;) {
    }
#elif defined(ARDUINO_ARCH_ESP32)
    ESP.restart();
#elif defined(ARDUINO_ARCH_RP2040)
    rp2040.reboot();
#endif
}

uint8_t DomiPlatform::resetReason()
{
#if defined(__AVR__)
    if (domi_mcusr_mirror & _BV(WDRF)) return DOMI_ERR_WATCHDOG_RESET;
    if (domi_mcusr_mirror & _BV(BORF)) return DOMI_ERR_BROWNOUT_RESET;
#elif defined(ARDUINO_ARCH_ESP32)
    switch (esp_reset_reason()) {
    case ESP_RST_TASK_WDT:
    case ESP_RST_INT_WDT:
    case ESP_RST_WDT: return DOMI_ERR_WATCHDOG_RESET;
    case ESP_RST_BROWNOUT: return DOMI_ERR_BROWNOUT_RESET;
    default: break;
    }
#endif
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Over-the-air firmware update (ESP32 / RP2040)                            */
/* ------------------------------------------------------------------------ */
uint8_t DomiPlatform::fwBegin(uint32_t size, uint32_t version)
{
    (void)version;
#if DOMI_HAS_OTA
    fwCrc_ = DOMI_CRC32_INIT;
#if defined(ARDUINO_ARCH_RP2040)
    /* arduino-pico stages the image in LittleFS: build with a filesystem
     * (tools/domi.py selects flash=2MB with 1MB FS for pico/pico_w). */
    if (!LittleFS.begin()) return DOMI_ST_FLASH_ERROR;
#endif
    if (!Update.begin(size)) return DOMI_ST_FLASH_ERROR;
    return DOMI_ST_OK;
#else
    (void)size;
    return DOMI_ST_NOT_SUPPORTED;
#endif
}

uint8_t DomiPlatform::fwWrite(uint32_t off, const uint8_t *d, uint16_t n)
{
    (void)off;
#if DOMI_HAS_OTA
    fwCrc_ = domi_crc32_update(fwCrc_, d, n);
    return Update.write(const_cast<uint8_t *>(d), n) == n ? DOMI_ST_OK : DOMI_ST_FLASH_ERROR;
#else
    (void)d;
    (void)n;
    return DOMI_ST_NOT_SUPPORTED;
#endif
}

uint8_t DomiPlatform::fwFinish(uint32_t crc)
{
#if DOMI_HAS_OTA
    if (domi_crc32_final(fwCrc_) != crc) {
        fwAbort();
        return DOMI_ST_CRC_ERROR;
    }
    return Update.end(true) ? DOMI_ST_OK : DOMI_ST_FLASH_ERROR;
#else
    (void)crc;
    return DOMI_ST_NOT_SUPPORTED;
#endif
}

void DomiPlatform::fwAbort()
{
#if defined(ARDUINO_ARCH_ESP32)
    Update.abort();
#elif defined(ARDUINO_ARCH_RP2040)
    discardRebootAt_ = millis() + 500ul; /* let the RESULT frame go out first */
    if (discardRebootAt_ == 0) discardRebootAt_ = 1;
#endif
}

/* ------------------------------------------------------------------------ */
/* Wi-Fi uplink: join the network, discover the hub by UDP, keep TCP open    */
/* ------------------------------------------------------------------------ */
void DomiPlatform::wifiService()
{
#if DOMI_HAS_WIFI
    const uint32_t now = millis();
    static bool s_wasConnected = false;
    if (s_wasConnected && !s_client.connected()) {
        s_wasConnected = false;
        domi_node_uplink_down(&node_); /* hub gone: fallback bindings now */
    }
    static bool s_wifiWasUp = false;
    const bool wifiUp = WiFi.status() == WL_CONNECTED;
    if (s_wifiWasUp && !wifiUp) domi_node_error(&node_, DOMI_ERR_WIFI_LOST);
    s_wifiWasUp = wifiUp;
    if (!wifiUp) {
        if (s_client.connected()) s_client.stop();
        s_udpStarted = false;
        if (now - s_wifiRetry > 15000ul) {
            s_wifiRetry = now;
            WiFi.disconnect();
            WiFi.begin(cfg_.wifi_ssid, cfg_.wifi_pass);
        }
        return;
    }
    if (s_client.connected()) return;
    if (!s_udpStarted) {
        s_udp.begin(kDiscoveryPort);
        s_udpStarted = true;
    }
    const int sz = s_udp.parsePacket();
    if (sz <= 0) return;
    char buf[48];
    const int n = s_udp.read(buf, sizeof(buf) - 1);
    if (n <= 0) return;
    buf[n] = 0;
    unsigned port = 0;
    if (strncmp(buf, "DOMIHUB1 ", 9) == 0 && sscanf(buf + 9, "%u", &port) == 1 && port > 0 && port < 65536u) {
        IPAddress hub = s_udp.remoteIP();
        s_client.setTimeout(2);
        if (s_client.connect(hub, (uint16_t)port)) {
            s_client.setNoDelay(true);
            domi_parser_init(&parsers_[0]);
            s_wasConnected = true;
            domi_node_uplink_up(&node_);
        }
    }
#endif
}
