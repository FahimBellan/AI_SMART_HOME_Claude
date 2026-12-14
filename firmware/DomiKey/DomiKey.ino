/**
 * Domi Key (product A) - wall keypad: buttons + indicator LEDs.
 *
 * A Key never switches a light itself: it reports CLICK / LONG_PRESS events
 * to the hub (through a Domi Relay when wired to one). The hub decides what
 * each button does and can mirror light states on the LEDs.
 *
 * Boards:
 *   - Arduino Nano (ATmega328P): default 6 buttons D2..D7 (to GND, internal
 *     pull-up) + 5 LEDs D8..D12. Existing-home wiring (-DDOMI_KEY_PULLDOWN_11=1): 11
 *     buttons on D2..D12 with external pull-downs (active HIGH), no LEDs,
 *     exactly like the Nanos already installed in the house.
 *   - ESP32 / Raspberry Pi Pico (W): 8 buttons + 8 LEDs, UART or Wi-Fi uplink.
 * See docs/03_Firmware.md.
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
#ifndef DOMI_RS485_DE
#define DOMI_RS485_DE -1
#endif

#if defined(ARDUINO_AVR_NANO) || defined(ARDUINO_AVR_UNO)
#if defined(DOMI_KEY_PULLDOWN_11) && DOMI_KEY_PULLDOWN_11
static const DomiPin kInputs[] = {{2, true}, {3, true}, {4, true}, {5, true}, {6, true}, {7, true},
                                  {8, true}, {9, true}, {10, true}, {11, true}, {12, true}};
static const DomiPin kLeds[] = {{13, true}};
#define NUM_LEDS 0
#define PN "DK-NANO-11"
#else
static const DomiPin kInputs[] = {{2, false}, {3, false}, {4, false}, {5, false}, {6, false}, {7, false}};
static const DomiPin kLeds[] = {{8, true}, {9, true}, {10, true}, {11, true}, {12, true}};
#define NUM_LEDS 5
#define PN "DK-NANO-6"
#endif
#define FACTORY_PIN A0
#elif defined(ARDUINO_ARCH_ESP32)
static const DomiPin kInputs[] = {{13, false}, {14, false}, {16, false}, {17, false},
                                  {18, false}, {19, false}, {21, false}, {22, false}};
static const DomiPin kLeds[] = {{23, true}, {25, true}, {26, true}, {27, true},
                                {32, true}, {33, true}, {4, true}, {5, true}};
#define NUM_LEDS 8
#define PN "DK-ESP32-8"
#define FACTORY_PIN 0 /* BOOT button */
#elif defined(ARDUINO_ARCH_RP2040)
static const DomiPin kInputs[] = {{2, false}, {3, false}, {4, false}, {5, false},
                                  {6, false}, {7, false}, {8, false}, {9, false}};
static const DomiPin kLeds[] = {{10, true}, {11, true}, {12, true}, {13, true},
                                {14, true}, {15, true}, {16, true}, {17, true}};
#define NUM_LEDS 8
#define PN "DK-PICO-8"
#define FACTORY_PIN 22
#else
#error "Domi Key: unsupported board (use Nano, ESP32 or Raspberry Pi Pico)"
#endif

static const domi_node_desc_t kDesc = {
    DOMI_DEV_KEY, 1, DOMI_FW_VERSION, PN,
    0, (uint8_t)(sizeof(kInputs) / sizeof(kInputs[0])), NUM_LEDS, 0, 1, 0};

static DomiPlatform g_domi;

void setup()
{
    DomiConfig cfg = {};
    cfg.desc = &kDesc;
    cfg.inputs = kInputs;
    cfg.leds = kLeds;
    cfg.status_led = DOMI_STATUS_LED;
    cfg.factory_reset_pin = FACTORY_PIN;
    cfg.use_wifi = DOMI_USE_WIFI;
    cfg.wifi_ssid = DOMI_WIFI_SSID;
    cfg.wifi_pass = DOMI_WIFI_PASS;
#if defined(ARDUINO_ARCH_RP2040)
    Serial1.begin(DOMI_BAUD);
    cfg.links[0] = {&Serial1, DOMI_RS485_DE};
#else
    Serial.begin(DOMI_BAUD);
    cfg.links[0] = {&Serial, DOMI_RS485_DE};
#endif
    g_domi.begin(cfg);
}

void loop()
{
    g_domi.loop();
}
