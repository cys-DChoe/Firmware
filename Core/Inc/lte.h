/* LTE 모듈 EG915U-EU — 1차 범위: 켜고 · 망 접속 확인 · 끄기 (설계서 5번, 11/17)
 *
 * 근거: EG915U Hardware Design(인쇄 38–44쪽) · Docs/GasMeter_19_펌웨어_주의.html 1–6절
 *   켜기: PWRKEY 2 s 이상 누름 → VDD_EXT(=MCU VDDIO2) 약 1.15 s · UART 약 4 s · STATUS 약 5 s 뒤 올라옴
 *   끄기: AT+QPOWD=1, 안 되면 PWRKEY 3 s 이상 → STATUS 가 낮아질 때까지 최대 30 s 쯤
 *   RESET_N 은 위 둘로 안 꺼질 때만 (리셋하면 모듈이 다시 켜지므로 그 뒤 한 번 더 끔)
 *   1.8 V 핀(UART · STATUS)은 VDD_EXT 가 올라온 뒤에 설정, 끄기 전에 아날로그로
 *   켜는 동안은 셀이 3.6 V 이상일 때만 (부르는 쪽이 확인)
 *
 * 한 번에 오래 막지 않도록 단계로 나눔: lte_start() 뒤 lte_step() 을 1 s 마다 부르면 됨.
 * 명령 하나는 최대 1 s 기다리고(한 걸음에 명령 여러 개 — 최악 LTE_S_MODE 의 AT · ATE0 · CMEE + 읽기 · 쓰기 · 읽기 약 5.5 s, 워치독 30 s 안), 긴 기다림(켜짐 · 가입 · 꺼짐)은 부르는 쪽이 주는 초로 잼(Stop 중 HAL 틱 멈춤).
 * 예외: UDP 소켓 닫기(AT+QICLOSE)만 10 s (12/7) — 보고 연결 한 걸음 최악 약 21 s (대답 읽기 9 s + 보내기 2 s + 닫기 10 s), 워치독 30 s 안.
 *   대답 읽기 9 s: HTTPS 는 읽기 3번(한 번 최악 3 s). UDP 는 9번까지 읽되 이 걸음에서 6 s 가 지나면 새 읽기를 안 시작함 (12/7 3차 L3).
 * 다시 여는 길 (12/7 6차 — 구분 명령): DEACT_WAIT 최악 약 1 s · APN 3 s · ACT_WAIT 4 s (구분 명령 기다림 1 s + 표시 줄 뒤 1 s + AT+QIACT? 1 s).
 *   pdpdeact 를 본 걸음은 소켓 닫기 · QIDEACT · 구분 명령을 쓰기만 하고 안 기다림 (6차 3 — 6차 2 는 닫기 한도까지 최악 11 s 기다림).
 *   보고 연결 한 걸음 최악 약 11 s (읽기 9 s + 보내기 2 s · 또는 옛 소켓 닫기 10 s + QISDE 1 s), 워치독 30 s 안.
 *   소켓 열기(TLS_CFG) 앞 구분 명령 (7차 P1): 대답 못 받은 명령이 있을 때만 — 그 걸음 최악 HTTPS 설정 4 s + 닫기 1 s + 2 s · UDP 닫기 10 s + QISDE 1 s + 2 s = 13 s.
 * 그 초는 "켜진 뒤 흐른 초"처럼 뛰지 않는 것이어야 함 — RTC 시각을 그대로 주면 망 시각으로 시계를 맞출 때
 * 기다림이 한꺼번에 끝나, 꺼지는 중인 모듈에 PWRKEY 를 눌러 다시 켤 수 있음 (11/17 검수).
 * 그동안 측정 · LoRa 는 그대로 돎. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gmudp.h"

#define LTE_KEY_ON_S        4u      /* PWRKEY 누름 (최소 2 s · 초 눈금이라 실제 3–4 s. 설명서 그림 13: 계속 눌러도 켜짐) */
#define LTE_KEY_OFF_S       4u      /* PWRKEY 끄기 누름 (최소 3 s) */
#define LTE_STATUS_ON_S     15u     /* STATUS 가 올라오길 기다림 (보통 5 s) */
#define LTE_IO_S            5u      /* VDDIO2 준비를 기다림 */
#define LTE_AT_S            15u     /* "AT" 대답을 기다림 */
#define LTE_SIM_S           10u
#define LTE_MODE_S          10u     /* 망 검색을 LTE 만으로 맞추기 — 안 되면 1 s 마다 다시, 이만큼까지 (12/3) */
#define LTE_REG_S           180u    /* 망 등록을 기다림 [가정 — 현장에서 다시 정함] */
#define LTE_OFF_S           35u     /* 꺼짐을 기다림 (데이터시트 30 s 쯤) */
#define LTE_CMD_MS          1000u
#define LTE_LINE_MAX        128u
/* 데이터 시험 (11/30): 망 등록 뒤 데이터 연결을 열고 ping 을 보내 실제로 데이터가 오가는지 봄 — lte_t.data_on 일 때만.
 * EG915U TCP/IP AT: AT+QICSGP(APN) → AT+QIACT(연결, 최대 150 s) → AT+QPING(URC 로 결과) → AT+QIDEACT(닫기, 최대 40 s) */
#define LTE_APN             "data.mono"   /* Monogoto 유심 APN — 11/30 부터 모듈에 쓰지 않음 (아래) */
/* 11/30 17:02 실물: 16:21 시험이 AT+QICSGP=1,1,"data.mono" 로 1번 연결 설정을 바꾼 뒤(모듈에 저장됨) 망 붙기가 계속 실패 —
 * Monogoto 기록엔 HSS 위치 등록 SUCCESS 만 되풀이되고 데이터 세션이 안 생김. 1번 설정은 망 붙기(attach) 때 기본 연결에도 쓰임.
 * → 유심을 읽은 뒤 1번 설정의 APN 이 비어 있지 않으면 비우고(IPv4v6, APN 은 망이 정함) 비행 모드를 껐다 켜 다시 붙게 함.
 *   데이터 연결은 1번을 그대로 AT+QIACT=1 로 엶 (APN 을 다시 쓰지 않음) [추정 원인 — 보드에서 확인] */
#define LTE_CFUN_MS         15000u        /* AT+CFUN 대답 최대 (Quectel: 15 s) */
#define LTE_PING_HOST       "8.8.8.8"
#define LTE_PING_N          4u
#define LTE_ACT_S           150u
#define LTE_PING_S          40u
#define LTE_DEACT_S         40u
#define LTE_ACT_PAUSE_S     2u      /* pdpdeact 뒤 다시 열 때 AT+QIACT=1 이 ERROR(망 쪽이 아직 정리 중)면 이만큼 쉬고 다시 (12/7 4차 L4) */
#define LTE_ACT_RETRY_MAX   20u     /* 위 다시 보내기 최대 — LTE_ACT_S 안에서 */
#define LTE_ACT_OK_MORE_S   30u     /* AT+QIACT=1 OK 를 받은 뒤엔 LTE_ACT_S 에 이만큼 더 — 구분 명령 · IP 물음이 늦어도 버리지 않게 (12/7 6차 검수 9) */
/* 구분 명령 (12/7 6차 — lte.c '대답 셈 · 구분 명령'): 대답에 다른 명령에 없는 줄이 오는 명령. 그 줄을 보면 앞에 보낸 명령은 다 끝난 것.
 * AT+CGMI → "Quectel" 다음 OK [가정 — 실물에서 확인. 저장소에 EC200U&EG915U AT 매뉴얼 원문이 없어 3GPP 27.007 +CGMI(제조사 이름만, 머리 없음) · 같은 계열 글 기준] */
#define LTE_BAR_CMD         "AT+CGMI"
#define LTE_BAR_MARK        "Quectel"
#define LTE_BAR_S           5u      /* 구분 명령 표시 줄이 이만큼 안 오면 하나 더 (표시 줄을 잃었을 수 있음) · AT+QIACT=1 대답이 이만큼 없으면 구분 명령을 보냄 */
#define LTE_BAR_MAX         3u      /* 한꺼번에 나가 있는 구분 명령 최대 */
#define LTE_DEACT_WAIT_S    90u     /* 다시 여는 중 구분 명령이 이만큼 안 끝남(모듈이 대답 안 함 — 닫기 문서 최대 40 s 의 두 배 넘게) → APN 으로 (거기서 LTE_ACT_S 까지 더 기다림) */
enum { LTE_ANS_WAIT = 0, LTE_ANS_OK, LTE_ANS_ERR, LTE_ANS_LOST };   /* 셈에 든 명령의 대답: 아직 · OK · ERROR · 잃음(구분 명령이 먼저 끝남) */
#define LTE_RESULT_LEN      11u           /* 형식 2 (형식 1 = 앞 7 B) */
/* 보고 보내기 (11/30): 망 등록 · 데이터 연결 뒤 TLS 소켓을 열어 두고 HTTP POST 로 보고를 보냄 — lte_link_cfg 로 주소를 준 뒤 lte_link_start.
 * EG915U SSL AT: AT+QSSLCFG(sslversion · ciphersuite · seclevel · sni) → AT+QSSLOPEN=1,1,0,"host",443,0 (버퍼 방식 · 결과는 URC +QSSLOPEN: 0,<err>)
 *   → AT+QSSLSEND=0,<len> ('>' 뒤 본문 → SEND OK) · 대답은 URC +QSSLURC: "recv",0 뒤 AT+QSSLRECV=0,<n> 으로 읽음 · 끊기면 +QSSLURC: "closed",0
 * [가정 — SSL Application Note 원문은 못 봄(로그인 필요), 같은 계열 문법 · 포럼 글 기준. 보드에서 확인]
 * 소켓을 열어 두므로 모듈이 계속 켜져 있음 (배터리를 많이 씀 — 시험용) */
#define LTE_LINK_BUF        640u          /* 보낼 줄을 모아 두는 칸 (5초 줄 62 B · 1분 줄 76 B, 줄바꿈 포함 → 10줄쯤. 넘치면 오래된 줄부터 버림)
                                           * 대답 없음 판정(LTE_LINK_REPLY_S 30 s) 동안 5초 줄 7개 + 1분 줄 1개(510 B)가 다 남아야 다시 열 때 다 감.
                                           * 한계: 대답이 25 s 넘게 느려지다 죽으면(판정이 대답마다 새로 잼) 1–3줄은 여전히 밀려 나갈 수 있음
                                           * — 256 B(4줄)일 땐 죽은 연결 한 번에 3줄이 다시 보내기 전에 밀려 나갔음 (12/1 검수 고칠 것 1) */
#define LTE_LINK_HOST_MAX   64u
#define LTE_LINK_PATH_MAX   48u
#define LTE_TLS_S           60u           /* TLS 가 열리길 기다림 */
#define LTE_UDP_OPEN_S      150u          /* UDP 소켓 +QIOPEN 결과를 기다림 (TCP/IP Application Note: 최대 150 s) */
#define LTE_UDP_CLOSE_MS    10000u        /* AT+QICLOSE 대답 최대 (같은 문서: 최대 10 s) — 한 걸음 최악이 워치독 30 s 안에 들게 이것만 길게 */
#define LTE_TLS_BACKOFF_S   5u            /* 못 열 때마다 이만큼씩 더 쉬고 다시 */
#define LTE_LINK_RETRY_MAX  5u            /* 잇달아 이만큼 못 열면 끔 (부르는 쪽이 나중에 다시 켬) */
#define LTE_LINK_REPLY_S    30u           /* 보낸 뒤 대답이 이만큼 없으면 닫고 다시 엶 */
#define LTE_LINK_HTTP_BAD_MAX 8u          /* 200 아닌 대답이 잇달아 이만큼이면 끔 (주소가 바뀜 · 토큰 틀림 — 계속 보내 봐야 셀만 씀) */
#define LTE_RECV_CHUNK      1500u
#define LTE_DAT_GAP_MS      50u           /* 길이를 알린 데이터("+QSSLRECV: n" · "+QIRD: n" 뒤)가 이만큼 한 바이트도 안 오면 남은 바이트는 잃은 것 (12/7 11차) —
                                           * 데이터는 머리 줄 바로 뒤에 UART 속도(1500 B ≈ 130 ms)로 이어 옴 [가정 — 실물에서 중간 쉼이 없는지 확인] */
/* 보고 보내기 — UDP 길 (12/7, lte_link_cfg_udp): 같은 줄을 HTTPS 대신 UDP 패킷으로 보냄. 패킷 형식 · 암호화 · 서명은 gmudp.h.
 * 줄 "<DevEUI>,<포트>,<16진>" 을 [포트][길이][바이트] 로 줄여 한 패킷(최대 1200 B)에 여러 줄을 담고, 대답 패킷의 글 줄(A · C · F)은 HTTPS 와 똑같이 넘김.
 * EG915U TCP/IP AT: AT+QIOPEN=1,0,"UDP","host",port,0,0 (버퍼 방식 · 결과는 URC +QIOPEN: 0,<err>) → AT+QISEND=0,<len> ('>' 뒤 패킷 → SEND OK)
 *   · 대답은 URC +QIURC: "recv",0 뒤 AT+QIRD=0,1500 ("+QIRD: <n>" 다음 줄부터 n 바이트 그대로) · 닫기 AT+QICLOSE=0
 * [가정 — 12/7 은 방전 시험 중이라 보드에서 못 돌려 봄. 맥 시험(가짜 모듈)만 통과 — 처음 구울 때 확인할 것: QIOPEN 문법 · QIRD 가 패킷 하나씩 주는지]
 * 한 번에 패킷 하나만 보내고 대답을 기다림. 대답(서명이 맞는 것)이 LTE_UDP_REPLY_S 동안 없으면 HTTPS 의 '대답 없음'과 같은 길로:
 * 소켓을 닫고 쉬었다 다시 열어 새 패킷으로 다시 보냄, 잇달아 LTE_LINK_RETRY_MAX 번이면 끔.
 * 대답이 여러 조각이면 조각마다 줄은 바로 넘기고, 조각을 다 받거나 첫 조각 뒤 LTE_UDP_PART_WAIT_S 가 지나야 대답 하나로 셈 —
 * 그 전에 다음 패킷을 보내면 순번 · 서명이 바뀌어 늦은 조각을 못 받기 때문 (12/7 검수 고1).
 * 모듈이 남의 데이터그램을 섞어 줘도 0xA2 자리마다 서명을 맞춰 보고 찾음 (고2). 자리마다 머리 서명(gmudp_head_ok — HMAC 한 번, 풀지 않음)을 먼저 봐서
 * 키 없이 만든 쓰레기는 거의 공짜로 버림 (3차) — 한 번 읽기에 머리 확인은 LTE_UDP_HEADS 번 · 서명 확인(풀기)은 LTE_UDP_TRIES 번까지 */
#define LTE_LINK_BUF_UDP    2880u         /* UDP 일 때 보낼 줄 칸: 1분 줄(88 B) 31개 + 남겨 두는 자리 96 B → 줄인 것 1116 B = 패킷 하나 */
#define LTE_UDP_REPLY_S     8u            /* 보낸 뒤 대답이 이만큼 없으면 닫고 다시 엶 */
#define LTE_UDP_PARTS       8u            /* 대답 하나가 나뉘어 오는 조각 수 한도 (원격 갱신 줄 16개 = 조각 2개) */
#define LTE_UDP_PART_WAIT_S 2u            /* 첫 조각 뒤 나머지 조각을 이만큼 기다림 — 다 안 와도 그때 대답으로 셈 (빠진 줄은 원격 갱신이 다시 달라고 함) */
#define LTE_UDP_PART_MORE_S 3u            /* 위 2 s 때 모듈에 안 읽은 것이 남았으면(rx_pending) 이만큼까지 더 기다림 — 모듈이 QIRD 에 대답을 안 해도 끝나게 (3차 L3) */
#define LTE_UDP_RD_MAX      (LTE_UDP_PARTS + 1u)   /* 한 걸음에 AT+QIRD 최대 수: 조각 8개 + 남은 것 없음 확인 1 (3차 L3 — 전엔 3번이라 조각이 모듈에 남은 채 셈했음) */
#define LTE_UDP_RD_MS       6000u         /* 이 걸음에서 읽기에 이만큼 썼으면 새 읽기는 다음 걸음에 (읽기 한 번 최악 3 s → 걸음 최악 9 s) */
#define LTE_UDP_HEADS       64u           /* udp_recv 한 번에 머리 서명 확인 최대 횟수 (HMAC 한 번씩 — 머리 꼴만 맞춘 쓰레기는 여기서 걸러짐) */
#define LTE_UDP_TRIES       8u            /* udp_recv 한 번에 서명 확인(풀기 + HMAC) 최대 횟수 — 머리 서명이 맞아야 오므로 보통은 진짜 대답뿐 */
#define LTE_UDP_RX          2800u         /* 모듈에서 읽은 바이트를 모으는 칸: 덜 온 패킷 꼬리(최대 1199 B) + 한 번 읽기(1500 B) */

typedef enum {
    LTE_R_OK = 0,           /* 망에 등록됨 */
    LTE_R_NO_POWER,         /* STATUS 가 안 올라옴 — 모듈이 안 켜짐 */
    LTE_R_NO_IO,            /* VDDIO2(1.8 V)가 준비 안 됨 */
    LTE_R_NO_AT,            /* AT 대답 없음 */
    LTE_R_NO_SIM,           /* 유심 없음 · 안 읽힘 */
    LTE_R_NO_NET,           /* 제한 시간 안에 망 등록 안 됨 */
    LTE_R_ABORTED,          /* 중간에 멈춤 (셀 낮음 등) */
    LTE_R_LEFT_ON,          /* 시키지 않았는데 켜져 있어서 끔 (MCU 만 다시 켜진 뒤 · 지난번에 못 끔) */
    LTE_R_LOW_BATT,         /* 셀이 낮아 시험 안 함 (부르는 쪽이 채움 — 서버가 '안 함'과 '못 함'을 구분하게) */
    LTE_R_DROPPED,          /* 하는 도중에 모듈이 꺼짐 (STATUS 낮아짐 — 전원 · 셀 문제 의심) */
    LTE_R_NO_LTE_ONLY,      /* 망 검색을 LTE 만으로 못 맞춤 — 2G 송신을 막으려고 붙지 않고 끔 (12/3) */
} lte_code_t;

typedef enum {
    LTE_OFF_NONE = 0,       /* 켜진 적 없음 */
    LTE_OFF_QPOWD,          /* AT+QPOWD 로 꺼짐 */
    LTE_OFF_KEY,            /* PWRKEY 로 꺼짐 */
    LTE_OFF_RESET,          /* 리셋 뒤 PWRKEY 로 꺼짐 */
    LTE_OFF_FAILED,         /* 못 끔 — 셀을 계속 씀 */
} lte_off_t;

typedef enum {
    LTE_D_NONE = 0,         /* 데이터 시험 안 함 (data_on 꺼짐 · 망 등록 못 함) */
    LTE_D_OK,               /* ping 대답 받음 — 데이터가 실제로 오감 */
    LTE_D_APN_FAIL,         /* APN 설정 거절 */
    LTE_D_ACT_FAIL,         /* 데이터 연결(PDP) 못 엶 */
    LTE_D_NO_REPLY,         /* 연결은 됐는데 ping 대답 없음 */
    LTE_D_PING_ERR,         /* ping 명령이 거절됨 (모듈이 지원 안 함 등) */
    LTE_D_ABORTED,          /* 중간에 멈춤 */
    LTE_D_LINK_UP,          /* 7: 보고 연결 열림 — 보고를 보내는 중 */
    LTE_D_TLS_FAIL,         /* 8: TLS 를 못 엶 (link_err = +QSSLOPEN 오류 번호 · 1 = 명령 거절 · 2 = 대답 없음 · 4 = 여는 중에 데이터 연결이 잇달아 끊김(pdpdeact)).
                             *    UDP 길은 소켓을 못 엶일 때만 (link_err = +QIOPEN 오류 번호 · 1 · 2 같음) — UDP 소켓은 맺는 과정 없이 바로 열려서
                             *    서버가 대답을 안 하는 것은 8 이 아니라 9 로 끝남 */
    LTE_D_LINK_LOST,        /* 9: 열렸던 연결이 끊긴 뒤 다시 못 엶 (link_err 2 = 대답 없음 · 3 = UDP 길이고 이번 연결에서 서명 맞는 대답을
                             *    한 번도 못 받음 — 키 틀림 · 서버 주소 틀림 의심, 2 는 받다가 끊김 · 4 = 다시 여는 중에 데이터 연결이 잇달아 끊김) */
    LTE_D_HTTP_FAIL,        /* 10: 서버가 계속 200 아닌 대답 (link_err = HTTP 상태 — UDP 길은 거절 대답을 400 으로 셈) */
    LTE_D_LINK_STOP,        /* 11: 시켜서 닫음 */
} lte_data_t;

typedef struct {
    lte_code_t code;
    lte_off_t off;
    lte_data_t data;        /* 데이터 시험 결과 */
    uint8_t ping_sent, ping_rcvd;
    uint16_t ping_ms;       /* 평균 왕복 ms */
    char ip[16];            /* 받은 IP (로그용) */
    uint16_t rej;           /* 망이 붙기를 거절한 사유 (+CEREG reject_cause, 0 = 없음 · 모름) */
    bool apn_reset;         /* 이번에 1번 연결 설정의 APN 을 비움 */
    bool mode_set;          /* 이번에 망 검색을 LTE 만으로 바꿔 씀 (전엔 자동 · 2G 포함이었음) */
    bool mode_ok;           /* 이번에 망 검색이 LTE 만인 것을 확인함 */
    uint16_t link_err;      /* 보고 연결: 오류 번호 (lte_data_t 설명 — 1 명령 거절 · 2 대답 없음 · 3 UDP 대답을 한 번도 못 받음 · 4 여는 중 pdpdeact 잇달아 · 그 밖 모듈 오류 번호 · HTTP 상태) */
    uint8_t link_reopens;   /* 보고 연결: 다시 연 횟수 */
    uint8_t reg;            /* 등록 상태: 1 = 집 망, 5 = 로밍, 2 = 찾는 중, 3 = 거절, 0 = 안 찾음 (+CEREG — LTE 만, 2G +CREG 는 안 봄 12/3) */
    uint8_t csq;            /* +CSQ rssi 0–31 (99 = 모름) — dBm = −113 + 2 × csq */
    char oper[20];          /* +COPS 이름 */
    uint16_t secs;          /* 켜서 끌 때까지 */
} lte_result_t;

typedef struct {
    int (*write)(void *ctx, const char *s, size_t n);
    int (*getc)(void *ctx);                 /* 받은 글자 없으면 −1 */
    uint32_t (*ms)(void *ctx);
    void (*pwrkey)(void *ctx, bool press);  /* true = 누름 (MCU PB5 높음 → NPN → PWRKEY 낮음) */
    void (*rst)(void *ctx, bool assert);    /* true = 리셋 (PG15 높음 → RESET_N 낮음) */
    bool (*status)(void *ctx);              /* STATUS (PB9) 높음 = 켜져 있음 */
    bool (*io_on)(void *ctx, bool on);      /* on: VDDIO2 준비됐으면 UART · 핀 켜고 true / off: 핀 아날로그 */
    void *ctx;
} lte_io_t;

typedef enum {
    LTE_S_IDLE = 0,
    LTE_S_PRESS, LTE_S_WAIT_STATUS, LTE_S_IO, LTE_S_AT, LTE_S_MODE, LTE_S_SIM, LTE_S_REG, LTE_S_INFO,
    LTE_S_QPOWD, LTE_S_WAIT_OFF, LTE_S_KEY_OFF, LTE_S_RESET,
    LTE_S_APN, LTE_S_ACT_WAIT, LTE_S_PING_WAIT, LTE_S_DEACT_WAIT,
    LTE_S_TLS_CFG, LTE_S_TLS_WAIT, LTE_S_LINK,
} lte_state_t;

typedef struct {
    lte_io_t io;
    lte_state_t state;
    uint32_t t_state, t_start;
    bool abort, reset_done, done;   /* done: 이번 시험이 막 끝남 (부르는 쪽이 읽고 지움) */
    bool data_on;                   /* 망 등록 뒤 데이터 시험(ping)까지 함 — 부르는 쪽이 켬 */
    lte_off_t off_way;
    lte_result_t res;
    uint32_t tests;
    char line[LTE_LINE_MAX];
    size_t line_len;
    /* 보고 연결 */
    bool link_on;                   /* 이번에 켠 것은 보고 보내기용 (lte_link_start) */
    bool link_evt;                  /* 연결이 막 열림 — res 에 결과 (부르는 쪽이 읽고 지움) */
    bool rx_pending, closed, pdp_lost, was_up;
    bool act_reused;                /* 데이터 연결이 이미 열려 있어 그대로 씀 (MCU 만 다시 켜짐) — TLS 소켓도 남아 있을 수 있어 한 번 닫고 엶 */
    bool deact_reopen;              /* pdpdeact 뒤 데이터 연결을 다시 여는 중: 소켓 · 연결 닫기(DEACT_WAIT) → APN → ACT_WAIT.
                                     * DEACT_WAIT 가 끝나면 끄지 않고 APN 으로 (12/7 검수 고3). act_done · data_end 가 지움 — 그동안 멈춤 · 꺼짐 결과를
                                     * 여는 중과 같게(11 · 8/9) 하려고 APN · ACT_WAIT 까지 켜 둠 (12/7 2차 검수 L2) */
    /* 12/7 6차: 대답 셈 · 구분 명령 (lte.c 설명) — 1–5차의 빈 OK 견디기(두 번 '없음' · act_ok · act_chk · 꼬리 버리기)는 뺌 */
    bool sync_on;                   /* 대답 셈 켬: 다시 여는 중(pdp_reopen ~ act_done) · 데이터 연결 열기(APN · ACT_WAIT) · 소켓 열기 앞 대답 못 받은 명령이 있을 때(TLS_CFG, 7차 P1) */
    uint8_t out_n;                  /* 셈이 꺼진 동안: 쓴 명령 수 − 받은 끝 줄 수 (시간을 넘긴 것 · 대답을 안 읽은 send_only 까지) — 셈을 켤 때 owed_n 으로.
                                     * 줄을 잃으면 많게만 어긋남(구분 명령이 0 으로 바로잡음). 6차의 '20 s 안에 옴'(LTE_LATE_S) 가정은 뺌 (12/7 6차 2, 검수 S3 · S4) */
    uint8_t owed_n;                 /* 셈이 켜진 동안: 끝 줄(OK · ERROR)을 아직 못 받은 명령 수 — 보낸 차례대로 대답이 옴 */
    uint8_t deact_at, act_at;       /* 그중 AT+QIDEACT=1 · AT+QIACT=1 의 자리 (앞에서 1 부터, 0 = 없음) */
    uint8_t deact_res, act_res;     /* 그 대답 (LTE_ANS_*) */
    uint8_t bar_n;                  /* 지금 묶음에서 보낸 구분 명령 수 (0 = 나가 있는 것 없음 · 나가 있는 동안 다른 명령은 안 씀) */
    uint8_t bar_mk;                 /* 그중 표시 줄을 본 수 — 하나라도 보면 나머지는 바로 옴 (12/7 6차 2) */
    bool bar_ok;                    /* 표시 줄 다음 끝 줄은 구분 명령 것 */
    uint8_t syn_cmds, syn_fins;     /* 지난 묶음 끝 뒤 셈 안에서 쓴 명령 수(구분 명령 빼고) · 받은 끝 줄 수 — 묶음 끝에 표시 줄도 끝 줄도 모자라면
                                     * 셈으로 붙인 대답(deact_res · act_res)을 못 믿음 → '잃음' (12/7 6차 2, 검수 F1 · F2) */
    uint8_t res_new;                /* 지난 묶음 끝 뒤 셈으로 붙인 대답: 1 = deact_res · 2 = act_res */
    uint8_t bar_fb, bar_fa, bar_tk; /* 묶음이 나가 있는 동안 셈 밖 끝 줄(표시 줄을 잃은 구분 명령의 OK) — 첫 표시 줄 앞 · 뒤, 꼬리로 먹은 표시 줄 수
                                     * (bar_tk 는 구분 명령을 그만큼 더 보내는 데만 씀 — 지금 묶음 셈엔 안 넣음, 6차 3) */
    bool bar_ok_t;                  /* bar_ok 가 꼬리(앞 묶음) 구분 명령 것 — 그 OK 는 지금 묶음 셈에 안 넣음 */
    uint8_t bar_pre;                /* 꼬리(가장 오래된 것)보다 먼저 쓴 명령 중 아직 대답을 못 받은 수 — 그 끝 줄은 꼬리 OK 일 수 없음 (직렬, 7차 R2) */
    bool bar_shift;                 /* 꼬리가 남은 동안 셈 자리로 OK 를 먹음 — 그것이 꼬리 구분 명령 OK 면 셈이 한 칸 밀림 → 이 묶음이 끝날 때까지 셈 대답은 다 '잃음' (12/7 7차 R2) */
    uint8_t bar_tail;               /* 앞 묶음(셈을 끌 때 · 묶음을 끝낼 때)에서 아직 하는 중일 수 있는 구분 명령 수 — 그 표시 줄 · OK 는 먹기만 함.
                                     * 실제보다 적어지지 않게만 셈 (6차 3, lte.c 설명 4) */
    uint32_t t_bar;                 /* 마지막 구분 명령을 보낸 초 */
    uint32_t bars;                  /* 보낸 구분 명령 수 (로그 · 시험용) */
    uint16_t pr_n;                  /* 채움 몫: 끝났음을 아직 모르는 보내기 명령의 본문 길이 (0 = 없음, 12/7 8차) — 9차: 그 명령의 끝 줄(셈 자리) · 늦은 '>' ·
                                     * 뒤 묶음 표시 줄을 볼 때까지 남기고, 그동안 명령을 쓸 때마다 앞에 이만큼 CR 로 채움 (늦은 '>' 면 바로).
                                     * 이미 켜진 모듈로 시작하면(MCU 만 다시 켜짐일 수 있음) 최대 본문 길이로 둠 (lte_start) */
    uint8_t pr_ahead;               /* 그 보내기 앞에 쓰고 끝 줄을 아직 못 받은 명령 수 (out_n + 꼬리 — 적어지지 않게만) — 이만큼 끝 줄 뒤 끝 줄이 그 명령 것 (9차) */
    uint32_t pr_fills;              /* 본문을 CR 로 채운 수 (시간 넘김 때 · 늦은 '>' 때 — 로그 · 시험용) */
    uint16_t dat_n;                 /* 길이를 알린 데이터("+QSSLRECV: n" · "+QIRD: n" 뒤 n 바이트) 중 남은 바이트 — 끝 줄 · '>' 로 안 봄 (12/7 10차) */
    bool cfun_due;                  /* SIM 걸음에서 AT+CFUN=4 를 씀 — 다음 걸음에 AT+CFUN=1 (한 걸음 15 + 15 s 가 워치독 30 s 를 넘던 것, 12/7 10차) */
    bool dat_mov;                   /* dat_n 을 정한 뒤 · 마지막으로 잰 뒤 데이터 바이트가 옴 — 끊김(LTE_DAT_GAP_MS)은 그다음 빈 읽기부터 잼 (12/7 11차) */
    uint32_t t_dat;                 /* 데이터가 끊긴 것을 처음 본 때 (io.ms) */
    uint32_t dat_drops;             /* 끊겨서 버린 데이터 몫 수 (로그 · 시험용) */
    bool cfun_chk;                  /* 이미 켜진 모듈로 시작 — SIM 걸음 처음에 AT+CFUN? 로 비행 모드가 아닌지 봄 (12/7 11차) */
    bool sim_ok;                    /* 이번 켬에서 유심 READY 를 봄 — APN 물음만 다시 할 때 (12/7 11차) */
    uint32_t t_deact;               /* 마지막 AT+QIDEACT=1 을 보낸 초 */
    uint8_t deact_sends;            /* 이번 다시 열기에서 보낸 AT+QIDEACT=1 수 (최대 2 — 첫째는 소켓 닫기와 같은 걸음, 6차 3) */
    uint8_t act_tries;              /* 다시 여는 중 AT+QIACT=1 이 ERROR 라 다시 보낸 수 */
    bool act_retry;                 /* ERROR 뒤 쉬는 중 (t_retry 부터 LTE_ACT_PAUSE_S 뒤 APN 에서 다시) */
    bool act_ipq;                   /* AT+QIACT=1 OK 뒤 IP 물음(AT+QIACT?)이 시간을 넘김 — 늦은 대답이 끝나면 다시 안 묻고 엶 (12/7 6차 3) */
    bool act_sent;                  /* 이번 열기에서 AT+QIACT=1 을 보냄 — t_act 부터 LTE_ACT_S (다시 닫으면 새로 셈, 12/7 6차 2) */
    uint32_t t_act;
    uint32_t t_retry;
    uint8_t mode_tries;             /* LTE_S_MODE 에서 해 본 횟수 (로그 · 시험용) */
    uint8_t open_fails, http_bad_run;
    uint16_t awaiting;              /* 보냈는데 아직 대답을 못 받은 POST 수 */
    uint16_t link_last_http;
    uint32_t t_now, t_sent;
    uint32_t link_posts, link_ok, link_http_err, link_reopens, link_dropped;   /* 이번 연결에서: 보낸 POST · 200 대답 · 다른 대답 · 다시 엶 · 버린 줄 */
    char host[LTE_LINK_HOST_MAX], path[LTE_LINK_PATH_MAX];
    char tx[LTE_LINK_BUF_UDP];      /* HTTPS 길은 앞 LTE_LINK_BUF 만 씀 (tx_cap) */
    size_t tx_cap;                  /* 이번 연결의 칸 크기 — lte_link_start 가 길에 따라 정함 */
    size_t tx_len;
    size_t tx_sent;                 /* tx 앞쪽 이만큼은 보냈고 대답(HTTP 상태 줄)을 기다리는 중 — 대답 없이 연결이 닫히면 다시 보냄 (11/30 검수 고칠 것 1) */
    size_t post_len[2];             /* 대답을 기다리는 POST 마다 본문 길이 (보낸 순서) */
    void (*on_line)(void *ctx, const char *line);   /* 서버 대답 본문 중 "F," · "C," · "A," 로 시작하는 줄 (원격 갱신 줄 · 명령 · 받은 순번 알림) — lte_set_line_cb */
    void *on_line_ctx;
    /* UDP 길 (12/7) */
    bool udp_set;                   /* 보낼 곳 · 키가 정해져 있음 (lte_link_cfg_udp) */
    bool udp;                       /* 보고 연결을 UDP 로 엶 (lte_link_use_udp — cfg 하면 켜짐) */
    char udp_host[LTE_LINK_HOST_MAX];
    uint16_t udp_port;
    uint8_t udp_eui[8];
    gmudp_keys_t udp_keys;
    uint32_t udp_ctr;               /* 마지막으로 쓴 패킷 순번 — 보낼 때마다 1 늘림. 절대 되돌아가면 안 됨: 수신기가 기기마다 받은 가장 큰 순번 이하는 버림 (12/7 검수 막1) */
    uint32_t udp_ctr_max;           /* 이 순번까지만 써도 됨 — 부르는 쪽이 플래시에 먼저 적어 둔 값 (lte_udp_ctr_allow). 다 쓰면 줄은 칸에 둔 채 안 보냄 */
    uint32_t udp_ctr_blocked;       /* 위 한도 때문에 못 보낸 걸음 수 (로그 · 시험용) */
    uint32_t udp_ctr_sent;          /* 대답을 기다리는 패킷의 순번 · 서명 */
    uint8_t udp_tag[GMUDP_TAG];
    bool udp_tag_ok;                /* 위 둘이 살아 있음 (보낸 뒤 ~ 연결을 다시 열 때까지) */
    bool udp_replied;               /* 그 패킷의 대답을 이미 셈 (조각이 여러 개여도 한 번만) */
    uint8_t udp_parts;              /* 받은 조각 번호 표시 — 같은 조각이 또 오면 버림 */
    uint8_t udp_parts_n;            /* 그 대답의 전체 조각 수 (첫 조각에서 읽음, 0 = 아직 못 받음) */
    uint8_t udp_st;                 /* 그 대답의 상태 (첫 조각에서 읽음, 0 = 받음) */
    uint32_t udp_t_part;            /* 첫 조각을 받은 초 — LTE_UDP_PART_WAIT_S 를 잼 */
    bool line_signed;               /* 지금 on_line 으로 넘기는 줄이 서명 확인된 UDP 대답에서 옴 (HTTPS 본문 줄이면 false) — 교정 명령 05 는 이때만 받음 (12/17) */
    bool udp_heard;                 /* 이번 연결(lte_link_start 뒤)에서 서명 맞는 대답을 한 번이라도 받음 — 못 받고 끝나면 link_err 3 */
    uint32_t udp_bad;               /* 버린 패킷 수 (머리 서명 틀림 · 서명 틀림 · 다른 패킷의 대답 · 기다리는 것 없음) */
    uint32_t udp_opens;             /* 서명 확인(풀기)까지 간 패킷 수 — 머리 서명에서 걸러지면 안 셈 (로그 · 시험용) */
    uint8_t udp_pkt[GMUDP_MAX];     /* 보낼 패킷을 만드는 칸 (받은 패킷을 풀 때도 씀) */
    uint8_t udp_rx[LTE_UDP_RX];
    size_t udp_rx_len;
} lte_t;

void lte_init(lte_t *l, const lte_io_t *io);
bool lte_busy(const lte_t *l);
/* 켜기 시작 (이미 하는 중이면 false). 셀 3.6 V 확인은 부르는 쪽이 함.
 * 모듈이 이미 켜져 있으면(STATUS 높음) PWRKEY 를 누르지 않고 바로 다음 단계로 감 — 켜진 모듈에 누르면 꺼짐 */
bool lte_start(lte_t *l, uint32_t now_s);
/* 보고 연결: 보낼 곳 (https://host/path). 너무 길거나 비었으면 false */
bool lte_link_cfg(lte_t *l, const char *host, const char *path);
/* 보고 연결을 UDP 로도 보낼 수 있게 (12/7): 보낼 곳 host:port · 기기 DevEUI · 기기 키 32 B · 순번 시작값(RTC 시각 — 다시 켜도 앞 순번과 안 겹치게).
 * 값이 이상하면 false. 되면 그 뒤 보고 연결은 UDP 로 엶 (HTTPS 주소가 같이 있어도 — lte_link_use_udp 로 바꿈) */
bool lte_link_cfg_udp(lte_t *l, const char *host, uint16_t port, const uint8_t eui[8], const uint8_t key[32], uint32_t ctr_seed);
/* 순번 한도 (12/7 검수 막1): 다음 패킷 순번이 max 를 넘으면 안 보냄. cfg 직후 한도 = ctr_seed (아무것도 못 보냄) —
 * 부르는 쪽(app.c)이 플래시에 '여기까지 씀'을 먼저 저장한 뒤 그 값을 줌. 다시 켜면 저장된 값부터 이어 가므로 순번이 안 되돌아감 */
void lte_udp_ctr_allow(lte_t *l, uint32_t max);
/* 마지막으로 쓴 패킷 순번 */
uint32_t lte_udp_ctr_last(const lte_t *l);
/* 보고 연결을 어느 길로 열지: true = UDP · false = HTTPS. 그 길이 정해져 있지 않거나 연결을 켠 중이면 false (안 바뀜) */
bool lte_link_use_udp(lte_t *l, bool on);
/* 보고 연결 켜기 시작: 켜고 → 망 등록 → 데이터 연결 → TLS 열기, 그 뒤 lte_stop 할 때까지 켜 둠. 주소가 없거나 하는 중이면 false */
bool lte_link_start(lte_t *l, uint32_t now_s);
/* 서버가 대답 본문에 실어 준 줄을 받을 곳 (12/1 원격 갱신 · 받은 순번 알림). "F," · "C," · "A," 로 시작하는 줄만 넘김 — lte_step 안에서 불리니 짧게 끝낼 것 */
void lte_set_line_cb(lte_t *l, void (*fn)(void *ctx, const char *line), void *ctx);
/* TLS 가 열려 있어 지금 보낼 수 있나 */
bool lte_link_up(const lte_t *l);
/* 보낼 줄 하나를 쌓음 (줄바꿈은 여기서 붙임). 다음 lte_step 에서 쌓인 줄을 POST 하나로 보냄.
 * 연결을 여는 중 · 다시 여는 중에도 쌓임 (넘치면 오래된 줄부터 버림). 보고 연결이 아니면 false */
bool lte_link_put(lte_t *l, const char *line, size_t n);
/* 보낼 줄 칸에 남은 자리 (B). 보고 연결이 아니면 0 — 이만큼 안에서만 넣으면 오래된 줄을 안 버림 (12/1 한 시간 묶음) */
size_t lte_link_room(const lte_t *l);
/* 보낼 줄 칸 전체 크기 (HTTPS 640 B · UDP 2880 B). 남은 자리가 이것과 같으면 칸이 다 빈 것 = 앞서 보낸 것의 대답을 다 받음 */
size_t lte_link_cap(const lte_t *l);
/* 지금 켜져 있나 (STATUS) */
bool lte_is_on(const lte_t *l);
/* 켜져 있는 모듈을 끄기만 함 (PWRKEY → 안 되면 리셋 뒤 PWRKEY). 꺼져 있거나 하는 중이면 false */
bool lte_off_start(lte_t *l, uint32_t now_s);
/* 1 s 마다 부름. 아직 하는 중이면 true */
bool lte_step(lte_t *l, uint32_t now_s);
/* 셀이 낮아 쉬기 전 등: 가능한 빨리 끄는 쪽으로 (끝날 때까지 lte_step 계속 부를 것) */
void lte_stop(lte_t *l);
/* LoRa 로 올릴 결과 11 바이트 (형식 2, 11/30): 형식 · 결과 · 끈 방법 · 등록 상태 · 신호 · 걸린 초 2(큰 쪽 먼저) ·
 * 데이터 결과(lte_data_t) · ping 보냄 · ping 받음 · 평균 왕복 10 ms 단위(0–2550 ms, 넘으면 255)
 * 데이터 결과가 0(안 함)이면 뒤 3 바이트는: 망 거절 사유 2(큰 쪽 먼저) · APN 비움 표시(1) — 망 등록 실패를 원격으로 보려고
 * 데이터 결과가 보고 연결(7 이상)이면 뒤 3 바이트는: 오류 번호 2(큰 쪽 먼저) · 다시 연 횟수 */
size_t lte_result_encode(const lte_result_t *r, uint8_t out[LTE_RESULT_LEN]);
const char *lte_code_name(lte_code_t c);
const char *lte_data_name(lte_data_t d);

/* 아래는 맥 시험용으로 드러내 둠 */
int lte_cmd(lte_t *l, const char *cmd, const char *want, char *val, size_t val_len, uint32_t timeout_ms);
int lte_scan_mode_of(const char *v);   /* "+QCFG: " 뒤 글 → nwscanmode 값 (못 읽으면 −1) */
