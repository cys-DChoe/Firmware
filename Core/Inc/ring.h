/* 1분 기록 링 저장 — 외부 NOR 플래시(W25Q128)에 같은 길이(64 B)로 차례로 씀, 가득 차면 가장 오래된 섹터부터 지움
 *
 * 기록 한 칸 64 B (섹터 4 KB 에 64칸, 페이지 256 B 에 4칸 — 칸이 페이지를 넘지 않음):
 *   0–3   순번 seq (작은 쪽 먼저). 칸 번호와 같음: 주소 = 시작 + (seq mod 칸 수) × 64
 *   4–31  내용 앞 28 B (1분 보고 v2 는 여기에 다 들어감)
 *   32    표시: 비트0 1 = 아직 안 보냄, 0 = 보냄 (지우지 않고 1 → 0 으로만 고침)
 *   33    예비 FFh
 *   34–35 CRC-16/CCITT-FALSE (0–31, 작은 쪽 먼저)
 *   36–59 내용 뒤쪽 (28 B 넘는 것, 12/1: 1분 보고 v3 34 B) — 안 쓰면 FFh
 *   60    내용 길이 (FFh = 옛 칸: 28 B)
 *   61    LoRa 포트 (FFh = 옛 칸: 1 = 1분 보고) — 다른 종류의 기록도 같은 링에 넣을 수 있게
 *   62–63 CRC-16 (36–61, 작은 쪽 먼저) — 36–63 이 다 FFh 면 옛 칸(11/24–12/1 펌웨어가 쓴 v2 28 B)
 * 11/24 보고 v2(28 B)로 32 B 칸에 안 들어가 64 B 로 늘림 — 보관 273일 → 136일(요구 90일 이상).
 * 12/1: 내용 길이 · 포트를 뒤쪽에 둬서 옛 칸(v2)을 그대로 읽고(다시 보낼 때도 v2 로 나감) 켤 때 찾기도 그대로.
 *
 * 전원이 끊겨도: 쓰다 만 칸은 CRC 가 안 맞아 "없는 기록"으로 보고 건너뜀. 지우다 만 섹터는 다음 쓰기 때 다시 지움.
 * 뒤쪽이 있는 칸은 뒤쪽(36–63)을 먼저 쓰고 앞(0–35)을 나중에 씀 — 앞 CRC 가 맞으면 뒤쪽도 다 쓰인 것 (12/1 검수:
 * 한 번에 쓰다 끊기면 앞만 쓰이고 뒤쪽이 다 FFh 인 칸이 옛 칸(28 B)으로 읽힐 수 있었음).
 * 켤 때 ring_mount() 가 각 섹터 첫 기록만 읽어 마지막 위치를 찾음(3072섹터 × 64 B).
 * 32 B 칸으로 쓴 옛 기록은 CRC · 순번이 안 맞아 없는 기록으로 봄(보드는 v2 펌웨어로 처음 씀).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "w25q.h"

#define RING_REC_SIZE      64u
#define RING_REPORT_SIZE   28u        /* 옛 칸 내용 길이 (4–31) */
#define RING_PAYLOAD_MAX   52u        /* 내용 최대 (4–31 + 36–59) */
#define RING_PORT_REPORT   1u
#define RING_PER_SECTOR    (W25Q_SECTOR / RING_REC_SIZE)   /* 64 */
#define RING_DEFAULT_BASE  0u
#define RING_DEFAULT_SECTORS 3072u    /* 12 MB = 196,608칸 = 136일. 위 4 MB 는 나중 용도(펌웨어 받기 등)로 비워 둠 */
#define RING_90_DAYS       (90u * 1440u)

typedef enum {
    RING_OK = 0,
    RING_E_FLASH = -1,     /* 플래시 명령 실패 */
    RING_E_MISSING = -2,   /* 그 순번 기록이 없음(지워짐 · 쓰다 끊김 · 아직 안 씀) */
    RING_E_ARG = -3,
    RING_E_VERIFY = -4,    /* 두 번 써도 다시 읽은 값이 다름 */
} ring_err_t;

typedef struct {
    uint32_t seq;
    uint8_t report[RING_PAYLOAD_MAX];   /* 내용 (1분 보고) */
    uint8_t len;                        /* 내용 길이 */
    uint8_t port;                       /* LoRa 포트 (1 = 1분 보고) */
    bool sent;
} ring_rec_t;

typedef struct {
    const spi_dev_t *dev;
    uint32_t base;          /* 섹터 경계 */
    uint32_t sectors;
    uint32_t slots;         /* sectors × 128 */
    uint32_t next_seq;      /* 다음에 쓸 순번 */
    uint32_t oldest_seq;    /* 남아 있을 수 있는 가장 오래된 순번 */
    uint32_t skipped;       /* 쓰다 끊기거나 확인 실패로 버린 칸 수(켠 뒤) */
    bool dead;              /* 켤 때 플래시 · 링을 못 엶 — 모든 읽기 · 쓰기가 RING_E_FLASH (12/3 검수 10번) */
} ring_t;

ring_err_t ring_mount(ring_t *r, const spi_dev_t *dev, uint32_t base, uint32_t sectors);
/* 켤 때 외부 플래시 · 링을 못 열었을 때: 링을 '못 씀'으로 두고 계속 켬 (계량 · 1분 보고는 RAM 길로, 12/3 검수 10번).
 * 그 뒤 모든 링 함수는 플래시를 안 건드리고 RING_E_FLASH. 다음에 켤 때 다시 열어 봄 */
void ring_set_dead(ring_t *r);
/* 옛 모양 칸 하나 (1분 보고 28 B, 포트 1) */
ring_err_t ring_append(ring_t *r, const uint8_t report[RING_REPORT_SIZE], uint32_t *seq_out);
/* 아무 길이(1–52 B) · 포트. 길이 28 · 포트 1 이면 옛 모양 그대로 씀 */
ring_err_t ring_append_rec(ring_t *r, uint8_t port, const uint8_t *payload, uint8_t len, uint32_t *seq_out);
ring_err_t ring_read(const ring_t *r, uint32_t seq, ring_rec_t *out);
ring_err_t ring_last(const ring_t *r, ring_rec_t *out);        /* 켠 뒤 누적량 되살리기용 */
ring_err_t ring_mark_sent(const ring_t *r, uint32_t seq);
/* 최근 max_back 칸 안에서 아직 안 보낸 가장 오래된 기록의 순번 */
ring_err_t ring_find_unsent(const ring_t *r, uint32_t max_back, uint32_t *seq_out);
/* 같되 그 포트 칸만 (12/1: 1분 보고 다시 보내기가 이벤트 기록(포트 9)을 안 집게) */
ring_err_t ring_find_unsent_port(const ring_t *r, uint32_t max_back, uint8_t port, uint32_t *seq_out);

/* 맥 시험용 */
uint16_t ring_crc16(const uint8_t *p, uint32_t n);
