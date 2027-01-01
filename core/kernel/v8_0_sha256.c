/* SPDX-License-Identifier: MIT */
/* corecrypto's AccelerateCrypto_SHA256_compress(state, blocks, data) for cores without the SHA-256 instructions (the
 * Pi 4's Cortex-A72). The kernel's copy uses SHA256H/SHA256SU0/1 on every round: each traps and is emulated, and
 * code signing hashes every page a program maps (40 % of the emulated kernel instructions sampled while processes
 * start). inject_el1_shim.py points the function's first word here. FIPS 180-4; general registers only, so the
 * caller's vector registers are untouched, as the original (which saves them) leaves them. */
#include <stddef.h>
#include <stdint.h>

/* The round constants, each inverted: 0x78a5636f, one of them, reads as an LSE instruction to inject_el1_shim.py's
 * scan for what an ARMv8.0 core lacks, and the table lies in the scanned code. */
static const uint32_t NOT_K[64] = {
    0xbd75d067, 0x8ec8bb6e, 0x4a3f0430, 0x164a245a, 0xc6a93da4, 0xa60eee0e, 0x6dc07d5b, 0x54e3a12a,
    0x27f85567, 0xed7ca4fe, 0xdbce7a41, 0xaaf3823c, 0x8d41a28b, 0x7f214e01, 0x6423f958, 0x3e640e8b,
    0x1b64963e, 0x1041b879, 0xf03e6239, 0xdbf35e33, 0xd216d390, 0xb58b7b55, 0xa34f5623, 0x89067725,
    0x67c1aead, 0x57ce3992, 0x4ffcd837, 0x40a68038, 0x391ff40c, 0x2a586eb8, 0xf9359cae, 0xebd6d698,
    0xd848f57a, 0xd1e4dec7, 0xb2d39203, 0xacc7f2ec, 0x9af58cab, 0x8995f544, 0x7e3d36d1, 0x6d8dd37a,
    0x5d40175e, 0x57e599b4, 0x3db4748f, 0x3893ae5c, 0x2e6d17e6, 0x2966f9db, 0x0bf1ca7a, 0xef955f8f,
    0xe65b3ee9, 0xe1c893f7, 0xd8b788b3, 0xcb4f434a, 0xc6e3f34c, 0xb12755b5, 0xa46335b0, 0x97d1900c,
    0x8b707d11, 0x875a9c90, 0x7b3787eb, 0x7338fdf7, 0x6f410005, 0x5baf9314, 0x41065c08, 0x398e870d,
};

static inline uint32_t ror(uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); }

void v8_sha256_compress(uint32_t state[8], size_t blocks, const uint8_t *data) {
    for (; blocks; --blocks, data += 64) {
        uint32_t w[16], s[8];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t)data[4 * i] << 24 | (uint32_t)data[4 * i + 1] << 16 | (uint32_t)data[4 * i + 2] << 8 |
                   data[4 * i + 3];
        for (int i = 0; i < 8; ++i) s[i] = state[i];
        for (int i = 0; i < 64; ++i) {
            uint32_t wi;
            if (i < 16) {
                wi = w[i];
            } else {
                const uint32_t a = w[(i + 1) & 15], b = w[(i + 14) & 15];
                wi = w[i & 15] += (ror(a, 7) ^ ror(a, 18) ^ (a >> 3)) + w[(i + 9) & 15] +
                                  (ror(b, 17) ^ ror(b, 19) ^ (b >> 10));
            }
            const uint32_t t1 = s[7] + (ror(s[4], 6) ^ ror(s[4], 11) ^ ror(s[4], 25)) +
                                ((s[4] & s[5]) ^ (~s[4] & s[6])) + ~NOT_K[i] + wi;
            const uint32_t t2 = (ror(s[0], 2) ^ ror(s[0], 13) ^ ror(s[0], 22)) +
                                ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
            s[7] = s[6];
            s[6] = s[5];
            s[5] = s[4];
            s[4] = s[3] + t1;
            s[3] = s[2];
            s[2] = s[1];
            s[1] = s[0];
            s[0] = t1 + t2;
        }
        for (int i = 0; i < 8; ++i) state[i] += s[i];
    }
}
