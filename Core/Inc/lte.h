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
 * 그 초는 "켜진 뒤 흐른 초"처럼 뛰지 않는 것이어야 함 — RTC 시각을 그대로 주면 망 시각으로 시계를 맞출 때
 * 기다림이 한꺼번에 끝나, 꺼지는 중인 모듈에 PWRKEY 를 눌러 다시 켤 수 있음 (11/17 검수).
 * 그동안 측정 · LoRa 는 그대로 돎. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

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
#define LTE_TLS_BACKOFF_S   5u            /* 못 열 때마다 이만큼씩 더 쉬고 다시 */
#define LTE_LINK_RETRY_MAX  5u            /* 잇달아 이만큼 못 열면 끔 (부르는 쪽이 나중에 다시 켬) */
#define LTE_LINK_REPLY_S    30u           /* 보낸 뒤 대답이 이만큼 없으면 닫고 다시 엶 */
#define LTE_LINK_HTTP_BAD_MAX 8u          /* 200 아닌 대답이 잇달아 이만큼이면 끔 (주소가 바뀜 · 토큰 틀림 — 계속 보내 봐야 셀만 씀) */
#define LTE_RECV_CHUNK      1500u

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
    LTE_D_TLS_FAIL,         /* 8: TLS 를 못 엶 (link_err = +QSSLOPEN 오류 번호 · 1 = 명령 거절 · 2 = 대답 없음) */
    LTE_D_LINK_LOST,        /* 9: 열렸던 연결이 끊긴 뒤 다시 못 엶 */
    LTE_D_HTTP_FAIL,        /* 10: 서버가 계속 200 아닌 대답 (link_err = HTTP 상태) */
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
    uint16_t link_err;      /* 보고 연결: 오류 번호 (lte_data_t 설명) */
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
    uint8_t mode_tries;             /* LTE_S_MODE 에서 해 본 횟수 (로그 · 시험용) */
    uint8_t open_fails, http_bad_run;
    uint16_t awaiting;              /* 보냈는데 아직 대답을 못 받은 POST 수 */
    uint16_t link_last_http;
    uint32_t t_now, t_sent;
    uint32_t link_posts, link_ok, link_http_err, link_reopens, link_dropped;   /* 이번 연결에서: 보낸 POST · 200 대답 · 다른 대답 · 다시 엶 · 버린 줄 */
    char host[LTE_LINK_HOST_MAX], path[LTE_LINK_PATH_MAX];
    char tx[LTE_LINK_BUF];
    size_t tx_len;
    size_t tx_sent;                 /* tx 앞쪽 이만큼은 보냈고 대답(HTTP 상태 줄)을 기다리는 중 — 대답 없이 연결이 닫히면 다시 보냄 (11/30 검수 고칠 것 1) */
    size_t post_len[2];             /* 대답을 기다리는 POST 마다 본문 길이 (보낸 순서) */
    void (*on_line)(void *ctx, const char *line);   /* 서버 대답 본문 중 "F," · "C," · "A," 로 시작하는 줄 (원격 갱신 줄 · 명령 · 받은 순번 알림) — lte_set_line_cb */
    void *on_line_ctx;
} lte_t;

void lte_init(lte_t *l, const lte_io_t *io);
bool lte_busy(const lte_t *l);
/* 켜기 시작 (이미 하는 중이면 false). 셀 3.6 V 확인은 부르는 쪽이 함.
 * 모듈이 이미 켜져 있으면(STATUS 높음) PWRKEY 를 누르지 않고 바로 다음 단계로 감 — 켜진 모듈에 누르면 꺼짐 */
bool lte_start(lte_t *l, uint32_t now_s);
/* 보고 연결: 보낼 곳 (https://host/path). 너무 길거나 비었으면 false */
bool lte_link_cfg(lte_t *l, const char *host, const char *path);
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
