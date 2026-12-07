/* LTE UDP 보고 패킷 — 설명은 gmudp.h */
#include <string.h>
#include "gmudp.h"
#include "sha256.h"

void gmudp_hmac(const uint8_t *key, size_t klen, const uint8_t *a, size_t an, const uint8_t *b, size_t bn,
                const uint8_t *c, size_t cn, uint8_t out[32])
{
    uint8_t k[64] = {0}, pad[64], inner[32];
    sha256_t s;
    if (klen > sizeof(k)) {                     /* 긴 키는 해시해서 씀 */
        sha256_init(&s);
        sha256_update(&s, key, klen);
        sha256_final(&s, k);
    } else {
        memcpy(k, key, klen);
    }
    for (size_t i = 0; i < sizeof(pad); i++) {
        pad[i] = (uint8_t)(k[i] ^ 0x36u);
    }
    sha256_init(&s);
    sha256_update(&s, pad, sizeof(pad));
    if (an > 0u) {
        sha256_update(&s, a, an);
    }
    if (bn > 0u) {
        sha256_update(&s, b, bn);
    }
    if (cn > 0u) {
        sha256_update(&s, c, cn);
    }
    sha256_final(&s, inner);
    for (size_t i = 0; i < sizeof(pad); i++) {
        pad[i] = (uint8_t)(k[i] ^ 0x5Cu);
    }
    sha256_init(&s);
    sha256_update(&s, pad, sizeof(pad));
    sha256_update(&s, inner, sizeof(inner));
    sha256_final(&s, out);
    memset(k, 0, sizeof(k));
    memset(pad, 0, sizeof(pad));
}

static uint32_t rotl(uint32_t v, unsigned n) { return (v << n) | (v >> (32u - n)); }
static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

#define QR(a, b, c, d) \
    do { \
        a += b; d ^= a; d = rotl(d, 16); \
        c += d; b ^= c; b = rotl(b, 12); \
        a += b; d ^= a; d = rotl(d, 8); \
        c += d; b ^= c; b = rotl(b, 7); \
    } while (0)

void gmudp_chacha20(const uint8_t key[32], const uint8_t nonce[12], uint32_t counter, uint8_t *buf, size_t n)
{
    uint32_t st[16] = {0x61707865u, 0x3320646Eu, 0x79622D32u, 0x6B206574u};
    for (int i = 0; i < 8; i++) {
        st[4 + i] = le32(key + 4 * i);
    }
    st[13] = le32(nonce);
    st[14] = le32(nonce + 4);
    st[15] = le32(nonce + 8);
    for (size_t off = 0; off < n; off += 64u) {
        uint32_t x[16];
        st[12] = counter++;
        memcpy(x, st, sizeof(x));
        for (int r = 0; r < 10; r++) {
            QR(x[0], x[4], x[8], x[12]);
            QR(x[1], x[5], x[9], x[13]);
            QR(x[2], x[6], x[10], x[14]);
            QR(x[3], x[7], x[11], x[15]);
            QR(x[0], x[5], x[10], x[15]);
            QR(x[1], x[6], x[11], x[12]);
            QR(x[2], x[7], x[8], x[13]);
            QR(x[3], x[4], x[9], x[14]);
        }
        const size_t m = n - off < 64u ? n - off : 64u;
        for (size_t i = 0; i < m; i++) {
            const uint32_t w = x[i / 4u] + st[i / 4u];
            buf[off + i] ^= (uint8_t)(w >> (8u * (i % 4u)));
        }
    }
    memset(st, 0, sizeof(st));
}

void gmudp_derive(const uint8_t master[32], gmudp_keys_t *k)
{
    gmudp_hmac(master, 32, (const uint8_t *)"gm-udp mac", 10, NULL, 0, NULL, 0, k->mac);
    gmudp_hmac(master, 32, (const uint8_t *)"gm-udp up", 9, NULL, 0, NULL, 0, k->up);
    gmudp_hmac(master, 32, (const uint8_t *)"gm-udp dn", 9, NULL, 0, NULL, 0, k->dn);
}

/* 머리 서명 hm = HMAC(K_mac, "gm-udp hdr" ‖ 머리[0..15] ‖ bind) — 앞 GMUDP_HM B 만 씀 */
static void head_mac(const gmudp_keys_t *k, const uint8_t *pkt, const uint8_t *bind, uint8_t out[32])
{
    gmudp_hmac(k->mac, 32, (const uint8_t *)"gm-udp hdr", 10, pkt, 16, bind, bind != NULL ? GMUDP_TAG : 0u, out);
}

size_t gmudp_seal(const gmudp_keys_t *k, bool down, uint8_t part, const uint8_t eui[8], uint32_t ctr, const uint8_t *bind,
                  const uint8_t *plain, size_t n, uint8_t *out)
{
    if (n > GMUDP_PLAIN_MAX) {
        return 0u;
    }
    const size_t len = GMUDP_HDR + n + GMUDP_TAG;
    uint8_t mac[32];
    if (plain != out + GMUDP_HDR) {
        memmove(out + GMUDP_HDR, plain, n);     /* 머리를 쓰기 전에 옮김 (겹쳐도 됨) */
    }
    out[0] = down ? GMUDP_T_DOWN : GMUDP_T_UP;
    out[1] = part;
    out[2] = (uint8_t)(len >> 8);
    out[3] = (uint8_t)len;
    memcpy(out + 4, eui, 8);
    out[12] = (uint8_t)(ctr >> 24);
    out[13] = (uint8_t)(ctr >> 16);
    out[14] = (uint8_t)(ctr >> 8);
    out[15] = (uint8_t)ctr;
    head_mac(k, out, bind, mac);
    memcpy(out + 16, mac, GMUDP_HM);
    gmudp_hmac(k->mac, 32, out, GMUDP_HDR, bind, bind != NULL ? GMUDP_TAG : 0u, out + GMUDP_HDR, n, mac);
    gmudp_chacha20(down ? k->dn : k->up, mac, 0u, out + GMUDP_HDR, n);
    memcpy(out + GMUDP_HDR + n, mac, GMUDP_TAG);
    return len;
}

bool gmudp_head_ok(const gmudp_keys_t *k, bool down, const uint8_t *pkt, size_t len, const uint8_t *bind)
{
    if (len < GMUDP_HDR + GMUDP_TAG || len > GMUDP_MAX || gmudp_len(pkt) != len || pkt[0] != (down ? GMUDP_T_DOWN : GMUDP_T_UP)) {
        return false;
    }
    uint8_t mac[32], diff = 0;
    head_mac(k, pkt, bind, mac);
    for (size_t i = 0; i < GMUDP_HM; i++) {     /* 걸린 시간으로 어디가 틀렸는지 새지 않게 끝까지 견줌 */
        diff |= (uint8_t)(mac[i] ^ pkt[16 + i]);
    }
    return diff == 0u;
}

int gmudp_open(const gmudp_keys_t *k, bool down, const uint8_t *pkt, size_t len, const uint8_t *bind, uint8_t *plain, size_t *n)
{
    *n = 0u;
    if (!gmudp_head_ok(k, down, pkt, len, bind)) {
        return -1;                              /* 머리가 틀리면 풀지도 않음 (값싼 거름) */
    }
    const size_t pn = len - GMUDP_HDR - GMUDP_TAG;
    const uint8_t *tag = pkt + GMUDP_HDR + pn;
    uint8_t mac[32];
    memcpy(plain, pkt + GMUDP_HDR, pn);
    gmudp_chacha20(down ? k->dn : k->up, tag, 0u, plain, pn);
    gmudp_hmac(k->mac, 32, pkt, GMUDP_HDR, bind, bind != NULL ? GMUDP_TAG : 0u, plain, pn, mac);
    uint8_t diff = 0;
    for (size_t i = 0; i < GMUDP_TAG; i++) {    /* 걸린 시간으로 어디가 틀렸는지 새지 않게 끝까지 견줌 */
        diff |= (uint8_t)(mac[i] ^ tag[i]);
    }
    if (diff != 0u) {
        memset(plain, 0, pn);
        return -1;
    }
    *n = pn;
    return 0;
}
