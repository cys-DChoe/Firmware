/* 한 번 재기 결과(변환기 원값 2개) → 기록 한 건 (계산만, 하드웨어 없음) */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "sumrec.h"

typedef struct {
    bool tc_ok;            /* 열전대 변환 성공 */
    int16_t tc_raw;        /* AIN0 − AIN1, PGA ±0.256 V */
    bool cj_ok;            /* 칩 안 온도 변환 성공 */
    int16_t cj_raw;
    uint16_t batt_mv;      /* MCU 가 잰 전원 전압 */
} summeas_raw_t;

#define SUMMEAS_OPEN_UV_HI 60000.0    /* K형 최대 54.886 mV(1372 °C) + 여유 */
#define SUMMEAS_OPEN_UV_LO (-7000.0)  /* K형 최소 −6.458 mV(−270 °C) − 여유 */

/* time_s · time_unset 은 부르는 쪽이 넣음 */
void summeas_to_rec(const summeas_raw_t *m, uint32_t time_s, bool time_unset, sumrec_t *out);
