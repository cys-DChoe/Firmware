/* 1분 보고 묶기 — 형식은 report.h 표 */
#include <math.h>
#include <string.h>
#include "report.h"

/* 눈금 (report.h 표와 같아야 함) */
#define K_TOTAL     10000.0     /* 0.0001 Nm³ */
#define K_FLOW      1000.0      /* 1 L/h = 0.001 Nm³/h */
#define K_DP        20.0        /* 0.05 Pa */
#define K_T         10.0        /* 0.1 °C */
#define K_SDP       50.0        /* 0.02 Pa */
#define K_PROBE     100.0       /* 0.01 °C (DS18B20 · 함체 안 온도) */
#define PATM_OFS    50000.0
#define BATT_OFS    2500u
#define BATT_STEP   10u

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static uint16_t get16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t get32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* 반올림해서 [lo, hi] 안으로. 잘렸으면 *clip = true. NaN 은 0 으로 두고 잘림 표시. */
static double fit(double x, double lo, double hi, bool *clip)
{
    if (isnan(x)) {
        *clip = true;
        return 0.0;
    }
    double r = round(x);
    if (r < lo) { *clip = true; return lo; }
    if (r > hi) { *clip = true; return hi; }
    return r;
}

/* 24 · 26 번 칸: NAN 이면 0x8000(없음), 아니면 ±32767 안으로 (0x8000 은 없음 표시라 피함) */
static uint16_t opt16(double x, double k, bool *clip)
{
    if (isnan(x)) {
        return REPORT_NONE16;
    }
    return (uint16_t)(int16_t)fit(x * k, -32767.0, 32767.0, clip);
}

static double unopt16(uint16_t v, double k) { return v == REPORT_NONE16 ? NAN : (int16_t)v / k; }

size_t report_encode(const report_t *r, uint8_t out[REPORT_LEN])
{
    bool clip = false;
    const uint32_t total = (uint32_t)fit(r->total_nm3 * K_TOTAL, 0.0, 4294967295.0, &clip);
    const uint16_t flow = (uint16_t)fit(r->flow_nm3h * K_FLOW, 0.0, 65535.0, &clip);
    const int16_t pg = (int16_t)fit(r->pg_pa, -32768.0, 32767.0, &clip);
    const int16_t dp = (int16_t)fit(r->dp_pa * K_DP, -32768.0, 32767.0, &clip);
    const int16_t t = (int16_t)fit(r->t_c * K_T, -32768.0, 32767.0, &clip);
    const uint16_t patm = (uint16_t)fit(r->patm_pa - PATM_OFS, 0.0, 65535.0, &clip);
    double b = ((double)r->batt_mv - BATT_OFS) / BATT_STEP;
    const uint8_t batt = (uint8_t)fit(b, 0.0, 255.0, &clip);
    const uint16_t sdp = opt16(r->sdp_dp_pa, K_SDP, &clip);
    const uint16_t probe = opt16(r->t_probe_c, K_PROBE, &clip);
    const uint16_t box = opt16(r->t_box_c, K_PROBE, &clip);
    const uint32_t total_m3 = (uint32_t)fit(r->total_m3 * K_TOTAL, 0.0, 4294967295.0, &clip);

    uint16_t flags = r->flags;
    if (clip) {
        flags |= REPORT_F_CLIPPED;
    }

    out[0] = REPORT_VERSION;
    put16(&out[1], r->seq);
    put32(&out[3], r->unix_s);
    put32(&out[7], total);
    put16(&out[11], flow);
    put16(&out[13], (uint16_t)pg);
    put16(&out[15], (uint16_t)dp);
    put16(&out[17], (uint16_t)t);
    put16(&out[19], patm);
    out[21] = batt;
    put16(&out[22], flags);
    put16(&out[24], sdp);
    put16(&out[26], probe);
    put16(&out[28], box);
    put32(&out[30], total_m3);
    return REPORT_LEN;
}

bool report_decode(const uint8_t *in, size_t len, report_t *r)
{
    const bool v3 = (len == REPORT_LEN && in[0] == 3u);
    const bool v2 = v3 || (len == REPORT_V2_LEN && in[0] == 2u);
    const bool v1 = (len == REPORT_V1_LEN && in[0] == 1u);
    if (!v2 && !v1) {
        return false;
    }
    r->version = in[0];
    r->seq = get16(&in[1]);
    r->unix_s = get32(&in[3]);
    r->total_nm3 = get32(&in[7]) / K_TOTAL;
    r->flow_nm3h = get16(&in[11]) / K_FLOW;
    r->pg_pa = (int16_t)get16(&in[13]);
    r->dp_pa = (int16_t)get16(&in[15]) / K_DP;
    r->t_c = (int16_t)get16(&in[17]) / K_T;
    r->patm_pa = get16(&in[19]) + PATM_OFS;
    r->batt_mv = (uint16_t)(in[21] * BATT_STEP + BATT_OFS);
    r->flags = get16(&in[22]);
    r->sdp_dp_pa = v2 ? unopt16(get16(&in[24]), K_SDP) : NAN;
    r->t_probe_c = v2 ? unopt16(get16(&in[26]), K_PROBE) : NAN;
    r->t_box_c = v3 ? unopt16(get16(&in[28]), K_PROBE) : NAN;
    r->total_m3 = v3 ? get32(&in[30]) / K_TOTAL : NAN;
    return true;
}

/* 모양으로 1분 보고인지 봄: v1 24 · v2 28 · v3 34 B */
static bool is_report(const uint8_t *b, size_t len)
{
    return (len == REPORT_V1_LEN && b[0] == 1u) || (len == REPORT_V2_LEN && b[0] == 2u) || (len == REPORT_LEN && b[0] == 3u);
}

bool report_set_resent(uint8_t *b, size_t len)
{
    if (!is_report(b, len)) {
        return false;
    }
    put16(&b[22], (uint16_t)(get16(&b[22]) | REPORT_F_RESENT));
    return true;
}

bool report_peek_seq(const uint8_t *b, size_t len, uint16_t *seq)
{
    if (!is_report(b, len)) {
        return false;
    }
    *seq = get16(&b[1]);
    return true;
}

/* 이벤트 기록 부피: 0.1 L 단위, 넘침 · NAN 은 0xFFFFFFFF, 음수는 0 */
static uint32_t ev_vol(double v)
{
    if (isnan(v)) {
        return REPORT_EV_NONE32;
    }
    const double r = round(v * K_TOTAL);
    if (r <= 0.0) {
        return 0u;
    }
    return r >= 4294967295.0 ? REPORT_EV_NONE32 : (uint32_t)r;
}

static double ev_unvol(uint32_t v) { return v == REPORT_EV_NONE32 ? NAN : v / K_TOTAL; }

size_t report_event_encode(const report_event_t *e, uint8_t out[REPORT_EVENT_LEN])
{
    out[0] = REPORT_EVENT_VERSION;
    out[1] = e->kind;
    put16(&out[2], e->seq);
    put32(&out[4], e->start_s);
    if (e->kind == REPORT_EV_BATT_THR) {
        put16(&out[8], e->thr_mv[0]);
        put16(&out[10], e->thr_mv[1]);
        put16(&out[12], e->thr_mv[2]);
        out[14] = e->thr_set;
        memset(&out[15], 0xFF, 5);
        return REPORT_EVENT_LEN;
    }
    if (e->kind >= REPORT_EV_SENS_MISMATCH && e->kind <= REPORT_EV_MAX) {
        memcpy(&out[8], e->ext, REPORT_EV_EXT_LEN);     /* 12/17: report_ev_* 가 채운 12 B (종류 8–14) */
        return REPORT_EVENT_LEN;
    }
    put32(&out[8], e->dur_s);
    put32(&out[12], ev_vol(e->nm3));
    put32(&out[16], ev_vol(e->m3));
    return REPORT_EVENT_LEN;
}

uint16_t report_pa16(double pa)
{
    if (isnan(pa)) {
        return REPORT_EV_NONE16;
    }
    const double r = round(pa * 100.0);
    return (uint16_t)(int16_t)(r < -32767.0 ? -32767.0 : r > 32767.0 ? 32767.0 : r);
}

double report_unpa16(uint16_t v)
{
    return v == REPORT_EV_NONE16 ? NAN : (int16_t)v / 100.0;
}

static void ev_head(report_event_t *e, uint8_t kind, uint32_t start_s, uint32_t dur_s)
{
    memset(e, 0, sizeof(*e));
    e->kind = kind;
    e->start_s = start_s;
    e->dur_s = dur_s;
    e->nm3 = NAN;
    e->m3 = NAN;
}

void report_ev_sens(report_event_t *e, uint8_t kind, uint32_t start_s, uint32_t dur_s, double dp_hsc_pa, double dp_sdp_pa,
                    uint8_t info, uint8_t phase)
{
    ev_head(e, kind, start_s, dur_s);
    put32(&e->ext[0], dur_s);
    put16(&e->ext[4], report_pa16(dp_hsc_pa));
    put16(&e->ext[6], report_pa16(dp_sdp_pa));
    e->ext[8] = info;
    e->ext[9] = phase;
    e->ext[10] = e->ext[11] = 0xFFu;
}

void report_ev_zero(report_event_t *e, uint32_t unix_s, double old_pa, double new_pa, uint8_t method, uint8_t result,
                    double sdp_pa, double meas_pa, double spread_pa, uint8_t by)
{
    ev_head(e, REPORT_EV_ZERO, unix_s, 0u);
    put16(&e->ext[0], report_pa16(old_pa));
    put16(&e->ext[2], report_pa16(new_pa));
    e->ext[4] = method;
    e->ext[5] = result;
    put16(&e->ext[6], report_pa16(sdp_pa));
    put16(&e->ext[8], report_pa16(meas_pa));
    const double sp = round(spread_pa * 10.0);
    e->ext[10] = isnan(spread_pa) ? 0xFFu : sp < 0.0 ? 0u : sp > 254.0 ? 254u : (uint8_t)sp;
    e->ext[11] = by;
}

void report_ev_cal(report_event_t *e, uint32_t unix_s, uint16_t changed, uint8_t field, uint8_t via, float old_v, float new_v)
{
    ev_head(e, REPORT_EV_CAL, unix_s, 0u);
    put16(&e->ext[0], changed);
    e->ext[2] = field;
    e->ext[3] = via;
    uint32_t uo = 0xFFFFFFFFu, un = 0xFFFFFFFFu;
    if (field != 0u) {
        memcpy(&uo, &old_v, 4);
        memcpy(&un, &new_v, 4);
    }
    put32(&e->ext[4], uo);
    put32(&e->ext[8], un);
}

void report_ev_clock(report_event_t *e, uint32_t old_s, uint32_t new_s, bool unsynced, uint8_t via)
{
    ev_head(e, REPORT_EV_CLOCK, new_s, 0u);
    put32(&e->ext[0], old_s);
    put32(&e->ext[4], new_s);
    e->ext[8] = unsynced ? 1u : 0u;
    e->ext[9] = via;
    e->ext[10] = e->ext[11] = 0xFFu;
}

void report_ev_boot(report_event_t *e, uint32_t unix_s, uint8_t reason, uint8_t boot_cause, uint8_t code, uint32_t streak, uint8_t flags,
                    uint8_t mark_run, uint32_t pc, uint32_t fw_ver)
{
    ev_head(e, REPORT_EV_BOOT, unix_s, 0u);
    e->ext[0] = (uint8_t)((reason & 0x0Fu) | ((boot_cause & 0x0Fu) << 4));
    e->ext[1] = code;
    e->ext[2] = streak > 255u ? 255u : (uint8_t)streak;
    e->ext[3] = (uint8_t)((flags & 0x0Fu) | ((mark_run > 15u ? 15u : mark_run) << 4));
    put32(&e->ext[4], pc);
    put32(&e->ext[8], fw_ver);
}

void report_ev_lte(report_event_t *e, uint32_t unix_s, uint32_t fails, uint32_t streak, uint8_t step, uint8_t flags, uint8_t code,
                   uint8_t data, uint16_t err, uint8_t csq, uint32_t on_s)
{
    ev_head(e, REPORT_EV_LTE, unix_s, 0u);
    put16(&e->ext[0], fails > 65535u ? 65535u : (uint16_t)fails);
    e->ext[2] = streak > 255u ? 255u : (uint8_t)streak;
    e->ext[3] = (uint8_t)((step & 0x0Fu) | (flags & 0xF0u));
    e->ext[4] = code;
    e->ext[5] = data;
    put16(&e->ext[6], err);
    e->ext[8] = csq;
    e->ext[9] = 0xFFu;
    put16(&e->ext[10], on_s > 65535u ? 65535u : (uint16_t)on_s);
}

bool report_event_decode(const uint8_t *in, size_t len, report_event_t *e)
{
    if (len != REPORT_EVENT_LEN || in[0] != REPORT_EVENT_VERSION || in[1] < REPORT_EV_COOK || in[1] > REPORT_EV_MAX) {
        return false;
    }
    e->kind = in[1];
    e->seq = get16(&in[2]);
    e->start_s = get32(&in[4]);
    if (e->kind == REPORT_EV_BATT_THR) {
        e->dur_s = 0u;
        e->nm3 = NAN;
        e->m3 = NAN;
        e->thr_mv[0] = get16(&in[8]);
        e->thr_mv[1] = get16(&in[10]);
        e->thr_mv[2] = get16(&in[12]);
        e->thr_set = in[14];
        memset(e->ext, 0, sizeof(e->ext));
        return true;
    }
    memset(e->ext, 0, sizeof(e->ext));
    e->thr_mv[0] = e->thr_mv[1] = e->thr_mv[2] = 0u;
    e->thr_set = 0u;
    if (e->kind >= REPORT_EV_SENS_MISMATCH) {
        memcpy(e->ext, &in[8], REPORT_EV_EXT_LEN);
        e->dur_s = e->kind <= REPORT_EV_SENS_BAD ? get32(&in[8]) : 0u;
        e->nm3 = NAN;
        e->m3 = NAN;
        return true;
    }
    e->dur_s = get32(&in[8]);
    e->nm3 = ev_unvol(get32(&in[12]));
    e->m3 = ev_unvol(get32(&in[16]));
    return true;
}

/* 펌웨어 주의 7절: 3.5 V 경고 · 3.35 V 품질 B, 경계에서 0.1 V 폭(±50 mV)으로 오르내림 */
static bool hysteresis(uint16_t mv, uint16_t limit_mv, bool was_low)
{
    return was_low ? (mv < limit_mv + 50u) : (mv < limit_mv - 50u);
}

uint16_t report_battery_flags(uint16_t batt_mv, uint16_t prev_flags)
{
    uint16_t f = 0;
    if (hysteresis(batt_mv, 3500u, (prev_flags & REPORT_F_BATT_WARN) != 0)) {
        f |= REPORT_F_BATT_WARN;
    }
    if (hysteresis(batt_mv, 3350u, (prev_flags & REPORT_F_BATT_QUALITY) != 0)) {
        f |= REPORT_F_BATT_QUALITY;
    }
    return f;
}

size_t report_counts_encode(const report_counts_t *c, uint8_t out[REPORT_COUNTS_LEN])
{
    out[0] = REPORT_COUNTS_VERSION;
    put16(&out[1], c->seq);
    put32(&out[3], c->cooking);
    put32(&out[7], c->depletions);
    put32(&out[11], c->vent_minutes);
    put32(&out[15], c->leaks);
    return REPORT_COUNTS_LEN;
}

bool report_counts_decode(const uint8_t *in, size_t len, report_counts_t *c)
{
    if (len != REPORT_COUNTS_LEN || in[0] != REPORT_COUNTS_VERSION) {
        return false;
    }
    c->seq = get16(&in[1]);
    c->cooking = get32(&in[3]);
    c->depletions = get32(&in[7]);
    c->vent_minutes = get32(&in[11]);
    c->leaks = get32(&in[15]);
    return true;
}
