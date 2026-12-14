/**
 * Domi Relay (product B) - relay actuator installed in the electrical panel.
 *
 * Boards (selected automatically from the board you compile for):
 *   - Arduino Mega 2560 : 36 relays on D22..D53 + A0..A3 (same pins as the
 *                         existing home), uplink Serial, Serial1..3 = downlinks
 *                         for wired Domi Keys / other relays.
 *   - ESP32             : 16 relays, Wi-Fi or UART uplink, Serial2 downlink.
 *   - Raspberry Pi Pico : 16 relays on GP2..GP17, uplink Serial1 (GP0/GP1),
 *                         Pico W can use Wi-Fi.
 * Build options (-D flags, set by tools/domi.py):
 *   DOMI_RELAY_ACTIVE_HIGH=1  relay module switches on HIGH (default: LOW, like the existing panel)
 *   DOMI_USE_WIFI=1 DOMI_WIFI_SSID="..." DOMI_WIFI_PASS="..."
 *   DOMI_RS485_DE=<pin>       drive an RS-485 transceiver on the uplink
 *   DOMI_BAUD=<baud>          wired baud rate (default 115200; use 38400 or 9600 on long cables)
 *   DOMI_UPLINK_PORT=<0..3>   Mega only: which SerialN goes towards the hub (default 0).
 *                             Example in the existing house: first-floor Mega uplink Serial
 *                             (to the Pi), second-floor Mega uplink = the port wired to the
 *                             first-floor Mega; the Nanos hang on the remaining ports.
 * See docs/03_Firmware.md.
 */
#include <DomiPlatform.h>

#ifndef DOMI_FW_VERSION
#define DOMI_FW_VERSION DOMI_VERSION(1, 0, 0)
#endif
#ifndef DOMI_RELAY_ACTIVE_HIGH
#define DOMI_RELAY_ACTIVE_HIGH 0
#endif
#ifndef DOMI_BAUD
#define DOMI_BAUD 115200
#endif
#ifndef DOMI_UPLINK_PORT
#define DOMI_UPLINK_PORT 0
#endif
#ifndef DOMI_RS485_DE
#define DOMI_RS485_DE -1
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

#define AH DOMI_RELAY_ACTIVE_HIGH

#if defined(ARDUINO_AVR_MEGA2560)
static const DomiPin kOutputs[] = {
    {22, AH}, {23, AH}, {24, AH}, {25, AH}, {26, AH}, {27, AH}, {28, AH}, {29, AH},
    {30, AH}, {31, AH}, {32, AH}, {33, AH}, {34, AH}, {35, AH}, {36, AH}, {37, AH},
    {38, AH}, {39, AH}, {40, AH}, {41, AH}, {42, AH}, {43, AH}, {44, AH}, {45, AH},
    {46, AH}, {47, AH}, {48, AH}, {49, AH}, {50, AH}, {51, AH}, {52, AH}, {53, AH},
    {A0, AH}, {A1, AH}, {A2, AH}, {A3, AH}};
static const DomiPin kInputs[] = {{2, false}, {3, false}}; /* optional local buttons */
#define PN "DR-MEGA-36"
#define NUM_LINKS 4
#elif defined(ARDUINO_ARCH_ESP32)
static const DomiPin kOutputs[] = {
    {13, AH}, {14, AH}, {16, AH}, {17, AH}, {18, AH}, {19, AH}, {21, AH}, {22, AH},
    {23, AH}, {25, AH}, {26, AH}, {27, AH}, {32, AH}, {33, AH}, {4, AH}, {5, AH}};
static const DomiPin kInputs[] = {{34, true}, {35, true}};
#define PN "DR-ESP32-16"
#define NUM_LINKS 2
#elif defined(ARDUINO_ARCH_RP2040)
static const DomiPin kOutputs[] = {
    {2, AH}, {3, AH}, {4, AH}, {5, AH}, {6, AH}, {7, AH}, {8, AH}, {9, AH},
    {10, AH}, {11, AH}, {12, AH}, {13, AH}, {14, AH}, {15, AH}, {16, AH}, {17, AH}};
static const DomiPin kInputs[] = {{20, false}, {21, false}};
#define PN "DR-PICO-16"
#define NUM_LINKS 2
#else
#error "Domi Relay: unsupported board (use Mega 2560, ESP32 or Raspberry Pi Pico)"
#endif

static const domi_node_desc_t kDesc = {
    DOMI_DEV_RELAY, 1, DOMI_FW_VERSION, PN,
    (uint8_t)(sizeof(kOutputs) / sizeof(kOutputs[0])),
    (uint8_t)(sizeof(kInputs) / sizeof(kInputs[0])),
    0, 0, NUM_LINKS, 0};

static DomiPlatform g_domi;

void setup()
{
    DomiConfig cfg = {};
    cfg.desc = &kDesc;
    cfg.outputs = kOutputs;
    cfg.inputs = kInputs;
    cfg.status_led = DOMI_STATUS_LED;
    cfg.factory_reset_pin = -1;
    cfg.use_wifi = DOMI_USE_WIFI;
    cfg.wifi_ssid = DOMI_WIFI_SSID;
    cfg.wifi_pass = DOMI_WIFI_PASS;

#if defined(ARDUINO_AVR_MEGA2560)
    Serial.begin(DOMI_BAUD);
    Serial1.begin(DOMI_BAUD);
    Serial2.begin(DOMI_BAUD);
    Serial3.begin(DOMI_BAUD);
    /* Link 0 must be the uplink: swap the configured uplink port into slot 0. */
    Stream *ports[4] = {&Serial, &Serial1, &Serial2, &Serial3};
    const uint8_t up = DOMI_UPLINK_PORT & 3;
    Stream *tmp = ports[0];
    ports[0] = ports[up];
    ports[up] = tmp;
    cfg.links[0] = {ports[0], DOMI_RS485_DE};
    cfg.links[1] = {ports[1], -1};
    cfg.links[2] = {ports[2], -1};
    cfg.links[3] = {ports[3], -1};
#elif defined(ARDUINO_ARCH_ESP32)
    Serial.begin(DOMI_BAUD);
    Serial2.begin(DOMI_BAUD);
    cfg.links[0] = {&Serial, DOMI_RS485_DE};
    cfg.links[1] = {&Serial2, -1};
#elif defined(ARDUINO_ARCH_RP2040)
    Serial1.begin(DOMI_BAUD);
    Serial2.begin(DOMI_BAUD);
    cfg.links[0] = {&Serial1, DOMI_RS485_DE};
    cfg.links[1] = {&Serial2, -1};
#endif
    g_domi.begin(cfg);
}

void loop()
{
    g_domi.loop();
}
