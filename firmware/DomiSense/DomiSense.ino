/**
 * Domi Sense (product D) - sensor node.
 *
 * Sensors (enable with -D flags, defaults shown):
 *   index 0  LIGHT   photocell / LDR divider on an analog pin (raw 0..1023/4095)
 *   index 1  MOTION  PIR output on a digital pin (1 = presence)
 *   index 2  TEMPERATURE  DHT22 (deg C x 10)      -DDOMI_SENSE_DHT22=1
 *   index 3  HUMIDITY     DHT22 (%RH x 10)
 * The core reports a sensor immediately when it changes by more than the
 * configured delta (motion: any change) and periodically every
 * sensor_interval_s. Automations run on the hub. See docs/03_Firmware.md.
 */
#include <DomiPlatform.h>

#ifndef DOMI_FW_VERSION
#define DOMI_FW_VERSION DOMI_VERSION(1, 0, 0)
#endif
#ifndef DOMI_BAUD
#define DOMI_BAUD 115200
#endif
#ifndef DOMI_USE_WIFI
#define DOMI_USE_WIFI 0
#endif
#ifndef DOMI_WIFI_SSID
#define DOMI_WIFI_SSID ""
#endif
#ifndef DOMI_WIFI_PASS
#define DOMI_WIFI_PASS ""
#endif
#ifndef DOMI_SENSE_DHT22
#define DOMI_SENSE_DHT22 0
#endif

#if defined(ARDUINO_AVR_NANO) || defined(ARDUINO_AVR_UNO)
#define PIN_LIGHT A0
#define PIN_PIR 2
#define PIN_DHT 3
#define PN "DS-NANO"
#elif defined(ARDUINO_ARCH_ESP32)
#define PIN_LIGHT 36
#define PIN_PIR 27
#define PIN_DHT 26
#define PN "DS-ESP32"
#elif defined(ARDUINO_ARCH_RP2040)
#define PIN_LIGHT 26
#define PIN_PIR 15
#define PIN_DHT 14
#define PN "DS-PICO"
#else
#error "Domi Sense: unsupported board"
#endif

#define NUM_SENSORS (DOMI_SENSE_DHT22 ? 4 : 2)

static const domi_node_desc_t kDesc = {
    DOMI_DEV_SENSE, 1, DOMI_FW_VERSION, PN, 0, 0, 0, NUM_SENSORS, 1, 0};

static DomiPlatform g_domi;

#if DOMI_SENSE_DHT22
/* Minimal DHT22 driver (no external library). Reads at most every 2.5 s. */
static int16_t s_dhtTemp = 0, s_dhtHum = 0;
static bool s_dhtOk = false;
static uint32_t s_dhtLast = 0;

static bool dhtRead()
{
    uint8_t data[5] = {0, 0, 0, 0, 0};
    pinMode(PIN_DHT, OUTPUT);
    digitalWrite(PIN_DHT, LOW);
    delay(2);
    pinMode(PIN_DHT, INPUT_PULLUP);
    delayMicroseconds(40);
    noInterrupts();
    if (pulseIn(PIN_DHT, HIGH, 200) == 0) { /* 80 us response */
        interrupts();
        return false;
    }
    for (uint8_t i = 0; i < 40; i++) {
        const unsigned long t = pulseIn(PIN_DHT, HIGH, 200);
        if (t == 0) {
            interrupts();
            return false;
        }
        data[i / 8] = (uint8_t)((data[i / 8] << 1) | (t > 45 ? 1 : 0));
    }
    interrupts();
    if ((uint8_t)(data[0] + data[1] + data[2] + data[3]) != data[4]) return false;
    s_dhtHum = (int16_t)((data[0] << 8) | data[1]);
    s_dhtTemp = (int16_t)(((data[2] & 0x7F) << 8) | data[3]);
    if (data[2] & 0x80) s_dhtTemp = (int16_t)-s_dhtTemp;
    return true;
}
#endif

static bool readSensor(uint8_t idx, domi_sensor_sample_t *out)
{
    out->scale = 0;
    switch (idx) {
    case 0:
        out->kind = DOMI_SENSOR_LIGHT;
        out->value = analogRead(PIN_LIGHT);
        return true;
    case 1:
        out->kind = DOMI_SENSOR_MOTION;
        out->value = digitalRead(PIN_PIR) == HIGH ? 1 : 0;
        return true;
#if DOMI_SENSE_DHT22
    case 2:
    case 3:
        if (millis() - s_dhtLast > 2500ul || s_dhtLast == 0) {
            s_dhtLast = millis();
            s_dhtOk = dhtRead();
            if (!s_dhtOk) domi_node_error(&g_domi.node(), DOMI_ERR_SENSOR_FAILURE);
        }
        if (!s_dhtOk) return false;
        out->kind = idx == 2 ? DOMI_SENSOR_TEMPERATURE : DOMI_SENSOR_HUMIDITY;
        out->scale = -1;
        out->value = idx == 2 ? s_dhtTemp : s_dhtHum;
        return true;
#endif
    default:
        return false;
    }
}

void setup()
{
    pinMode(PIN_PIR, INPUT);
    DomiConfig cfg = {};
    cfg.desc = &kDesc;
    cfg.sensor_fn = readSensor;
    cfg.status_led = DOMI_STATUS_LED;
    cfg.factory_reset_pin = -1;
    cfg.use_wifi = DOMI_USE_WIFI;
    cfg.wifi_ssid = DOMI_WIFI_SSID;
    cfg.wifi_pass = DOMI_WIFI_PASS;
#if defined(ARDUINO_ARCH_RP2040)
    Serial1.begin(DOMI_BAUD);
    cfg.links[0] = {&Serial1, -1};
#else
    Serial.begin(DOMI_BAUD);
    cfg.links[0] = {&Serial, -1};
#endif
    g_domi.begin(cfg);
}

void loop()
{
    g_domi.loop();
}
