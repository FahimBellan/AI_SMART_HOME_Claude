/**
 * @file DomiPlatform.h
 * @brief Arduino implementation of domi_hal_t for every Domi device product.
 *
 * Supported cores:
 *  - AVR      (Arduino Nano / Uno / Mega 2560)       : UART / RS-485 links, EEPROM, WDT
 *  - ESP32    (any ESP32 dev board)                   : UART or Wi-Fi (TCP) uplink, OTA
 *  - RP2040   (Raspberry Pi Pico / Pico W, Earle Philhower core) : UART or Wi-Fi, OTA
 *
 * A product sketch only describes its pins and calls begin()/loop().
 * Everything else (protocol, pairing, error log, fallback...) is DomiCore.
 * See docs/03_Firmware.md.
 */
#ifndef DOMI_PLATFORM_H
#define DOMI_PLATFORM_H

#include <Arduino.h>
#include <domi_node.h>

#if defined(ARDUINO_ARCH_ESP32) || (defined(ARDUINO_ARCH_RP2040) && defined(ARDUINO_RASPBERRY_PI_PICO_W))
#define DOMI_HAS_WIFI 1
#else
#define DOMI_HAS_WIFI 0
#endif

#if defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_RP2040)
#define DOMI_HAS_OTA 1
#else
#define DOMI_HAS_OTA 0
#endif

/** On-board LED used as status LED; -1 on boards without one (e.g. generic ESP32). */
#ifdef LED_BUILTIN
#define DOMI_STATUS_LED LED_BUILTIN
#else
#define DOMI_STATUS_LED -1
#endif

/** One digital pin and its active level (relay boards are often active LOW). */
struct DomiPin {
    uint8_t pin;
    bool active_high;
};

/** One wired link. de_pin drives an RS-485 transceiver (DE/RE), -1 for plain UART. */
struct DomiLink {
    Stream *stream;
    int8_t de_pin;
};

/** Sensor callback implemented by the sketch (Domi Sense). */
typedef bool (*DomiSensorFn)(uint8_t idx, domi_sensor_sample_t *out);

struct DomiConfig {
    const domi_node_desc_t *desc;
    const DomiPin *outputs;        /**< desc->num_outputs entries           */
    const DomiPin *inputs;         /**< desc->num_inputs entries (pull-up when active LOW) */
    const DomiPin *leds;           /**< desc->num_leds entries              */
    DomiLink links[DOMI_MAX_LINKS];/**< links[0] = uplink unless use_wifi   */
    DomiSensorFn sensor_fn;
    int8_t status_led;             /**< -1 = none                           */
    int8_t factory_reset_pin;      /**< hold LOW 5 s at power-up, -1 = none */
    bool use_wifi;                 /**< uplink over Wi-Fi (ESP32 / Pico W)  */
    const char *wifi_ssid;
    const char *wifi_pass;
};

class DomiPlatform {
public:
    /** Discovery: the hub broadcasts "DOMIHUB1 <tcp_port> <hub_id>" on this UDP port. */
    static const uint16_t kDiscoveryPort = 47800;

    void begin(const DomiConfig &cfg);
    void loop();
    domi_node_t &node() { return node_; }

    /* HAL entry points (public so the C callbacks can reach them) */
    void linkWrite(uint8_t link, const uint8_t *d, uint16_t n);
    int linkRead(uint8_t link);
    void outputWrite(uint8_t port, bool on);
    bool inputRead(uint8_t idx);
    void ledWrite(uint8_t idx, bool on);
    bool sensorRead(uint8_t idx, domi_sensor_sample_t *out);
    void notify(uint8_t what, uint32_t arg);
    void reboot();
    uint8_t resetReason();
    uint8_t fwBegin(uint32_t size, uint32_t version);
    uint8_t fwWrite(uint32_t off, const uint8_t *d, uint16_t n);
    uint8_t fwFinish(uint32_t crc);
    void fwAbort();
    uint32_t fwCrc_ = 0;
    uint32_t discardRebootAt_ = 0;

private:
    void checkFactoryReset();
    void statusLed();
    void wifiService();

    DomiConfig cfg_{};
    domi_node_t node_{};
    domi_parser_t parsers_[DOMI_MAX_LINKS];
    uint32_t identifyUntil_ = 0;
    uint32_t tLed_ = 0;
    bool ledPhase_ = false;
};

#endif
