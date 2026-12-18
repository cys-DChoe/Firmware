/* 계량기 계산 모듈 — 하드웨어와 무관한 순수 계산 (맥에서도 시험함: tests/host)
 *
 * 근거: "바이오가스 계량기 계산식" https://claude.ai/artifact/MAQopiVVYw6BqANQ25Xx32
 *   2절 유량(벤투리) · 3절 표준상태 · 4절 적산 · 사용 이벤트 · 5절 영점
 *   6절 고갈 · 7절 방출 시간 · 8절 누설 B(계량기 뒤)
 * 설계서 3번 결정(나눠서): 방출량 · 계량기 앞 누설(A) · 이용률(BUF)은 서버가 계산 → 여기 없음.
 *
 * 단위: 압력 Pa, 온도 °C(입력) · K(내부), 지름 m, 유량 m³/h, 부피 m³ · Nm³, 시간 s
 * 판정 문턱은 계산식 문서의 "벤치 시험 전 제안값"이라 전부 설정값으로 둠.
 *
 * 12/17 유섭님 결정 (차압 센서 둘 · 흐름 시작 문턱 · 방출 스스로 배우기):
 *   - 차압 센서가 둘이면(HSC + SDP810) 센서마다 제 C(Re) 로 유량을 내고 그 평균을 씀 (flow_src). 한쪽이 없거나 못 읽거나
 *     범위 밖이면 남은 쪽으로. SDP810 이 한 번도 안 읽히는 판(PCB3_2)은 전과 똑같이 HSC 만.
 *     평균은 두 센서의 제 유량이 다 컷오프 이상일 때만 — 한쪽이라도 아래면 작은 쪽 유량(= 안 셈). 한쪽만 보는 흐름은 안 침 (12/17 검수)
 *   - 두 센서가 1분 평균으로 3분 이어 어긋나면 '어긋남' 상태 — 작은 쪽 유량으로 (덜 셈). 둘 다 못 쓰는 분이 3분 이어지면 '둘 다 나쁨'.
 *   - 흐름 시작 문턱 q_start_m3h (0 = 끔 = 전과 같음): 켜면 유량이 그 위로 2번 이어 읽혀야 흐름으로 침.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define METER_P_STD_PA      101325.0   /* 표준 기압 */
#define METER_T_STD_K       273.15     /* 0 °C */
#define METER_R_J_MOL_K     8.314      /* 기체상수 */
#define METER_C_MIN         0.5        /* C(Re) 가 이 밖이면 고정 C 로 (벤치 venturi.py 와 같은 범위) */
#define METER_C_MAX         1.05

typedef struct {
    /* 벤투리 (설계서 2번: 설정값). 11/24 부터 벤치 실물 벤투리(목 4 · 입구 16 mm) + 11/20 계량기 비교 시험 C(Re) 식
     * — 벤치 서버 venturi.py · 실시간 페이지 교정 표와 같은 식. 계산식 문서 예제(4.62 · 25 mm · C 0.97 고정)는 맥 시험에서만 */
    double throat_d_m;          /* 목 지름 dₜ */
    double inlet_d_m;           /* 입구 지름 D */
    double discharge_c;         /* 유출계수 C — c_re_a 가 0 이면 이 고정값, 아니면 Re 를 잡는 기준 유량 Q₀ 계산에만 씀(0.97) */
    double discharge_c_low;     /* 저유량용 C (누설 B 유량 계산) — c_re_a 가 0 일 때만 씀 */
    double c_re_a, c_re_b;      /* C = a + b ÷ Re (벤치 "inv" 식). a 0 = 끔(고정 C) */
    double c_re_min;            /* 이 Re 아래는 끝 값으로 고정 (시험 범위 밖으로 늘려 쓰지 않음) */
    /* SDP810 용 C(Re) (12/17 유섭님: 센서마다 제 계수) — 11월 벤치 맞춤 a 0.93671 · b −134.55 · Re 최소 1774. a 0 = 고정 C */
    double sdp_c_re_a, sdp_c_re_b, sdp_c_re_min;
    double sdp_range_pa;        /* SDP810(±500 Pa) 을 믿는 범위 — |값| 이 이보다 크면 범위 밖으로 보고 HSC 만 (480) */
    uint8_t flow_src;           /* METER_SRC_AVG 0 = 두 센서 평균(기본) · 1 = HSC 만 · 2 = SDP810 만 (그 센서를 못 쓰면 남은 쪽) */
    double visc_20c_pa_s;       /* 가스 점성 μ (20 °C) — Re = 4ρQ₀ ÷ (π dₜ μ) */
    double visc_sutherland_k;   /* Sutherland 상수 S: μ(T) = μ₂₀ (T/293.15)^1.5 (293.15 + S) ÷ (T + S) */
    double gas_molar_kg_mol;    /* 평균 분자량: CH₄ 60 % · CO₂ 40 % → 0.02723 */

    /* 사용 이벤트 (4절) — 실제 유량 기준 */
    double event_start_m3h;     /* 0.05 m³/h 넘음 */
    double event_start_hold_s;  /* 30 s 이상 */
    double event_end_m3h;       /* 0.03 m³/h 아래 */
    double event_end_hold_s;    /* 60 s 이상 */
    /* 잡음 컷오프 (11/17 결정): 이보다 작은 유량은 사용량에 안 더함.
     * 차압이 작으면 √ 때문에 크게 부풀려짐 — HSC 1칸(0.153 Pa)만 떠도 0.023 m³/h, 하루 0.56 m³.
     * 기본값 = 이벤트 시작 기준 0.05 m³/h (≈ 0.71 Pa). 벤치 잡음 재고 바꿈.
     * (숫자는 현장 Kisii 1,700 m · 25 °C · 정압 600 Pa · 바이오가스 · 벤투리 4/16 mm · C(Re) 기준, 11/24 다시 셈.
     *  옛 예제 벤투리 4.62/25 mm · C 0.97 에선 1칸 0.03 m³/h · 0.05 m³/h ≈ 0.33 Pa)
     * 이벤트 · 고갈 판정과 누설 B(30분 평균 차압)는 자르기 전 값으로 봄 (12/17 검수: 조리 끝 0.03 m³/h 기준 그대로 — HSC 만 읽히는 판은
     * 옛 판과 누적 · 조리 · '흐름 있음' 이 똑같음, tests/host/meter_stream.c). 보이는 유량(last_flow_*)만 컷오프 아래를 0 으로. */
    double cutoff_m3h;
    /* 흐름 시작 문턱 (12/17 유섭님 — "15 Pa 넘으면 흐름" 규칙을 유량으로): 0 = 끔 = 컷오프만 (전과 같음).
     * 켜면: 계산한 유량이 이 값 이상으로 q_start_n 번(2) 이어 읽혀야 흐름으로 침(그 두 번째 읽기부터 셈).
     * 한 번 치면 컷오프 이상인 유량은 그대로 세고, 컷오프 아래로 event_end_hold_s(60 s) 이어지면 풀림. 안 친 동안 유량 · 적산 0.
     * 규칙을 켤 때 넣을 값: 이 벤투리(목 4 · 입구 16 mm)에서 차압 15 Pa ≈ 0.20 m³/h → 0.20 */
    double q_start_m3h;
    uint8_t q_start_n;

    /* 고갈 (6절) */
    double depl_p_ratio;        /* P_g < 0.3 × P_idle */
    double depl_flow_ratio;     /* 유량 < 이벤트 중앙값 × 0.5 */
    double depl_hold_s;         /* 60 s 이상 */
    uint16_t idle_window_min;   /* P_idle = 직전 120분 중 흐름 없던 때 정압 중앙값 */

    /* 방출 시간 (7절) */
    double vent_p_pa;           /* P_vent = 98.1 × 물트랩 높이 cm (설치 입력) */
    double vent_delta_min_pa;   /* δ = max(50 Pa, 5 % × P_vent) */
    double vent_delta_frac;
    double vent_flat_pa;        /* 평탄: 이 분과 그 앞 vent_flat_min 분의 1분 평균 정압이 (가장 큰 값 − 가장 작은 값) 10 Pa 미만
                                 * (12/17: 전엔 10분 전 한 점과만 견줘 5 Pa — 그 사이에 오르내려도 평탄으로 봤음) */
    uint16_t vent_flat_min;     /* 10분 */
    /* 방출 높이를 스스로 배움 (12/17 유섭님 "우선 정압 피크가 일정 시간 유지되면") — 명령 03 으로 P_vent 를 안 넣은 동안 앱이 켬.
     * 기준 = 최근 24시간에 본 1분 평균 정압 중 가장 큰 값(10분 칸마다 최댓값 144개). 더해서 평탄 구간이 시작되기 vent_rise_min(30)분
     * 앞(흐름 없던 분)의 정압이 지금보다 δ 넘게 낮아야 함 — 밤새 그냥 평평한 압력은 방출이 아님. 견줄 분이 없으면 방출로 안 침.
     * 끄면(P_vent 를 명령으로 넣음) 전처럼 vent_p_pa 기준 */
    bool vent_learn;
    uint16_t vent_rise_min;

    /* 누설 B (8절) */
    uint16_t leak_window_min;   /* 30분 구간 */
    uint16_t leak_windows;      /* 4개(2시간) 연속 */
    double leak_dp_min_pa;      /* "잡음보다 뚜렷하게 큰" 30분 평균 차압 — 벤치에서 정함 */

    /* 데이터 품질 (10절): 센서 만점의 95 % 를 넘으면 범위 이탈 */
    double dp_full_scale_pa;    /* HSC ±10 mbar → 1000 Pa */
    double pg_full_scale_pa;    /* ABP2 정압 만점 */

    /* 두 차압 센서 견주기 (12/17 유섭님 "둘 다 나쁘면 진짜 문제 — 규칙은 맡김"): 둘 다 범위 안으로 읽힌 시간이 sens_pair_min_s 이상인 분에
     * |HSC 평균 − SDP810 평균| > max(sens_mm_abs_pa, sens_mm_frac × 두 평균의 평균) 이면 어긋난 분.
     * sens_minutes(3)분 이어지면 '어긋남' 상태, 안 어긋난 분(견줄 수 없는 분 포함)이 3분 이어지면 풀림.
     * 범위 안으로 읽힌 센서가 하나도 없는 분이 3분 이어지면 '둘 다 나쁨', 하나라도 읽힌 분이 3분 이어지면 풀림 */
    double sens_mm_abs_pa;      /* 3 Pa */
    double sens_mm_frac;        /* 0.20 */
    double sens_pair_min_s;     /* 30 s */
    uint8_t sens_minutes;       /* 3 */

    /* HSC 영점 따라가기 (PCB3_3, 11/24) — 벤치 STM 펌웨어 CONFIG_BENCH_HSC_TRACK_SDP 와 같은 방식:
     * SDP810 이 ±band 안(흐름 없음)이고 HSC − SDP810 이 ±diff 안이면 영점을 차이 × (dt ÷ τ)씩 SDP810 쪽으로 끌어감.
     * 벤치는 0.1 s 마다 · τ 20 s, 보드는 1 s 마다(12/17 — 전엔 평소 10 s) 읽어 τ 10분. 조리 중엔 멈춤. τ 0 = 끔 */
    double zero_track_tau_s;
    double zero_track_band_pa;
    double zero_track_diff_pa;
    /* 버튼 영점에서 벗어날 수 있는 폭 (11/24 검수 7번). SDP810 관이 빠지면 SDP810 이 0 을 읽어
     * 5 Pa 미만의 진짜 차압(누설 · 약한 흐름)을 영점으로 지울 수 있어 막음. 온도로 흐르는 0.2–0.4 Pa 는 넉넉히 들어감 */
    double zero_track_max_pa;
} meter_cfg_t;

/* 한 번 읽은 센서 값 */
typedef struct {
    double dp_raw_pa;   /* 차압 센서 값 (영점 빼기 전) */
    bool dp_bad;        /* HSC 를 못 읽음 — dp_raw_pa 는 뜻 없음 (12/17: 그래도 SDP810 이 있으면 계산함). 0 = 읽힘 */
    bool refill;        /* 지난 읽기를 빈 간격에 다시 넣는 것 (앱이 켬) — 흐름 시작 '2번 이어' 셈에 안 넣음 */
    double pg_pa;       /* 정압(게이지압) */
    double t_gas_c;     /* 가스 온도 */
    double patm_pa;     /* 대기압 (BMP280) */
    bool patm_held;     /* 기압을 못 재서 마지막 값(한 번도 못 쟀으면 해수면 값)을 씀 — 계산은 이 값으로 함 */
    /* 다음 판 센서 — SDP810 은 12/17 부터 계산에도 씀 (HSC 와 평균 · 서로 대신), DS18B20 은 가스 온도: */
    bool dp2_ok;        /* SDP810 값이 있음 */
    double dp2_pa;      /* SDP810 차압 (영점 안 뺌, 대기압 보정함 — sensors.c · sdp810.h SDP810_P_CAL_PA) */
    bool t_probe_ok;    /* DS18B20 값이 있음 (그때 t_gas_c 도 이 값) */
    double t_probe_c;   /* DS18B20 온도 */
    /* 함체 안 온도 (12/1, 1분 보고 v3 28 번 — 계산에는 안 씀): 기압계(BMP280 · BME280) 칩 온도, 이번에 기압을 잰 때만 */
    bool t_box_ok;
    double t_box_c;
} meter_sample_t;

/* 1분 요약 — 저장 · 보고에 씀 */
typedef struct {
    uint32_t minute;            /* 시작 뒤 몇 번째 분 */
    double secs;                /* 이 분에 들어온 측정 시간 합 (완전성) */
    double dp_mean_pa;          /* 평균 차압 (영점 보정 후) */
    double pg_mean_pa;
    double t_mean_c;
    double patm_mean_pa;
    double flow_m3h;            /* 1분 평균 실제 유량 = 이 분 부피 ÷ 시간 */
    double flow_nm3h;           /* 1분 평균 표준 유량 */
    bool flowing;               /* 이 분에 흐름(이벤트)이 있었나 */
    bool venting;               /* 방출 중인 분 */
    bool depleted;              /* 이 분에 고갈 상태였음 (6절 판정이 선 동안) */
    bool out_of_range;          /* 차압 · 정압 만점 95 % 넘음 */
    /* 센서별 1분 평균 (12/17) — 그 센서가 읽힌 시간만으로 평균, 한 번도 안 읽혔으면 NAN. dp_mean_pa 는 HSC 것과 같음 */
    double dp_hsc_pa;
    double dp_sdp_pa;
    bool sens_mismatch;         /* 이 분 뒤 '두 센서 어긋남' 상태 */
    bool sens_bad;              /* 이 분 뒤 '둘 다 나쁨' 상태 */
} meter_minute_t;

typedef struct {
    uint32_t count;             /* 끝난 이벤트 수 */
    double last_volume_nm3;     /* 마지막 이벤트 부피 */
    double last_volume_m3;
    double last_duration_s;
} meter_events_t;

/* 끝난 이벤트 하나 (12/1 유섭님: 시작 · 끝 시각 기록) — 앱이 meter_event_pop 으로 꺼내 포트 9 기록(report.h)으로 씀.
 * 시각은 계산 모듈 시계 clock_s(meter_step dt 합) 기준 — 앱이 지금 RTC 에서 거꾸로 빼서 Unix 초로 바꿈.
 * 종류(번호는 포트 9 종류와 같음)마다 시작 · 끝:
 *   1 조리: 시작 = 유량이 0.05 m³/h 를 넘은 순간(그 뒤 30 s 이어져 확정된 오름), 끝 = 0.03 m³/h 밑으로 떨어진 순간
 *           (그 뒤 60 s 이어져 확정된 내림). 끝 확정(60 s 뒤)에 나옴. 부피 = 그 사이 적산(컷오프 뒤) — events.last_* 와 같음
 *   2 고갈: 6절 조건(정압 < 0.3 P_idle · 유량 < 0.5 중앙값)이 이어진 구간 중 60 s 넘어 횟수로 센 것만.
 *           시작 = 조건이 처음 선 읽기 구간의 앞, 끝 = 조건이 마지막으로 선 읽기 구간의 뒤.
 *           조건이 선 채 조리가 끝나면 끝 = 조리 끝(유량이 떨어진 순간). 부피 = 그 구간 적산
 *   3 방출: 방출 분(7절 1분 판정)이 이어진 덩어리. 시작 = 첫 방출 분의 앞 경계, 끝 = 마지막 방출 분의 뒤 경계.
 *           방출 아닌 분(측정이 없는 분 포함)이 끝날 때 나옴. 부피 = 그 분들의 적산(방출은 유량 0 조건이라 보통 0 —
 *           방출량은 서버가 계산, 설계서 3번)
 *   4 누설 B: 30분 구간 판정이 켜짐 → 꺼짐. 시작 = 판정을 켠 연속 구간(4개) 중 첫 구간의 앞, 끝 = 판정을 끈 구간의 앞
 *           (= 마지막으로 문턱을 넘은 구간의 뒤). 부피 = 구간마다 30분 평균 차압으로 구한 누설 유량 × 구간 길이의 합
 *           (누설은 컷오프 아래라 적산에 안 들어감). 누설 중 다시 켜지면 시작은 앱이 저장해 둔 값으로 잇고, 부피는
 *           켠 뒤 잰 구간의 평균 유량 × 전체 길이로 채움(켠 뒤 잰 구간이 없으면 NAN = 모름)
 * 켜지는 동안 진행 중이던 조리 · 고갈 · 방출은 잃음(횟수와 같음). 누설만 이어짐. */
#define METER_EV_COOK       1u
#define METER_EV_DEPLETION  2u
#define METER_EV_VENT       3u
#define METER_EV_LEAK       4u
#define METER_EV_QUEUE      8u

typedef struct {
    uint8_t kind;               /* METER_EV_* */
    double start_clk;           /* 시작 (clock_s 기준 초, 음수 가능 — 켜기 전) */
    double dur_s;
    double nm3, m3;             /* NAN = 모름 */
} meter_ev_t;

/* 유량에 쓴 차압 센서 (meter_t.src_last · 이벤트 기록 종류 8 의 '쓰는 센서') — 0–2 는 cfg.flow_src 와 같은 번호 */
#define METER_SRC_AVG   0u      /* 두 센서 평균 */
#define METER_SRC_HSC   1u
#define METER_SRC_SDP   2u
#define METER_SRC_MIN   3u      /* 어긋남 상태: 둘 중 작은 유량 */
#define METER_SRC_NONE  4u      /* 쓸 센서 없음 — 유량 0 */
/* '둘 다 나쁨' 까닭 비트 (meter_t.bad_why · 이벤트 기록 종류 9) */
#define METER_BAD_HSC_READ  0x01u   /* HSC 를 한 번도 못 읽음 */
#define METER_BAD_HSC_RANGE 0x02u   /* HSC 가 읽히긴 했는데 다 범위(만점 95 %) 밖 */
#define METER_BAD_SDP_READ  0x04u   /* SDP810 을 한 번도 못 읽음 · 없음 */
#define METER_BAD_SDP_RANGE 0x08u   /* SDP810 이 읽히긴 했는데 다 범위(±480 Pa) 밖 */

#define METER_IDLE_SLOTS   180   /* P_idle 창 최대 3시간(분) */
#define METER_FLAT_SLOTS   48    /* 1분 평균 정압 기억 — 방출 평탄(10분) + 그 앞 30분 견주기 (12/17, 전엔 16) */
#define METER_VMAX_SLOTS   144   /* 방출 높이 배우기: 10분 칸 × 144 = 24시간 */
#define METER_VMAX_MIN     10u
#define METER_EVT_BINS     480   /* 이벤트 중앙값용 30 s 칸, 최대 4시간 */
#define METER_EVT_BIN_S    30.0

typedef struct {
    meter_cfg_t cfg;
    double zero_pa;             /* 영점 Z (설치 때 버튼으로, SDP810 이 있으면 흐름 없을 때 따라감 — 저장은 버튼 값만) */
    double zero_base_pa;        /* 따라가기 기준 = 버튼으로 잡은 영점 (meter_set_zero) */
    double zero_track_s;        /* 켠 뒤 영점을 따라간 시간 (시험 · 로그용) */
    uint32_t zero_limit_hits;   /* 따라가다 한도(±zero_track_max_pa)에 닿은 횟수 — 늘면 앱이 로그 (관 확인) */

    /* 적산 — 정전 뒤에도 이어 가야 해서 바깥에서 저장 · 복원함 */
    double total_nm3;           /* 누적 사용량 (표준) */
    double total_m3;            /* 누적 사용량 (실제 부피) */

    /* 지금 값 */
    double last_flow_m3h;
    double last_flow_nm3h;
    double last_rho;
    double last_t_k;            /* 마지막 가스 온도 K (누설 유량의 Re 용) */

    /* 사용 이벤트 */
    bool evt_active;
    double above_s, below_s;    /* 문턱 넘은 · 밑돈 연속 시간 */
    double cand_nm3, cand_m3, cand_s;   /* 시작 확정 전 쌓는 값 */
    double tail_nm3, tail_m3, tail_s;   /* 끝 확정 전 꼬리(종료 시각 이후 몫) */
    double evt_nm3, evt_m3, evt_s;
    double evt_bins[METER_EVT_BINS];
    uint16_t evt_nbins;
    uint16_t evt_bin_head;
    double bin_acc_flow, bin_acc_s;
    meter_events_t events;

    /* 고갈 */
    double idle_pg[METER_IDLE_SLOTS];
    bool idle_ok[METER_IDLE_SLOTS];
    uint16_t idle_head;
    double depl_s;
    bool depl_latched;
    uint32_t depletions;        /* 고갈 횟수 */

    /* 방출 */
    double flat_pg[METER_FLAT_SLOTS];
    bool flat_fl[METER_FLAT_SLOTS];     /* 그 분에 조리(흐름) 중이었음 — 흐름 때문에 내려간 정압은 '30분 앞' 으로 안 씀 */
    uint16_t flat_n, flat_head;
    uint32_t vent_minutes;      /* 방출 분 수 (누적) */
    float vmax[METER_VMAX_SLOTS];       /* 10분 칸마다 1분 평균 정압 최댓값 (배우기) */
    uint16_t vmax_n, vmax_head;         /* 찬 칸 수 · 다음에 쓸 칸 */
    float vmax_cur;                     /* 지금 칸 */
    uint8_t vmax_cur_n;                 /* 지금 칸에 든 분 수 */
    bool plat_on, plat_rise;            /* 높고 평탄한 구간 안 · 그 구간이 시작될 때 '30분 앞보다 높음' 이 맞았음 */

    /* 흐름 시작 문턱 (cfg.q_start_m3h) */
    bool rec_on;                /* 흐름으로 침 */
    uint8_t rec_n;              /* 문턱 이상으로 이어 읽힌 수 */
    double rec_below_s;         /* 친 뒤 컷오프 아래로 이어진 시간 */

    /* 두 차압 센서 (12/17) */
    bool sdp_seen;              /* 켠 뒤 SDP810 이 한 번이라도 읽힘 (안 읽히는 판은 전과 똑같이 HSC 만) */
    uint8_t src_last;           /* 마지막 읽기에 쓴 센서 METER_SRC_* */
    double m_dp_s, m_dp2, m_dp2_s;          /* 이 분: HSC 가 읽힌 시간 · SDP810 차압 합 · 읽힌 시간 */
    double m_h_in_s, m_d_in_s;              /* 이 분: 범위 안으로 읽힌 시간 */
    double m_pair_s, m_pair_h, m_pair_d;    /* 이 분: 둘 다 범위 안인 시간 · 그때 두 차압 합 */
    uint16_t m_miss;                        /* 이 분: 두 센서 다 못 읽은 읽기 수 (meter_miss) */
    uint8_t mm_streak, mm_ok;               /* 어긋난 분 · 안 어긋난 분 연속 */
    bool mm_on;                             /* '두 센서 어긋남' 상태 */
    uint32_t mm_count;                      /* 상태가 선 횟수 */
    uint8_t bad_streak, bad_ok;
    bool bad_on;                            /* '둘 다 나쁨' 상태 */
    uint8_t bad_why;                        /* 마지막 나쁜 분의 까닭 METER_BAD_* */
    uint32_t bad_count;
    double last_dp_hsc, last_dp_sdp;        /* 지난 분 센서별 평균 (NAN = 없음) — 이벤트 기록 8 · 9 에 실음 */

    /* 누설 B — 12/17: 평균하는 차압 = 유량에 쓴 센서의 차압(평균이면 두 차압의 평균), 누설 유량도 그 차압 · 그 센서들의 C 로 */
    double lw_w_h, lw_w_d;      /* 이 구간에서 HSC · SDP810 이 쓰인 몫(시간) */
    double lw_dp_acc, lw_s;
    uint16_t lw_minutes;
    bool lw_valid;
    uint16_t leak_streak;
    bool leak_active;
    uint32_t leaks;             /* 누설(계량기 뒤) 판정이 꺼짐 → 켜짐으로 바뀐 횟수 (누적, 11/18) */
    double leak_flow_m3h;       /* 마지막 30분 평균 차압으로 구한 누설 유량 */

    /* 이벤트 시작 · 끝 (12/1) — meter_ev_t 설명 */
    double clock_s;             /* 켠 뒤 meter_step dt 합 */
    double last_nf;             /* 마지막 표준 환산 계수 (누설 부피용) */
    double minute_clk;          /* 이 분 시작 */
    double depl_start_clk, depl_m3, depl_nm3;
    bool vent_on;
    double vent_start_clk, vent_m3, vent_nm3;
    double lw_start_clk;        /* 지금 30분 구간 시작 */
    double leak_run_clk;        /* 지금 누설 연속 구간 시작 (누설 중 다시 켜지면 앱이 넣음) */
    double leak_run_m3, leak_run_nm3, leak_run_s;
    meter_ev_t evq[METER_EV_QUEUE];
    uint8_t evq_n;
    uint32_t evq_dropped;       /* 꺼내 가지 않아 버린 수 */

    /* 이 분 누적 */
    uint32_t minute_index;
    double m_s, m_dp, m_pg, m_t, m_patm, m_m3, m_nm3;     /* m_dp = HSC 차압 합 (HSC 가 읽힌 시간 m_dp_s 로 나눔) */
    bool m_flowing, m_oor, m_depl;
} meter_t;

/* 계산식 문서 예제 값으로 채운 기본 설정 */
void meter_default_cfg(meter_cfg_t *cfg);
void meter_init(meter_t *m, const meter_cfg_t *cfg);

/* 센서를 한 번 읽을 때마다 (12/17 부터 늘 1 s — dt_s 에 실제 간격). HSC · SDP810 중 하나는 읽힌 값이어야 함 */
void meter_step(meter_t *m, const meter_sample_t *s, double dt_s);
/* 읽기는 했는데 두 차압 센서 다 못 읽음 (그 읽기는 meter_step 에 안 넣음) — '둘 다 나쁨' 판정용 */
void meter_miss(meter_t *m);

/* 1분마다: 1분 요약을 만들고 방출 · P_idle · 누설 B 를 갱신 */
void meter_minute(meter_t *m, meter_minute_t *out);

/* 영점: 버튼 길게 눌렀을 때, 그동안 읽은 차압 평균을 Z 로 */
void meter_set_zero(meter_t *m, double zero_pa);

/* 끝난 이벤트를 오래된 것부터 하나 꺼냄. 없으면 false */
bool meter_event_pop(meter_t *m, meter_ev_t *out);

/* 흐름이 있나 — 빈 간격을 어떻게 채울지 정할 때 씀 (app_step) */
bool meter_is_flowing(const meter_t *m);

/* 순수 식 (시험 · 다른 모듈에서도 씀) */
double meter_gas_density(double p_abs_pa, double t_k, double molar_kg_mol);
double meter_flow_m3s(double dp_pa, double rho, double c, double throat_d_m, double inlet_d_m);
double meter_gas_viscosity(const meter_cfg_t *c, double t_k);          /* Pa·s */
/* 그 차압에서 쓸 C. re_out 에 Re(고정 C 이면 0). 벤치 venturi.py discharge_coef 와 같은 식 */
double meter_discharge_c(const meter_cfg_t *c, double dp_pa, double rho, double t_k, double *re_out);
/* 같은 식을 SDP810 계수(sdp_c_re_*)로 */
double meter_discharge_c_sdp(const meter_cfg_t *c, double dp_pa, double rho, double t_k, double *re_out);
double meter_normal_factor(double p_abs_pa, double t_k);
double meter_patm_from_altitude(double alt_m);   /* 기압계가 없을 때 · 시험용 */
double meter_median(const double *v, uint16_t n);
