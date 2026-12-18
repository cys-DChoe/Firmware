/* 계산 모듈 맥 시험 — 계산식 문서의 예제 값과 대조
 * 실행: ./tests/host/run.sh
 */
#include <math.h>
#include <stdio.h>
#include "meter.h"

static int fails = 0, checks = 0;

static void near(const char *what, double got, double want, double tol)
{
    checks++;
    const bool ok = fabs(got - want) <= tol;
    if (!ok) {
        fails++;
    }
    printf("  %s %-46s %12.6g  (기대 %g ± %g)\n", ok ? "ok  " : "FAIL", what, got, want, tol);
}

static void is_true(const char *what, bool v)
{
    checks++;
    if (!v) {
        fails++;
    }
    printf("  %s %s\n", v ? "ok  " : "FAIL", what);
}

/* 계산식 문서 예제 설정: 기본 설정에서 벤투리만 예제 값(dₜ 4.62 / D 25 mm · C 0.97 고정)으로. 보드 기본은 11/24 부터 벤치 벤투리 + C(Re) */
static void ex_cfg(meter_cfg_t *c)
{
    meter_default_cfg(c);
    c->throat_d_m = 4.62e-3;
    c->inlet_d_m = 25.0e-3;
    c->c_re_a = 0.0;
}

/* 예제 1 · 2 조건: Kisii 고도 1,700 m · 정압 300 Pa · 22 °C · dₜ 4.62 / D 25 mm · C 0.97 */
static meter_sample_t ex_sample(double dp, double pg)
{
    meter_sample_t s = {.dp_raw_pa = dp, .pg_pa = pg, .t_gas_c = 22.0, .patm_pa = meter_patm_from_altitude(1700.0)};
    return s;
}

/* 판정 시험을 돌릴 설정 — 처음엔 계산식 문서 예제 벤투리, 다음엔 보드 기본(벤치 벤투리 + C(Re)) (11/24 검수 4번) */
static void (*g_cfg)(meter_cfg_t *c) = ex_cfg;
static bool g_ex = true;

/* 그 설정 · 예제 조건에서 원하는 실제 유량(m³/h)을 내는 차압 — C(Re) 면 C 가 차압 따라 바뀌어 반으로 나눠 찾음 */
static double flow_at(const meter_cfg_t *c, double dp, double pg)
{
    const meter_sample_t s = ex_sample(dp, pg);
    const double t_k = 22.0 + METER_T_STD_K;
    const double rho = meter_gas_density(s.patm_pa + pg, t_k, c->gas_molar_kg_mol);
    const double cd = meter_discharge_c(c, dp, rho, t_k, NULL);
    return 3600.0 * meter_flow_m3s(dp, rho, cd, c->throat_d_m, c->inlet_d_m);
}

static double dp_for_flow(const meter_cfg_t *c, double q_m3h, double pg)
{
    double lo = 0.0, hi = 5000.0;               /* 유량은 차압 따라 늘기만 함 (C(Re) 도 Re 따라 늘기만) */
    for (int i = 0; i < 100; i++) {
        const double mid = 0.5 * (lo + hi);
        if (flow_at(c, mid, pg) < q_m3h) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return 0.5 * (lo + hi);
}

static void run(meter_t *m, double dp, double pg, double secs, double dt, uint32_t *sec_clock)
{
    const meter_sample_t s = ex_sample(dp, pg);
    for (double t = 0.0; t < secs - 1e-9; t += dt) {
        meter_step(m, &s, dt);
        *sec_clock += (uint32_t)dt;
        if (*sec_clock % 60u == 0u) {
            meter_minute(m, NULL);
        }
    }
}

static void test_flow_examples(void)
{
    printf("예제 1 · 2: 유량과 표준상태 (2 · 3절)\n");
    meter_cfg_t c;
    ex_cfg(&c);
    near("평균 분자량 kg/mol", c.gas_molar_kg_mol, 0.02723, 0.00001);

    const meter_sample_t s = ex_sample(32.4, 300.0);
    const double t_k = 22.0 + METER_T_STD_K;
    const double p_abs = s.patm_pa + s.pg_pa;
    const double rho = meter_gas_density(p_abs, t_k, c.gas_molar_kg_mol);
    const double area = M_PI * c.throat_d_m * c.throat_d_m / 4.0;
    const double beta = c.throat_d_m / c.inlet_d_m;
    near("③ 목 넓이 Aₜ m²", area, 0.00001676, 0.00000001);
    near("④ 속력 √(2ΔP/ρ) m/s", sqrt(2.0 * 32.4 / rho), 8.40, 0.01);
    near("⑤ √(1 − β⁴)", sqrt(1.0 - pow(beta, 4)), 0.9994, 0.0001);

    const double q = meter_flow_m3s(32.4, rho, c.discharge_c, c.throat_d_m, c.inlet_d_m);
    near("① 유량 m³/s", q, 0.000137, 0.0000005);
    near("유량 m³/h (예제 1: 0.49)", q * 3600.0, 0.49, 0.005);

    const double nf = meter_normal_factor(p_abs, t_k);
    near("기압 비율 (Kisii 0.817)", p_abs / METER_P_STD_PA, 0.817, 0.002);
    near("온도 비율 (22 °C 0.926)", METER_T_STD_K / t_k, 0.926, 0.001);
    near("표준 유량 Nm³/h (예제 2: 0.37)", q * 3600.0 * nf, 0.37, 0.005);
    near("표준상태로 줄어드는 비율 (약 24 %)", 1.0 - nf, 0.24, 0.01);

    printf("영점 오차가 유량에 주는 영향 (5절 표)\n");
    const double e32 = meter_flow_m3s(32.6, rho, 1, 1e-3, 1) / meter_flow_m3s(32.4, rho, 1, 1e-3, 1) - 1.0;
    const double e16 = meter_flow_m3s(1.8, rho, 1, 1e-3, 1) / meter_flow_m3s(1.6, rho, 1, 1e-3, 1) - 1.0;
    near("32.4 Pa 에 +0.2 Pa → +0.3 %", e32 * 100.0, 0.3, 0.05);
    near("1.6 Pa 에 +0.2 Pa → +6.1 %", e16 * 100.0, 6.1, 0.05);

    printf("영점 Z 빼기 (ΔP = ΔP_raw − Z)\n");
    meter_t m;
    meter_init(&m, &c);
    meter_set_zero(&m, 0.2);
    meter_sample_t raw = ex_sample(32.6, 300.0);
    meter_step(&m, &raw, 1.0);
    near("영점 0.2 를 빼면 예제 1 유량", m.last_flow_m3h, q * 3600.0, 1e-9);
}

static bool is_true_quiet_ok;

static void test_event_example3(void)
{
    printf("예제 3: 68분 · 0.45 m³/h 조리 → 0.51 m³ (4절)\n");
    meter_cfg_t c;
    g_cfg(&c);
    meter_t m;
    meter_init(&m, &c);
    uint32_t clk = 0;
    const double dp = dp_for_flow(&c, 0.45, 300.0);
    run(&m, 0.0, 300.0, 120, 10, &clk);         /* 평소: 10 s 마다 */
    run(&m, dp, 300.0, 68 * 60, 1, &clk);        /* 조리: 1 s 마다 */
    run(&m, 0.0, 300.0, 300, 1, &clk);
    is_true("이벤트 1회", m.events.count == 1);
    near("이벤트 부피 m³ (0.45 × 68 ÷ 60)", m.events.last_volume_m3, 0.51, 0.001);
    near("이벤트 시간 s (68분)", m.events.last_duration_s, 68 * 60, 1.0);
    near("누적 사용량 m³", m.total_m3, 0.51, 0.001);
    is_true("표준 부피가 실제보다 작음(고도 · 온도)", m.events.last_volume_nm3 < m.events.last_volume_m3);
    is_true("조리 끝난 뒤 흐름 없음", !meter_is_flowing(&m));

    printf("짧은 흐름(20 s)은 이벤트가 아님 (시작은 30 s 이상)\n");
    meter_init(&m, &c);
    clk = 0;
    run(&m, dp, 300.0, 20, 1, &clk);
    run(&m, 0.0, 300.0, 120, 1, &clk);
    is_true("이벤트 0회", m.events.count == 0 && !m.evt_active);
    near("그래도 사용량은 더함", m.total_m3, 0.45 * 20 / 3600.0, 1e-6);

    printf("측정 간격이 1 s 든 10 s 든 같은 사용량\n");
    meter_t a, b;
    meter_init(&a, &c);
    meter_init(&b, &c);
    uint32_t ca = 0, cb = 0;
    run(&a, dp, 300.0, 600, 1, &ca);
    run(&b, dp, 300.0, 600, 10, &cb);
    near("1 s 와 10 s 의 누적 차이 m³", a.total_m3 - b.total_m3, 0.0, 1e-12);

    /* 12/17 PCB3_3 실물: 조리가 끝난 뒤 HSC 차압이 0 둘레에서 흔들리는데, 1 s 값이 끝 문턱(0.03 m³/h)은 가끔 넘고 컷오프(0.05)는 안 넘음.
     * 12/17 검수 뒤: 조리 끝 판정은 옛 판처럼 자르기 전 유량으로 (HSC 만 읽히는 PCB3_2 가 옛 판과 똑같게) —
     * 센서가 둘인 판(PCB3_3)은 한쪽만 보는 흐름을 안 치므로 SDP810 이 조용하면 조리가 끝남 */
    printf("조리 뒤 HSC 잡음(끝 문턱 0.03 과 컷오프 0.05 사이로 가끔 튐): 보이는 유량 0 · 안 셈 · SDP810 이 조용하면 조리가 끝남\n");
    const double dp_noise = dp_for_flow(&c, 0.04, 300.0);
    for (int two = 0; two < 2; two++) {
        meter_init(&m, &c);
        meter_sample_t s = ex_sample(dp, 300.0);
        s.dp2_ok = two != 0;
        s.dp2_pa = dp;
        for (int i = 0; i < 600; i++) {
            meter_step(&m, &s, 1.0);
        }
        is_true(two ? "조리 중 (센서 둘)" : "조리 중 (HSC 만)", m.evt_active && meter_is_flowing(&m));
        const double tot_n = m.total_m3;
        is_true_quiet_ok = true;
        for (int i = 0; i < 300; i++) {
            s.dp_raw_pa = (i % 10 == 0) ? dp_noise : 0.0;   /* 10 s 에 한 번 HSC 만 0.04 m³/h 로 튐 */
            s.dp2_pa = 0.0;
            meter_step(&m, &s, 1.0);
            is_true_quiet_ok = is_true_quiet_ok && m.last_flow_m3h == 0.0;
        }
        is_true("컷오프 아래 값은 유량 0 으로 보임", is_true_quiet_ok);
        near("잡음은 사용량에 안 더함", m.total_m3 - tot_n, 0.0, 1e-12);
        if (two) {
            is_true("센서 둘: 조리 끝남 · 흐름 없음", m.events.count == 1 && !m.evt_active && !meter_is_flowing(&m));
        } else {
            is_true("HSC 만: 옛 판 그대로 — 0.03 을 넘는 값이 60 s 안에 또 오면 조리가 이어짐", m.events.count == 0 && m.evt_active);
        }
    }
}

static void test_depletion_example4(void)
{
    printf("예제 4: 고갈 — P_idle 250 Pa, 조리 중 60 Pa · 0.15 m³/h 로 2분 (6절)\n");
    meter_cfg_t c;
    g_cfg(&c);
    meter_t m;
    meter_init(&m, &c);
    uint32_t clk = 0;
    run(&m, 0.0, 250.0, 125 * 60, 10, &clk);                 /* 흐름 없는 2시간 → P_idle 250 */
    run(&m, dp_for_flow(&c, 0.45, 250.0), 250.0, 10 * 60, 1, &clk);
    run(&m, dp_for_flow(&c, 0.15, 60.0), 60.0, 120, 1, &clk);
    is_true("고갈 1회", m.depletions == 1);

    printf("60 s 안 되면 고갈 아님\n");
    meter_init(&m, &c);
    clk = 0;
    run(&m, 0.0, 250.0, 125 * 60, 10, &clk);
    run(&m, dp_for_flow(&c, 0.45, 250.0), 250.0, 10 * 60, 1, &clk);
    run(&m, dp_for_flow(&c, 0.15, 60.0), 60.0, 50, 1, &clk);
    run(&m, dp_for_flow(&c, 0.45, 250.0), 250.0, 60, 1, &clk);
    is_true("고갈 0회", m.depletions == 0);

    printf("압력만 떨어지고 유량은 그대로면 고갈 아님\n");
    meter_init(&m, &c);
    clk = 0;
    run(&m, 0.0, 250.0, 125 * 60, 10, &clk);
    run(&m, dp_for_flow(&c, 0.45, 250.0), 250.0, 10 * 60, 1, &clk);
    run(&m, dp_for_flow(&c, 0.45, 60.0), 60.0, 120, 1, &clk);
    is_true("고갈 0회", m.depletions == 0);
}

static void test_vent(void)
{
    printf("방출 시간: 물트랩 20 cm → P_vent 1,962 Pa (7절)\n");
    meter_cfg_t c;
    g_cfg(&c);
    near("P_vent Pa", c.vent_p_pa, 1962.0, 0.01);
    meter_t m;
    meter_init(&m, &c);
    uint32_t clk = 0;
    run(&m, 0.0, 1960.0, 20 * 60, 10, &clk);        /* 20분 동안 1,960 Pa 에 붙어 있음 */
    is_true("10분 비교가 쌓인 뒤 11분째부터 셈 → 10분", m.vent_minutes == 10);

    printf("압력이 계속 오르는 중이면 방출 아님(평탄 조건)\n");
    meter_init(&m, &c);
    clk = 0;
    for (int k = 0; k < 20; k++) {
        run(&m, 0.0, 1880.0 + 10.0 * k, 60, 10, &clk);
    }
    is_true("방출 0분", m.vent_minutes == 0);

    printf("방출 높이보다 한참 낮으면 방출 아님\n");
    meter_init(&m, &c);
    clk = 0;
    run(&m, 0.0, 1500.0, 20 * 60, 10, &clk);
    is_true("방출 0분", m.vent_minutes == 0);
}

static void test_leak_example6(void)
{
    printf("예제 6: 누설 B — 30분 평균 차압 0.4 Pa 가 2시간 → 약 55 L/h (8절)\n");
    meter_cfg_t c;
    g_cfg(&c);
    meter_t m;
    meter_init(&m, &c);
    uint32_t clk = 0;
    /* 1초 값은 잡음으로 −0.1 / +0.9 Pa 를 오가고 평균만 0.4 Pa */
    for (int k = 0; k < 3 * 30 * 60; k++) {
        const meter_sample_t s = ex_sample((k & 1) ? 0.9 : -0.1, 300.0);
        meter_step(&m, &s, 1.0);
        if (++clk % 60u == 0u) {
            meter_minute(&m, NULL);
        }
    }
    is_true("90분(구간 3개)으로는 아직 아님", !m.leak_active);
    for (int k = 0; k < 30 * 60; k++) {
        const meter_sample_t s = ex_sample((k & 1) ? 0.9 : -0.1, 300.0);
        meter_step(&m, &s, 1.0);
        if (++clk % 60u == 0u) {
            meter_minute(&m, NULL);
        }
    }
    is_true("120분(구간 4개)이면 누설 판정", m.leak_active);
    if (g_ex) {
        near("누설 유량 m³/h (약 55 L/h)", m.leak_flow_m3h, 0.0544, 0.002);
    } else {
        near("누설 유량 m³/h = 0.4 Pa 를 이 벤투리 · C(Re) 로 (예제 조건)", m.leak_flow_m3h, flow_at(&c, 0.4, 300.0), 1e-9);
    }
    is_true("잡음으로는 사용 이벤트가 안 생김", m.events.count == 0 && !m.evt_active);

    printf("중간에 조리가 끼면 연속이 끊김\n");
    meter_init(&m, &c);
    clk = 0;
    run(&m, 0.4, 300.0, 60 * 60, 1, &clk);
    run(&m, dp_for_flow(&c, 0.45, 300.0), 300.0, 5 * 60, 1, &clk);
    run(&m, 0.4, 300.0, 85 * 60, 1, &clk);
    is_true("누설 아님(연속 4구간이 안 됨)", !m.leak_active);
}

static void test_minute_summary(void)
{
    printf("1분 요약\n");
    meter_cfg_t c;
    ex_cfg(&c);
    meter_t m;
    meter_init(&m, &c);
    const meter_sample_t s = ex_sample(32.4, 300.0);
    for (int k = 0; k < 60; k++) {
        meter_step(&m, &s, 1.0);
    }
    meter_minute_t r;
    meter_minute(&m, &r);
    near("1분 평균 유량 m³/h", r.flow_m3h, 0.49, 0.005);
    near("1분 평균 표준 유량 Nm³/h", r.flow_nm3h, 0.37, 0.005);
    near("평균 차압 Pa", r.dp_mean_pa, 32.4, 1e-9);
    near("측정 시간 s", r.secs, 60.0, 1e-9);
    is_true("조리 중으로 표시", r.flowing);
}

static void test_cutoff(void)
{
    printf("잡음 컷오프 (11/17 결정: 0.05 m³/h 아래는 사용량에 안 더함)\n");
    meter_cfg_t c;
    g_cfg(&c);
    meter_t m;
    meter_init(&m, &c);
    /* 영점 근처 잡음: 0 · +1칸 · +2칸(0.306 Pa) 을 하루 동안 번갈아 */
    const double noise[3] = {0.0, 0.153, 0.306};
    for (int k = 0; k < 86400; k++) {
        const meter_sample_t s = ex_sample(noise[k % 3], 300.0);
        meter_step(&m, &s, 1.0);
        if ((k + 1) % 60 == 0) {
            meter_minute(&m, NULL);
        }
    }
    near("잡음 하루 → 사용량 m³", m.total_m3, 0.0, 1e-12);
    is_true("잡음으로 이벤트 안 생김", m.events.count == 0u && !m.evt_active);

    meter_init(&m, &c);
    uint32_t clk = 0;
    run(&m, dp_for_flow(&c, 0.06, 300.0), 300.0, 3600.0, 1.0, &clk);
    near("0.06 m³/h 한 시간 → 0.06 m³ (그대로 셈)", m.total_m3, 0.06, 0.0005);

    meter_init(&m, &c);
    clk = 0;
    const double dp_lo = dp_for_flow(&c, 0.048, 300.0);
    run(&m, dp_lo, 300.0, 3.0 * 3600.0, 1.0, &clk);
    near("0.048 m³/h 세 시간 → 0 (컷오프 아래)", m.total_m3, 0.0, 1e-12);
    is_true("그래도 누설 B 는 자르기 전 차압으로 잡힘", dp_lo >= c.leak_dp_min_pa && m.leak_active);
    printf("       (0.048 m³/h = 차압 %.3f Pa, 누설 문턱 %.2f Pa)\n", dp_lo, c.leak_dp_min_pa);
}

/* C(Re) — 벤치 서버 venturi.py flow(sensor="hsc") 와 같은 값이 나오는지 (공기 · 11/20 HSC 식, 값은 11/24 venturi.py 로 냄) */
static void test_c_re(void)
{
    printf("유출계수 C(Re) — 벤치 서버 venturi.py 와 대조 (공기)\n");
    meter_cfg_t c;
    meter_default_cfg(&c);
    is_true("보드 기본: 목 4 · 입구 16 mm · HSC 식 a 0.97739 · b -158.91 · Re 1725 아래 고정",
       c.throat_d_m == 4.0e-3 && c.inlet_d_m == 16.0e-3 && c.c_re_a == 0.97739 && c.c_re_b == -158.91 && c.c_re_min == 1725.0);
    near("바이오가스 점성 20 °C (Wilke)", meter_gas_viscosity(&c, 293.15), 1.318e-5, 1e-9);
    c.gas_molar_kg_mol = 0.028965;                 /* 벤치와 같은 공기 */
    c.visc_20c_pa_s = 1.813322120356043e-05;       /* venturi.py air_viscosity(20 °C) — 같은 Sutherland 식 */
    c.visc_sutherland_k = 110.4;
    near("공기 점성 25 °C = venturi.py 1.8371e-5", meter_gas_viscosity(&c, 298.15), 1.8371493734583915e-05, 1e-12);
    const struct { double dp, pg, t, pa, q, cd; } v[] = {
        {2.0, 0.0, 25.0, 101325.0, 0.07375551352164668, 0.8852682608695652},   /* Re 460 → 1725 끝 값 */
        {50.0, 0.0, 25.0, 101325.0, 0.3784033146295517, 0.908375328852034},
        {200.0, 300.0, 20.0, 101325.0, 0.7784377499553243, 0.9436669002577881},
        {600.0, 0.0, 30.0, 100000.0, 1.401587150641506, 0.9569080258557542},
    };
    for (unsigned i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
        const double t_k = v[i].t + METER_T_STD_K;
        const double rho = meter_gas_density(v[i].pa + v[i].pg, t_k, c.gas_molar_kg_mol);
        const double cd = meter_discharge_c(&c, v[i].dp, rho, t_k, NULL);
        char what[80];
        snprintf(what, sizeof(what), "차압 %.0f Pa: C", v[i].dp);
        near(what, cd, v[i].cd, 2e-6);
        snprintf(what, sizeof(what), "차압 %.0f Pa: 유량 m³/h", v[i].dp);
        near(what, 3600.0 * meter_flow_m3s(v[i].dp, rho, cd, c.throat_d_m, c.inlet_d_m), v[i].q, 2e-6);
    }
    c.c_re_a = 0.0;
    is_true("a 0 이면 고정 C 0.97", meter_discharge_c(&c, 50.0, 1.2, 298.15, NULL) == 0.97);
    c.c_re_a = 0.97739;
    c.c_re_b = -1000.0;                            /* 잘못 넣은 계수: Re 1725 에서 C = 0.40 */
    is_true("C 가 0.5 밑이면 고정 C 로 (검수 9번)", meter_discharge_c(&c, 2.0, 1.2, 298.15, NULL) == 0.97);
    c.c_re_b = 200.0;                              /* C = 1.09 */
    is_true("C 가 1.05 위여도 고정 C 로", meter_discharge_c(&c, 2.0, 1.2, 298.15, NULL) == 0.97);
}

/* HSC 영점 따라가기 (11/24) — 벤치 STM 펌웨어 방식, 보드는 10 s 간격 · τ 10분 */
static void test_zero_track(void)
{
    printf("HSC 영점을 SDP810 에 맞추기 (흐름 없을 때만)\n");
    meter_cfg_t c;
    ex_cfg(&c);
    near("기본 τ 600 s · 범위 ±1 Pa · 차이 ±5 Pa", c.zero_track_tau_s + c.zero_track_band_pa + c.zero_track_diff_pa, 606.0, 1e-12);
    meter_t m;
    meter_init(&m, &c);
    meter_set_zero(&m, 0.2);                      /* 버튼으로 잡은 영점 */
    meter_sample_t s = ex_sample(0.5, 300.0);     /* HSC 가 0.5 Pa 로 흘렀음 (온도) */
    s.dp2_ok = true;
    s.dp2_pa = 0.05;                              /* SDP810 은 흐름 없음 */
    meter_step(&m, &s, 10.0);
    near("10 s 한 번: 차이 0.25 × 10/600 만큼", m.zero_pa, 0.2 + 0.25 * 10.0 / 600.0, 1e-12);
    for (int i = 0; i < 179; i++) {
        meter_step(&m, &s, 10.0);
    }
    near("30분 뒤 차이 95 % 줄어듦 → 영점 ≈ 0.45 Pa", m.zero_pa, 0.45 - 0.25 * pow(1.0 - 10.0 / 600.0, 180), 1e-9);
    is_true("30분 = 1800 s 따라감", fabs(m.zero_track_s - 1800.0) < 1e-9);

    const double z0 = m.zero_pa;
    meter_sample_t f = s;
    f.dp2_pa = 3.0;                               /* SDP810 도 3 Pa — 흐르는 중 */
    f.dp_raw_pa = 3.6;
    meter_step(&m, &f, 10.0);
    is_true("SDP810 이 ±1 Pa 밖이면 안 움직임", m.zero_pa == z0);
    meter_sample_t d = s;
    d.dp_raw_pa = z0 + 6.0;                       /* HSC 만 6 Pa — 한쪽만 압력 */
    meter_step(&m, &d, 10.0);
    is_true("차이 ±5 Pa 밖이면 안 움직임", m.zero_pa == z0);
    meter_sample_t n = s;
    n.dp2_ok = false;                             /* PCB3_2 · 설정 04 00 */
    n.dp_raw_pa = 0.9;
    meter_step(&m, &n, 10.0);
    is_true("SDP810 값이 없으면 안 움직임", m.zero_pa == z0);
    m.evt_active = true;                          /* 조리 중 */
    meter_step(&m, &s, 10.0);
    is_true("조리 중엔 안 움직임", m.zero_pa == z0);
    m.evt_active = false;
    m.cfg.zero_track_tau_s = 0.0;
    meter_step(&m, &s, 10.0);
    is_true("τ 0 이면 끔", m.zero_pa == z0);
    m.cfg.zero_track_tau_s = 5.0;
    meter_step(&m, &s, 10.0);
    near("dt 가 τ 보다 길어도 한 번에 차이만큼만 (넘어가지 않음)", m.zero_pa, s.dp_raw_pa - s.dp2_pa, 1e-12);

    printf("영점 따라가기 한도 — 버튼 영점 ±1 Pa (검수 7번: 관이 빠지면 진짜 차압을 지우지 않게)\n");
    meter_set_zero(&m, 0.2);
    m.cfg.zero_track_tau_s = 600.0;
    /* 갑자기 큰 차압이 걸리면 조리(이벤트)로 잡혀 따라가기가 원래 멈춤. 한도가 막는 건 천천히 커지는 어긋남:
     * SDP810 관이 빠져 0 을 읽는데 진짜 차압이 6시간에 걸쳐 0 → 3 Pa 로 오름 (매 순간은 문턱 아래) */
    meter_sample_t leak = s;
    leak.dp2_pa = 0.0;
    const uint32_t h0 = m.zero_limit_hits;
    for (int i = 1; i <= 6 * 360; i++) {          /* 6시간, 10 s 마다 */
        leak.dp_raw_pa = 0.2 + 3.0 * i / (6.0 * 360.0);
        meter_step(&m, &leak, 10.0);
    }
    near("6시간 뒤 영점은 0.2 + 1.0 에서 멈춤", m.zero_pa, 1.2, 1e-12);
    is_true("한도에 닿은 횟수가 늘어남 (앱이 로그)", m.zero_limit_hits > h0);
    near("남은 차압 2 Pa 는 그대로 계산에 들어감", leak.dp_raw_pa - m.zero_pa, 2.0, 1e-9);
    meter_init(&m, &c);
    meter_set_zero(&m, 0.0);
    meter_sample_t neg = s;
    neg.dp2_pa = 0.0;
    for (int i = 1; i <= 6 * 360; i++) {
        neg.dp_raw_pa = -3.0 * i / (6.0 * 360.0);
        meter_step(&m, &neg, 10.0);
    }
    near("아래쪽도 −1 Pa 에서 멈춤", m.zero_pa, -1.0, 1e-12);
    meter_set_zero(&m, 0.5);
    is_true("버튼으로 다시 잡으면 기준이 바뀜", m.zero_pa == 0.5 && m.zero_base_pa == 0.5);
}

/* 0.4 Pa 평균(−0.1 / +0.9 Pa 번갈아) 차압을 secs 동안 1 s 마다 — 누설 B */
static void run_leak(meter_t *m, double secs, uint32_t *clk)
{
    for (int k = 0; k < (int)secs; k++) {
        const meter_sample_t s = ex_sample((k & 1) ? 0.9 : -0.1, 300.0);
        meter_step(m, &s, 1.0);
        if (++*clk % 60u == 0u) {
            meter_minute(m, NULL);
        }
    }
}

static bool pop_kind(meter_t *m, uint8_t kind, meter_ev_t *e)
{
    while (meter_event_pop(m, e)) {
        if (e->kind == kind) {
            return true;
        }
    }
    return false;
}

static void test_event_times(void)
{
    printf("이벤트 시작 · 끝 (12/1, 포트 9 기록용)\n");
    meter_cfg_t c;
    g_cfg(&c);
    meter_t m;
    meter_ev_t e;
    uint32_t clk = 0;
    meter_init(&m, &c);
    const double dp45 = dp_for_flow(&c, 0.45, 300.0);
    run(&m, 0.0, 300.0, 120, 10, &clk);
    run(&m, dp45, 300.0, 600, 1, &clk);
    run(&m, 0.0, 300.0, 59, 1, &clk);
    is_true("조리: 끝 확정(60 s) 전엔 안 나옴", m.evq_n == 0u);
    run(&m, 0.0, 300.0, 241, 1, &clk);
    is_true("조리 하나", meter_event_pop(&m, &e) && e.kind == METER_EV_COOK && m.evq_n == 0u);
    near("조리 시작 = 유량이 넘은 순간 (120 s)", e.start_clk, 120.0, 1e-6);
    near("조리 길이 = 떨어진 순간까지 (600 s)", e.dur_s, 600.0, 1e-6);
    near("조리 부피 = events.last_volume_m3", e.m3, m.events.last_volume_m3, 1e-12);
    near("조리 부피 m³ (0.45 × 10분)", e.m3, 0.075, 0.0005);
    near("표준 부피 = events.last_volume_nm3", e.nm3, m.events.last_volume_nm3, 1e-12);

    printf("고갈: 조건이 선 채 조리가 끝남 → 고갈 끝 = 조리 끝\n");
    meter_init(&m, &c);
    clk = 0;
    run(&m, 0.0, 250.0, 125 * 60, 10, &clk);                 /* P_idle 250 */
    run(&m, dp_for_flow(&c, 0.45, 250.0), 250.0, 10 * 60, 1, &clk);
    run(&m, dp_for_flow(&c, 0.15, 60.0), 60.0, 120, 1, &clk);  /* 7500 + 600 = 8100 부터 2분 */
    run(&m, 0.0, 60.0, 120, 1, &clk);                         /* 8220 에 꺼짐 → 8280 에 조리 끝 확정 */
    is_true("고갈 1회 · 조리 1회", m.depletions == 1u && m.events.count == 1u);
    meter_ev_t ec, ed;
    is_true("조리 · 고갈 기록 차례로", meter_event_pop(&m, &ec) && ec.kind == METER_EV_COOK &&
                                         meter_event_pop(&m, &ed) && ed.kind == METER_EV_DEPLETION && m.evq_n == 0u);
    near("조리 7500 s 부터 720 s", ec.start_clk + 1000.0 * ec.dur_s, 7500.0 + 1000.0 * 720.0, 1e-3);
    near("고갈 시작 = 조건이 처음 선 때 (8100 s)", ed.start_clk, 8100.0, 1e-6);
    near("고갈 끝 = 조리 끝 (8220 s)", ed.start_clk + ed.dur_s, 8220.0, 1e-6);
    near("고갈 부피 m³ (0.15 × 2분)", ed.m3, 0.005, 0.0002);

    printf("고갈: 조리 중 압력이 돌아옴 → 끝 = 조건이 선 마지막 읽기\n");
    meter_init(&m, &c);
    clk = 0;
    run(&m, 0.0, 250.0, 125 * 60, 10, &clk);
    run(&m, dp_for_flow(&c, 0.45, 250.0), 250.0, 10 * 60, 1, &clk);
    run(&m, dp_for_flow(&c, 0.15, 60.0), 60.0, 90, 1, &clk);
    run(&m, dp_for_flow(&c, 0.45, 250.0), 250.0, 60, 1, &clk);
    is_true("고갈 기록 하나 (조리는 아직 중)", pop_kind(&m, METER_EV_DEPLETION, &e) && m.evt_active && m.evq_n == 0u);
    near("8100 s 부터 90 s", e.start_clk + 1000.0 * e.dur_s, 8100.0 + 90000.0, 1e-3);
    run(&m, dp_for_flow(&c, 0.15, 60.0), 60.0, 50, 1, &clk);
    run(&m, dp_for_flow(&c, 0.45, 250.0), 250.0, 60, 1, &clk);
    is_true("60 s 안 된 조건은 기록 없음 (횟수와 같음)", m.evq_n == 0u && m.depletions == 1u);

    printf("방출: 이어진 방출 분 → 하나\n");
    meter_init(&m, &c);
    clk = 0;
    run(&m, 0.0, 1960.0, 20 * 60, 10, &clk);
    is_true("방출 중엔 안 나옴", m.vent_minutes == 10u && m.evq_n == 0u);
    run(&m, 0.0, 1500.0, 3 * 60, 10, &clk);
    is_true("방출 하나", meter_event_pop(&m, &e) && e.kind == METER_EV_VENT && m.evq_n == 0u);
    near("시작 = 첫 방출 분 앞 (600 s)", e.start_clk, 600.0, 1e-6);
    near("길이 = 방출 분 × 60 (600 s)", e.dur_s, 600.0, 1e-6);
    near("부피 0 (유량 0 조건)", e.m3, 0.0, 1e-12);

    printf("누설 B: 켜짐 → 꺼짐\n");
    meter_init(&m, &c);
    clk = 0;
    run_leak(&m, 5 * 30 * 60, &clk);                          /* 5구간 */
    const double q_leak = m.leak_flow_m3h;
    is_true("누설 중엔 안 나옴", m.leak_active && m.evq_n == 0u);
    run(&m, 0.0, 300.0, 35 * 60, 1, &clk);
    is_true("누설 하나", meter_event_pop(&m, &e) && e.kind == METER_EV_LEAK && !m.leak_active);
    near("시작 = 첫 구간 앞 (0 s)", e.start_clk, 0.0, 1e-6);
    near("끝 = 문턱 못 넘은 구간 앞 (9000 s)", e.dur_s, 9000.0, 1e-6);
    near("부피 = 누설 유량 × 2.5 h", e.m3, q_leak * 2.5, 1e-9);
    is_true("표준 부피가 실제보다 작음", e.nm3 > 0.0 && e.nm3 < e.m3);

    printf("누설 중 다시 켜짐: 시작은 앱이 넣은 값, 부피는 켠 뒤 평균 × 전체 길이\n");
    meter_init(&m, &c);
    clk = 0;
    m.leak_active = true;
    m.leak_streak = c.leak_windows;
    m.leak_run_clk = -3600.0;                                 /* 켜기 1시간 전 시작 */
    run_leak(&m, 2 * 30 * 60, &clk);
    const double q2 = m.leak_flow_m3h;
    run(&m, 0.0, 300.0, 35 * 60, 1, &clk);
    is_true("누설 하나 · 다시 세지 않음", meter_event_pop(&m, &e) && e.kind == METER_EV_LEAK && m.leaks == 0u);
    near("시작 −3600 s · 길이 2시간", e.start_clk + 1e-3 * e.dur_s, -3600.0 + 7.2, 1e-6);
    near("부피 = 켠 뒤 평균 유량 × 2시간", e.m3, q2 * 2.0, 1e-9);
    meter_init(&m, &c);
    clk = 0;
    m.leak_active = true;
    m.leak_streak = c.leak_windows;
    run(&m, 0.0, 300.0, 35 * 60, 1, &clk);
    is_true("켠 뒤 잰 구간 없이 끝나면 부피 모름(NAN)", meter_event_pop(&m, &e) && e.kind == METER_EV_LEAK &&
                                                           isnan(e.m3) && isnan(e.nm3) && e.dur_s == 0.0);
}


/* ---------- 12/17 유섭님 결정: 차압 센서 둘 · 흐름 시작 문턱 · 방출 배우기 ---------- */

/* 두 센서가 다 읽힌 값 (HSC 원값 · SDP810) */
static meter_sample_t ex2(double dp_h, double dp_d, double pg)
{
    meter_sample_t s = ex_sample(dp_h, pg);
    s.dp2_ok = true;
    s.dp2_pa = dp_d;
    return s;
}

/* 예제 조건에서 그 차압의 유량 m³/h — HSC 계수 · SDP810 계수 */
static double q_hsc(const meter_cfg_t *c, double dp, double pg) { return flow_at(c, dp, pg); }
static double q_sdp(const meter_cfg_t *c, double dp, double pg)
{
    const meter_sample_t s = ex_sample(dp, pg);
    const double t_k = 22.0 + METER_T_STD_K;
    const double rho = meter_gas_density(s.patm_pa + pg, t_k, c->gas_molar_kg_mol);
    return 3600.0 * meter_flow_m3s(dp, rho, meter_discharge_c_sdp(c, dp, rho, t_k, NULL), c->throat_d_m, c->inlet_d_m);
}

/* 같은 값을 n 분 넣고 분마다 1분 요약 */
static void run2(meter_t *m, const meter_sample_t *s, int minutes, meter_minute_t *last)
{
    for (int k = 0; k < minutes * 60; k++) {
        meter_step(m, s, 1.0);
        if ((k + 1) % 60 == 0) {
            meter_minute(m, last);
        }
    }
}

static void test_two_sensors(void)
{
    printf("차압 센서 둘 (12/17): 센서마다 제 C(Re) · 평균 · 서로 대신\n");
    meter_cfg_t c;
    meter_default_cfg(&c);
    is_true("기본: SDP810 식 a 0.93671 · b −134.55 · Re 최소 1774 · 범위 ±480 Pa · 평균",
            c.sdp_c_re_a == 0.93671 && c.sdp_c_re_b == -134.55 && c.sdp_c_re_min == 1774.0 && c.sdp_range_pa == 480.0 &&
            c.flow_src == METER_SRC_AVG);
    meter_t m;
    meter_minute_t r;
    const double qh = q_hsc(&c, 32.4, 300.0), qd = q_sdp(&c, 32.4, 300.0), qd30 = q_sdp(&c, 30.0, 300.0);
    is_true("같은 차압이어도 두 식의 유량은 다름 (계수가 다름)", fabs(qh - qd) > 0.001);

    meter_init(&m, &c);
    meter_sample_t s = ex_sample(32.4, 300.0);            /* SDP810 없음 = PCB3_2 */
    meter_step(&m, &s, 1.0);
    is_true("SDP810 이 없으면 전과 똑같이 HSC 식 그대로 (비트까지)", m.last_flow_m3h == qh && m.src_last == METER_SRC_HSC && !m.sdp_seen);

    meter_init(&m, &c);
    s = ex2(32.4, 30.0, 300.0);
    meter_step(&m, &s, 1.0);
    near("둘 다 있으면 두 유량의 평균", m.last_flow_m3h, 0.5 * (qh + qd30), 1e-12);
    is_true("쓴 센서 = 평균", m.src_last == METER_SRC_AVG && m.sdp_seen);
    near("적산도 평균 유량으로", m.total_m3, 0.5 * (qh + qd30) / 3600.0, 1e-15);

    meter_init(&m, &c);
    m.cfg.flow_src = METER_SRC_HSC;
    meter_step(&m, &s, 1.0);
    is_true("flow_src 1 = HSC 만", m.last_flow_m3h == qh && m.src_last == METER_SRC_HSC);
    m.cfg.flow_src = METER_SRC_SDP;
    meter_step(&m, &s, 1.0);
    near("flow_src 2 = SDP810 만", m.last_flow_m3h, qd30, 1e-12);
    meter_sample_t nosdp = ex_sample(32.4, 300.0);
    meter_step(&m, &nosdp, 1.0);
    is_true("SDP810 만으로 해 뒀어도 SDP810 이 없으면 HSC 로", m.last_flow_m3h == qh && m.src_last == METER_SRC_HSC);

    printf("한쪽이 없거나 범위 밖이면 남은 쪽으로\n");
    meter_init(&m, &c);
    meter_sample_t hbad = ex2(999.0, 30.0, 300.0);
    hbad.dp_bad = true;                                   /* HSC 못 읽음 — 원값은 뜻 없음 */
    for (int k = 0; k < 60; k++) {
        meter_step(&m, &hbad, 1.0);
    }
    near("HSC 를 못 읽으면 SDP810 만으로 계량", m.last_flow_m3h, qd30, 1e-12);
    meter_minute(&m, &r);
    is_true("그 분의 보고 차압(HSC 평균)은 NAN · SDP810 평균 30 · '범위 밖' 아님", isnan(r.dp_mean_pa) && isnan(r.dp_hsc_pa) &&
            fabs(r.dp_sdp_pa - 30.0) < 1e-12 && !r.out_of_range);
    near("1분 유량은 SDP810 것", r.flow_m3h, qd30, 1e-9);
    meter_init(&m, &c);
    meter_sample_t big = ex2(600.0, 499.0, 300.0);        /* SDP810 이 480 Pa 를 넘음 */
    meter_step(&m, &big, 1.0);
    is_true("|SDP810| > 480 Pa 면 HSC 만", m.last_flow_m3h == q_hsc(&c, 600.0, 300.0) && m.src_last == METER_SRC_HSC);
    meter_sample_t hclip = ex2(990.0, 200.0, 300.0);      /* HSC 가 만점 95 % 를 넘음 */
    meter_step(&m, &hclip, 1.0);
    near("HSC 가 범위 밖이면 SDP810 만", m.last_flow_m3h, q_sdp(&c, 200.0, 300.0), 1e-12);
    meter_init(&m, &c);
    meter_set_zero(&m, 0.4);
    meter_sample_t z = ex2(32.8, 32.4, 300.0);
    for (int k = 0; k < 60; k++) {
        meter_step(&m, &z, 1.0);
    }
    meter_minute(&m, &r);
    is_true("센서별 1분 평균: HSC 는 영점 뺀 값 · SDP810 은 그대로 · 보고 차압 = HSC", fabs(r.dp_hsc_pa - 32.4) < 1e-9 &&
            fabs(r.dp_sdp_pa - 32.4) < 1e-12 && r.dp_mean_pa == r.dp_hsc_pa);
    meter_sample_t zb = ex2(0.9, 0.0, 300.0);
    zb.dp_bad = true;
    const double z0 = m.zero_pa;
    meter_step(&m, &zb, 1.0);
    is_true("HSC 를 못 읽은 값으로는 영점을 안 따라감", m.zero_pa == z0);

    printf("두 센서가 어긋남: 1분 평균 차 > max(3 Pa, 평균의 20 %%) 가 3분 → 작은 쪽 유량, 3분 맞으면 풀림\n");
    meter_init(&m, &c);
    meter_sample_t okp = ex2(32.0, 30.0, 300.0);          /* 차 2 Pa — 맞음 */
    run2(&m, &okp, 5, &r);
    is_true("차 2 Pa 는 안 어긋남", !m.mm_on && !r.sens_mismatch && m.mm_streak == 0);
    meter_sample_t ok20 = ex2(100.0, 85.0, 300.0);        /* 차 15 < 평균 92.5 의 20 % = 18.5 */
    run2(&m, &ok20, 5, &r);
    is_true("100 · 85 Pa (16 %) 도 안 어긋남", !m.mm_on);
    meter_sample_t mis = ex2(40.0, 30.0, 300.0);          /* 차 10 > max(3, 7) */
    run2(&m, &mis, 2, &r);
    is_true("어긋난 분 2번으로는 아직", !m.mm_on && m.mm_streak == 2);
    near("그동안은 평균", m.last_flow_m3h, 0.5 * (q_hsc(&c, 40.0, 300.0) + qd30), 1e-12);
    run2(&m, &mis, 1, &r);
    is_true("3번 이어지면 어긋남 상태", m.mm_on && r.sens_mismatch && m.mm_count == 1u);
    near("그 분의 센서별 평균을 남김 (HSC 40)", m.last_dp_hsc, 40.0, 1e-9);
    near("(SDP810 30)", m.last_dp_sdp, 30.0, 1e-12);
    meter_step(&m, &mis, 1.0);
    near("어긋남 상태에선 작은 쪽 유량 (SDP810 30 Pa)", m.last_flow_m3h, qd30, 1e-12);
    is_true("쓴 센서 = 작은 쪽", m.src_last == METER_SRC_MIN);
    meter_sample_t mis2 = ex2(20.0, 30.0, 300.0);
    meter_step(&m, &mis2, 1.0);
    near("HSC 쪽이 작으면 HSC", m.last_flow_m3h, q_hsc(&c, 20.0, 300.0), 1e-12);
    meter_sample_t mis3 = mis;
    mis3.dp2_ok = false;
    meter_step(&m, &mis3, 1.0);
    is_true("어긋남 상태여도 한쪽을 못 읽으면 남은 쪽", m.last_flow_m3h == q_hsc(&c, 40.0, 300.0) && m.src_last == METER_SRC_HSC);
    m.cfg.flow_src = METER_SRC_HSC;
    meter_step(&m, &mis, 1.0);
    is_true("센서를 정해 둔 설정이면 어긋나도 그 센서", m.last_flow_m3h == q_hsc(&c, 40.0, 300.0));
    m.cfg.flow_src = METER_SRC_AVG;
    run2(&m, &okp, 2, &r);
    is_true("맞는 분 2번으로는 아직 어긋남", m.mm_on);
    run2(&m, &okp, 1, &r);
    is_true("3번 이어지면 풀림 → 다시 평균", !m.mm_on && !r.sens_mismatch);
    meter_step(&m, &okp, 1.0);
    near("풀린 뒤 평균", m.last_flow_m3h, 0.5 * (q_hsc(&c, 32.0, 300.0) + qd30), 1e-12);
    meter_sample_t idle = ex2(2.5, 0.0, 300.0);           /* 쉴 때 영점이 2.5 Pa 틀림 — 3 Pa 안 */
    run2(&m, &idle, 5, &r);
    is_true("쉴 때 차 2.5 Pa 는 안 어긋남", !m.mm_on);
    idle = ex2(4.0, 0.0, 300.0);
    m.cfg.zero_track_tau_s = 0.0;
    run2(&m, &idle, 3, &r);
    is_true("쉴 때 차 4 Pa 가 3분이면 어긋남 (영점이 틀린 것)", m.mm_on && m.mm_count == 2u);

    printf("둘 다 나쁨: 쓸 센서가 없는 분이 3분 → 상태, 3분 읽히면 풀림\n");
    meter_init(&m, &c);
    run2(&m, &okp, 2, &r);
    const double tot0 = m.total_m3;
    for (int mi = 0; mi < 2; mi++) {
        for (int k = 0; k < 60; k++) {
            meter_miss(&m);                               /* 읽기는 했는데 둘 다 못 읽음 — meter_step 에 안 넣음 */
        }
        meter_minute(&m, &r);
    }
    is_true("못 읽은 분 2번으로는 아직", !m.bad_on && m.bad_streak == 2);
    for (int k = 0; k < 60; k++) {
        meter_miss(&m);
    }
    meter_minute(&m, &r);
    is_true("3번 이어지면 둘 다 나쁨 · 까닭 = 둘 다 못 읽음", m.bad_on && r.sens_bad && m.bad_count == 1u &&
            m.bad_why == (METER_BAD_HSC_READ | METER_BAD_SDP_READ));
    is_true("그동안 적산 0 · 센서별 평균 없음", m.total_m3 == tot0 && isnan(m.last_dp_hsc) && isnan(m.last_dp_sdp));
    meter_minute(&m, &r);
    is_true("읽기가 아예 없던 분은 셈을 그대로 둠", m.bad_on && m.bad_ok == 0);
    run2(&m, &okp, 2, &r);
    is_true("읽힌 분 2번으로는 아직 · 그래도 읽힌 값은 바로 계량", m.bad_on && m.total_m3 > tot0);
    run2(&m, &okp, 1, &r);
    is_true("3번 이어지면 풀림", !m.bad_on && !r.sens_bad);

    meter_init(&m, &c);
    meter_sample_t both_oor = ex2(990.0, 495.0, 300.0);   /* 둘 다 범위 밖 */
    run2(&m, &both_oor, 3, &r);
    is_true("둘 다 범위 밖 3분 → 둘 다 나쁨 · 까닭 = 둘 다 범위 밖", m.bad_on && m.bad_why == (METER_BAD_HSC_RANGE | METER_BAD_SDP_RANGE));
    const double tot1 = m.total_m3;
    is_true("그 전 3분은 전처럼 HSC 값으로 셈", tot1 > 0.0);
    run2(&m, &both_oor, 2, &r);
    is_true("상태가 선 뒤엔 유량 0 (모를 땐 덜 셈)", m.total_m3 == tot1 && m.last_flow_m3h == 0.0 && m.src_last == METER_SRC_NONE);
    meter_sample_t back = ex2(32.0, 30.0, 300.0);
    meter_step(&m, &back, 1.0);
    is_true("범위 안 값이 오면 상태가 서 있어도 바로 계량", m.last_flow_m3h > 0.0);

    meter_init(&m, &c);
    meter_sample_t h_oor = ex_sample(990.0, 300.0);       /* SDP810 없는 판에서 HSC 가 만점 넘음 */
    run2(&m, &h_oor, 3, &r);
    const double tot2 = m.total_m3;
    run2(&m, &h_oor, 2, &r);
    is_true("SDP810 없는 판(PCB3_2): 상태는 서지만 계량은 전과 똑같이 계속 (만점으로 셈)", m.bad_on && r.out_of_range &&
            fabs((m.total_m3 - tot2) - q_hsc(&c, 990.0, 300.0) * 120.0 / 3600.0) < 1e-9);

    printf("누설 B 도 유량에 쓴 차압 · 그 센서의 C 로\n");
    c.zero_track_tau_s = 0.0;                             /* 영점 따라가기를 끄고 봄 (켜 두면 HSC 가 SDP810 쪽으로 끌려감) */
    meter_init(&m, &c);
    meter_sample_t lk = ex2(0.5, 0.3, 300.0);             /* 평균 0.4 Pa */
    run2(&m, &lk, 4 * 30, &r);
    const double t_k = 22.0 + METER_T_STD_K;
    const double rho = meter_gas_density(lk.patm_pa + 300.0, t_k, c.gas_molar_kg_mol);
    const double c_mix = 0.5 * (meter_discharge_c(&c, 0.4, rho, t_k, NULL) + meter_discharge_c_sdp(&c, 0.4, rho, t_k, NULL));
    is_true("두 센서 평균 0.4 Pa 가 2시간 → 누설 판정", m.leak_active);
    near("누설 유량 = 평균한 차압 0.4 Pa · 두 식 C 의 평균", m.leak_flow_m3h,
         3600.0 * meter_flow_m3s(0.4, rho, c_mix, c.throat_d_m, c.inlet_d_m), 1e-12);
    meter_init(&m, &c);
    meter_sample_t lk2 = ex2(0.0, 0.4, 300.0);
    lk2.dp_bad = true;
    run2(&m, &lk2, 4 * 30, &r);
    near("HSC 가 없으면 SDP810 차압 · SDP810 식으로", m.leak_flow_m3h, q_sdp(&c, 0.4, 300.0), 1e-12);
}

static void test_q_start(void)
{
    printf("흐름 시작 문턱 q_start (12/17): 기본 0 = 끔, 켜면 2번 이어 넘어야 흐름\n");
    meter_cfg_t c;
    g_cfg(&c);
    is_true("기본 0 (끔) · 2번", c.q_start_m3h == 0.0 && c.q_start_n == 2);
    c.q_start_m3h = 0.20;
    meter_t m;
    uint32_t clk = 0;
    const double dp10 = dp_for_flow(&c, 0.10, 300.0), dp25 = dp_for_flow(&c, 0.25, 300.0), dp04 = dp_for_flow(&c, 0.04, 300.0);

    meter_init(&m, &c);
    run(&m, dp10, 300.0, 3 * 3600, 1, &clk);
    is_true("0.10 m³/h 가 3시간이어도 흐름으로 안 침: 유량 0 · 적산 0 · 조리 0", m.total_m3 == 0.0 && m.last_flow_m3h == 0.0 &&
            m.events.count == 0u && !m.evt_active && !meter_is_flowing(&m));
    is_true("문턱 아래 흐름은 누설 B 평균에는 들어감 → 누설 판정", m.leak_active && m.leaks == 1u);
    near("누설 유량 = 평균한 그 차압의 유량 (0.10 m³/h)", m.leak_flow_m3h, 0.10, 1e-6);

    meter_init(&m, &c);
    clk = 0;
    run(&m, dp25, 300.0, 1, 1, &clk);
    is_true("한 번 넘은 것으로는 아직", !m.rec_on && m.total_m3 == 0.0 && m.last_flow_m3h == 0.0);
    run(&m, 0.0, 300.0, 1, 1, &clk);
    run(&m, dp25, 300.0, 1, 1, &clk);
    is_true("사이에 끊기면 다시 셈", !m.rec_on && m.rec_n == 1);
    meter_sample_t rf = ex_sample(dp25, 300.0);
    rf.refill = true;
    meter_step(&m, &rf, 5.0);
    is_true("빈 간격을 채우는 지난 값은 '이어 2번' 에 안 셈", !m.rec_on && m.rec_n == 1 && m.total_m3 == 0.0);
    run(&m, dp25, 300.0, 1, 1, &clk);
    is_true("2번 이어 넘으면 그 읽기부터 흐름", m.rec_on && fabs(m.last_flow_m3h - 0.25) < 1e-6);
    near("그 두 번째 읽기 1 s 치만 적산 (앞은 안 셈)", m.total_m3, 0.25 / 3600.0, 1e-9);
    const double t0 = m.total_m3;
    run(&m, dp10, 300.0, 600, 1, &clk);
    near("친 뒤엔 문턱 아래여도 컷오프 이상이면 그대로 셈 (0.10 m³/h 10분)", m.total_m3 - t0, 0.10 * 600.0 / 3600.0, 1e-6);
    is_true("아직 흐름", m.rec_on);
    run(&m, dp04, 300.0, 59, 1, &clk);
    is_true("컷오프 아래 59 s 로는 안 풀림", m.rec_on);
    run(&m, dp10, 300.0, 1, 1, &clk);
    run(&m, dp04, 300.0, 59, 1, &clk);
    is_true("다시 넘으면 60 s 를 처음부터", m.rec_on);
    run(&m, dp04, 300.0, 1, 1, &clk);
    is_true("컷오프 아래로 60 s 이어지면 풀림", !m.rec_on);
    const double t1 = m.total_m3;
    run(&m, dp10, 300.0, 600, 1, &clk);
    is_true("풀린 뒤 0.10 m³/h 는 다시 안 셈", m.total_m3 == t1 && m.last_flow_m3h == 0.0);

    meter_init(&m, &c);
    clk = 0;
    run(&m, 0.0, 300.0, 120, 1, &clk);
    run(&m, dp_for_flow(&c, 0.45, 300.0), 300.0, 600, 1, &clk);
    run(&m, 0.0, 300.0, 300, 1, &clk);
    is_true("문턱을 켜도 보통 조리는 그대로 한 번", m.events.count == 1u && !m.evt_active && !m.rec_on);
    near("조리 부피: 첫 1 s 만 빠짐 (0.45 × 599 s)", m.total_m3, 0.45 * 599.0 / 3600.0, 1e-6);

    meter_init(&m, &c);
    m.cfg.q_start_m3h = 0.0;
    clk = 0;
    run(&m, dp10, 300.0, 3600, 1, &clk);
    near("문턱 0 이면 전처럼 0.10 m³/h 를 그대로 셈", m.total_m3, 0.10, 1e-6);
}

/* 1분 평균 정압을 분마다 하나씩 넣음 (dp 는 흐름 없음) */
static void pg_minutes(meter_t *m, double pg, int minutes, uint32_t *clk)
{
    run(m, 0.0, pg, minutes * 60.0, 10, clk);
}

static void test_vent_learn(void)
{
    printf("방출 평탄 조건 (12/17): 구간 전체의 최대 − 최소 < 10 Pa\n");
    meter_cfg_t c;
    g_cfg(&c);
    is_true("기본: 평탄 10 Pa · 10분 · 배우기는 앱이 켬(계산 모듈 기본 끔) · 30분 앞", c.vent_flat_pa == 10.0 && c.vent_flat_min == 10 &&
            !c.vent_learn && c.vent_rise_min == 30);
    meter_t m;
    uint32_t clk = 0;
    meter_init(&m, &c);
    for (int k = 0; k < 30; k++) {
        pg_minutes(&m, (k % 10) < 5 ? 1950.0 : 1965.0, 1, &clk);   /* 10분 주기로 15 Pa 오르내림 — 10분 전 한 점과는 차 0 */
    }
    is_true("10분 전과 같아도 그 사이 15 Pa 오르내리면 방출 아님 (전엔 방출로 셌음)", m.vent_minutes == 0u);
    meter_init(&m, &c);
    clk = 0;
    for (int k = 0; k < 30; k++) {
        pg_minutes(&m, (k & 1) ? 1958.0 : 1962.0, 1, &clk);         /* 4 Pa 흔들림 */
    }
    is_true("4 Pa 흔들림은 평탄 → 11분째부터 20분", m.vent_minutes == 20u);

    printf("방출 높이를 스스로 배움 (P_vent 를 명령으로 안 넣은 동안)\n");
    c.vent_learn = true;
    meter_init(&m, &c);
    clk = 0;
    pg_minutes(&m, 1000.0, 60, &clk);
    is_true("켠 뒤 내내 평평한 압력은 방출 아님 (30분 앞보다 안 높음)", m.vent_minutes == 0u);
    for (int k = 1; k <= 20; k++) {
        pg_minutes(&m, 1000.0 + 25.0 * k, 1, &clk);                 /* 20분 동안 1500 Pa 까지 오름 */
    }
    is_true("오르는 중엔 방출 아님", m.vent_minutes == 0u);
    pg_minutes(&m, 1500.0, 9, &clk);
    is_true("꼭대기 10분(오른 마지막 분 + 9분)으로는 아직", m.vent_minutes == 0u);
    pg_minutes(&m, 1500.0, 20, &clk);                               /* 꼭대기 1 + 9 분 뒤 20분 */
    is_true("꼭대기에서 10분 넘게 평탄 → 방출 (11분째부터 20분)", m.vent_minutes == 20u && m.plat_on && m.plat_rise);
    pg_minutes(&m, 1500.0, 60, &clk);
    is_true("이어지는 동안 계속 방출 (평탄 구간이 시작될 때 한 번만 견줌)", m.vent_minutes == 80u);
    pg_minutes(&m, 1200.0, 3, &clk);
    meter_ev_t e;
    is_true("내려가면 끝 → 방출 기록 하나 (80분)", pop_kind(&m, METER_EV_VENT, &e) && fabs(e.dur_s - 4800.0) < 1e-6);
    pg_minutes(&m, 1200.0, 60, &clk);
    is_true("24시간 최댓값(1500)보다 한참 낮은 평탄은 방출 아님", m.vent_minutes == 80u);

    printf("조리로 내려갔다 제자리로 돌아온 정압은 '올라옴' 이 아님\n");
    meter_init(&m, &c);
    clk = 0;
    pg_minutes(&m, 1500.0, 60, &clk);
    run(&m, dp_for_flow(&c, 0.45, 1200.0), 1200.0, 35 * 60, 1, &clk);   /* 조리 35분 — 그동안 정압 1200 */
    pg_minutes(&m, 1500.0, 40, &clk);
    is_true("조리 1번 · 방출 0분 (견준 분 = 조리 앞 1500 Pa)", m.events.count == 1u && m.vent_minutes == 0u);

    meter_init(&m, &c);
    clk = 0;
    pg_minutes(&m, 1500.0, 20, &clk);
    is_true("기록이 40분이 안 되면 견줄 분이 없어 방출로 안 침", m.vent_minutes == 0u && m.plat_on && !m.plat_rise);

    c.vent_learn = false;
    meter_init(&m, &c);
    clk = 0;
    pg_minutes(&m, 1960.0, 20, &clk);
    is_true("P_vent 를 넣은 판은 전처럼: 켠 뒤 내내 1960 Pa 면 11분째부터 방출", m.vent_minutes == 10u);
}

static void test_sampling(void)
{
    printf("측정 1 s · 1분 기록 = 60개 평균 · 이벤트는 낱 읽기로 (12/17)\n");
    meter_cfg_t c;
    ex_cfg(&c);
    meter_t m;
    meter_init(&m, &c);
    double sum_dp = 0.0, sum_pg = 0.0;
    for (int k = 0; k < 60; k++) {
        const meter_sample_t s = ex_sample(30.0 + 0.1 * k, 300.0 + k);
        sum_dp += s.dp_raw_pa;
        sum_pg += s.pg_pa;
        meter_step(&m, &s, 1.0);
    }
    meter_minute_t r;
    meter_minute(&m, &r);
    near("1분 차압 = 1 s 값 60개의 평균", r.dp_mean_pa, sum_dp / 60.0, 1e-9);
    near("1분 정압 = 60개의 평균", r.pg_mean_pa, sum_pg / 60.0, 1e-9);
    near("측정 시간 60 s", r.secs, 60.0, 1e-12);
    is_true("조리 시작은 낱 읽기로: 30 s 이어 넘은 그 읽기에서 바로", m.evt_active && r.flowing);
}

/* 12/17 검수 뒤 고침: 한쪽 센서만 떠 있을 때 · 유한하지 않은 값 */
static void test_review_1217(void)
{
    meter_cfg_t c;
    meter_t m;
    meter_minute_t r;

    printf("12/17 검수: 한 센서만 2.5–3.2 Pa 떠 있음(어긋남 문턱 3 Pa 둘레) → 평균 모드에서 안 셈 · 조리 아님\n");
    bool none = true, mm29 = true;
    for (int k = 0; k <= 7; k++) {
        const double off = 2.5 + 0.1 * k;
        meter_default_cfg(&c);
        c.zero_track_tau_s = 0.0;               /* 영점 따라가기가 지워 주지 않는 경우 */
        meter_init(&m, &c);
        meter_sample_t s = {.dp_raw_pa = off, .dp2_ok = true, .dp2_pa = 0.0, .pg_pa = 600.0, .t_gas_c = 25.0, .patm_pa = 82500.0};
        run2(&m, &s, 60, &r);
        none = none && m.total_m3 == 0.0 && m.total_nm3 == 0.0 && m.events.count == 0u && !m.evt_active && !meter_is_flowing(&m) &&
               m.last_flow_m3h == 0.0 && !r.flowing;
        if (k == 4) {
            mm29 = !m.mm_on && m.src_last == METER_SRC_AVG;     /* 2.9 Pa: 어긋남 상태는 아님 (문턱 그대로) */
        }
    }
    is_true("HSC 만 2.5 · 2.6 · … · 3.2 Pa 로 1시간씩: 적산 0 · 조리 0 · '흐름 있음' 아님", none);
    is_true("2.9 Pa 는 어긋남 상태가 아님 (판정은 그대로) — 그래도 안 셈", mm29);
    {
        meter_default_cfg(&c);
        c.zero_track_tau_s = 0.0;
        meter_init(&m, &c);
        meter_sample_t s = {.dp_raw_pa = 0.0, .dp2_ok = true, .dp2_pa = 2.9, .pg_pa = 600.0, .t_gas_c = 25.0, .patm_pa = 82500.0};
        run2(&m, &s, 60, &r);
        is_true("SDP810 만 2.9 Pa 떠 있어도 같음", m.total_m3 == 0.0 && m.events.count == 0u && !m.evt_active);
        /* 두 센서가 다 컷오프 위(1.5 · 1.4 Pa)면 전처럼 평균 */
        meter_init(&m, &c);
        const meter_sample_t e = ex2(1.5, 1.4, 300.0);
        const double qa = 0.5 * (q_hsc(&c, 1.5, 300.0) + q_sdp(&c, 1.4, 300.0));
        meter_step(&m, &e, 1.0);
        is_true("두 센서가 다 컷오프 위면 약한 흐름도 전처럼 평균으로 셈", q_sdp(&c, 1.4, 300.0) >= c.cutoff_m3h && fabs(m.last_flow_m3h - qa) < 1e-12 &&
                                                                         fabs(m.total_m3 - qa / 3600.0) < 1e-15);
        /* 한쪽은 뚜렷한 흐름(5 Pa), 한쪽은 컷오프 아래(0.3 Pa) → 안 셈. 누설 B 평균 차압에는 전처럼 두 차압의 평균이 들어감 */
        meter_init(&m, &c);
        const meter_sample_t o = ex2(5.0, 0.3, 300.0);
        meter_step(&m, &o, 1.0);
        is_true("한쪽 5 Pa · 한쪽 0.3 Pa(컷오프 아래): 유량 0 · 적산 0", q_sdp(&c, 0.3, 300.0) < c.cutoff_m3h && m.last_flow_m3h == 0.0 &&
                                                                     m.total_m3 == 0.0 && m.src_last == METER_SRC_AVG);
        near("누설 B 평균 차압은 그대로 (두 차압의 평균)", m.lw_dp_acc, 0.5 * (5.0 + 0.3), 1e-12);
        /* 조리 끝: 고른 유량에 옛 기준(0.03 m³/h 아래 60 s) — 두 센서가 같이 0.04 m³/h 쯤이면 조리는 이어지고 적산은 안 늚 */
        meter_init(&m, &c);
        const meter_sample_t cook = ex2(30.0, 30.0, 300.0);
        run2(&m, &cook, 2, &r);
        const double t0 = m.total_m3;
        const meter_sample_t weak = ex2(dp_for_flow(&c, 0.04, 300.0), dp_for_flow(&c, 0.04, 300.0), 300.0);
        run2(&m, &weak, 3, &r);
        is_true("두 센서가 같이 0.03–0.05 m³/h: 조리는 이어짐(끝 기준 0.03) · 적산은 안 늚", m.evt_active && r.flowing && m.total_m3 == t0);
        const meter_sample_t off2 = ex2(0.0, 0.0, 300.0);
        run2(&m, &off2, 1, &r);
        is_true("0.03 아래로 60 s 면 끝남", !m.evt_active && m.events.count == 1u);
    }

    printf("12/17 검수: 유한하지 않은 값(NaN · 무한대)은 못 읽은 것으로 — 누적은 늘 유한\n");
    meter_default_cfg(&c);
    meter_init(&m, &c);
    meter_sample_t s = ex_sample(32.4, 300.0);
    meter_step(&m, &s, 1.0);
    const double t1 = m.total_m3, qh = q_hsc(&c, 32.4, 300.0);
    s.dp_raw_pa = NAN;
    meter_step(&m, &s, 1.0);
    is_true("HSC 값이 NaN(센서 하나뿐): 그 읽기는 유량 0 · 누적 그대로", m.total_m3 == t1 && isfinite(m.total_nm3) && m.last_flow_m3h == 0.0 &&
                                                                    m.src_last == METER_SRC_NONE);
    s = ex2(32.4, NAN, 300.0);
    meter_step(&m, &s, 1.0);
    is_true("SDP810 값이 NaN: SDP810 을 못 읽은 것으로 → HSC 만으로 셈", m.src_last == METER_SRC_HSC && m.last_flow_m3h == qh &&
                                                                   fabs(m.total_m3 - 2.0 * t1) < 1e-15);
    s = ex2(INFINITY, 30.0, 300.0);
    meter_step(&m, &s, 1.0);
    is_true("HSC 값이 무한대: SDP810 만으로 셈", m.src_last == METER_SRC_SDP && isfinite(m.total_m3) && m.total_m3 > 2.0 * t1);
    const double t3 = m.total_m3, secs3 = m.m_s, clk3 = m.clock_s;
    s = ex2(32.4, 30.0, NAN);
    meter_step(&m, &s, 1.0);
    s = ex2(32.4, 30.0, 300.0);
    s.t_gas_c = NAN;
    meter_step(&m, &s, 1.0);
    s.t_gas_c = 22.0;
    s.patm_pa = INFINITY;
    meter_step(&m, &s, 1.0);
    meter_step(&m, &s, NAN);
    is_true("정압 · 온도 · 기압 · 간격이 NaN/무한대인 읽기는 통째로 안 셈 (읽기 실패처럼)", m.total_m3 == t3 && m.m_s == secs3 && m.clock_s == clk3);
    s = ex2(32.4, 30.0, 300.0);
    meter_step(&m, &s, 1.0);
    meter_minute(&m, &r);
    is_true("그 뒤 정상 값은 그대로 셈 · 누적 · 1분 값이 다 유한", m.total_m3 > t3 && isfinite(m.total_m3) && isfinite(m.total_nm3) &&
                                                             isfinite(r.flow_m3h) && isfinite(r.pg_mean_pa) && isfinite(r.dp_mean_pa) &&
                                                             isfinite(r.dp_sdp_pa));
}

int main(void)
{
    test_c_re();
    test_zero_track();
    test_flow_examples();
    test_event_example3();
    test_depletion_example4();
    test_vent();
    test_leak_example6();
    test_event_times();
    test_minute_summary();
    test_cutoff();
    test_two_sensors();
    test_q_start();
    test_vent_learn();
    test_sampling();
    test_review_1217();

    printf("\n== 판정 시험을 보드 기본값으로 다시 (벤치 벤투리 4 · 16 mm + C(Re), 11/24 검수 4번) ==\n");
    g_cfg = meter_default_cfg;
    g_ex = false;
    test_event_example3();
    test_depletion_example4();
    test_vent();
    test_leak_example6();
    test_event_times();
    test_cutoff();
    test_q_start();
    test_vent_learn();
    printf("\n%d / %d 통과\n", checks - fails, checks);
    return fails ? 1 : 0;
}
