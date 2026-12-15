#include "ads1118.h"
#include "summeas.h"
#include "tc_k.h"

void summeas_to_rec(const summeas_raw_t *m, uint32_t time_s, bool time_unset, sumrec_t *out)
{
    out->time_s = time_s;
    out->time_unset = time_unset;
    out->batt_mv = m->batt_mv;
    out->tc_open = false;
    const double cj = m->cj_ok ? ads1118_temp_c(m->cj_raw) : 25.0;
    out->board_c = m->cj_ok ? sumrec_board_from_c(cj) : 0;
    if (!m->tc_ok || !m->cj_ok) {
        out->tc_dc = SUMREC_TC_FAIL;   /* 냉접점을 모르면 열전대 온도도 못 믿음 */
        return;
    }
    /* 끊김: 꽉 찬 값, 또는 K형으로 나올 수 없는 전압(−6.458 ~ +54.886 mV 밖).
     * SUM v0.1 실측(12/15): 열전대를 안 꽂으면 꽉 찬 값이 아니라 +140 mV 근처로 뜸 → 범위로도 판정 */
    const double uv = ads1118_uv(m->tc_raw, ADS1118_PGA_0V256);
    if (ads1118_is_open(m->tc_raw) || uv > SUMMEAS_OPEN_UV_HI || uv < SUMMEAS_OPEN_UV_LO) {
        out->tc_open = true;
        out->tc_dc = SUMREC_TC_FAIL;
        return;
    }
    double hot;
    if (!tc_k_hot_c(uv, cj, &hot)) {
        out->tc_dc = SUMREC_TC_FAIL;   /* K형 범위 밖 */
        return;
    }
    out->tc_dc = sumrec_tc_from_c(hot);
}
