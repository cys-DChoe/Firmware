/* SUM 기록 저장 — SPI NOR 플래시(P25Q64SH 8 MB, 명령은 W25Q 와 같음)에 8 B 기록을 차례로 씀
 *
 * 영역 = 메타 섹터 1개 + 기록 섹터 N개 (각 4 KB).
 * 기록 섹터 = 머리 16 B + 기록 510칸 × 8 B.
 *   머리: 0–1 'S''L' · 2 머리 버전(1) · 3 예비 FFh · 4–7 log_id · 8–11 이 섹터 첫 기록 번호 · 12–13 CRC-16 (0–11) · 14–15 FFh
 *   기록 번호 = 섹터 첫 번호 + 칸 위치. 칸이 다 FFh 거나 비트 7(상태 바이트) 이 1 이면 없는 기록.
 * 메타 섹터 = 8 B 칸 512개, 맨 끝으로 쓴 칸이 최신: 0–3 확인받은 다음 번호(ack_next) · 4–7 그 값의 비트 반전.
 *   다 차면 지우고 처음부터.
 * 다 차면 가장 오래된 섹터(510건)를 지우고 이어 씀. 확인을 받았어도 일부러 지우지 않음.
 * 전원이 끊겨도: 쓰다 끊긴 칸은 비트 7 이 1(지운 상태)로 남아 없는 기록이 됨. 다음 쓰기는 그 다음 칸부터.
 * 켤 때 sumlog_mount() 가 섹터 머리만 읽어 쓰는 중인 섹터를 찾고, 그 섹터 안을 훑어 다음 칸을 정함.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "sumrec.h"
#include "w25q.h"

#define SUMLOG_SECTOR       4096u
#define SUMLOG_HDR          16u
#define SUMLOG_PER_SECTOR   ((SUMLOG_SECTOR - SUMLOG_HDR) / SUMREC_SIZE)   /* 510 */
#define SUMLOG_P25Q64_JEDEC 0x856017u
#define SUMLOG_P25Q64_SIZE  (8u * 1024u * 1024u)
#define SUMLOG_META_SLOTS   (SUMLOG_SECTOR / 8u)

typedef enum {
    SUMLOG_OK = 0,
    SUMLOG_E_FLASH = -1,
    SUMLOG_E_ARG = -2,
    SUMLOG_E_MISSING = -3,   /* 그 번호 기록이 없음 */
    SUMLOG_E_ID = -4,        /* 플래시 ID 가 다름 */
} sumlog_err_t;

typedef struct {
    const spi_dev_t *dev;
    uint32_t base;           /* 메타 섹터 주소 (섹터 경계) */
    uint32_t sectors;        /* 기록 섹터 수 (2 이상) */
    uint32_t log_id;
    uint32_t next_seq;       /* 다음에 쓸 번호 */
    uint32_t oldest_seq;     /* 남아 있을 수 있는 가장 오래된 번호 */
    uint32_t ack_next;       /* 폰이 확인한 다음 번호 */
    uint32_t head_sec;       /* 쓰는 중인 섹터 (0..sectors-1) */
    uint32_t head_first;     /* 그 섹터 첫 번호 */
    uint32_t head_used;      /* 그 섹터에서 쓴(또는 버린) 칸 수 */
    uint32_t meta_used;      /* 메타 섹터에서 쓴 칸 수 */
} sumlog_t;

/* 플래시 ID 확인 (깨우기 포함). jedec = 0 이면 확인 안 함 */
sumlog_err_t sumlog_check_id(const spi_dev_t *dev, uint32_t jedec);
/* 켤 때. 올바른 머리가 하나도 없으면 new_log_id 로 새로 시작(첫 기록 섹터만 지움) */
sumlog_err_t sumlog_mount(sumlog_t *l, const spi_dev_t *dev, uint32_t base, uint32_t sectors, uint32_t new_log_id);
/* 기록 n건을 이어서 씀 (RAM 에 모은 것을 한 번에). 첫 번호를 seq_out 으로 */
sumlog_err_t sumlog_append(sumlog_t *l, const uint8_t *recs, uint32_t n, uint32_t *seq_out);
/* seq 부터 n건 읽기. 없는 번호 자리는 FFh × 8 로 채움. 범위는 부르는 쪽이 oldest..next 안으로 */
sumlog_err_t sumlog_read(const sumlog_t *l, uint32_t seq, uint32_t n, uint8_t *out);
/* 마지막으로 쓴 올바른 기록 (켤 때 시각 이어 세기용) */
sumlog_err_t sumlog_last(const sumlog_t *l, sumrec_t *out, uint32_t *seq_out);
sumlog_err_t sumlog_set_ack(sumlog_t *l, uint32_t ack_next);
/* 다 지우고 새 log_id 로 다시 시작 */
sumlog_err_t sumlog_format(sumlog_t *l, uint32_t new_log_id);

uint16_t sumlog_crc16(const uint8_t *p, uint32_t n);
