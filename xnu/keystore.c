/* Answers for AppleKeyStore, whose keys are in the iPhone's own hardware: no passcode, unlocked, and keys "wrapped" with
 * a fixed pattern. From m0xnu's disp.c (GPL-3.0). NOT ENCRYPTION: anyone with the phone's storage can undo it. */
#include <stdint.h>

typedef uint32_t u32;
#define allocate ((void *(*)(u32))0x80fb6775) /* AppleKeyStore's IOMalloc */
#define BAD_ARGUMENT ((int)0xe00002c2)
#define FAILED ((int)0xe00002bc)

int keystore_device_state(void *self, void *client, u32 handle, u32 flags, uint8_t *state) {
    (void)self; (void)client; (void)handle; (void)flags;
    if (state) {
        for (u32 i = 0; i < 42; i++) state[i] = 0;
        state[4] = 3;  /* no passcode */
        state[20] = 4; /* unlocked since boot */
    }
    return 0;
}

int keystore_configuration(void *self, u32 handle, void **out, u32 *length) {
    static const char empty[] = "<?xml version=\"1.0\"?><plist version=\"1.0\"><dict/></plist>";
    (void)self; (void)handle;
    if (!out || !length) return 0;
    char *p = allocate(sizeof empty - 1);
    if (!p) return -1;
    for (u32 i = 0; i < sizeof empty - 1; i++) p[i] = empty[i];
    *out = p;
    *length = sizeof empty - 1;
    return 0;
}

int keystore_find_aes(uint8_t *self) {
    if (!self) return 0;
    u32 *fields = (u32 *)(self + 0x88);
    fields[0] = 1; /* the driver: only compared with 0 */
    fields[1] = 64;
    fields[2] = 63;
    fields[3] = 64;
    self[0x98] = 1;
    return 1;
}

static uint64_t right(uint64_t v, u32 n) { return v >> n | v << (64 - n); }
static uint64_t left(uint64_t v, u32 n) { return v << n | v >> (64 - n); }
static uint64_t load(const uint8_t *p) {
    uint64_t v = 0;
    for (u32 i = 0; i < 8; i++) v |= (uint64_t)p[i] << i * 8;
    return v;
}
static void store(uint8_t *p, uint64_t v) {
    for (u32 i = 0; i < 8; i++) p[i] = v >> i * 8;
}

/* Something reversible in place of the hardware's AES: Speck-128 in CBC mode, with a known key. */
int keystore_aes(void *self, int encrypt, uint8_t *iv, uint8_t *cipher, uint8_t *plain, u32 length, u32 which,
                 const uint8_t *key, u32 key_length) {
    (void)self;
    if (!cipher || !plain || length & 15 || which < 1 || which > 7) return 0;
    uint8_t k[16];
    for (u32 i = 0; i < 16; i++) k[i] = 0x5a ^ (which * 29 + i * 17);
    if (which == 3 && key)
        for (u32 i = 0; i < key_length && i < 32; i++) k[i & 15] ^= key[i];
    uint64_t round[32], b = load(k), a = load(k + 8), v0 = iv ? load(iv) : 0, v1 = iv ? load(iv + 8) : 0;
    for (u32 i = 0; i < 32; i++) {
        round[i] = b;
        a = (right(a, 8) + b) ^ i;
        b = left(b, 3) ^ a;
    }
    for (u32 at = 0; at < length; at += 16) {
        if (encrypt) {
            uint64_t y = load(plain + at) ^ v0, x = load(plain + at + 8) ^ v1;
            for (u32 i = 0; i < 32; i++) {
                x = (right(x, 8) + y) ^ round[i];
                y = left(y, 3) ^ x;
            }
            store(cipher + at, v0 = y);
            store(cipher + at + 8, v1 = x);
        } else {
            uint64_t c0 = load(cipher + at), c1 = load(cipher + at + 8), y = c0, x = c1;
            for (u32 i = 32; i--;) {
                y = right(y ^ x, 3);
                x = left((x ^ round[i]) - y, 8);
            }
            store(plain + at, y ^ v0);
            store(plain + at + 8, x ^ v1);
            v0 = c0;
            v1 = c1;
        }
    }
    if (iv) { store(iv, v0); store(iv + 8, v1); }
    return 1;
}

/* "AKSW", the class, then the key with a pattern over it. */
static uint8_t pattern(u32 class, u32 i) { return 0x5a ^ (class * 17 + i * 31); }

int keystore_wrap(void *self, void *client, int bag, u32 class, u32 a4, u32 a5, const uint8_t *key, u32 length,
                  uint8_t *out, u32 *out_length, u32 *out_class) {
    (void)self; (void)client; (void)bag; (void)a4; (void)a5;
    if (!key || !length || length > 64 || !out_length || (out && *out_length < length + 8)) return BAD_ARGUMENT;
    *out_length = length + 8;
    if (out_class) *out_class = class;
    if (!out) return 0;
    for (u32 i = 0; i < 4; i++) { out[i] = "AKSW"[i]; out[4 + i] = class >> i * 8; }
    for (u32 i = 0; i < length; i++) out[8 + i] = key[i] ^ pattern(class, i);
    return 0;
}

int keystore_unwrap(void *self, void *client, int bag, u32 wanted, const uint8_t *in, u32 length, u32 flags,
                    uint8_t *out, u32 *out_length) {
    (void)self; (void)client; (void)bag; (void)wanted; (void)flags;
    if (!in || length <= 8 || !out_length || (out && *out_length < length - 8)) return BAD_ARGUMENT;
    u32 class = 0;
    for (u32 i = 0; i < 4; i++) {
        if (in[i] != "AKSW"[i]) return FAILED;
        class |= (u32)in[4 + i] << i * 8;
    }
    *out_length = length - 8;
    for (u32 i = 0; out && i < length - 8; i++) out[i] = in[8 + i] ^ pattern(class, i);
    return 0;
}
