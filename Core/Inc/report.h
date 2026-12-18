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
 *               · 8 두 차압 센서 어긋남 · 9 차압 센서 둘 다 나쁨 · 10 영점 · 11 교정값 바뀜 (8–11 은 12/17, 아래)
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
 *   14  1  비트 k = 칸 k 를 명령으로 넣음(0 = 펌웨어 기본값) · 15–19 0xFF
 *
 * 차압 센서 상태 (종류 8 · 9, 12/17 유섭님 — 판정은 meter.h meter_cfg_t sens_*): 배터리 없음 의심(5 · 6)처럼 상태가 선 때 하나,
 *   그 뒤 풀릴 때까지 한 시간마다 하나, 풀릴 때 하나. 시작 = 상태가 선 때(세 기록이 다 같음). 8–19 바이트:
 *    8  4  길이 초 — 상태가 선 때부터 지금까지 (선 때 기록은 0, 풀릴 때 기록은 이어진 시간)
 *   12  2  지난 분 HSC 평균 차압 0.01 Pa (부호, 영점 뺀 값) · 14  2  지난 분 SDP810 평균 차압 0.01 Pa (부호) — 없으면 0x8000, ±327.67 Pa 로 자름
 *   16  1  종류 8: 유량에 쓰는 센서 (0 평균 · 1 HSC · 2 SDP810 · 3 둘 중 작은 쪽 · 4 없음 — meter.h METER_SRC_*)
 *          종류 9: 까닭 비트 (0 HSC 못 읽음 · 1 HSC 범위 밖 · 2 SDP810 못 읽음 · 없음 · 3 SDP810 범위 밖 — METER_BAD_*)
 *   17  1  단계: 0 선 때 · 1 이어지는 중 · 2 풀림        18–19 0xFF
 *
 * 영점 (종류 10, 12/17 — app.h 영점 절차): 영점이 바뀔 때마다 하나 + 버튼 · 원격 명령이 거절될 때마다 하나. 시작 = 그때 시각. 8–19 바이트:
 *    8  2  앞 영점 0.01 Pa (부호, 없었으면 0x8000) · 10  2  지금 영점 0.01 Pa (거절이면 앞 영점 그대로)
 *   12  1  방법: 0 안 해 봄 · 1 켤 때 HSC 만(임시) · 2 버튼 HSC 만 · 3 SDP810 기준(켤 때 · 버튼) · 4 원격 명령(SDP810 기준)
 *   13  1  결과: 0 잡음 · 1 SDP810 값이 없음 · 2 흐름 있음(|SDP810| > 1 Pa) · 3 흔들림(차이의 최대 − 최소 ≥ 3 Pa) · 4 차이 평균이 ±20 Pa 넘음
 *                · 5 읽은 값이 모자람 · 6 영점 방식 설정(zero_mode)이 막음 · 7 HSC 평균이 ±50 Pa 넘음 · 8 잡았지만 저장 실패
 *   14  2  그동안 SDP810 평균 0.01 Pa (부호, 없으면 0x8000)
 *   16  2  잰 값 0.01 Pa (부호): SDP810 기준이면 (HSC 원값 − SDP810) 의 평균, HSC 만이면 HSC 원값 평균 — 없으면 0x8000
 *   18  1  흔들림(최대 − 최소) 0.1 Pa (0–25.4, 넘으면 254 · 없으면 255)
 *   19  1  누가: 1 켤 때 · 2 버튼 · 3 원격 명령
 *
 * 교정값 바뀜 (종류 11, 12/17): 교정 명령 05 를 받아들일 때마다 하나 (05 FF '보고만' 은 빼고). 시작 = 그때 시각. 8–19 바이트:
 *    8  2  바뀐 칸 표시 (비트 k = 칸 k+1 의 쓰는 값이 바뀜, 0 = 같은 값)
 *   10  1  바뀐 칸 중 가장 낮은 번호 (1–14, 없으면 0)      11  1  온 길: 0 모름 · 1 LoRa · 2 LTE(서명된 UDP 대답)
 *   12  4  그 칸의 앞 값 float32 · 16  4  새 값 float32 (없으면 둘 다 0xFFFFFFFF). 나머지 칸의 새 값은 뒤따르는 포트 4 교정값 보고에
 *
 * 시계 맞춤 (종류 12, 12/17): 망 · 서버 시각으로 RTC 를 고칠 때 하나 — 2 s 넘게 어긋나 고쳤거나 · 그 앞 시계가 안 맞춘 시계였을 때.
 *   서버는 (새 − 앞)만큼 그 앞 기록의 시각을 고침. 시작 = 새 시각. 8–19 바이트:
 *    8  4  앞 RTC Unix 초 · 12  4  새 Unix 초
 *   16  1  비트 0 = 앞 시계가 안 맞춘 시계였음 (RTC 가 2026 앞 — 그동안 1분 보고에 TIME_UNSYNCED)
 *   17  1  온 길: 1 LoRa(망 시각) · 2 LTE(서버 대답 T 줄)      18–19 0xFF
 *
 * 켜짐 (종류 13, 12/17): 켤 때마다 하나 + 그 뒤 24시간마다 하나('주기' — 서버가 지금 도는 판을 늘 알게). 시작 = 그때 시각. 8–19 바이트:
 *    8  1  아래 4비트 = 까닭: 0 전원 · 1 리셋 핀 · 2 워치독 · 3 오류 · 4 소프트웨어 · 5 모름 (wdg.h wdg_cause_t) · 6 주기
 *          위 4비트 = 이번 켜짐의 까닭 (0–5 — '주기' 기록에서도 마지막으로 켠 까닭이 보이게)
 *    9  1  오류 코드 (wdg.h WDG_FAULT_*, 오류가 아니면 0) · 10  1  이어진 이상 재시작 수 (켤 때 값, 255 에서 멈춤)
 *   11  1  비트 0 = 켤 때 LTE 표식이 남아 있었음(LTE 를 켜는 · 쓰는 중에 재시작됨) · 비트 1 = 그것을 LTE 실패로 셈(까닭이 전원 · 워치독 · 오류 · 모름일 때)
 *          비트 2 = 링(외부 플래시)을 못 씀 · 비트 3 = 원격 갱신 시험 중인 판 · 위 4비트 = 표식이 남은 채 이어서 켜진 수 (0–15)
 *   12  4  오류 주소 (오류가 아니면 0) · 16  4  지금 도는 판 번호 FW_VERSION
 *
 * LTE 연결 요약 (종류 14, 12/17): 실패한 연결 뒤 처음 서버 대답을 받은 연결에서 하나, 실패가 없어도 24시간마다 하나(대답을 받은 연결에서).
 *   시작 = 그때 시각. 8–19 바이트:
 *    8  2  지난 요약 뒤 실패한 연결 수 (RAM 셈 — 다시 켜면 0 부터, 표식이 남은 채 켜진 것은 1 로 셈)
 *   10  1  이 연결 앞까지 이어진 실패 수 (백업 칸 — 워치독 · 오류 · 순간 정전 재시작에도 남음, 255 에서 멈춤)
 *   11  1  아래 4비트 = 이 연결 앞에 쓰던 간격 단계 (0 = 1 h · 1 = 2 h · 2 = 4 h · 3 = 6 h) · 비트 4 = 주기 기록(실패 없이 24시간)
 *          비트 5 = 간격 늘리기가 켜진 빌드 · 비트 6 = UDP 길
 *   12  1  마지막 실패의 결과 (lte.h lte_code_t · 0xF0 = 켤 때 표식이 남아 있었음 · 0xFF = 실패 없음)
 *   13  1  마지막 실패의 데이터 결과 (lte_data_t · 결과가 0xF0 이면 켠 까닭 0–5 · 0xFF = 실패 없음)
 *   14  2  마지막 실패의 오류 번호 (데이터 결과 7 이상이면 연결 오류 번호 link_err, 아니면 망 거절 사유 · 실패 없음 0xFFFF)
 *   16  1  마지막으로 읽은 신호 +CSQ (0–31, 99 = 모름) · 17  1  0xFF
 *   18  2  지난 요약 뒤 모듈을 켜 둔 초 (65535 에서 멈춤) */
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
#define REPORT_EV_SENS_MISMATCH 8u  /* 두 차압 센서 어긋남 (12/17) */
#define REPORT_EV_SENS_BAD     9u   /* 차압 센서 둘 다 나쁨 (12/17) */
#define REPORT_EV_ZERO         10u  /* 영점 잡음 · 거절 (12/17) */
#define REPORT_EV_CAL          11u  /* 교정값 바뀜 (12/17) */
#define REPORT_EV_CLOCK        12u  /* 시계 맞춤 (12/17) */
#define REPORT_EV_BOOT         13u  /* 켜짐 · 하루 한 번 (12/17) */
#define REPORT_EV_LTE          14u  /* LTE 연결 요약 (12/17) */
#define REPORT_EV_MAX          REPORT_EV_LTE
#define REPORT_EV_NONE32       0xFFFFFFFFu
#define REPORT_EV_NONE16       0x8000u
#define REPORT_EV_EXT_LEN      12u
/* 종류 8 · 9 단계 */
#define REPORT_SENS_ONSET      0u
#define REPORT_SENS_ONGOING    1u
#define REPORT_SENS_END        2u
/* 종류 10 방법(= 영점 출처, 교정값 보고에도 실음) · 결과 · 누가 */
#define REPORT_ZERO_M_NONE     0u
#define REPORT_ZERO_M_BOOT     1u   /* 켤 때 HSC 만 (임시) */
#define REPORT_ZERO_M_BUTTON   2u   /* 버튼 HSC 만 */
#define REPORT_ZERO_M_SDP      3u   /* SDP810 기준 (켤 때 · 버튼) */
#define REPORT_ZERO_M_REMOTE   4u   /* 원격 명령 (SDP810 기준) */
#define REPORT_ZERO_R_OK       0u
#define REPORT_ZERO_R_NO_SDP   1u
#define REPORT_ZERO_R_FLOW     2u
#define REPORT_ZERO_R_SPREAD   3u
#define REPORT_ZERO_R_OFFSET   4u
#define REPORT_ZERO_R_FEW      5u
#define REPORT_ZERO_R_MODE     6u
#define REPORT_ZERO_R_HSC_BIG  7u
#define REPORT_ZERO_R_SAVE     8u
#define REPORT_ZERO_BY_BOOT    1u
#define REPORT_ZERO_BY_BUTTON  2u
#define REPORT_ZERO_BY_REMOTE  3u
/* 종류 12 온 길 · 종류 13 까닭 · 표시 비트 · 종류 14 표시 */
#define REPORT_CLOCK_LORA      1u
#define REPORT_CLOCK_LTE       2u
#define REPORT_BOOT_PERIODIC   6u   /* 0–5 는 wdg.h wdg_cause_t 그대로 */
#define REPORT_BOOT_F_MARK     0x01u
#define REPORT_BOOT_F_COUNTED  0x02u
#define REPORT_BOOT_F_RING_DEAD 0x04u
#define REPORT_BOOT_F_TRIAL    0x08u
#define REPORT_LTE_F_PERIODIC  0x10u
#define REPORT_LTE_F_BACKOFF   0x20u
#define REPORT_LTE_F_UDP       0x40u
#define REPORT_LTE_CODE_MARK   0xF0u    /* 마지막 실패 = 켤 때 표식이 남아 있었음 */
#define REPORT_LTE_NONE        0xFFu

typedef struct {
    uint8_t kind;           /* REPORT_EV_* */
    uint16_t seq;
    uint32_t start_s;
    uint32_t dur_s;
    double nm3;             /* 표준 부피 — NAN = 모름 · 넘침 */
    double m3;              /* 실제 부피 */
    uint16_t thr_mv[3];     /* 종류 7 만: 멈춤 · 다시 · LTE 최소 mV */
    uint8_t thr_set;        /* 종류 7 만: 비트 k = thr_mv[k] 를 명령으로 넣음 */
    uint8_t ext[REPORT_EV_EXT_LEN];   /* 종류 8–14 만: 8–19 바이트 그대로 (위 표 — 아래 report_ev_* 가 채움) */
} report_event_t;

size_t report_event_encode(const report_event_t *e, uint8_t out[REPORT_EVENT_LEN]);
/* 길이 20 · 형식 1 · 종류 1–14 일 때만 true. 종류 8 · 9 는 dur_s 도 채움, 8–14 는 부피 NAN */
bool report_event_decode(const uint8_t *in, size_t len, report_event_t *e);
/* 종류 8–11 기록 채우기 (12/17, 위 표). 순번은 보낼 때 매김 */
void report_ev_sens(report_event_t *e, uint8_t kind, uint32_t start_s, uint32_t dur_s, double dp_hsc_pa, double dp_sdp_pa,
                    uint8_t info, uint8_t phase);
void report_ev_zero(report_event_t *e, uint32_t unix_s, double old_pa, double new_pa, uint8_t method, uint8_t result,
                    double sdp_pa, double meas_pa, double spread_pa, uint8_t by);
void report_ev_cal(report_event_t *e, uint32_t unix_s, uint16_t changed, uint8_t field, uint8_t via, float old_v, float new_v);
/* 종류 12–14 기록 채우기 (12/17, 위 표) */
void report_ev_clock(report_event_t *e, uint32_t old_s, uint32_t new_s, bool unsynced, uint8_t via);
void report_ev_boot(report_event_t *e, uint32_t unix_s, uint8_t reason, uint8_t boot_cause, uint8_t code, uint32_t streak, uint8_t flags,
                    uint8_t mark_run, uint32_t pc, uint32_t fw_ver);
void report_ev_lte(report_event_t *e, uint32_t unix_s, uint32_t fails, uint32_t streak, uint8_t step, uint8_t flags, uint8_t code,
                   uint8_t data, uint16_t err, uint8_t csq, uint32_t on_s);
/* 0.01 Pa 부호 16비트 (NAN → 0x8000, ±327.67 Pa 로 자름) · 되돌리기 (0x8000 → NAN) */
uint16_t report_pa16(double pa);
double report_unpa16(uint16_t v);

/* 셀 전압 → 배터리 비트 (오르내림 폭 50 mV: 내려갈 땐 문턱 − 50, 다시 올라갈 땐 문턱 + 50) */
uint16_t report_battery_flags(uint16_t batt_mv, uint16_t prev_flags);
