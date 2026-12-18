/* 정전 뒤에도 남겨야 하는 값 두 가지 — nvlog 에 따로 저장
 *   설정(settings): 영점 · 방출 문턱(설치 입력) · LoRa 대역 · 가입 키 · 셀 전압 보정 — 거의 안 바뀜
 *   계수(counter): 누적 사용량 · 순번 · 방출 분 · 고갈 횟수 · 이벤트 수 — 1분마다
 * 바이트로 바꿀 때 순서 · 크기를 고정(작은 쪽 먼저)해서 컴파일러 · 판이 달라도 같은 모양.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "nvlog.h"

#define PERSIST_SETTINGS_LEN  54u   /* 옛 50 · 52 B 판도 읽힘: 빠진 칸은 0 */
#define PERSIST_COUNTER_LEN   53u   /* 옛 38 · 42 · 43 · 49 B 판도 읽힘: 빠진 칸은 0 (11/18, 12/1 이벤트 순번 · 누설 시작 +6 B, 12/7 UDP 순번 +4 B) */
/* 교정값: 형식 1 (40 B) = 형식 1 · 칸 표시 1 · float 8개 (11/24) + 셀 문턱 mV 3개 (12/3, 옛 34 B 판은 0 = 기본값)
 *         형식 2 (54 B, 12/17) = 칸 9–14 가 하나라도 들어 있을 때만 씀 — 아래 cal_pack. 칸 9–14 를 안 넣은 동안은 형식 1 로 저장해
 *         앞 펌웨어(원격 갱신을 되돌린 경우)도 그대로 읽음 */
#define PERSIST_CAL_LEN       54u   /* 읽을 때 준비하는 크기 = 형식 2 (한 칸 NVLOG_MAX_DATA 54 B 에 꼭 맞음) */
#define PERSIST_CAL_V1_LEN    40u
#define CAL_N                 14u
#define CAL_N_V1              8u

typedef struct {
    double zero_pa;          /* 영점 Z */
    double vent_p_pa;        /* 방출 문턱 P_vent (물트랩 높이 × 98.1), 0 = 아직 안 넣음 */
    uint8_t band;            /* LoRa 대역 7 = KR920 · 4 = EU868 */
    bool zero_set;
    bool keys_set;
    bool batt_cal_set;       /* 셀 보정을 한 번 넣었음 (빌드 옵션으로 켤 때마다 다시 맞추지 않게, 11/18) */
    uint8_t dev_eui[8], app_eui[8], app_key[16];
    int16_t batt_cal_mv;     /* 셀 전압 1점 보정값 (생산 때 실제 전압 − 잰 값) */
    uint16_t pg_fs_pa;       /* 정압 센서 만점 Pa — 0 = 기본(ABP2 006KG, 6000). 2.5 kPa 품번으로 바꾸면 2500 (11/17) */
    bool sdp_off;            /* SDP810 끔 (설정 04 00, 11/24) — 기본 0 = 켬. 저장 칸이 54 B 꽉 차서 17번 플래그 바이트의 비트 3 */
    bool zero_auto;          /* 영점을 켤 때 알아서 잡음(사람이 확인 안 함) — 보고에 "영점 없음" 비트를 켜 둠 (값은 버튼으로 잡기 전까지 그대로, 12/17).
                              * 17번 바이트 비트 4. 옛 판은 0 = 버튼으로 잡은 것 (12/3 검수 2번) */
    uint8_t zero_src;        /* 영점을 어떻게 잡았나 (12/17, report.h REPORT_ZERO_M_*: 1 켤 때 HSC 만 · 2 버튼 HSC 만 · 3 SDP810 기준 · 4 원격) —
                              * 17번 바이트 비트 5–7 (0–7). 옛 판은 0 = 모름 → 앱이 zero_auto 로 1 · 2 를 가림 */
} settings_t;

typedef struct {
    double total_nm3;
    double total_m3;
    uint32_t ring_next_seq;  /* 링 순번 (확인용) */
    uint16_t report_seq;     /* 다음 1분 보고 순번 */
    uint32_t vent_minutes;
    uint32_t depletions;
    uint32_t events;
    uint32_t unix_s;         /* 저장한 시각 */
    uint32_t leaks;          /* 누설(계량기 뒤) 켜진 횟수 */
    bool leak_active;        /* 지금 누설 판정 중 — 다시 켠 뒤 같은 누설을 또 세지 않게 */
    uint16_t evt_seq;        /* 다음 이벤트 기록(포트 9) 순번 (12/1) */
    uint32_t leak_start_s;   /* 누설 판정 중이면 그 누설 시작 Unix 초 — 다시 켜도 이벤트 기록 시작을 이음. 0 = 없음 · 모름 (12/1) */
    uint32_t udp_ctr;        /* LTE UDP 순번 ctr 의 예약 끝 — 계량기가 이미 썼을 수 있는 가장 큰 값. 이 값까지만 쓰고,
                              * 넘기 전에 다음 묶음을 먼저 저장 → 다시 켜도 · RTC 가 뒤로 가도 ctr 가 안 되돌아감.
                              * 0 = 아직 없음(옛 판) — 그때는 RTC 초부터 (12/7 검수 막1) */
} counter_t;

/* 계량기 한 대의 교정값 (11/24 검수 2번 — 설계서 2번 "설정값" · 대당 교정). 설정 명령 05 로 넣음.
 * 칸 표시(has)의 비트가 꺼진 칸은 펌웨어 기본값(meter_default_cfg)을 씀 — 기본값이 바뀌면 그대로 따라감.
 * 단위는 사람이 읽기 쉬운 것으로: 목 · 입구 mm, 점성 µPa·s, 분자량 g/mol */
enum {
    CAL_C_RE_A = 0,     /* C = a + b ÷ Re 의 a (0 = C(Re) 끔, 고정 C 0.97) */
    CAL_C_RE_B,         /* b */
    CAL_C_RE_MIN,       /* 이 Re 아래는 끝 값 */
    CAL_THROAT_MM,      /* 목 지름 */
    CAL_INLET_MM,       /* 입구 지름 */
    CAL_VISC_UPAS,      /* 가스 점성 20 °C, µPa·s */
    CAL_VISC_S_K,       /* Sutherland S */
    CAL_MOLAR_GMOL,     /* 가스 평균 분자량 */
    /* 12/17 유섭님 (칸 9–14) */
    CAL_SDP_C_RE_A,     /* SDP810 용 C = a + b ÷ Re 의 a (0 = 고정 C) */
    CAL_SDP_C_RE_B,     /* b */
    CAL_SDP_C_RE_MIN,   /* Re 최소 — 정수로 저장 (100–60000) */
    CAL_Q_START,        /* 흐름 시작 문턱 m³/h (0 = 끔) — 0.0001 단위로 저장 */
    CAL_FLOW_SRC,       /* 0 두 센서 평균 · 1 HSC 만 · 2 SDP810 만 */
    CAL_ZERO_MODE,      /* 영점 방식 비트: 0 켤 때 영점 · 1 SDP810 따라가기 · 2 버튼 영점 · 3 원격 영점 (기본 15 = 다 켬) */
};
typedef struct {
    uint16_t has;       /* 비트 k = v[k] 를 넣었음 (12/17: 16비트) */
    float v[CAL_N];
    /* 셀 문턱 (설정 명령 09, 12/3 유섭님) — 0 = 펌웨어 기본값. 교정값과 같은 저장 칸에 둠(설정 칸 54 B 가 꽉 참).
     * [0] 보내기 멈춤 · [1] 다시 보냄 · [2] LTE 켜기 최소 (app.h APP_BATT_OFF_MV · APP_BATT_ON_MV · APP_LTE_MIN_MV) */
    uint16_t thr_mv[3];
} cal_t;

void settings_default(settings_t *s);
size_t settings_pack(const settings_t *s, uint8_t *out);   /* PERSIST_SETTINGS_LEN 바이트 */
void settings_unpack(const uint8_t *in, settings_t *s);
size_t counter_pack(const counter_t *c, uint8_t *out);     /* PERSIST_COUNTER_LEN 바이트 */
void counter_unpack(const uint8_t *in, counter_t *c);

/* nvlog 위에서 바로 읽고 쓰기 */
nvlog_err_t settings_load(const nvlog_t *l, settings_t *s);   /* 없으면 기본값 + NVLOG_E_EMPTY */
nvlog_err_t settings_save(nvlog_t *l, const settings_t *s);
nvlog_err_t counter_load(const nvlog_t *l, counter_t *c);
nvlog_err_t counter_save(nvlog_t *l, const counter_t *c);
/* 쓴 길이를 돌려줌: 칸 9–14 가 없으면 형식 1 (40 B), 있으면 형식 2 (54 B):
 *   0 형식 2 · 1–2 칸 표시(작은 쪽 먼저) · 3–34 칸 1–8 float · 35–40 셀 문턱 3개 · 41–48 칸 9 · 10 float ·
 *   49–50 칸 11(정수) · 51–52 칸 12(0.0001 m³/h) · 53 칸 13(비트 0–1) + 칸 14(비트 4–7) */
size_t cal_pack(const cal_t *c, uint8_t *out);              /* out 은 PERSIST_CAL_LEN 바이트 */
void cal_unpack(const uint8_t *in, cal_t *c);               /* in 은 PERSIST_CAL_LEN 바이트 (짧은 기록은 0 으로 채운 것) */
/* 칸 k 의 값을 저장되는 눈금으로 (칸 11–14 만 바뀜) — 앱이 명령을 받을 때 이걸로 맞춰 두어 다시 켜도 같은 값 */
float cal_quant(unsigned k, float v);
nvlog_err_t cal_load(const nvlog_t *l, cal_t *c);           /* 없으면 has 0 + NVLOG_E_EMPTY */
nvlog_err_t cal_save(nvlog_t *l, const cal_t *c);

/* 외부 플래시 자리 (W25Q128 위 4 MB, 링 12 MB 바로 뒤) */
#define PERSIST_SETTINGS_BASE  0xC00000u   /* 섹터 2개 */
#define PERSIST_COUNTER_BASE   0xC02000u   /* 섹터 2개 */
#define PERSIST_CAL_BASE       0xC04000u   /* 섹터 2개 — 교정값은 늘 외부 플래시(EDATA 4섹터는 설정 · 계수로 꽉 참, 거의 안 바뀜) */
