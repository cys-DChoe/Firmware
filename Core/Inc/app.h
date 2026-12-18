/* 계량기 전체 흐름 — 센서 → 계산 → 1분 기록 저장 → LoRa 보고 → 잠 (설계서 "동작 흐름" 그림)
 *
 * 하드웨어는 app_hw_t 콜백과 이미 열어 둔 링 · 저장 · LoRa 모듈로만 만짐 → 맥에서 가짜 부품으로 통째로 시험함.
 *
 * 한 번 깰 때마다 app_step() — 12/17 유섭님: 늘 1 s 마다 (1분 기록 = 1 s 값 60개의 평균, 이벤트는 낱 읽기로 판정):
 *   1) 센서 읽기 → 계산(meter_step)
 *   2) LoRa 모듈 소식 처리 (가입됨 · 송신 끝 → 링에 "보냄" 표시)
 *   3) 1분이 넘었으면: 1분 요약 → 24 B 보고 → 링에 저장 → 누적량 저장 → 바로 보냄
 *   4) 보낼 게 없으면 7일 안의 안 받은(받음 알림 기준) · 못 보낸 기록을 하나 다시 보냄 (20 s 에 한 번, 아래 APP_CFG_ACK)
 *   5) 가입 안 돼 있으면 10분마다 다시 가입
 *      모듈 소식(송신 끝 60 s · 가입 결과 300 s)이 안 오면 놓친 것으로 보고 풂. 무응답 · 놓침이 3번 이어지면
 *      모듈 리셋 → 속도 · 설정 · 가입을 처음부터. 켤 때 모듈이 답 없었어도 10분마다 다시 해 봄
 *   6) 시계: 가입하면 망에 시각을 물어(AT+TIMEREQ=1) 송신이 끝날 때마다 AT+LTIME 을 읽고,
 *      맞는 시각이 오면 RTC 를 고친 뒤 하루 동안 쉼. 시계가 뛰면 적산 · 분 경계도 같이 옮김
 *   → 다음에 깰 때까지 ms (1 s — 보드는 RTC 초 경계에 맞춰 잠, lowpower.h lp_align_1s)
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "batt.h"
#include "meter.h"
#include "nvlog.h"
#include "persist.h"
#include "rak3172.h"
#include "report.h"
#include "ring.h"
#include "lte.h"
#include "ota.h"

#define APP_LORA_PORT        1u      /* 1분 보고 형식 v1 */
/* 설정 바꾸기 (서버 → 계량기, 내려받기 포트 10) — 형식은 서버 담당과 맞출 때 같이 확정
 *   01 hh ll : 정압 센서 만점 Pa (big-endian, 1000 – 40000). 센서를 다른 범위 품번으로 갈았을 때.
 *   0 이면 기본값(6000)으로. 받으면 바로 적용하고 설정에 저장. */
#define APP_CFG_PORT         10u
#define APP_CFG_PG_FS        0x01u
#define APP_CFG_LTE_TEST     0x02u   /* 02 : LTE 켜기 · 망 확인 · 끄기 한 번 (1차 시험) */
/*   03 hh ll : 방출 기준(물트랩 압력) Pa (big-endian, 100 – 지금 정압 센서 만점). 소화조마다 달라 설치 때 넣음
 *   (물 높이 cm × 98.1 — 10 cm = 981, 20 cm = 1962). 0 이면 기본값(물 20 cm)으로. 받으면 바로 적용 · 저장.
 *   이 값 근처에서 정압이 10분 평평하고 유량이 0 인 분을 '방출'로 셈 (11/18) */
#define APP_CFG_VENT_P       0x03u
#define APP_VENT_P_MIN_PA    100u
/*   04 vv : SDP810 끄기 · 켜기 (vv 00 = 끔, 01 = 켬). PCB3_3 비교 시험이 끝나면 꺼서 전류를 아낌(설계서 판 구분 3번, 11/24).
 *   받으면 바로 적용 · 저장, 같은 값이면 다시 저장 안 함. 판에 SDP810 자리가 없으면(PCB3_2) 저장만 하고 늘 꺼진 그대로 */
#define APP_CFG_SDP          0x04u
/*   05 kk vvvvvvvv [kk vvvvvvvv …] : 교정값 칸 kk 에 float32(큰 쪽 먼저) — 계량기 한 대마다
 *     (11/24 검수 2번, persist.h cal_t). 같이 바뀌어야 하는 a · b · Re 최소는 한 명령에 담아 보낼 것(검수 2차 중간)
 *     01 a (C = a + b ÷ Re, 0 = 고정 C 0.97) · 02 b · 03 Re 최소(아래는 끝 값) · 04 목 지름 mm · 05 입구 지름 mm
 *     06 가스 점성 20 °C µPa·s · 07 Sutherland S K · 08 가스 분자량 g/mol
 *     12/17 유섭님 (칸 09–0E — 값은 다 float32 로 보냄):
 *     09 SDP810 용 a (0.5–1.2, 0 = 고정 C · 기본 0.93671) · 0A SDP810 용 b (±5000 · 기본 −134.55)
 *     0B SDP810 용 Re 최소 (100–60000, 정수로 반올림 · 기본 1774)
 *     0C 흐름 시작 문턱 m³/h (0–1.0, 0.0001 단위로 반올림 · 기본 0 = 끔 — 켤 땐 0.20 ≈ 차압 15 Pa, meter.h q_start_m3h)
 *     0D 유량에 쓸 센서: 0 두 센서 평균(기본) · 1 HSC 만 · 2 SDP810 만 (그 센서를 못 쓰면 남은 쪽으로)
 *     0E 영점 방식 비트 (0–15, 기본 15 = 다 켬 '자동'): 비트 0 켤 때 영점 · 1 SDP810 따라가기 · 2 버튼 영점 · 3 원격 영점(명령 0A)
 *     kk 에 80 을 더하면(81–8E) 그 칸만 펌웨어 기본값으로 (값 4 B 는 아무거나)
 *   05 00 : 교정값을 모두 펌웨어 기본값으로 · 05 FF : 지금 값만 보고
 *   다 넣은 뒤 한 번만 검사: 범위 밖 · C 가 0.5–1.05 를 벗어나면 명령 전체를 무시. 받으면 바로 적용 · 저장(외부 플래시),
 *   결과는 포트 4 로 올리고, 받아들일 때마다 이벤트 기록 종류 11(바뀐 칸 표시 · report.h)을 남김.
 *   한 명령에 담는 칸 수: LoRa 는 10칸(51 B — KR920 · EU868 가장 느린 속도 한도), LTE(서명된 UDP 대답의 C 줄)는 6칸(31 B —
 *   아래 lte_cmd 가 32 B). 더 많이 바꾸려면 명령을 나눠 보냄 */
#define APP_CFG_CAL          0x05u
#define APP_CAL_CMD_MAX      10u     /* 한 명령의 칸 수 한도 (LoRa 51 B) */
/* 교정값 보고 (포트 4) — 12/17 형식 2, 51 B (LoRa 가장 느린 속도 한도에 꼭 맞음), 큰 쪽 먼저:
 *    0  1  형식 2
 *    1  2  넣은 칸 표시 (비트 k = 칸 k+1 을 명령으로 넣음, 나머지는 펌웨어 기본값)
 *    3 32  칸 01–08 지금 쓰는 값 float32 × 8
 *   35  4  칸 09 SDP810 a float32 · 39  4  칸 0A SDP810 b float32
 *   43  2  칸 0B SDP810 Re 최소 (정수) · 45  2  칸 0C 흐름 시작 문턱 0.0001 m³/h
 *   47  1  아래 4비트 = 칸 0D 유량에 쓸 센서 (0–2) · 위 4비트 = 영점 출처 (0 없음 · 1 켤 때 HSC 만(임시) · 2 버튼 HSC 만 ·
 *          3 SDP810 기준 · 4 원격 명령 — report.h REPORT_ZERO_M_*)
 *   48  1  칸 0E 영점 방식 비트
 *   49  2  지금 HSC 영점 0.01 Pa (부호 · 따라가기까지 든 지금 값, 영점이 없으면 0x8000)
 * 옛 형식 1 (34 B) = 형식 1 · 넣은 칸 표시 1 B · 칸 01–08 float32 × 8 — 12/17 앞 펌웨어가 보냄 */
#define APP_CAL_PORT         4u
#define APP_CAL_LEN          51u
#define APP_CAL_VERSION      2u
/* 영점 방식 비트 (교정값 칸 0E) */
#define APP_ZM_BOOT          0x01u
#define APP_ZM_TRACK         0x02u
#define APP_ZM_BUTTON        0x04u
#define APP_ZM_REMOTE        0x08u
#define APP_ZM_DEFAULT       0x0Fu
#define APP_CAL_DAY_S        86400u  /* 교정값 보고: 가입 뒤 한 번 + 이 간격마다 (12/1) */
#define APP_CAL_RETRY_S      60u     /* 모듈이 교정값 보고를 안 받으면(바쁨 말고) 이만큼 뒤 다시 — 그동안 횟수 보고 · 다시 보내기가 돌게 (12/17 검수) */
#define APP_CAL_LEN_V1       34u     /* 형식 1 길이 — 51 B 를 모듈이 길이로 거절하고(낮은 전송 속도) 새 칸(09–0E)을 안 넣은 판은 이것으로 */
/* LTE 1차 (설계서 5번): 켜고 · 망 등록 확인 · 끄기만. 셀이 EG915U 최저 전압(3.3 V) 아래면 안 함.
 * (11/30 까지 3.65 V — 12/1 유섭님: 오래 켜 두고 칩이 언제 꺼지는지 보려고 3.30 V 로 내림. 쉬기 3.25 V 는 그대로)
 * 결과는 LoRa 포트 2 로 7 바이트 (lte_result_encode) — 1분 보고 링에는 안 넣음 */
#define APP_LTE_PORT         2u
#define APP_LTE_MIN_MV       3300u
/* 횟수 보고 (포트 3, report.h 표): 조리 · 고갈 · 누설 횟수가 바뀌면 보내되 10분에 한 번까지, 안 바뀌어도 하루에 한 번.
 * 방출 분은 방출 중 매분 늘어서 그것만으로는 안 보냄. 켠 뒤 가입하면 한 번 (새 계량기는 첫 1분 보고 뒤).
 * 1분 보고 · LTE 결과보다 뒤, 밀린 기록 다시 보내기보다 앞 */
#define APP_CNT_PORT         3u
/* 빠른 보고 (벤치 빌드 옵션 LIVE_REPORT_S, 11/30): 시험 때 페이지에서 흐름을 바로 보려고 N 초마다 짧은 보고를 포트 5 로.
 * 링에 안 남기고 다시 보내지도 않음. 1분 보고 · 다른 보고가 늘 먼저. 켜 두면 측정도 늘 1 s 마다 — 배터리를 많이 써서 평소 빌드는 끔.
 * 23 B, 큰 쪽 먼저: 형식 3 · 순번 2 · 차압 평균 0.05 Pa(부호) 2 · 정압 평균 1 Pa(부호) 2 · 유량 평균 0.001 Nm³/h 2 ·
 *   누적 0.1 L(표준) 4 · 온도 0.1 °C(부호) 2 · 상태 1 (비트 0 흐름 · 1 영점 없음 · 2 이 사이 못 읽음) · 읽은 수 1 ·
 *   누적 0.1 L(실제 부피) 4 — 가스계량기 눈금과 맞대 보려고 (11/30 형식 2, 형식 1 은 앞 17 B 만) ·
 *   SDP810 차압 평균 0.02 Pa(부호) 2, 없으면 0x8000 — 두 차압 센서를 2초 단위로 맞대 보려고 (12/17 형식 3, 형식 2 는 앞 21 B 만) */
#define APP_LIVE_PORT        5u
#define APP_LIVE_LEN         23u
#define APP_LIVE_MIN_S       5u      /* 이보다 짧게는 안 보냄 — 한 번 보내면 수신 창 2개(1 s · 2 s) 동안 모듈이 묶임 */
#define APP_LIVE_MAX_S       3600u
/* 빠른 보고 · 1분 보고를 LTE 로도 (11/30, 벤치 빌드 옵션 LTE_POST_HOST · LTE_POST_PATH — app_set_lte_link):
 * 1분 보고는 본문 한 줄 "<DevEUI>,1,<보고 16진>" — LoRa 첫 송신과 같은 바이트. 링 · 다시 보내기는 받음 알림(APP_CFG_ACK) 기준.
 * LoRa 와 LTE 두 길을 맞대 보려고 같은 보고(같은 바이트)를 두 길로 보냄. LTE 쪽은 모듈을 켜 둔 채 TLS 소켓으로
 * HTTP POST, 본문 한 줄 "<DevEUI 16진>,5,<보고 16진>" (lte.h 보고 보내기). 서버가 같은 바이트를 한 줄로 합쳐 도착 시각을 견줌.
 * 연결을 못 열면 APP_LTE_LINK_RETRY_S 뒤에 다시 켬. 셀이 낮으면(APP_LTE_MIN_MV 아래) 안 켬. 켜 두는 동안 LTE 시험(명령 02)은 안 받음.
 *   06 pp ss ss : 보내는 길 · 간격을 바꿈 (다시 켜면 빌드 값으로 — 저장 안 함)
 *     pp 길: 01 = LoRa 만 · 02 = LTE 만 · 03 = 둘 다 · 00 = 빠른 보고 끔(LTE 연결도 닫음)
 *     ss ss 간격 s (큰 쪽 먼저, 5 – 3600, 0 = 지금 값 그대로) — 예: 06 03 00 3C = 둘 다 1분, 06 03 02 58 = 둘 다 10분 */
#define APP_CFG_PATHS        0x06u
#define APP_PATH_LORA        0x01u
#define APP_PATH_LTE         0x02u
#define APP_LTE_LINK_RETRY_S 300u
/* LTE UDP 순번 ctr 예약 (12/7 검수 막1, app_set_lte_udp): 수신기는 기기마다 받은 가장 큰 ctr 이하를 버리므로 ctr 는 절대 안 되돌아감.
 * 계수 기록(counter_t.udp_ctr)에 예약 끝을 먼저 저장하고 그 뒤에만 그만큼 보냄. 남은 순번이 MARGIN 이하면 다음 BLOCK 을 저장.
 * 1분 보고면 묶음 하나 ≈ 4시간 → 저장이 1분 저장(하루 1440번)에 비해 하루 6번 남짓 더함. 원격 갱신은 패킷이 잦아 더 자주.
 * 예약은 패킷이 곧 순번을 쓸 때만: 보고 연결이 열려 있고(lte_link_up) 보낼 줄이 칸에 있을 때 (한 시간 묶음은 켜기 직전에도) —
 * 켜기만 하고 안 보내면 묶음을 안 태움 (12/7 검수 2차 A2). 켤 때부터 연결을 켜 두는 빌드(LTE_MINUTE · keep)가 망 등록 전에
 * 다시 켜지기를 되풀이해도 안 태움 (3차 A2).
 * 저장이 안 되면 그동안 UDP 는 안 보냄(줄은 칸에 둠) · RETRY_S 마다 다시 · 로그는 한 번.
 * 그때 쓸 순번이 없으면 한 시간 묶음은 LTE 를 안 켜고 건너뜀(hb_skips — 8분 헛 켜기 막음, 12/7 검수 2차 A3) · HTTPS 길은 그대로 */
#define APP_UDP_CTR_BLOCK    256u
#define APP_UDP_CTR_MARGIN   32u
#define APP_UDP_CTR_RETRY_S  60u
/* 망 검색을 LTE 만으로 못 맞춰(LTE 결과 10) 끈 뒤 다시 켜기까지 (12/3 검수 b-1): 켤 때마다 모듈은 저장된 값(자동 = 2G 포함)으로
 * 스스로 망을 찾기 시작하므로 실패가 이어지면 2G 틈을 되풀이해 줌 → 30분부터 두 배씩, 하루까지. 맞추면 처음으로.
 * 그동안 보고 연결 · 한 시간 묶음 모두 안 켬 (명령 02 LTE 시험은 사람이 시킨 것이라 받음). LED 는 빨강 1번(통신) */
#define APP_LTE_MODE_WAIT_S     1800u
#define APP_LTE_MODE_WAIT_MAX_S 86400u
/* 원격 갱신 (12/1, 빌드 옵션 OTA_ENABLE 일 때만 켜짐 — 한 번 받는 데 LTE 데이터 약 0.4 MB)
 *   설정 명령 07 판4 길이3 보드1 (큰 쪽 먼저): 이 판을 LTE 로 받아라. LoRa 내려받기(포트 10) 또는 LTE 대답 본문의 "C,<hex>,<CRC-16 4 hex>" 줄로 옴
 *   (LTE 명령 줄은 07 · 09 만 받음). 판 번호 = 빌드 시각, 지금 판보다 새 판만 받음.
 *   포트 7 올림: 01 판4 줄번호2 줄수1 = 줄 달라 (LTE 만) / 02 판4 상태1 오류1 진행%1 지금판4 = 상태 (LTE · LoRa)
 *   상태: 0–5 = ota_state_t · 6 새 판으로 켜져 지켜보는 중 · 7 새 판 확정 · 8 옛 판으로 되돌림 (6–8 은 보드 쪽이 app_ota_note 로 알림)
 *     · 9 켤 때 표식을 버림 (진단, app_ota_mark_dropped — 판 칸 = 그때 BKP5R, 오류 13–15 = 까닭, 진행% 칸 = 아래 비트) (12/1 검수 c)
 *   오류: ota_err_t (12 = 방금 되돌린 판, 12/1 검수 c-9) · 10 셀이 낮음 · 11 LTE 주소 없음 · 13 은행 바뀜이 표식과 다름 · 14 모르는 상태 칸 · 15 'OT' 아닌 값
 *   지금 판 칸 = app_set_fw_version 값 (OTA 를 끈 빌드도, 12/1 검수 c-6)
 *   다시 올림 (12/1 검수 c-7): LTE 는 그 줄을 실은 POST 가 200 을 받을 때까지(APP_OTA_ST_LTE_TRIES 번, 간격 60 s × 횟수 · 최대 1시간),
 *     LoRa 는 송신 끝(TX_DONE)까지 APP_OTA_ST_LORA_TRIES 번. 같은 상태가 두 번 닿을 수 있음 — 서버는 같은 바이트면 하나로 침 */
#define APP_CFG_OTA          0x07u
#define APP_OTA_PORT         7u
#define APP_OTA_STATUS_LEN   12u
#define APP_OTA_MIN_MV       3500u   /* 이보다 낮으면 안 받음 · 받는 중 쉬러 가면 그만둠 */
#define APP_OTA_STATUS_HOLD_S 120u   /* 상태(실패 · 확정 등)를 LTE 로 올리려고 연결을 열어 두는 최대 시간 */
#define APP_OTA_GO_S         15u     /* 다 받은 뒤 상태를 올리고 누적값을 저장할 틈 → 그 뒤 은행 바꾸고 다시 켬 */
#define APP_OTA_ST_TRIAL     6u
#define APP_OTA_ST_CONFIRMED 7u
#define APP_OTA_ST_ROLLED    8u
#define APP_OTA_E_BATT       10u
#define APP_OTA_E_NO_LTE     11u
#define APP_OTA_ST_MARK      9u
#define APP_OTA_E_MK_SWAP    13u
#define APP_OTA_E_MK_STATE   14u
#define APP_OTA_E_MK_MAGIC   15u
#define APP_OTA_ST_LTE_TRIES 24u     /* LTE 로 실어 보는 최대 횟수 — 연결이 열린 때만 셈 (한 시간 묶음이면 하루쯤) */
#define APP_OTA_ST_LTE_GAP_S 60u     /* 못 닿았으면 60 s × 실은 횟수 뒤 다시 (최대 3600 s) */
#define APP_OTA_ST_LTE_WAIT_S 90u    /* 실은 뒤 이만큼 대답이 없으면 못 닿은 것으로 */
#define APP_OTA_ST_LORA_TRIES 5u     /* LoRa 송신 끝을 못 받으면 다시 보내는 최대 횟수 */
#define APP_LIVE_LORA_WAIT_S 3u      /* 둘 다 보낼 때: LoRa 가 바쁘면 이만큼 기다렸다가 LTE 로만 먼저 보냄 */
#define APP_CNT_GAP_S        600u
#define APP_CNT_DAY_S        86400u
#define APP_LTE_GUARD_S       600u    /* 시키지 않았는데 LTE 가 켜져 있는지 보는 간격 (켤 때 한 번 + 10분마다) */
/* 이벤트 기록 (포트 9, 20 B — report.h 표 · 시작 · 끝 정의는 meter.h meter_ev_t, 12/1 유섭님):
 * 이벤트가 끝나면 링에 넣고(1분 기록과 같은 링, 포트 9 칸) 1분 보고 바로 뒤 · 교정값 · 횟수 보고 앞 차례로 LoRa 로 보냄.
 * LTE 보고 연결이 열려 있으면 "<DevEUI>,9,<40 hex>" 한 줄로도 (만들 때 한 번만). 송신 끝(TX_DONE)이면 링에 '보냄'.
 * 못 보낸 것은 최근 7일(링 칸 APP_EVT_BACK) 안에서 오래된 것부터 60 s 에 하나씩 다시 보냄 — 같은 기록이면 서버가 순번으로 합침.
 * 링을 훑는 자리(evt_scan)를 기억해 두어 한 번에 APP_EVT_SCAN 칸까지만 읽음 (켠 뒤 처음 7일 치를 다 훑는 데 1–2분) */
#define APP_EVT_PORT         REPORT_EVENT_PORT
#define APP_EVT_BACK         (7u * 1440u + 64u)   /* 7일 치 1분 기록 + 그 사이 이벤트 기록 여유 */
#define APP_EVT_AGE_S        (7u * 86400u)        /* 시계가 맞으면 끝난 지 7일 넘은 것은 안 보냄 */
#define APP_EVT_GAP_S        60u
#define APP_EVT_SCAN         1024u                /* 한 걸음에 읽는 링 칸 최대 (64 KB) */
#define APP_EVT_FRESH        4u                   /* 방금 만든 것 줄 — 넘치면 다시 보내기로 감 */
#define APP_PG_FS_DEFAULT_PA 6000u   /* ABP2DRNT006KG2A3XX (보드 U-S2) */
#define APP_PG_FS_MIN_PA     1000u
#define APP_PG_FS_MAX_PA     40000u
/* 받은 순번 알림(ack) · 밀린 기록 다시 보내기 (12/1 유섭님)
 *   08 SS SS : 서버가 빠짐없이 받은 가장 큰 1분 보고 순번 S (큰 쪽 먼저). LTE 로는 대답 본문 줄 "A,<SSSS 4 hex>,<CRC-16 4 hex>"
 *     (CRC = ota_crc16(S 큰 쪽 먼저 2 B), 맞을 때만 받음). '받음' = 순번이 S 이하 — 가장 새로 만든 순번에서 거슬러 재서 16비트 한 바퀴도 맞음.
 *     아직 안 만든 순번 · 뒤로 간 S 는 무시(늦게 온 LoRa 알림 — 알림 시각도 안 고침). S 는 RAM 에만: 켤 때는 '받음 없음'으로 시작해 첫 알림부터 다시 앎.
 *   받음 있음(마지막 알림이 24시간 안 · S 가 멈추지 않음): 안 받은 1분 보고를 7일 안에서 오래된 것부터 다시 보냄 — 송신 끝 표시가 없는 것은 바로
 *     (S 이하여도: 서버 S 는 '처음 본 순번부터 빠짐없이'라 한 번도 안 나간 것은 S 가 덮어도 모름 — 12/1 검수 c-1),
 *     송신은 끝났는데 안 받은 것은 90칸(≈ 90분) 지난 것만(그 사이 LTE 묶음 · 서버 알림을 기다림). 한 바퀴 돌면 1시간 쉬고 다음 바퀴.
 *   받음 없음(켠 뒤 알림이 없음 · 24시간 넘게 없음 · S 가 멈춤): 전처럼 송신 끝 = 보냄 — 송신 끝 표시가 없는 것만 7일 안에서 (서버가 알림을 안 줘도 한 주를 계속 보내지 않게).
 *   S 가 멈춤: 알림은 오는데 S 가 APP_ACK_STUCK_S 넘게 앞으로 안 감(영영 안 올 순번 · 옛 상태로 돌아간 서버) → S 가 앞으로 갈 때까지 받음 없음 (12/1 검수 c-3).
 *   1분 보고가 아닌 기록(이벤트 포트 9 등)은 늘 송신 끝 · LTE 200 = 보냄.
 *   '보냄' 표시는 송신 끝 · LTE 200 일 때만 (S 로는 안 붙임). 받음 표시는 따로 없음(S 하나로 앎).
 *   링에 못 넣은 1분 보고는 RAM 에서 LoRa 로 한 번 보냄 (순번은 이미 씀 — 안 보내면 영영 빈 순번, 12/1 검수 c-3).
 *   LoRa 다시 보내기: 20 s 에 하나 · 시간당 120개까지 · 다른 보낼 것이 없을 때만 · LTE 한 시간 묶음 중엔 안 함
 *   12/17: 서명된 UDP 길이 있는 빌드(app_set_lte_udp)는 LTE 의 A 줄 · 서버 시각 T 줄을 서명이 확인된 UDP 대답에서만 받음 —
 *     HTTPS 본문(인증서를 확인하지 않는 길)의 A · T 줄은 버림. HTTPS 주소만 있는 빌드는 전과 같이 CRC 만 봄 */
#define APP_CFG_ACK          0x08u
/* 셀 문턱 바꾸기 (12/3 유섭님 — 모니터 페이지에서 바꿈): 09 멈춤2 다시2 LTE2 (mV, 큰 쪽 먼저). 0 = 펌웨어 기본값(아래 APP_BATT_OFF_MV ·
 *   APP_BATT_ON_MV · APP_LTE_MIN_MV). 09 만 = 바꾸지 않고 지금 값만 알림. 받으면 바로 적용 · 저장(교정값 칸 — 외부 플래시, 없으면 거절).
 *   범위: 멈춤 · LTE 2900–3600, 다시 3000–4100, 다시 ≥ 멈춤 + 100 (안 그러면 쉼 · 보냄이 매분 오감). 어기면 명령 전체 무시.
 *   지금 값은 이벤트 기록 종류 7(report.h)로 알림 — 명령을 받을 때마다(같은 값이어도) · 넣은 값이 있으면 켤 때 한 번.
 *   LoRa(포트 10) · LTE 대답 줄 "C,<hex>,<CRC>" 둘 다로 받음 (LTE 로 받는 설정은 07 과 이것뿐 — 12/3 유섭님이 허락, 값 범위로 막음).
 *   주의: EG915U 전원 하한은 3.3 V — LTE 최소를 그 아래로 두면 연결 중 끊기거나 모듈이 다시 켜질 수 있음 */
#define APP_CFG_BATT         0x09u
/* 원격 영점 (12/17 유섭님 — "초기 영점은 더 정확한 SDP810 을 기준으로"): 0A (1 B) = 지금 영점을 다시 잡아라.
 *   아래 'SDP810 기준 영점' 절차를 최근 APP_ZERO_SAMPLES 번 읽은 값으로 바로 해 보고, 조건이 안 맞으면 아무것도 안 바꿈(거절).
 *   SDP810 이 없는 판 · 꺼 둔 판은 늘 거절 (원격으로는 HSC 만으로 안 잡음). 영점 방식 비트 3 이 꺼져 있어도 거절.
 *   LoRa(포트 10)와 서명이 확인된 UDP 대답의 C 줄로만 받음 (05 와 같음 — HTTPS 본문으로 온 것은 버림).
 *   결과는 잡든 거절하든 이벤트 기록 종류 10 으로, 잡았으면 교정값 보고(포트 4 — 지금 영점 · 출처)도 올림.
 * SDP810 기준 영점 (켤 때 · 버튼 · 원격이 같이 씀): 같은 읽기의 (HSC 원값 − SDP810) 을 N 쌍 모아
 *   ① 모든 쌍에 SDP810 값이 있고 ② 모든 쌍에서 |SDP810| ≤ APP_ZERO_FLOW_PA (흐름 없음) ③ 차이의 (최대 − 최소) < APP_ZERO_SPREAD_PA
 *   ④ |차이 평균| ≤ APP_ZERO_OFFSET_PA 이면 영점 = 차이 평균. 이렇게 잡은 영점은 확인된 것 — 보고의 "영점 없음" 비트가 꺼짐 */
#define APP_CFG_ZERO         0x0Au
#define APP_ZERO_FLOW_PA     1.0
#define APP_ZERO_SPREAD_PA   3.0
#define APP_ZERO_OFFSET_PA   20.0
#define APP_ZERO_MIN_SAMPLES 4u      /* 버튼: 이보다 적게 읽었으면 안 잡음 */
/* 차압 센서 상태 이벤트 (종류 8 어긋남 · 9 둘 다 나쁨, report.h): 선 때 하나 · 이어지면 이 간격마다 하나 · 풀릴 때 하나 */
#define APP_SENS_REPEAT_S    3600u
#define APP_EVQ              6u      /* 명령 · 버튼이 만든 이벤트 기록을 다음 app_step 까지 적어 두는 칸 */
#define APP_THR_LO_MV        2900u
#define APP_THR_HI_MV        3600u
#define APP_THR_ON_HI_MV     4100u
#define APP_THR_GAP_MV       100u
#define APP_RESEND_AGE_S     (7u * 86400u)        /* 이보다 오래된 기록은 안 보냄 (기록 시각 · 지금 시각을 다 믿을 때) */
#define APP_RESEND_SLOTS     (7u * 1440u + 512u)  /* 링에서 거슬러 보는 한도 — 7일 치 1분 칸 + 이벤트 기록 여유 (시계를 못 믿을 때도) */
#define APP_RESEND_GAP_S     20u
#define APP_RESEND_HOUR_MAX  120u    /* LoRa 다시 보내기 시간당 한도 — 7일 밀림(10080개)은 LoRa 만으로 약 3.5일 */
#define APP_RESEND_SCAN      1024u   /* 한 걸음에 읽어 보는 링 칸 수 (64 B 읽기, 보드에서 약 0.1 s) */
#define APP_ACK_WAIT_N       90u
#define APP_ACK_PASS_S       3600u
#define APP_ACK_STALE_S      86400u
/* S 가 멈춤 판정 (12/1 검수 c-3): 알림은 한 시간 묶음 대답으로 오고 평소엔 묶음마다 S 가 약 60 앞으로 감.
 * 6시간 = 묶음 6번이 이어서 S 를 못 옮김 → 한 번 늦은 묶음 · 서버 잠깐 끊김은 아님. 그동안 다시 보냄은 시간당 120개 · LTE 8분 한도로 묶임(전엔 7일) */
#define APP_ACK_STUCK_S      21600u
#define APP_TX_NO_SEQ        0xFFFFFFFFu   /* 링 칸 없는 송신 (RAM 1분 보고) — 송신 끝 '보냄' 표시가 아무 칸에도 안 붙음 */
/* LTE 한 시간 묶음 (12/1 유섭님, app_set_lte_hourly — LTE 주소가 있고 LTE_MINUTE · 빠른 보고 빌드가 아닐 때 main 이 켬):
 *   켠 뒤 5분, 그 뒤 60분마다 LTE 를 켜 보고 연결을 열고 안 받은 기록을 오래된 것부터 "<DevEUI>,<포트>,<16진>" 줄로 보냄
 *   (1분 보고는 포트 1, 링에 든 바이트 그대로 — 1분 줄과 같음). 첫 묶음은 한 줄만: 그 대답의 A 줄로 서버가 어디까지 받았는지 보고 건너뜀.
 *   그 뒤 칸(lte_link_cap — 길에 따라 HTTPS LTE_LINK_BUF 640 B · UDP LTE_LINK_BUF_UDP 2880 B)이 비면 APP_LTE_HOUR_ROOM 만 남기고 채워 다음 묶음 — 칸이 넘쳐 버리는 줄 없음. 묶음 대답이 다 200 이면 그 기록에 '보냄' 표시.
 *   다 보내고 대답까지 받으면 닫고 끔(LoRa 로 결과 안 올림 — 실패 · 시간 넘김만). 8분 넘으면 그만두고 다음 시간에.
 *   셀이 APP_LTE_MIN_MV 아래 · 쉬는 중(batt_off) · UDP 순번 예약 저장 실패(위 APP_UDP_CTR_*)면 그 시간은 건너뜀. 받음 있음인데 안 받은 기록이 없으면 안 켬.
 *   받음 없음이면 '보냄' 표시가 없는 기록만, 없으면 가장 새 1분 보고 하나(서버가 S 를 알려 주게). 빠른 보고 · LTE_MINUTE 동안은 쉼 */
#define APP_LTE_HOUR_S       3600u
#define APP_LTE_HOUR_FIRST_S 300u
#define APP_LTE_HOUR_MAX_S   480u
#define APP_LTE_HOUR_ROOM    96u     /* 칸에 남겨 두는 자리 — 갱신 상태 · 이벤트 줄이 밀어내지 않게 */
#define APP_LTE_HOUR_LINGER_S 2u     /* 마지막 대답 뒤 A 줄을 기다리는 틈 */
/* LTE 연결 실패 때 간격 늘리기 · 연결 요약 (12/17 유섭님 — app_set_lte_backoff · 이벤트 기록 종류 14, report.h):
 *   연결 하나 = 보고 연결을 켜서(lte_link_start) 끝날 때까지. '실패' = 서버 대답을 한 번도 못 받고 끝남
 *     (UDP 길: 서명이 맞는 대답 · HTTPS 길: 200 대답). 열린 연결을 아무것도 안 보내고 시켜서 닫은 것은 안 셈(실패도 성공도 아님).
 *   이어진 실패 수 → 다음 한 시간 묶음까지의 간격(그 묶음을 켠 때부터): 1번 1 h · 2번 2 h · 3번 4 h · 4번부터 6 h. 대답을 받으면 0 으로(1 h).
 *   이어진 실패 수는 백업 칸(app_keep_t)에 둬서 워치독 · 오류 · 순간 정전 재시작에도 남음. 전원이 완전히 나가면 0 부터.
 *   셀 문턱 · LTE 만 설정 기다림(APP_LTE_MODE_WAIT_S)은 그대로 — 둘 중 늦은 쪽.
 * LTE 표식 (16b): 모듈을 켜기 바로 앞에 백업 칸에 표식을 적고, 그 켬이 끝나면(성공이든 실패든 lte 가 스스로 끝냄) 지움.
 *   켤 때 표식이 남아 있으면 = LTE 를 켜는 · 쓰는 중에 재시작됨 (모듈 켜는 전류에 MCU 전압이 꺼짐 등). 켠 까닭이 전원 · 워치독 · 오류 · 모름이면
 *   실패 한 번으로 세고(이벤트 종류 13 표시 비트 · 종류 14 결과 0xF0), 간격 늘리기가 켜져 있으면 첫 묶음을 5분 뒤가 아니라 위 간격 뒤에.
 *   리셋 핀 · 소프트웨어 재시작(디버거 · 버튼 · 원격 갱신이 은행을 바꾸며 다시 켬)은 일부러 한 것이라 안 셈. 원격 갱신 시험 중인 판은 첫 묶음 5분 그대로.
 * 연결 요약 (종류 14): 실패 뒤 처음 대답을 받은 연결에서 하나 · 실패가 없어도 APP_LTE_SUM_DAY_S 마다 하나(대답을 받은 연결에서) */
#define APP_LTE_BO_STEPS     4u
#define APP_LTE_SUM_DAY_S    86400u
#define APP_BOOT_EVT_DAY_S   86400u  /* 켜짐 기록(종류 13)을 다시 내는 간격 — '주기' */
#define APP_KEEP_MAGIC       0xB7000000u   /* 백업 칸 32비트: 위 8비트 표시 · 비트 16–23 표식이 남은 채 이어서 켜진 수 · 8–15 이어진 실패 수 · 비트 0 LTE 표식 */
#define APP_KEEP_MAGIC_MASK  0xFF000000u
#define APP_KEEP_MARK        0x00000001u
/* 링(외부 플래시)을 못 쓸 때 (16c): 한 시간 묶음이 링 대신 RAM 의 마지막 1분 보고 한 줄 + 링에 못 넣은 이벤트 기록(APP_EVRAM 개까지)을 보냄 —
 * LTE 전용 판이 영영 조용해지지 않게 (서버가 살아 있음을 알고 · 시계 · 명령 · 원격 갱신을 받을 수 있게).
 * LoRa 로 가입돼 있는 판은 전과 같음(묶음 안 켬 — 1분 보고는 RAM 에서 LoRa 로 한 번씩 나감, 12/3 검수 10번) */
#define APP_EVRAM            4u
#define APP_JOIN_RETRY_S     600u
#define APP_LINKCHECK_S      21600u  /* 6시간마다 링크 확인 한 번 (다음 송신에 실림, 12/3 검수 3번) */
#define APP_REJOIN_SILENT_S  172800u /* 48시간 동안 망이 한 번도 답 안 하면(가입 · 내려받음 · 링크 확인) 세션을 잃은 것으로 보고 다시 가입 */
#define APP_JOIN_BUSY_RETRY_S 60u     /* AT+JOIN 이 AT_BUSY_ERROR(모듈이 앞 가입 · 송신 중) 이면 10분 말고 1분 뒤 다시 */
#define APP_ZERO_SAMPLES     30u     /* 영점 = 최근 30번(1 s 마다 읽으니 30 s) 읽은 값으로 — 12/17, 전엔 16번(평소 10 s 마다라 160 s) */
#define APP_BOOT_ZERO_MAX_PA 50.0    /* 켤 때 영점: 평균이 ±이 값을 넘으면 압력이 걸린 것으로 보고 안 잡음 (벤치 펌웨어 HSC_ZERO_MAX_PA 와 같음) */
#define APP_BOOT_ZERO_WAIT_S 300u    /* 켤 때 영점: SDP810 값이 가끔 빠져 30쌍이 안 모이는 채 이만큼 지나면 HSC 만으로 임시 영점 (12/17 검수) */
#define APP_LORA_BAUD        9600u   /* 잠 중에도 받는 속도 (설계서 결정 ⑦) */
#define APP_LORA_BAUD_OLD    115200u /* 모듈 공장값 */
#define APP_TIMESYNC_S       86400u  /* 하루에 한 번 망 시각으로 다시 맞춤 */
#define APP_TIME_STEP_S      2       /* 이만큼 넘게 어긋나면 RTC 를 고침 — 고칠 때마다 이벤트 기록 종류 12(시계 맞춤: 앞 · 새 시각, report.h)를 냄 (12/17) */
#define APP_TIME_SANE_S      1767225600u  /* 2026-01-01 — RTC 가 이보다 앞이면 한 번도 안 맞춘 시계(전원이 완전히 나갔다 들어옴) */
#define APP_PROBE_GRACE_S    120u    /* 켠 뒤 이만큼 DS18B20 값이 없으면 "없음"으로 봄 (첫 변환 + 60 s 간격 한 번 더) */
#define APP_MAX_DT_S         60u     /* 한 번에 적산하는 최대 간격 (시계가 뛰었을 때 막음) */
#define APP_TX_TIMEOUT_S     60u     /* 송신 시작 뒤 '끝' 소식을 기다리는 한도 (SF12 송신 + 수신 창 2개보다 넉넉히) */
#define APP_JOIN_TIMEOUT_S   300u    /* AT+JOIN=1:0:10:8 = 8번 × 10 s 간격 + 수신 창, 넉넉히 */
#define APP_LORA_MISS_MAX    3u      /* 무응답 · 소식 놓침이 이만큼 이어지면 모듈 리셋 후 처음부터 */
/* 셀 3.3 V 종료 (설계서 7번 · 펌웨어 주의 "3.3 셧다운"): MCU 가 끊을 전원 스위치는 없으므로 펌웨어가 쉼.
 *   1분 보고 때 잰 셀이 OFF 아래로 2번 이어지면 그 기록에 BATT_OFF 비트를 붙이고(마지막 보고) → 보내기만 멈춤.
 *   12/1 유섭님: 재기 · 적산 · 1분 기록(셀 전압 포함)은 평소 간격 그대로 계속 — 가입 · LoRa 송신 · LTE 만 안 함
 *   (LTE 는 열려 있으면 닫고 끔). 매분 잰 셀이 ON 이상이면 다시 보내고, 쉬는 동안 쌓인 기록은 다시 보내기로 나감.
 *   문턱은 펌웨어 주의의 0.1 V 여유 규칙(3.3 → 3.25 판정)과, 짐을 내린 뒤 셀이 되튀는 폭을 생각한 다시 켬 값.
 *   [가정 — 보드 · 셀에서 다시 정함] */
#define APP_BATT_OFF_MV      3250u
#define APP_BATT_ON_MV       3450u
#define APP_BATT_OFF_COUNT   2u
#define APP_OFF_TX_GRACE_S   120u    /* 쉬기 직전 마지막 보고를 보낼 시간 */
/* 배터리 없음 의심 (12/2 유섭님, PCB3_2 실측): J_BAT 에 배터리가 없고 J_PV(태양 · 5 V)만 있으면 충전 칩(BQ24074)이
 * BATT 선을 혼자 올렸다 내렸다 함(배터리가 있나 찾는 동작 + 짐이 걸릴 때 꺼짐) → 셀 4.13–4.17 V "가득"으로 읽히다가 한 분 만에 뚝 떨어짐.
 *   12/2 기록(1분마다 잰 셀 mV): 4170 · 4130 · 4140 · 3270 · 4170 · 3080 · 2500 · 2500 · 3980 · 3380 · 4170 → 이웃한 분의 차 580–1480 mV,
 *   오전 한 번 더: 2680 · 4170 · 2500 · 4160. MCU 로 오는 충전 칩 상태 핀이 이 판에 없어 전압만으로 봄 (판정 셈은 batt.h batt_gone_step).
 *   JUMP_MV  뜀 = 이웃한 두 1분 측정의 차가 이 값 이상. 배터리가 있을 때는 11/30–12/2 기록 약 2,700분(LoRa 송신 · LTE 묶음 ·
 *            LTE 를 켜 둔 방전 시험 포함)에서 차가 거의 다 50 mV 안, 가장 큰 것이 190 mV → 그 2.5배쯤 위 · 없을 때 본 가장 작은 뜀(580) 아래.
 *   WINDOW · JUMPS  의심 = 최근 WINDOW 분 안에 뜀이 JUMPS 번. 한 번 뛰고 잔잔한 것(충전기를 꽂음 · 전원 장치 전압을 한 번에 바꿈 —
 *            12/2 2600 → 3590 한 번)은 의심 안 함. 위 기록이면 처음 낮게 읽힌 다음 분에 섬 (켠 뒤 2–3분).
 *   LTE 모듈이 켜진 · 꺼진 상태가 다른 두 측정은 안 견줌 — 셀이 낮을 때 LTE 가 켜지며 3.3 V 근처까지 꺼졌다 끄면 돌아오는 폭이
 *            뜀 두 번(내려감 · 올라옴)으로 세지지 않게. LoRa 송신은 수십 mV 라 문턱 아래.
 *   QUIET_MV · CLEAR_N  풀림 = 차가 QUIET_MV 이하인 분이 CLEAR_N 번 이어짐 (배터리를 꽂으면 보통 20 mV 안 → 약 10분 뒤 풀림).
 *            없을 때도 높은 쪽(4.13–4.17)만 몇 분 이어 읽힐 수 있어(위 기록 처음 3분) 5분이 아니라 10분.
 *   REPEAT_S 의심 중엔 이 간격으로 이벤트 기록(포트 9 종류 5)을 다시 냄 — 서버가 '마지막으로 본 때'를 알고, 하나를 놓쳐도 다음 것으로 앎.
 * 알리는 길: 1분 보고 34 B · 상태 비트 16개가 다 차 있어 이벤트 기록(포트 9, report.h)의 새 종류 5(의심) · 6(돌아옴)으로 —
 *   링에 남고 LoRa · LTE 두 길 · 다시 보내기까지 조리 · 누설 기록과 같은 길로 나감.
 * 셀 전압 비트(BATT_WARN · QUALITY · OFF)와 보내기 쉼(APP_BATT_OFF_MV)은 그대로 — 의심 중에도 낮게 읽히면 전처럼 쉼.
 * [가정 — 다른 판 · 다른 태양판에서는 뜀 폭이 다를 수 있음. 보드에서 다시 봄] */
#define APP_BATT_GONE_JUMP_MV   500u
#define APP_BATT_GONE_WINDOW    5u
#define APP_BATT_GONE_JUMPS     2u
#define APP_BATT_GONE_QUIET_MV  100u
#define APP_BATT_GONE_CLEAR_N   10u
#define APP_BATT_GONE_HIGH_MV   4050u   /* 뜀은 이 위를 끼고 뛸 때만 · 풀림 10분은 이 아래 값이 보일 때만 (12/3 검수 11 · 12번) */
#define APP_BATT_GONE_CLEAR_LONG 60u    /* 높은 값만 이어지면 1시간 잔잔해야 풀림 */
#define APP_BATT_GONE_REPEAT_S  600u
/* LED 상태 표시 (설계서 8번, 11/17): 10 s 마다 짧게 한 번 깜빡 — 늘 켜 두지 않음
 *   평균: LED 2.8 mA × 30 ms / 10 s ≈ 8 µA + 그동안 MCU 가 깨어 있는 몫 → 십수 µA [계산, 보드에서 잼]
 *   초록 1번 = 정상 (센서 읽힘 · LoRa 가입됨 · 마지막 송신 됨)
 *   빨강 1번 = 통신 문제 (키 없음 · 모듈 안 됨 · 가입 안 됨 · 마지막 송신 실패)
 *   빨강 2번 = 센서 문제 (차압 · 정압을 못 읽음 · 기압을 못 재 마지막 값으로 계산 중) — 통신 문제보다 먼저 보임
 *              12/17: 차압 센서 둘 중 하나만 읽힘(HSC 를 못 읽어 SDP810 만으로 계산) · 두 센서 어긋남 · 둘 다 나쁨 상태도 여기
 *   빨강 3번 = 저장 문제 (1분 기록 · 누적을 저장 못 함 — 그 기록은 못 보냄) — 위 둘보다 먼저 보임 (11/18)
 *   빨강 4번 = 판과 펌웨어가 안 맞음 (켤 때 PA9 로 본 판 ≠ 빌드한 판, 11/25) — 가장 먼저 보임 · 다시 구울 때까지 계속
 *   셀이 낮아 쉴 때는 안 깜빡임 (재기는 계속해도 셀을 아낌) */
/* 셀 전압 1점 보정 (보드 오면 4단계): 멀티미터로 잰 실제 전압을 주면 지금 잰 값과의 차이를 보정값으로 저장.
 * 나눔 저항 · VREFINT 오차라 크지 않음 → 이보다 크면 잘못 넣은 것으로 보고 안 받음 */
#define APP_BATT_CAL_MAX_MV  300
#define APP_LED_PERIOD_S     10u
#define APP_LED_OK           0u
#define APP_LED_LORA         1u
#define APP_LED_SENSOR       2u
#define APP_LED_STORE        3u
#define APP_LED_BOARD        4u

/* 다시 켜도 남는 32비트 한 칸 (보드: RTC 백업 칸 TAMP BKP7R — wdg.h wdg_keep_get · set). 전원이 완전히 나가면 0 */
typedef struct {
    uint32_t (*get)(void *ctx);
    void (*set)(void *ctx, uint32_t v);
    void *ctx;
} app_keep_t;

/* 켠 까닭 (보드: wdg_boot_cause) — 이벤트 기록 종류 13 에 실음 */
typedef struct {
    uint8_t cause;      /* wdg.h wdg_cause_t: 0 전원 · 1 리셋 핀 · 2 워치독 · 3 오류 · 4 소프트웨어 · 5 모름 */
    uint8_t code;       /* 오류 코드 (WDG_FAULT_*) */
    uint32_t streak;    /* 이어진 이상 재시작 수 */
    uint32_t pc;        /* 오류 주소 */
} app_boot_t;
#define APP_BOOT_POWER  0u
#define APP_BOOT_PIN    1u
#define APP_BOOT_IWDG   2u
#define APP_BOOT_FAULT  3u
#define APP_BOOT_SOFT   4u
#define APP_BOOT_OTHER  5u

typedef struct {
    bool (*read)(void *ctx, meter_sample_t *s);   /* 센서 읽기, 믿을 만하면 true */
    uint32_t (*now_s)(void *ctx);                  /* RTC Unix 초 */
    bool (*time_valid)(void *ctx);                 /* 시계를 맞췄나 */
    uint16_t (*batt_mv)(void *ctx);                /* 셀 전압, 0 = 아직 못 잼 */
    void (*flash_power)(void *ctx, bool on);       /* 외부 플래시 깨우기 · 재우기 (없으면 NULL) */
    void (*log)(void *ctx, const char *msg);       /* 없으면 NULL */
    void *ctx;
    bool (*set_time)(void *ctx, uint32_t unix_s);  /* RTC 맞추기 (없으면 NULL — 시계 맞추기 안 함) */
    void (*set_pg_fs)(void *ctx, double pa);        /* 정압 센서 만점 바꾸기 (없으면 NULL) */
    void (*power_save)(void *ctx, bool off);        /* 안 씀 (12/1 부터 셀이 낮아 쉬어도 센서는 켜 둠 — 자리만 남김) */
    void (*led)(void *ctx, bool red, uint8_t blinks); /* 짧게 깜빡 (없으면 NULL) */
    void (*set_sdp)(void *ctx, bool on);            /* SDP810 켜기 · 끄기 (없으면 NULL) */
} app_hw_t;

/* 차압 센서 상태 하나(어긋남 · 둘 다 나쁨)의 이벤트 기록 셈 — 배터리 없음 의심(gone_*)과 같은 방식 */
typedef struct {
    bool on;                    /* 상태가 서서 기록을 낸 상태 */
    uint32_t unix;              /* 선 때 (RTC — 시계를 맞추면 같이 옮김) */
    uint32_t up_s;              /* 선 때 (up_s — 길이는 이걸로 잼) */
    uint32_t reps;              /* 이 상태로 낸 기록 수 */
} app_sens_ev_t;

typedef struct {
    app_hw_t hw;
    meter_t meter;
    ring_t *ring;
    nvlog_t *nv_set, *nv_ctr;
    nvlog_t *nv_cal;            /* 교정값 (외부 플래시, 없으면 NULL — 명령 05 거절) */
    cal_t cal;
    rak_t *rak;
    settings_t settings;
    counter_t counter;
    bool lora_ready;            /* 속도 · 설정까지 끝남 */
    bool started;
    uint32_t last_s;            /* 지난 app_step 시각 */
    uint32_t up_s;              /* 켜진 뒤 흐른 초 — RTC 를 맞춰도 안 뜀 (LTE 단계가 이걸로 잼) */
    meter_sample_t prev;        /* 지난 측정값 — 간격이 길 때 나눠 적산 (흐름 없던 뒤엔 마지막 1 s 만 이번 값, 12/1) */
    bool prev_ok;
    uint32_t last_minute;       /* 마지막으로 보고 만든 분 번호 (Unix 초 / 60) */
    uint16_t boot_flags;        /* 켠 뒤 첫 기록에 붙일 비트 (REPORT_F_BOOT · FAULT_RESET) */
    uint16_t batt_flags;        /* 배터리 비트 오르내림 폭용 */
    uint8_t batt_low_n;         /* 셀 OFF 문턱 아래 연속 횟수 */
    bool batt_off_pending;      /* 이번 1분 기록이 마지막 — 저장 뒤 쉼 */
    bool batt_off;              /* 셀이 낮아 쉬는 중 — 재기 · 기록은 하고 보내기만 안 함 (12/1) */
    uint32_t off_since;
    /* 배터리 없음 의심 (12/2, APP_BATT_GONE_*) */
    batt_gone_t gone;           /* 판정 (1분 보고 때 잰 셀을 넣음) */
    bool gone_on;               /* 의심 중 — 이벤트 기록(종류 5)을 낸 상태 */
    uint32_t gone_unix;         /* 의심이 선 때 (RTC — 시계를 맞추면 같이 옮김) */
    uint32_t gone_up_s;         /* 의심이 선 때 (up_s — 길이는 이걸로 잼) */
    uint32_t gone_reps;         /* 이 의심으로 낸 종류 5 기록 수 — REPEAT_S 마다 하나 (분 경계가 몇 초 어긋나도 안 밀리게 횟수로 셈) */
    uint32_t gone_sets, gone_clears;   /* 의심이 선 · 풀린 횟수 (로그 · 시험용) */
    bool read_ok;               /* 마지막 센서 읽기가 쓸 만했나 */
    bool dp_degraded;           /* 마지막 읽기에서 HSC 를 못 읽어 SDP810 만으로 계산함 (12/17) → LED 센서 문제 */
    app_sens_ev_t sens_ev[2];   /* [0] 두 센서 어긋남(종류 8) · [1] 둘 다 나쁨(종류 9) */
    report_event_t evq[APP_EVQ];    /* 다음 app_step 에서 링에 넣을 이벤트 기록 (영점 종류 10 · 교정값 종류 11) */
    uint8_t evq_n;
    uint32_t evq_dropped;
    uint8_t cmd_via;            /* 지금 처리하는 설정 명령이 온 길: 0 모름(직접 부름) · 1 LoRa · 2 LTE (이벤트 기록 종류 11 에 실음) */
    uint32_t zero_events, cal_events;   /* 만든 영점 · 교정값 이벤트 기록 수 (로그 · 시험용) */
    bool baro_held;             /* 마지막 읽기에서 기압을 못 재 마지막 값으로 씀 */
    bool no_baro;               /* 판에 기압계 자리가 없음(PCB3_2) → 기압 못 잼을 LED 센서 문제로 안 침. 보고 비트는 그대로 */
    bool baro_held_min;         /* 이번 분에 그런 때가 있었음 → 보고 비트 BARO_HELD */
    double sdp_sum, probe_sum;  /* 이번 분 SDP810 차압 · DS18B20 온도 합 (보고 v2 24 · 26 번 = 평균) */
    double box_sum;             /* 이번 분 함체 안 온도 합 (보고 v3 28 번 = 평균, 12/1) */
    uint16_t box_n;
    uint32_t zero_hits_said;    /* 영점 따라가기 한도 닿음을 로그로 알린 횟수 (meter.zero_limit_hits 와 비교) */
    bool boot_zero_done;        /* 켤 때 영점을 이번 켜짐에서 끝냄 (잡았거나 · HSC 만으로 해 보고 거절) */
    uint8_t boot_zero_why;      /* SDP810 기준으로 못 잡은 까닭을 로그로 알린 것 (같은 까닭은 한 번만) */
    bool boot_zero_tried;       /* 켤 때 영점을 한 번이라도 해 봄 (12/17 검수) */
    uint32_t boot_zero_t0;      /* 'SDP810 값이 빠진 것 말고는 맞는' 상태가 이어지기 시작한 때 (up_s) — APP_BOOT_ZERO_WAIT_S 넘으면 HSC 만으로 */
    uint8_t probe_state;        /* DS18B20: 0 아직 모름 · 1 있음 · 2 없음 — 바뀐 순간에 로그 한 줄 (설계서 PCB3_3 5번) */
    uint16_t sdp_n, probe_n;
    bool store_failed;          /* 마지막 1분 기록 · 누적 저장이 실패함 (다음 성공까지) */
    bool tx_failed;             /* 마지막 송신이 실패함 (다음 성공까지) */
    bool board_bad;             /* 켤 때 PA9 로 본 판이 빌드한 판과 다름 (main 이 app_set_board_bad) */
    uint32_t next_led_s;
    uint8_t led_state;          /* 마지막으로 보인 APP_LED_* */
    lte_t *lte;                 /* 없으면 NULL */
    bool lte_want;              /* LTE 시험을 받아 둠 — 다음 app_step 에서 시작 (그때의 up_s 로 재려고) */
    bool lte_report_pending;    /* LTE 시험 결과를 LoRa 로 올릴 차례 */
    bool cal_report_pending;    /* 교정값 보고(포트 4)를 올릴 차례 */
    bool cal_lte_pending;       /* 같은 보고를 LTE 보고 연결로도 올릴 차례 (12/17) — 켠 뒤 첫 연결 · 하루 한 번 · 명령 05 를 받을 때 */
    uint32_t cal_lte_due_s;     /* 다음 하루 한 번 LTE 교정값 보고 (up_s, 0 = 첫 연결에서 바로) */
    uint32_t cal_lte_sent;      /* LTE 로 실은 교정값 보고 수 */
    uint32_t cal_due_s;         /* 다음 하루 한 번 교정값 보고 (up_s, 0 = 가입 뒤 바로) */
    uint32_t cal_next_s;        /* 모듈이 교정값 보고를 안 받았을 때 다시 해 볼 때 (up_s, 12/17 검수) */
    bool cal_short;             /* 모듈이 길이를 거절함 → 이번 보고는 형식 1(34 B)로 */
    bool tx_is_cal;             /* 지금 보내는 것이 교정값 보고 (링 기록 아님) */
    bool tx_is_ota;             /* 지금 보내는 것이 원격 갱신 상태 (링 기록 아님) */
    ota_t *ota;                 /* 원격 갱신 (app_set_ota, 없으면 명령 07 을 거절) */
    uint8_t ota_st[APP_OTA_STATUS_LEN];     /* 올릴 상태 */
    bool ota_lora_pending, ota_lte_pending;
    uint8_t ota_prev;           /* 지난 걸음의 ota 상태 (바뀌면 상태를 올림) */
    uint32_t ota_ready_s;
    uint32_t ota_st_s;          /* 받기를 마친 상태를 적은 때 (up_s) — 이때부터 APP_OTA_STATUS_HOLD_S 동안 LTE 로 올리려고 연결을 열어 둠 */
    bool ota_hold;
    uint32_t fw_ver;            /* 지금 도는 판 (app_set_fw_version — OTA 를 끈 빌드도 상태에 실음) */
    uint8_t ota_st_gen;         /* 상태를 새로 적을 때마다 +1 */
    uint8_t ota_lora_tries, ota_lora_gen;   /* LoRa 로 보낸 횟수 · 보내는 중인 상태의 gen */
    uint8_t ota_lte_tries;      /* LTE 칸에 실은 횟수 */
    bool ota_lte_wait;          /* 실었음 — 그 POST 의 대답을 기다림 */
    uint32_t ota_lte_put_s;     /* 마지막으로 실은 때 (up_s) */
    uint32_t ota_lte_rep0, ota_lte_ok0, ota_lte_drop0, ota_lte_posts0;   /* 실을 때 LTE 셈 (대답 수 · 200 수 · 버린 줄 · POST 수) */
    uint16_t ota_lte_need;      /* 실을 때 대답을 기다리던 POST 수 + 1 = 이 줄이 실린 POST 의 대답 차례 */
    bool thr_report_pending;    /* 셀 문턱(이벤트 종류 7)을 알릴 차례 — 켤 때 · 명령 09 를 받을 때 */
    uint8_t lte_cmd[32];        /* LTE 대답 본문으로 온 명령 ("C,<hex>") — lte_step 밖에서 처리. 32 = 교정 명령 05 여섯 칸(31 B)까지 (12/17) —
                                 * 그래서 LTE 로는 한 명령에 6칸까지 (LoRa 는 10칸, 위 APP_CFG_CAL) */
    uint8_t lte_cmd_len;
    bool tx_is_lte;             /* 지금 보내는 것이 LTE 결과 (링 기록 아님) */
    bool tx_is_cnt;             /* 지금 보내는 것이 횟수 보고 (링 기록 아님) */
    bool tx_is_live;            /* 지금 보내는 것이 빠른 보고 (링 기록 아님, 실패해도 다시 안 보냄) */
    bool tx_is_evt;             /* 지금 보내는 것이 이벤트 기록 (링 기록, 송신 끝이면 '보냄') */
    uint32_t evt_fresh[APP_EVT_FRESH];      /* 방금 링에 넣은 이벤트 기록 순번 (오래된 것부터) */
    uint8_t evt_fresh_n;
    uint32_t evt_scan;          /* 못 보낸 이벤트 기록은 모두 이 링 순번부터 뒤에 있음 */
    uint32_t next_evt_s;        /* 다음 다시 보내기 */
    uint32_t evt_made, evt_sent, evt_resends, evt_lte_sent;   /* 셈 (로그 · 시험용) */
    uint32_t live_s;            /* 빠른 보고 간격 (0 = 끔) — app_set_live */
    uint32_t live_next_s;
    uint16_t live_seq;
    double live_dp_sum, live_pg_sum, live_flow_sum, live_t_sum;
    uint16_t live_n;
    double live_sdp_sum;        /* 이 사이 SDP810 차압 합 · 읽은 수 (형식 3, 12/17) */
    uint16_t live_sdp_n;
    uint16_t live_dp_n;         /* 이 사이 HSC 가 읽힌 수 (차압 평균은 이것으로 나눔 — HSC 를 못 읽은 값은 뺌) */
    bool live_miss;             /* 이 사이 센서를 못 읽은 때가 있음 */
    uint32_t live_sent;         /* 보낸 빠른 보고 수 (시험용) */
    uint8_t live_paths;         /* 빠른 보고를 보내는 길 (APP_PATH_*) */
    bool lte_link_set;          /* LTE 로 보낼 곳이 정해져 있음 (app_set_lte_link · app_set_lte_udp) */
    bool lte_link_http;         /* HTTPS 주소를 넣었음 (app_set_lte_link) — UDP 도 있으면 UDP 로 엶, 로그용 */
    bool udp_ctr_on;            /* UDP 순번 예약을 챙김 (app_set_lte_udp 뒤) */
    bool udp_ctr_failing;       /* 예약 저장이 실패한 채 — 그동안 UDP 안 보냄 · 로그는 한 번 */
    uint32_t udp_ctr_ok;        /* 저장이 된 예약 끝 = LTE 쪽에 허락한 한도 (lte_udp_ctr_allow) */
    uint32_t udp_ctr_retry_s;   /* 저장 실패 뒤 이때 다시 (up_s 기준) */
    uint32_t udp_ctr_saves, udp_ctr_save_fails;   /* 예약 저장 셈 (로그 · 시험용) */
    bool lte_keep;              /* 빠른 보고가 꺼져 있어도 LTE 보고 연결을 열어 두고 1분 보고를 LTE 로도 보냄 (app_set_lte_keep) */
    uint32_t lte_link_next_s;   /* 이때부터 연결을 (다시) 켬 — up_s 기준 */
    uint32_t lte_link_starts;   /* 연결을 켠 횟수 */
    uint32_t live_lte_sent;     /* LTE 쪽에 넘긴 빠른 보고 수 */
    uint32_t minute_lte_sent;   /* LTE 쪽에 넘긴 1분 보고 수 (11/30) */
    report_counts_t cnt_sent;   /* 마지막으로 보내진 횟수 */
    report_counts_t cnt_sending;
    bool cnt_sent_valid;        /* 켠 뒤 한 번이라도 보냄 */
    uint32_t cnt_last_s, next_cnt_try_s;
    uint32_t cnt_reports;       /* 보내진 횟수 보고 수 (로그 · 시험용) */
    lte_result_t lte_last;
    uint32_t lte_refused;       /* 셀이 낮아 안 한 횟수 */
    uint8_t lte_mode_fails;     /* 망 검색을 LTE 만으로 못 맞춘 횟수 — 이어진 것만 (맞추면 0) */
    uint32_t lte_mode_next_s;   /* 그 뒤 이때(up_s)까지 LTE 를 안 켬 */
    uint32_t next_lte_guard;    /* up_s 기준 */
    uint32_t lte_left_on;       /* 켜진 채 발견해서 끈 횟수 */
    bool fresh_pending;         /* 방금 만든 보고를 아직 안 보냄 */
    uint32_t fresh_seq;
    bool fresh_ram_pending;     /* 링에 못 넣은 방금 보고를 RAM 에서 보낼 차례 (12/1 검수 c-3) */
    uint8_t fresh_ram[REPORT_LEN];
    bool tx_live;               /* 모듈이 보내는 중인 기록 */
    uint32_t tx_seq;
    uint32_t next_join_s, next_resend_s;
    /* 받은 순번 알림 · 다시 보내기 (12/1, APP_CFG_ACK) */
    bool ack_ok;                /* 켠 뒤 알림을 받음 */
    uint16_t ack_seq;           /* 서버가 빠짐없이 받은 가장 큰 1분 보고 순번 */
    uint32_t ack_up_s;          /* 마지막 알림 (up_s, 뒤로 간 알림은 빼고) */
    uint32_t ack_last_s;        /* 마지막 알림 (up_s, 뒤로 간 것도) */
    bool ack_still;             /* S 가 앞으로 안 간 알림을 받음 (앞으로 가면 풀림) */
    uint32_t ack_still_s;       /* 그 첫 알림 (up_s) — ack_last_s 와 APP_ACK_STUCK_S 넘게 벌어지면 S 가 멈춤 */
    uint32_t acks;              /* 받은 알림 수 */
    bool rs_ackmode;            /* rs_floor 를 '받음 있음' 기준으로 셈 */
    uint32_t rs_floor;          /* 이 링 칸 앞은 다 끝남 (받음 · 보냄 · 없음 · 7일 넘음) */
    uint32_t rs_next;           /* 이번 바퀴에서 다음에 볼 칸 */
    uint32_t rs_pass_s;         /* 이번 바퀴 시작 (up_s) */
    uint32_t rs_hour_s;         /* 시간당 한도를 세기 시작한 때 (up_s) */
    uint16_t rs_hour_n;
    /* LTE 한 시간 묶음 (12/1) */
    bool lte_hourly;            /* app_set_lte_hourly */
    bool hb_on;                 /* 묶음 중 */
    bool hb_started;            /* 이번 묶음에서 LTE 가 켜진 것을 봄 */
    bool hb_quiet;              /* 정상으로 닫음 — 닫힘 결과를 LoRa 로 안 올림 */
    bool hb_mode;               /* 묶음 커서를 잡을 때의 rs_ackmode */
    uint32_t hb_next_s, hb_start_s, hb_end_s;   /* up_s */
    uint32_t hb_cur;            /* 다음에 볼 링 칸 */
    uint32_t hb_floor;          /* 묶음용 바닥: rs_floor 와 같되 안 보낸 이벤트 칸에서 멈춤 (12/1 검수 c-4) */
    uint32_t hb_lines;          /* 이번 묶음에 실은 줄 */
    uint32_t hb_rf, hb_rl;      /* 대답을 기다리는 묶음의 링 칸 범위 */
    uint16_t hb_rn;             /* 그 묶음 줄 수 (0 = 없음) */
    uint32_t hb_err0, hb_drop0; /* 그 묶음을 실을 때의 LTE 200 아닌 대답 · 버린 줄 수 */
    uint32_t hb_sessions, hb_skips, hb_sent, hb_ok;   /* 켠 묶음 · 건너뜀 · 실은 줄 · 다 보내고 닫음 (로그 · 시험용) */
    /* 12/17: 켜짐 기록 · 백업 칸 · LTE 실패 셈 · 링 없이 보내기 */
    app_keep_t keep;            /* 백업 칸 (app_set_keep, get 이 NULL 이면 없음 — 표식 · 이어진 실패 수를 RAM 에만) */
    app_boot_t boot;            /* 켠 까닭 (app_set_boot_info) */
    bool boot_set;              /* 켠 까닭을 받음 → 켜짐 기록(종류 13)을 냄 */
    uint32_t boot_evt_next_s;   /* 다음 켜짐 기록 (up_s) */
    uint32_t boot_events;       /* 낸 켜짐 기록 수 — 0 이면 다음 것이 '켤 때' 기록, 그 뒤는 '주기' */
    bool boot_mark;             /* 켤 때 LTE 표식이 남아 있었음 */
    bool boot_mark_counted;     /* 그것을 LTE 실패로 셈 */
    uint8_t mark_run;           /* 표식이 남은 채 이어서 켜진 수 (모듈 켬이 한 번 끝나면 0) */
    uint8_t boot_mark_run;      /* 그 수의 켤 때 값 (켜짐 기록에 실음) */
    bool ota_trial;             /* 원격 갱신 시험 중인 판 (app_ota_note 6 — 확정 7 이면 풀림) */
    bool lte_bo_on;             /* 간격 늘리기 켬 (app_set_lte_backoff) */
    uint8_t ls_streak;          /* 이어진 실패 연결 수 (백업 칸에도) */
    bool ls_mark;               /* 표식을 적어 둠 (모듈 켬이 진행 중) */
    bool ls_live;               /* 보고 연결 하나를 세는 중 (켬 ~ 끝) */
    bool ls_heard;              /* 그 연결에서 서버 대답을 받음 */
    bool ls_hb;                 /* 그 연결을 한 시간 묶음이 켬 */
    bool ls_rest;               /* 그 연결을 셀이 낮아 쉬러 가며 끊음 — 실패도 성공도 아님 (12/17 검수) */
    uint32_t ls_start_s;        /* 그 연결을 켠 때 (up_s) */
    uint32_t ls_fails;          /* 지난 요약 뒤 실패한 연결 수 */
    uint32_t ls_on_s;           /* 지난 요약 뒤 모듈을 켜 둔 초 (끝난 연결의 합) */
    uint32_t ls_on_cur;         /* 지금 연결에서 이미 요약에 실은 초 */
    uint32_t ls_last_s;         /* 마지막 요약 (up_s) */
    uint8_t ls_code, ls_data;   /* 마지막 실패의 결과 · 데이터 결과 (없으면 0xFF) */
    uint16_t ls_err;            /* 마지막 실패의 오류 번호 (없으면 0xFFFF) */
    uint8_t ls_csq;             /* 마지막으로 읽은 신호 (99 = 모름) */
    uint32_t ls_sessions, ls_failed, ls_sums;   /* 켠 연결 · 실패 · 낸 요약 수 (로그 · 시험용) */
    uint32_t clock_events;      /* 낸 시계 맞춤 기록 수 (종류 12) */
    uint8_t last_rep[REPORT_LEN];           /* 마지막 1분 보고 (링을 못 쓸 때 LTE 로 보낼 것) */
    bool last_rep_ok;
    uint8_t ev_ram[APP_EVRAM][REPORT_EVENT_LEN];   /* 링에 못 넣고 LTE 로도 못 실은 이벤트 기록 (오래된 것부터) */
    uint8_t ev_ram_n;
    bool hb_ram;                /* 이번 묶음은 링 없이 RAM 에서 */
    bool hb_ram_put;            /* 그 줄들을 실음 — 대답을 기다림 */
    uint8_t hb_ram_ev;          /* 그때 실은 ev_ram 줄 수 */
    uint32_t hb_ram_sessions;   /* 링 없이 연 묶음 수 (시험용) */
    bool lora_started;          /* app_lora_start 를 한 번이라도 부름 (그 뒤로 실패하면 다시 해 봄) */
    bool lora_need_reset;       /* 다음에 다시 해 볼 때 모듈 리셋부터 */
    uint32_t next_lora_try_s;
    uint32_t tx_start_s, join_start_s;
    uint8_t lora_misses;        /* 무응답 · 소식 놓침 연속 횟수 */
    bool joined_seen;           /* 가입을 본 뒤 (가입되면 놓침 횟수를 지움) */
    bool timereq_on;            /* 모듈에 시각 요청을 켜 둠 */
    uint32_t dl_seen_s;         /* 망이 답한 마지막 때 (up_s) — 가입 · 내려받음 · 링크 확인 성공 (12/3 검수 3번) */
    uint32_t next_lc_s;         /* 다음 링크 확인 (up_s) */
    uint32_t rejoins, lc_fails; /* 망 답이 없어 다시 가입한 횟수 · 링크 확인 실패 (로그용) */
    bool time_synced;           /* 이번 켜짐 뒤 망 시각으로 맞춘 적 있음 */
    uint32_t next_timesync_s;
    bool lte_time_pending;      /* 서버 대답 "T," 줄로 받은 시각이 있음 — 다음 app_step 첫머리에서 맞춤 (12/15, LoRa 없이도 시계 맞춤) */
    uint32_t lte_time_t;        /* 그 시각 (Unix 초) */
    uint32_t lte_time_up;       /* 받은 때의 up_s — 맞출 때까지 흐른 초를 더함 */
    uint32_t time_syncs;
    double dp_hist[APP_ZERO_SAMPLES];       /* 영점용: 최근 읽은 HSC 원값 (HSC 가 읽힌 읽기만) */
    double sdp_hist[APP_ZERO_SAMPLES];      /* 같은 읽기의 SDP810 값 — 없으면 NAN (12/17 SDP810 기준 영점) */
    uint16_t dp_n, dp_head;
    /* 셈 (로그 · 시험용) */
    uint32_t reports, sent, send_fail, resends, joins, lora_restarts, tx_timeouts, batt_offs;
} app_t;

/* 저장된 설정 · 누적량을 읽어 계산 모듈에 넣음. 누적 기록이 없으면 링 마지막 보고에서 되살림. */
void app_init(app_t *a, const app_hw_t *hw, ring_t *ring, nvlog_t *nv_set, nvlog_t *nv_ctr, rak_t *rak);
/* LoRa: 속도 9600 맞추기 → 키가 있으면 설정 · 가입 시작. 키가 없으면 기록만 쌓음. */
rak_err_t app_lora_start(app_t *a);
/* 한 번 깸. 다음에 깰 때까지 ms 를 돌려줌. */
uint32_t app_step(app_t *a);
/* 빠른 보고 켜기 (벤치 빌드 옵션 LIVE_REPORT_S): secs 초마다 (APP_LIVE_MIN_S 보다 짧으면 그 값), 0 = 끔 */
void app_set_live(app_t *a, uint32_t secs);
/* 빠른 보고를 LTE 로도 보냄: https://host/path 로 POST (위 설명). 주소가 이상하거나 LTE 가 없으면 false. app_set_lte 뒤에 부름 */
bool app_set_lte_link(app_t *a, const char *host, const char *path);
/* LTE 보고를 HTTPS 대신 UDP 로 (12/7, 빌드 옵션 LTE_UDP_HOST · LTE_UDP_PORT + secrets.h 의 SECRET_UDP_KEY — lte.h · gmudp.h):
 * 같은 줄(1분 보고 · 이벤트 · 갱신)을 암호화 · 서명한 UDP 패킷으로 보내고, 대답 패킷의 A · C · F 줄도 HTTPS 와 똑같이 받음.
 * app_set_keys(DevEUI) · app_set_lte 뒤에 부름. app_set_lte_link 와 같이 불러도 됨 — 그러면 UDP 로 엶.
 * lte_link_use_udp 를 부르는 곳(명령)이 없어서 HTTPS 로 되돌리려면 LTE_UDP_HOST 없이 다시 구워야 함.
 * 순번 ctr 시작값 = 계수 기록의 예약 끝(counter_t.udp_ctr)과 RTC 초 중 큰 쪽. 여기선 저장 안 함 — 보고 연결이 열려 보낼 줄이
 * 생기면 그 위 APP_UDP_CTR_BLOCK 을 저장한 뒤에야 보냄 (위 APP_UDP_CTR_*).
 * 한 시간 묶음 · 1분 보고 켜 두기(app_set_lte_hourly · app_set_lte_keep)는 길과 상관없이 그대로 */
bool app_set_lte_udp(app_t *a, const char *host, uint16_t port, const uint8_t key[32]);
/* 빠른 보고를 보내는 길 (APP_PATH_* 를 더한 값). LTE 를 빼면 열려 있는 연결을 닫음 */
void app_set_live_paths(app_t *a, uint8_t paths);
/* 1분 보고를 LTE 로도 (12/1, 빌드 옵션 LTE_MINUTE): 빠른 보고 없이도 보고 연결을 늘 열어 둠. app_set_lte_link 가 먼저 있어야 뜻이 있음.
 * 셀이 낮아 쉬러 가면 닫고, 쉬기에서 나오면 다시 엶 */
void app_set_lte_keep(app_t *a, bool on);
/* LTE 한 시간 묶음 켜기 (12/1, 위 APP_LTE_HOUR_S). app_set_lte_link 뒤에 부름 — 첫 묶음은 APP_LTE_HOUR_FIRST_S 뒤 */
void app_set_lte_hourly(app_t *a, bool on);
/* 빠른 보고 묶기 (시험 · 서버 풀기 대조용) — 돌려준 길이 = APP_LIVE_LEN */
size_t app_live_encode(uint8_t o[APP_LIVE_LEN], uint16_t seq, double dp_pa, double pg_pa, double flow_nm3h, double total_nm3,
                       double t_c, uint8_t state, uint8_t n, double total_m3, double sdp_pa);
/* 버튼 길게: 영점을 잡아 저장 (12/17 유섭님 — SDP810 을 기준으로):
 *   최근 읽은 값(APP_ZERO_SAMPLES 번까지)에 SDP810 이 다 있으면 위 'SDP810 기준 영점' 절차로 — 조건이 안 맞으면 거절(안 바꿈, false).
 *   SDP810 이 없거나(PCB3_2) · 꺼 뒀거나 · 못 읽은 값이 섞였으면 전처럼 HSC 원값 평균을 영점으로 (사람이 흐름 없을 때 누름).
 *   영점 방식 비트 2 가 꺼져 있으면 거절. 잡든 거절하든 이벤트 기록 종류 10 을 남김.
 * 켤 때 영점 (11/30 · 12/17): 영점 방식 비트 0 이 켜져 있을 때 app_step 이 알아서 함.
 *   저장된 영점이 없으면: 켠 뒤 APP_ZERO_SAMPLES 번 읽은 값에 SDP810 이 다 있으면 SDP810 기준 절차로 — 조건이 맞을 때까지
 *     읽을 때마다 다시 봄(조리 중에 켜졌으면 조리가 끝난 뒤 잡힘). 이렇게 잡으면 확인된 영점.
 *     SDP810 값이 하나도 없으면 전처럼 한 번만: HSC 평균이 ±APP_BOOT_ZERO_MAX_PA 안이면 그 값을 임시 영점으로
 *     (settings.zero_auto — 보고에 "영점 없음" 비트를 켜 둠. 값은 알아서 안 고침), 넘으면 안 잡음(버튼으로).
 *     SDP810 값이 가끔 빠져 30쌍이 안 모이면(읽힌 값은 흐름 없음 · 고름 · ±20 Pa 안) APP_BOOT_ZERO_WAIT_S 뒤 같은 HSC 만 절차로 (12/17 검수)
 *     — 그 켜짐에선 더 안 봄(임시 영점은 다음에 켤 때 SDP810 기준으로 바뀜). 흐름 · 흔들림 때문에 미루는 것은 전처럼 계속 기다림.
 *   저장된 영점이 임시(zero_auto)이고 SDP810 이 있으면: SDP810 기준 절차가 맞는 대로 그 값으로 바꿔 확인된 영점으로 (HSC 만으로는 안 바꿈).
 *   확인된 영점(버튼 · SDP810 기준 · 원격)이 있으면 안 건드림. */
bool app_zero(app_t *a);
/* 지금 쓰는 영점 방식 비트(APP_ZM_*) · 영점 출처(REPORT_ZERO_M_*, 영점이 없으면 0) */
uint8_t app_zero_mode(const app_t *a);
uint8_t app_zero_src(const app_t *a);
/* 키 넣기 (처음 설치 때 · secrets.h 에서) — 저장 뒤 다시 설정 · 가입 */
/* 켠 까닭: abnormal = 워치독 · 오류로 재시작함 → 첫 기록에 REPORT_F_FAULT_RESET */
void app_set_boot(app_t *a, bool abnormal);
/* 백업 칸 연결 (12/17, app_init 바로 뒤 · app_set_boot_info 앞). 없으면 LTE 표식 · 이어진 실패 수는 다시 켜면 잊음 */
void app_set_keep(app_t *a, const app_keep_t *k);
/* 켠 까닭을 자세히 (12/17): app_set_boot 가 하던 첫 기록 비트(BOOT · FAULT_RESET — 워치독 · 오류일 때)에 더해
 *   · 첫 app_step 에서 이벤트 기록 종류 13(켜짐)을 하나, 그 뒤 APP_BOOT_EVT_DAY_S 마다 '주기' 기록을 냄
 *   · 백업 칸의 LTE 표식을 읽어 지움 — 남아 있었으면 위 'LTE 표식' 설명대로 셈
 * 이 함수를 안 부르면(맥 시험 대부분) 켜짐 기록은 안 나감 */
void app_set_boot_info(app_t *a, const app_boot_t *b);
/* LTE 연결 실패 때 한 시간 묶음 간격 늘리기 (12/17, 위 APP_LTE_BO_STEPS). main 이 LTE 전용 빌드(LTE_ONLY)에서 켬 */
void app_set_lte_backoff(app_t *a, bool on);
/* 이어진 실패 수 → 간격 단계(0–3) · 초 (시험 · 로그용) */
uint8_t app_lte_backoff_step(uint32_t streak);
uint32_t app_lte_backoff_s(uint32_t streak);
/* 판 확인 실패 (켤 때 PA9 ≠ 빌드): 10 s 마다 LED 빨강 4번 — 다른 표시보다 먼저 */
void app_set_board_bad(app_t *a);
/* 내려받은 설정 명령 처리 (포트 · 내용). 알아들었으면 true */
bool app_downlink(app_t *a, uint8_t port, const uint8_t *data, uint8_t len);
/* 지금 쓰는 방출 기준 Pa (설정 0 이면 기본값 = 물 20 cm) */
double app_vent_p_pa(const app_t *a);
/* 지금 쓰는 정압 센서 만점 Pa (설정 0 이면 기본값) */
uint16_t app_pg_fs_pa(const app_t *a);
/* LTE 모듈 연결 · 시험 받기 (셀 APP_LTE_MIN_MV 이상일 때만, 하는 중이면 false). 실제 시작은 다음 app_step 에서 */
void app_set_lte(app_t *a, lte_t *lte);
/* 원격 갱신 켜기 (빌드 옵션 OTA_ENABLE). app_set_lte 뒤에 부를 것 */
void app_set_ota(app_t *a, ota_t *o);
/* 보드 쪽이 켤 때 알림: 새 판으로 켜짐(6) · 확정(7) · 되돌림(8) — 상태를 LoRa · LTE 로 한 번 올림. ver = 그 판 */
void app_ota_note(app_t *a, uint8_t state, uint32_t ver);
/* 지금 도는 판 번호 (main 이 FW_VERSION 으로) — 상태의 '지금 판' 칸 (12/1 검수 c-6) */
void app_set_fw_version(app_t *a, uint32_t ver);
/* 보드 쪽이 켤 때 표식을 버렸음 → 상태 9 로 한 번 올림 (12/1 검수 c 진단).
 * err = APP_OTA_E_MK_*, mk = 버린 BKP4R, ver = 그때 BKP5R, swapped = 적용된 은행 바뀜.
 * 진행% 칸 = 비트 7 적용된 은행 바뀜 · 6 표식의 바뀜(MK_SWAP) · 5–4 상태 칸(1 시험 · 2 되돌림) · 3–0 켠 횟수(15 까지) */
void app_ota_mark_dropped(app_t *a, uint8_t err, uint32_t mk, uint32_t ver, bool swapped);
/* 지금 쓰는 셀 문턱 mV — 보내기 멈춤 · 다시 보냄 · LTE 켜기 최소 (명령 09 로 넣은 값, 없으면 기본값) */
uint16_t app_batt_off_mv(const app_t *a);
uint16_t app_batt_on_mv(const app_t *a);
uint16_t app_lte_min_mv(const app_t *a);
/* 빌드 옵션 BATT_THR_INIT: 저장된 문턱이 없을 때만 넣음 (명령 09 와 같은 범위 검사). 넣었으면 true */
bool app_batt_thr_init(app_t *a, uint16_t off_mv, uint16_t on_mv, uint16_t lte_mv);
/* 교정값 자리 연결 · 읽어서 계산에 적용 (app_init 뒤에) */
void app_set_cal(app_t *a, nvlog_t *nv_cal);
double app_cal_value(const app_t *a, unsigned k);          /* 지금 쓰는 값 (넣은 값 또는 기본값, cal_t 단위) */
size_t app_cal_encode(const app_t *a, uint8_t out[APP_CAL_LEN]);
bool app_lte_test(app_t *a);
bool app_set_keys(app_t *a, const uint8_t dev_eui[8], const uint8_t app_eui[8], const uint8_t app_key[16]);
/* 셀 전압 보정: actual_mv = 멀티미터로 잰 셀 전압. 지금 잰 값과 맞도록 보정값을 고쳐 저장 (다시 켜도 유지).
 * 셀을 못 재거나 범위 밖(2.0–4.5 V, 보정 ±300 mV 넘음)이면 false */
bool app_batt_cal(app_t *a, uint16_t actual_mv);
/* 빌드 옵션 BATT_CAL_ACTUAL_MV 용: 보정을 아직 안 넣었을 때만 한 번 맞춤.
 * 그 판을 0 으로 안 되돌려도 켤 때마다 다시 맞추지 않음 — 다시 맞추면 셀이 낮아진 걸 보정값이 덮어 저전압 보호가 안 걸림 (11/18 검수) */
bool app_batt_cal_once(app_t *a, uint16_t actual_mv);
/* 빌드 옵션 RESET_TOTALS 용 (벤치): 누적 사용량 · 횟수(방출 분 · 고갈 · 조리 · 누설)를 0 으로 하고 저장.
 * 영점 · 키 · 보정 · 교정값 · 링 기록 · 보고 순번은 그대로. 이 빌드는 켤 때마다 지우므로 끝나면 꼭 평소 빌드로 다시 구울 것 */
bool app_reset_totals(app_t *a);
