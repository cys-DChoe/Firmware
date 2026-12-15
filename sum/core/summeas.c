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
    if (ads1118_is_open(m->tc_raw)) {
        out->tc_open = true;
        out->tc_dc = SUMREC_TC_FAIL;
        return;
    }
    double hot;
    if (!tc_k_hot_c(ads1118_uv(m->tc_raw, ADS1118_PGA_0V256), cj, &hot)) {
        out->tc_dc = SUMREC_TC_FAIL;   /* K형 범위 밖 */
        return;
    }
    out->tc_dc = sumrec_tc_from_c(hot);
}
