/* 1분 보고 묶기 — LoRa 로 보내는 34바이트 (KR920 · EU868 가장 느린 속도 한도 51 B 안)
 *
 * 형식 v3(12/1 유섭님): v2 28바이트 뒤에 6바이트(함체 안 온도 · 실제 부피 누적)를 붙임.
 * v2(11/24, 다음 판 센서 추가): v1 24바이트 뒤에 4바이트(SDP810 · DS18B20).
 * 모든 값은 큰 쪽 먼저(big-endian), 범위를 넘으면 끝값으로 자르고 CLIPPED 표시.
 *
 *  자리  크기  항목            단위 · 눈금                 범위
 *   0    1    형식 버전        3                           —
 *   1    2    순번            0–65535 돌아감               —
 *   3    4    시각            Unix 초 (UTC)                —
 *   7    4    누적 사용량      0.1 L = 0.0001 Nm³          0–429,496 Nm³
 *  11    2    1분 평균 유량    1 L/h (표준)                0–65.5 Nm³/h
 *  13    2    정압            1 Pa, 부호 있음             ±32,767 Pa
 *  15    2    평균 차압        0.05 Pa, 부호 있음 (영점 뺀 값)  ±1,638 Pa
 *  17    2    가스 온도        0.1 °C, 부호 있음           ±3,276 °C
 *  19    2    대기압          1 Pa, 50,000 Pa 를 뺀 값     50,000–115,535 Pa
 *  21    1    배터리          10 mV, 2.5 V 를 뺀 값        2.50–5.05 V
 *  22    2    상태 비트        아래 REPORT_F_*              —
 *  24    2    SDP810 차압     0.02 Pa, 부호 있음, 1분 평균  ±655 Pa   없으면 0x8000
 *  26    2    DS18B20 온도    0.01 °C, 부호 있음           ±327 °C   없으면 0x8000
 *  28    2    함체 안 온도     0.01 °C, 부호 있음, 1분 평균  ±327 °C   없으면 0x8000  (v3)
 *  30    4    누적 실제 부피   0.1 L = 0.0001 m³ (온도 · 압력 환산 전)  0–429,496 m³  (v3)
 *
 * 가스 온도(17번)는 계산에 쓴 값: DS18B20 이 있으면 그 값, 없으면 BMP280 칩 온도(11/26 BMP390 대신) — 12/1 그대로.
 * 함체 안 온도(28번)는 기압계(BMP280 · BME280) 칩 온도 — 기압계가 없는 판(PCB3_2)이나 그 분에 한 번도 못 읽었으면 0x8000.
 * 24 · 26 번은 비교 시험용 원래 값 — 센서가 없는 판(PCB3_2 등)에선 늘 0x8000.
 * v1(24 B) · v2(28 B)도 풀 수 있음(없는 칸은 NAN). 링에 남은 v2 기록은 다시 보낼 때도 v2 그대로 나감.
 *
 * 자릿수는 서버 담당과 맞출 때 바꿀 수 있음 — 바꾸면 형식 버전을 올림.
 * 서버 쪽 풀기 참고: tools/report_decode.py
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define REPORT_VERSION   3u
#define REPORT_LEN       34u
#define REPORT_V2_LEN    28u
#define REPORT_V1_LEN    24u
#define REPORT_NONE16    0x8000u   /* 24 · 26 · 28 번 "값 없음" */

/* 상태 비트 */
#define REPORT_F_FLOWING        (1u << 0)   /* 이 분에 조리(사용 이벤트) 중이었음 */
#define REPORT_F_VENTING        (1u << 1)   /* 방출 중인 분 */
#define REPORT_F_DEPLETED       (1u << 2)   /* 고갈 상태였음 */
#define REPORT_F_LEAK_B         (1u << 3)   /* 계량기 뒤 누설 판정 중 */
#define REPORT_F_OUT_OF_RANGE   (1u << 4)   /* 차압 · 정압이 센서 만점 95 % 넘음 */
#define REPORT_F_BATT_WARN      (1u << 5)   /* 셀 3.5 V 아래 (경고) */
#define REPORT_F_BATT_QUALITY   (1u << 6)   /* 셀 3.35 V 아래 (품질 B) */
#define REPORT_F_ZERO_UNSET     (1u << 7)   /* 영점을 아직 안 잡음 */
#define REPORT_F_TIME_UNSYNCED  (1u << 8)   /* 시계가 맞춰지지 않음 — 시각 믿지 말 것 */
#define REPORT_F_RESENT         (1u << 9)   /* 못 보냈다가 나중에 다시 보낸 기록 */
#define REPORT_F_CLIPPED        (1u << 10)  /* 어떤 값이 범위를 넘어 잘림 */
#define REPORT_F_INCOMPLETE     (1u << 11)  /* 이 분의 측정 시간이 54 s 미만 */
#define REPORT_F_BOOT           (1u << 12)  /* 켠 뒤 첫 기록 (11/17 추가, 형식 v1 그대로 — 전엔 늘 0) */
#define REPORT_F_FAULT_RESET    (1u << 13)  /* 워치독 · 오류로 재시작한 뒤 첫 기록 */
#define REPORT_F_BATT_OFF       (1u << 14)  /* 셀이 낮아 이 기록 뒤 보내기를 멈춤 — 재기 · 기록은 계속, 셀이 오르면 밀린 것을 보냄 (12/1) */
#define REPORT_F_BARO_HELD      (1u << 15)  /* 이 분에 기압을 못 잰 때가 있음 — 마지막 값(처음엔 해수면 값)으로 계산 (11/18) */

typedef struct {
    uint16_t seq;
    uint32_t unix_s;
    double total_nm3;       /* 누적 사용량 */
    double flow_nm3h;       /* 1분 평균 표준 유량 */
    double pg_pa;           /* 정압 */
    double dp_pa;           /* 평균 차압 (영점 뺀 값) */
    double t_c;             /* 가스 온도 */
    double patm_pa;         /* 대기압 */
    uint16_t batt_mv;       /* 셀 전압 */
    uint16_t flags;         /* REPORT_F_* */
    double sdp_dp_pa;       /* SDP810 1분 평균 차압 — NAN = 없음 */
    double t_probe_c;       /* DS18B20 온도 — NAN = 없음 */
    double t_box_c;         /* 함체 안 온도 (기압계 칩) — NAN = 없음 (v3) */
    double total_m3;        /* 누적 실제 부피 — 풀 때 v1 · v2 면 NAN (v3) */
    uint8_t version;        /* 풀 때 채움: 1 · 2 · 3 (묶을 땐 안 봄) */
} report_t;

/* 묶기: out 에 REPORT_LEN 바이트를 씀. 잘린 값이 있으면 CLIPPED 를 켜서 씀. 쓴 길이를 돌려줌. */
size_t report_encode(const report_t *r, uint8_t out[REPORT_LEN]);

/* 풀기: v3(34 B) · v2(28 B, 28 · 30 번 칸은 NAN) · v1(24 B, 24 번부터 NAN)이면 true */
bool report_decode(const uint8_t *in, size_t len, report_t *r);

/* 묶은 1분 보고(v1–v3)에 '다시 보냄' 비트를 켬 — 다른 바이트는 그대로 (12/1).
 * 모르는 모양이면 false */
bool report_set_resent(uint8_t *b, size_t len);
/* 묶은 1분 보고의 순번 (1–2 번). 모르는 모양이면 false */
bool report_peek_seq(const uint8_t *b, size_t len, uint16_t *seq);

/* 횟수 보고 (LoRa 포트 3, 11/18) — 1분 보고와 따로 보냄
 *   바이트  크기  내용 (큰 쪽 먼저)
 *    0     1    형식 버전 1
 *    1     2    보낼 때 마지막 1분 보고 순번 (어느 보고 뒤의 횟수인지)
 *    3     4    조리 이벤트 수 (끝난 것)
 *    7     4    가스 고갈 수
 *   11     4    방출 분 수
 *   15     4    누설(계량기 뒤) 판정이 새로 켜진 수
 * 모두 켠 뒤부터가 아니라 처음부터 쌓인 값(저장됨) → 하나를 놓쳐도 다음 것으로 따라잡음. 서버는 앞 값과의 차이로 셈. */
#define REPORT_COUNTS_LEN      19u
#define REPORT_COUNTS_VERSION  1u

typedef struct {
    uint16_t seq;
    uint32_t cooking, depletions, vent_minutes, leaks;
} report_counts_t;

size_t report_counts_encode(const report_counts_t *c, uint8_t out[REPORT_COUNTS_LEN]);
bool report_counts_decode(const uint8_t *in, size_t len, report_counts_t *c);

/* 이벤트 기록 (LoRa 포트 9, 12/1 유섭님) — 끝난 이벤트 하나에 20 B, 큰 쪽 먼저. 링에 넣고 못 보낸 것은 7일 안에서 다시 보냄
 *   바이트  크기  내용
 *    0     1    형식 1
 *    1     1    종류: 1 조리 · 2 고갈 · 3 방출 · 4 계량기 뒤 누설 · 5 배터리 없음 의심 · 6 배터리 돌아옴 (5 · 6 은 12/2) · 7 셀 문턱 (12/3)
 *    2     2    이벤트 순번 (1분 보고 순번과 따로, 저장돼 다시 켜도 이어짐)
 *    4     4    시작 Unix 초
 *    8     4    길이 초 (끝 = 시작 + 길이)
 *   12     4    표준 부피 0.1 L (Nm³ × 10000)
 *   16     4    실제 부피 0.1 L (m³ × 10000)
 * 부피가 넘치거나 모르면(NAN) 0xFFFFFFFF — 풀면 NAN. 시작 · 끝을 어떻게 정하는지는 meter.h meter_ev_t.
 * LTE 로는 "<DevEUI>,9,<40 hex>" 한 줄. 1분 보고 '받음 알림(ack)' 대상 아님 — 송신 끝이면 보냄으로 침
 *
 * 배터리 없음 의심 (종류 5 · 6, 12/2 유섭님 — 판정은 app.h APP_BATT_GONE_*): 1분 보고(34 B) · 상태 비트 16개는 그대로 두고 여기에 실음.
 *   옛 수신기는 모르는 종류를 '모름' 으로 받아 둠 (tools/report_decode.py · ChirpStack 코덱 둘 다 거부 안 함).
 *   5 = 의심 중: 의심이 선 때 하나, 그 뒤 풀릴 때까지 APP_BATT_GONE_REPEAT_S 마다 하나 — 시작 = 의심이 선 때, 길이 = 그때부터 지금까지
 *       (같은 의심이면 시작이 같고 길이만 늘어남 → 서버는 시작이 같은 5 를 한 줄로 보고 마지막으로 본 때를 고침).
 *   6 = 풀림(배터리 돌아옴): 한 번 — 시작 = 그 의심이 선 때, 길이 = 의심이 이어진 시간.
 *   부피 두 칸은 둘 다 0xFFFFFFFF (뜻 없음)
 *
 * 셀 문턱 (종류 7, 12/3 유섭님 — app.h APP_CFG_BATT): 명령 09 를 받을 때마다 · 넣은 값이 있으면 켤 때 한 번. 시작 = 그때 시각, 8–19 바이트는 아래처럼 바꿔 씀
 *    8  2  보내기 멈춤 mV · 10  2  다시 보냄 mV · 12  2  LTE 켜기 최소 mV (지금 쓰는 값, 큰 쪽 먼저)
 *   14  1  비트 k = 칸 k 를 명령으로 넣음(0 = 펌웨어 기본값) · 15–19 0xFF */
#define REPORT_EVENT_LEN       20u
#define REPORT_EVENT_VERSION   1u
#define REPORT_EVENT_PORT      9u
#define REPORT_EV_COOK         1u
#define REPORT_EV_DEPLETION    2u
#define REPORT_EV_VENT         3u
#define REPORT_EV_LEAK         4u
#define REPORT_EV_BATT_GONE    5u   /* 배터리 없음 의심 (12/2) */
#define REPORT_EV_BATT_BACK    6u   /* 배터리 돌아옴 — 의심 풀림 (12/2) */
#define REPORT_EV_BATT_THR     7u   /* 셀 문턱 (12/3) */
#define REPORT_EV_MAX          REPORT_EV_BATT_THR
#define REPORT_EV_NONE32       0xFFFFFFFFu

typedef struct {
    uint8_t kind;           /* REPORT_EV_* */
    uint16_t seq;
    uint32_t start_s;
    uint32_t dur_s;
    double nm3;             /* 표준 부피 — NAN = 모름 · 넘침 */
    double m3;              /* 실제 부피 */
    uint16_t thr_mv[3];     /* 종류 7 만: 멈춤 · 다시 · LTE 최소 mV */
    uint8_t thr_set;        /* 종류 7 만: 비트 k = thr_mv[k] 를 명령으로 넣음 */
} report_event_t;

size_t report_event_encode(const report_event_t *e, uint8_t out[REPORT_EVENT_LEN]);
/* 길이 20 · 형식 1 · 종류 1–7 일 때만 true */
bool report_event_decode(const uint8_t *in, size_t len, report_event_t *e);

/* 셀 전압 → 배터리 비트 (오르내림 폭 50 mV: 내려갈 땐 문턱 − 50, 다시 올라갈 땐 문턱 + 50) */
uint16_t report_battery_flags(uint16_t batt_mv, uint16_t prev_flags);
