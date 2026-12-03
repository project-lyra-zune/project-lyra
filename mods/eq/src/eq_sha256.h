#ifndef EQ_SHA256_H
#define EQ_SHA256_H

/* --- Freestanding SHA-256 (FIPS 180-4, zero CRT dependencies) --- */

static const eq_u32 k_sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static eq_u32 rotr32(eq_u32 x, unsigned n)
{
    return (x >> n) | (x << (32u - n));
}

static eq_u32 read_be32(const eq_u8 *p)
{
    return ((eq_u32)p[0] << 24)
         | ((eq_u32)p[1] << 16)
         | ((eq_u32)p[2] << 8)
         | ((eq_u32)p[3]);
}

static void sha256_transform(eq_u32 state[8], const eq_u8 block[64])
{
    eq_u32 w[64];
    eq_u32 a, b, c, d, e, f, g, h;
    eq_u32 s0, s1, ch, maj, t1, t2;
    unsigned i;

    for (i = 0; i < 16u; ++i)
        w[i] = read_be32(block + i * 4u);
    for (i = 16u; i < 64u; ++i) {
        s0 = rotr32(w[i - 15u], 7u) ^ rotr32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3);
        s1 = rotr32(w[i - 2u], 17u) ^ rotr32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }

    a = state[0]; b = state[1]; c = state[2]; d = state[3];
    e = state[4]; f = state[5]; g = state[6]; h = state[7];

    for (i = 0; i < 64u; ++i) {
        s1 = rotr32(e, 6u) ^ rotr32(e, 11u) ^ rotr32(e, 25u);
        ch = (e & f) ^ ((~e) & g);
        t1 = h + s1 + ch + k_sha256_k[i] + w[i];
        s0 = rotr32(a, 2u) ^ rotr32(a, 13u) ^ rotr32(a, 22u);
        maj = (a & b) ^ (a & c) ^ (b & c);
        t2 = s0 + maj;

        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }

    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

static void eq_sha256_compute(const eq_u8 *data, eq_u32 len, eq_u8 digest[32])
{
    eq_u32 state[8];
    eq_u8 tail[64];
    eq_u32 offset = 0u;
    eq_u32 rem;
    eq_u32 bit_lo, bit_hi;
    unsigned i;

    state[0] = 0x6a09e667u; state[1] = 0xbb67ae85u;
    state[2] = 0x3c6ef372u; state[3] = 0xa54ff53au;
    state[4] = 0x510e527fu; state[5] = 0x9b05688cu;
    state[6] = 0x1f83d9abu; state[7] = 0x5be0cd19u;

    while (len - offset >= 64u) {
        sha256_transform(state, data + offset);
        offset += 64u;
    }

    rem = len - offset;
    for (i = 0; i < 64u; ++i)
        tail[i] = 0u;
    for (i = 0; i < rem; ++i)
        tail[i] = data[offset + i];
    tail[rem] = 0x80u;

    if (rem >= 56u) {
        sha256_transform(state, tail);
        for (i = 0; i < 64u; ++i)
            tail[i] = 0u;
    }

    bit_lo = len << 3;
    bit_hi = len >> 29;
    tail[56] = (eq_u8)(bit_hi >> 24);
    tail[57] = (eq_u8)(bit_hi >> 16);
    tail[58] = (eq_u8)(bit_hi >> 8);
    tail[59] = (eq_u8)(bit_hi);
    tail[60] = (eq_u8)(bit_lo >> 24);
    tail[61] = (eq_u8)(bit_lo >> 16);
    tail[62] = (eq_u8)(bit_lo >> 8);
    tail[63] = (eq_u8)(bit_lo);
    sha256_transform(state, tail);

    for (i = 0; i < 8u; ++i) {
        digest[i * 4u + 0u] = (eq_u8)(state[i] >> 24);
        digest[i * 4u + 1u] = (eq_u8)(state[i] >> 16);
        digest[i * 4u + 2u] = (eq_u8)(state[i] >> 8);
        digest[i * 4u + 3u] = (eq_u8)(state[i]);
    }
}

#endif
