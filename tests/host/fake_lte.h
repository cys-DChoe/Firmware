/* 맥 시험용 가짜 EG915U — 시간(초)에 따라 켜지고 · 대답하고 · 꺼짐 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "lte.h"

typedef struct {
    uint32_t *now;                 /* 시험이 돌리는 초 시계 */
    uint32_t ms;
    bool on, key_down, io, rst_down;
    uint32_t key_t, boot_t, off_at;
    /* 시험에서 바꾸는 성질 */
    bool dead;                     /* 전원이 안 들어옴 */
    bool no_vddio2;
    bool sim;                      /* 유심 있음 */
    uint32_t reg_after;            /* 켜진 뒤 이 초가 지나면 등록 */
    uint8_t reg_stat;              /* 등록되면 이 값 (1 · 5) */
    uint32_t qpowd_delay;          /* AT+QPOWD 뒤 꺼질 때까지 초 (보통 3, 망 상태에 따라 길어짐) */
    uint8_t creg_stat;             /* 2G 등록 상태 (+CREG) — 0 = 안 됨 */
    uint8_t scan_mode;             /* AT+QCFG="nwscanmode" 저장값 (0 자동 · 1 GSM 만 · 3 LTE 만) — 모듈이 스스로 저장, 다시 켜도 남음 */
    bool scan_reject;              /* nwscanmode 쓰기를 ERROR 로 (모르는 펌웨어 흉내) */
    int scan_err_n;                /* 처음 이만큼의 nwscanmode 명령(읽기 · 쓰기)은 ERROR — 켠 직후 바쁨 흉내 (12/3 검수 b-3) */
    bool scan_silent;              /* nwscanmode 명령에 아무 대답 없음 */
    bool scan_write_noop;          /* 쓰기는 OK 인데 값이 안 바뀜 */
    uint8_t scan_pending;          /* effect 0 으로 쓴 값 — 다시 켜야 적용 (0xFF = 없음) */
    int scan_sets, creg_cmds, cereg_cmds;
    bool qpowd_ignored, key_off_ignored, key_ignored_until_reset;
    /* 데이터 시험 (11/30) */
    bool apn_reject, act_fail, no_qping, ping_lost;   /* APN 설정 거절 · 연결 실패 · QPING 없음 · 대답 없음 */
    char apn[32];                  /* 모듈에 저장된 1번 연결 설정 APN (11/30: "data.mono" 면 망이 붙기를 받아 주지 않음 — 실물 흉내) */
    bool apn_blocks;               /* 위 흉내를 켬 */
    uint16_t reject_cause;         /* 붙기 거절 사유 (+CEREG 3 의 reject_cause, 0 = 없음) */
    bool cereg3;                   /* AT+CEREG=3 받음 */
    int cfun_cmds, qicsgp_sets;
    uint32_t cfun_t;               /* 마지막 AT+CFUN=1 시각 (붙기를 다시 시작) */
    uint32_t act_delay;            /* AT+QIACT 가 OK 까지 걸리는 초 */
    uint32_t act_ok_at;            /* 이 시각에 OK (0 = 없음) */
    bool act_open, ping_due;
    uint32_t ping_at;
    int qping_cmds, qideact_cmds;
    /* 보고 연결 (11/30): TLS 소켓 · HTTP 서버 흉내 */
    unsigned tls_err;              /* +QSSLOPEN: 0,<이 값> (0 = 열림) */
    int tls_fail_first;            /* 처음 이만큼은 579(핸드셰이크 실패)로 */
    uint32_t tls_delay;            /* AT+QSSLOPEN 뒤 결과 URC 까지 초 */
    bool tls_no_urc;               /* 결과 URC 가 끝내 안 옴 */
    bool sni_reject;               /* "sni" 설정을 모르는 펌웨어 */
    unsigned http_status;          /* 서버 대답 상태 (기본 200) */
    uint32_t resp_delay;           /* 보낸 뒤 대답까지 초 */
    bool no_reply;                 /* 서버가 대답을 안 함 */
    bool deact_silent;             /* AT+QIDEACT=1 에 대답 안 함 (닫는 중에 머묾 — 12/1 재검수) */
    bool dead_conn;                /* 죽은 연결: SEND OK 는 오지만 서버엔 안 닿고 대답도 없음 (12/1 검수) */
    uint32_t got_mask;             /* 서버에 닿은 포트 5 줄 번호(보고 16진 앞 두 자리, 10진 0–31) 표시 */
    int close_after_posts;         /* 이만큼 POST 를 받으면 서버가 끊음 (0 = 안 끊음) */
    bool send_fail;                /* AT+QSSLSEND 가 SEND FAIL */
    bool tls_open;
    uint32_t tls_urc_at, resp_at;
    int resp_due;                  /* 아직 안 준 대답 수 */
    int raw_left;                  /* '>' 뒤 받을 글자 수 */
    char req[2048];                /* 마지막으로 받은 POST 전문 */
    int req_len;
    char sock[16384];              /* 모듈에 쌓인 서버 대답 */
    int sock_len;
    /* 원격 갱신 (12/1): 서버 대답 본문 · 머리글 · 끊겨 오는 모양을 시험이 정함 */
    int (*body_cb)(void *ctx, const char *req_body, char *out, int cap);   /* POST 하나마다 불림: 대답 본문을 out 에 쓰고 길이를 돌려줌 (0 이하 = 기본 본문) */
    void *body_ctx;
    const char *hdr_extra;         /* 대답 머리글에 더 끼울 줄들 ("이름: 값\r\n" 꼴, 128자를 넘겨도 됨) */
    bool chunked;                  /* 본문을 Transfer-Encoding: chunked 로 (Content-Length 없음 — 터널 앞단 흉내) */
    int split_at;                  /* 다음 대답을 이 바이트에서 둘로 나눠 줌: 앞쪽을 다 읽어 간 뒤에야 뒤쪽이 도착 (TCP 조각, 한 번 쓰고 0 으로) */
    int split_body_at;             /* 같은데 자리를 본문 처음부터 셈 (머리글 길이를 몰라도 줄 한가운데를 고르게) */
    char bodies[8192];             /* body_cb 가 만든 본문들 (아직 안 준 대답 차례대로) */
    int body_len[8], body_n, bodies_len;
    char late[16384];              /* 나눠 줄 때 뒤쪽 조각 */
    int late_len;
    char tls_host[80];
    int sslopen_cmds, sslclose_cmds, sslcfg_cmds, posts, recv_cmds;
    int lines_p1, lines_p5;        /* 받은 본문 줄 수 (포트 1 · 5) */
    int presses, resets, cmds;
    char rx[8192];
    int rx_head, rx_tail;
    char tx[160];
    int tx_len;
} fake_lte_t;

void fake_lte_new(fake_lte_t *f, uint32_t *now);
void fake_lte_io(fake_lte_t *f, lte_io_t *io);
void fake_lte_urc(fake_lte_t *f, const char *s);   /* 모듈 알림을 끼워 넣음 (예: "\r\n+QIURC: \"pdpdeact\",1\r\n") */
