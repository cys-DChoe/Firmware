/* 원격 갱신 (OTA) — 받기 · 검사까지 (12/1). 플래시 · 서명 · 은행 바꾸기는 ota_ops_t 로만 만짐 (보드: ota_stm32.c, 맥 시험: 가짜)
 *
 * 파일(.ota) = 프로그램(bin, 0xFF 로 채움) + 꼬리 80 B. 전체 길이는 48 B 의 배수 (한 줄 = 48 B 라 모든 줄이 꽉 참).
 *   꼬리 = 설명 16 B + 서명 64 B
 *   설명 = "GMOT" · 판 번호 4(큰 쪽 먼저) · bin 길이 4 · 보드 1(2 = PCB3_2, 3 = PCB3_3) · 형식 1(= 1) · 0 0
 *   서명 = ECDSA P-256 r‖s, 서명한 값 = SHA-256(bin ‖ 설명)
 *
 * 받는 길 = LTE 보고 연결 (lte.c). 계량기가 "몇 번 줄부터 몇 줄" 을 달라는 줄을 POST 하면 서버가 대답 본문에 줄을 실어 줌:
 *   F,<줄 번호 4 hex>,<48 B = 96 hex>,<CRC-16 4 hex>      CRC = 줄 번호 2 B + 내용 48 B
 * 대답이 1500 B 씩 끊겨 읽혀 줄이 깨지거나 빠질 수 있음 → 줄마다 CRC, 받은 줄은 비트맵으로 세고 빠진 줄만 다시 달라고 함 (순서 상관없음).
 * 다 받으면 꼬리를 읽어 판 · 보드 · 길이를 맞춰 보고, 플래시에 쓰인 것을 다시 읽어 해시 → 서명 검사 → OTA_READY.
 * 그 뒤 부르는 쪽이 누적값을 저장하고 ota_activate (은행 바꾸고 다시 켬).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sha256.h"

#define OTA_LINE_BYTES   48u
#define OTA_META_LEN     16u
#define OTA_SIG_LEN      64u
#define OTA_TRAILER_LEN  (OTA_META_LEN + OTA_SIG_LEN)
#define OTA_MAX_SIZE     (448u * 1024u)                 /* 은행 512 KB 에서 뒤쪽은 남김 */
#define OTA_MAX_LINES    (OTA_MAX_SIZE / OTA_LINE_BYTES)
#define OTA_REQ_LINES    16u                            /* 한 번에 달라는 줄 수 (대답 본문 약 1.8 KB) */
#define OTA_REQ_S        8u                             /* 달라고 한 뒤 이만큼 지나도 다 안 오면 빠진 것부터 다시 */
#define OTA_STALL_S      900u                           /* 새 줄이 이만큼 안 오면 그만둠 (LTE 를 못 열면 앱이 5분마다 다시 여니 3번쯤 기회) */
#define OTA_TOTAL_S      3600u                          /* 시작부터 이만큼 지나도 못 받으면 그만둠 (LTE 를 끝없이 켜 두지 않게) */
#define OTA_ERASE_STEP   (16u * 1024u)                  /* 한 걸음에 지우는 양 */
#define OTA_HASH_STEP    (16u * 1024u)                  /* 한 걸음에 해시하는 양 */
#define OTA_FMT          1u

typedef enum { OTA_IDLE = 0, OTA_ERASE, OTA_FETCH, OTA_VERIFY, OTA_READY, OTA_FAILED } ota_state_t;

typedef enum {
    OTA_E_NONE = 0,
    OTA_E_SIZE = 1,         /* 길이가 0 · 너무 큼 · 48 의 배수 아님 */
    OTA_E_BOARD = 2,        /* 다른 보드용 */
    OTA_E_VERSION = 3,      /* 지금 돌고 있는 판과 같거나 더 옛 판 */
    OTA_E_BUSY = 4,         /* 이미 받는 중 */
    OTA_E_FLASH = 5,        /* 지우기 · 쓰기 · 읽기 실패 */
    OTA_E_META = 6,         /* 꼬리가 알린 것과 다름 (표 · 판 · 보드 · 길이 · 형식) */
    OTA_E_SIG = 7,          /* 서명이 틀림 */
    OTA_E_STALL = 8,        /* 줄이 안 옴 · 시간 넘김 */
    OTA_E_ABORT = 9,        /* 부르는 쪽이 그만둠 (셀 낮음 등) */
    /* 10 · 11 은 app.h (셀 낮음 · LTE 주소 없음) */
    OTA_E_ROLLED = 12,      /* 방금 되돌린 판 — 또 받으면 또 되돌림 (12/1 검수 c-9) */
} ota_err_t;

/* 새 판 시험 (보드에선 main.c 가 ota_trial_check 로 판단, 표식은 ota_stm32.c):
 *   확정 = 켠 뒤 OTA_CONFIRM_S 돌았고 보고가 한 번이라도 나감.
 *   기한 OTA_TRIAL_MAX_S 까지 확정을 못 하면 스스로 다시 켬 → 켠 횟수가 세어져 OTA_TRIAL_BOOTS 번 뒤 되돌림 (12/1 검수 c-8).
 *   30분: 확정 창 10분의 3배 · 첫 LTE 한 시간 묶음(켠 뒤 5분) · LoRa 가입 재시도(5분 + 10분) 두 번이 다 들어감.
 *   통신이 죽은 판은 30분 × 3번 + 켜는 시간 ≈ 1.5 시간 뒤 옛 판으로 돌아감 (기한이 없으면 영영 '시험 중') */
#define OTA_CONFIRM_S    600u
#define OTA_TRIAL_MAX_S  1800u
typedef enum { OTA_TRIAL_WAIT = 0, OTA_TRIAL_CONFIRM, OTA_TRIAL_RESET } ota_trial_t;
/* up_s = 켠 뒤 초, sent = 켠 뒤 보고가 한 번이라도 나감 */
ota_trial_t ota_trial_check(uint32_t up_s, bool sent);

typedef struct {
    int (*erase)(void *ctx, uint32_t off, uint32_t len);                    /* 받을 자리 [off, off+len) 을 지움 (섹터 단위로 올려 지워도 됨) */
    int (*write)(void *ctx, uint32_t off, const uint8_t *b, size_t n);      /* n = 48 (16 의 배수), 지운 자리에 한 번만 */
    int (*read)(void *ctx, uint32_t off, uint8_t *b, size_t n);
    int (*verify)(void *ctx, const uint8_t hash[32], const uint8_t sig[OTA_SIG_LEN]);   /* 0 = 서명 맞음 */
    int (*activate)(void *ctx);                                             /* 은행 바꾸고 다시 켬 — 보드에선 안 돌아옴 */
    void *ctx;
} ota_ops_t;

typedef struct {
    const ota_ops_t *ops;
    ota_state_t state;
    ota_err_t err;
    uint8_t board;              /* 이 보드 */
    uint32_t run_ver;           /* 지금 돌고 있는 판 */
    uint32_t refuse_ver;        /* 방금 되돌린 판 — 알려도 안 받음 (0 = 없음, ota_refuse) */
    uint32_t ver, size;         /* 받는 판 · 파일 길이 */
    uint16_t lines, got;        /* 줄 수 · 받은 줄 수 */
    uint16_t scan;              /* 이 앞은 다 받음 */
    uint16_t req_idx;           /* 마지막으로 달라고 한 것 */
    uint8_t req_n;
    bool req_out;
    uint32_t t_req, t_prog, t_begin;
    uint32_t pos;               /* 지우기 · 해시가 간 자리 */
    uint32_t bad_lines, dup_lines, reqs;
    sha256_t sha;
    uint8_t map[(OTA_MAX_LINES + 7u) / 8u];
} ota_t;

void ota_init(ota_t *o, const ota_ops_t *ops, uint8_t board, uint32_t run_ver);
/* 받기 시작. 받는 중이면 OTA_E_BUSY (같은 판이면 그대로 이어감 → OTA_E_NONE). 지금 판보다 새 판만 받음 (옛 판 · 같은 판 = OTA_E_VERSION) */
ota_err_t ota_begin(ota_t *o, uint32_t ver, uint32_t size, uint8_t board, uint32_t now_s);
/* 1 s 마다 부름: 지우기 · 해시를 한 걸음씩, 멈춤 판정 */
void ota_step(ota_t *o, uint32_t now_s);
/* 지금 줄을 달라고 해야 하나. true 면 *idx 부터 *n 줄을 달라고 보낼 것 (보냈다고 여김) */
bool ota_want(ota_t *o, uint16_t *idx, uint8_t *n, uint32_t now_s);
/* 서버가 준 줄 하나 ("F,..."). 새로 받아 썼으면 true */
bool ota_line(ota_t *o, const char *line, uint32_t now_s);
void ota_abort(ota_t *o, ota_err_t why);
/* 이 판은 알려도 안 받음 (OTA_E_ROLLED) — 되돌린 판 (main 이 ota_stm32_boot 의 refuse_ver 로 부름, 12/1 검수 c-9) */
void ota_refuse(ota_t *o, uint32_t ver);
bool ota_active(const ota_t *o);            /* 지우는 중 · 받는 중 · 검사 중 */
uint8_t ota_progress(const ota_t *o);       /* 0–100 % */
/* OTA_READY 일 때만: 은행 바꾸고 다시 켬 (보드에선 안 돌아옴). 실패면 false */
bool ota_activate(ota_t *o);
uint16_t ota_crc16(const uint8_t *d, size_t n);     /* CRC-16/CCITT-FALSE (시험 · 서버 대조용) */
const char *ota_err_name(ota_err_t e);
