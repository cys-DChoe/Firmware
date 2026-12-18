/* 계량기 계산 모듈 — 설명은 meter.h, 식의 근거는 계산식 문서 절 번호로 적음 */
#include <math.h>
#include <string.h>
#include "meter.h"

/* ---------- 순수 식 ---------- */

/* 2절: ρ = P_abs × M ÷ (R × T) */
double meter_gas_density(double p_abs_pa, double t_k, double molar_kg_mol)
{
    return p_abs_pa * molar_kg_mol / (METER_R_J_MOL_K * t_k);
}

/* 2절: Q = C × Aₜ × √(2ΔP/ρ) ÷ √(1 − β⁴)  [m³/s]. 음수 차압은 흐름 0 으로 봄. */
double meter_flow_m3s(double dp_pa, double rho, double c, double throat_d_m, double inlet_d_m)
{
    if (dp_pa <= 0.0 || rho <= 0.0) {
        return 0.0;
    }
    const double area = M_PI * throat_d_m * throat_d_m / 4.0;
    const double beta = throat_d_m / inlet_d_m;
    const double b4 = beta * beta * beta * beta;
    return c * area * sqrt(2.0 * dp_pa / rho) / sqrt(1.0 - b4);
}

double meter_gas_viscosity(const meter_cfg_t *c, double t_k)
{
    const double s = c->visc_sutherland_k;
    return c->visc_20c_pa_s * pow(t_k / 293.15, 1.5) * (293.15 + s) / (t_k + s);
}

/* C(Re) — Re 는 고정 C(discharge_c, 0.97)로 낸 유량 Q₀ 로 잡음: 시험에서 C 를 그렇게 맞췄으므로 되풀이 계산이 필요 없음.
 * 계수 a · b · Re 최소는 센서마다 (12/17: HSC = c_re_*, SDP810 = sdp_c_re_*) */
static double c_of(const meter_cfg_t *c, double a, double b, double re_min, double dp_pa, double rho, double t_k, double *re_out)
{
    if (re_out != NULL) {
        *re_out = 0.0;
    }
    if (a <= 0.0) {
        return c->discharge_c;
    }
    const double q0 = meter_flow_m3s(dp_pa, rho, c->discharge_c, c->throat_d_m, c->inlet_d_m);
    const double mu = meter_gas_viscosity(c, t_k);
    double re = (q0 > 0.0 && mu > 0.0) ? 4.0 * rho * q0 / (M_PI * c->throat_d_m * mu) : 0.0;
    if (re < re_min) {
        re = re_min;                        /* 시험 범위 아래는 끝 값 (흐름 0 이어도 같은 C) */
    }
    if (re_out != NULL) {
        *re_out = re;
    }
    const double cd = re > 0.0 ? a + b / re : c->discharge_c;
    /* 벤치 venturi.py 처럼 0.5–1.05 밖이면 식을 믿지 않고 고정 C (계수를 잘못 넣었을 때 · 검수 9번) */
    return (cd < METER_C_MIN || cd > METER_C_MAX) ? c->discharge_c : cd;
}

double meter_discharge_c(const meter_cfg_t *c, double dp_pa, double rho, double t_k, double *re_out)
{
    return c_of(c, c->c_re_a, c->c_re_b, c->c_re_min, dp_pa, rho, t_k, re_out);
}

double meter_discharge_c_sdp(const meter_cfg_t *c, double dp_pa, double rho, double t_k, double *re_out)
{
    return c_of(c, c->sdp_c_re_a, c->sdp_c_re_b, c->sdp_c_re_min, dp_pa, rho, t_k, re_out);
}

/* 3절: Qₙ = Q × (P_abs ÷ 101,325) × (273.15 ÷ T) — 그 곱하는 몫 */
double meter_normal_factor(double p_abs_pa, double t_k)
{
    return (p_abs_pa / METER_P_STD_PA) * (METER_T_STD_K / t_k);
}

/* 계산식 문서 계산기 1 과 같은 고도 → 대기압 식 (표준 대기) */
double meter_patm_from_altitude(double alt_m)
{
    return METER_P_STD_PA * pow(1.0 - 2.25577e-5 * alt_m, 5.25588);
}

static double scratch[METER_EVT_BINS > METER_IDLE_SLOTS ? METER_EVT_BINS : METER_IDLE_SLOTS];

double meter_median(const double *v, uint16_t n)
{
    if (n == 0) {
        return NAN;
    }
    memcpy(scratch, v, (size_t)n * sizeof(double));
    for (uint16_t i = 1; i < n; i++) {            /* 삽입 정렬 — n 이 작아서 충분 */
        double x = scratch[i];
        int j = (int)i - 1;
        while (j >= 0 && scratch[j] > x) {
            scratch[j + 1] = scratch[j];
            j--;
        }
        scratch[j + 1] = x;
    }
    return (n & 1u) ? scratch[n / 2] : 0.5 * (scratch[n / 2 - 1] + scratch[n / 2]);
}

/* ---------- 설정 ---------- */

void meter_default_cfg(meter_cfg_t *c)
{
    memset(c, 0, sizeof(*c));
    /* 벤투리 — 벤치 실물(11/19 확인: 입구 16 mm · 목 4 mm, β 0.25) + 11/20 가스계량기 비교 시험 HSC 식
     * (bench/server/venturi_cal.json "hsc": inv, a 0.97739 · b −158.91 · re_min 1725, 시험 Re 약 1,700–5,900, 6점 ±0.3 %) */
    c->throat_d_m = 4.0e-3;
    c->inlet_d_m = 16.0e-3;
    c->discharge_c = 0.97;          /* Q₀ (Re 잡기) 용 */
    c->discharge_c_low = 0.97;      /* c_re 를 끄면 쓰는 저유량 C */
    c->c_re_a = 0.97739;
    c->c_re_b = -158.91;
    c->c_re_min = 1725.0;
    /* SDP810 식 (12/17 유섭님: 센서마다 제 계수) — 같은 11월 벤치 시험의 SDP810 맞춤 (inv) */
    c->sdp_c_re_a = 0.93671;
    c->sdp_c_re_b = -134.55;
    c->sdp_c_re_min = 1774.0;
    c->sdp_range_pa = 480.0;        /* SDP810-500Pa: ±500 Pa 중 480 까지만 믿음 */
    c->flow_src = METER_SRC_AVG;
    /* 바이오가스(CH₄ 60 % · CO₂ 40 %) 점성: 문헌값 CH₄ 1.10e-5 · CO₂ 1.47e-5 Pa·s(20 °C)를 Wilke 식으로 섞음 → 1.318e-5,
     * 0–50 °C 에 맞춘 S 220 K (오차 0.003 % 미만). 현장 가스 조성이 다르면 바꿈. 공기(벤치)는 1.8133e-5 · 110.4 */
    c->visc_20c_pa_s = 1.318e-5;
    c->visc_sutherland_k = 220.0;
    c->gas_molar_kg_mol = 0.6 * 0.01604 + 0.4 * 0.04401;   /* 0.02723 */

    c->event_start_m3h = 0.05;
    c->cutoff_m3h = 0.05;
    c->event_start_hold_s = 30.0;
    c->event_end_m3h = 0.03;
    c->event_end_hold_s = 60.0;
    c->q_start_m3h = 0.0;           /* 끔 — 켤 땐 0.20 (차압 15 Pa 쯤, meter.h) */
    c->q_start_n = 2;

    c->depl_p_ratio = 0.3;
    c->depl_flow_ratio = 0.5;
    c->depl_hold_s = 60.0;
    c->idle_window_min = 120;

    c->vent_p_pa = 98.1 * 20.0;     /* 물트랩 20 cm 가정 — 설치 때 입력 */
    c->vent_delta_min_pa = 50.0;
    c->vent_delta_frac = 0.05;
    c->vent_flat_pa = 10.0;         /* 12/17: 평탄 구간 전체의 (최대 − 최소). 전엔 10분 전 한 점과 5 Pa */
    c->vent_flat_min = 10;
    c->vent_learn = false;          /* 앱이 P_vent 를 명령으로 안 받은 동안 켬 */
    c->vent_rise_min = 30;

    c->leak_window_min = 30;
    c->leak_windows = 4;
    c->leak_dp_min_pa = 0.3;        /* 임시 — 센서 잡음을 벤치에서 재고 정함 */

    c->dp_full_scale_pa = 1000.0;   /* HSC ±10 mbar */
    c->pg_full_scale_pa = 6000.0;   /* ABP2DRNT006KG: 0–6 kPa 게이지 (스펙 시트대로 확정 11/17, 다른 품번은 설정 명령으로) */

    c->sens_mm_abs_pa = 3.0;
    c->sens_mm_frac = 0.20;
    c->sens_pair_min_s = 30.0;
    c->sens_minutes = 3;

    c->zero_track_tau_s = 600.0;    /* 10분 — 한 번 읽기 흔들림(0.24 Pa)이 영점에 1 s 간격이면 약 0.007 Pa(10 s 간격 0.02 Pa)로 남음 */
    c->zero_track_band_pa = 1.0;    /* 벤치 HSC_TRACK_BAND_PA */
    c->zero_track_diff_pa = 5.0;    /* 벤치와 같음 — 더 다르면 한쪽만 압력을 받는 중 */
    c->zero_track_max_pa = 1.0;     /* 버튼 영점 ±1 Pa 안에서만 (검수 7번) */
}

void meter_init(meter_t *m, const meter_cfg_t *cfg)
{
    memset(m, 0, sizeof(*m));
    m->cfg = *cfg;
    m->lw_valid = true;
    if (m->cfg.idle_window_min > METER_IDLE_SLOTS) {
        m->cfg.idle_window_min = METER_IDLE_SLOTS;
    }
    if (m->cfg.vent_flat_min >= METER_FLAT_SLOTS) {
        m->cfg.vent_flat_min = METER_FLAT_SLOTS - 1;
    }
    if (m->cfg.vent_flat_min + m->cfg.vent_rise_min >= METER_FLAT_SLOTS) {
        m->cfg.vent_rise_min = (uint16_t)(METER_FLAT_SLOTS - 1 - m->cfg.vent_flat_min);
    }
    m->last_dp_hsc = NAN;
    m->last_dp_sdp = NAN;
    m->src_last = METER_SRC_NONE;
}

void meter_miss(meter_t *m)
{
    if (m->m_miss < UINT16_MAX) {
        m->m_miss++;
    }
}

void meter_set_zero(meter_t *m, double zero_pa)
{
    m->zero_pa = zero_pa;
    m->zero_base_pa = zero_pa;      /* 따라가기는 여기서 ±zero_track_max_pa 안 */
}

bool meter_is_flowing(const meter_t *m)
{
    return m->evt_active || m->above_s > 0.0 || m->last_flow_m3h > m->cfg.event_start_m3h;
}

/* ---------- 끝난 이벤트 (12/1, meter.h meter_ev_t) ---------- */

static void ev_push(meter_t *m, uint8_t kind, double start_clk, double dur_s, double nm3, double m3)
{
    if (m->evq_n >= METER_EV_QUEUE) {
        m->evq_dropped++;                   /* 앱이 걸음마다 꺼내 가므로 실제로는 안 참 */
        return;
    }
    meter_ev_t *e = &m->evq[m->evq_n++];
    e->kind = (uint8_t)kind;
    e->start_clk = start_clk;
    e->dur_s = dur_s > 0.0 ? dur_s : 0.0;
    e->nm3 = nm3;
    e->m3 = m3;
}

bool meter_event_pop(meter_t *m, meter_ev_t *out)
{
    if (m->evq_n == 0u) {
        return false;
    }
    *out = m->evq[0];
    m->evq_n--;
    memmove(&m->evq[0], &m->evq[1], (size_t)m->evq_n * sizeof(m->evq[0]));
    return true;
}

/* 고갈 구간 닫기: end_clk 까지, sub 는 depl 누적 중 end 뒤 몫 */
static void depl_close(meter_t *m, double end_clk, double sub_m3, double sub_nm3)
{
    if (end_clk < m->depl_start_clk) {
        end_clk = m->depl_start_clk;
    }
    ev_push(m, METER_EV_DEPLETION, m->depl_start_clk, end_clk - m->depl_start_clk, fmax(m->depl_nm3 - sub_nm3, 0.0),
            fmax(m->depl_m3 - sub_m3, 0.0));
}

/* ---------- 사용 이벤트 (4절) ---------- */

static void evt_bins_clear(meter_t *m)
{
    m->evt_nbins = 0;
    m->evt_bin_head = 0;
    m->bin_acc_flow = 0.0;
    m->bin_acc_s = 0.0;
}

static void evt_bins_add(meter_t *m, double flow_m3h, double dt)
{
    m->bin_acc_flow += flow_m3h * dt;
    m->bin_acc_s += dt;
    if (m->bin_acc_s >= METER_EVT_BIN_S) {
        m->evt_bins[m->evt_bin_head] = m->bin_acc_flow / m->bin_acc_s;
        m->evt_bin_head = (uint16_t)((m->evt_bin_head + 1u) % METER_EVT_BINS);
        if (m->evt_nbins < METER_EVT_BINS) {
            m->evt_nbins++;
        }
        m->bin_acc_flow = 0.0;
        m->bin_acc_s = 0.0;
    }
}

static void evt_step(meter_t *m, double q_h, double dv, double dvn, double dt)
{
    const meter_cfg_t *c = &m->cfg;
    if (!m->evt_active) {
        if (q_h > c->event_start_m3h) {
            /* 문턱을 넘은 순간부터 쌓아 두고, 30 s 이어지면 그 순간을 시작으로 확정 */
            m->above_s += dt;
            m->cand_m3 += dv;
            m->cand_nm3 += dvn;
            m->cand_s += dt;
            evt_bins_add(m, q_h, dt);
            if (m->above_s >= c->event_start_hold_s) {
                m->evt_active = true;
                m->evt_m3 = m->cand_m3;
                m->evt_nm3 = m->cand_nm3;
                m->evt_s = m->cand_s;
                m->below_s = 0.0;
                m->tail_m3 = m->tail_nm3 = m->tail_s = 0.0;
            }
        } else {
            m->above_s = 0.0;
            m->cand_m3 = m->cand_nm3 = m->cand_s = 0.0;
            evt_bins_clear(m);
        }
        return;
    }

    m->evt_m3 += dv;
    m->evt_nm3 += dvn;
    m->evt_s += dt;
    evt_bins_add(m, q_h, dt);
    if (q_h < c->event_end_m3h) {
        /* 밑돈 순간을 끝으로 봄 — 그 뒤 몫은 꼬리로 빼 둠 */
        m->below_s += dt;
        m->tail_m3 += dv;
        m->tail_nm3 += dvn;
        m->tail_s += dt;
        if (m->below_s >= c->event_end_hold_s) {
            m->events.count++;
            m->events.last_volume_m3 = m->evt_m3 - m->tail_m3;
            m->events.last_volume_nm3 = m->evt_nm3 - m->tail_nm3;
            m->events.last_duration_s = m->evt_s - m->tail_s;
            /* 시작 = 지금 − 쌓은 시간 전부(확정 전 몫 포함), 끝 = 지금 − 꼬리 */
            ev_push(m, METER_EV_COOK, m->clock_s - m->evt_s, m->events.last_duration_s, m->events.last_volume_nm3,
                    m->events.last_volume_m3);
            if (m->depl_latched) {
                /* 고갈이 선 채 조리가 끝남 → 고갈 끝 = 조리 끝. 고갈 누적은 지난 읽기까지라 꼬리에서 이번 몫을 뺀 만큼 뺌 */
                depl_close(m, m->clock_s - m->tail_s, m->tail_m3 - dv, m->tail_nm3 - dvn);
            }
            m->evt_active = false;
            m->above_s = 0.0;
            m->cand_m3 = m->cand_nm3 = m->cand_s = 0.0;
            m->depl_s = 0.0;
            m->depl_latched = false;
            evt_bins_clear(m);
        }
    } else {
        m->below_s = 0.0;
        m->tail_m3 = m->tail_nm3 = m->tail_s = 0.0;
    }
}

/* ---------- 고갈 (6절) ---------- */

static double idle_pressure(const meter_t *m)
{
    /* P_idle = 직전 idle_window_min 분 중 흐름 없던 분의 정압 중앙값 */
    double v[METER_IDLE_SLOTS];
    uint16_t n = 0;
    for (uint16_t k = 0; k < m->cfg.idle_window_min; k++) {
        uint16_t i = (uint16_t)((m->idle_head + METER_IDLE_SLOTS - 1u - k) % METER_IDLE_SLOTS);
        if (m->idle_ok[i]) {
            v[n++] = m->idle_pg[i];
        }
    }
    return meter_median(v, n);
}

static void depl_step(meter_t *m, double pg, double q_h, double dv, double dvn, double dt)
{
    const meter_cfg_t *c = &m->cfg;
    if (!m->evt_active) {
        return;
    }
    const double p_idle = idle_pressure(m);
    bool cond = false;
    if (!isnan(p_idle) && p_idle > 0.0 && pg < c->depl_p_ratio * p_idle && m->evt_nbins > 0) {
        /* 이벤트 중앙값은 30 s 칸 평균들의 중앙값 */
        double bins[METER_EVT_BINS];
        for (uint16_t k = 0; k < m->evt_nbins; k++) {
            bins[k] = m->evt_bins[(m->evt_bin_head + METER_EVT_BINS - 1u - k) % METER_EVT_BINS];
        }
        const double med = meter_median(bins, m->evt_nbins);
        cond = q_h < c->depl_flow_ratio * med;
    }
    if (cond) {
        if (m->depl_s == 0.0) {
            m->depl_m3 = m->depl_nm3 = 0.0;
        }
        m->depl_s += dt;
        m->depl_m3 += dv;
        m->depl_nm3 += dvn;
        if (m->depl_s >= c->depl_hold_s && !m->depl_latched) {
            m->depletions++;
            m->depl_latched = true;     /* 조건이 풀릴 때까지 한 번만 셈 */
            m->depl_start_clk = m->clock_s - m->depl_s;
        }
    } else {
        if (m->depl_latched) {
            depl_close(m, m->clock_s - dt, 0.0, 0.0);   /* 끝 = 조건이 선 마지막 읽기 구간의 뒤 */
        }
        m->depl_s = 0.0;
        m->depl_latched = false;
    }
}

/* ---------- 매 측정 ---------- */

void meter_step(meter_t *m, const meter_sample_t *s, double dt)
{
    const meter_cfg_t *c = &m->cfg;
    if (!(dt > 0.0) || !isfinite(dt)) {
        return;
    }
    /* 유한하지 않은 값(NaN · 무한대)은 못 읽은 것으로 (12/17 검수) — 한 번이라도 누적에 들어가면 영영 NaN.
     * 정압 · 온도 · 기압이 그러면 계산을 못 하니 읽기 실패처럼 이 읽기를 통째로 안 셈 */
    if (!isfinite(s->pg_pa) || !isfinite(s->t_gas_c) || !isfinite(s->patm_pa)) {
        return;
    }
    const bool h_ok = !s->dp_bad && isfinite(s->dp_raw_pa);    /* HSC 가 읽힘 (범위 밖으로 잘린 값도) */
    const bool d_ok = s->dp2_ok && isfinite(s->dp2_pa);        /* SDP810 이 읽힘 */
    m->clock_s += dt;                       /* 이벤트 시각용 (이 읽기 구간의 뒤) */
    if (d_ok) {
        m->sdp_seen = true;
    }
    /* HSC 영점 따라가기 — SDP810 이 있고 흐름이 없을 때만 (meter_cfg_t 설명). 이번 값부터 새 영점으로 계산 */
    if (c->zero_track_tau_s > 0.0 && h_ok && d_ok && !m->evt_active && s->dp2_pa > -c->zero_track_band_pa &&
        s->dp2_pa < c->zero_track_band_pa) {
        const double diff = (s->dp_raw_pa - m->zero_pa) - s->dp2_pa;
        if (diff > -c->zero_track_diff_pa && diff < c->zero_track_diff_pa) {
            const double a = dt / c->zero_track_tau_s;
            double z = m->zero_pa + diff * (a > 1.0 ? 1.0 : a);
            const double lo = m->zero_base_pa - c->zero_track_max_pa, hi = m->zero_base_pa + c->zero_track_max_pa;
            if (z < lo || z > hi) {
                z = z < lo ? lo : hi;       /* 한도 — 관이 빠졌거나 센서 한쪽이 이상함 */
                m->zero_limit_hits++;
            }
            m->zero_pa = z;
            m->zero_track_s += dt;
        }
    }
    const double dp_h = h_ok ? s->dp_raw_pa - m->zero_pa : 0.0;    /* 5절: ΔP = ΔP_raw − Z */
    const double dp_d = d_ok ? s->dp2_pa : 0.0;                    /* SDP810 은 제 영점이 맞아 그대로 */
    const bool h_in = h_ok && !(fabs(s->dp_raw_pa) > 0.95 * c->dp_full_scale_pa);
    const bool d_in = d_ok && !(fabs(s->dp2_pa) > c->sdp_range_pa);
    const double t_k = s->t_gas_c + METER_T_STD_K;
    const double p_abs = s->patm_pa + s->pg_pa;
    const double rho = meter_gas_density(p_abs, t_k, c->gas_molar_kg_mol);
    /* 센서마다 제 C(Re) 로 유량 (12/17 유섭님) */
    const double q_h = h_ok ? meter_flow_m3s(dp_h, rho, meter_discharge_c(c, dp_h, rho, t_k, NULL), c->throat_d_m, c->inlet_d_m) : 0.0;
    const double q_d = d_ok ? meter_flow_m3s(dp_d, rho, meter_discharge_c_sdp(c, dp_d, rho, t_k, NULL), c->throat_d_m, c->inlet_d_m) : 0.0;
    /* 어느 센서로: 둘 다 범위 안이면 설정대로(기본 평균 · 어긋남 상태면 작은 쪽), 하나만 범위 안이면 그쪽.
     * 범위 안인 것이 없어도 읽힌 값이 있으면 전처럼 그 값으로 셈 (HSC 만점 넘음 = 만점으로 세고 '범위 밖' 비트 — PCB3_2 와 같음).
     * 단 두 센서가 다 있는 판에서 '둘 다 나쁨' 상태가 서 있으면 0 (모를 땐 덜 셈) */
    uint8_t src;
    if (h_in && d_in) {
        src = c->flow_src == METER_SRC_HSC ? METER_SRC_HSC : c->flow_src == METER_SRC_SDP ? METER_SRC_SDP
              : m->mm_on ? METER_SRC_MIN : METER_SRC_AVG;
    } else if (h_in) {
        src = METER_SRC_HSC;
    } else if (d_in) {
        src = METER_SRC_SDP;
    } else if (m->bad_on && m->sdp_seen) {
        src = METER_SRC_NONE;
    } else {
        src = h_ok ? METER_SRC_HSC : d_ok ? METER_SRC_SDP : METER_SRC_NONE;
    }
    m->src_last = src;
    if (src == METER_SRC_MIN) {
        src = q_h <= q_d ? METER_SRC_HSC : METER_SRC_SDP;
    }
    double q_calc = 0.0, dp = 0.0, w_h = 0.0, w_d = 0.0;    /* dp = 유량에 쓴 차압 (누설 B 평균용) */
    if (src == METER_SRC_HSC) {
        q_calc = q_h;
        dp = dp_h;
        w_h = 1.0;
    } else if (src == METER_SRC_SDP) {
        q_calc = q_d;
        dp = dp_d;
        w_d = 1.0;
    } else if (src == METER_SRC_AVG) {
        /* 평균은 두 센서가 다 흐름을 볼 때만 (12/17 검수): 한쪽이라도 제 유량이 컷오프 아래면 작은 쪽 유량으로 → 아래 컷오프에서 0.
         * 평균에 컷오프를 대면 한 센서만 2.85–3 Pa 떠 있을 때(어긋남 문턱 3 Pa 바로 아래) 그 반이 컷오프에 닿아 영영 셌음 — 한쪽만 보는 흐름은 안 셈 */
        const double q_lo = q_h <= q_d ? q_h : q_d;
        q_calc = (q_lo * 3600.0 < c->cutoff_m3h) ? q_lo : 0.5 * (q_h + q_d);
        dp = 0.5 * (dp_h + dp_d);
        w_h = w_d = 0.5;
    }
    /* 흐름 시작 문턱 (12/17, meter_cfg_t q_start_m3h): 안 친 동안은 유량 0 — 누설 B 평균(아래 dp)에는 그대로 들어감 */
    if (c->q_start_m3h > 0.0) {
        const double qh = q_calc * 3600.0;
        if (!m->rec_on) {
            if (qh >= c->q_start_m3h) {
                if (!s->refill && ++m->rec_n >= c->q_start_n) {
                    m->rec_on = true;       /* 이 읽기부터 셈 */
                    m->rec_below_s = 0.0;
                }
            } else {
                m->rec_n = 0;
            }
        } else if (qh < c->cutoff_m3h) {
            m->rec_below_s += dt;
            if (m->rec_below_s >= c->event_end_hold_s) {
                m->rec_on = false;
                m->rec_n = 0;
            }
        } else {
            m->rec_below_s = 0.0;
        }
        if (!m->rec_on) {
            q_calc = 0.0;
        }
    } else {
        m->rec_on = false;
        m->rec_n = 0;
    }
    /* 보이는 유량(last_flow_*)은 컷오프 아래를 0 으로 (12/17 — 빠른 보고에 0.2 Pa 가 유량 0.02 로 보이던 것).
     * 조리 · 고갈 판정에는 전처럼 자르기 전 값 q_evt 를 넘김 (12/17 검수): 자른 값을 넘기면 조리 끝이 0.03 이 아니라 0.05 m³/h 에서 나
     * HSC 만 쓰는 판(PCB3_2)의 조리 횟수 · '흐름 있음' 분이 옛 판과 달라짐. 센서가 둘이면 고른 유량(q_calc)에 같은 기준 */
    const double q_evt = q_calc * 3600.0;
    const double q = (q_evt < c->cutoff_m3h) ? 0.0 : q_calc;
    const double nf = meter_normal_factor(p_abs, t_k);
    const double q_h3 = q * 3600.0;

    m->last_rho = rho;
    m->last_t_k = t_k;
    m->last_flow_m3h = q_h3;
    m->last_flow_nm3h = q_h3 * nf;
    m->last_nf = nf;

    /* 4절: 사용량 = Σ Qₙ × Δt — 컷오프 아래는 잡음으로 보고 0 */
    double dv = (q_evt < c->cutoff_m3h) ? 0.0 : q_calc * dt;
    double dvn = dv * nf;
    if (!isfinite(dv) || !isfinite(dvn)) {
        dv = dvn = 0.0;                     /* 누적에는 유한한 값만 (12/17 검수) */
    }
    m->total_m3 += dv;
    m->total_nm3 += dvn;

    evt_step(m, q_evt, dv, dvn, dt);
    depl_step(m, s->pg_pa, q_evt, dv, dvn, dt);

    /* 1분 누적 (시간 가중 평균) — 차압은 센서별로 그 센서가 읽힌 시간만 */
    m->m_s += dt;
    if (h_ok) {
        m->m_dp += dp_h * dt;
        m->m_dp_s += dt;
    }
    if (d_ok) {
        m->m_dp2 += dp_d * dt;
        m->m_dp2_s += dt;
    }
    if (h_in) {
        m->m_h_in_s += dt;
    }
    if (d_in) {
        m->m_d_in_s += dt;
    }
    if (h_in && d_in) {
        m->m_pair_s += dt;
        m->m_pair_h += dp_h * dt;
        m->m_pair_d += dp_d * dt;
    }
    m->m_pg += s->pg_pa * dt;
    m->m_t += s->t_gas_c * dt;
    m->m_patm += s->patm_pa * dt;
    m->m_m3 += dv;
    m->m_nm3 += dvn;
    if (m->evt_active) {            /* 분 단위 '흐름 있음' = 사용 이벤트 중 (잡음으로 잠깐 튄 건 안 침) */
        m->m_flowing = true;
    }
    if (m->depl_latched) {
        m->m_depl = true;
    }
    if ((h_ok && fabs(s->dp_raw_pa) > 0.95 * c->dp_full_scale_pa) || s->pg_pa > 0.95 * c->pg_full_scale_pa) {
        m->m_oor = true;
    }

    /* 8절: 누설 B 는 30분 평균 차압 — 차압을 먼저 평균, 유량은 나중. 쓸 센서가 없던 읽기는 뺌 */
    if (w_h + w_d > 0.0) {
        m->lw_dp_acc += dp * dt;
        m->lw_s += dt;
        m->lw_w_h += w_h * dt;
        m->lw_w_d += w_d * dt;
    }
}

/* ---------- 1분마다 ---------- */

void meter_minute(meter_t *m, meter_minute_t *out)
{
    const meter_cfg_t *c = &m->cfg;
    meter_minute_t r;
    memset(&r, 0, sizeof(r));
    r.minute = m->minute_index;
    r.secs = m->m_s;
    r.dp_hsc_pa = m->m_dp_s > 0.0 ? m->m_dp / m->m_dp_s : NAN;
    r.dp_sdp_pa = m->m_dp2_s > 0.0 ? m->m_dp2 / m->m_dp2_s : NAN;
    if (m->m_s > 0.0) {
        r.dp_mean_pa = r.dp_hsc_pa;         /* 보고의 차압 칸 = HSC 평균 그대로 (이 분에 HSC 가 한 번도 안 읽혔으면 NAN → 보고에 0 + '잘림') */
        r.pg_mean_pa = m->m_pg / m->m_s;
        r.t_mean_c = m->m_t / m->m_s;
        r.patm_mean_pa = m->m_patm / m->m_s;
        r.flow_m3h = m->m_m3 / m->m_s * 3600.0;
        r.flow_nm3h = m->m_nm3 / m->m_s * 3600.0;
    }
    r.flowing = m->m_flowing;
    r.out_of_range = m->m_oor;
    r.depleted = m->m_depl;

    /* 6절: P_idle 용 — 흐름 없던 분의 정압만 */
    m->idle_pg[m->idle_head] = r.pg_mean_pa;
    m->idle_ok[m->idle_head] = (m->m_s > 0.0) && !r.flowing;
    m->idle_head = (uint16_t)((m->idle_head + 1u) % METER_IDLE_SLOTS);

    /* 7절: 방출 분 — ① 정압 ≥ 기준 − δ  ② 이 분과 그 앞 10분의 1분 평균 정압이 (최대 − 최소) 10 Pa 미만  ③ 유량 0
     *   기준 = P_vent(명령 03 으로 넣음) 또는, 안 넣었으면 최근 24시간 1분 평균 정압의 최댓값(스스로 배움 — 그때는
     *   ④ 평탄 구간 시작 30분 앞의 흐름 없던 분보다 δ 넘게 높아야 함). 12/17 유섭님
     * (1초 압력 흔들림은 보조 조건이라 아직 안 넣음 — 센서 잡음을 벤치에서 잰 뒤) */
    if (m->m_s > 0.0) {
        bool venting = false;
        const double pg = r.pg_mean_pa;
        double p_ref = c->vent_p_pa;
        if (c->vent_learn) {
            p_ref = pg;
            if (m->vmax_cur_n > 0u && (double)m->vmax_cur > p_ref) {
                p_ref = (double)m->vmax_cur;
            }
            for (uint16_t k = 0; k < m->vmax_n; k++) {
                const double v = (double)m->vmax[(m->vmax_head + METER_VMAX_SLOTS - 1u - k) % METER_VMAX_SLOTS];
                if (v > p_ref) {
                    p_ref = v;
                }
            }
        }
        if (p_ref > 0.0 && m->flat_n >= c->vent_flat_min) {
            const double delta = fmax(c->vent_delta_min_pa, c->vent_delta_frac * p_ref);
            const bool high = pg >= p_ref - delta;
            double lo = pg, hi = pg;
            for (uint16_t k = 1; k <= c->vent_flat_min; k++) {      /* k 분 전 (flat_pg[head] 가 이 분 자리) */
                const double v = m->flat_pg[(m->flat_head + METER_FLAT_SLOTS - k) % METER_FLAT_SLOTS];
                lo = v < lo ? v : lo;
                hi = v > hi ? v : hi;
            }
            const bool flat = hi - lo < c->vent_flat_pa;
            const bool no_flow = !r.flowing && r.flow_m3h < c->event_end_m3h;
            bool rise = true;
            if (c->vent_learn) {
                if (high && flat) {
                    if (!m->plat_on) {
                        /* 평탄 구간에 막 들어섬(구간 시작 = vent_flat_min 분 전): 그 vent_rise_min 분 앞에서 가장 가까운 '흐름 없던 분' 과 견줌.
                         * 조리 중엔 흐름 때문에 정압이 내려가 있어, 조리가 끝나 제자리로 돌아온 것을 '올라옴' 으로 보지 않게 */
                        m->plat_on = true;
                        m->plat_rise = false;
                        for (uint16_t k = (uint16_t)(c->vent_flat_min + c->vent_rise_min); k <= m->flat_n && k < METER_FLAT_SLOTS; k++) {
                            const uint16_t i = (uint16_t)((m->flat_head + METER_FLAT_SLOTS - k) % METER_FLAT_SLOTS);
                            if (!m->flat_fl[i]) {
                                m->plat_rise = pg - m->flat_pg[i] > delta;
                                break;
                            }
                        }
                    }
                } else {
                    m->plat_on = false;
                }
                rise = m->plat_on && m->plat_rise;
            }
            venting = high && flat && no_flow && rise;
        }
        r.venting = venting;
        if (venting) {
            m->vent_minutes++;
        }
        if (venting) {
            if (!m->vent_on) {
                m->vent_on = true;
                m->vent_start_clk = m->minute_clk;
                m->vent_m3 = m->vent_nm3 = 0.0;
            }
            m->vent_m3 += m->m_m3;
            m->vent_nm3 += m->m_nm3;
        }
        /* flat_pg[head] = 지금 분, head 를 하나 밀면 k 칸 뒤가 k 분 전 */
        m->flat_pg[m->flat_head] = pg;
        m->flat_fl[m->flat_head] = r.flowing;
        m->flat_head = (uint16_t)((m->flat_head + 1u) % METER_FLAT_SLOTS);
        if (m->flat_n < METER_FLAT_SLOTS) {
            m->flat_n++;
        }
        /* 24시간 최댓값 (배우기): 10분 칸마다 가장 큰 1분 평균 */
        if (m->vmax_cur_n == 0u || (float)pg > m->vmax_cur) {
            m->vmax_cur = (float)pg;
        }
        if (++m->vmax_cur_n >= METER_VMAX_MIN) {
            m->vmax[m->vmax_head] = m->vmax_cur;
            m->vmax_head = (uint16_t)((m->vmax_head + 1u) % METER_VMAX_SLOTS);
            if (m->vmax_n < METER_VMAX_SLOTS) {
                m->vmax_n++;
            }
            m->vmax_cur_n = 0u;
        }
    }

    if (m->vent_on && !r.venting) {
        /* 방출 덩어리 끝 = 이 분(방출 아님)의 앞 경계 */
        m->vent_on = false;
        ev_push(m, METER_EV_VENT, m->vent_start_clk, m->minute_clk - m->vent_start_clk, m->vent_nm3, m->vent_m3);
    }

    /* 8절: 누설 B — 조리가 없는 30분 구간의 평균 차압이 문턱을 넘는 구간이 4개 이어지면 판정.
     * 조리가 끼인 구간은 판정하지 않고 연속을 끊음(밤 누설을 보는 용도라 보수적으로). */
    if (r.flowing) {
        m->lw_valid = false;
    }
    m->lw_minutes++;
    if (m->lw_minutes >= c->leak_window_min) {
        if (m->lw_valid && m->lw_s > 0.0) {
            const double dp_avg = m->lw_dp_acc / m->lw_s;
            if (dp_avg >= c->leak_dp_min_pa) {
                m->leak_streak++;
                /* 평균한 그 차압으로, 그 차압을 낸 센서의 C 로 (둘이 섞였으면 쓰인 몫대로) — HSC 만이면 전과 같은 식 */
                const double c_hsc = c->c_re_a > 0.0 ? meter_discharge_c(c, dp_avg, m->last_rho, m->last_t_k, NULL) : c->discharge_c_low;
                const double c_sdp = c->sdp_c_re_a > 0.0 ? meter_discharge_c_sdp(c, dp_avg, m->last_rho, m->last_t_k, NULL)
                                                         : c->discharge_c_low;
                const double c_leak = !(m->lw_w_d > 0.0) ? c_hsc
                                      : !(m->lw_w_h > 0.0) ? c_sdp
                                      : (m->lw_w_h * c_hsc + m->lw_w_d * c_sdp) / (m->lw_w_h + m->lw_w_d);
                m->leak_flow_m3h = 3600.0 * meter_flow_m3s(dp_avg, m->last_rho, c_leak, c->throat_d_m, c->inlet_d_m);
                if (m->leak_streak == 1u) {
                    m->leak_run_clk = m->lw_start_clk;      /* 새 연속: 이 구간 앞이 시작 */
                    m->leak_run_m3 = m->leak_run_nm3 = m->leak_run_s = 0.0;
                }
                const double v = m->leak_flow_m3h * m->lw_s / 3600.0;
                m->leak_run_m3 += v;
                m->leak_run_nm3 += v * m->last_nf;
                m->leak_run_s += m->lw_s;
            } else {
                m->leak_streak = 0;
            }
        } else {
            m->leak_streak = 0;
        }
        const bool was_leak = m->leak_active;
        m->leak_active = m->leak_streak >= c->leak_windows;
        if (m->leak_active && !was_leak) {
            m->leaks++;
        }
        if (was_leak && !m->leak_active) {
            /* 끝 = 이 구간(문턱 못 넘음 · 조리 낌)의 앞. 부피 = 잰 구간 평균 유량 × 전체 길이 (다시 켜지지 않았으면 합 그대로) */
            const double dur = m->lw_start_clk - m->leak_run_clk;
            const double k = m->leak_run_s > 0.0 ? dur / m->leak_run_s : NAN;
            ev_push(m, METER_EV_LEAK, m->leak_run_clk, dur, m->leak_run_nm3 * k, m->leak_run_m3 * k);
        }
        if (!m->leak_active && m->leak_streak == 0) {
            m->leak_flow_m3h = 0.0;
        }
        m->lw_dp_acc = 0.0;
        m->lw_s = 0.0;
        m->lw_w_h = m->lw_w_d = 0.0;
        m->lw_minutes = 0;
        m->lw_valid = true;
        m->lw_start_clk = m->clock_s;
    }

    /* 두 차압 센서 견주기 (12/17, meter_cfg_t sens_*) — 읽기가 하나도 없던 분은 셈을 그대로 둠 */
    const bool any = m->m_s > 0.0 || m->m_miss > 0u;
    if (any) {
        m->last_dp_hsc = r.dp_hsc_pa;
        m->last_dp_sdp = r.dp_sdp_pa;
        bool mism = false;
        if (m->m_pair_s > 0.0 && m->m_pair_s >= c->sens_pair_min_s) {
            const double mh = m->m_pair_h / m->m_pair_s, md = m->m_pair_d / m->m_pair_s;
            mism = fabs(mh - md) > fmax(c->sens_mm_abs_pa, c->sens_mm_frac * fabs(0.5 * (mh + md)));
        }
        if (mism) {
            m->mm_ok = 0;
            m->mm_streak = (uint8_t)(m->mm_streak < 255u ? m->mm_streak + 1u : 255u);
        } else {
            m->mm_streak = 0;
            m->mm_ok = (uint8_t)(m->mm_ok < 255u ? m->mm_ok + 1u : 255u);
        }
        if (!m->mm_on && m->mm_streak >= c->sens_minutes) {
            m->mm_on = true;
            m->mm_count++;
        } else if (m->mm_on && m->mm_ok >= c->sens_minutes) {
            m->mm_on = false;
        }
        if (m->m_h_in_s > 0.0 || m->m_d_in_s > 0.0) {
            m->bad_streak = 0;
            m->bad_ok = (uint8_t)(m->bad_ok < 255u ? m->bad_ok + 1u : 255u);
        } else {
            m->bad_ok = 0;
            m->bad_streak = (uint8_t)(m->bad_streak < 255u ? m->bad_streak + 1u : 255u);
            m->bad_why = (uint8_t)((m->m_dp_s > 0.0 ? METER_BAD_HSC_RANGE : METER_BAD_HSC_READ) |
                                   (m->m_dp2_s > 0.0 ? METER_BAD_SDP_RANGE : METER_BAD_SDP_READ));
        }
        if (!m->bad_on && m->bad_streak >= c->sens_minutes) {
            m->bad_on = true;
            m->bad_count++;
        } else if (m->bad_on && m->bad_ok >= c->sens_minutes) {
            m->bad_on = false;
        }
    }
    r.sens_mismatch = m->mm_on;
    r.sens_bad = m->bad_on;

    /* 다음 분 준비 */
    m->minute_index++;
    m->m_s = m->m_dp = m->m_pg = m->m_t = m->m_patm = m->m_m3 = m->m_nm3 = 0.0;
    m->m_dp_s = m->m_dp2 = m->m_dp2_s = m->m_h_in_s = m->m_d_in_s = 0.0;
    m->m_pair_s = m->m_pair_h = m->m_pair_d = 0.0;
    m->m_miss = 0u;
    m->m_flowing = m->evt_active;
    m->m_oor = false;
    m->m_depl = m->depl_latched;
    m->minute_clk = m->clock_s;

    if (out != NULL) {
        *out = r;
    }
}
