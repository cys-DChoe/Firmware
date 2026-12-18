#include <math.h>
#include <stdio.h>
#include <string.h>
#include "app.h"
#include "lowpower.h"

static void boot_zero(app_t *a);
static bool zero_store(app_t *a, double z, bool autoz, uint8_t src);
static bool zero_remote(app_t *a);
static void evq_push(app_t *a, const report_event_t *e);
static void live_take(app_t *a, bool got, const meter_sample_t *s);
static bool live_work(app_t *a, uint32_t now, bool lora_idle);
static bool ota_cmd(app_t *a, const uint8_t *d);
static bool ota_busy(const app_t *a);
static void ota_work(app_t *a);
static bool ota_put_lte(app_t *a, const uint8_t *b, size_t n);
static bool cal_lte_put(app_t *a);
static void ota_lora_end(app_t *a, bool ok);
static void evt_drain(app_t *a, uint32_t now);
static void evt_put(app_t *a, report_event_t *e);
static void gone_work(app_t *a, uint32_t now);
static void sens_work(app_t *a, uint32_t now);
static void udp_ctr_work(app_t *a);
static bool hourly_mode(const app_t *a);

static void say(app_t *a, const char *m)
{
    if (a->hw.log != NULL) {
        a->hw.log(a->hw.ctx, m);
    }
}

/* ── 백업 칸 (app.h app_keep_t): LTE 표식 · 이어진 실패 수 · 표식이 남은 채 켜진 수 (12/17) ── */
static void keep_save(app_t *a)
{
    if (a->keep.set != NULL) {
        a->keep.set(a->keep.ctx, APP_KEEP_MAGIC | ((uint32_t)a->mark_run << 16) | ((uint32_t)a->ls_streak << 8) |
                                 (a->ls_mark ? APP_KEEP_MARK : 0u));
    }
}

/* LTE 표식: 모듈을 켜기 바로 앞에 적고 그 켬이 끝나면 지움 — 그 사이 재시작되면 켤 때 남아 있음 */
static void lte_mark(app_t *a, bool on)
{
    if (a->ls_mark != on) {
        a->ls_mark = on;
        keep_save(a);
    }
}

uint8_t app_lte_backoff_step(uint32_t streak)
{
    return streak <= 1u ? 0u : streak >= APP_LTE_BO_STEPS ? (uint8_t)(APP_LTE_BO_STEPS - 1u) : (uint8_t)(streak - 1u);
}

uint32_t app_lte_backoff_s(uint32_t streak)
{
    static const uint32_t GAP[APP_LTE_BO_STEPS] = {APP_LTE_HOUR_S, 2u * APP_LTE_HOUR_S, 4u * APP_LTE_HOUR_S, 6u * APP_LTE_HOUR_S};
    return GAP[app_lte_backoff_step(streak)];
}

/* 켠 뒤 첫 한 시간 묶음까지: 평소 5분. 켤 때 LTE 표식이 남아 있었고(실패로 셈) 간격 늘리기가 켜져 있으면 그 간격 —
 * 모듈을 켤 때마다 MCU 가 꺼지는 판이 5분마다 되풀이하지 않게 (16b). 원격 갱신 시험 중인 판은 5분 그대로(30분 안에 보고를 내야 확정됨) */
static uint32_t hb_first_s(const app_t *a)
{
    return (!a->started && a->lte_bo_on && a->boot_mark_counted && !a->ota_trial) ? app_lte_backoff_s(a->ls_streak) : APP_LTE_HOUR_FIRST_S;
}

static void hb_first(app_t *a)
{
    if (a->lte_hourly && !a->started) {
        a->hb_next_s = a->up_s + hb_first_s(a);
    }
}

static void flash_on(app_t *a, bool on)
{
    if (a->hw.flash_power != NULL) {
        a->hw.flash_power(a->hw.ctx, on);
    }
}

static void hex(const uint8_t *b, size_t n, char *out)
{
    static const char H[] = "0123456789ABCDEF";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = H[b[i] >> 4];
        out[2 * i + 1] = H[b[i] & 15];
    }
    out[2 * n] = '\0';
}

/* 켤 때: 링 끝에서 거슬러 최근 기록 몇 개를 봄 — 가장 새 순번과 마지막 1분 보고 (12/1: 칸마다 길이 · 포트가 있음) */
static void ring_tail(const ring_t *ring, bool *top_ok, uint16_t *top, bool *rep_ok, report_t *rep)
{
    *top_ok = *rep_ok = false;
    for (uint32_t i = 1; i <= 16u && i <= ring->next_seq; i++) {
        ring_rec_t rec;
        if (ring_read(ring, ring->next_seq - i, &rec) != RING_OK) {
            continue;
        }
        uint16_t n;
        if (!*top_ok && report_peek_seq(rec.report, rec.len, &n)) {
            *top = n;                       /* 링엔 순번 차례로 쓰므로 가장 뒤 칸이 가장 새 순번 */
            *top_ok = true;
        }
        if (!*rep_ok && rec.port == RING_PORT_REPORT && report_decode(rec.report, rec.len, rep)) {
            *rep_ok = true;
        }
        if (*top_ok && *rep_ok) {
            return;
        }
    }
}

/* 계산 모듈 시계(clock_s) 의 한 때 → Unix 초: 지금 RTC 에서 그만큼 거꾸로 (이벤트 기록 시작, 12/1) */
static uint32_t evt_unix(const app_t *a, uint32_t now, double clk)
{
    const double back = a->meter.clock_s - clk;
    if (back <= 0.0) {
        return now;
    }
    const double t = (double)now - back;
    return t > 0.0 ? (uint32_t)lround(t) : 0u;
}

/* 켤 때: 링 끝 쪽 마지막 이벤트 기록(포트 9)의 다음 순번으로 — 링에 쓰고 누적을 저장하기 전에 끊겼으면 같은 순번이 또 나가지 않게.
 * 누적 기록이 있으면 그보다 앞설 때만 (16비트 돌아감 감안 — 차이 < 0x8000). 12/17 검수: 전엔 64 안일 때만 따라가서,
 * 켤 때마다 켜짐 기록(종류 13)을 쓰고 누적 저장(1분) 전에 꺼지기를 64번 넘게 되풀이하면 같은 순번이 또 나갔음 */
static void evt_tail(app_t *a, bool saved)
{
    for (uint32_t i = 1; i <= 16u && i <= a->ring->next_seq; i++) {
        ring_rec_t rec;
        report_event_t e;
        if (ring_read(a->ring, a->ring->next_seq - i, &rec) != RING_OK || rec.port != APP_EVT_PORT ||
            !report_event_decode(rec.report, rec.len, &e)) {
            continue;
        }
        const uint16_t n = (uint16_t)(e.seq + 1u);
        if (!saved || (uint16_t)(n - a->counter.evt_seq) < 0x8000u) {
            a->counter.evt_seq = n;
        }
        return;
    }
}

void app_init(app_t *a, const app_hw_t *hw, ring_t *ring, nvlog_t *nv_set, nvlog_t *nv_ctr, rak_t *rak)
{
    memset(a, 0, sizeof(*a));
    a->hw = *hw;
    a->ring = ring;
    a->nv_set = nv_set;
    a->nv_ctr = nv_ctr;
    a->rak = rak;

    meter_cfg_t cfg;
    meter_default_cfg(&cfg);
    flash_on(a, true);
    (void)settings_load(nv_set, &a->settings);          /* 없으면 기본값 */
    if (a->settings.vent_p_pa > 0.0) {
        cfg.vent_p_pa = a->settings.vent_p_pa;
    }
    cfg.vent_learn = !(a->settings.vent_p_pa > 0.0);    /* 방출 기준을 명령 03 으로 안 넣었으면 스스로 배움 (12/17, meter.h) */
    cfg.pg_full_scale_pa = (double)app_pg_fs_pa(a);
    meter_init(&a->meter, &cfg);
    if (a->hw.set_pg_fs != NULL) {
        a->hw.set_pg_fs(a->hw.ctx, (double)app_pg_fs_pa(a));   /* 센서 쪽 환산 · 자르기 범위도 같이 */
    }
    if (a->hw.set_sdp != NULL) {
        a->hw.set_sdp(a->hw.ctx, !a->settings.sdp_off);
    }
    if (a->settings.sdp_off) {
        say(a, "SDP810: 설정으로 꺼 둠 (04 01 로 켬)");
    }
    if (a->settings.zero_set) {
        meter_set_zero(&a->meter, a->settings.zero_pa);
    }

    const bool saved = counter_load(nv_ctr, &a->counter) == NVLOG_OK;
    if (saved) {
        a->meter.total_nm3 = a->counter.total_nm3;
        a->meter.total_m3 = a->counter.total_m3;
        a->meter.vent_minutes = a->counter.vent_minutes;
        a->meter.depletions = a->counter.depletions;
        a->meter.events.count = a->counter.events;
        a->meter.leaks = a->counter.leaks;
        if (a->counter.leak_active) {
            /* 누설 판정 중에 다시 켜짐: 판정을 이어 감 (안 그러면 2시간 뒤 다시 켜지며 한 번 더 셈) */
            a->meter.leak_active = true;
            a->meter.leak_streak = a->meter.cfg.leak_windows;
            /* 이벤트 기록 시작도 이음 (12/1) — 저장이 없으면(옛 판) 켠 때가 시작 */
            const uint32_t t0 = a->hw.now_s(a->hw.ctx);
            if (a->counter.leak_start_s != 0u && t0 >= a->counter.leak_start_s) {
                a->meter.leak_run_clk = -(double)(t0 - a->counter.leak_start_s);
            }
        }
        /* 1분마다 링에 먼저 쓰고 누적을 나중에 저장함 → 그 사이 전원이 끊기면 링이 한 분 앞섬.
         * 링 마지막 기록이 누적이 아직 안 센 순번이면:
         *   순번은 늘 그 다음으로 (안 그러면 다음 보고가 같은 순번으로 나감),
         *   누적은 큰 쪽으로 (보고는 0.1 L 로 반올림돼 있어, 그 분에 안 썼으면 저장값이 더 클 수 있음) */
        bool top_ok, rep_ok;
        uint16_t top = 0;
        report_t r;
        ring_tail(ring, &top_ok, &top, &rep_ok, &r);
        const uint16_t saved = a->counter.report_seq;
        if (top_ok && (uint16_t)(top - saved) < 64u) {
            a->counter.report_seq = (uint16_t)(top + 1u);
            if (rep_ok && (uint16_t)(r.seq - saved) < 64u && r.total_nm3 > a->counter.total_nm3) {
                const double add = r.total_nm3 - a->counter.total_nm3;
                const double ratio = a->counter.total_nm3 > 0.0 ? a->counter.total_m3 / a->counter.total_nm3 : 1.0;
                a->meter.total_nm3 = r.total_nm3;
                /* 실제 부피: v3 보고엔 들어 있음, 옛 v2 는 비율로 */
                a->meter.total_m3 = !isnan(r.total_m3) ? fmax(r.total_m3, a->counter.total_m3) : a->counter.total_m3 + add * ratio;
            }
            say(a, "누적: 링이 한 분 앞서 있어 순번을 이음");
        }
    } else {
        /* 누적 기록이 없으면 링의 마지막 1분 보고로 되살림 (0.1 L 단위, v3 면 실제 부피도) */
        bool top_ok, rep_ok;
        uint16_t top = 0;
        report_t r;
        ring_tail(ring, &top_ok, &top, &rep_ok, &r);
        if (rep_ok) {
            a->meter.total_nm3 = r.total_nm3;
            if (!isnan(r.total_m3)) {
                a->meter.total_m3 = r.total_m3;
            }
            a->counter.report_seq = (uint16_t)((top_ok ? top : r.seq) + 1u);
            say(a, "누적: 링 마지막 보고에서 되살림");
        }
    }
    /* 되살린 누적을 계수 기록(RAM)에도 맞춤 (12/7 검수 2차 A1): 첫 1분 저장 전에 다른 저장(UDP 순번 예약 등)이
     * 계수 기록을 통째로 적어도 되살린 값이 남게. 안 그러면 누적 0 · 한 분 전 값이 저장되고, 순번은 링 다음이라
     * 그 뒤 다시 켜면 링이 앞서 있지 않아 되살리지 않음 → 누적이 영영 0 · 그 분을 잃음 */
    a->counter.total_nm3 = a->meter.total_nm3;
    a->counter.total_m3 = a->meter.total_m3;
    a->counter.ring_next_seq = ring->next_seq;
    evt_tail(a, saved);
    flash_on(a, false);
    a->boot_flags = REPORT_F_BOOT;
    a->ls_code = a->ls_data = REPORT_LTE_NONE;
    a->ls_err = 0xFFFFu;
    a->ls_csq = 99u;
}

double app_vent_p_pa(const app_t *a)
{
    if (a->settings.vent_p_pa > 0.0) {
        return a->settings.vent_p_pa;
    }
    meter_cfg_t d;
    meter_default_cfg(&d);
    return d.vent_p_pa;
}

uint16_t app_pg_fs_pa(const app_t *a)
{
    return a->settings.pg_fs_pa != 0u ? a->settings.pg_fs_pa : (uint16_t)APP_PG_FS_DEFAULT_PA;
}

/* ---------- 교정값 (11/24 검수 2번) ---------- */

/* 펌웨어 기본값 (meter_default_cfg) — cal_t 단위로 */
static double cal_default(unsigned k)
{
    meter_cfg_t d;
    meter_default_cfg(&d);
    switch (k) {
    case CAL_C_RE_A: return d.c_re_a;
    case CAL_C_RE_B: return d.c_re_b;
    case CAL_C_RE_MIN: return d.c_re_min;
    case CAL_THROAT_MM: return d.throat_d_m * 1e3;
    case CAL_INLET_MM: return d.inlet_d_m * 1e3;
    case CAL_VISC_UPAS: return d.visc_20c_pa_s * 1e6;
    case CAL_VISC_S_K: return d.visc_sutherland_k;
    case CAL_MOLAR_GMOL: return d.gas_molar_kg_mol * 1e3;
    case CAL_SDP_C_RE_A: return d.sdp_c_re_a;
    case CAL_SDP_C_RE_B: return d.sdp_c_re_b;
    case CAL_SDP_C_RE_MIN: return d.sdp_c_re_min;
    case CAL_Q_START: return d.q_start_m3h;
    case CAL_FLOW_SRC: return (double)d.flow_src;
    default: return (double)APP_ZM_DEFAULT;     /* CAL_ZERO_MODE: 다 켬 = '자동' */
    }
}

static double cal_get(const cal_t *c, unsigned k)
{
    return (c->has & (1u << k)) ? (double)c->v[k] : cal_default(k);
}

uint8_t app_zero_mode(const app_t *a)
{
    return (uint8_t)cal_get(&a->cal, CAL_ZERO_MODE);
}

uint8_t app_zero_src(const app_t *a)
{
    if (!a->settings.zero_set) {
        return REPORT_ZERO_M_NONE;
    }
    if (a->settings.zero_src != 0u) {
        return a->settings.zero_src;
    }
    return a->settings.zero_auto ? REPORT_ZERO_M_BOOT : REPORT_ZERO_M_BUTTON;   /* 12/17 앞 판이 저장한 영점 */
}

double app_cal_value(const app_t *a, unsigned k)
{
    return cal_get(&a->cal, k);
}

/* 교정값을 계산 설정에 넣음. 안 넣은 칸은 기본값 그대로(double 정밀도) */
static void cal_to_cfg(const cal_t *c, meter_cfg_t *cfg)
{
    cfg->c_re_a = cal_get(c, CAL_C_RE_A);
    cfg->c_re_b = cal_get(c, CAL_C_RE_B);
    cfg->c_re_min = cal_get(c, CAL_C_RE_MIN);
    cfg->throat_d_m = cal_get(c, CAL_THROAT_MM) * 1e-3;
    cfg->inlet_d_m = cal_get(c, CAL_INLET_MM) * 1e-3;
    cfg->visc_20c_pa_s = cal_get(c, CAL_VISC_UPAS) * 1e-6;
    cfg->visc_sutherland_k = cal_get(c, CAL_VISC_S_K);
    cfg->gas_molar_kg_mol = cal_get(c, CAL_MOLAR_GMOL) * 1e-3;
    /* 12/17 칸 9–14 */
    cfg->sdp_c_re_a = cal_get(c, CAL_SDP_C_RE_A);
    cfg->sdp_c_re_b = cal_get(c, CAL_SDP_C_RE_B);
    cfg->sdp_c_re_min = cal_get(c, CAL_SDP_C_RE_MIN);
    cfg->q_start_m3h = cal_get(c, CAL_Q_START);
    cfg->flow_src = (uint8_t)cal_get(c, CAL_FLOW_SRC);
    meter_cfg_t d;
    meter_default_cfg(&d);
    cfg->zero_track_tau_s = ((uint8_t)cal_get(c, CAL_ZERO_MODE) & APP_ZM_TRACK) != 0u ? d.zero_track_tau_s : 0.0;   /* 비트 1: SDP810 따라가기 */
}

/* 칸마다 범위 (cal_t 단위) */
static const double CAL_LO[CAL_N] = {0.5, -5000.0, 100.0, 1.0, 3.0, 5.0, 20.0, 2.0, 0.5, -5000.0, 100.0, 0.0, 0.0, 0.0};
static const double CAL_HI[CAL_N] = {1.2, 5000.0, 100000.0, 30.0, 100.0, 40.0, 600.0, 100.0, 1.2, 5000.0, 60000.0, 1.0, 2.0, 15.0};

/* 칸마다 범위 + 넣고 나서 식 전체가 말이 되는지 (β, Re 최소와 아주 큰 Re 에서 C 가 0.5–1.05) */
static bool cal_ok(const cal_t *c)
{
    const double *lo = CAL_LO, *hi = CAL_HI;
    for (unsigned k = 0; k < CAL_N; k++) {
        const double v = cal_get(c, k);
        if (!isfinite(v)) {
            return false;
        }
        if ((k == CAL_C_RE_A || k == CAL_SDP_C_RE_A) && v == 0.0) {
            continue;                       /* a 0 = C(Re) 끔 */
        }
        if (v < lo[k] || v > hi[k]) {
            return false;
        }
        if ((k == CAL_FLOW_SRC || k == CAL_ZERO_MODE) && v != floor(v)) {
            return false;                   /* 번호 · 비트 칸은 정수만 */
        }
    }
    const double beta = cal_get(c, CAL_THROAT_MM) / cal_get(c, CAL_INLET_MM);
    if (beta < 0.05 || beta > 0.8) {
        return false;
    }
    const double a = cal_get(c, CAL_C_RE_A), b = cal_get(c, CAL_C_RE_B), re_min = cal_get(c, CAL_C_RE_MIN);
    if (a > 0.0) {
        const double c_lo = a + b / re_min, c_hi = a + b / 1e6;
        if (c_lo < METER_C_MIN || c_lo > METER_C_MAX || c_hi < METER_C_MIN || c_hi > METER_C_MAX) {
            return false;
        }
    }
    const double sa = cal_get(c, CAL_SDP_C_RE_A), sb = cal_get(c, CAL_SDP_C_RE_B), sre = cal_get(c, CAL_SDP_C_RE_MIN);
    if (sa > 0.0) {                         /* SDP810 식도 같은 검사 (12/17) */
        const double c_lo = sa + sb / sre, c_hi = sa + sb / 1e6;
        if (c_lo < METER_C_MIN || c_lo > METER_C_MAX || c_hi < METER_C_MIN || c_hi > METER_C_MAX) {
            return false;
        }
    }
    return true;
}

/* 교정값 보고 형식 2 (12/17, app.h APP_CAL_LEN 표) */
size_t app_cal_encode(const app_t *a, uint8_t o[APP_CAL_LEN])
{
    o[0] = APP_CAL_VERSION;
    o[1] = (uint8_t)(a->cal.has >> 8);
    o[2] = (uint8_t)a->cal.has;
    for (unsigned k = 0; k < 10u; k++) {            /* 칸 01–0A: float32 */
        const float f = (float)app_cal_value(a, k);
        uint32_t u;
        memcpy(&u, &f, 4);
        o[3 + 4 * k] = (uint8_t)(u >> 24);
        o[4 + 4 * k] = (uint8_t)(u >> 16);
        o[5 + 4 * k] = (uint8_t)(u >> 8);
        o[6 + 4 * k] = (uint8_t)u;
    }
    const double re = app_cal_value(a, CAL_SDP_C_RE_MIN), qs = app_cal_value(a, CAL_Q_START) * 10000.0;
    const uint16_t re16 = (uint16_t)(re <= 0.0 ? 0.0 : re >= 65535.0 ? 65535.0 : re + 0.5);
    const uint16_t qs16 = (uint16_t)(qs <= 0.0 ? 0.0 : qs >= 65535.0 ? 65535.0 : qs + 0.5);
    o[43] = (uint8_t)(re16 >> 8);
    o[44] = (uint8_t)re16;
    o[45] = (uint8_t)(qs16 >> 8);
    o[46] = (uint8_t)qs16;
    o[47] = (uint8_t)(((uint8_t)app_cal_value(a, CAL_FLOW_SRC) & 0x0Fu) | (uint8_t)(app_zero_src(a) << 4));
    o[48] = app_zero_mode(a);
    const uint16_t z = report_pa16(a->settings.zero_set ? a->meter.zero_pa : NAN);
    o[49] = (uint8_t)(z >> 8);
    o[50] = (uint8_t)z;
    return APP_CAL_LEN;
}

/* ── 셀 문턱 (app.h APP_CFG_BATT, 12/3 유섭님) ── */
static const uint16_t THR_DEF[3] = {APP_BATT_OFF_MV, APP_BATT_ON_MV, APP_LTE_MIN_MV};

static uint16_t thr_get(const uint16_t v[3], unsigned k)
{
    return v[k] != 0u ? v[k] : THR_DEF[k];
}

uint16_t app_batt_off_mv(const app_t *a) { return thr_get(a->cal.thr_mv, 0u); }
uint16_t app_batt_on_mv(const app_t *a) { return thr_get(a->cal.thr_mv, 1u); }
uint16_t app_lte_min_mv(const app_t *a) { return thr_get(a->cal.thr_mv, 2u); }

/* 넣은 칸(0 아님)은 범위 안 · 기본값과 섞은 실제 값으로 다시 ≥ 멈춤 + 100 */
static bool thr_ok(const uint16_t v[3])
{
    if ((v[0] != 0u && (v[0] < APP_THR_LO_MV || v[0] > APP_THR_HI_MV)) ||
        (v[1] != 0u && (v[1] < APP_THR_LO_MV + APP_THR_GAP_MV || v[1] > APP_THR_ON_HI_MV)) ||
        (v[2] != 0u && (v[2] < APP_THR_LO_MV || v[2] > APP_THR_HI_MV))) {
        return false;
    }
    return thr_get(v, 1u) >= thr_get(v, 0u) + APP_THR_GAP_MV;
}

/* 받아들인 새 문턱을 저장 · 알림. 같은 값이면 저장 안 함 (알림은 함 — 서버가 받은 것을 확인) */
static bool thr_apply(app_t *a, const uint16_t v[3], const char *who)
{
    a->thr_report_pending = true;
    if (memcmp(v, a->cal.thr_mv, sizeof(a->cal.thr_mv)) == 0) {
        say(a, "설정: 셀 문턱 같은 값 — 그대로");
        return true;
    }
    memcpy(a->cal.thr_mv, v, sizeof(a->cal.thr_mv));
    flash_on(a, true);
    const bool ok = cal_save(a->nv_cal, &a->cal) == NVLOG_OK;
    flash_on(a, false);
    char m[128];
    snprintf(m, sizeof(m), "%s: 셀 문턱 멈춤 %u · 다시 %u · LTE %u mV%s", who, (unsigned)app_batt_off_mv(a),
             (unsigned)app_batt_on_mv(a), (unsigned)app_lte_min_mv(a), ok ? "" : " (저장 실패 — 다시 켜면 옛 값)");
    say(a, m);
    a->batt_low_n = 0u;                 /* 새 멈춤 문턱으로 처음부터 셈 · 쉬는 중이면 다음 1분 측정이 새 '다시' 문턱과 견줌 */
    return true;
}

static bool thr_command(app_t *a, const uint8_t *d, uint8_t len)
{
    if (len == 1u) {
        a->thr_report_pending = true;   /* 바꾸지 않고 지금 값만 */
        return true;
    }
    if (len != 7u) {
        say(a, "설정: 셀 문턱 명령 모양이 틀림 — 무시");
        return false;
    }
    if (a->nv_cal == NULL) {
        say(a, "설정: 셀 문턱 저장 자리가 없음 — 무시");
        return false;
    }
    const uint16_t v[3] = {(uint16_t)(d[1] << 8 | d[2]), (uint16_t)(d[3] << 8 | d[4]), (uint16_t)(d[5] << 8 | d[6])};
    if (!thr_ok(v)) {
        say(a, "설정: 셀 문턱 범위 밖 (멈춤 · LTE 2.9–3.6 V, 다시 ≥ 멈춤 + 0.1 V) — 무시");
        return false;
    }
    return thr_apply(a, v, "설정");
}

bool app_batt_thr_init(app_t *a, uint16_t off_mv, uint16_t on_mv, uint16_t lte_mv)
{
    const uint16_t v[3] = {off_mv, on_mv, lte_mv};
    if (a->nv_cal == NULL || a->cal.thr_mv[0] != 0u || a->cal.thr_mv[1] != 0u || a->cal.thr_mv[2] != 0u || !thr_ok(v)) {
        return false;
    }
    return thr_apply(a, v, "빌드 옵션");
}

/* 종류 7 이벤트 기록으로 지금 문턱을 알림 */
static void thr_event(app_t *a, uint32_t now)
{
    report_event_t e;
    memset(&e, 0, sizeof(e));
    e.kind = REPORT_EV_BATT_THR;
    e.start_s = now;
    e.nm3 = NAN;
    e.m3 = NAN;
    e.thr_mv[0] = app_batt_off_mv(a);
    e.thr_mv[1] = app_batt_on_mv(a);
    e.thr_mv[2] = app_lte_min_mv(a);
    for (unsigned k = 0; k < 3u; k++) {
        if (a->cal.thr_mv[k] != 0u) {
            e.thr_set |= (uint8_t)(1u << k);
        }
    }
    evt_put(a, &e);
}

void app_set_cal(app_t *a, nvlog_t *nv_cal)
{
    a->nv_cal = nv_cal;
    memset(&a->cal, 0, sizeof(a->cal));
    if (nv_cal != NULL) {
        flash_on(a, true);
        (void)cal_load(nv_cal, &a->cal);    /* 없으면 has 0 = 모두 기본값 */
        flash_on(a, false);
    }
    if (!cal_ok(&a->cal)) {
        uint16_t thr[3];
        memcpy(thr, a->cal.thr_mv, sizeof(thr));
        memset(&a->cal, 0, sizeof(a->cal));  /* 저장값이 깨졌으면 기본값으로 (계산이 엉뚱해지지 않게) */
        memcpy(a->cal.thr_mv, thr, sizeof(thr));   /* 셀 문턱은 따로 검사 */
        say(a, "교정값: 저장값이 범위 밖 — 기본값으로");
    }
    if (!thr_ok(a->cal.thr_mv)) {
        memset(a->cal.thr_mv, 0, sizeof(a->cal.thr_mv));
        say(a, "셀 문턱: 저장값이 범위 밖 — 기본값으로");
    }
    if (a->cal.thr_mv[0] != 0u || a->cal.thr_mv[1] != 0u || a->cal.thr_mv[2] != 0u) {
        a->thr_report_pending = true;       /* 명령으로 넣은 문턱이 있으면 켤 때 한 번 알림 (없으면 기본값 — 서버도 기본값으로 봄) */
        char m[96];
        snprintf(m, sizeof(m), "셀 문턱: 멈춤 %u · 다시 %u · LTE %u mV (명령으로 넣은 값)", (unsigned)app_batt_off_mv(a),
                 (unsigned)app_batt_on_mv(a), (unsigned)app_lte_min_mv(a));
        say(a, m);
    }
    cal_to_cfg(&a->cal, &a->meter.cfg);
    if (a->cal.has != 0u) {
        char m[64];
        snprintf(m, sizeof(m), "교정값: 넣은 칸 %04X (나머지는 기본값)", (unsigned)a->cal.has);
        say(a, m);
    }
}

/* 넣은 칸 표시와 넣은 칸의 값만 비교 (구조체 틈(padding)은 보지 않음 — 검수 2차) */
static bool cal_same(const cal_t *x, const cal_t *y)
{
    if (x->has != y->has) {
        return false;
    }
    for (unsigned k = 0; k < CAL_N; k++) {
        if ((x->has & (1u << k)) && x->v[k] != y->v[k]) {
            return false;
        }
    }
    return true;
}

static bool cal_command(app_t *a, const uint8_t *d, uint8_t len)
{
    if (a->nv_cal == NULL) {
        say(a, "설정: 교정값 저장 자리가 없음 — 무시");
        return false;
    }
    cal_t c = a->cal;
    if (len == 2u && d[1] == 0xFFu) {
        a->cal_report_pending = true;       /* 보고만 */
        a->cal_lte_pending = true;
        return true;
    }
    if (len == 2u && d[1] == 0x00u) {
        memset(&c, 0, sizeof(c));
        memcpy(c.thr_mv, a->cal.thr_mv, sizeof(c.thr_mv));   /* 셀 문턱(명령 09)은 그대로 */
    } else if (len >= 6u && (len - 1u) % 5u == 0u && (len - 1u) / 5u <= APP_CAL_CMD_MAX) {
        /* 칸을 다 넣고 나서 한 번만 검사 · 적용 — 같이 바뀌는 a · b · Re 최소가 섞인 채로 계산되지 않게 */
        for (uint8_t i = 1u; i < len; i += 5u) {
            const uint8_t kk = d[i];
            const uint8_t k = (uint8_t)(kk & 0x7Fu);
            if (k < 1u || k > CAL_N) {
                say(a, "설정: 교정값 칸 번호가 틀림 — 무시");
                return false;
            }
            const uint16_t bit = (uint16_t)(1u << (k - 1u));
            if (kk & 0x80u) {
                c.has &= (uint16_t)~bit;     /* 이 칸만 기본값으로 */
                c.v[k - 1u] = 0.0f;
                continue;
            }
            const uint32_t u = (uint32_t)d[i + 1u] << 24 | (uint32_t)d[i + 2u] << 16 | (uint32_t)d[i + 3u] << 8 | d[i + 4u];
            float f;
            memcpy(&f, &u, 4);
            if (!isfinite(f)) {
                say(a, "설정: 교정값이 수가 아님 — 무시");
                return false;
            }
            if (k - 1u >= CAL_SDP_C_RE_MIN) {
                /* 저장 눈금으로 깎이는 칸(0B–0E)은 깎기 전에 봄 — 범위 밖 값이 끝값으로, 1.5 가 2 로 들어가지 않게 */
                const bool whole = k - 1u != CAL_FLOW_SRC && k - 1u != CAL_ZERO_MODE ? true : f == floorf(f);
                if (!whole || (double)f < CAL_LO[k - 1u] || (double)f > CAL_HI[k - 1u]) {
                    say(a, "설정: 교정값 범위 밖 (센서 번호 · 영점 방식은 정수만) — 명령 전체 무시");
                    return false;
                }
            }
            c.v[k - 1u] = cal_quant(k - 1u, f);     /* 저장되는 눈금으로 (칸 0B–0E) — 다시 켜도 같은 값 */
            c.has |= bit;
        }
    } else {
        say(a, "설정: 교정값 명령 모양이 틀림 — 무시");
        return false;
    }
    if (!cal_ok(&c)) {
        say(a, "설정: 교정값 범위 밖 · C 가 0.5–1.05 를 벗어남 — 명령 전체 무시");
        return false;
    }
    a->cal_report_pending = true;           /* 바뀌었든 아니든 지금 값을 올려 서버가 확인 */
    a->cal_lte_pending = true;
    a->cal_due_s = a->up_s + APP_CAL_DAY_S; /* 하루 한 번 보고는 여기서부터 다시 셈 */
    {
        /* 이벤트 기록 종류 11 (12/17): 받아들인 명령마다 — 쓰는 값이 바뀐 칸 표시 + 가장 낮은 칸의 앞 · 새 값 */
        uint16_t changed = 0u;
        uint8_t first = 0u;
        float ov = 0.0f, nv = 0.0f;
        for (unsigned k = 0; k < CAL_N; k++) {
            const double o = cal_get(&a->cal, k), n = cal_get(&c, k);
            if (o != n) {
                changed |= (uint16_t)(1u << k);
                if (first == 0u) {
                    first = (uint8_t)(k + 1u);
                    ov = (float)o;
                    nv = (float)n;
                }
            }
        }
        report_event_t e;
        report_ev_cal(&e, a->hw.now_s(a->hw.ctx), changed, first, a->cmd_via, ov, nv);
        evq_push(a, &e);
        a->cal_events++;
    }
    if (cal_same(&c, &a->cal)) {
        say(a, "설정: 교정값 같은 값 — 그대로");
        return true;
    }
    a->cal = c;
    flash_on(a, true);
    const bool ok = cal_save(a->nv_cal, &a->cal) == NVLOG_OK;
    flash_on(a, false);
    cal_to_cfg(&a->cal, &a->meter.cfg);
    say(a, ok ? "설정: 교정값 바꿈" : "설정: 교정값 바꿈 (저장 실패 — 다시 켜면 옛 값)");
    return true;
}

/* ── 받은 순번 알림 (app.h APP_CFG_ACK) ── */

/* 가장 새로 만든 1분 보고 순번 */
static uint16_t top_seq(const app_t *a)
{
    return (uint16_t)(a->counter.report_seq - 1u);
}

/* 알림이 옴: 켠 뒤 알림을 받았고 마지막 알림(뒤로 간 것 빼고)이 24시간 안 */
static bool ack_fresh(const app_t *a)
{
    return a->ack_ok && a->up_s - a->ack_up_s < APP_ACK_STALE_S;
}

/* S 가 멈춤: 알림은 오는데 S 가 6시간 넘게 앞으로 안 감 (12/1 검수 c-3) */
static bool ack_stuck(const app_t *a)
{
    return a->ack_still && a->ack_last_s - a->ack_still_s >= APP_ACK_STUCK_S;
}

/* 받음 있음: 알림이 오고 S 가 멈추지 않음 */
static bool ack_mode(const app_t *a)
{
    return ack_fresh(a) && !ack_stuck(a);
}

/* 순번 s 를 서버가 받았나 — 가장 새 순번에서 거슬러 잼 (16비트 한 바퀴를 넘어도 7일 창 안이면 맞음) */
static bool seq_acked(const app_t *a, uint16_t s)
{
    const uint16_t top = top_seq(a);
    const uint16_t d = (uint16_t)(top - s), da = (uint16_t)(top - a->ack_seq);
    return d < 0x8000u && d >= da;
}

/* 알림 하나 받기 (LoRa 08 · LTE A 줄). lte_step 안에서도 불리므로 플래시는 안 만짐 — 링 표시는 다시 보내기 쪽이 함 */
static bool ack_take(app_t *a, uint16_t s, const char *via)
{
    char m[96];
    if (a->reports == 0u && a->counter.report_seq == 0u) {
        say(a, "받음 알림: 아직 만든 1분 보고가 없음 — 무시");
        return false;
    }
    const uint16_t da = (uint16_t)(top_seq(a) - s);
    if (da >= 0x8000u) {
        snprintf(m, sizeof(m), "받음 알림(%s): #%u 는 아직 안 만든 순번 (가장 새 #%u) — 무시", via, (unsigned)s, (unsigned)top_seq(a));
        say(a, m);
        return false;
    }
    const bool was = ack_mode(a);
    const uint16_t dold = (uint16_t)(top_seq(a) - a->ack_seq);
    a->acks++;
    if (!a->ack_ok || da < dold) {
        a->ack_still = false;               /* S 가 앞으로 감 */
    } else if (!a->ack_still || a->up_s - a->ack_last_s >= APP_ACK_STUCK_S) {
        a->ack_still = true;                /* 그대로 · 뒤로 감: 여기서부터 잼 (알림이 오래 끊겼다 오면 다시 셈) */
        a->ack_still_s = a->up_s;
    }
    a->ack_last_s = a->up_s;
    if (ack_fresh(a) && da > dold) {
        return true;                        /* 뒤로 감 (늦게 온 LoRa 알림 · 옛 상태 서버) — 큰 쪽 그대로, 알림 시각도 안 고침 (12/1 검수 c-3) */
    }
    a->ack_up_s = a->up_s;
    const bool moved = !was || s != a->ack_seq;
    a->ack_seq = s;
    a->ack_ok = true;
    if (moved) {
        snprintf(m, sizeof(m), "받음 알림(%s): #%u 까지 (안 받은 것 %u개)", via, (unsigned)s, (unsigned)da);
        say(a, m);
    }
    return true;
}

bool app_downlink(app_t *a, uint8_t port, const uint8_t *d, uint8_t len)
{
    if (port != APP_CFG_PORT || len < 1u) {
        return false;
    }
    if (d[0] == APP_CFG_PG_FS && len == 3u) {
        const uint16_t pa = (uint16_t)((d[1] << 8) | d[2]);
        if (pa != 0u && (pa < APP_PG_FS_MIN_PA || pa > APP_PG_FS_MAX_PA)) {
            say(a, "설정: 정압 만점 범위 밖 — 무시");
            return false;
        }
        if (pa == a->settings.pg_fs_pa) {
            say(a, "설정: 정압 만점 같은 값 — 그대로");   /* 서버가 되풀이해 보내도 저장 칸을 닳게 하지 않음 */
            return true;
        }
        a->settings.pg_fs_pa = pa;
        flash_on(a, true);
        const bool ok = settings_save(a->nv_set, &a->settings) == NVLOG_OK;
        flash_on(a, false);
        a->meter.cfg.pg_full_scale_pa = (double)app_pg_fs_pa(a);
        if (a->hw.set_pg_fs != NULL) {
            a->hw.set_pg_fs(a->hw.ctx, (double)app_pg_fs_pa(a));
        }
        say(a, ok ? "설정: 정압 만점 바꿈" : "설정: 정압 만점 바꿈 (저장 실패 — 다시 켜면 옛 값)");
        return true;
    }
    if (d[0] == APP_CFG_VENT_P && len == 3u) {
        const uint16_t pa = (uint16_t)((d[1] << 8) | d[2]);
        if (pa != 0u && (pa < APP_VENT_P_MIN_PA || pa > app_pg_fs_pa(a))) {
            say(a, "설정: 방출 기준 범위 밖 — 무시");
            return false;
        }
        if ((double)pa == a->settings.vent_p_pa) {
            say(a, "설정: 방출 기준 같은 값 — 그대로");
            return true;
        }
        a->settings.vent_p_pa = (double)pa;
        flash_on(a, true);
        const bool ok = settings_save(a->nv_set, &a->settings) == NVLOG_OK;
        flash_on(a, false);
        a->meter.cfg.vent_p_pa = app_vent_p_pa(a);
        a->meter.cfg.vent_learn = !(a->settings.vent_p_pa > 0.0);   /* 0 으로 되돌리면 다시 스스로 배움 (12/17) */
        say(a, ok ? "설정: 방출 기준 바꿈" : "설정: 방출 기준 바꿈 (저장 실패 — 다시 켜면 옛 값)");
        return true;
    }
    if (d[0] == APP_CFG_SDP && len == 2u) {
        if (d[1] > 1u) {
            say(a, "설정: SDP810 값은 00 · 01 만 — 무시");
            return false;
        }
        const bool off = d[1] == 0u;
        if (off == a->settings.sdp_off) {
            say(a, "설정: SDP810 같은 값 — 그대로");
            return true;
        }
        a->settings.sdp_off = off;
        flash_on(a, true);
        const bool ok = settings_save(a->nv_set, &a->settings) == NVLOG_OK;
        flash_on(a, false);
        if (a->hw.set_sdp != NULL) {
            a->hw.set_sdp(a->hw.ctx, !off);
        }
        say(a, ok ? (off ? "설정: SDP810 끔" : "설정: SDP810 켬")
                  : (off ? "설정: SDP810 끔 (저장 실패 — 다시 켜면 옛 값)" : "설정: SDP810 켬 (저장 실패 — 다시 켜면 옛 값)"));
        return true;
    }
    if (d[0] == APP_CFG_CAL) {
        return cal_command(a, d, len);
    }
    if (d[0] == APP_CFG_BATT) {
        return thr_command(a, d, len);
    }
    if (d[0] == APP_CFG_ZERO && len == 1u) {
        return zero_remote(a);              /* 원격 영점 (12/17) */
    }
    if (d[0] == APP_CFG_ACK && len == 3u) {
        return ack_take(a, (uint16_t)((d[1] << 8) | d[2]), "LoRa");
    }
    if (d[0] == APP_CFG_LTE_TEST && len == 1u) {
        (void)app_lte_test(a);
        return true;
    }
    if (d[0] == APP_CFG_OTA && len == 9u) {
        return ota_cmd(a, d);
    }
    if (d[0] == APP_CFG_PATHS && len == 4u) {
        const uint32_t secs = (uint32_t)((d[2] << 8) | d[3]);
        if (d[1] > (APP_PATH_LORA | APP_PATH_LTE) || (secs != 0u && (secs < APP_LIVE_MIN_S || secs > APP_LIVE_MAX_S))) {
            say(a, "설정: 보내는 길 · 간격 범위 밖 — 무시");
            return false;
        }
        if ((d[1] & APP_PATH_LTE) != 0u && !a->lte_link_set) {
            say(a, "설정: LTE 로 보낼 곳이 없는 빌드 — 무시");
            return false;
        }
        if (d[1] == 0u) {
            app_set_live(a, 0u);
            say(a, "설정: 빠른 보고 끔");
            return true;
        }
        if (secs != 0u || a->live_s == 0u) {
            app_set_live(a, secs != 0u ? secs : APP_LIVE_MIN_S);
        }
        app_set_live_paths(a, d[1]);
        char m[112];
        snprintf(m, sizeof(m), "설정: 빠른 보고 길 %u (1 LoRa · 2 LTE · 3 둘 다) · %lu 초마다", (unsigned)d[1], (unsigned long)a->live_s);
        say(a, m);
        return true;
    }
    say(a, "설정: 모르는 명령");
    return false;
}

void app_set_lte(app_t *a, lte_t *lte)
{
    a->lte = lte;
    if (lte != NULL) {
        lte->data_on = true;                /* 11/30: LTE 시험은 데이터(ping)까지 */
    }
}

/* ── 원격 갱신 (app.h APP_CFG_OTA) ── */
static int hexv(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* 서버가 LTE 대답 본문에 실어 준 줄 — lte_step 안에서 불림: 갱신 줄은 바로 쓰고, 명령은 적어 뒀다 ota_work 에서 처리 */
static void on_lte_line(void *ctx, const char *line)
{
    app_t *a = ctx;
    if (line[0] == 'F') {
        if (a->ota != NULL) {
            (void)ota_line(a->ota, line, a->up_s);
        }
        return;
    }
    /* 받음 알림(A) · 서버 시각(T)은 서명된 UDP 길이 있는 빌드면 서명이 확인된 대답에서만 받음 (12/17 — 05 · 0A 와 같게):
     * HTTPS 본문은 인증서를 확인하지 않는 길이라 길 중간에서 가짜 알림(안 받은 기록을 받은 것으로) · 가짜 시각을 넣을 수 있음.
     * HTTPS 주소만 있는 빌드는 전과 같이 받음 */
    if ((line[0] == 'T' || line[0] == 'A') && a->udp_ctr_on && !(a->lte != NULL && a->lte->line_signed)) {
        return;
    }
    if (line[0] == 'T') {
        /* 서버 시각 "T,<Unix 초 8 hex>,<CRC-16 4 hex>" — CRC = ota_crc16(4 B 큰 쪽 먼저). LoRa 가 없어도 시계를 맞추려고 (12/15).
         * 서버는 기기 시각이 2분 넘게 어긋났을 때만 실음. 2026 년 앞 값은 버림. 여기선 적어만 두고 app_step 첫머리에서 맞춤 */
        if (strlen(line) != 15u || line[10] != ',') {
            return;
        }
        uint32_t v = 0u, c = 0u;
        for (int i = 0; i < 8; i++) {
            const int h = hexv(line[2 + i]);
            if (h < 0) {
                return;
            }
            v = v << 4 | (uint32_t)h;
        }
        for (int i = 0; i < 4; i++) {
            const int h = hexv(line[11 + i]);
            if (h < 0) {
                return;
            }
            c = c << 4 | (uint32_t)h;
        }
        const uint8_t b[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
        if (c == ota_crc16(b, 4u) && v >= APP_TIME_SANE_S) {
            a->lte_time_t = v;
            a->lte_time_up = a->up_s;
            a->lte_time_pending = true;
        }
        return;
    }
    if (line[0] == 'A') {
        /* 받은 순번 알림 "A,<SSSS>,<CRC-16 4 hex>" — CRC = ota_crc16(순번 2 B 큰 쪽 먼저). 끊긴 줄 토막 · 틀린 CRC 는 버림 (12/1) */
        if (strlen(line) != 11u || line[6] != ',') {
            return;
        }
        uint32_t v[2] = {0u, 0u};
        for (int k = 0; k < 2; k++) {
            for (int i = 0; i < 4; i++) {
                const int h = hexv(line[2 + 5 * k + i]);
                if (h < 0) {
                    return;
                }
                v[k] = v[k] << 4 | (uint32_t)h;
            }
        }
        const uint8_t b[2] = {(uint8_t)(v[0] >> 8), (uint8_t)v[0]};
        if (v[1] == ota_crc16(b, 2u)) {
            (void)ack_take(a, (uint16_t)v[0], "LTE");
        }
        return;
    }
    /* 명령 줄 "C,<hex>,<CRC-16 4 hex>" — CRC = ota_crc16(명령 바이트). 대답이 끊겨 읽힐 때 줄 토막이 명령으로 보이는 일을 막음.
     * LTE 로는 원격 갱신(07) · 셀 문턱(09)만 받음: 보고 연결 TLS 는 인증서를 확인하지 않아(seclevel 0) 길 중간에서 넣은 명령일 수 있음 —
     * 07 은 받은 파일을 서명으로 다시 검사하니 괜찮고, 교정값 등 다른 설정은 LoRa(망 키로 보호)로만 (12/1 검수).
     * UDP 길(12/7)은 대답이 올림 패킷의 서명 · ctr 에 묶여 서명으로 확인되므로 길 중간에서 넣을 수 없지만, 두 길이 같은 줄 처리를 쓰므로 받는 명령도 같게 둠.
     * 09 는 12/3 유섭님이 LTE 전용 빌드에서도 페이지로 바꾸려고 허락 — 값 범위(2.9–4.1 V)로만 막음 */
    const char *comma = strchr(line + 2, ',');
    const size_t n = comma != NULL ? (size_t)(comma - (line + 2)) : 0u;
    if (n < 2u || n % 2u != 0u || n / 2u > sizeof(a->lte_cmd) || strlen(comma + 1) != 4u || a->lte_cmd_len != 0u) {
        return;
    }
    uint8_t b[sizeof(a->lte_cmd)];
    for (size_t i = 0; i < n / 2u; i++) {
        const int h = hexv(line[2u + 2u * i]), l = hexv(line[3u + 2u * i]);
        if (h < 0 || l < 0) {
            return;
        }
        b[i] = (uint8_t)(h << 4 | l);
    }
    uint16_t crc = 0;
    for (int i = 0; i < 4; i++) {
        const int v = hexv(comma[1 + i]);
        if (v < 0) {
            return;
        }
        crc = (uint16_t)(crc << 4 | (uint16_t)v);
    }
    /* 교정 명령 05 는 서명이 확인된 UDP 대답에서 온 줄일 때만 (12/17 유섭님): LTE 전용 판(PCB3_3)은 LoRa 길이 없어 교정값을 못 바꿨음.
     * UDP 대답은 올림 패킷의 서명 · ctr 에 묶여 있어 길 중간에서 못 넣음. HTTPS 본문으로 온 05 는 전처럼 버림 */
    /* 원격 영점 0A (12/17)도 05 와 같게: 서명이 확인된 UDP 대답에서만 */
    const bool cal_ok_here = (b[0] == APP_CFG_CAL || b[0] == APP_CFG_ZERO) && a->lte != NULL && a->lte->line_signed;
    if (crc != ota_crc16(b, n / 2u) || (b[0] != APP_CFG_OTA && b[0] != APP_CFG_BATT && !cal_ok_here)) {
        return;
    }
    memcpy(a->lte_cmd, b, n / 2u);
    a->lte_cmd_len = (uint8_t)(n / 2u);
}

void app_set_ota(app_t *a, ota_t *o)
{
    a->ota = o;
    a->ota_prev = o != NULL ? (uint8_t)o->state : 0u;
    if (a->lte != NULL) {
        lte_set_line_cb(a->lte, (o != NULL || a->lte_link_set) ? on_lte_line : NULL, a);   /* LTE 주소가 있으면 받음 알림(A 줄)도 */
    }
}

static bool ota_busy(const app_t *a)
{
    return a->ota != NULL && (ota_active(a->ota) || a->ota->state == OTA_READY);
}

/* 올릴 상태를 적어 둠 (LoRa 는 차례가 오면, LTE 는 연결이 열려 있으면 다음 걸음에).
 * 닿은 것을 볼 때까지 다시 올림: LTE = 그 줄을 실은 POST 의 200, LoRa = 송신 끝 (12/1 검수 c-7) */
static void ota_status(app_t *a, uint8_t state, uint8_t err, uint32_t ver)
{
    uint8_t *b = a->ota_st;
    /* 지금 판 = main 이 알려 준 판 — OTA 를 끈 빌드는 ota 가 없어 0 이었고, 서버가 확정(7)으로 안 쳤음 (12/1 검수 c-6) */
    const uint32_t run = a->fw_ver != 0u ? a->fw_ver : a->ota != NULL ? a->ota->run_ver : 0u;
    b[0] = 2u;
    b[1] = (uint8_t)(ver >> 24); b[2] = (uint8_t)(ver >> 16); b[3] = (uint8_t)(ver >> 8); b[4] = (uint8_t)ver;
    b[5] = state;
    b[6] = err;
    b[7] = a->ota != NULL ? ota_progress(a->ota) : 0u;
    b[8] = (uint8_t)(run >> 24); b[9] = (uint8_t)(run >> 16); b[10] = (uint8_t)(run >> 8); b[11] = (uint8_t)run;
    a->ota_lora_pending = true;
    a->ota_lte_pending = true;
    a->ota_hold = false;                    /* 받기를 마친 상태만 ota_work 가 다시 켬 — 거절 · 보드 알림 때문에 LTE 를 새로 켜진 않음 (LoRa 로 감) */
    a->ota_st_gen++;
    a->ota_lora_tries = 0u;
    a->ota_lte_tries = 0u;
    a->ota_lte_wait = false;
}

void app_ota_note(app_t *a, uint8_t state, uint32_t ver)
{
    ota_status(a, state, 0u, ver);
    if (state == APP_OTA_ST_TRIAL) {
        a->ota_trial = true;                /* 시험 중인 판: 첫 묶음은 늘 5분 뒤 (12/17, hb_first_s) */
        hb_first(a);
    } else if (state == APP_OTA_ST_CONFIRMED) {
        a->ota_trial = false;
    }
    say(a, state == APP_OTA_ST_TRIAL ? "갱신: 새 판으로 켜짐 — 지켜보는 중" :
           state == APP_OTA_ST_CONFIRMED ? "갱신: 새 판 확정" : state == APP_OTA_ST_ROLLED ? "갱신: 옛 판으로 되돌림" : "갱신: 상태 알림");
}

void app_set_fw_version(app_t *a, uint32_t ver)
{
    a->fw_ver = ver;
}

void app_ota_mark_dropped(app_t *a, uint8_t err, uint32_t mk, uint32_t ver, bool swapped)
{
    ota_status(a, APP_OTA_ST_MARK, err, ver);
    const uint32_t boots = mk & 0xFFu;
    a->ota_st[7] = (uint8_t)((swapped ? 0x80u : 0u) | ((mk & 0x1000u) != 0u ? 0x40u : 0u) | ((mk >> 4) & 0x30u) | (boots > 15u ? 15u : boots));
    char m[128];
    snprintf(m, sizeof(m), "갱신: 켤 때 표식을 버림 (까닭 %u · 표식 %08lX · 판 %08lX · 은행 %s)", (unsigned)err, (unsigned long)mk,
             (unsigned long)ver, swapped ? "바뀜" : "그대로");
    say(a, m);
}

/* 상태를 LTE 로: 그 줄을 실은 POST 가 200 을 받으면 끝. 200 아닌 대답(lte.c 가 그 줄을 뺌) · 연결 닫힘 · 칸 넘침 · 대답 없음이면
 * 간격(60 s × 실은 횟수, 최대 1시간)을 두고 다시 실음 — APP_OTA_ST_LTE_TRIES 번까지 (12/1 검수 c-7: 터널 502 에 상태 7 이 사라짐).
 * 이 줄의 대답 차례 = 실을 때 대답을 기다리던 POST 수 + 1. 그 사이 대답이 모두 200 일 때만 닿은 것으로 침 (아니면 한 번 더 — 겹쳐 닿아도 됨) */
static void ota_lte_status(app_t *a, uint32_t now)
{
    lte_t *l = a->lte;
    if (!a->ota_lte_pending || l == NULL) {
        return;
    }
    const uint32_t rep = l->link_ok + l->link_http_err;
    if (a->ota_lte_wait) {
        a->ota_lte_wait = false;
        if (!l->link_on || !lte_busy(l) || rep < a->ota_lte_rep0 || l->link_posts < a->ota_lte_posts0 || l->link_dropped != a->ota_lte_drop0) {
            /* 연결이 닫힘 · 새 연결(칸이 비워짐) · 칸이 넘쳐 줄을 버림 → 다음에 다시 실음 */
        } else if (rep - a->ota_lte_rep0 >= a->ota_lte_need) {
            if (l->link_ok - a->ota_lte_ok0 == rep - a->ota_lte_rep0) {
                a->ota_lte_pending = false;
                return;
            }
        } else if (now - a->ota_lte_put_s < APP_OTA_ST_LTE_WAIT_S) {
            a->ota_lte_wait = true;         /* 아직 그 POST 의 대답을 기다림 */
            return;
        }
    }
    if (!lte_link_up(l)) {
        return;
    }
    if (a->ota_lte_tries > 0u) {
        uint32_t gap = APP_OTA_ST_LTE_GAP_S * a->ota_lte_tries;
        if (gap > 3600u) {
            gap = 3600u;
        }
        if (now - a->ota_lte_put_s < gap) {
            return;
        }
    }
    if (a->ota_lte_tries >= APP_OTA_ST_LTE_TRIES) {
        a->ota_lte_pending = false;
        say(a, "갱신: 상태를 LTE 로 못 올림 — 그만둠");
        return;
    }
    if (ota_put_lte(a, a->ota_st, APP_OTA_STATUS_LEN)) {   /* 닫는 중이라 못 실었으면 그대로 둠 — 다음 걸음 · 다음 연결에 (12/1 검수) */
        a->ota_lte_tries++;
        a->ota_lte_wait = true;
        a->ota_lte_put_s = now;
        a->ota_lte_rep0 = l->link_ok + l->link_http_err;
        a->ota_lte_ok0 = l->link_ok;
        a->ota_lte_drop0 = l->link_dropped;     /* 실으며 옛 줄을 버렸으면 그것까지 셈한 뒤 */
        a->ota_lte_posts0 = l->link_posts;
        a->ota_lte_need = (uint16_t)(l->awaiting + 1u);
    }
}

/* LoRa 로 보낸 상태의 송신 끝. 못 보냈으면 APP_OTA_ST_LORA_TRIES 번까지 다시 (그사이 새 상태가 적혔으면 그것이 나감, 12/1 검수 c-7) */
static void ota_lora_end(app_t *a, bool ok)
{
    if (ok || a->ota_lora_gen != a->ota_st_gen) {
        return;
    }
    if (a->ota_lora_tries < APP_OTA_ST_LORA_TRIES) {
        a->ota_lora_pending = true;
    } else {
        say(a, "갱신: 상태를 LoRa 로 못 올림 — 그만둠");
    }
}

static bool ota_cmd(app_t *a, const uint8_t *d)
{
    const uint32_t ver = (uint32_t)d[1] << 24 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 8 | d[4];
    const uint32_t size = (uint32_t)d[5] << 16 | (uint32_t)d[6] << 8 | d[7];
    if (a->ota == NULL) {
        say(a, "갱신: 이 빌드엔 원격 갱신이 꺼져 있음");
        return false;
    }
    uint8_t err;
    const uint16_t mv = a->hw.batt_mv != NULL ? a->hw.batt_mv(a->hw.ctx) : 0u;
    if (ota_busy(a)) {
        /* 이미 받는 중: 같은 것을 또 알리면 그대로(0), 다른 것이면 받는 중(4). 셀 검사를 먼저 하면, LTE 짐으로 셀이 3.50 V 아래로
         * 처진 때 서버가 같은 명령을 다시 보낼 때마다 '실패(셀 낮음)' 가 올라가는데 받기는 계속됨 (12/1 검수) */
        err = (uint8_t)ota_begin(a->ota, ver, size, d[8], a->up_s);
    } else if (a->lte == NULL || !a->lte_link_set) {
        err = APP_OTA_E_NO_LTE;
    } else if (a->batt_off || mv < APP_OTA_MIN_MV) {
        err = APP_OTA_E_BATT;
    } else {
        err = (uint8_t)ota_begin(a->ota, ver, size, d[8], a->up_s);
    }
    char m[96];
    if (err != 0u) {
        snprintf(m, sizeof(m), "갱신: 안 받음 (%s)", err == APP_OTA_E_NO_LTE ? "LTE 주소 없음" : err == APP_OTA_E_BATT ? "셀이 낮음" :
                                                    ota_err_name((ota_err_t)err));
        say(a, m);
        if (err != (uint8_t)OTA_E_BUSY) {
            ota_status(a, (uint8_t)OTA_FAILED, err, ver);
        }
        return true;
    }
    snprintf(m, sizeof(m), "갱신: 받기 시작 · 판 %08lX · %lu B", (unsigned long)ver, (unsigned long)size);
    say(a, m);
    a->lte_link_next_s = a->up_s;           /* LTE 연결을 바로 엶 */
    return true;
}

/* 다 받았을 때: 은행을 바꾸기 전에 지금 누적값을 저장 (새 판이 이어받음) */
static void ota_save(app_t *a)
{
    a->counter.total_nm3 = a->meter.total_nm3;
    a->counter.total_m3 = a->meter.total_m3;
    a->counter.vent_minutes = a->meter.vent_minutes;
    a->counter.depletions = a->meter.depletions;
    a->counter.events = a->meter.events.count;
    a->counter.leaks = a->meter.leaks;
    a->counter.leak_active = a->meter.leak_active;
    if (a->ring != NULL) {
        a->counter.ring_next_seq = a->ring->next_seq;
    }
    if (a->hw.now_s != NULL) {
        a->counter.unix_s = a->hw.now_s(a->hw.ctx);
    }
    flash_on(a, true);
    if (a->nv_ctr == NULL || counter_save(a->nv_ctr, &a->counter) != NVLOG_OK) {
        say(a, "갱신: 누적 저장 실패");
    }
    flash_on(a, false);
}

/* LTE 보고 연결에 한 줄 실음. 연결이 받아 줬으면 true (닫는 중이면 안 받음) */
static bool ota_put_lte(app_t *a, const uint8_t *b, size_t n)
{
    char line[16 + 3 + 2 * APP_OTA_STATUS_LEN + 1];
    hex(a->settings.dev_eui, 8, line);
    line[16] = ',';
    line[17] = (char)('0' + APP_OTA_PORT);
    line[18] = ',';
    hex(b, n, line + 19);
    return lte_link_put(a->lte, line, 19u + 2u * n);
}

static void ota_work(app_t *a)
{
    if (a->lte_cmd_len != 0u) {
        const uint8_t n = a->lte_cmd_len;
        uint8_t c[sizeof(a->lte_cmd)];
        memcpy(c, a->lte_cmd, n);
        a->lte_cmd_len = 0u;
        a->cmd_via = 2u;
        (void)app_downlink(a, APP_CFG_PORT, c, n);
        a->cmd_via = 0u;
    }
    ota_t *o = a->ota;
    const uint32_t now = a->up_s;
    if (o == NULL) {
        ota_lte_status(a, now);             /* OTA 를 끈 빌드도 보드 알림(6 · 7 · 8 · 9)은 LTE 로 올림 (12/1 검수 c-6) */
        return;
    }
    if (a->batt_off && ota_busy(a)) {
        ota_abort(o, OTA_E_ABORT);          /* 셀이 낮아 쉬러 감 */
    }
    ota_step(o, now);
    if ((uint8_t)o->state != a->ota_prev) {
        a->ota_prev = (uint8_t)o->state;
        char m[96];
        if (o->state == OTA_FETCH) {
            say(a, "갱신: 받을 자리를 지움 → 받는 중");
        } else if (o->state == OTA_VERIFY) {
            snprintf(m, sizeof(m), "갱신: 다 받음 (달라고 %lu번 · 깨진 줄 %lu) → 검사 중", (unsigned long)o->reqs, (unsigned long)o->bad_lines);
            say(a, m);
        } else if (o->state == OTA_READY) {
            say(a, "갱신: 서명 맞음 → 곧 새 판으로 바꿈");
            a->ota_ready_s = now;
            ota_save(a);
        } else if (o->state == OTA_FAILED) {
            snprintf(m, sizeof(m), "갱신: 실패 (%s)", ota_err_name(o->err));
            say(a, m);
        }
        if (o->state == OTA_FETCH || o->state == OTA_READY || o->state == OTA_FAILED) {
            ota_status(a, (uint8_t)o->state, (uint8_t)o->err, o->ver);
            if (o->state != OTA_FETCH) {
                a->ota_hold = true;         /* 받던 연결을 상태를 실을 때까지(최대 2분) 열어 둠 (12/1 검수: 실패 상태가 LTE 로 안 갔음) */
                a->ota_st_s = now;
            }
        }
    }
    ota_lte_status(a, now);
    const bool up = a->lte != NULL && lte_link_up(a->lte);
    uint16_t idx;
    uint8_t n;
    if (up && ota_want(o, &idx, &n, now)) {
        const uint8_t b[8] = {1u, (uint8_t)(o->ver >> 24), (uint8_t)(o->ver >> 16), (uint8_t)(o->ver >> 8), (uint8_t)o->ver,
                              (uint8_t)(idx >> 8), (uint8_t)idx, n};
        (void)ota_put_lte(a, b, sizeof(b));     /* 못 실었으면 OTA_REQ_S 뒤에 다시 달라고 함 */
    }
    if (o->state == OTA_READY && now - a->ota_ready_s >= APP_OTA_GO_S) {
        say(a, "갱신: 은행을 바꾸고 다시 켬");
        ota_save(a);                        /* 틈(APP_OTA_GO_S) 동안 흐른 양까지 — READY 때 저장한 값만 넘기면 그 15 s 치가 빠짐 (12/1 검수) */
        const bool mk = a->ls_mark;
        lte_mark(a, false);                 /* 일부러 다시 켜는 것 — 새 판이 'LTE 중 재시작'으로 세어 첫 묶음을 미루지 않게 (12/17) */
        if (!ota_activate(o)) {             /* 보드에선 여기서 안 돌아옴 */
            ota_abort(o, OTA_E_FLASH);
            lte_mark(a, mk);
        }
    }
}

bool app_lte_test(app_t *a)
{
    if (a->lte != NULL && a->lte->link_on && lte_busy(a->lte)) {
        say(a, "LTE: 보고 연결을 쓰는 중 — 시험 안 함");
        return false;
    }
    if (a->lte == NULL || lte_busy(a->lte) || a->lte_want || a->batt_off) {
        return false;
    }
    const uint16_t mv = a->hw.batt_mv != NULL ? a->hw.batt_mv(a->hw.ctx) : 0u;
    if (mv < app_lte_min_mv(a)) {
        a->lte_refused++;
        say(a, "LTE: 셀이 LTE 최소 문턱 아래 — 시험 안 함");
        memset(&a->lte_last, 0, sizeof(a->lte_last));
        a->lte_last.code = LTE_R_LOW_BATT;  /* 서버가 '셀 낮아 안 함'을 알게 결과로 올림 */
        a->lte_last.csq = 99;
        a->lte_report_pending = true;
        return false;
    }
    say(a, "LTE: 켜기 시작");
    a->lte_want = true;                     /* lte_work 가 그때의 up_s 로 시작 (여기서 부르면 up_s 가 한 걸음 낡았을 수 있음) */
    return true;
}

/* 망 검색 LTE 만 맞추기 결과를 셈 · 로그 (보고 연결이 열릴 때와 LTE 가 끝날 때 — 연결을 계속 열어 두는 판도 첫 켬에 보이게, 12/3 검수 b-4) */
static void lte_mode_note(app_t *a)
{
    if (a->lte_last.mode_set) {
        say(a, "LTE: 망 검색을 LTE 만으로 바꿔 씀 (2G 막음)");
        a->lte->res.mode_set = false;           /* 열림 · 끝 두 번 찍히지 않게 (이번 결과 lte_last 에는 남겨 포트 2 에 실음) */
    }
    if (a->lte_last.mode_ok) {
        a->lte_mode_fails = 0u;
        a->lte_mode_next_s = a->up_s;
    } else if (a->lte_last.code == LTE_R_NO_LTE_ONLY) {
        if (a->lte_mode_fails < 255u) {
            a->lte_mode_fails++;
        }
        const uint8_t k = a->lte_mode_fails > 7u ? 6u : (uint8_t)(a->lte_mode_fails - 1u);
        uint32_t wait = APP_LTE_MODE_WAIT_S << k;
        if (wait > APP_LTE_MODE_WAIT_MAX_S) {
            wait = APP_LTE_MODE_WAIT_MAX_S;
        }
        a->lte_mode_next_s = a->up_s + wait;
        char m[96];
        snprintf(m, sizeof(m), "LTE: 망 검색을 LTE 만으로 못 맞춤 (%u번째) — %lu분 뒤 다시", (unsigned)a->lte_mode_fails,
                 (unsigned long)(wait / 60u));
        say(a, m);
    }
}

/* ── LTE 연결 셈 · 요약 (app.h APP_LTE_BO_STEPS, 이벤트 기록 종류 14 — 12/17 유섭님) ── */

/* 요약 기록 하나: 실패 뒤 처음 대답을 받았을 때 · 실패 없이 하루가 지났을 때(periodic). 지금 연결이 켜져 있던 초까지 실음 */
static void ls_summary(app_t *a, uint32_t now, bool periodic)
{
    if (a->lte->res.csq != 99u) {
        a->ls_csq = a->lte->res.csq;
    }
    const bool recov = a->ls_fails != 0u || a->ls_streak != 0u;
    if (!recov && !periodic && a->up_s - a->ls_last_s < APP_LTE_SUM_DAY_S) {
        return;
    }
    const uint32_t cur = now - a->lte->t_start;
    const uint32_t on = a->ls_on_s + (cur > a->ls_on_cur ? cur - a->ls_on_cur : 0u);
    const uint8_t fl = (uint8_t)((recov ? 0u : REPORT_LTE_F_PERIODIC) | (a->lte_bo_on ? REPORT_LTE_F_BACKOFF : 0u) |
                                 (a->lte->udp ? REPORT_LTE_F_UDP : 0u));
    report_event_t e;
    /* 단계 = 이 연결 앞에 실제로 쓰던 간격 (간격 늘리기를 안 켠 빌드는 늘 0 = 1 h) */
    report_ev_lte(&e, a->hw.now_s(a->hw.ctx), a->ls_fails, a->ls_streak, a->lte_bo_on ? app_lte_backoff_step(a->ls_streak) : 0u, fl, a->ls_code,
                  a->ls_data, a->ls_err, a->ls_csq, on);
    evq_push(a, &e);
    a->ls_sums++;
    char m[128];
    snprintf(m, sizeof(m), "LTE 요약: 실패 %lu (이어서 %u) · 마지막 실패 %u/%u/%u · 신호 %u · 켜 둔 %lu s%s", (unsigned long)a->ls_fails,
             (unsigned)a->ls_streak, (unsigned)a->ls_code, (unsigned)a->ls_data, (unsigned)a->ls_err, (unsigned)a->ls_csq, (unsigned long)on,
             recov ? "" : " · 주기");
    say(a, m);
    a->ls_on_cur = cur;
    a->ls_on_s = 0u;
    a->ls_fails = 0u;
    a->ls_last_s = a->up_s;
    a->ls_code = a->ls_data = REPORT_LTE_NONE;
    a->ls_err = 0xFFFFu;
}

/* 모듈 켬이 끝남 (lte_last 에 결과): 보고 연결이었으면 켜 둔 초를 더하고, 대답을 못 받았으면 실패로 셈 → 다음 묶음 간격 */
static void ls_end(app_t *a)
{
    if (a->lte_last.csq != 99u) {
        a->ls_csq = a->lte_last.csq;
    }
    if (!a->ls_live) {
        return;                                 /* 보고 연결이 아님 (LTE 시험 · 켜져 있던 것 끄기) */
    }
    a->ls_live = false;
    const uint32_t secs = a->lte_last.secs;
    a->ls_on_s += secs > a->ls_on_cur ? secs - a->ls_on_cur : 0u;
    a->ls_on_cur = 0u;
    const bool rest = a->ls_rest;
    a->ls_rest = false;
    if (a->ls_heard) {
        return;
    }
    if (rest) {
        return;                                 /* 셀이 낮아 쉬러 가며 끊음 — 건너뛴 묶음처럼 실패도 성공도 아님 (간격도 안 늘림, 12/17 검수) */
    }
    if (a->lte_last.code == LTE_R_OK && a->lte_last.data == LTE_D_LINK_STOP && a->lte->link_posts == 0u) {
        return;                                 /* 열린 연결을 아무것도 안 보내고 시켜서 닫음 — 실패도 성공도 아님 */
    }
    a->ls_fails++;
    a->ls_failed++;
    a->ls_code = (uint8_t)a->lte_last.code;
    a->ls_data = (uint8_t)a->lte_last.data;
    a->ls_err = a->lte_last.data >= LTE_D_LINK_UP ? a->lte_last.link_err : a->lte_last.rej;
    if (a->ls_streak < 255u) {
        a->ls_streak++;
    }
    keep_save(a);
    if (a->lte_bo_on && a->ls_hb && hourly_mode(a)) {
        const uint32_t gap = app_lte_backoff_s(a->ls_streak);
        const uint32_t t = a->ls_start_s + gap;
        if ((int32_t)(t - a->hb_next_s) > 0) {
            a->hb_next_s = t;                   /* 늘리기만 (LTE 만 설정 기다림 등 다른 미룸은 hourly_work 가 따로 봄) */
        }
        char m[112];
        snprintf(m, sizeof(m), "LTE 묶음: 서버 대답 없이 끝남 (이어서 %u번) — 다음 묶음은 켠 때부터 %lu시간 뒤", (unsigned)a->ls_streak,
                 (unsigned long)(gap / 3600u));
        say(a, m);
    }
}

/* LTE 시험을 한 칸 진행. 끝났으면 결과를 남기고 LoRa 로 올릴 차례로.
 * 시간은 up_s(안 뛰는 초)로 — RTC 시각을 쓰면 시계 맞출 때 기다림이 한꺼번에 끝남 */
static void lte_work(app_t *a, bool report)
{
    if (a->lte == NULL) {
        return;
    }
    const uint32_t now = a->up_s;
    if (a->lte_want && !lte_busy(a->lte)) {
        a->lte_want = false;
        lte_mark(a, true);                      /* 모듈을 켜기 앞에 표식 (12/17) — 끝나면(done) 지움 */
        if (!lte_start(a->lte, now)) {
            lte_mark(a, false);
        }
    }
    const bool link_want = a->lte_link_set && !a->batt_off &&
                           ((a->live_s != 0u && (a->live_paths & APP_PATH_LTE) != 0u) || a->lte_keep || ota_busy(a) ||
                            (a->ota != NULL && a->ota_hold && a->ota_lte_pending && now - a->ota_st_s < APP_OTA_STATUS_HOLD_S) ||
                            a->hb_on);
    if (link_want && !lte_busy(a->lte) && !a->lte->done && (int32_t)(now - a->lte_link_next_s) >= 0 &&
        (int32_t)(now - a->lte_mode_next_s) >= 0) {
        a->lte_link_next_s = now + APP_LTE_LINK_RETRY_S;    /* 못 열고 꺼지면 이때 다시 */
        const uint16_t mv = a->hw.batt_mv != NULL ? a->hw.batt_mv(a->hw.ctx) : 0u;
        if (mv < app_lte_min_mv(a)) {
            a->lte_refused++;
            say(a, "LTE: 셀이 LTE 최소 문턱 아래 — 보고 연결 안 켬");
        } else {
            lte_mark(a, true);                  /* 모듈을 켜기 앞에 표식 (12/17) */
            if (lte_link_start(a->lte, now)) {
                a->lte_link_starts++;
                a->ls_live = true;              /* 연결 하나를 셈: 켬 ~ 끝 */
                a->ls_heard = false;
                a->ls_rest = false;
                a->ls_hb = a->hb_on;
                a->ls_start_s = now;
                a->ls_on_cur = 0u;
                a->ls_sessions++;
                say(a, "LTE: 보고 연결 켜기 시작");
            } else {
                lte_mark(a, false);
            }
        }
    }
    if (!link_want && a->lte->link_on && lte_busy(a->lte)) {
        lte_stop(a->lte);                       /* 길에서 LTE 를 뺐거나 빠른 보고를 끔(1분 보고용으로 켜 둔 게 아니면) · 쉬러 감 → 닫고 끔 */
    }
    if (!lte_busy(a->lte) && !a->lte->done && (int32_t)(now - a->next_lte_guard) >= 0) {
        /* 켤 때 한 번 + 10분마다: 시키지 않았는데 켜져 있으면 끔
         * (워치독 · 오류로 MCU 만 다시 켜진 뒤, 또는 지난번에 못 껐을 때 — 켜진 채면 12.5 mA 가 계속 흐름) */
        a->next_lte_guard = now + APP_LTE_GUARD_S;
        if (lte_off_start(a->lte, now)) {
            a->lte_left_on++;
            say(a, "LTE: 켜져 있음 → 끔");
        }
    }
    udp_ctr_work(a);                            /* UDP 순번 예약은 보내기(lte_step) 앞에서 — 연결이 열려 있고 보낼 줄이 있을 때만 */
    if (lte_busy(a->lte)) {
        (void)lte_step(a->lte, now);
    }
    if (a->ls_live) {
        /* 서버 대답을 받았나: UDP 길은 서명이 맞는 대답 · HTTPS 길은 200 (12/17) */
        if (!a->ls_heard && (a->lte->udp ? a->lte->udp_heard : a->lte->link_ok > 0u)) {
            a->ls_heard = true;
            ls_summary(a, now, false);
            if (a->ls_streak != 0u) {
                a->ls_streak = 0u;              /* 간격을 처음(1 h)으로 */
                keep_save(a);
            }
        } else if (a->ls_heard && a->up_s - a->ls_last_s >= APP_LTE_SUM_DAY_S) {
            ls_summary(a, now, true);           /* 연결을 켜 두는 빌드: 하루 한 번 */
        }
    }
    if (a->lte->link_evt) {
        a->lte->link_evt = false;               /* 보고 연결이 열림 — 켜 둔 채로 결과를 한 번 올림 */
        a->lte_last = a->lte->res;
        a->lte_report_pending = report && !a->hb_on;   /* 한 시간 묶음은 열림을 안 올림 (시간마다 LoRa 한 번 아낌) */
        char m[120];
        snprintf(m, sizeof(m), "LTE: 보고 연결 열림 · 신호 %u · %s · %u s · IP %s", (unsigned)a->lte_last.csq, a->lte_last.oper,
                 (unsigned)a->lte_last.secs, a->lte_last.ip[0] ? a->lte_last.ip : "-");
        say(a, m);
        lte_mode_note(a);
    }
    if (a->lte->done) {
        a->lte->done = false;
        a->lte_last = a->lte->res;
        a->lte_report_pending = report && !(a->hb_quiet && a->lte_last.data == LTE_D_LINK_STOP);   /* 묶음을 다 보내고 닫음은 안 올림 */
        a->hb_quiet = false;
        char m[160];
        snprintf(m, sizeof(m), "LTE: %s · 신호 %u · %s · %u s%s · 데이터 %s (ping %u/%u · %u ms · IP %s)", lte_code_name(a->lte_last.code),
                 (unsigned)a->lte_last.csq, a->lte_last.oper, (unsigned)a->lte_last.secs,
                 a->lte_last.off == LTE_OFF_FAILED ? " · 못 끔!" : "", lte_data_name(a->lte_last.data),
                 (unsigned)a->lte_last.ping_rcvd, (unsigned)a->lte_last.ping_sent, (unsigned)a->lte_last.ping_ms,
                 a->lte_last.ip[0] ? a->lte_last.ip : "-");
        say(a, m);
        if (a->lte_last.rej != 0u || a->lte_last.apn_reset) {
            snprintf(m, sizeof(m), "LTE: 망 거절 사유 %u%s", (unsigned)a->lte_last.rej, a->lte_last.apn_reset ? " · 1번 연결 APN 비움" : "");
            say(a, m);
        }
        lte_mode_note(a);
        if (a->ls_mark || a->mark_run != 0u) {
            a->ls_mark = false;                 /* 모듈 켬이 스스로 끝남 (성공이든 실패든) → 표식 지움 (12/17) */
            a->mark_run = 0u;
            keep_save(a);
        }
        ls_end(a);
        if (a->lte->link_on) {
            snprintf(m, sizeof(m), "LTE 연결 끝: %s · 오류 %u · POST %lu · 200 %lu · 그 밖 %lu · 다시 %lu · 버림 %lu",
                     lte_data_name(a->lte_last.data), (unsigned)a->lte_last.link_err, (unsigned long)a->lte->link_posts,
                     (unsigned long)a->lte->link_ok, (unsigned long)a->lte->link_http_err, (unsigned long)a->lte->link_reopens,
                     (unsigned long)a->lte->link_dropped);
            say(a, m);
        }
    }
}

bool app_set_lte_link(app_t *a, const char *host, const char *path)
{
    if (a->lte == NULL || !lte_link_cfg(a->lte, host, path)) {
        say(a, "LTE: 보고 보낼 곳이 이상함 — 안 씀");
        return false;
    }
    a->lte_link_set = true;
    a->lte_link_http = true;
    lte_set_line_cb(a->lte, on_lte_line, a);    /* 대답 본문의 받음 알림(A 줄) · 갱신 줄 (12/1) */
    a->live_paths = APP_PATH_LORA | APP_PATH_LTE;   /* 기본은 두 길 다 (빌드 옵션 LIVE_PATHS · 명령 06 으로 바꿈) */
    a->lte_link_next_s = a->up_s;
    /* UDP 를 먼저 넣었으면 연결은 UDP 로 엶 (lte_link_cfg_udp) — 로그가 실제 길을 말하게 (12/7 검수 작은 것 8) */
    say(a, a->lte->udp ? "LTE: HTTPS 주소도 넣음 — 보고는 UDP 로 보냄 (HTTPS 로 되돌리려면 다시 구움)"
                       : "LTE: 빠른 보고를 LTE 로도 보냄 (HTTPS · 벤치 빌드)");
    return true;
}

/* UDP 순번 ctr 예약 (12/7 검수 막1): 수신기는 기기마다 받은 가장 큰 ctr 이하를 버림 → 계량기 ctr 는 절대 안 되돌아가야 함.
 * 계수 기록(counter.udp_ctr)에 "여기까지 쓸 수 있음"을 먼저 저장하고, 저장이 된 뒤에만 LTE 쪽 한도를 올림(lte_udp_ctr_allow).
 * 다시 켜면 저장값 위에서 시작 → 그 사이 쓴 ctr 는 다 저장값 이하라 안 겹침. 묶음(APP_UDP_CTR_BLOCK)마다 한 번 저장.
 * 예약은 보낼 때가 돼서야 함 (12/7 검수 2차 A2): 켤 때마다 묶음을 하나씩 태우면 껐다 켜기가 잦을 때 ctr 가 RTC 보다
 * 한참 앞서 가서, 계수 기록을 잃은 뒤 RTC 로 시작하면 앞에 쓴 ctr 보다 작아질 수 있음.
 * 계수 기록을 통째로 적으므로 누적 · 순번도 같이 적힘 — 켤 때 되살린 값은 app_init 이 이미 counter 에 맞춰 둠 (A1) */
static bool udp_ctr_reserve(app_t *a)
{
    const uint32_t base = a->counter.udp_ctr > a->udp_ctr_ok ? a->counter.udp_ctr : a->udp_ctr_ok;
    const uint32_t want = a->udp_ctr_ok > UINT32_MAX - APP_UDP_CTR_BLOCK ? UINT32_MAX : a->udp_ctr_ok + APP_UDP_CTR_BLOCK;
    a->counter.udp_ctr = want > base ? want : base;   /* 저장값은 늘기만 (실패해 RAM 에 남은 값이 더 커도 그대로) */
    if (a->counter.udp_ctr <= a->udp_ctr_ok) {
        return false;                       /* 32비트를 다 씀 — 실제로는 안 옴 */
    }
    flash_on(a, true);
    const bool saved = a->nv_ctr != NULL && counter_save(a->nv_ctr, &a->counter) == NVLOG_OK;
    flash_on(a, false);
    if (!saved) {
        a->udp_ctr_save_fails++;
        a->udp_ctr_retry_s = a->up_s + APP_UDP_CTR_RETRY_S;
        if (!a->udp_ctr_failing) {
            a->udp_ctr_failing = true;      /* 로그는 한 번만 — 다시 될 때까지 UDP 는 안 보냄(줄은 칸에 둠) */
            say(a, "LTE: UDP 순번 저장 실패 — 저장될 때까지 UDP 안 보냄 (60 s 마다 다시)");
        }
        return false;
    }
    a->udp_ctr_ok = a->counter.udp_ctr;
    a->udp_ctr_saves++;
    lte_udp_ctr_allow(a->lte, a->udp_ctr_ok);
    if (a->udp_ctr_failing) {
        a->udp_ctr_failing = false;
        say(a, "LTE: UDP 순번 저장 됨 — 다시 보냄");
    }
    return true;
}

/* 쓴 순번이 예약 끝에 APP_UDP_CTR_MARGIN 안으로 다가옴 → 다음 묶음을 저장할 때 */
static bool udp_ctr_low(const app_t *a)
{
    return a->udp_ctr_ok - lte_udp_ctr_last(a->lte) <= APP_UDP_CTR_MARGIN;
}

/* 예약 저장이 안 되고 쓸 순번도 없음 — UDP 로 아무것도 못 보냄 (12/7 검수 2차 A3) */
static bool udp_ctr_stuck(const app_t *a)
{
    return a->udp_ctr_on && a->lte->udp && a->udp_ctr_failing && lte_udp_ctr_last(a->lte) >= a->udp_ctr_ok;
}

/* 걸음마다: 패킷 하나가 곧 순번을 쓸 때만 — 보고 연결이 열려 있고(lte_link_up) 보낼 줄이 칸에 있고 쓴 순번이 예약 끝에
 * 다가오면 다음 묶음을 먼저 저장. 연결이 꺼져 있으면 안 함 — 보내지도 않을 묶음을 켤 때마다 태우지 않게 (12/7 검수 2차 A2).
 * 모듈을 켜기만 한 때(망 등록 전)도 안 함 (12/7 검수 3차 A2): 켤 때부터 연결을 켜 두는 빌드(LTE_MINUTE · app_set_lte_keep)는
 * 켜자마자 lte_busy 라, 첫 패킷 전에 다시 켜지기를 되풀이하면 켤 때마다 묶음 하나씩 탔음.
 * 연결이 이번 lte_step 안에서 열리면 그 걸음엔 안 보냄 (열린 걸음은 상태만 바뀜) → 다음 걸음 여기서 예약한 뒤 보냄 */
static void udp_ctr_work(app_t *a)
{
    if (!a->udp_ctr_on || !a->lte->udp || !lte_link_up(a->lte) || a->lte->tx_len <= a->lte->tx_sent) {
        return;
    }
    if (!udp_ctr_low(a)) {
        return;
    }
    if (a->udp_ctr_failing && (int32_t)(a->up_s - a->udp_ctr_retry_s) < 0) {
        return;                             /* 저장 실패 뒤엔 걸음마다 말고 APP_UDP_CTR_RETRY_S 뒤에 */
    }
    (void)udp_ctr_reserve(a);
}

bool app_set_lte_udp(app_t *a, const char *host, uint16_t port, const uint8_t key[32])
{
    /* 순번 시작값 = 저장한 예약 끝과 지금 RTC 시각 중 큰 쪽 (12/7 검수 막1).
     * 저장값: 다시 켜도 · RTC 가 초기화 · 뒤로 가도 앞에 쓴 순번보다 뒤에서 시작. RTC: 계수 기록이 지워진 뒤에도 대개 앞보다 뒤 */
    const uint32_t rtc = a->hw.now_s != NULL ? a->hw.now_s(a->hw.ctx) : 0u;
    const uint32_t seed = a->counter.udp_ctr > rtc ? a->counter.udp_ctr : rtc;
    if (a->lte == NULL || !lte_link_cfg_udp(a->lte, host, port, a->settings.dev_eui, key, seed)) {
        say(a, "LTE: UDP 로 보낼 곳이 이상함 — 안 씀");
        return false;
    }
    if (!a->lte_link_set) {
        a->live_paths = APP_PATH_LORA | APP_PATH_LTE;   /* app_set_lte_link 와 같은 기본값 */
        a->lte_link_next_s = a->up_s;
    }
    a->lte_link_set = true;
    lte_set_line_cb(a->lte, on_lte_line, a);
    a->udp_ctr_on = true;
    a->udp_ctr_ok = seed;                   /* LTE 쪽 한도 = seed (아직 못 보냄) — 연결이 열리고 보낼 줄이 생기면 udp_ctr_work 가 예약을 저장해야 보냄 */
    a->udp_ctr_failing = false;
    a->udp_ctr_retry_s = a->up_s;
    /* 여기서는 저장 안 함 (12/7 검수 2차 A2): 안 보내고 다시 켜지면 seed 를 또 max(저장값, RTC) 로 잡으면 되므로 순번은 안 되돌아감 */
    say(a, a->lte_link_http ? "LTE: 보고를 UDP 로 보냄 (암호화 · 서명) — HTTPS 주소는 안 씀 (되돌리려면 다시 구움)"
                            : "LTE: 보고를 UDP 로 보냄 (암호화 · 서명)");
    return true;
}

void app_set_lte_keep(app_t *a, bool on)
{
    a->lte_keep = on;
    if (on) {
        a->lte_link_next_s = a->up_s;           /* 바로 켬 */
    }
}

void app_set_live_paths(app_t *a, uint8_t paths)
{
    a->live_paths = (uint8_t)(paths & (APP_PATH_LORA | APP_PATH_LTE));
    a->lte_link_next_s = a->up_s;               /* LTE 를 넣었으면 바로 켬 (빼면 lte_work 가 닫음) */
}

void app_set_boot(app_t *a, bool abnormal)
{
    a->boot_flags = REPORT_F_BOOT | (abnormal ? REPORT_F_FAULT_RESET : 0u);
}

void app_set_keep(app_t *a, const app_keep_t *k)
{
    a->keep = *k;
}

void app_set_boot_info(app_t *a, const app_boot_t *b)
{
    a->boot = *b;
    a->boot_set = true;
    a->boot_evt_next_s = a->up_s;           /* 첫 app_step 에서 켜짐 기록 */
    app_set_boot(a, b->cause == APP_BOOT_IWDG || b->cause == APP_BOOT_FAULT);
    /* 백업 칸: 지난 켜짐이 남긴 LTE 표식 · 이어진 실패 수. 표시(위 8비트)가 없으면 전원이 완전히 나갔다 온 것 · 옛 판 → 다 0 */
    const uint32_t w = a->keep.get != NULL ? a->keep.get(a->keep.ctx) : 0u;
    const bool have = (w & APP_KEEP_MAGIC_MASK) == APP_KEEP_MAGIC;
    a->ls_streak = have ? (uint8_t)(w >> 8) : 0u;
    a->mark_run = have ? (uint8_t)(w >> 16) : 0u;
    a->boot_mark = have && (w & APP_KEEP_MARK) != 0u;
    a->boot_mark_counted = false;
    if (a->boot_mark && b->cause != APP_BOOT_PIN && b->cause != APP_BOOT_SOFT) {
        /* LTE 를 켜는 · 쓰는 중에 재시작됨 (모듈 켜는 전류에 전압이 꺼짐 · 그동안 워치독 · 오류) → 실패한 연결 하나로 셈.
         * 리셋 핀 · 소프트웨어 재시작은 일부러 한 것(디버거 · 버튼 · 원격 갱신)이라 안 셈 */
        a->boot_mark_counted = true;
        if (a->ls_streak < 255u) {
            a->ls_streak++;
        }
        if (a->mark_run < 255u) {
            a->mark_run++;
        }
        a->ls_fails = 1u;
        a->ls_failed++;
        a->ls_code = REPORT_LTE_CODE_MARK;
        a->ls_data = b->cause;
        a->ls_err = 0u;
    } else {
        a->mark_run = 0u;
    }
    a->boot_mark_run = a->mark_run;
    a->ls_mark = false;
    if (a->boot_mark || have) {
        keep_save(a);                       /* 표식을 지움 (센 값은 남김) */
    }
    if (a->boot_mark) {
        char m[144];
        snprintf(m, sizeof(m), "LTE: 지난 켜짐이 LTE 를 켜는 · 쓰는 중에 끝남 (표식 남음)%s · 이어진 실패 %u", a->boot_mark_counted ? " — 실패로 셈" :
                 " — 일부러 다시 켠 것이라 안 셈", (unsigned)a->ls_streak);
        say(a, m);
    }
    hb_first(a);
}

void app_set_lte_backoff(app_t *a, bool on)
{
    a->lte_bo_on = on;
    hb_first(a);
}

void app_set_board_bad(app_t *a)
{
    a->board_bad = true;
}

static bool no_answer(rak_err_t e) { return e == RAK_E_TIMEOUT || e == RAK_E_IO; }

/* 가입 시작 (시각 · 횟수 기록) */
static rak_err_t join(app_t *a, uint32_t now)
{
    const rak_err_t e = rak_join_start(a->rak);
    a->joins++;
    a->timereq_on = false;                  /* 새 세션엔 시각 요청을 다시 걺 — 요청 뒤 답 전에 모듈만 리셋되면 굳던 것 (12/3 검수 4번) */
    a->join_start_s = now;
    a->next_join_s = now + (e == RAK_E_BUSY ? APP_JOIN_BUSY_RETRY_S : APP_JOIN_RETRY_S);
    if (no_answer(e)) {
        a->lora_misses++;
    }
    return e;
}

/* 설정 실패 · 무응답이면 10분 뒤 모듈 리셋부터 다시 */
static rak_err_t lora_start_failed(app_t *a, rak_err_t e, const char *msg)
{
    say(a, msg);
    a->lora_ready = false;
    a->lora_need_reset = true;
    a->next_lora_try_s = a->hw.now_s(a->hw.ctx) + APP_JOIN_RETRY_S;
    return e;
}

rak_err_t app_lora_start(app_t *a)
{
    const bool first = !a->lora_started;
    a->lora_started = true;
    a->lora_ready = false;
    a->tx_live = false;
    a->tx_is_lte = false;                   /* 보내던 LTE 결과도 버림 — 남아 있으면 다음 링 기록이 '보냄' 표시를 못 받음 */
    a->tx_is_cnt = false;
    a->tx_is_cal = false;
    a->tx_is_ota = false;
    a->tx_is_evt = false;
    rak_give_up(a->rak);                    /* 처음부터 다시: 전에 기다리던 소식은 버림 */
    /* 켤 때 셀이 이미 낮으면 가입(송신)부터 하지 않음 — 1분 보고 한 번으로 바로 쉬러 가게 */
    const uint16_t mv0 = a->hw.batt_mv != NULL ? a->hw.batt_mv(a->hw.ctx) : 0u;
    if (mv0 != 0u && mv0 < app_batt_off_mv(a)) {
        a->batt_low_n = (uint8_t)(APP_BATT_OFF_COUNT - 1u);
        a->next_lora_try_s = a->hw.now_s(a->hw.ctx) + APP_JOIN_RETRY_S;
        say(a, "LoRa: 셀이 낮아 시작 안 함");
        return RAK_E_BUSY;
    }
    if (first) {
        /* MCU 만 다시 켜지면(워치독 · 리셋 핀 · 굽기) 모듈은 앞에서 시킨 가입을 계속하는 중이라
         * AT+JOIN 이 AT_BUSY_ERROR → 10분 동안 보고가 빔 (11/30 PCB3_2 실측). 켤 때 모듈도 리셋해 처음부터 같이 시작 */
        (void)rak_hw_reset(a->rak);
    }
    bool set = false;
    rak_err_t e = rak_ensure_baud(a->rak, APP_LORA_BAUD, APP_LORA_BAUD_OLD, &set);
    if (e != RAK_OK) {
        return lora_start_failed(a, e, "LoRa: 모듈 응답 없음");
    }
    if (!a->settings.keys_set) {
        say(a, "LoRa: 키 없음 — 기록만 쌓음");
        return RAK_OK;
    }
    char dev[17], app[17], key[33];
    hex(a->settings.dev_eui, 8, dev);
    hex(a->settings.app_eui, 8, app);
    hex(a->settings.app_key, 16, key);
    rak_cfg_t c;
    rak_default_cfg(&c);
    c.band = a->settings.band;
    c.lbt = (c.band == 7u);          /* 국내 KR920 만 LBT */
    c.dev_eui = dev;
    c.app_eui = app;
    c.app_key = key;
    e = rak_configure(a->rak, &c);
    if (e != RAK_OK) {
        return lora_start_failed(a, e, "LoRa: 설정 실패");
    }
    a->lora_ready = true;
    a->lora_need_reset = false;
    a->lora_misses = 0;
    return join(a, a->hw.now_s(a->hw.ctx));
}

static void build_report(app_t *a, const meter_minute_t *mm, uint32_t now, report_t *r)
{
    memset(r, 0, sizeof(*r));
    r->seq = a->counter.report_seq;
    r->unix_s = now;
    r->total_nm3 = a->meter.total_nm3;
    r->flow_nm3h = mm->flow_nm3h;
    r->pg_pa = mm->pg_mean_pa;
    r->dp_pa = mm->dp_mean_pa;
    r->t_c = mm->t_mean_c;
    r->patm_pa = mm->patm_mean_pa;
    uint16_t f = 0;
    if (mm->flowing) f |= REPORT_F_FLOWING;
    if (mm->venting) f |= REPORT_F_VENTING;
    if (mm->depleted) f |= REPORT_F_DEPLETED;
    if (a->meter.leak_active) f |= REPORT_F_LEAK_B;
    if (mm->out_of_range) f |= REPORT_F_OUT_OF_RANGE;
    if (!a->settings.zero_set || a->settings.zero_auto) f |= REPORT_F_ZERO_UNSET;   /* 켤 때 알아서 잡은 영점도 "확인 안 됨" (12/3 검수 2번) */
    if (a->hw.time_valid == NULL || !a->hw.time_valid(a->hw.ctx)) f |= REPORT_F_TIME_UNSYNCED;
    if (mm->secs < 54.0) f |= REPORT_F_INCOMPLETE;
    if (a->baro_held_min) f |= REPORT_F_BARO_HELD;
    a->baro_held_min = false;
    /* 비교 시험용 두 칸: 이 분에 읽은 값의 평균, 없으면 NAN → 0x8000 */
    r->sdp_dp_pa = a->sdp_n > 0u ? a->sdp_sum / (double)a->sdp_n : NAN;
    r->t_probe_c = a->probe_n > 0u ? a->probe_sum / (double)a->probe_n : NAN;
    /* v3 (12/1 유섭님): 함체 안 온도(기압계 칩) 1분 평균 · 실제 부피 누적 */
    r->t_box_c = a->box_n > 0u ? a->box_sum / (double)a->box_n : NAN;
    r->total_m3 = a->meter.total_m3;
    a->sdp_sum = a->probe_sum = a->box_sum = 0.0;
    a->sdp_n = a->probe_n = a->box_n = 0u;
    const uint16_t mv = a->hw.batt_mv != NULL ? a->hw.batt_mv(a->hw.ctx) : 0u;
    {
        /* 배터리 없음 의심 (12/2): 이 1분 측정을 판정에 넣음 — 기록은 do_minute 의 gone_work 가 냄 */
        static const batt_gone_cfg_t GONE = {APP_BATT_GONE_JUMP_MV, APP_BATT_GONE_QUIET_MV, APP_BATT_GONE_WINDOW,
                                             APP_BATT_GONE_JUMPS, APP_BATT_GONE_CLEAR_N, APP_BATT_GONE_HIGH_MV,
                                             APP_BATT_GONE_CLEAR_LONG};
        (void)batt_gone_step(&a->gone, &GONE, mv, a->lte != NULL && lte_busy(a->lte));
    }
    if (mv != 0u) {
        a->batt_flags = report_battery_flags(mv, a->batt_flags);
        f |= a->batt_flags;
        if (a->batt_off) {
            /* 쉬는 중: 매분 잰 셀이 ON 이상이면 이 기록부터 다시 보냄 — 밀린 기록은 다시 보내기로 (12/1 유섭님) */
            if (mv >= app_batt_on_mv(a)) {
                a->batt_off = false;
                a->batt_low_n = 0;
                char m[64];
                snprintf(m, sizeof(m), "전원: 셀 %u mV → 보내기 다시 시작", (unsigned)mv);
                say(a, m);
            }
        } else {
            /* 3.3 V 종료: 한 번 튄 값으로 멈추지 않게 이어서 낮을 때만 */
            a->batt_low_n = (mv < app_batt_off_mv(a)) ? (uint8_t)(a->batt_low_n + 1u) : 0u;
            if (a->batt_low_n >= APP_BATT_OFF_COUNT) {
                f |= REPORT_F_BATT_OFF;
                a->batt_off_pending = true;
            }
        }
    }
    f |= a->boot_flags;                 /* 켠 뒤 첫 기록에만 */
    a->boot_flags = 0u;
    r->batt_mv = mv;
    r->flags = f;
}

static void do_minute(app_t *a, uint32_t now)
{
    meter_minute_t mm;
    meter_minute(&a->meter, &mm);
    evt_drain(a, now);                  /* 방출 · 누설은 분 경계에서 끝남 — 순번을 이 분 누적 저장에 같이 넣음 */
    report_t r;
    build_report(a, &mm, now, &r);
    gone_work(a, now);                  /* 배터리 없음 의심 (12/2) — 이벤트 순번을 이 분 누적 저장에 같이 넣음 */
    sens_work(a, now);                  /* 차압 센서 어긋남 · 둘 다 나쁨 (12/17) */
    if (a->thr_report_pending) {
        a->thr_report_pending = false;
        thr_event(a, now);              /* 셀 문턱 (12/3) — 켤 때 · 명령 09 뒤 첫 1분 */
    }
    {
        /* 보드에서 값을 바로 보게 1분마다 한 줄 (보드 오면 2 · 4 · 7단계) */
        char m[384];                    /* 보통 250 B, 값이 다 커도 320 B 안 (11/24 SDP810 · DS18B20 · 영점, 12/1 실제 부피 · 함체 온도) */
        snprintf(m, sizeof(m),
                 "1분 #%u: 차압 %.2f Pa · 정압 %.0f Pa · 기압 %.0f Pa · 온도 %.1f C · 셀 %u mV · 유량 %.3f Nm3/h · 누적 %.4f Nm3 · %.4f m3 · 비트 %04X · SDP810 %.2f Pa · DS18B20 %.2f C · 함체 %.2f C · 영점 %.2f Pa",
                 (unsigned)r.seq, r.dp_pa, r.pg_pa, r.patm_pa, r.t_c, (unsigned)r.batt_mv, r.flow_nm3h, r.total_nm3, r.total_m3,
                 (unsigned)r.flags, r.sdp_dp_pa, r.t_probe_c, r.t_box_c, a->meter.zero_pa);
        say(a, m);
    }
    if (a->meter.zero_limit_hits != a->zero_hits_said) {
        a->zero_hits_said = a->meter.zero_limit_hits;
        say(a, "영점 따라가기: 버튼 영점 ±1 Pa 한도에 닿음 — SDP810 관이 빠졌거나 센서 한쪽 이상, 관 확인");
    }
    uint8_t bytes[REPORT_LEN];
    report_encode(&r, bytes);
    memcpy(a->last_rep, bytes, REPORT_LEN);     /* 링을 못 쓸 때 한 시간 묶음이 이것을 보냄 (12/17, 16c) */
    a->last_rep_ok = true;
    if (a->lte_link_set && (a->live_paths & APP_PATH_LTE) != 0u && a->lte != NULL && !a->hb_on) {
        /* 1분 보고도 LTE 로 (11/30): 같은 바이트를 보고 연결에 실음 — LoRa 첫 송신과 같아 서버가 한 줄로 합침.
         * 링 '보냄' 표시 · 다시 보내기는 LoRa 송신 끝 · 받음 알림 기준. 한 시간 묶음 중엔 묶음이 링에서 실음 (12/1) */
        char line[16 + 3 + 2 * REPORT_LEN + 1];
        hex(a->settings.dev_eui, 8, line);
        line[16] = ',';
        line[17] = (char)('0' + APP_LORA_PORT);
        line[18] = ',';
        hex(bytes, REPORT_LEN, line + 19);
        if (lte_link_put(a->lte, line, 19u + 2u * REPORT_LEN)) {
            a->minute_lte_sent++;
        }
        (void)cal_lte_put(a);               /* 교정값 보고도 LTE 로 (12/17) — 차례일 때만 한 줄 */
    }

    flash_on(a, true);
    uint32_t seq;
    bool stored = true;
    if (ring_append_rec(a->ring, RING_PORT_REPORT, bytes, REPORT_LEN, &seq) == RING_OK) {
        a->fresh_pending = true;
        a->fresh_seq = seq;
    } else {
        stored = false;
        say(a, "링 저장 실패");
        if (!a->batt_off) {
            /* 순번은 이미 씀 → 이 한 번은 RAM 에서 LoRa 로 (안 보내면 영영 빈 순번 — 서버 S 가 멈춤, 12/1 검수 c-3) */
            memcpy(a->fresh_ram, bytes, REPORT_LEN);
            a->fresh_ram_pending = true;
        }
    }
    a->counter.total_nm3 = a->meter.total_nm3;
    a->counter.total_m3 = a->meter.total_m3;
    a->counter.ring_next_seq = a->ring->next_seq;
    a->counter.report_seq = (uint16_t)(r.seq + 1u);
    a->counter.vent_minutes = a->meter.vent_minutes;
    a->counter.depletions = a->meter.depletions;
    a->counter.events = a->meter.events.count;
    a->counter.leaks = a->meter.leaks;
    a->counter.leak_active = a->meter.leak_active;
    a->counter.leak_start_s = a->meter.leak_active ? evt_unix(a, now, a->meter.leak_run_clk) : 0u;
    a->counter.unix_s = now;
    if (counter_save(a->nv_ctr, &a->counter) != NVLOG_OK) {
        stored = false;
        say(a, "누적 저장 실패");
    }
    a->store_failed = !stored;          /* LED 빨강 3번 */
    flash_on(a, false);
    a->reports++;
}

/* 링의 기록 하나를 보냄. resend 면 "다시 보냄" 비트를 켜서. */
static bool send_seq(app_t *a, uint32_t seq, bool resend)
{
    ring_rec_t rec;
    flash_on(a, true);
    const ring_err_t e = ring_read(a->ring, seq, &rec);
    flash_on(a, false);
    if (e != RING_OK) {
        return false;
    }
    uint8_t out[RING_PAYLOAD_MAX];
    memcpy(out, rec.report, rec.len);
    if (resend) {
        (void)report_set_resent(out, rec.len);  /* 비트만 켬 — 옛 v2 기록은 v2 그대로 나감 (12/1) */
    }
    const rak_err_t se = rak_send_start(a->rak, rec.port, out, rec.len);
    if (se != RAK_OK) {
        if (no_answer(se)) {
            a->lora_misses++;
        }
        return false;
    }
    a->tx_live = true;
    a->tx_is_lte = false;
    a->tx_is_cnt = false;
    a->tx_is_cal = false;
    a->tx_is_ota = false;
    a->tx_is_live = false;
    a->tx_seq = seq;
    a->tx_start_s = a->hw.now_s(a->hw.ctx);
    return true;
}

/* 링에 못 넣은 1분 보고를 RAM 에서 한 번 보냄 — '보냄' 표시할 칸 없음 (12/1 검수 c-3) */
static bool send_ram(app_t *a)
{
    const rak_err_t se = rak_send_start(a->rak, APP_LORA_PORT, a->fresh_ram, REPORT_LEN);
    if (se != RAK_OK) {
        if (no_answer(se)) {
            a->lora_misses++;
        }
        return false;
    }
    a->tx_live = true;
    a->tx_is_lte = false;
    a->tx_is_cnt = false;
    a->tx_is_cal = false;
    a->tx_is_ota = false;
    a->tx_is_live = false;
    a->tx_seq = APP_TX_NO_SEQ;
    a->tx_start_s = a->hw.now_s(a->hw.ctx);
    return true;
}

/* ── 이벤트 기록 (포트 9, app.h APP_EVT_PORT · 12/1 유섭님) ── */

/* 이벤트 기록 하나를 묶고 → LTE 한 줄(열려 있으면) → 링에 넣고 보낼 줄에. 순번은 여기서 매김 (e->seq 를 채움) */
static void evt_put(app_t *a, report_event_t *e)
{
    static const char *const KIND[] = {"?", "조리", "고갈", "방출", "누설", "배터리 없음 의심", "배터리 돌아옴", "셀 문턱",
                                       "두 차압 센서 어긋남", "차압 센서 둘 다 나쁨", "영점", "교정값 바뀜",
                                       "시계 맞춤", "켜짐", "LTE 요약"};
    e->seq = a->counter.evt_seq++;
    uint8_t b[REPORT_EVENT_LEN];
    report_event_encode(e, b);
    a->evt_made++;
    char msg[128];
    int n = snprintf(msg, sizeof(msg), "이벤트 #%u %s: 시작 %lu · %lu s", (unsigned)e->seq,
                     KIND[e->kind <= REPORT_EV_MAX ? e->kind : 0u], (unsigned long)e->start_s, (unsigned long)e->dur_s);
    if (n > 0 && (size_t)n < sizeof(msg) && !(isnan(e->nm3) && isnan(e->m3))) {
        snprintf(msg + n, sizeof(msg) - (size_t)n, " · %.4f Nm3 · %.4f m3", e->nm3, e->m3);   /* 배터리 기록(5 · 6)엔 부피 없음 */
    }
    say(a, msg);
    bool on_lte = false;
    if (a->lte != NULL && lte_link_up(a->lte)) {
        /* LTE 쪽은 줄마다 받았다는 표시가 없어 '보냄' 표시 · 다시 보내기는 LoRa 기준 (서버가 순번으로 합침) */
        char line[16 + 3 + 2 * REPORT_EVENT_LEN + 1];
        hex(a->settings.dev_eui, 8, line);
        line[16] = ',';
        line[17] = (char)('0' + APP_EVT_PORT);
        line[18] = ',';
        hex(b, REPORT_EVENT_LEN, line + 19);
        if (lte_link_put(a->lte, line, 19u + 2u * REPORT_EVENT_LEN)) {
            a->evt_lte_sent++;
            on_lte = true;
        }
    }
    flash_on(a, true);
    uint32_t seq;
    if (ring_append_rec(a->ring, APP_EVT_PORT, b, REPORT_EVENT_LEN, &seq) == RING_OK) {
        if (a->evt_fresh_n >= APP_EVT_FRESH) {
            /* 줄이 차면 가장 오래된 것을 뺌 — 링에 '안 보냄'으로 남아 다시 보내기로 감 */
            memmove(&a->evt_fresh[0], &a->evt_fresh[1], (APP_EVT_FRESH - 1u) * sizeof(a->evt_fresh[0]));
            a->evt_fresh_n--;
        }
        a->evt_fresh[a->evt_fresh_n++] = seq;
    } else {
        say(a, "이벤트 기록 저장 실패");
        if (!on_lte) {
            /* 링에도 LTE 줄에도 못 넣음 → RAM 에 몇 개만 (12/17, 16c): 링을 못 쓰는 판의 한 시간 묶음이 보냄. 차면 오래된 것부터 버림 */
            if (a->ev_ram_n >= APP_EVRAM) {
                memmove(a->ev_ram[0], a->ev_ram[1], (APP_EVRAM - 1u) * REPORT_EVENT_LEN);
                a->ev_ram_n--;
                if (a->hb_ram_ev > 0u) {
                    a->hb_ram_ev--;             /* 대답을 기다리던 줄이 밀려 나감 */
                }
            }
            memcpy(a->ev_ram[a->ev_ram_n++], b, REPORT_EVENT_LEN);
        }
    }
    flash_on(a, false);
}

/* 계산 모듈에서 끝난 이벤트를 꺼내 이벤트 기록으로 */
static void evt_drain(app_t *a, uint32_t now)
{
    meter_ev_t m;
    while (meter_event_pop(&a->meter, &m)) {
        report_event_t e;
        e.kind = m.kind;
        e.start_s = evt_unix(a, now, m.start_clk);
        e.dur_s = (uint32_t)lround(m.dur_s);
        e.nm3 = m.nm3;
        e.m3 = m.m3;
        evt_put(a, &e);
    }
}

/* ── 배터리 없음 의심 (app.h APP_BATT_GONE_*, 12/2 유섭님) ── */

/* 종류 5(의심 중) · 6(돌아옴) 이벤트 기록 하나: 시작 = 의심이 선 때, 길이 = 그때부터 지금까지. 부피 칸은 뜻 없음(0xFFFFFFFF) */
static void gone_event(app_t *a, uint8_t kind)
{
    report_event_t e;
    e.kind = kind;
    e.start_s = a->gone_unix;
    e.dur_s = a->up_s - a->gone_up_s;
    e.nm3 = NAN;
    e.m3 = NAN;
    evt_put(a, &e);
}

/* 1분마다 (build_report 가 잰 셀을 판정에 넣은 뒤): 의심이 서면 기록 하나 · 이어지면 REPEAT_S 마다 하나 · 풀리면 '돌아옴' 하나 */
static void gone_work(app_t *a, uint32_t now)
{
    /* 의심이 선 뒤 REPEAT_S 가 몇 번 지났나 (+30 s: 1분마다 보므로 분 경계가 몇 초 이르거나 늦어도 같은 분에 냄) */
    const uint32_t due = a->gone_on ? (a->up_s - a->gone_up_s + 30u) / APP_BATT_GONE_REPEAT_S : 0u;
    if (a->gone.gone && !a->gone_on) {
        a->gone_on = true;
        a->gone_unix = now;
        a->gone_up_s = a->up_s;
        a->gone_reps = 1u;
        a->gone_sets++;
        say(a, "전원: 배터리 없음 의심 — 1분 사이 셀 전압이 크게 뜀 (J_BAT 확인)");
        gone_event(a, REPORT_EV_BATT_GONE);
    } else if (a->gone.gone && due >= a->gone_reps) {
        a->gone_reps = due + 1u;
        gone_event(a, REPORT_EV_BATT_GONE);         /* 아직 의심 중 — 서버가 마지막으로 본 때를 고침 */
    } else if (!a->gone.gone && a->gone_on) {
        a->gone_on = false;
        a->gone_clears++;
        say(a, "전원: 배터리 돌아옴 — 셀 전압이 다시 잔잔함");
        gone_event(a, REPORT_EV_BATT_BACK);
    }
}

/* ── 차압 센서 상태 (종류 8 · 9) · 명령 · 버튼이 만든 기록 (종류 10 · 11) — 12/17 유섭님 ── */

/* 1분마다 (meter_minute 뒤): 상태가 서면 기록 하나 · 이어지면 APP_SENS_REPEAT_S 마다 하나 · 풀리면 하나 (배터리 없음 의심과 같은 방식) */
static void sens_one(app_t *a, uint32_t now, unsigned i, bool on, uint8_t kind, uint8_t info)
{
    app_sens_ev_t *s = &a->sens_ev[i];
    const uint32_t due = s->on ? (a->up_s - s->up_s + 30u) / APP_SENS_REPEAT_S : 0u;
    uint8_t phase;
    if (on && !s->on) {
        s->on = true;
        s->unix = now;
        s->up_s = a->up_s;
        s->reps = 1u;
        phase = REPORT_SENS_ONSET;
        say(a, kind == REPORT_EV_SENS_MISMATCH ? "센서: 두 차압 센서(HSC · SDP810)가 3분 이어 어긋남 — 작은 쪽 유량으로 셈 (영점 · 관 확인)"
                                               : "센서: 차압 센서를 둘 다 못 씀(못 읽음 · 범위 밖)이 3분 이어짐 — 유량 0");
    } else if (on && due >= s->reps) {
        s->reps = due + 1u;
        phase = REPORT_SENS_ONGOING;
    } else if (!on && s->on) {
        s->on = false;
        phase = REPORT_SENS_END;
        say(a, kind == REPORT_EV_SENS_MISMATCH ? "센서: 두 차압 센서가 다시 맞음" : "센서: 차압 센서가 다시 읽힘");
    } else {
        return;
    }
    report_event_t e;
    report_ev_sens(&e, kind, s->unix, a->up_s - s->up_s, a->meter.last_dp_hsc, a->meter.last_dp_sdp, info, phase);
    evt_put(a, &e);
}

static void sens_work(app_t *a, uint32_t now)
{
    /* 쓰는 센서: 마지막 읽기에 쓴 것 — 단 상태가 이 분 끝에 막 바뀌었으면 다음 읽기부터 쓸 것으로 (평균 ↔ 작은 쪽) */
    uint8_t src = a->meter.src_last;
    if (a->meter.mm_on && src == METER_SRC_AVG) {
        src = METER_SRC_MIN;
    } else if (!a->meter.mm_on && src == METER_SRC_MIN) {
        src = METER_SRC_AVG;
    }
    sens_one(a, now, 0u, a->meter.mm_on, REPORT_EV_SENS_MISMATCH, src);
    sens_one(a, now, 1u, a->meter.bad_on, REPORT_EV_SENS_BAD, a->meter.bad_why);
}

/* 설정 명령 · 버튼 안에서 생긴 기록은 적어만 두고 다음 app_step 에서 링에 넣음 (조리 기록을 넣는 그 자리 — 플래시 · LTE 를 한 곳에서만 만짐) */
static void evq_push(app_t *a, const report_event_t *e)
{
    if (a->evq_n >= APP_EVQ) {
        a->evq_dropped++;                   /* 한 걸음 안에 명령이 6개 넘게 올 일은 없음 */
        return;
    }
    a->evq[a->evq_n++] = *e;
}

static void evq_flush(app_t *a)
{
    for (uint8_t i = 0; i < a->evq_n; i++) {
        evt_put(a, &a->evq[i]);
    }
    a->evq_n = 0u;
}

/* 링의 이벤트 기록 하나를 포트 9 로 보냄 */
static bool send_evt(app_t *a, uint32_t seq, uint32_t now)
{
    ring_rec_t rec;
    flash_on(a, true);
    const ring_err_t e = ring_read(a->ring, seq, &rec);
    flash_on(a, false);
    if (e != RING_OK || rec.port != APP_EVT_PORT) {
        return false;
    }
    const rak_err_t se = rak_send_start(a->rak, APP_EVT_PORT, rec.report, rec.len);
    if (se != RAK_OK) {
        if (no_answer(se)) {
            a->lora_misses++;
        }
        return false;
    }
    a->tx_live = true;
    a->tx_is_evt = true;
    a->tx_is_lte = false;
    a->tx_is_cnt = false;
    a->tx_is_cal = false;
    a->tx_is_ota = false;
    a->tx_is_live = false;
    a->tx_seq = seq;
    a->tx_start_s = now;
    return true;
}

/* 못 보낸 이벤트 기록 찾기: evt_scan 부터 앞으로 (오래된 것부터). 1 = 찾음 · 0 = 끝까지 봄 · −1 = 다음 걸음에 더 훑음 */
static int evt_find(app_t *a, uint32_t now, uint32_t *seq_out)
{
    const ring_t *r = a->ring;
    uint32_t lo = r->next_seq > APP_EVT_BACK ? r->next_seq - APP_EVT_BACK : 0u;
    if (lo < r->oldest_seq) {
        lo = r->oldest_seq;
    }
    if (a->evt_scan < lo) {
        a->evt_scan = lo;                   /* 7일 넘은 것 · 지워진 것은 안 봄 */
    }
    for (uint32_t n = 0; a->evt_scan < r->next_seq; n++) {
        if (n >= APP_EVT_SCAN) {
            return -1;
        }
        ring_rec_t rec;
        const ring_err_t e = ring_read(r, a->evt_scan, &rec);
        if (e == RING_E_FLASH) {
            return 0;                       /* 다음 차례에 같은 자리부터 */
        }
        report_event_t ev;
        if (e == RING_OK && rec.port == APP_EVT_PORT && !rec.sent && report_event_decode(rec.report, rec.len, &ev)) {
            const bool old = now >= APP_TIME_SANE_S && ev.start_s >= APP_TIME_SANE_S &&
                             (uint64_t)now > (uint64_t)ev.start_s + ev.dur_s + APP_EVT_AGE_S;
            if (!old) {
                *seq_out = a->evt_scan;     /* 보내지면 다음에 '보냄'을 보고 넘어감 */
                return 1;
            }
        }
        a->evt_scan++;
    }
    return 0;
}

/* LoRa 보낼 차례: 방금 만든 것 먼저, 없으면 못 보낸 것을 APP_EVT_GAP_S 에 하나. 송신을 해 봤으면 true */
static bool evt_work(app_t *a, uint32_t now)
{
    if (a->evt_fresh_n > 0u) {
        const uint32_t seq = a->evt_fresh[0];
        a->evt_fresh_n--;
        memmove(&a->evt_fresh[0], &a->evt_fresh[1], a->evt_fresh_n * sizeof(a->evt_fresh[0]));
        (void)send_evt(a, seq, now);        /* 실패해도 링에 남아 다시 보내기로 감 */
        return true;
    }
    if ((int32_t)(now - a->next_evt_s) < 0) {
        return false;
    }
    uint32_t seq;
    flash_on(a, true);
    const int f = evt_find(a, now, &seq);
    flash_on(a, false);
    if (f > 0) {
        a->next_evt_s = now + APP_EVT_GAP_S;
        if (send_evt(a, seq, now)) {
            a->evt_resends++;
        }
        return true;
    }
    if (f == 0) {
        a->next_evt_s = now + APP_EVT_GAP_S;   /* 다 훑음 — −1 이면 다음 걸음에 이어서 훑음 */
    }
    return false;
}

/* 시각 t 로 RTC 를 맞추고 기다림 기준을 같이 옮김 — LoRa(망 시각) · LTE(서버 대답 "T," 줄, 12/15) 둘 다 이걸 씀. 맞춘 것으로 치면 true */
static bool time_apply(app_t *a, uint32_t now, uint32_t t, const char *src, uint8_t via)
{
    const int32_t diff = (int32_t)(t - now);
    const bool step = diff > APP_TIME_STEP_S || diff < -APP_TIME_STEP_S;
    const bool unsynced = a->hw.time_valid == NULL || !a->hw.time_valid(a->hw.ctx);   /* 고치기 앞 시계 — 1분 보고 TIME_UNSYNCED 와 같은 판정 */
    if (step && !a->hw.set_time(a->hw.ctx, t)) {
        say(a, "시계 맞춤: RTC 쓰기 실패 — 다음 송신 뒤 다시");
        return false;                             /* 맞춘 것으로 안 침 — 전엔 '맞춤'으로 쳐 하루 뒤까지 안 맞춤 (12/3 검수 4번) */
    }
    if (step || unsynced) {
        /* 시계 맞춤 기록 (종류 12, 12/17): 서버가 (새 − 앞)만큼 그 앞 기록의 시각을 고치게. 2 s 안쪽이라 안 고친 맞춤은 안 냄 */
        report_event_t e;
        report_ev_clock(&e, now, t, unsynced, via);
        evq_push(a, &e);
        a->clock_events++;
    }
    if (step) {
        /* 시계가 뛴 만큼 기준도 옮겨서 큰 간격을 적산하지 않게.
         * RTC 초로 잰 기다림(송신 · 가입 소식 · 다시 보냄 · 다시 가입 · LED · 쉬기 직전 마지막 보고 기다림)도 같이 옮김 —
         * 안 옮기면 앞으로 뛸 땐 한꺼번에 끝나고(방금 시작한 송신이 '소식 없음'), 뒤로 뛸 땐 그만큼 멈춤 (11/18 검수) */
        const uint32_t d = (uint32_t)diff;
        a->last_s += d;
        if (diff >= 0 || diff <= -60) {
            a->last_minute = t / 60u;
        }                                   /* 뒤로 60 s 안쪽이면 분 번호를 안 내림 (12/17 검수): 분 경계 바로 뒤에 몇 초 뒤로 가면
                                             * 방금 기록한 분 경계가 또 와서 같은 시각의 1분 보고가 하나 더 나갔음 — app_step 이 그 분이 지날 때까지 기다림 */
        a->tx_start_s += d;
        a->join_start_s += d;
        a->next_resend_s += d;
        a->next_join_s += d;
        a->next_lora_try_s += d;
        a->next_led_s += d;
        a->next_evt_s += d;                 /* 이벤트 다시 보내기도 (12/1 검수 c 작은 것) */
        a->off_since += d;
        if (a->gone_on) {
            a->gone_unix += d;              /* 배터리 없음 의심 시작도 (길이는 up_s 로 재서 그대로, 12/2) */
        }
        for (unsigned k = 0; k < 2u; k++) {
            if (a->sens_ev[k].on) {
                a->sens_ev[k].unix += d;    /* 차압 센서 상태 시작도 (12/17) */
            }
        }
        a->cnt_last_s += d;
        a->next_cnt_try_s += d;
        if (a->live_next_s != 0u) {
            a->live_next_s += d;
        }
        if (a->live_s != 0u && now < APP_TIME_SANE_S && t >= APP_TIME_SANE_S) {
            /* 전원이 완전히 나가 RTC 가 2000년부터 돌던 중 — 그때 잡은 순번(늘 3456)은 다음에 또 그렇게 켜도 같아서 다시 잡음 (12/1 재검수 고칠 것 3) */
            a->live_seq = (uint16_t)(t / APP_LIVE_MIN_S);
        }
        char m[48];
        snprintf(m, sizeof(m), "시계 맞춤(%s): %ld 초", src, (long)diff);
        say(a, m);
    }
    a->time_synced = true;
    a->time_syncs++;
    a->next_timesync_s = t + APP_TIMESYNC_S;
    return true;
}

/* 망 시각으로 RTC 맞추기. 맞추면 true (그때 now 가 바뀜) */
static void time_sync(app_t *a, uint32_t now)
{
    if (a->hw.set_time == NULL || (a->time_synced && (int32_t)(now - a->next_timesync_s) < 0)) {
        return;
    }
    if (!a->timereq_on) {
        if (rak_time_request(a->rak, true) == RAK_OK) {
            a->timereq_on = true;           /* 다음 송신에 실려 나감 */
        }
        return;
    }
    uint32_t t;
    if (rak_get_time(a->rak, &t) != RAK_OK) {
        return;                             /* 아직 답이 안 옴 — 다음 송신 뒤 다시 */
    }
    if (!time_apply(a, now, t, "LoRa", REPORT_CLOCK_LORA)) {
        return;
    }
    if (rak_time_request(a->rak, false) == RAK_OK) {
        a->timereq_on = false;              /* 매 송신마다 물어 보지 않게 */
    }
}

/* 지금 횟수 (누적) */
static void counts_now(const app_t *a, report_counts_t *c)
{
    c->seq = (uint16_t)(a->counter.report_seq - 1u);   /* 마지막으로 만든 1분 보고 */
    c->cooking = a->meter.events.count;
    c->depletions = a->meter.depletions;
    c->vent_minutes = a->meter.vent_minutes;
    c->leaks = a->meter.leaks;
}

/* 횟수 보고를 보낼 때인가: 켠 뒤 처음 · 바뀜 · 하루 지남 — 그리고 10분 간격 */
static bool counts_due(const app_t *a, uint32_t now)
{
    if ((int32_t)(now - a->next_cnt_try_s) < 0) {
        return false;
    }
    if (a->reports == 0u && a->counter.report_seq == 0u) {
        return false;                       /* 새 계량기: 1분 보고를 하나 만든 뒤부터 (보고 번호 칸이 65535 로 나가지 않게) */
    }
    if (!a->cnt_sent_valid || (int32_t)(now - a->cnt_last_s) >= (int32_t)APP_CNT_DAY_S) {
        return true;
    }
    report_counts_t c;
    counts_now(a, &c);
    /* 방출 분은 방출 중 매분 늘어남 → 그것만으로는 안 보냄 (방출 여부는 1분 보고 비트로 앎). 다른 것과 같이 · 하루 한 번 실림 */
    return c.cooking != a->cnt_sent.cooking || c.depletions != a->cnt_sent.depletions || c.leaks != a->cnt_sent.leaks;
}

/* ── 다시 보낼 기록 고르기 (app.h APP_CFG_ACK) ── */
enum { RS_GONE, RS_DONE, RS_WAIT, RS_DUE, RS_ERR, RS_SKIP };   /* RS_SKIP = 1분 보고가 아닌 기록(이벤트 포트 9) — LoRa 다시 보내기는 evt_work 몫 */

/* 링 칸 하나: 없음 · 7일 넘음(GONE) / 끝남 — 받음 · 보냄(DONE) / 안 받았지만 LoRa 로는 아직 기다림(WAIT) / 보낼 것(DUE) */
static int rs_class(app_t *a, uint32_t seq, ring_rec_t *rec)
{
    const ring_err_t e = ring_read(a->ring, seq, rec);
    if (e == RING_E_FLASH) {
        return RS_ERR;
    }
    if (e != RING_OK) {
        return RS_GONE;
    }
    uint16_t s = 0;
    const bool rep = rec->port == RING_PORT_REPORT && report_peek_seq(rec->report, rec->len, &s);
    if (rep && a->hw.now_s != NULL) {
        const uint32_t now = a->hw.now_s(a->hw.ctx);
        const uint32_t t = (uint32_t)rec->report[3] << 24 | (uint32_t)rec->report[4] << 16 | (uint32_t)rec->report[5] << 8 | rec->report[6];
        if (now >= APP_TIME_SANE_S && t >= APP_TIME_SANE_S && now > t && now - t > APP_RESEND_AGE_S) {
            return RS_GONE;                 /* 기록 · 지금 시각을 다 믿을 때만 (안 맞춘 시계로 쓴 기록은 칸 수 한도로) */
        }
    }
    if (!rep) {
        return RS_SKIP;                     /* 이벤트 기록은 evt_work 가 따로 (오래된 것부터 1분에 하나 · 7일) — 여기서 같이 보내면 겹침 */
    }
    if (!rec->sent) {
        return RS_DUE;                      /* 한 번도 안 나감 — S 이하여도 한 번은 (서버 S 는 처음 본 순번부터라 그 앞은 모름, 12/1 검수 c-1) */
    }
    if (!a->rs_ackmode || seq_acked(a, s)) {
        return RS_DONE;
    }
    return a->ring->next_seq - seq > APP_ACK_WAIT_N ? RS_DUE : RS_WAIT;
}

/* 끝난 칸을 건너 *floor 를 앞으로. evt 면 안 보낸 이벤트 칸에서 멈춤 (LTE 묶음이 실을 것 — 12/1 검수 c-4) */
static void rs_advance(app_t *a, uint32_t *floor, bool evt)
{
    const ring_t *r = a->ring;
    uint32_t lo = r->next_seq > APP_RESEND_SLOTS ? r->next_seq - APP_RESEND_SLOTS : 0u;
    if (lo < r->oldest_seq) {
        lo = r->oldest_seq;
    }
    if (*floor < lo) {
        *floor = lo;
    }
    for (uint32_t i = 0; i < APP_RESEND_SCAN && *floor < r->next_seq; i++) {
        ring_rec_t rec;
        const int c = rs_class(a, *floor, &rec);
        if (c != RS_GONE && c != RS_DONE && !(c == RS_SKIP && (!evt || rec.sent))) {
            break;
        }
        (*floor)++;
    }
}

/* rs_floor 를 앞으로. '보냄' 표시는 안 붙임 — S 가 덮어도 안 나간 것일 수 있음 (12/1 검수 c-1) */
static void rs_walk(app_t *a)
{
    const bool am = ack_mode(a);
    if (am && !a->rs_ackmode) {
        a->rs_floor = 0u;                   /* 받음 있음으로 바뀜: 보냄 표시가 있어도 안 받은 것이 있을 수 있어 7일 앞부터 다시 셈 */
        a->rs_next = 0u;
        a->hb_floor = 0u;
        a->rs_pass_s = a->up_s;
    } else if (!am && a->rs_ackmode && ack_stuck(a)) {
        char m[128];
        snprintf(m, sizeof(m), "받음 알림: #%u 에서 6시간 안 움직임 → 송신 끝 = 보냄 (S 가 움직이면 다시)", (unsigned)a->ack_seq);
        say(a, m);
    }
    a->rs_ackmode = am;
    rs_advance(a, &a->rs_floor, false);
    if (a->rs_next < a->rs_floor) {
        a->rs_next = a->rs_floor;
    }
}

/* LoRa 로 다시 보낼 것 하나 (오래된 것부터).
 * 받음 없음: 늘 rs_floor(가장 오래된 못 보낸 것)부터 — 전과 같음.
 * 받음 있음: 송신은 끝났는데 안 받은 것을 거듭 보내지 않게 rs_floor 부터 한 바퀴씩, 한 바퀴 돈 뒤 1시간 쉼 */
static bool rs_pick(app_t *a, uint32_t *out)
{
    rs_walk(a);
    const uint32_t end = a->ring->next_seq;
    if (!a->rs_ackmode) {
        a->rs_next = a->rs_floor;
    } else if (a->rs_next >= end) {
        if (a->rs_ackmode && a->up_s - a->rs_pass_s < APP_ACK_PASS_S) {
            return false;
        }
        a->rs_next = a->rs_floor;
        a->rs_pass_s = a->up_s;
    }
    for (uint32_t i = 0; i < APP_RESEND_SCAN && a->rs_next < end; i++) {
        ring_rec_t rec;
        const int c = rs_class(a, a->rs_next, &rec);
        if (c == RS_ERR) {
            return false;
        }
        if (c == RS_DUE) {
            *out = a->rs_next++;
            return true;
        }
        a->rs_next++;
    }
    return false;
}

/* ── LTE 한 시간 묶음 (app.h APP_LTE_HOUR_S) ── */

void app_set_lte_hourly(app_t *a, bool on)
{
    a->lte_hourly = on;
    a->hb_next_s = a->up_s + hb_first_s(a);
    if (on) {
        say(a, "LTE: 한 시간마다 안 받은 기록을 LTE 로 묶어 보냄");
    }
}

static bool hourly_mode(const app_t *a)
{
    return a->lte_hourly && a->lte != NULL && a->lte_link_set && !a->lte_keep && a->live_s == 0u;
}

static void hourly_end(app_t *a, bool ok, const char *why)
{
    a->hb_on = false;
    a->hb_quiet = ok;
    if (ok) {
        a->hb_ok++;
    }
    char m[128];
    snprintf(m, sizeof(m), "LTE 묶음 끝: %s · 줄 %lu · %lu s", why, (unsigned long)a->hb_lines, (unsigned long)(a->up_s - a->hb_start_s));
    say(a, m);
}

/* 교정값 보고(포트 4)를 LTE 보고 연결에 한 줄로 실음 (12/17): LTE 전용 판은 LoRa 로 못 올려 서버가 지금 교정값을 몰랐음.
 * 켠 뒤 첫 연결 · 하루 한 번 · 명령 05 를 받을 때. 실었으면 true */
static bool cal_lte_put(app_t *a)
{
    if (a->lte == NULL || !lte_link_up(a->lte)) {
        return false;
    }
    if ((int32_t)(a->up_s - a->cal_lte_due_s) >= 0) {
        a->cal_lte_due_s = a->up_s + APP_CAL_DAY_S;
        a->cal_lte_pending = true;
    }
    if (!a->cal_lte_pending) {
        return false;
    }
    uint8_t b[APP_CAL_LEN];
    const size_t n = app_cal_encode(a, b);
    char line[16 + 3 + 2 * APP_CAL_LEN + 1];
    hex(a->settings.dev_eui, 8, line);
    line[16] = ',';
    line[17] = (char)('0' + APP_CAL_PORT);
    line[18] = ',';
    hex(b, n, line + 19);
    const size_t len = 19u + 2u * n;
    if (lte_link_room(a->lte) < len + 1u || !lte_link_put(a->lte, line, len)) {
        return false;                       /* 칸이 참 — 다음 묶음에 */
    }
    a->cal_lte_pending = false;
    a->cal_lte_sent++;
    return true;
}

/* 링 기록 하나를 줄로 실음. 칸에 APP_LTE_HOUR_ROOM 을 남기고 들어가면 true */
static bool hb_put(app_t *a, const ring_rec_t *rec)
{
    char line[16 + 5 + 2 * RING_PAYLOAD_MAX + 1];
    hex(a->settings.dev_eui, 8, line);
    const int n = 16 + snprintf(line + 16, 6, ",%u,", (unsigned)rec->port);
    hex(rec->report, rec->len, line + n);
    const size_t len = (size_t)n + 2u * rec->len;
    if (lte_link_room(a->lte) < len + 1u + APP_LTE_HOUR_ROOM) {
        return false;
    }
    return lte_link_put(a->lte, line, len);
}

/* rs_walk + 묶음용 바닥 (안 보낸 이벤트 칸은 안 넘음 — 12/1 검수 c-4) */
static void hb_walk(app_t *a)
{
    rs_walk(a);
    rs_advance(a, &a->hb_floor, true);
}

/* 다음 묶음을 채움: 첫 묶음은 한 줄(대답의 A 줄로 건너뛰려고), 그 뒤는 칸이 차도록. 실은 줄 수 */
static uint16_t hb_fill(app_t *a)
{
    if (a->hb_mode != a->rs_ackmode) {
        a->hb_mode = a->rs_ackmode;
        a->hb_cur = 0u;                     /* 첫 대답으로 받음 있음이 됨 → 안 받은 것부터 다시 */
    }
    if (a->hb_cur < a->hb_floor) {
        a->hb_cur = a->hb_floor;
    }
    uint16_t n = 0;
    for (uint32_t i = 0; i < APP_RESEND_SCAN && a->hb_cur < a->ring->next_seq; i++) {
        ring_rec_t rec;
        const int c = rs_class(a, a->hb_cur, &rec);
        if (c == RS_ERR) {
            break;
        }
        if (c == RS_WAIT || c == RS_DUE || (c == RS_SKIP && !rec.sent)) {   /* LTE 묶음엔 안 보낸 이벤트 기록도 실음 */
            if (!hb_put(a, &rec)) {
                break;                      /* 칸이 참 — 이 묶음 대답 뒤에 */
            }
            if (n == 0u) {
                a->hb_rf = a->hb_cur;
            }
            a->hb_rl = a->hb_cur;
            n++;
            if (a->hb_lines == 0u) {
                a->hb_cur++;
                break;                      /* 첫 묶음은 한 줄 */
            }
        }
        a->hb_cur++;
    }
    if (n == 0u && a->hb_lines == 0u && a->hb_cur >= a->ring->next_seq) {
        /* 보낼 게 없음(받음 없음 · 다 보냄): 서버가 어디까지 받았는지 알려 주게 가장 새 1분 보고 하나 */
        for (uint32_t i = 1; i <= 16u && i <= a->ring->next_seq; i++) {
            ring_rec_t rec;
            const uint32_t q = a->ring->next_seq - i;
            if (ring_read(a->ring, q, &rec) == RING_OK && rec.port == RING_PORT_REPORT) {
                if (hb_put(a, &rec)) {
                    a->hb_rf = a->hb_rl = q;
                    n = 1u;
                }
                break;
            }
        }
    }
    return n;
}

/* 링 없이 여는 묶음 (12/17, 16c): 마지막 1분 보고 한 줄 + RAM 에 둔 이벤트 기록 + 교정값 보고(차례면)를 한 번 싣고, 대답을 받으면 닫음.
 * 대답 본문의 T · C · F 줄(시계 · 명령 · 원격 갱신)은 평소처럼 받음. 불릴 때는 연결이 열려 있고 칸이 다 빈 때 */
static void hb_ram_work(app_t *a, uint32_t now)
{
    if (!a->hb_ram_put) {
        ring_rec_t rec;
        memset(&rec, 0, sizeof(rec));
        uint16_t n = 0;
        if (a->last_rep_ok) {
            rec.port = RING_PORT_REPORT;
            rec.len = REPORT_LEN;
            memcpy(rec.report, a->last_rep, REPORT_LEN);
            n += hb_put(a, &rec) ? 1u : 0u;
        }
        uint8_t ev = 0;
        for (; ev < a->ev_ram_n; ev++) {
            rec.port = APP_EVT_PORT;
            rec.len = REPORT_EVENT_LEN;
            memcpy(rec.report, a->ev_ram[ev], REPORT_EVENT_LEN);
            if (!hb_put(a, &rec)) {
                break;
            }
            n++;
        }
        const bool cal_put = cal_lte_put(a);
        a->hb_ram_put = true;
        a->hb_ram_ev = ev;
        a->hb_lines += n;
        a->hb_sent += n;
        a->hb_err0 = a->lte->link_http_err;
        a->hb_drop0 = a->lte->link_dropped;
        a->hb_rn = 0u;
        if (n == 0u && !cal_put) {
            hourly_end(a, true, "보낼 것 없음");
        }
        return;
    }
    if (a->hb_rn == 0u) {
        /* 칸이 다시 빔 = 대답을 받음: 다 200 이면 실었던 RAM 이벤트 기록을 지움 (아니면 다음 묶음에 다시) */
        if (a->lte->link_http_err == a->hb_err0 && a->lte->link_dropped == a->hb_drop0 && a->hb_ram_ev > 0u) {
            const uint8_t k = a->hb_ram_ev > a->ev_ram_n ? a->ev_ram_n : a->hb_ram_ev;
            memmove(a->ev_ram[0], a->ev_ram[k], (size_t)(a->ev_ram_n - k) * REPORT_EVENT_LEN);
            a->ev_ram_n = (uint8_t)(a->ev_ram_n - k);
        }
        a->hb_ram_ev = 0u;
        a->hb_rn = 1u;                      /* 대답 받음 표시 — 아래 틈만 기다림 */
        a->hb_end_s = now;
        return;
    }
    if (now - a->hb_end_s >= APP_LTE_HOUR_LINGER_S) {
        hourly_end(a, true, "링 없이 RAM 보고를 보냄");
    }
}

static void hourly_work(app_t *a)
{
    const uint32_t now = a->up_s;
    if (!a->hb_on) {
        if (!hourly_mode(a) || (int32_t)(now - a->hb_next_s) < 0) {
            return;
        }
        a->hb_next_s = now + APP_LTE_HOUR_S;
        const uint16_t mv = a->hw.batt_mv != NULL ? a->hw.batt_mv(a->hw.ctx) : 0u;
        if ((int32_t)(now - a->lte_mode_next_s) < 0) {
            a->hb_skips++;
            say(a, "LTE 묶음: LTE 만 설정 실패 뒤 기다리는 중 — 이번 시간 건너뜀");
            return;
        }
        if (a->batt_off || mv < app_lte_min_mv(a)) {
            a->hb_skips++;
            say(a, a->batt_off ? "LTE 묶음: 쉬는 중 — 이번 시간 건너뜀" : "LTE 묶음: 셀이 LTE 최소 문턱 아래 — 이번 시간 건너뜀");
            return;
        }
        if (lte_busy(a->lte) && !a->lte->link_on) {
            a->hb_next_s = now + 60u;       /* LTE 시험 중 — 1분 뒤 다시 */
            return;
        }
        /* 링(외부 플래시)을 못 씀 (12/17, 16c): 전엔 '보낼 것 없음'으로 영영 안 켰음 → RAM 의 마지막 1분 보고로 연결은 엶.
         * LoRa 로 가입돼 있는 판은 전과 같이 안 켬 — 1분 보고가 RAM 에서 LoRa 로 나가고 명령도 LoRa 로 받음 (LTE 전용 판 · LoRa 가 안 되는 판만) */
        const bool ram = a->ring->dead && !(a->rak != NULL && a->lora_ready && a->rak->joined);
        if (ram) {
            if (!a->last_rep_ok && a->ev_ram_n == 0u) {
                say(a, "LTE 묶음: 링을 못 쓰고 아직 만든 1분 보고도 없음 — 안 켬");
                return;
            }
        } else {
            flash_on(a, true);
            hb_walk(a);
            flash_on(a, false);
            if (a->ring->next_seq == 0u || (a->rs_ackmode && a->hb_floor >= a->ring->next_seq)) {
                say(a, "LTE 묶음: 보낼 것 없음 (다 받음) — 안 켬");
                return;
            }
        }
        /* UDP 길이면 켜기 전에 순번을 예약해 봄 (12/7 검수 2차 A3): 저장이 안 돼 쓸 순번이 없으면 LTE 를 8분 켜도 못 보냄 → 이번 시간 건너뜀.
         * 기록은 링에 남아 다음 시간에 보냄. HTTPS 길은 그대로 */
        if (a->udp_ctr_on && a->lte->udp && udp_ctr_low(a)) {
            (void)udp_ctr_reserve(a);
        }
        if (udp_ctr_stuck(a)) {
            a->hb_skips++;
            say(a, "LTE 묶음: UDP 순번을 저장 못 해 보낼 수 없음 — 이번 시간 건너뜀");
            return;
        }
        a->hb_on = true;
        a->hb_started = false;
        a->hb_quiet = false;
        a->hb_mode = a->rs_ackmode;
        a->hb_start_s = now;
        a->hb_end_s = 0u;
        a->hb_cur = 0u;
        a->hb_lines = 0u;
        a->hb_rn = 0u;
        a->hb_ram = ram;
        a->hb_ram_put = false;
        a->hb_ram_ev = 0u;
        if (ram) {
            a->hb_ram_sessions++;
        }
        a->hb_sessions++;
        a->lte_link_next_s = now;           /* lte_work 가 이번 걸음에 켬 (OTA 로 이미 열려 있으면 그대로 씀) */
        say(a, ram ? "LTE 묶음: 켬 (링 없이 — RAM 의 마지막 1분 보고)" : "LTE 묶음: 켬");
        return;
    }
    if (a->batt_off || !hourly_mode(a)) {
        hourly_end(a, false, a->batt_off ? "쉬러 감" : "빠른 보고 · LTE_MINUTE 로 바뀜");
        return;
    }
    if (udp_ctr_stuck(a)) {
        hourly_end(a, false, "UDP 순번 저장 실패 — 못 보냄");   /* 묶음 중에 순번을 다 쓰고 저장이 안 됨 → LTE 를 켜 둬도 헛일 */
        return;
    }
    if (lte_busy(a->lte) && a->lte->link_on) {
        a->hb_started = true;
    }
    if (a->hb_started && !lte_busy(a->lte)) {
        hourly_end(a, false, "LTE 가 먼저 끝남");
        return;
    }
    if (now - a->hb_start_s >= APP_LTE_HOUR_MAX_S) {
        hourly_end(a, false, "시간 넘김");
        return;
    }
    if (!lte_link_up(a->lte) || lte_link_room(a->lte) != lte_link_cap(a->lte)) {
        return;                             /* 열리길 · 앞 묶음 대답을 기다림 (칸이 다 비어야 그 묶음이 다 200 인지 앎) */
    }
    if (a->hb_ram) {
        hb_ram_work(a, now);
        return;
    }
    flash_on(a, true);
    if (a->hb_rn != 0u) {
        /* 앞 묶음 대답을 다 받음: 다 200 · 버린 줄 없으면 그 기록에 '보냄' 표시 (받음 없음 동작에서 다시 안 보내게) */
        if (a->lte->link_http_err == a->hb_err0 && a->lte->link_dropped == a->hb_drop0) {
            for (uint32_t q = a->hb_rf; q <= a->hb_rl; q++) {
                (void)ring_mark_sent(a->ring, q);
            }
        }
        a->hb_rn = 0u;
        a->hb_end_s = now;
    }
    hb_walk(a);
    const uint16_t n = hb_fill(a);
    const bool cal_put = cal_lte_put(a);    /* 교정값 보고도 같은 묶음에 (12/17) */
    flash_on(a, false);
    if (n != 0u) {
        a->hb_rn = n;
        a->hb_lines += n;
        a->hb_sent += n;
        a->hb_err0 = a->lte->link_http_err;
        a->hb_drop0 = a->lte->link_dropped;
        return;
    }
    if (cal_put) {
        a->hb_end_s = now;                  /* 교정값 줄만 실음 — 대답을 받고(칸이 빔) 끝냄 */
        return;
    }
    if (a->hb_cur >= a->ring->next_seq && (a->hb_lines == 0u || now - a->hb_end_s >= APP_LTE_HOUR_LINGER_S)) {
        hourly_end(a, true, a->hb_lines == 0u ? "보낼 것 없음" : "다 보냄");
    }
}

static void lora_work(app_t *a, uint32_t now)
{
    if (a->rak == NULL) {
        return;
    }
    if (!a->lora_ready) {
        /* 켤 때 · 리셋 뒤 설정이 안 됐으면 10분마다 다시 (키가 없으면 기록만 쌓음). 쉬는 중엔 안 함 — 시작하면 바로 가입(송신) */
        if (a->lora_started && a->settings.keys_set && !a->batt_off && (int32_t)(now - a->next_lora_try_s) >= 0) {
            if (a->lora_need_reset) {
                a->lora_restarts++;
                (void)rak_hw_reset(a->rak);
            }
            (void)app_lora_start(a);
        }
        return;
    }
    rak_poll(a->rak);
    if (a->rak->rx_new) {
        a->rak->rx_new = false;
        a->dl_seen_s = a->up_s;             /* 내려받음 = 망이 답함 */
        a->cmd_via = 1u;
        (void)app_downlink(a, a->rak->rx.port, a->rak->rx.data, a->rak->rx.len);
        a->cmd_via = 0u;
    }
    if (a->rak->joined != a->joined_seen) {
        a->joined_seen = a->rak->joined;
        if (a->joined_seen) {
            a->lora_misses = 0;             /* 가입 소식이 왔으니 모듈은 살아 있음 */
            a->dl_seen_s = a->up_s;         /* 가입 = 망이 답함 */
            a->next_lc_s = a->up_s + APP_LINKCHECK_S;
        }
    }
    if (a->rak->lc_new) {
        a->rak->lc_new = false;
        if (a->rak->lc_ok) {
            a->dl_seen_s = a->up_s;
        } else {
            a->lc_fails++;
        }
    }
    /* 망 서버에서 세션이 사라지면(기기 다시 등록 · DB 복구 · 게이트웨이 이전) 모듈은 계속 TX_DONE 을 줘서 모름 →
     * 48시간 동안 망이 한 번도 답 안 하면 다시 가입 (12/3 검수 3번). 6시간마다 링크 확인을 실어 살아 있는 세션은 답을 받음 */
    if (a->rak->joined && !a->rak->joining && !a->rak->tx_pending && !a->tx_live && !a->batt_off) {
        if (a->up_s - a->dl_seen_s >= APP_REJOIN_SILENT_S) {
            say(a, "LoRa: 48시간 망 답 없음 → 다시 가입");
            a->rak->joined = false;
            a->joined_seen = false;
            a->dl_seen_s = a->up_s;
            a->next_join_s = now;
            a->rejoins++;
        } else if ((int32_t)(a->up_s - a->next_lc_s) >= 0) {
            a->next_lc_s = a->up_s + (rak_link_check(a->rak) == RAK_OK ? APP_LINKCHECK_S : APP_JOIN_RETRY_S);
        }
    }

    /* 기다리던 소식이 안 옴 → 놓친 것으로 보고 풂 (모듈이 줄 하나를 빠뜨리거나 멈춤) */
    if (a->tx_live && a->rak->tx_pending && (int32_t)(now - a->tx_start_s) >= (int32_t)APP_TX_TIMEOUT_S) {
        rak_give_up(a->rak);                /* 아래에서 실패로 세고 링에 "안 보냄"으로 남음 */
        a->tx_timeouts++;
        a->lora_misses++;
        say(a, "LoRa: 송신 끝 소식 없음");
    }
    if (a->rak->joining && (int32_t)(now - a->join_start_s) >= (int32_t)APP_JOIN_TIMEOUT_S) {
        rak_give_up(a->rak);                /* 10분 간격 다시 가입으로 넘어감 */
        a->lora_misses++;
        say(a, "LoRa: 가입 결과 소식 없음");
    }
    if (a->lora_misses >= APP_LORA_MISS_MAX) {
        say(a, "LoRa: 연달아 무응답 → 모듈 리셋");
        a->lora_ready = false;
        a->lora_need_reset = true;
        a->timereq_on = false;              /* 리셋 뒤 시각 요청도 다시 */
        a->next_lora_try_s = now;
        a->lora_misses = 0;
        return;
    }

    /* 보내던 것이 끝났나 */
    if (a->tx_live && !a->rak->tx_pending) {
        a->tx_live = false;
        const bool was_lte = a->tx_is_lte;
        const bool was_cnt = a->tx_is_cnt;
        const bool was_cal = a->tx_is_cal;
        const bool was_ota = a->tx_is_ota;
        const bool was_live = a->tx_is_live;
        const bool was_evt = a->tx_is_evt;
        a->tx_is_evt = false;
        a->tx_is_lte = false;
        a->tx_is_cnt = false;
        a->tx_is_cal = false;
        a->tx_is_ota = false;
        a->tx_is_live = false;
        if (was_ota) {
            ota_lora_end(a, a->rak->last_tx == RAK_EV_TX_DONE || a->rak->last_tx == RAK_EV_CONFIRMED_OK);   /* 12/1 검수 c-7 */
        }
        if (a->rak->last_tx == RAK_EV_TX_DONE || a->rak->last_tx == RAK_EV_CONFIRMED_OK) {
            if (was_cnt) {
                a->cnt_sent = a->cnt_sending;
                a->cnt_sent_valid = true;
                a->cnt_last_s = now;
                a->cnt_reports++;
            }
            if (was_live) {
                a->live_sent++;
            }
            if (was_evt) {
                /* 이벤트 기록은 받음 알림(ack) 대상 아님 — 송신 끝이면 보냄 (12/1) */
                flash_on(a, true);
                ring_mark_sent(a->ring, a->tx_seq);
                flash_on(a, false);
                a->evt_sent++;
            }
            if (!was_lte && !was_cnt && !was_cal && !was_live && !was_ota) {
                flash_on(a, true);
                ring_mark_sent(a->ring, a->tx_seq);
                flash_on(a, false);
            }
            a->sent++;
            a->lora_misses = 0;
            a->tx_failed = false;
            time_sync(a, now);
            now = a->hw.now_s(a->hw.ctx);   /* 시계를 맞췄으면 아래 송신 시각이 낡지 않게 */
        } else if (!was_live) {
            a->send_fail++;          /* 링에 "안 보냄"으로 남아 나중에 다시 보냄 */
            a->tx_failed = true;
        }                            /* 빠른 보고가 실패하면 그냥 버림 (다음 것이 곧 감) */
    }

    if (!a->rak->joined) {
        if (!a->rak->joining && !a->batt_off && (int32_t)(now - a->next_join_s) >= 0) {
            (void)join(a, now);
        }
        return;
    }
    if (!a->timereq_on && !a->time_synced && a->hw.set_time != NULL) {
        time_sync(a, now);                  /* 가입 직후 첫 송신부터 시각을 물음 */
        now = a->hw.now_s(a->hw.ctx);
    }
    if (a->tx_live || a->rak->tx_pending) {
        return;
    }
    /* 쉬는 중엔 쉬기 직전 마지막 보고만, 쉰 뒤 APP_OFF_TX_GRACE_S 안에서 (쉬는 동안 만든 기록은 fresh 로 안 둠 — app_step) */
    const bool fresh_ok = !a->batt_off || (int32_t)(now - a->off_since) < (int32_t)APP_OFF_TX_GRACE_S;
    if (a->fresh_pending && fresh_ok) {
        a->fresh_pending = false;           /* 실패해도 링에 남아 다시 보내기로 감 */
        send_seq(a, a->fresh_seq, false);
        a->next_resend_s = now + APP_RESEND_GAP_S;
        return;
    }
    if (a->fresh_ram_pending && fresh_ok) {
        a->fresh_ram_pending = false;       /* 링에 없어 한 번뿐 (12/1 검수 c-3) */
        (void)send_ram(a);
        a->next_resend_s = now + APP_RESEND_GAP_S;
        return;
    }
    if (a->batt_off) {
        return;                             /* 쉬는 중엔 마지막 보고만 — 밀린 기록 · 다른 보고는 셀이 오른 뒤 (11/18 검수 · 12/1 유섭님) */
    }
    if (evt_work(a, now)) {
        return;                             /* 이벤트 기록: 1분 보고 바로 뒤 · 교정값 · 횟수 보고 앞 (12/1) */
    }
    if ((int32_t)(a->up_s - a->cal_due_s) >= 0) {
        /* 교정값 보고: 켜고 가입한 뒤 한 번 + 하루에 한 번 (12/1 유섭님) — 바꿀 땐 명령 05 로 바로 바꾸고 바로 올림 */
        a->cal_due_s = a->up_s + APP_CAL_DAY_S;
        a->cal_report_pending = true;
    }
    if (a->lte_report_pending) {
        uint8_t b[LTE_RESULT_LEN];
        const size_t n = lte_result_encode(&a->lte_last, b);
        const rak_err_t se = rak_send_start(a->rak, APP_LTE_PORT, b, n);
        if (se == RAK_OK) {
            a->lte_report_pending = false;
            a->tx_live = true;
            a->tx_is_lte = true;
            a->tx_is_cnt = false;
            a->tx_is_cal = false;
            a->tx_is_ota = false;
            a->tx_is_live = false;
            a->tx_start_s = now;
        } else if (no_answer(se)) {
            a->lora_misses++;
        }
        return;
    }
    if (a->ota_lora_pending) {
        const rak_err_t se = rak_send_start(a->rak, APP_OTA_PORT, a->ota_st, APP_OTA_STATUS_LEN);
        if (se == RAK_OK) {
            a->ota_lora_pending = false;    /* 송신 끝을 못 받으면 ota_lora_end 가 다시 세움 (12/1 검수 c-7) */
            a->ota_lora_tries++;
            a->ota_lora_gen = a->ota_st_gen;
            a->tx_live = true;
            a->tx_is_ota = true;
            a->tx_is_lte = false;
            a->tx_is_cnt = false;
            a->tx_is_cal = false;
            a->tx_is_live = false;
            a->tx_start_s = now;
        } else if (no_answer(se)) {
            a->lora_misses++;
        }
        return;
    }
    if (a->cal_report_pending && (int32_t)(a->up_s - a->cal_next_s) >= 0) {
        uint8_t b[APP_CAL_LEN];
        size_t n = app_cal_encode(a, b);
        if (a->cal_short) {
            /* 형식 1 (34 B, 12/17 앞 꼴): 01 · 넣은 칸 표시 1 B · 칸 01–08 = 형식 2 의 3–34 번 바이트 그대로 */
            b[0] = 0x01u;
            b[1] = b[2];
            memmove(&b[2], &b[3], APP_CAL_LEN_V1 - 2u);
            n = APP_CAL_LEN_V1;
        }
        const rak_err_t se = rak_send_start(a->rak, APP_CAL_PORT, b, n);
        if (se == RAK_OK) {
            a->cal_report_pending = false;
            a->cal_short = false;
            a->tx_live = true;
            a->tx_is_cal = true;
            a->tx_is_lte = false;
            a->tx_is_cnt = false;
            a->tx_is_live = false;
            a->tx_start_s = now;
        } else {
            if (no_answer(se)) {
                a->lora_misses++;
            }
            if (se != RAK_E_BUSY) {
                /* 모듈이 안 받음 (12/17 검수): 전엔 걸음마다 다시 해 보고 돌아가 횟수 보고 · 다시 보내기가 굶었음 → 1분 뒤 다시.
                 * 길이 거절(AT_PARAM_ERROR — 낮은 전송 속도에선 51 B 가 안 들어감)이면 새 칸(09–0E)을 안 넣은 판은 형식 1 로 한 번,
                 * 그것도 안 되거나 새 칸이 있으면 이번은 건너뜀(다음 하루 한 번 때 다시) */
                a->cal_next_s = a->up_s + APP_CAL_RETRY_S;
                if (se == RAK_E_PARAM) {
                    if (!a->cal_short && (a->cal.has & 0x3F00u) == 0u) {
                        a->cal_short = true;
                    } else {
                        a->cal_short = false;
                        a->cal_report_pending = false;
                    }
                }
            }
        }
        return;
    }
    if (counts_due(a, now)) {
        a->next_cnt_try_s = now + APP_CNT_GAP_S;   /* 실패해도 10분 뒤에 다시 */
        counts_now(a, &a->cnt_sending);
        uint8_t b[REPORT_COUNTS_LEN];
        const size_t n = report_counts_encode(&a->cnt_sending, b);
        const rak_err_t se = rak_send_start(a->rak, APP_CNT_PORT, b, n);
        if (se == RAK_OK) {
            a->tx_live = true;
            a->tx_is_cnt = true;
            a->tx_is_lte = false;
            a->tx_is_cal = false;
            a->tx_is_ota = false;
            a->tx_is_live = false;
            a->tx_start_s = now;
        } else if (no_answer(se)) {
            a->lora_misses++;
        }
        return;
    }
    if (!a->hb_on && (int32_t)(now - a->next_resend_s) >= 0) {
        /* 밀린 기록 다시 보내기 (12/1: 7일 · 받음 알림 기준 — app.h APP_CFG_ACK). LTE 한 시간 묶음 중엔 그쪽이 보냄 */
        a->next_resend_s = now + APP_RESEND_GAP_S;
        if (a->up_s - a->rs_hour_s >= 3600u) {
            a->rs_hour_s = a->up_s;
            a->rs_hour_n = 0u;
        }
        uint32_t seq;
        flash_on(a, true);
        const bool got = a->rs_hour_n < APP_RESEND_HOUR_MAX && rs_pick(a, &seq);   /* 1분 보고만 (이벤트 기록은 rs_class 가 RS_SKIP — evt_work 몫) */
        flash_on(a, false);
        if (got) {
            if (send_seq(a, seq, true)) {
                a->resends++;
                a->rs_hour_n++;
            } else {
                a->rs_next = seq;           /* 모듈이 못 받음 — 다음 차례에 같은 것부터 */
            }
        }
    }
    if (!a->tx_live && !a->rak->tx_pending) {
        (void)live_work(a, now, true);
    }
}

/* 셀이 낮음 → 보내기만 멈춤 (12/1 유섭님: 재기 · 적산 · 1분 기록은 평소대로 계속).
 * 가입 · 송신 · LTE 를 안 하고, 쉬기 직전 마지막 보고만 APP_OFF_TX_GRACE_S 안에 보냄.
 * 셀이 ON 이상으로 오르면(build_report 가 매분 봄) 밀린 기록은 다시 보내기로 나감 */
static void batt_off_enter(app_t *a, uint32_t now)
{
    a->batt_off_pending = false;
    a->batt_off = true;
    a->batt_offs++;
    a->off_since = now;
    a->lte_want = false;
    if (a->lte != NULL) {
        a->ls_rest = a->ls_live && lte_busy(a->lte);    /* 이 연결은 쉬러 가며 끊는 것 — ls_end 가 실패로 안 셈 (12/17 검수) */
        lte_stop(a->lte);                   /* 켜져 있으면 먼저 끔 (펌웨어 주의 2절) — 쉬는 동안에도 끝까지 진행 */
    }
    say(a, "전원: 셀 낮음 → 보내기 멈춤 (재기 · 기록은 계속)");
}

/* 10 s 마다 상태를 LED 로 한 번 보임 */
static void led_tick(app_t *a, uint32_t now)
{
    if ((int32_t)(now - a->next_led_s) < 0) {
        return;
    }
    a->next_led_s = now + APP_LED_PERIOD_S;
#ifdef LTE_ONLY
    const bool lora_bad = a->lte_mode_fails > 0u;   /* 시험 빌드: LoRa 를 안 씀 (12/2) — LTE 만 설정 실패는 보임 (12/3 검수 b-2) */
#else
    const bool lora_bad = !a->settings.keys_set || a->rak == NULL || !a->lora_ready || !a->rak->joined || a->tx_failed ||
                          a->lte_mode_fails > 0u;    /* LTE 만 설정을 못 맞춰 LTE 를 쉬는 중 (12/3) */
#endif
    a->led_state = a->board_bad                    ? APP_LED_BOARD
                   : a->store_failed               ? APP_LED_STORE
                   : (!a->read_ok || a->dp_degraded || a->meter.mm_on || a->meter.bad_on || (a->baro_held && !a->no_baro)) ? APP_LED_SENSOR
                   : lora_bad                      ? APP_LED_LORA
                                                   : APP_LED_OK;
    if (a->hw.led != NULL) {
        if (a->led_state == APP_LED_OK) {
            a->hw.led(a->hw.ctx, false, 1u);
        } else {
            a->hw.led(a->hw.ctx, true, a->led_state);
        }
    }
}

/* DS18B20 이 빠지거나(150 s 넘게 값 없음 → 가스 온도가 BMP280 으로) 다시 잡히면 로그 한 줄 (설계서 PCB3_3 5번).
 * 켤 때는 main 이 있음 · 없음을 찍으므로, 켠 뒤 처음 정해지는 상태는 조용히 받아 둠.
 * 첫 값은 변환(750 ms) 뒤 다음 읽기에서 나오므로 APP_PROBE_GRACE_S 까지는 "없음"으로 안 봄.
 * PCB3_2(자리 없음)는 늘 없음 → 로그 안 나옴. */
static void probe_watch(app_t *a, bool ok)
{
    if (ok) {
        if (a->probe_state == 2u) {
            say(a, "DS18B20: 다시 잡힘 — 가스 온도를 프로브 값으로 (보고 26번 다시 채움)");
        }
        a->probe_state = 1u;
    } else if (a->probe_state == 1u) {
        a->probe_state = 2u;
        say(a, "DS18B20: 값 끊김 — 가스 온도를 BMP280(함체 안 온도)으로, 보고 26번 0x8000 · J_TMP 선 확인");
    } else if (a->probe_state == 0u && a->up_s >= APP_PROBE_GRACE_S) {
        a->probe_state = 2u;
    }
}

uint32_t app_step(app_t *a)
{
    if (a->lte_time_pending) {
        /* 서버 대답으로 받은 시각 (on_lte_line) — 받은 뒤 흐른 초를 더해 맞춤. 맞추면 last_s 등도 같이 옮겨져 아래 dt 가 안 뜀 */
        a->lte_time_pending = false;
        if (a->hw.set_time != NULL && a->started) {
            (void)time_apply(a, a->hw.now_s(a->hw.ctx), a->lte_time_t + (a->up_s - a->lte_time_up), "LTE", REPORT_CLOCK_LTE);
        }
    }
    const uint32_t now = a->hw.now_s(a->hw.ctx);
    if (!a->started) {
        a->started = true;
        a->last_s = now;
        a->last_minute = now / 60u;     /* 첫 분은 반쪽이라 다음 분 경계부터 보고 */
    }
    uint32_t dt = now - a->last_s;
    a->last_s = now;
    if ((int32_t)dt < 0) {
        dt = 0;                             /* 시계가 뒤로 감 */
    } else if (dt > APP_MAX_DT_S) {
        dt = APP_MAX_DT_S;
    }
    a->up_s += dt;
    if (a->boot_set && (int32_t)(a->up_s - a->boot_evt_next_s) >= 0) {
        /* 켜짐 기록 (종류 13, 12/17): 켠 뒤 첫 걸음에 하나 · 그 뒤 하루마다 '주기' 하나 — 아래 evq_flush 가 링 · LTE 줄에 넣음 */
        const uint8_t fl = (uint8_t)((a->boot_mark ? REPORT_BOOT_F_MARK : 0u) | (a->boot_mark_counted ? REPORT_BOOT_F_COUNTED : 0u) |
                                     (a->ring->dead ? REPORT_BOOT_F_RING_DEAD : 0u) | (a->ota_trial ? REPORT_BOOT_F_TRIAL : 0u));
        report_event_t e;
        report_ev_boot(&e, now, a->boot_events == 0u ? a->boot.cause : REPORT_BOOT_PERIODIC, a->boot.cause, a->boot.code, a->boot.streak, fl,
                       a->boot_mark_run, a->boot.pc, a->fw_ver);
        evq_push(a, &e);
        a->boot_events++;
        a->boot_evt_next_s = a->up_s + APP_BOOT_EVT_DAY_S;
    }

    meter_sample_t s;
    memset(&s, 0, sizeof(s));
    const bool got = a->hw.read(a->hw.ctx, &s);
    s.refill = false;
    if (!isfinite(s.dp_raw_pa)) {
        s.dp_bad = true;                    /* 유한하지 않은 값은 못 읽은 것으로 (12/17 검수) — 영점 기록 · 분 평균 · 적산에 안 들어가게 */
    }
    if (!isfinite(s.dp2_pa)) {
        s.dp2_ok = false;
    }
    if (got) {
        /* 12/17 부터 늘 1 s 마다 읽음 (보드는 초 경계에 맞춰 깸 → 보통 dt = 1). 아래 dt > 1 은 깨는 것이 밀렸을 때
         * (플래시 지우기 · LoRa/LTE 명령이 1 s 를 넘김 · 시계 맞춤) 빈 초를 채우는 규칙 — 전(평소 10 s 간격)과 같은 규칙 그대로 */
        if (dt > 1u && a->prev_ok && !meter_is_flowing(&a->meter)) {
            /* 지난 값이 흐름 없음이면 빈 dt − 1 s 는 지난 값, 마지막 1 s 만 이번 값으로 — 이번 값으로 다 채우면 조리 시작 때 더 셈.
             * 12/1 유섭님: 보수적으로 — 탄소배출권 검증에서 많이 세지 않게 (흐름은 그것을 본 읽기부터 셈 — 늘 덜 세고 더 세지 않음) */
            a->prev.refill = true;          /* 다시 넣는 값 — 흐름 시작 '2번 이어' 셈에 안 넣음 */
            meter_step(&a->meter, &a->prev, (double)(dt - 1u));
            meter_step(&a->meter, &s, 1.0);
        } else if (dt > 1u && !meter_is_flowing(&a->meter)) {
            /* 지난 읽기가 실패했고 그 전 값이 흐름 없음: 이번 값으로 간격 전체를 채우면 위 규칙이 깨짐 →
             * 이번 값 1 s 만. 모르는 dt − 1 s 는 안 셈 (실패한 읽기 몫을 안 세는 것과 같음, 12/1 검수) */
            meter_step(&a->meter, &s, 1.0);
        } else if (dt > 1u && a->prev_ok) {
            /* 지난 값이 흐름 중이면 그대로 반씩 (사다리꼴 — 끝나는 시점이 간격 안 어디든 평균 오차 0) */
            a->prev.refill = true;
            meter_step(&a->meter, &a->prev, 0.5 * (double)dt);
            meter_step(&a->meter, &s, 0.5 * (double)dt);
        } else if (dt > 0u) {
            meter_step(&a->meter, &s, (double)dt);
        }
        a->prev = s;
        if (!s.dp_bad) {
            /* 영점용 기록: HSC 원값과 같은 읽기의 SDP810 (없으면 NAN) — HSC 를 못 읽은 읽기는 안 넣음 */
            a->dp_hist[a->dp_head] = s.dp_raw_pa;
            a->sdp_hist[a->dp_head] = s.dp2_ok ? s.dp2_pa : NAN;
            a->dp_head = (uint16_t)((a->dp_head + 1u) % APP_ZERO_SAMPLES);
            if (a->dp_n < APP_ZERO_SAMPLES) {
                a->dp_n++;
            }
            boot_zero(a);
        }
    } else if (s.dp_bad && !s.dp2_ok) {
        meter_miss(&a->meter);              /* 차압 센서를 둘 다 못 읽음 — '둘 다 나쁨' 판정에 셈 (12/17) */
    }
    evt_drain(a, now);                  /* 조리 · 고갈은 측정 중에 끝남 */
    evq_flush(a);                       /* 명령 · 버튼 · 켤 때 영점이 만든 기록 (종류 10 · 11) */

    if (got && s.dp2_ok && a->sdp_n < UINT16_MAX) {
        a->sdp_sum += s.dp2_pa;
        a->sdp_n++;
    }
    if (got && s.t_probe_ok && a->probe_n < UINT16_MAX) {
        a->probe_sum += s.t_probe_c;
        a->probe_n++;
    }
    if (got && s.t_box_ok && a->box_n < UINT16_MAX) {
        a->box_sum += s.t_box_c;
        a->box_n++;
    }
    if (got) {
        probe_watch(a, s.t_probe_ok);
    }
    live_take(a, got, &s);
    a->prev_ok = got;
    a->read_ok = got;
    a->dp_degraded = got && s.dp_bad;
    a->baro_held = got && s.patm_held;
    if (a->baro_held) {
        a->baro_held_min = true;
    }

    /* 시계가 방금 기록한 분보다 한 분 뒤에 있으면 = 몇 초 뒤로 맞춘 직후 (time_apply) → 그 분 경계는 이미 기록했으니 다음 경계까지 기다림 (12/17 검수) */
    if (lp_minute_due(a->last_minute, now) && now / 60u + 1u != a->last_minute) {
        a->last_minute = now / 60u;
        const bool fp = a->fresh_pending, resting = a->batt_off;
        const uint32_t fs = a->fresh_seq;
        do_minute(a, now);
        if (resting && a->batt_off) {
            /* 쉬는 동안 만든 기록은 링에만 — 셀이 오르면 다시 보내기로 나감. 아직 못 보낸 마지막 보고는 그대로 기다림 */
            a->fresh_pending = fp;
            a->fresh_seq = fs;
        }
        if (a->batt_off_pending) {
            batt_off_enter(a, now);
        }
    }
    lora_work(a, now);                  /* 쉬러 가더라도 마지막 보고 송신은 여기서 시작 */
    (void)live_work(a, now, false);     /* LoRa 가 못 보내는 때(가입 전 · 바쁨 · 길에서 뺌)에도 LTE 로는 보냄 */
    ota_work(a);
    hourly_work(a);
    lte_work(a, !a->batt_off);          /* 쉬러 가며 멈춘 LTE 결과는 안 올림 */
    if (!a->batt_off) {
        led_tick(a, now);               /* 쉬는 중엔 안 깜빡임 (셀 아낌) */
    }
    if (a->lte != NULL && (lte_busy(a->lte) || a->lte_want)) {
        return 1000u;                       /* LTE 단계는 1 s 마다 */
    }
    if (ota_busy(a)) {
        return 1000u;                       /* 원격 갱신 중엔 1 s 마다 (줄 달라 · 지우기 · 해시) */
    }
    /* 12/17 유섭님: 측정은 늘 1 s (흐름이 있든 없든 · 쉬는 중에도) — 워치독(30 s)보다 한참 짧음 */
    return lp_tick_ms(meter_is_flowing(&a->meter));
}

/* ── 빠른 보고 (app.h APP_LIVE_PORT) ── */
void app_set_live(app_t *a, uint32_t secs)
{
    const bool was_on = a->live_s != 0u;
    a->live_s = secs == 0u ? 0u : (secs < APP_LIVE_MIN_S ? APP_LIVE_MIN_S : secs > APP_LIVE_MAX_S ? APP_LIVE_MAX_S : secs);
    a->live_next_s = 0u;
    if ((a->live_paths & (APP_PATH_LORA | APP_PATH_LTE)) == 0u) {
        a->live_paths = APP_PATH_LORA;
    }
    a->live_dp_sum = a->live_pg_sum = a->live_flow_sum = a->live_t_sum = a->live_sdp_sum = 0.0;
    a->live_n = a->live_sdp_n = a->live_dp_n = 0u;
    a->live_miss = false;
    if (a->live_s != 0u && !was_on && a->hw.now_s != NULL) {
        /* 꺼져 있다 켤 때만 순번을 RTC 시각 ÷ 5 s 에서 시작: 한 번에 하나씩, 5 s 보다 자주 안 오르니 다시 켜도 전에 쓴 번호와 안 겹침
         * (0 에서 시작하면 다시 켠 뒤 같은 바이트가 나와 수신기가 옛 보고로 봄 — 12/1 검수 고칠 것 2. 16비트라 3.8일에 한 바퀴)
         * 켜진 채 간격만 바꿀 땐 그대로 — 다시 잡으면 방금 쓴 번호가 또 나가거나 앞으로 뜀 (12/1 재검수 고칠 것 4) */
        a->live_seq = (uint16_t)(a->hw.now_s(a->hw.ctx) / APP_LIVE_MIN_S);
    }
    if (a->live_s != 0u) {
        char m[64];
        snprintf(m, sizeof(m), "빠른 보고: %lu 초마다 포트 %u (벤치 빌드)", (unsigned long)a->live_s, (unsigned)APP_LIVE_PORT);
        say(a, m);
    }
}

static int32_t clamp_i(double v, int32_t lo, int32_t hi)
{
    if (!(v == v)) {
        return lo;                          /* NaN */
    }
    const double r = v >= 0.0 ? v + 0.5 : v - 0.5;
    return r < (double)lo ? lo : r > (double)hi ? hi : (int32_t)r;
}

static uint32_t u32_tenth_l(double m3)
{
    const double v = m3 * 10000.0;          /* 0.1 L 단위 */
    return !(v > 0.0) ? 0u : v >= 4294967295.0 ? 0xFFFFFFFFu : (uint32_t)(v + 0.5);
}

size_t app_live_encode(uint8_t o[APP_LIVE_LEN], uint16_t seq, double dp_pa, double pg_pa, double flow_nm3h, double total_nm3,
                       double t_c, uint8_t state, uint8_t n, double total_m3, double sdp_pa)
{
    const int32_t dp = clamp_i(dp_pa * 20.0, -32767, 32767);
    const int32_t pg = clamp_i(pg_pa, -32767, 32767);
    const int32_t fl = clamp_i(flow_nm3h * 1000.0, 0, 65535);
    const int32_t tt = clamp_i(t_c * 10.0, -32767, 32767);
    const uint32_t tot = u32_tenth_l(total_nm3);
    const uint32_t totm = u32_tenth_l(total_m3);
    const uint16_t sd = (sdp_pa == sdp_pa) ? (uint16_t)(int16_t)clamp_i(sdp_pa * 50.0, -32767, 32767) : 0x8000u;   /* NaN = 없음 */
    o[0] = 3u;
    o[1] = (uint8_t)(seq >> 8);
    o[2] = (uint8_t)seq;
    o[3] = (uint8_t)((uint16_t)dp >> 8);
    o[4] = (uint8_t)dp;
    o[5] = (uint8_t)((uint16_t)pg >> 8);
    o[6] = (uint8_t)pg;
    o[7] = (uint8_t)((uint16_t)fl >> 8);
    o[8] = (uint8_t)fl;
    o[9] = (uint8_t)(tot >> 24);
    o[10] = (uint8_t)(tot >> 16);
    o[11] = (uint8_t)(tot >> 8);
    o[12] = (uint8_t)tot;
    o[13] = (uint8_t)((uint16_t)tt >> 8);
    o[14] = (uint8_t)tt;
    o[15] = state;
    o[16] = n;
    o[17] = (uint8_t)(totm >> 24);
    o[18] = (uint8_t)(totm >> 16);
    o[19] = (uint8_t)(totm >> 8);
    o[20] = (uint8_t)totm;
    o[21] = (uint8_t)(sd >> 8);
    o[22] = (uint8_t)sd;
    return APP_LIVE_LEN;
}

/* 한 번 읽을 때마다: 다음 빠른 보고에 실을 평균을 모음 */
static void live_take(app_t *a, bool got, const meter_sample_t *s)
{
    if (a->live_s == 0u || a->batt_off) {   /* 쉬는 중엔 안 모음 — 셀이 오른 뒤 첫 빠른 보고가 쉰 시간 평균이 되지 않게 */
        return;
    }
    if (!got) {
        a->live_miss = true;
        return;
    }
    if (a->live_n == UINT16_MAX) {
        return;
    }
    if (!s->dp_bad) {                       /* HSC 를 못 읽은 값은 차압 평균에서 뺌 (12/17) */
        a->live_dp_sum += s->dp_raw_pa - a->meter.zero_pa;
        a->live_dp_n++;
    }
    a->live_pg_sum += s->pg_pa;
    a->live_flow_sum += a->meter.last_flow_nm3h;
    a->live_t_sum += s->t_gas_c;
    a->live_n++;
    if (s->dp2_ok && a->live_sdp_n < UINT16_MAX) {
        a->live_sdp_sum += s->dp2_pa;
        a->live_sdp_n++;
    }
}

/* 보낼 때가 됐으면 한 번 묶어 켜진 길로 보냄. 보냈으면 true.
 * lora_idle: LoRa 모듈이 지금 보낼 수 있음 (가입돼 있고 놀고 있음 — lora_work 가 부를 때만 true) */
static bool live_work(app_t *a, uint32_t now, bool lora_idle)
{
    if (a->live_s == 0u || a->batt_off || a->live_n == 0u || (int32_t)(now - a->live_next_s) < 0) {
        return false;
    }
    const bool want_lora = (a->live_paths & APP_PATH_LORA) != 0u;
    const bool lte_ok = (a->live_paths & APP_PATH_LTE) != 0u && a->lte != NULL && lte_link_up(a->lte);
    if (!lora_idle) {
        /* LoRa 는 지금 못 보냄. LTE 로만 보낼지: LoRa 를 안 쓰거나 · 가입이 안 돼 있거나 · 바쁜 채로 한참 밀렸을 때만
         * (조금 기다리면 두 길에 같은 보고가 가서 서버가 견줄 수 있음) */
        const bool lora_avail = a->rak != NULL && a->lora_ready && a->rak->joined;
        if (!lte_ok || (want_lora && lora_avail && a->live_next_s != 0u && now - a->live_next_s < APP_LIVE_LORA_WAIT_S)) {
            return false;
        }
    } else if (!want_lora && !lte_ok) {
        return false;                       /* LTE 만 쓰는데 연결이 아직 안 열림 — 모은 값은 그대로 */
    }
    const double n = (double)a->live_n;
    uint8_t st = 0u;
    if (meter_is_flowing(&a->meter)) st |= 0x01u;
    if (!a->settings.zero_set || a->settings.zero_auto) st |= 0x02u;
    if (a->live_miss) st |= 0x04u;
    uint8_t b[APP_LIVE_LEN];
    (void)app_live_encode(b, a->live_seq, a->live_dp_n > 0u ? a->live_dp_sum / (double)a->live_dp_n : 0.0, a->live_pg_sum / n, a->live_flow_sum / n, a->meter.total_nm3,
                          a->live_t_sum / n, st, (uint8_t)(a->live_n > 255u ? 255u : a->live_n), a->meter.total_m3,
                          a->live_sdp_n > 0u ? a->live_sdp_sum / (double)a->live_sdp_n : NAN);
    a->live_next_s = now + a->live_s;      /* 실패해도 다음 차례까지 기다림 */
    bool sent = false;
    if (lte_ok) {
        char line[16 + 3 + 2 * APP_LIVE_LEN + 1];
        hex(a->settings.dev_eui, 8, line);
        line[16] = ',';
        line[17] = (char)('0' + APP_LIVE_PORT);
        line[18] = ',';
        hex(b, APP_LIVE_LEN, line + 19);
        if (lte_link_put(a->lte, line, 19u + 2u * APP_LIVE_LEN)) {
            a->live_lte_sent++;
            sent = true;
        }
    }
    if (lora_idle && want_lora) {
        const rak_err_t se = rak_send_start(a->rak, APP_LIVE_PORT, b, APP_LIVE_LEN);
        if (se == RAK_OK) {
            a->tx_live = true;
            a->tx_is_live = true;
            a->tx_is_lte = false;
            a->tx_is_cnt = false;
            a->tx_is_cal = false;
            a->tx_is_ota = false;
            a->tx_start_s = now;
            sent = true;
        } else if (no_answer(se)) {
            a->lora_misses++;
        }
    }
    if (!sent) {
        return false;                       /* 모은 값은 그대로 — 다음 차례에 더 긴 평균으로 */
    }
    a->live_seq++;
    a->live_dp_sum = a->live_pg_sum = a->live_flow_sum = a->live_t_sum = a->live_sdp_sum = 0.0;
    a->live_n = a->live_sdp_n = a->live_dp_n = 0u;
    a->live_miss = false;
    return true;
}

/* ── 영점 (app.h app_zero · APP_CFG_ZERO, 12/17 유섭님: SDP810 을 기준으로) ── */

/* 최근 읽은 값(dp_hist · sdp_hist)의 셈 */
typedef struct {
    uint16_t n;             /* 읽은 수 (HSC 가 읽힌 읽기) */
    uint16_t n_sdp;         /* 그중 SDP810 값이 있는 수 */
    double hsc_mean;        /* HSC 원값 평균 */
    double hsc_spread;      /* HSC 원값 최대 − 최소 */
    double sdp_mean;        /* SDP810 평균 (없으면 NAN) */
    double diff_mean;       /* (HSC 원값 − SDP810) 평균 — SDP810 이 있는 쌍만 */
    double diff_spread;     /* 그 차이의 최대 − 최소 */
    bool flow;              /* |SDP810| > APP_ZERO_FLOW_PA 인 쌍이 있음 */
} zero_stat_t;

static void zero_stat(const app_t *a, zero_stat_t *z)
{
    memset(z, 0, sizeof(*z));
    z->hsc_mean = z->hsc_spread = z->sdp_mean = z->diff_mean = z->diff_spread = NAN;
    double hs = 0.0, ss = 0.0, ds = 0.0, hlo = 0.0, hhi = 0.0, dlo = 0.0, dhi = 0.0;
    for (uint16_t i = 0; i < a->dp_n; i++) {
        const double h = a->dp_hist[i], d = a->sdp_hist[i];
        hs += h;
        hlo = (i == 0u || h < hlo) ? h : hlo;
        hhi = (i == 0u || h > hhi) ? h : hhi;
        if (!isnan(d)) {
            const double df = h - d;
            dlo = (z->n_sdp == 0u || df < dlo) ? df : dlo;
            dhi = (z->n_sdp == 0u || df > dhi) ? df : dhi;
            ss += d;
            ds += df;
            z->n_sdp++;
            if (fabs(d) > APP_ZERO_FLOW_PA) {
                z->flow = true;
            }
        }
    }
    z->n = a->dp_n;
    if (z->n > 0u) {
        z->hsc_mean = hs / z->n;
        z->hsc_spread = hhi - hlo;
    }
    if (z->n_sdp > 0u) {
        z->sdp_mean = ss / z->n_sdp;
        z->diff_mean = ds / z->n_sdp;
        z->diff_spread = dhi - dlo;
    }
}

/* SDP810 기준 영점 조건 (app.h) — 맞으면 REPORT_ZERO_R_OK, 아니면 거절 까닭 */
static uint8_t zero_sdp_check(const zero_stat_t *z)
{
    if (z->n == 0u || z->n_sdp != z->n) {
        return REPORT_ZERO_R_NO_SDP;
    }
    if (z->flow) {
        return REPORT_ZERO_R_FLOW;
    }
    if (!(z->diff_spread < APP_ZERO_SPREAD_PA)) {
        return REPORT_ZERO_R_SPREAD;
    }
    if (!(fabs(z->diff_mean) <= APP_ZERO_OFFSET_PA)) {
        return REPORT_ZERO_R_OFFSET;
    }
    return REPORT_ZERO_R_OK;
}

/* 이벤트 기록 종류 10 하나 (다음 app_step 에서 링에) — old_pa = 해 보기 앞의 영점 (없었으면 NAN) */
static void zero_event(app_t *a, double old_pa, uint8_t method, uint8_t result, uint8_t by, const zero_stat_t *z)
{
    const bool sdp = method == REPORT_ZERO_M_SDP || method == REPORT_ZERO_M_REMOTE;
    report_event_t e;
    report_ev_zero(&e, a->hw.now_s(a->hw.ctx), old_pa, a->settings.zero_set ? a->meter.zero_pa : NAN, method, result, z->sdp_mean,
                   sdp ? z->diff_mean : z->hsc_mean, sdp ? z->diff_spread : z->hsc_spread, by);
    evq_push(a, &e);
    a->zero_events++;
}

static double zero_now(const app_t *a)
{
    return a->settings.zero_set ? a->meter.zero_pa : NAN;
}

/* 영점을 z 로 잡고 저장 · 기록(종류 10) · 교정값 보고(지금 영점 · 출처가 실림)를 올림 */
static bool zero_take(app_t *a, double z, uint8_t method, uint8_t by, const zero_stat_t *st)
{
    const double old = zero_now(a);
    const bool ok = zero_store(a, z, method == REPORT_ZERO_M_BOOT, method);
    zero_event(a, old, method, ok ? REPORT_ZERO_R_OK : REPORT_ZERO_R_SAVE, by, st);
    a->cal_report_pending = true;
    a->cal_lte_pending = true;
    return ok;
}

/* 버튼 · 원격이 거절됨: 아무것도 안 바꾸고 기록만 */
static bool zero_refuse(app_t *a, uint8_t method, uint8_t result, uint8_t by, const zero_stat_t *st)
{
    static const char *const WHY[] = {"", "SDP810 값이 없음", "흐름 있음 (|SDP810| > 1 Pa)", "값이 흔들림 (3 Pa 넘음)", "두 센서 차이가 ±20 Pa 넘음",
                                      "읽은 값이 모자람", "영점 방식 설정이 막음", "HSC 평균이 ±50 Pa 넘음", "저장 실패"};
    char m[112];
    snprintf(m, sizeof(m), "영점 거절(%s): %s — 그대로", by == REPORT_ZERO_BY_REMOTE ? "원격" : by == REPORT_ZERO_BY_BUTTON ? "버튼" : "켤 때",
             WHY[result <= REPORT_ZERO_R_SAVE ? result : 0u]);
    say(a, m);
    zero_event(a, zero_now(a), method, result, by, st);
    return false;
}

/* 켤 때 영점 — app.h 의 app_zero 설명. HSC 가 읽힌 읽기마다 부름 */
static void boot_zero(app_t *a)
{
    const bool have = a->settings.zero_set;
    if (a->boot_zero_done || (have && !a->settings.zero_auto) || (app_zero_mode(a) & APP_ZM_BOOT) == 0u || a->dp_n < APP_ZERO_SAMPLES) {
        return;                             /* 확인된 영점이 있으면 안 건드림 */
    }
    zero_stat_t st;
    zero_stat(a, &st);
    char m[192];
    if (!a->boot_zero_tried) {
        a->boot_zero_tried = true;
        a->boot_zero_t0 = a->up_s;
    }
    if (st.n_sdp == st.n) {
        /* SDP810 이 다 있음 → 그것을 기준으로. 조건이 안 맞으면(조리 중에 켜짐 등) 맞을 때까지 읽을 때마다 다시 봄 */
        const uint8_t r = zero_sdp_check(&st);
        a->boot_zero_t0 = a->up_s;          /* 값이 빠져서 미루는 것이 아님 — 아래 300 s 는 처음부터 다시 */
        if (r == REPORT_ZERO_R_OK) {
            a->boot_zero_done = true;
            snprintf(m, sizeof(m), "켤 때 영점: SDP810 기준으로 잡음 (HSC − SDP810 평균 %.2f Pa · 흔들림 %.2f Pa) — 확인된 영점", st.diff_mean,
                     st.diff_spread);
            say(a, m);
            (void)zero_take(a, st.diff_mean, REPORT_ZERO_M_SDP, REPORT_ZERO_BY_BOOT, &st);
        } else if (a->boot_zero_why != r) {
            a->boot_zero_why = r;           /* 같은 까닭은 한 번만 알림 (1 s 마다 다시 보므로) */
            snprintf(m, sizeof(m), "켤 때 영점 미룸: SDP810 기준 조건이 안 맞음 (까닭 %u · SDP810 %.2f Pa · 차이 %.2f Pa) — 맞으면 알아서 잡음",
                     (unsigned)r, st.sdp_mean, st.diff_mean);
            say(a, m);
        }
        return;
    }
    if (st.n_sdp != 0u) {
        /* SDP810 이 읽혔다 말았다 함 — 다 읽힌 30번이 모일 때까지 기다림.
         * 12/17 검수: 20번에 한 번만 빠져도 30번이 영영 안 모여 영점 없이 떠 있는 차압을 계속 셌음 → 읽힌 값으로는 조건이 맞는데
         * (흐름 없음 · 고름 · ±20 Pa 안) 값이 빠져서만 못 잡는 채 APP_BOOT_ZERO_WAIT_S 가 지나면 아래 HSC 만 절차로 (임시 영점).
         * 흐름이 보이거나 흔들리면 전처럼 계속 기다림 (그동안은 시간을 다시 셈) */
        const bool quiet = !st.flow && st.diff_spread < APP_ZERO_SPREAD_PA && fabs(st.diff_mean) <= APP_ZERO_OFFSET_PA;
        if (!quiet) {
            a->boot_zero_t0 = a->up_s;
        }
        if (!quiet || a->up_s - a->boot_zero_t0 < APP_BOOT_ZERO_WAIT_S) {
            return;
        }
        say(a, "켤 때 영점: SDP810 값이 자꾸 빠져 SDP810 기준으로 못 잡음 — HSC 만으로 (임시)");
    }
    /* SDP810 이 없음(PCB3_2 · 꺼 둠 · 못 읽음) · 읽혔다 말았다 함: 전처럼 HSC 만으로 한 번 */
    a->boot_zero_done = true;
    if (have) {
        return;                             /* 임시 영점이 이미 있음 — HSC 만으로는 다시 안 잡음 */
    }
    const double z = st.hsc_mean;
    if (z > APP_BOOT_ZERO_MAX_PA || z < -APP_BOOT_ZERO_MAX_PA) {
        snprintf(m, sizeof(m), "켤 때 영점 거절: 평균 %.2f Pa (±%.0f Pa 넘음) — 흐름 없을 때 버튼 3초", z, APP_BOOT_ZERO_MAX_PA);
        say(a, m);
        zero_event(a, NAN, REPORT_ZERO_M_BOOT, REPORT_ZERO_R_HSC_BIG, REPORT_ZERO_BY_BOOT, &st);   /* 켤 때마다 한 번 (12/17) */
        return;
    }
    say(a, "켤 때 영점: 저장된 영점이 없어 지금 차압 평균으로 잡음 (임시 — 버튼으로 잡기 전까지 이 값 그대로)");
    (void)zero_take(a, z, REPORT_ZERO_M_BOOT, REPORT_ZERO_BY_BOOT, &st);
}

/* 켤 때 HSC 만으로 잡은 영점(임시)은 HSC 만으로는 알아서 안 고침 — 버튼 · SDP810 기준으로 잡기 전까지 그 값 그대로 (12/17, PCB3_2 와 같은 동작).
 * 12/3 검수 2번으로 '흐름 없을 때 고르게 더 낮게 읽히면 그 값으로 내림'을 넣었으나, 12/17 PCB3_3 실물에서
 * 가스를 여는 순간의 음수 차압(약 −10 Pa 가 16번 고르게)을 영점으로 내려 버림 → 그 뒤 +10 Pa 가 흐름으로 읽혀
 * 가짜 유량이 쌓이고, 흐름 중엔 영점을 안 봐서 스스로 못 돌아옴. '흐름은 차압을 올리기만 한다'가 실물에선 안 맞음.
 * 켤 때 약한 흐름을 영점으로 잡은 경우는 보고의 "영점 없음" 비트로 알리고 버튼으로 다시 잡음.
 * SDP810 이 있는 판은 SDP810 이 ±1 Pa 안(흐름 없음)일 때만 잡으므로 이 문제가 없음 → 임시 영점을 SDP810 기준 값으로 바꿈 (위 boot_zero) */

/* 영점을 넣고 저장. autoz = 켤 때 HSC 만으로 잡은 임시 영점, src = 출처 (REPORT_ZERO_M_*) */
static bool zero_store(app_t *a, double z, bool autoz, uint8_t src)
{
    meter_set_zero(&a->meter, z);
    a->settings.zero_pa = z;
    a->settings.zero_set = true;
    a->settings.zero_auto = autoz;
    a->settings.zero_src = src;
    flash_on(a, true);
    const bool ok = settings_save(a->nv_set, &a->settings) == NVLOG_OK;
    flash_on(a, false);
    char m[48];
    snprintf(m, sizeof(m), "영점 %.3f Pa %s", z, ok ? "저장" : "저장 실패");
    say(a, m);
    return ok;
}

bool app_zero(app_t *a)
{
    zero_stat_t st;
    zero_stat(a, &st);
    if ((app_zero_mode(a) & APP_ZM_BUTTON) == 0u) {
        return zero_refuse(a, REPORT_ZERO_M_NONE, REPORT_ZERO_R_MODE, REPORT_ZERO_BY_BUTTON, &st);
    }
    if (st.n < APP_ZERO_MIN_SAMPLES) {
        /* 너무 적게 읽음 (셀이 낮아 쉬는 중에도 센서는 켜져 있어 받음, 12/1) */
        return zero_refuse(a, REPORT_ZERO_M_NONE, REPORT_ZERO_R_FEW, REPORT_ZERO_BY_BUTTON, &st);
    }
    if (st.n_sdp == st.n) {
        /* SDP810 이 다 있음 → 그것을 기준으로 (흐름이 있거나 흔들리면 거절) */
        const uint8_t r = zero_sdp_check(&st);
        if (r != REPORT_ZERO_R_OK) {
            return zero_refuse(a, REPORT_ZERO_M_SDP, r, REPORT_ZERO_BY_BUTTON, &st);
        }
        return zero_take(a, st.diff_mean, REPORT_ZERO_M_SDP, REPORT_ZERO_BY_BUTTON, &st);
    }
    return zero_take(a, st.hsc_mean, REPORT_ZERO_M_BUTTON, REPORT_ZERO_BY_BUTTON, &st);   /* 사람이 흐름 없을 때 누름 — 임시 풀림 */
}

/* 원격 영점 (설정 명령 0A): SDP810 기준 절차만 — 최근 APP_ZERO_SAMPLES 번이 다 있어야 함. 안 맞으면 안 바꿈 */
static bool zero_remote(app_t *a)
{
    zero_stat_t st;
    zero_stat(a, &st);
    if ((app_zero_mode(a) & APP_ZM_REMOTE) == 0u) {
        return zero_refuse(a, REPORT_ZERO_M_NONE, REPORT_ZERO_R_MODE, REPORT_ZERO_BY_REMOTE, &st);
    }
    if (st.n < APP_ZERO_SAMPLES) {
        return zero_refuse(a, REPORT_ZERO_M_REMOTE, REPORT_ZERO_R_FEW, REPORT_ZERO_BY_REMOTE, &st);
    }
    const uint8_t r = zero_sdp_check(&st);
    if (r != REPORT_ZERO_R_OK) {
        return zero_refuse(a, REPORT_ZERO_M_REMOTE, r, REPORT_ZERO_BY_REMOTE, &st);
    }
    say(a, "원격 영점: SDP810 기준으로 잡음");
    return zero_take(a, st.diff_mean, REPORT_ZERO_M_REMOTE, REPORT_ZERO_BY_REMOTE, &st);
}

bool app_batt_cal(app_t *a, uint16_t actual_mv)
{
    const uint16_t mv = a->hw.batt_mv != NULL ? a->hw.batt_mv(a->hw.ctx) : 0u;   /* 지금 보정값이 들어간 값 */
    if (mv == 0u || actual_mv < 2000u || actual_mv > 4500u) {
        say(a, "셀 보정: 못 잼 · 실제 값이 범위 밖 — 안 함");
        return false;
    }
    const int32_t off = (int32_t)a->settings.batt_cal_mv + ((int32_t)actual_mv - (int32_t)mv);
    if (off > APP_BATT_CAL_MAX_MV || off < -APP_BATT_CAL_MAX_MV) {
        say(a, "셀 보정: 차이가 너무 큼 (±300 mV) — 멀티미터 값을 다시 볼 것");
        return false;
    }
    a->settings.batt_cal_mv = (int16_t)off;
    a->settings.batt_cal_set = true;
    flash_on(a, true);
    const bool ok = settings_save(a->nv_set, &a->settings) == NVLOG_OK;
    flash_on(a, false);
    char m[96];
    snprintf(m, sizeof(m), "셀 보정: 잰 값 %u mV → 실제 %u mV, 보정값 %+ld mV %s", (unsigned)mv, (unsigned)actual_mv,
             (long)off, ok ? "저장" : "저장 실패");
    say(a, m);
    return ok;
}

bool app_batt_cal_once(app_t *a, uint16_t actual_mv)
{
    if (a->settings.batt_cal_set) {
        char m[160];
        snprintf(m, sizeof(m), "셀 보정: 이미 있음(%+d mV) — 다시 안 맞춤. 이 판은 BATT_CAL_ACTUAL_MV=0 으로 다시 구울 것",
                 (int)a->settings.batt_cal_mv);
        say(a, m);
        return false;
    }
    return app_batt_cal(a, actual_mv);
}

bool app_reset_totals(app_t *a)
{
    char m[160];
    snprintf(m, sizeof(m), "누적 지움: %.4f Nm3 · 방출 %lu 분 · 고갈 %lu · 조리 %lu · 누설 %lu → 0 (RESET_TOTALS 빌드 — 평소 빌드로 다시 구울 것)",
             a->meter.total_nm3, (unsigned long)a->meter.vent_minutes, (unsigned long)a->meter.depletions,
             (unsigned long)a->meter.events.count, (unsigned long)a->meter.leaks);
    say(a, m);
    a->meter.total_nm3 = 0.0;
    a->meter.total_m3 = 0.0;
    a->meter.vent_minutes = 0u;
    a->meter.depletions = 0u;
    a->meter.events.count = 0u;
    a->meter.leaks = 0u;
    a->meter.leak_active = false;
    a->counter.total_nm3 = 0.0;
    a->counter.total_m3 = 0.0;
    a->counter.vent_minutes = 0u;
    a->counter.depletions = 0u;
    a->counter.events = 0u;
    a->counter.leaks = 0u;
    a->counter.leak_active = false;
    flash_on(a, true);
    const bool ok = counter_save(a->nv_ctr, &a->counter) == NVLOG_OK;
    flash_on(a, false);
    if (!ok) {
        say(a, "누적 지움: 저장 실패");
    }
    return ok;
}

bool app_set_keys(app_t *a, const uint8_t dev_eui[8], const uint8_t app_eui[8], const uint8_t app_key[16])
{
    if (a->settings.keys_set && memcmp(a->settings.dev_eui, dev_eui, 8) == 0 &&
        memcmp(a->settings.app_eui, app_eui, 8) == 0 && memcmp(a->settings.app_key, app_key, 16) == 0) {
        return true;                    /* 같은 키 — 다시 안 씀 */
    }
    memcpy(a->settings.dev_eui, dev_eui, 8);
    memcpy(a->settings.app_eui, app_eui, 8);
    memcpy(a->settings.app_key, app_key, 16);
    a->settings.keys_set = true;
    flash_on(a, true);
    const bool ok = settings_save(a->nv_set, &a->settings) == NVLOG_OK;
    flash_on(a, false);
    return ok;
}
