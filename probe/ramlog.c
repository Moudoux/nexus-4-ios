#include "ramlog.h"

#define SIG 0x43474244u
#define BLOCK 128
#define ROOTS 16
#define POLY 0x11d
#define RAW_SIZE (RAMLOG_REGION - 12)
#define BLOCKS ((RAW_SIZE - ROOTS + BLOCK + ROOTS - 1) / (BLOCK + ROOTS))
#define DATA_SIZE (RAW_SIZE - (BLOCKS + 1) * ROOTS)

static volatile uint32_t *header; /* signature, start, size */
static volatile uint8_t *data;
static uint32_t used, synced;
static uint8_t exp_tab[255], log_tab[256], gen[ROOTS]; /* gen: logs, x^0 first */

static uint32_t mod255(uint32_t x) { while (x >= 255) x -= 255; return x; }

static void rs_init(void) {
    uint32_t x = 1;
    for (uint32_t i = 0; i < 255; i++) {
        exp_tab[i] = x;
        log_tab[x] = i;
        x <<= 1;
        if (x & 0x100) x ^= POLY;
    }
    uint8_t g[ROOTS + 1] = {1};
    for (uint32_t r = 0; r < ROOTS; r++) { /* times (x + a^r) */
        for (uint32_t j = r + 1; j > 0; j--)
            g[j] = g[j - 1] ^ (g[j] ? exp_tab[mod255(log_tab[g[j]] + r)] : 0);
        g[0] = exp_tab[mod255(log_tab[g[0]] + r)];
    }
    for (uint32_t j = 0; j < ROOTS; j++) gen[j] = log_tab[g[j]];
}

static void rs_encode(const volatile uint8_t *in, uint32_t n, volatile uint8_t *out) {
    uint8_t par[ROOTS] = {0};
    for (uint32_t i = 0; i < n; i++) {
        uint8_t fb = in[i] ^ par[0];
        for (uint32_t j = 0; j < ROOTS; j++) {
            uint8_t next = j + 1 < ROOTS ? par[j + 1] : 0;
            par[j] = next ^ (fb ? exp_tab[mod255(log_tab[fb] + gen[ROOTS - 1 - j])] : 0);
        }
    }
    for (uint32_t j = 0; j < ROOTS; j++) out[j] = par[j];
}

void ramlog_init(void *region) {
    rs_init();
    header = region;
    data = (volatile uint8_t *)region + 12;
    used = synced = 0;
    header[0] = SIG;
    header[1] = header[2] = 0;
    ramlog_sync();
}

/* Update the error correction, so what was written so far is a valid log. */
void ramlog_sync(void) {
    volatile uint8_t *parity = data + DATA_SIZE;
    for (uint32_t b = synced / BLOCK; b * BLOCK < used; b++) {
        uint32_t n = DATA_SIZE - b * BLOCK;
        rs_encode(data + b * BLOCK, n < BLOCK ? n : BLOCK, parity + b * ROOTS);
    }
    synced = used;
    header[1] = header[2] = used;
    rs_encode((volatile uint8_t *)header, 12, parity + BLOCKS * ROOTS);
}

void ramlog_write(const char *s, uint32_t n) {
    while (n-- && used < DATA_SIZE) data[used++] = *s++;
}
