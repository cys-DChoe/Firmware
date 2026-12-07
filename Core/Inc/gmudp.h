/* LTE UDP 보고 패킷 (12/7) — 암호화 + 서명. 맥 시험 · 서버(bench/server/gm_udp.py)와 같은 형식
 *
 * 왜: HTTPS 는 한 시간 묶음마다 TLS 를 새로 맺어 4–7 KB 가 붙음. UDP 는 맺는 과정이 없어 패킷 머리 · 서명 36 B + IP·UDP 28 B 만 붙음.
 *     TLS 가 빠지므로 패킷마다 여기서 암호화하고 서명함.
 *
 * 패킷 = 머리 24 B + 암호문 n B + 서명 12 B  (전체 최대 GMUDP_MAX)
 *   머리: [0] 종류 (0xA1 올림 · 0xA2 내림)  [1] 조각 번호 (올림은 0, 내림은 대답 하나가 여러 패킷일 때 0, 1, …)
 *         [2..3] 전체 길이 (큰 쪽 먼저)  [4..11] DevEUI  [12..15] 순번 ctr (큰 쪽 먼저 — 내림은 대답하는 올림의 ctr 그대로)
 *         [16..23] 머리 서명 hm = HMAC-SHA256(K_mac, "gm-udp hdr" ‖ 머리[0..15] ‖ [내림만: 대답하는 올림의 서명 12 B]) 의 앞 8 B
 *   서명 T = HMAC-SHA256(K_mac, 머리 24 B ‖ [내림만: 대답하는 올림의 서명 12 B] ‖ 평문) 의 앞 12 B
 *   암호문 = 평문 XOR ChaCha20(K_올림 또는 K_내림, nonce = T, 블록 셈 0)   (RFC 8439 의 ChaCha20)
 *   K_mac · K_올림 · K_내림 = HMAC-SHA256(기기 키 32 B, "gm-udp mac" · "gm-udp up" · "gm-udp dn")
 *
 * 머리 서명(12/7 3차 검수): T 는 풀어야(ChaCha20) 확인할 수 있어서, 진짜 DevEUI · 새 ctr 를 단 위조 패킷도 수신기 CPU 를 씀
 * (파이썬으로 1200 B 하나에 1 ms 쯤). hm 은 HMAC 한 번이라 풀기 전에 값싸게 거름 — 키 없이는 새 ctr 에 맞는 hm 을 못 만듦.
 * hm 입력은 'g'(0x67)로 시작하고 T 입력은 종류 바이트(0xA1 · 0xA2)로 시작해 둘이 섞이지 않음.
 *
 * nonce 를 평문에서 뽑으므로(SIV 꼴) 순번이 겹쳐도 같은 열쇠 줄이 다른 평문에 다시 쓰이지 않음 — 암호는 ctr 가 되돌아가도 안 깨짐.
 * 그래도 ctr 는 늘기만 해야 함: 수신기가 기기마다 받은 가장 큰 ctr 이하는 버림(다시 보내기 막기, 12/7 검수 막1). 계량기는 쓸 ctr 를
 * 플래시에 먼저 적어 두고 씀(counter_t.udp_ctr · app.c) — 시작값 = max(저장값, RTC 초).
 * 내림 서명은 올림 서명을 같이 묶음 → 계량기는 방금 보낸 패킷에 대한 대답만 받음 (옛 대답 · 명령을 다시 보내도 안 먹음).
 *
 * 평문:
 *   올림 = 기록 여러 개: [포트 1][길이 1][바이트 …]  (HTTPS 길의 "<DevEUI>,<포트>,<16진>" 줄 하나와 같은 내용)
 *   내림 = [상태 1 (0 = 받음 · 그 밖 = 거절)] [조각 수 1 (이 대답의 전체 조각 수 1–8, 조각마다 같은 값)] + 글 줄들 ("A,…" · "C,…" · "F,…", 줄마다 \n)
 *          조각 수가 0 이거나 8 을 넘거나 조각 번호 ≥ 조각 수면 계량기가 버림. 계량기는 조각을 다 받거나 첫 조각 뒤 2 s 가 지나야
 *          다음 패킷을 보냄 (12/7 검수 고1 — 전엔 첫 조각만 받고 바로 다음 패킷을 보내 늦은 조각을 버렸음) */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GMUDP_HDR        24u        /* 머리 16 B + 머리 서명 8 B */
#define GMUDP_HM         8u         /* 머리 서명 길이 (머리 [16..23]) */
#define GMUDP_TAG        12u
#define GMUDP_MAX        1200u      /* UDP 본문 최대 — IP·UDP 머리 28 B 를 더해도 1280 B(IPv6 최소 MTU) 아래라 길에서 안 쪼개짐 */
#define GMUDP_PLAIN_MAX  (GMUDP_MAX - GMUDP_HDR - GMUDP_TAG)   /* 1164 B — 1분 줄 31개(1116 B)가 한 패킷에 들어감 */
#define GMUDP_T_UP       0xA1u
#define GMUDP_T_DOWN     0xA2u

typedef struct {
    uint8_t mac[32], up[32], dn[32];
} gmudp_keys_t;

/* HMAC-SHA256 (RFC 2104). 세 토막을 이어 붙인 것에 대해 (없는 토막은 길이 0) */
void gmudp_hmac(const uint8_t *key, size_t klen, const uint8_t *a, size_t an, const uint8_t *b, size_t bn,
                const uint8_t *c, size_t cn, uint8_t out[32]);
/* ChaCha20 (RFC 8439 2.4): buf 를 제자리에서 XOR */
void gmudp_chacha20(const uint8_t key[32], const uint8_t nonce[12], uint32_t counter, uint8_t *buf, size_t n);
/* 기기 키 → 쓰는 키 셋 */
void gmudp_derive(const uint8_t master[32], gmudp_keys_t *k);

/* 패킷 만들기. out 은 n + 36 B 이상 (plain 이 out + GMUDP_HDR 자리여도 됨). bind = 내림일 때 대답하는 올림의 서명 12 B (올림은 NULL).
 * 쓴 길이를 돌려줌 (n 이 GMUDP_PLAIN_MAX 를 넘으면 0) */
size_t gmudp_seal(const gmudp_keys_t *k, bool down, uint8_t part, const uint8_t eui[8], uint32_t ctr, const uint8_t *bind,
                  const uint8_t *plain, size_t n, uint8_t *out);
/* 머리만 값싸게 확인 (풀지 않음): 종류 · 길이 칸 = len · 길이 범위 · 머리 서명(끝까지 견줌). bind = 내림일 때 올림 서명 12 B (올림은 NULL) */
bool gmudp_head_ok(const gmudp_keys_t *k, bool down, const uint8_t *pkt, size_t len, const uint8_t *bind);
/* 패킷 풀기: 머리(gmudp_head_ok) · 서명이 맞으면 0 이고 plain(len − 36 B 이상)에 평문, *n 에 길이. 틀리면 −1 —
 * 머리가 틀리면 풀지도 않음(plain 안 건드림), 서명이 틀리면 plain 을 0 으로 지움.
 * DevEUI · ctr · 조각 번호는 부르는 쪽이 아래 함수로 읽어 확인 */
int gmudp_open(const gmudp_keys_t *k, bool down, const uint8_t *pkt, size_t len, const uint8_t *bind, uint8_t *plain, size_t *n);

/* 머리 앞 16 B 읽기 (머리 서명 확인 전 값 — 믿으려면 gmudp_head_ok) */
static inline uint8_t gmudp_part(const uint8_t *p) { return p[1]; }
static inline size_t gmudp_len(const uint8_t *p) { return ((size_t)p[2] << 8) | p[3]; }
static inline const uint8_t *gmudp_eui(const uint8_t *p) { return p + 4; }
static inline uint32_t gmudp_ctr(const uint8_t *p)
{
    return ((uint32_t)p[12] << 24) | ((uint32_t)p[13] << 16) | ((uint32_t)p[14] << 8) | p[15];
}
