/**
 * @file sim_hal.c
 * @brief POSIX domi_hal_t for the device simulator. See sim_hal.h.
 */
#define _DEFAULT_SOURCE
#include "sim_hal.h"
#include "domi_crc.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static uint32_t s_millis(void *c)
{
    (void)c;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
}

static void s_link_write(void *c, uint8_t link, const uint8_t *d, uint16_t n)
{
    sim_ctx_t *s = (sim_ctx_t *)c;
    if (link != 0 || s->fd < 0) return;
    size_t off = 0;
    while (off < n) {
        const ssize_t w = write(s->fd, d + off, n - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN) { usleep(1000); continue; }
            return; /* the main loop notices the broken link on its next read */
        }
        off += (size_t)w;
    }
}

static int s_link_read(void *c, uint8_t link)
{
    sim_ctx_t *s = (sim_ctx_t *)c;
    if (link != 0 || s->fd < 0) return -1;
    uint8_t b;
    const ssize_t r = read(s->fd, &b, 1);
    if (r == 1) return b;
    if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR)) {
        close(s->fd);
        s->fd = -1;
        s->link_lost = 1;
    }
    return -1;
}

static void nvm_flush(sim_ctx_t *s)
{
    char tmp[600];
    snprintf(tmp, sizeof(tmp), "%s.tmp", s->nvm_path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    const size_t w = fwrite(s->nvm, 1, SIM_NVM_SIZE, f);
    fclose(f);
    if (w == SIM_NVM_SIZE) rename(tmp, s->nvm_path);
}

void sim_nvm_load(sim_ctx_t *s)
{
    memset(s->nvm, 0xFF, sizeof(s->nvm));
    FILE *f = fopen(s->nvm_path, "rb");
    if (!f) return;
    if (fread(s->nvm, 1, SIM_NVM_SIZE, f) != SIM_NVM_SIZE) memset(s->nvm, 0xFF, sizeof(s->nvm));
    fclose(f);
}

static bool s_nvm_read(void *c, uint16_t a, void *d, uint16_t n)
{
    sim_ctx_t *s = (sim_ctx_t *)c;
    if ((size_t)a + n > SIM_NVM_SIZE) return false;
    memcpy(d, &s->nvm[a], n);
    return true;
}

static bool s_nvm_write(void *c, uint16_t a, const void *d, uint16_t n)
{
    sim_ctx_t *s = (sim_ctx_t *)c;
    if ((size_t)a + n > SIM_NVM_SIZE) return false;
    memcpy(&s->nvm[a], d, n);
    nvm_flush(s);
    return true;
}

static uint32_t s_random(void *c)
{
    (void)c;
    uint32_t v = 0;
    const int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        if (read(fd, &v, sizeof(v)) != (ssize_t)sizeof(v)) v = 0;
        close(fd);
    }
    if (v == 0) v = s_millis(c) * 2654435761u;
    return v;
}

static void s_reboot(void *c) { ((sim_ctx_t *)c)->reboot_requested = 1; }

static void s_output(void *c, uint8_t p, bool on)
{
    sim_ctx_t *s = (sim_ctx_t *)c;
    if (p >= DOMI_MAX_OUTPUTS) return;
    if (s->outputs[p] != on || !s->quiet) printf("OUT %u %u\n", p, on ? 1u : 0u);
    s->outputs[p] = on;
    fflush(stdout);
}

static bool s_input(void *c, uint8_t i) { return i < DOMI_MAX_INPUTS && ((sim_ctx_t *)c)->inputs[i]; }

static void s_led(void *c, uint8_t i, bool on)
{
    sim_ctx_t *s = (sim_ctx_t *)c;
    if (i >= DOMI_MAX_LEDS || s->leds[i] == on) return;
    s->leds[i] = on;
    if (!s->quiet) { printf("LED %u %u\n", i, on ? 1u : 0u); fflush(stdout); }
}

static bool s_sensor(void *c, uint8_t i, domi_sensor_sample_t *out)
{
    if (i >= DOMI_MAX_SENSORS) return false;
    *out = ((sim_ctx_t *)c)->sensors[i];
    return true;
}

static int16_t s_temp(void *c) { (void)c; return 235; /* 23.5 C */ }
static uint16_t s_free_ram(void *c) { (void)c; return 65535u; }

static uint8_t s_fw_begin(void *c, uint32_t size, uint32_t version)
{
    sim_ctx_t *s = (sim_ctx_t *)c;
    if (size == 0u || size > 4u * 1024u * 1024u) return DOMI_ST_INVALID_PARAM;
    s->fw_size = size;
    s->fw_new_version = version;
    s->fw_written = 0;
    s->fw_crc = DOMI_CRC32_INIT;
    s->fw_armed = 0;
    printf("FW BEGIN size=%u version=0x%08x\n", size, version);
    fflush(stdout);
    return DOMI_ST_OK;
}

static uint8_t s_fw_write(void *c, uint32_t off, const uint8_t *d, uint16_t n)
{
    sim_ctx_t *s = (sim_ctx_t *)c;
    if (off != s->fw_written) return DOMI_ST_INVALID_PARAM;
    s->fw_crc = domi_crc32_update(s->fw_crc, d, n);
    s->fw_written += n;
    return DOMI_ST_OK;
}

static uint8_t s_fw_finish(void *c, uint32_t crc32)
{
    sim_ctx_t *s = (sim_ctx_t *)c;
    const uint32_t got = domi_crc32_final(s->fw_crc);
    if (s->fw_written != s->fw_size || got != crc32) {
        printf("FW FAIL crc=0x%08x expected=0x%08x\n", got, crc32);
        fflush(stdout);
        return DOMI_ST_CRC_ERROR;
    }
    s->fw_armed = 1;
    printf("FW OK\n");
    fflush(stdout);
    return DOMI_ST_OK;
}

static void s_fw_abort(void *c) { ((sim_ctx_t *)c)->fw_armed = 0; }

static void s_notify(void *c, uint8_t what, uint32_t arg)
{
    sim_ctx_t *s = (sim_ctx_t *)c;
    static const char *const states[] = {"BOOT", "PAIRING", "WAKING", "READY", "FW_UPDATE"};
    switch (what) {
    case DOMI_NOTIFY_STATE:
        printf("STATE %s\n", arg < 5u ? states[arg] : "?");
        break;
    case DOMI_NOTIFY_PAIRED: printf("PAIRED 0x%04x\n", arg); break;
    case DOMI_NOTIFY_UNPAIRED: printf("UNPAIRED\n"); break;
    case DOMI_NOTIFY_ERROR: printf("ERROR 0x%02x\n", arg); break;
    case DOMI_NOTIFY_IDENTIFY: printf("IDENTIFY\n"); break;
    default: break;
    }
    (void)s;
    fflush(stdout);
}

const domi_hal_t SIM_HAL = {
    s_millis, s_link_write, s_link_read, s_nvm_read, s_nvm_write, s_random, s_reboot,
    NULL,             /* nvm_commit   */
    s_output, s_input, s_led, s_sensor,
    NULL,             /* watchdog     */
    NULL,             /* reset_reason */
    s_temp, s_free_ram,
    s_fw_begin, s_fw_write, s_fw_finish, s_fw_abort,
    s_notify
};
