/* 셀 전압 계산 (보드 없이 맥에서 시험)
 *
 * 회로: 셀 → 100 kΩ / 100 kΩ 나눔 → PA0 (ADC12_INP0), 100 nF (Docs/GasMeter_19_펌웨어_주의.html 7번)
 * 3V3 자체가 ±1.5 % 흔들려서, 내부 기준 VREFINT 를 같이 재 VDDA 를 구하고 그 값으로 환산함
 *   VDDA = VREFINT_CAL × 3300 mV / VREFINT 원값   (VREFINT_CAL: 공장에서 3.3 V 로 잰 값, 0x08FFF810)
 *   셀   = 원값 × VDDA / 4095 × 2 + 보정값     (보정값: 생산 때 1점 보정, 설정에 저장)
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define BATT_ADC_MAX        4095u
#define BATT_DIVIDER_NUM    2u          /* (100 k + 100 k) / 100 k */
#define BATT_VREFINT_CAL_MV 3300u

uint32_t batt_vdda_mv(uint16_t vrefint_raw, uint16_t vrefint_cal);
/* 원값 · VDDA → 셀 mV (0 이하면 0, 65535 넘으면 65535) */
uint16_t batt_cell_mv(uint16_t raw, uint32_t vdda_mv, int16_t cal_offset_mv);

/* 배터리 없음 의심 (12/2 유섭님) — 1분마다 잰 셀 전압만으로 봄 (MCU 로 오는 충전 칩 상태 핀이 없음).
 * 문턱 값과 그 까닭은 app.h APP_BATT_GONE_* — 여기는 셈만 함 (보드 없이 맥에서 시험).
 *   뜀    = 이웃한 두 측정의 차가 jump_mv 이상이고 둘 중 높은 쪽이 high_mv 이상 (큰 짐 = LTE 가 켜진 · 꺼진 상태가 같은 두 측정만 견줌)
 *           — 배터리 없을 때 충전 칩이 내는 4.13–4.17 V 를 끼고 뛸 때만. 약한 셀이 LTE 로 한 분만 처지는 것은 안 셈 (12/3 검수 11번)
 *   의심  = 최근 window 번의 차 가운데 뜀이 jumps 번 이상
 *   풀림  = 차가 quiet_mv 이하인 측정이 clear_n 번 이어지고 그 사이 high_mv 아래 값이 있었음 (배터리가 붙어 셀 전압이 보임),
 *           아니면 clear_long 번 이어짐 — 배터리 없이 높은 쪽만 몇 분 이어져 풀리던 것 (12/3 검수 12번) */
typedef struct {
    uint16_t jump_mv;
    uint16_t quiet_mv;
    uint8_t window;         /* 1–8 */
    uint8_t jumps;
    uint8_t clear_n;
    uint16_t high_mv;       /* 충전 칩이 혼자 내는 높이 (12/3) */
    uint8_t clear_long;     /* 높은 값만 이어질 때 풀림까지 */
} batt_gone_cfg_t;

typedef struct {
    uint16_t prev_mv;       /* 지난 측정 (0 = 아직 없음) */
    bool prev_load;         /* 그때 큰 짐이 켜져 있었나 */
    uint8_t hist;           /* 최근 차: 비트 0 = 가장 새것, 1 = 뜀 */
    uint8_t quiet_n;        /* 잔잔한 차가 이어진 횟수 */
    bool quiet_low;         /* 그 잔잔한 동안 high_mv 아래 값이 있었음 */
    bool gone;              /* 의심 중 */
} batt_gone_t;

/* 측정 하나를 넣음 (처음엔 batt_gone_t 를 0 으로). mv 0 = 못 잼 → 그대로 둠. load = 잴 때 큰 짐(LTE 모듈)이 켜져 있나.
 * 의심 중이면 true */
bool batt_gone_step(batt_gone_t *g, const batt_gone_cfg_t *c, uint16_t mv, bool load);
