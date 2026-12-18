#include <math.h>
#include <string.h>
#include "persist.h"

static void put_f64(uint8_t *p, double v)
{
    uint64_t u;
    memcpy(&u, &v, 8);
    for (int i = 0; i < 8; i++) {
        p[i] = (uint8_t)(u >> (8 * i));
    }
}

static double get_f64(const uint8_t *p)
{
    uint64_t u = 0;
    for (int i = 0; i < 8; i++) {
        u |= (uint64_t)p[i] << (8 * i);
    }
    double v;
    memcpy(&v, &u, 8);
    return v;
}

static void put_u32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t get_u32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

void settings_default(settings_t *s)
{
    memset(s, 0, sizeof(*s));
    s->band = 7;    /* 국내 시험 KR920 */
}

size_t settings_pack(const settings_t *s, uint8_t *o)
{
    put_f64(o + 0, s->zero_pa);
    put_f64(o + 8, s->vent_p_pa);
    o[16] = s->band;
    o[17] = (uint8_t)((s->zero_set ? 1u : 0u) | (s->keys_set ? 2u : 0u) | (s->batt_cal_set ? 4u : 0u) | (s->sdp_off ? 8u : 0u) | (s->zero_auto ? 16u : 0u) |
                      ((s->zero_src & 7u) << 5));
    memcpy(o + 18, s->dev_eui, 8);
    memcpy(o + 26, s->app_eui, 8);
    memcpy(o + 34, s->app_key, 16);
    o[50] = (uint8_t)(uint16_t)s->batt_cal_mv;
    o[51] = (uint8_t)((uint16_t)s->batt_cal_mv >> 8);
    o[52] = (uint8_t)s->pg_fs_pa;
    o[53] = (uint8_t)(s->pg_fs_pa >> 8);
    return PERSIST_SETTINGS_LEN;
}

void settings_unpack(const uint8_t *in, settings_t *s)
{
    s->zero_pa = get_f64(in + 0);
    s->vent_p_pa = get_f64(in + 8);
    s->band = in[16];
    s->zero_set = (in[17] & 1u) != 0u;
    s->keys_set = (in[17] & 2u) != 0u;
    s->batt_cal_set = (in[17] & 4u) != 0u;
    s->sdp_off = (in[17] & 8u) != 0u;      /* 옛 판은 0 = 켬 */
    s->zero_auto = (in[17] & 16u) != 0u;   /* 옛 판은 0 = 버튼 영점 */
    s->zero_src = (uint8_t)(in[17] >> 5);  /* 옛 판은 0 = 모름 */
    memcpy(s->dev_eui, in + 18, 8);
    memcpy(s->app_eui, in + 26, 8);
    memcpy(s->app_key, in + 34, 16);
    s->batt_cal_mv = (int16_t)(uint16_t)(in[50] | in[51] << 8);
    s->pg_fs_pa = (uint16_t)(in[52] | in[53] << 8);
}

size_t counter_pack(const counter_t *c, uint8_t *o)
{
    put_f64(o + 0, c->total_nm3);
    put_f64(o + 8, c->total_m3);
    put_u32(o + 16, c->ring_next_seq);
    o[20] = (uint8_t)c->report_seq;
    o[21] = (uint8_t)(c->report_seq >> 8);
    put_u32(o + 22, c->vent_minutes);
    put_u32(o + 26, c->depletions);
    put_u32(o + 30, c->events);
    put_u32(o + 34, c->unix_s);
    put_u32(o + 38, c->leaks);
    o[42] = c->leak_active ? 1u : 0u;
    o[43] = (uint8_t)c->evt_seq;
    o[44] = (uint8_t)(c->evt_seq >> 8);
    put_u32(o + 45, c->leak_start_s);
    put_u32(o + 49, c->udp_ctr);
    return PERSIST_COUNTER_LEN;
}

void counter_unpack(const uint8_t *in, counter_t *c)
{
    c->total_nm3 = get_f64(in + 0);
    c->total_m3 = get_f64(in + 8);
    c->ring_next_seq = get_u32(in + 16);
    c->report_seq = (uint16_t)(in[20] | in[21] << 8);
    c->vent_minutes = get_u32(in + 22);
    c->depletions = get_u32(in + 26);
    c->events = get_u32(in + 30);
    c->unix_s = get_u32(in + 34);
    c->leaks = get_u32(in + 38);
    c->leak_active = (in[42] & 1u) != 0u;
    c->evt_seq = (uint16_t)(in[43] | in[44] << 8);   /* 옛 판은 0 */
    c->leak_start_s = get_u32(in + 45);
    c->udp_ctr = get_u32(in + 49);                   /* 옛 판(49 B 이하)은 0 */
}

nvlog_err_t settings_load(const nvlog_t *l, settings_t *s)
{
    uint8_t b[PERSIST_SETTINGS_LEN];
    const nvlog_err_t e = nvlog_load(l, b, sizeof(b), NULL);
    if (e != NVLOG_OK) {
        settings_default(s);
        return e;
    }
    settings_unpack(b, s);
    return NVLOG_OK;
}

nvlog_err_t settings_save(nvlog_t *l, const settings_t *s)
{
    uint8_t b[PERSIST_SETTINGS_LEN];
    return nvlog_save(l, b, settings_pack(s, b));
}

nvlog_err_t counter_load(const nvlog_t *l, counter_t *c)
{
    uint8_t b[PERSIST_COUNTER_LEN];
    const nvlog_err_t e = nvlog_load(l, b, sizeof(b), NULL);
    if (e != NVLOG_OK) {
        memset(c, 0, sizeof(*c));
        return e;
    }
    counter_unpack(b, c);
    return NVLOG_OK;
}

nvlog_err_t counter_save(nvlog_t *l, const counter_t *c)
{
    uint8_t b[PERSIST_COUNTER_LEN];
    return nvlog_save(l, b, counter_pack(c, b));
}

/* ---------- 교정값 (11/24 · 12/17 형식 2) ---------- */
static void put_f32(uint8_t *p, float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    put_u32(p, u);
}

static float get_f32(const uint8_t *p)
{
    const uint32_t u = get_u32(p);
    float f;
    memcpy(&f, &u, 4);
    return f;
}

/* 0 … hi 정수로 (NAN · 음수는 0) */
static uint32_t q_int(float v, uint32_t hi)
{
    if (!(v > 0.0f)) {
        return 0u;
    }
    const double r = floor((double)v + 0.5);
    return r >= (double)hi ? hi : (uint32_t)r;
}

float cal_quant(unsigned k, float v)
{
    switch (k) {
    case CAL_SDP_C_RE_MIN: return (float)q_int(v, 65535u);
    case CAL_Q_START: return (float)((double)q_int(v * 10000.0f, 65535u) / 10000.0);
    case CAL_FLOW_SRC: return (float)q_int(v, 3u);
    case CAL_ZERO_MODE: return (float)q_int(v, 15u);
    default: return v;
    }
}

size_t cal_pack(const cal_t *c, uint8_t *o)
{
    const bool v2 = (c->has >> CAL_N_V1) != 0u;     /* 새 칸(9–14)이 있을 때만 형식 2 — 없으면 앞 펌웨어도 읽는 형식 1 */
    unsigned at = 1u;
    o[0] = v2 ? 2u : 1u;                /* 형식 */
    o[at++] = (uint8_t)c->has;
    if (v2) {
        o[at++] = (uint8_t)(c->has >> 8);
    }
    for (unsigned k = 0; k < CAL_N_V1; k++, at += 4u) {
        put_f32(o + at, c->v[k]);
    }
    for (unsigned k = 0; k < 3u; k++, at += 2u) {
        o[at] = (uint8_t)c->thr_mv[k];              /* 작은 쪽 먼저 (이 파일의 다른 칸과 같음) */
        o[at + 1u] = (uint8_t)(c->thr_mv[k] >> 8);
    }
    if (!v2) {
        return PERSIST_CAL_V1_LEN;
    }
    put_f32(o + 41, c->v[CAL_SDP_C_RE_A]);
    put_f32(o + 45, c->v[CAL_SDP_C_RE_B]);
    const uint32_t re = q_int(c->v[CAL_SDP_C_RE_MIN], 65535u), qs = q_int(c->v[CAL_Q_START] * 10000.0f, 65535u);
    o[49] = (uint8_t)re;
    o[50] = (uint8_t)(re >> 8);
    o[51] = (uint8_t)qs;
    o[52] = (uint8_t)(qs >> 8);
    o[53] = (uint8_t)(q_int(c->v[CAL_FLOW_SRC], 3u) | q_int(c->v[CAL_ZERO_MODE], 15u) << 4);
    return PERSIST_CAL_LEN;
}

void cal_unpack(const uint8_t *in, cal_t *c)
{
    memset(c, 0, sizeof(*c));
    if (in[0] != 1u && in[0] != 2u) {
        return;                         /* 모르는 형식이면 기본값으로 */
    }
    const bool v2 = in[0] == 2u;
    unsigned at = 1u;
    c->has = in[at++];
    if (v2) {
        c->has |= (uint16_t)(in[at++] << 8);
    }
    for (unsigned k = 0; k < CAL_N_V1; k++, at += 4u) {
        c->v[k] = get_f32(in + at);
    }
    for (unsigned k = 0; k < 3u; k++, at += 2u) {
        c->thr_mv[k] = (uint16_t)(in[at] | in[at + 1u] << 8);   /* 옛 34 B 판은 0 (nvlog_load 가 채움) */
    }
    if (!v2) {
        return;                         /* 형식 1 (40 B · 옛 34 B): 새 칸은 안 넣은 것 = 기본값 */
    }
    c->v[CAL_SDP_C_RE_A] = get_f32(in + 41);
    c->v[CAL_SDP_C_RE_B] = get_f32(in + 45);
    c->v[CAL_SDP_C_RE_MIN] = (float)(in[49] | in[50] << 8);
    c->v[CAL_Q_START] = (float)((double)(in[51] | in[52] << 8) / 10000.0);
    c->v[CAL_FLOW_SRC] = (float)(in[53] & 3u);
    c->v[CAL_ZERO_MODE] = (float)(in[53] >> 4);
}

nvlog_err_t cal_load(const nvlog_t *l, cal_t *c)
{
    uint8_t b[PERSIST_CAL_LEN];
    const nvlog_err_t e = nvlog_load(l, b, sizeof(b), NULL);
    if (e != NVLOG_OK) {
        memset(c, 0, sizeof(*c));
        return e;
    }
    cal_unpack(b, c);
    return NVLOG_OK;
}

nvlog_err_t cal_save(nvlog_t *l, const cal_t *c)
{
    uint8_t b[PERSIST_CAL_LEN];
    return nvlog_save(l, b, cal_pack(c, b));
}
