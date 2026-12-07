/* 맥 시험용 가짜 EG915U — 시간(초)에 따라 켜지고 · 대답하고 · 꺼짐
 * 12/7 6차: 직렬 모듈 — 명령은 받은 차례로 하나씩 하고, 오래 걸리는 명령(소켓 닫기 · AT+QIDEACT · AT+QIACT=1)을 하는 동안 온 명령은
 * 그것이 끝난 뒤에 함 (대답도 그 차례). 엉뚱한 OK · ERROR 는 드라이버가 기다리다 그만둔 명령의 늦은 대답으로만 생김.
 * 그 밖의 흠: 줄 잃기(lose_*) · 알림 끼우기(urc_mid). 없는 줄을 지어내거나 차례를 바꾸는 손잡이(5차까지의 stray_*)는 뺌 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "gmudp.h"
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
    uint32_t act_delay;            /* AT+QIACT=1 이 OK 까지 걸리는 초 (그동안 뒤 명령은 기다림) */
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
    bool deact_silent;             /* AT+QIDEACT=1 의 끝 줄을 잃음 (닫기는 함 — 6차부터 줄 잃기로 봄) */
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
    /* UDP 길 (12/7): UDP 소켓 · 서버 흉내 — 받은 패킷을 gmudp 로 풀고 대답 패킷을 만들어 줌 */
    gmudp_keys_t udp_keys;         /* 서버가 아는 기기 키 (시험이 gmudp_derive 로 넣음) */
    unsigned udp_err;              /* +QIOPEN: 0,<이 값> (0 = 열림) */
    int udp_fail_first;            /* 처음 이만큼은 566 으로 */
    bool udp_open, raw_udp;
    uint32_t udp_urc_at, udp_resp_at;
    unsigned udp_port;
    int udpopen_cmds, udpclose_cmds, udp_sends, udp_rd_cmds;
    int udp_got, udp_bad;          /* 서버에 닿은(서명 맞는) 패킷 수 · 서명이 틀려 버린 수 */
    int udp_lines;                 /* 닿은 기록 수 */
    int udp_last_len;              /* 마지막으로 닿은 패킷 길이 */
    long udp_up_bytes, udp_dn_bytes;   /* 닿은 올림 패킷 · 만든 대답 패킷 바이트 합 (IP · UDP 머리 28 B 는 빼고) */
    char udp_text[16384];          /* 닿은 기록을 "<DevEUI>,<포트>,<16진>\n" 줄로 되돌려 이어 붙인 것 (HTTPS 본문과 같은 글) */
    int udp_text_len;
    uint8_t udp_status;            /* 대답 상태 (0 = 받음) */
    int udp_lose, udp_lose_up;     /* 다음 이만큼: 대답을 잃음(서버는 받음) · 올림 패킷을 잃음 */
    bool udp_bad_tag;              /* 대답 서명을 한 비트 틀리게 */
    bool udp_stale;                /* 대답을 앞 패킷의 서명에 묶어 줌 (옛 대답을 다시 보내는 공격 흉내) */
    bool udp_dup;                  /* 대답 조각마다 두 번 줌 */
    bool udp_concat;               /* 쌓인 패킷을 AT+QIRD 한 번에 붙여 줌 */
    int udp_cut_at;                /* 다음 AT+QIRD 는 이 바이트까지만 주고 나머지는 다음 읽기에 (0 = 안 나눔, 한 번 쓰고 0 으로) */
    int udp_part_max;              /* 대답 조각 하나에 싣는 글 최대 (0 = 꽉 채움) */
    uint8_t udp_q[8192], udp_hold[8192];   /* 모듈에 쌓인 대답 패킷 · 아직 오는 중인 것 */
    int udp_q_len, udp_q_n, udp_q_lens[32], udp_hold_len, udp_hold_n, udp_hold_lens[32];
    uint32_t udp_hold_at[32];      /* 오는 중인 패킷마다 도착 시각 */
    /* 12/7 검수 고1 · 고2 · 고3 흉내 */
    uint32_t udp_part_delay;       /* 조각 i 는 조각 0 보다 i × 이만큼 초 늦게 도착 (0 = 같이) */
    uint8_t udp_drop_mask;         /* 이 비트의 조각은 길에서 사라짐 (시험이 지울 때까지) */
    bool udp_parts_force;          /* 대답 평문의 조각 수 칸을 아래 값으로 (틀린 조각 수 흉내) */
    uint8_t udp_parts_val;
    int udp_parts_last;            /* 마지막 대답의 조각 수 */
    uint8_t udp_foreign[2048];     /* 다음 대답 앞에 끼울 남의 데이터그램 (한 번 쓰고 비움) */
    int udp_foreign_len;
    int udp_junk_blocks;           /* 다음 대답 앞에 이만큼의 가짜 대답(머리 · DevEUI · 순번은 맞고 머리 서명 · 서명은 틀림)을 붙인 데이터그램 하나 (한 번 쓰고 0) */
    int udp_junk_size;             /* 위 가짜 하나의 크기 (0 = 가장 작은 패킷 36 B). 16 이면 꼴만 맞춘 머리 16 B 를 촘촘히 — 자리마다 머리 서명 확인이 한 번씩 */
    int qisde_cmds;                /* AT+QISDE=0 받은 수 */
    bool pdp_dead;                 /* pdpdeact 뒤 AT+QIDEACT 가 끝나기 전 — AT+QIACT=1 은 ERROR (fake_lte_pdpdeact) */
    /* 12/7 2차 검수 L1 · L3 · L4 흉내 */
    const char *pdpdeact_cmd;      /* 이 글로 시작하는 명령을 할 때 대답 전에 pdpdeact (명령 대답을 기다리는 중에 알림이 옴) */
    int pdpdeact_n;                /* 위를 이만큼 (0 이면 위 명령은 안 봄) */
    uint32_t deact_delay;          /* AT+QIDEACT=1 에 걸리는 초 (0 = 바로) — 그동안 뒤 명령은 기다림 */
    bool pdpdeact_after_open;      /* 열기 명령(QIOPEN · QSSLOPEN)마다 OK 뒤 · 결과 알림 전에 pdpdeact (Quectel 에서 흔한 차례 — 3차 L2) */
    int qiact_cmds, qiact_errs;    /* AT+QIACT=1 받은 수 · 그중 ERROR 로 대답한 수 */
    int udp_rd_silent;             /* 다음 이만큼의 AT+QIRD 에 대답 안 함 (아무것도 안 꺼냄) */
    bool udp_rd_stray_ok;          /* 다음 AT+QIRD 대답 앞에 앞 QIRD 의 늦은 끝 OK 를 끼움 (한 번 쓰고 끔 — 앞 읽기가 끝 OK 를 1 s 넘게 기다린 것) */
    uint32_t udp_rest_delay;       /* 조각 1 부터는 조각 0 보다 이만큼 늦게 한꺼번에 도착 (0 = udp_part_delay 대로) */
    int act_oks;                   /* AT+QIACT=1 에 OK 로 대답한 수 (연결이 정말 열린 수) */
    int act_open_errs;             /* 이미 열린 연결에 받은 AT+QIACT=1 수 (qiact_errs 에도 셈) */
    uint32_t deact_done_t;         /* 마지막으로 연결 닫기(AT+QIDEACT=1)가 끝난 초 */
    char cmd_log[4096];            /* 받은 명령을 차례로 "명령\n" — 시험이 cmd_log_len = 0 으로 비움, 차면 더 안 적음 */
    int cmd_log_len;
    /* 12/7 6차: 직렬 모듈 */
    char cq[64][160];              /* 받았는데 아직 안 한 명령 (차례대로) */
    int cq_head, cq_n, cq_drop;
    uint8_t run;                   /* 지금 하는 오래 걸리는 명령 (fake_lte.c FR_*) */
    uint32_t run_end;              /* 그것이 끝나는 모듈 시각 (ms) */
    bool run_ok, run_lose, run_lose2;   /* 끝날 때 OK 인가 · 대답 줄을 잃나 (두 자리) */
    int run_lose_line, run_lose2_line;
    char run_cmd[160];
    bool cur_lose, cur_lose2;      /* 지금 대답하는 명령이 줄을 잃을 차례 (자리 1 · 2) */
    int cur_lose_line, cur_lose2_line;
    uint32_t mt_last, ms_sec, ms_base;   /* 모듈 시각(ms) = 초 × 1000 + 그 초에 io.ms 를 부른 수, 뒤로 안 감 */
    uint32_t close_ms;             /* 소켓 닫기(QICLOSE · QSSLCLOSE) 대답까지 ms (0 = 바로) — 드라이버 한도(1 s · 10 s)를 넘기면 늦은 대답이 됨 */
    uint32_t act_ms;               /* AT+QIACT=1 이 OK 까지 걸리는 ms (0 = act_delay 초) */
    uint32_t act_err_s;            /* 연결 닫기가 끝난 뒤 이 초 안에 한 AT+QIACT=1 은 ERROR — 망 쪽이 아직 정리 중 ('닫는 중 ERROR') [가정] */
    uint32_t act_err_ms;           /* 위 ERROR · 끊긴 연결(pdp_dead)에 한 AT+QIACT=1 의 ERROR 까지 ms (0 = 바로) */
    int deact_busy;                /* 이만큼의 AT+QIDEACT=1 은 다 한 뒤 ERROR — 연결은 끊긴 채 남음 (바빠서 못 닫음) [가정] */
    bool deact_hide;               /* 끊겼는데 아직 안 닫은 연결 1(pdp_dead)이 AT+QIACT? 에 안 보임 (기본은 보임) — 그래도 AT+QIACT=1 은 ERROR [가정] */
    const char *slow_cmd;          /* 이 글로 시작하는 명령 다음 slow_n 개는 slow_ms 걸림 (드라이버가 시간을 넘김 → 늦은 대답) */
    uint32_t slow_ms;
    int slow_n;
    bool slow_err;                 /* 그 늦은 대답을 ERROR 로 */
    const char *slow_after;        /* 있으면 이 글로 시작하는 명령을 모듈이 한 뒤부터 셈 (lose_after 와 같음, 12/7 6차 3) */
    bool slow_armed;
    const char *lose_cmd;          /* 줄 잃기: 이 글로 시작하는 명령의 lose_occ 번째(1 부터, 시험이 lose_seen = 0 으로 셈을 시작) 대답 중 */
    int lose_occ, lose_line;       /* lose_line 번째 줄(0 부터 · −1 = 끝 줄)을 잃음 */
    int lose_seen, lost;
    const char *lose_after;        /* 있으면 이 글로 시작하는 명령을 모듈이 한 뒤부터 셈 (예: AT+QIACT=1 뒤 첫 AT+CGMI — 드라이버가 앞에 몇 개 보냈든) (12/7 6차 2) */
    bool lose_armed;
    const char *lose2_cmd, *lose2_after;   /* 둘째 자리 (줄 둘 잃기 — 검수 F1 · F2 · F3) */
    int lose2_occ, lose2_line, lose2_seen;
    bool lose2_armed;
    const char *urc_mid;           /* 대답마다 끝 줄 앞에 끼울 알림 (NULL = 안 끼움) */
    int urc_given;
    int early;                     /* AT+QIDEACT=1 이 아직 기다리거나 하는 중인데 받은 명령 수 (구분 명령 AT+CGMI · 끄기 AT+QPOWD 빼고) — 닫기 전에 연결을 묻거나 믿은 것 */
    char early_cmd[40];            /* 그 첫 명령 (시험 로그용) */
    int cgmi_cmds;
    /* 12/7 7차 */
    int pdp_line;                  /* 0 아니면: 이제부터 내는 대답 줄을 세어 이 번째(1 부터) 줄 앞에 pdpdeact (진짜 끊김 — 시험이 자리를 고름) */
    int cgmi_mark_lose;            /* 다음 이만큼의 AT+CGMI 는 표시 줄("Quectel")을 잃고 OK 만 옴 */
    uint8_t udp_prev_tag[GMUDP_TAG];
    bool udp_prev_ok;
    /* 12/7 8차 */
    struct {
        const char *cmd, *after;   /* after(있으면) 뒤 cmd 로 시작하는 명령의 occ 번째(1 부터) 하나가 ms 걸림 — slow_* 와 따로 더 (늦은 명령 여럿) */
        int occ, seen;
        uint32_t ms;
        bool err, armed;           /* err 면 늦은 대답이 ERROR */
    } slows[4];
    bool run_err;                  /* 지금 하는 늦은 명령(FR_SLOW)이 ERROR 로 끝남 */
    int prompt_lose;               /* 다음 이만큼의 보내기 명령은 '>' 를 잃음 (모듈은 본문을 기다림) */
    int fill_bytes;                /* '>' 뒤 본문으로 받은 CR 수 (머리글 CR 포함 — 드라이버가 채웠는지 대략 봄, 8차) */
    /* 12/7 9차 */
    int eaten;                     /* 본문으로 먹힌 명령 수 — '>' 뒤 받은 본문에 "AT+" 가 든 보내기 수 (드라이버가 명령을 본문 자리에 씀) */
    /* 12/7 10차 */
    long wr_bytes;                 /* 드라이버가 쓴 바이트 합 (UART 시간 셈 — 115200 bps 에서 1 B = 10 비트) */
    /* 12/7 11차 */
    int dat_lose_occ;              /* 데이터 안 바이트 잃기: 데이터가 있는 AT+QSSLRECV · AT+QIRD 대답 중 이 번째(1 부터, dat_lose_seen = 0 으로 셈 시작) */
    int dat_lose_at, dat_lose_n;   /* 그 데이터의 at 번째 바이트(0 부터)부터 n 바이트를 잃음 (UART 잡음 — 머리 줄 · 끝 OK 는 그대로) */
    int dat_lose_line;             /* 0 이상이면 위 대신 데이터의 이 번째 줄(0 부터, 줄바꿈까지)을 잃음 (−1 = 안 씀) */
    int dat_lose_seen, dat_lost;   /* 셈 · 잃은 바이트 수 */
    uint8_t cfun;                  /* 모듈 기능 (1 = 켬 · 4 = 비행 모드 — 망에 안 붙음). 켜질 때 1, 저장 안 됨 */
    int cfunq_cmds;                /* AT+CFUN? 받은 수 */
} fake_lte_t;

void fake_lte_new(fake_lte_t *f, uint32_t *now);
void fake_lte_io(fake_lte_t *f, lte_io_t *io);
void fake_lte_urc(fake_lte_t *f, const char *s);   /* 모듈 알림을 끼워 넣음 (예: "\r\n+QIURC: \"pdpdeact\",1\r\n") */
/* 망이 데이터 연결을 끊음: 연결은 닫히고 소켓은 남은 채(QICLOSE · QSSLCLOSE 전엔 다시 열기 ERROR, 보내기도 ERROR) 알림 — AT+QIDEACT 전엔 AT+QIACT=1 도 ERROR.
 * AT+QIDEACT 는 그 연결의 소켓을 다 닫음 (TCP/IP AT 문서: 연결을 닫으면 그 위 소켓도 닫힘 — 2차 L4) */
void fake_lte_pdpdeact(fake_lte_t *f);
