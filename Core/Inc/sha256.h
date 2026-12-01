/* SHA-256 (FIPS 180-4) — 원격 갱신 파일 검사용. 맥 시험에서도 같은 코드로 돌림 */
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[8];
    uint64_t bits;
    uint8_t buf[64];
    size_t n;
} sha256_t;

void sha256_init(sha256_t *s);
void sha256_update(sha256_t *s, const uint8_t *d, size_t n);
void sha256_final(sha256_t *s, uint8_t out[32]);
