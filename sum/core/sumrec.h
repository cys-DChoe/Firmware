/* SUM 기록 한 건 (8 B, 형식 버전 1) — 설계 문서 4절 (https://claude.ai/artifact/Ea8F8soTTtrePFgxPsuYqt)
 *
 *   0–3  기기 시각, 초 (작은 쪽 먼저). 폰 시각을 받은 뒤에는 유닉스 시각(UTC)
 *   4–5  열전대 온도, 0.1 °C, 부호 있는 16비트. 32767 = 측정 실패
 *   6    보드 온도(냉접점), 1 °C, 부호 있는 8비트
 *   7    상태: 비트 0–4 전지 전압(2.00 V + 0.05 V × 값) · 비트 5 열전대 끊김 · 비트 6 시각 미확정 ·
 *        비트 7 = 0 이면 올바른 기록, 1 이면 기록 아님(지운 자리 · 쓰다 끊긴 칸 · 내려받기에서 없는 번호 자리)
 *
 * 비트 7 을 0 으로 쓰는 이유: NOR 플래시는 지우면 FFh 이고 앞 바이트부터 차례로 써지므로,
 * 마지막 바이트의 비트 7 이 0 이면 그 칸은 끝까지 써진 것.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define SUMREC_SIZE          8u
#define SUMREC_FORMAT        1u
#define SUMREC_TC_FAIL       32767      /* 열전대 온도 칸: 측정 실패 */
#define SUMREC_ST_BATT_MASK  0x1Fu
#define SUMREC_ST_TC_OPEN    0x20u
#define SUMREC_ST_TIME_UNSET 0x40u
#define SUMREC_ST_INVALID    0x80u
#define SUMREC_BATT_BASE_MV  2000u
#define SUMREC_BATT_STEP_MV  50u

typedef struct {
    uint32_t time_s;      /* 기기 시각 */
    int16_t tc_dc;        /* 열전대 온도 × 10 (SUMREC_TC_FAIL = 실패) */
    int8_t board_c;       /* 보드 온도 °C */
    uint16_t batt_mv;     /* 전지 전압 mV (2000–3550 으로 잘림, 50 mV 단위) */
    bool tc_open;
    bool time_unset;
} sumrec_t;

void sumrec_pack(const sumrec_t *r, uint8_t out[SUMREC_SIZE]);
/* 올바른 기록이면 true. false 면 out 은 건드리지 않음 */
bool sumrec_unpack(const uint8_t in[SUMREC_SIZE], sumrec_t *out);
bool sumrec_is_valid(const uint8_t in[SUMREC_SIZE]);
bool sumrec_is_erased(const uint8_t in[SUMREC_SIZE]);      /* 8 B 가 다 FFh */
void sumrec_fill_invalid(uint8_t out[SUMREC_SIZE]);        /* 없는 번호 자리 채움 (FFh × 8) */

/* 온도(°C, 실수) → 0.1 °C 칸 값. 범위 밖은 잘라 넣음 (실패 값 32767 과 안 겹치게 32766 까지) */
int16_t sumrec_tc_from_c(double c);
int8_t sumrec_board_from_c(double c);
uint8_t sumrec_batt_code(uint16_t mv);
uint16_t sumrec_batt_mv(uint8_t code);
