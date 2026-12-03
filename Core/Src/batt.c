#include "batt.h"

uint32_t batt_vdda_mv(uint16_t vrefint_raw, uint16_t vrefint_cal)
{
    if (vrefint_raw == 0u) {
        return 0;
    }
    return ((uint32_t)vrefint_cal * BATT_VREFINT_CAL_MV + vrefint_raw / 2u) / vrefint_raw;
}

uint16_t batt_cell_mv(uint16_t raw, uint32_t vdda_mv, int16_t cal_offset_mv)
{
    const int32_t mv = (int32_t)(((uint64_t)raw * vdda_mv * BATT_DIVIDER_NUM + BATT_ADC_MAX / 2u) / BATT_ADC_MAX) +
                       cal_offset_mv;
    if (mv <= 0) {
        return 0;
    }
    return mv > 65535 ? 65535u : (uint16_t)mv;
}

bool batt_gone_step(batt_gone_t *g, const batt_gone_cfg_t *c, uint16_t mv, bool load)
{
    if (mv == 0u) {
        return g->gone;
    }
    /* LTE 가 켜지거나 꺼진 사이의 차는 안 견줌 — 셀이 낮을 때 LTE 짐으로 꺼졌다 돌아오는 폭을 뜀으로 세지 않게 */
    const bool cmp = g->prev_mv != 0u && g->prev_load == load;
    const uint16_t prev = g->prev_mv;
    const uint16_t d = !cmp ? 0u : (uint16_t)(mv > g->prev_mv ? mv - g->prev_mv : g->prev_mv - mv);
    g->prev_mv = mv;
    g->prev_load = load;
    const uint16_t hi = mv > prev ? mv : prev;
    g->hist = (uint8_t)((g->hist << 1) | ((cmp && d >= c->jump_mv && hi >= c->high_mv) ? 1u : 0u));   /* 안 견준 분도 한 칸 — 창은 분 수 */
    if (cmp) {
        if (d > c->quiet_mv) {
            g->quiet_n = 0u;
            g->quiet_low = false;
        } else {
            g->quiet_n = (uint8_t)(g->quiet_n < 255u ? g->quiet_n + 1u : 255u);
            if (mv < c->high_mv) {
                g->quiet_low = true;
            }
        }
    }
    uint8_t n = 0;
    for (uint8_t i = 0; i < c->window && i < 8u; i++) {
        n = (uint8_t)(n + ((g->hist >> i) & 1u));
    }
    if (!g->gone) {
        if (n >= c->jumps) {
            g->gone = true;
            g->quiet_n = 0;
            g->quiet_low = false;
        }
    } else if ((g->quiet_n >= c->clear_n && g->quiet_low) || g->quiet_n >= c->clear_long) {
        g->gone = false;
        g->hist = 0;                        /* 풀린 뒤엔 새로 셈 */
    }
    return g->gone;
}
