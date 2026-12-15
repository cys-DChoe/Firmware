#include <string.h>
#include "sumrec.h"

uint8_t sumrec_batt_code(uint16_t mv)
{
    if (mv <= SUMREC_BATT_BASE_MV) {
        return 0;
    }
    const uint32_t c = ((uint32_t)mv - SUMREC_BATT_BASE_MV + SUMREC_BATT_STEP_MV / 2u) / SUMREC_BATT_STEP_MV;
    return (uint8_t)(c > SUMREC_ST_BATT_MASK ? SUMREC_ST_BATT_MASK : c);
}

uint16_t sumrec_batt_mv(uint8_t code)
{
    return (uint16_t)(SUMREC_BATT_BASE_MV + (uint16_t)(code & SUMREC_ST_BATT_MASK) * SUMREC_BATT_STEP_MV);
}

int16_t sumrec_tc_from_c(double c)
{
    const double v = c * 10.0;
    if (!(v == v)) {                 /* NaN */
        return SUMREC_TC_FAIL;
    }
    if (v >= 32766.0) {
        return 32766;
    }
    if (v <= -32768.0) {
        return -32768;
    }
    return (int16_t)(v >= 0.0 ? v + 0.5 : v - 0.5);
}

int8_t sumrec_board_from_c(double c)
{
    if (!(c == c)) {
        return 0;
    }
    if (c >= 127.0) {
        return 127;
    }
    if (c <= -128.0) {
        return -128;
    }
    return (int8_t)(c >= 0.0 ? c + 0.5 : c - 0.5);
}

void sumrec_pack(const sumrec_t *r, uint8_t out[SUMREC_SIZE])
{
    out[0] = (uint8_t)r->time_s;
    out[1] = (uint8_t)(r->time_s >> 8);
    out[2] = (uint8_t)(r->time_s >> 16);
    out[3] = (uint8_t)(r->time_s >> 24);
    const uint16_t t = (uint16_t)r->tc_dc;
    out[4] = (uint8_t)t;
    out[5] = (uint8_t)(t >> 8);
    out[6] = (uint8_t)r->board_c;
    out[7] = (uint8_t)(sumrec_batt_code(r->batt_mv) | (r->tc_open ? SUMREC_ST_TC_OPEN : 0u)
                       | (r->time_unset ? SUMREC_ST_TIME_UNSET : 0u));   /* 비트 7 = 0 */
}

bool sumrec_is_valid(const uint8_t in[SUMREC_SIZE]) { return (in[7] & SUMREC_ST_INVALID) == 0u; }

bool sumrec_is_erased(const uint8_t in[SUMREC_SIZE])
{
    for (uint32_t i = 0; i < SUMREC_SIZE; i++) {
        if (in[i] != 0xFFu) {
            return false;
        }
    }
    return true;
}

void sumrec_fill_invalid(uint8_t out[SUMREC_SIZE]) { memset(out, 0xFF, SUMREC_SIZE); }

bool sumrec_unpack(const uint8_t in[SUMREC_SIZE], sumrec_t *out)
{
    if (!sumrec_is_valid(in)) {
        return false;
    }
    out->time_s = (uint32_t)in[0] | (uint32_t)in[1] << 8 | (uint32_t)in[2] << 16 | (uint32_t)in[3] << 24;
    out->tc_dc = (int16_t)(uint16_t)(in[4] | (uint16_t)in[5] << 8);
    out->board_c = (int8_t)in[6];
    out->batt_mv = sumrec_batt_mv(in[7]);
    out->tc_open = (in[7] & SUMREC_ST_TC_OPEN) != 0u;
    out->time_unset = (in[7] & SUMREC_ST_TIME_UNSET) != 0u;
    return true;
}
