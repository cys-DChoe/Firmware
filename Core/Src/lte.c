/* LTE 모듈 EG915U — 설명은 lte.h */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lte.h"

void lte_init(lte_t *l, const lte_io_t *io)
{
    memset(l, 0, sizeof(*l));
    l->io = *io;
}

bool lte_busy(const lte_t *l)
{
    return l->state != LTE_S_IDLE;
}

static void go(lte_t *l, lte_state_t s, uint32_t now)
{
    l->state = s;
    l->t_state = now;
}

static uint32_t since(const lte_t *l, uint32_t now)
{
    return now - l->t_state;
}

/* ---------- 줄 받기 · 명령 ---------- */

/* 서버 대답 하나: 상태 셈 · 그 POST 본문을 칸에서 뺌 */
static void link_status(lte_t *l, unsigned st)
{
    l->link_last_http = (uint16_t)st;
    if (st == 200u) {
        l->link_ok++;
        l->http_bad_run = 0;
        l->open_fails = 0;                      /* 실패 셈은 TLS 가 열릴 때가 아니라 서버가 200 으로 답할 때 지움 (12/3 검수 5번) */
    } else {
        l->link_http_err++;
        if (l->http_bad_run < 255u) {
            l->http_bad_run++;
        }
    }
    if (l->awaiting > 0u) {
        /* 이 대답의 POST 는 끝남 (200 이든 아니든 — 거절된 것은 다시 보내도 같음) → 그 본문을 칸에서 뺌 */
        size_t n = l->post_len[0];
        if (n > l->tx_sent) {
            n = l->tx_sent;
        }
        memmove(l->tx, l->tx + n, l->tx_len - n);
        l->tx_len -= n;
        l->tx_sent -= n;
        l->post_len[0] = l->post_len[1];
        l->post_len[1] = 0;
        l->awaiting--;
    }
    l->t_sent = l->t_now;
}

/* 보고 연결 중: 줄이 완성될 때마다 봄 — 누가 읽든(명령 대답을 기다리는 중이든 · 버리는 중이든) 알림과 서버 대답을 놓치지 않게 */
static void link_note(lte_t *l)
{
    const char *s = l->line;
    if (strncmp(s, "+QSSLURC: \"recv\"", 16) == 0) {
        l->rx_pending = true;
    } else if (strncmp(s, "+QSSLURC: \"closed\"", 18) == 0) {
        l->closed = true;
    } else if (strncmp(s, "+QIURC: \"pdpdeact\"", 18) == 0) {
        l->pdp_lost = true;
    } else {
        char *h = strstr(l->line, "HTTP/1.");
        if ((s[0] == 'F' || s[0] == 'C' || s[0] == 'A') && s[1] == ',' && l->on_line != NULL) {
            /* 서버가 본문에 실어 준 줄 (원격 갱신 줄 · 명령 · 받은 순번 알림 12/1). 본문 끝 줄에 줄바꿈이 없으면 다음 대답의 상태 줄이 그 줄 끝에
             * 붙어 옴 → 상태 줄은 떼고 넘김 (떼지 않으면 줄이 길이 틀림으로 버려지고, 아래에서 상태도 못 세어 30 s 뒤 다시 엶 — 12/1 검수) */
            const char keep = h != NULL ? *h : '\0';
            if (h != NULL) {
                *h = '\0';
            }
            l->on_line(l->on_line_ctx, s);
            if (h != NULL) {
                *h = keep;
            }
        }
        /* 서버 대답 상태 줄 "HTTP/1.1 200 OK". 대답 두 개가 한 번에 오면 둘째 상태 줄이 첫째 본문 끝에 줄바꿈 없이 붙어
         * 한 줄 안에 들어옴 (11/30 검수 중 발견) → 줄 머리만 보지 말고 줄 안을 다 찾음 */
        for (const char *p = h; p != NULL; p = strstr(p + 7, "HTTP/1.")) {
            if (strlen(p) < 12u || p[8] != ' ') {
                continue;
            }
            link_status(l, (unsigned)atoi(p + 9));
        }
    }
}

/* 대답을 기다리던 POST 를 모두 '안 보냄'으로 되돌림 — 연결을 다시 연 뒤 칸에 남은 줄을 처음부터 다시 보냄 */
static void inflight_reset(lte_t *l)
{
    l->awaiting = 0;
    l->tx_sent = 0;
    l->post_len[0] = l->post_len[1] = 0;
}

/* 받은 글자 하나를 줄에 보탬. 줄이 완성되면 true */
static bool feed(lte_t *l, int c)
{
    if (c == '\r') {
        return false;
    }
    if (c == '\n') {
        if (l->line_len == 0u) {
            return false;
        }
        l->line[l->line_len] = '\0';
        l->line_len = 0;
        if (l->link_on) {
            link_note(l);
        }
        return true;
    }
    if (l->line_len < LTE_LINE_MAX - 1u) {
        l->line[l->line_len++] = (char)c;
    }
    return false;
}

static bool read_line(lte_t *l)
{
    int c;
    while ((c = l->io.getc(l->io.ctx)) >= 0) {
        if (feed(l, c)) {
            return true;
        }
    }
    return false;
}

/* 명령 하나: OK 면 0, ERROR 면 −2, 시간 넘으면 −1. want 로 시작하는 줄이 오면 그 뒤를 val 에 담음 */
int lte_cmd(lte_t *l, const char *cmd, const char *want, char *val, size_t val_len, uint32_t timeout_ms)
{
    if (val != NULL && val_len > 0u) {
        val[0] = '\0';
    }
    while (read_line(l)) {
        /* 앞서 쌓인 줄(시작 알림 RDY 등)은 버림 */
    }
    l->line_len = 0;
    if (l->io.write(l->io.ctx, cmd, strlen(cmd)) != 0 || l->io.write(l->io.ctx, "\r\n", 2) != 0) {
        return -2;
    }
    const uint32_t t0 = l->io.ms(l->io.ctx);
    for (;;) {
        if (!read_line(l)) {
            if ((uint32_t)(l->io.ms(l->io.ctx) - t0) >= timeout_ms) {
                return -1;
            }
            continue;
        }
        if (strcmp(l->line, cmd) == 0) {
            continue;                           /* 메아리 (ATE0 전) */
        }
        if (strcmp(l->line, "OK") == 0) {
            return 0;
        }
        if (strcmp(l->line, "ERROR") == 0 || strncmp(l->line, "+CME ERROR", 10) == 0) {
            return -2;
        }
        if (want != NULL && val != NULL && strncmp(l->line, want, strlen(want)) == 0) {
            const char *v = l->line + strlen(want);
            while (*v == ' ') {
                v++;
            }
            strncpy(val, v, val_len - 1u);
            val[val_len - 1u] = '\0';
        }
    }
}

/* 망 검색을 LTE 만으로 (12/3): 2G(GSM) 송신은 순간 전류가 커서(GSM850 최대 출력 1.88 A, 봉우리 최대 2.5 A — EG915U Hardware
 * Design V1.4) 셀 · 전선 저항이 크면 모듈 전원 강하 기준(400 mV)을 어길 수 있음. LTE 만이면 송신 최대 약 0.82 A.
 * EC200U&EG915U AT 명령 매뉴얼 V1.0 4.4.1: AT+QCFG="nwscanmode",<0 자동 · 1 GSM 만 · 3 LTE 만>,<effect 1 = 바로>,
 * 설정은 모듈이 스스로 저장 — 이미 3 이면 다시 쓰지 않음. */

/* "+QCFG: " 뒤 글 → scan_mode (못 읽으면 −1). 예: "\"nwscanmode\",3" */
int lte_scan_mode_of(const char *v)
{
    static const char key[] = "\"nwscanmode\",";
    const char *p = strstr(v, key);
    if (p == NULL) {
        return -1;
    }
    p += sizeof(key) - 1u;
    if (*p < '0' || *p > '9') {
        return -1;
    }
    int m = 0;
    while (*p >= '0' && *p <= '9' && m < 100) {
        m = m * 10 + (*p++ - '0');
    }
    return m;
}

/* 한 번 해 봄: 3 이면 true. 아니면 3 으로 쓰고 다시 읽어 봄 (12/3 검수 b-3: 실패해도 LTE_S_MODE 가 LTE_MODE_S 동안 다시 부름) */
static bool lte_only(lte_t *l, char *v, size_t n)
{
    if (lte_cmd(l, "AT+QCFG=\"nwscanmode\"", "+QCFG:", v, n, LTE_CMD_MS) == 0 && lte_scan_mode_of(v) == 3) {
        return true;
    }
    if (lte_cmd(l, "AT+QCFG=\"nwscanmode\",3,1", NULL, NULL, 0, LTE_CMD_MS) != 0) {
        return false;
    }
    l->res.mode_set = true;
    return lte_cmd(l, "AT+QCFG=\"nwscanmode\"", "+QCFG:", v, n, LTE_CMD_MS) == 0 && lte_scan_mode_of(v) == 3;
}

/* ---------- 단계 ---------- */

static void begin(lte_t *l, uint32_t now)
{
    memset(&l->res, 0, sizeof(l->res));
    l->res.csq = 99;
    l->res.code = LTE_R_OK;
    l->abort = l->reset_done = l->done = false;
    l->off_way = LTE_OFF_NONE;
    l->t_start = now;
    l->link_on = l->link_evt = false;
}

bool lte_is_on(const lte_t *l)
{
    return l->io.status != NULL && l->io.status(l->io.ctx);   /* lte_init 전이면 꺼진 것으로 */
}

bool lte_start(lte_t *l, uint32_t now)
{
    if (lte_busy(l)) {
        return false;
    }
    begin(l, now);
    l->tests++;
    if (lte_is_on(l)) {
        l->off_way = LTE_OFF_FAILED;            /* 이미 켜져 있음 — 누르면 꺼지므로 누르지 않음 */
        go(l, LTE_S_IO, now);
        return true;
    }
    l->io.pwrkey(l->io.ctx, true);
    go(l, LTE_S_PRESS, now);
    return true;
}

bool lte_link_cfg(lte_t *l, const char *host, const char *path)
{
    if (host == NULL || path == NULL || host[0] == '\0' || path[0] != '/' || strlen(host) >= LTE_LINK_HOST_MAX ||
        strlen(path) >= LTE_LINK_PATH_MAX || strchr(host, '"') != NULL) {
        return false;
    }
    strcpy(l->host, host);
    strcpy(l->path, path);
    return true;
}

bool lte_link_start(lte_t *l, uint32_t now)
{
    if (l->host[0] == '\0' || !lte_start(l, now)) {
        return false;
    }
    l->link_on = true;
    l->rx_pending = l->closed = l->pdp_lost = l->was_up = false;
    l->open_fails = l->http_bad_run = 0;
    inflight_reset(l);
    l->link_last_http = 0;
    l->link_posts = l->link_ok = l->link_http_err = l->link_reopens = l->link_dropped = 0;
    l->tx_len = 0;
    return true;
}

bool lte_link_up(const lte_t *l)
{
    return l->link_on && l->state == LTE_S_LINK;
}

void lte_set_line_cb(lte_t *l, void (*fn)(void *ctx, const char *line), void *ctx)
{
    l->on_line = fn;
    l->on_line_ctx = ctx;
}

bool lte_link_put(lte_t *l, const char *line, size_t n)
{
    if (!l->link_on || !lte_busy(l) || l->abort || n == 0u || n + 1u > LTE_LINK_BUF) {
        return false;
    }
    while (l->tx_len + n + 1u > LTE_LINK_BUF) {         /* 꽉 참 → 가장 오래된 줄을 버림 */
        const char *nl = memchr(l->tx, '\n', l->tx_len);
        const size_t cut = nl != NULL ? (size_t)(nl - l->tx) + 1u : l->tx_len;
        memmove(l->tx, l->tx + cut, l->tx_len - cut);
        l->tx_len -= cut;
        size_t d = cut < l->tx_sent ? cut : l->tx_sent;   /* 대답을 기다리던 줄을 버렸으면 그 셈도 줄임 */
        l->tx_sent -= d;
        for (int i = 0; i < 2 && d > 0u; i++) {
            const size_t e = d < l->post_len[i] ? d : l->post_len[i];
            l->post_len[i] -= e;
            d -= e;
        }
        l->link_dropped++;
    }
    memcpy(l->tx + l->tx_len, line, n);
    l->tx_len += n;
    l->tx[l->tx_len++] = '\n';
    return true;
}

size_t lte_link_room(const lte_t *l)
{
    return (l->link_on && lte_busy(l) && !l->abort) ? LTE_LINK_BUF - l->tx_len : 0u;
}

void lte_stop(lte_t *l)
{
    if (lte_busy(l)) {
        l->abort = true;
    }
}

static void fail(lte_t *l, lte_code_t c)
{
    if (l->res.code == LTE_R_OK) {
        l->res.code = c;
    }
}

static void key_off(lte_t *l, uint32_t now)
{
    l->io.io_on(l->io.ctx, false);              /* 1.8 V 핀을 아날로그로 — 꺼지는 모듈 쪽으로 전압을 안 냄 */
    l->io.pwrkey(l->io.ctx, true);
    go(l, LTE_S_KEY_OFF, now);
}

bool lte_off_start(lte_t *l, uint32_t now)
{
    if (lte_busy(l) || !lte_is_on(l)) {
        return false;
    }
    begin(l, now);
    l->res.code = LTE_R_LEFT_ON;
    l->off_way = LTE_OFF_FAILED;
    key_off(l, now);
    return true;
}

static void finish(lte_t *l, uint32_t now)
{
    l->io.io_on(l->io.ctx, false);
    l->res.off = l->io.status(l->io.ctx) ? LTE_OFF_FAILED : l->off_way;
    l->res.link_reopens = (uint8_t)(l->link_on ? (l->link_reopens > 255u ? 255u : l->link_reopens) : 0u);
    l->res.secs = (uint16_t)((now - l->t_start) > 65535u ? 65535u : (now - l->t_start));
    l->done = true;
    go(l, LTE_S_IDLE, now);
}

/* 망에 이미 말이 통하는 단계에서 멈추라면 AT 로 끔 */
static bool talking(lte_state_t s)
{
    return s == LTE_S_AT || s == LTE_S_MODE || s == LTE_S_SIM || s == LTE_S_REG || s == LTE_S_INFO ||
           s == LTE_S_APN || s == LTE_S_ACT_WAIT || s == LTE_S_PING_WAIT || s == LTE_S_DEACT_WAIT ||
           s == LTE_S_TLS_CFG || s == LTE_S_TLS_WAIT || s == LTE_S_LINK;
}

static bool linking(lte_state_t s)
{
    return s == LTE_S_TLS_CFG || s == LTE_S_TLS_WAIT || s == LTE_S_LINK;
}

/* 보고 연결이 살아 있는 중: 여는 중 · 열림, 또는 열렸던 뒤 데이터 연결을 다시 여는 중(APN · ACT_WAIT).
 * 실패로 끝나 닫는 중(DEACT_WAIT)은 아님 — 거기서 꺼지거나 멈춰도 link_end 가 남긴 결과(9 · 10)를 덮지 않게 (12/1 재검수 고칠 것 2) */
static bool link_live(const lte_t *l)
{
    return l->link_on && (linking(l->state) || (l->was_up && (l->state == LTE_S_APN || l->state == LTE_S_ACT_WAIT)));
}

/* 대답을 기다리지 않고 명령만 보냄 (오래 걸리는 명령 · 결과가 나중 URC 로 오는 명령) */
static void send_only(lte_t *l, const char *cmd)
{
    while (read_line(l)) {
        /* 앞서 쌓인 줄은 버림 */
    }
    l->line_len = 0;
    (void)l->io.write(l->io.ctx, cmd, strlen(cmd));
    (void)l->io.write(l->io.ctx, "\r\n", 2);
}

static bool is_err(const char *s) { return strcmp(s, "ERROR") == 0 || strncmp(s, "+CME ERROR", 10) == 0; }

/* 데이터 시험을 끝내고 연결이 열렸으면 닫음 */
static void data_end(lte_t *l, lte_data_t d, bool opened, uint32_t now)
{
    if (l->res.data == LTE_D_NONE || l->link_on) {
        l->res.data = d;
    }
    if (opened) {
        send_only(l, "AT+QIDEACT=1");
        go(l, LTE_S_DEACT_WAIT, now);
    } else {
        go(l, LTE_S_QPOWD, now);
    }
}

/* ---------- 보고 연결 ---------- */

/* 보고 연결을 끝냄: TLS · 데이터 연결을 닫고 끄는 쪽으로 */
static void link_end(lte_t *l, lte_data_t d, uint32_t now)
{
    (void)lte_cmd(l, "AT+QSSLCLOSE=0", NULL, NULL, 0, LTE_CMD_MS);
    data_end(l, d, true, now);
}

/* TLS 를 못 열었음 → 조금 쉬고 다시, 잇달아 못 열면 끔 */
static void link_retry(lte_t *l, uint32_t now)
{
    l->link_reopens++;
    if (++l->open_fails >= LTE_LINK_RETRY_MAX) {
        link_end(l, l->was_up ? LTE_D_LINK_LOST : LTE_D_TLS_FAIL, now);
        return;
    }
    (void)lte_cmd(l, "AT+QSSLCLOSE=0", NULL, NULL, 0, LTE_CMD_MS);
    go(l, LTE_S_TLS_CFG, now);
}

/* 모듈에 쌓인 서버 대답을 읽어 냄 — HTTP 상태 줄은 link_note 가 셈. 안 읽으면 모듈 버퍼가 차서 연결이 막힘 */
static void link_recv(lte_t *l)
{
    char v[16];
    l->rx_pending = false;
    const int r = lte_cmd(l, "AT+QSSLRECV=0,1500", "+QSSLRECV:", v, sizeof(v), LTE_CMD_MS);
    if (r == -2) {
        l->closed = true;                       /* 소켓이 없음 */
    } else if (r == 0 && (unsigned)atoi(v) >= LTE_RECV_CHUNK) {
        l->rx_pending = true;                   /* 더 남았을 수 있음 */
    }
}

/* 쌓인 줄을 POST 하나로 보냄. 0 = 모듈이 받음(SEND OK) */
static int link_send(lte_t *l)
{
    char h[LTE_LINK_HOST_MAX + LTE_LINK_PATH_MAX + 80u];
    const size_t body = l->tx_len - l->tx_sent;      /* 아직 안 보낸 줄만 (앞쪽은 대답을 기다리는 중) */
    const int hn = snprintf(h, sizeof(h), "POST %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: gm\r\nContent-Length: %u\r\n\r\n",
                            l->path, l->host, (unsigned)body);
    if (hn <= 0 || (size_t)hn >= sizeof(h)) {
        return -1;
    }
    char cmd[32];
    snprintf(cmd, sizeof(cmd), "AT+QSSLSEND=0,%u", (unsigned)((size_t)hn + body));
    send_only(l, cmd);
    uint32_t t0 = l->io.ms(l->io.ctx);
    for (;;) {                                  /* '>' 를 기다림 (줄바꿈 없이 옴) */
        const int c = l->io.getc(l->io.ctx);
        if (c < 0) {
            if ((uint32_t)(l->io.ms(l->io.ctx) - t0) >= LTE_CMD_MS) {
                return -1;
            }
            continue;
        }
        if (c == '>' && l->line_len == 0u) {
            break;
        }
        if (feed(l, c) && is_err(l->line)) {
            return -1;
        }
    }
    /* 기다리는 동안 앞 POST 의 대답이 와서 칸이 앞으로 당겨졌을 수 있어 지금 자리에서 씀 (길이는 그대로) */
    if (l->io.write(l->io.ctx, h, (size_t)hn) != 0 || l->io.write(l->io.ctx, l->tx + l->tx_sent, body) != 0) {
        return -1;
    }
    t0 = l->io.ms(l->io.ctx);
    for (;;) {
        if (!read_line(l)) {
            if ((uint32_t)(l->io.ms(l->io.ctx) - t0) >= LTE_CMD_MS) {
                return -1;
            }
            continue;
        }
        if (strstr(l->line, "SEND OK") != NULL) {
            break;
        }
        if (strstr(l->line, "SEND FAIL") != NULL || is_err(l->line)) {
            return -1;
        }
    }
    if (l->awaiting == 0u) {
        l->t_sent = l->t_now;
    }
    l->post_len[l->awaiting++] = body;     /* 대답이 올 때까지 칸에 남겨 둠 */
    l->tx_sent += body;
    l->link_posts++;
    return 0;
}

/* 데이터 연결이 열렸음: IP 를 읽고 다음 단계로 (보고 연결이면 TLS, 아니면 ping) */
static void act_done(lte_t *l, const char *qiact, uint32_t now)
{
    const char *q1 = strchr(qiact, '"');   /* 1,1,1,"10.1.2.3" */
    const char *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
    if (q1 != NULL && q2 != NULL && (size_t)(q2 - q1 - 1) < sizeof(l->res.ip)) {
        memcpy(l->res.ip, q1 + 1, (size_t)(q2 - q1 - 1));
        l->res.ip[q2 - q1 - 1] = '\0';
    }
    if (l->link_on) {
        go(l, LTE_S_TLS_CFG, now);              /* 보고 연결: ping 대신 TLS 를 엶 */
        return;
    }
    l->res.ping_sent = 0;
    send_only(l, "AT+QPING=1,\"" LTE_PING_HOST "\",4,4");
    go(l, LTE_S_PING_WAIT, now);
}

bool lte_step(lte_t *l, uint32_t now)
{
    l->t_now = now;
    if (talking(l->state) && !l->io.status(l->io.ctx)) {
        /* 말이 통하던 모듈이 스스로 꺼짐 (셀 처짐 · 내부 리셋 등) — 끌 것 없이 결과만 남김 */
        fail(l, LTE_R_DROPPED);
        if (link_live(l)) {
            /* 보고 연결 중이었으면 데이터 칸도 바로잡음 — '열림'(7) 그대로면 꺼졌는데 켜진 것처럼 보임 (11/30 검수 고칠 것 3)
             * 데이터 연결이 끊겨 APN · ACT_WAIT 로 돌아간 사이에 꺼져도 마찬가지 (12/1 검수 고칠 것 3) */
            l->res.data = l->was_up ? LTE_D_LINK_LOST : LTE_D_TLS_FAIL;
        }
        l->off_way = LTE_OFF_NONE;
        finish(l, now);
        return false;
    }
    if (l->abort && talking(l->state)) {
        if (link_live(l)) {
            l->res.data = LTE_D_LINK_STOP;      /* 열려 있던 보고 연결을 시켜서 닫음 — 실패가 아님 (데이터 연결을 다시 여는 중이어도) */
        } else {
            fail(l, LTE_R_ABORTED);
            if (l->state == LTE_S_APN || l->state == LTE_S_ACT_WAIT || l->state == LTE_S_PING_WAIT) {
                l->res.data = LTE_D_ABORTED;
            }
        }
        go(l, LTE_S_QPOWD, now);                /* AT+QPOWD 는 열린 데이터 연결도 같이 닫음 */
    }
    char v[48];
    switch (l->state) {
    case LTE_S_IDLE:
        return false;

    case LTE_S_PRESS:
        if (since(l, now) >= LTE_KEY_ON_S) {
            l->io.pwrkey(l->io.ctx, false);
            go(l, LTE_S_WAIT_STATUS, now);
        }
        break;

    case LTE_S_WAIT_STATUS:
        if (l->io.status(l->io.ctx)) {
            l->off_way = LTE_OFF_FAILED;        /* 켜졌음 — 끌 때까지는 '못 끔' */
            if (l->abort) {
                fail(l, LTE_R_ABORTED);
                key_off(l, now);
            } else {
                go(l, LTE_S_IO, now);
            }
        } else if (since(l, now) >= LTE_STATUS_ON_S) {
            fail(l, l->abort ? LTE_R_ABORTED : LTE_R_NO_POWER);
            finish(l, now);
        }
        break;

    case LTE_S_IO:
        if (l->abort) {
            fail(l, LTE_R_ABORTED);
            key_off(l, now);
        } else if (l->io.io_on(l->io.ctx, true)) {
            go(l, LTE_S_AT, now);
        } else if (since(l, now) >= LTE_IO_S) {
            fail(l, LTE_R_NO_IO);
            key_off(l, now);
        }
        break;

    case LTE_S_AT:
        if (lte_cmd(l, "AT", NULL, NULL, 0, 500u) == 0) {
            (void)lte_cmd(l, "ATE0", NULL, NULL, 0, LTE_CMD_MS);
            (void)lte_cmd(l, "AT+CMEE=1", NULL, NULL, 0, LTE_CMD_MS);
            go(l, LTE_S_MODE, now);
            l->mode_tries = 0u;
        } else if (since(l, now) >= LTE_AT_S) {
            fail(l, LTE_R_NO_AT);
            key_off(l, now);
        }
        break;

    case LTE_S_MODE:
        /* 켠 직후라 대답이 늦거나 ERROR 일 수 있음 → 걸음마다(1 s) 다시, LTE_MODE_S 까지 (12/3 검수 b-3) */
        l->mode_tries++;
        if (l->abort) {
            fail(l, LTE_R_ABORTED);
            go(l, LTE_S_QPOWD, now);
        } else if (lte_only(l, v, sizeof(v))) {
            l->res.mode_ok = true;
            go(l, LTE_S_SIM, now);
        } else if (since(l, now) >= LTE_MODE_S) {
            fail(l, LTE_R_NO_LTE_ONLY);         /* 2G 를 못 막았으면 더 진행하지 않고 끔 (모듈은 그 전에 스스로 망을 찾기 시작했을 수 있음) */
            go(l, LTE_S_QPOWD, now);
        }
        break;

    case LTE_S_SIM:
        if (lte_cmd(l, "AT+CPIN?", "+CPIN:", v, sizeof(v), LTE_CMD_MS) == 0 && strstr(v, "READY") != NULL) {
            (void)lte_cmd(l, "AT+CEREG=3", NULL, NULL, 0, LTE_CMD_MS);   /* +CEREG? 에 거절 사유까지 */
            /* 1번 연결 설정: +QICSGP: <형식>,"<APN>","<이름>","<암호>",<인증> — APN 이 있으면 비우고 다시 붙게 함 (lte.h 11/30) */
            if (lte_cmd(l, "AT+QICSGP=1", "+QICSGP:", v, sizeof(v), LTE_CMD_MS) == 0) {
                const char *q1 = strchr(v, '"');
                if (q1 != NULL && q1[1] != '"' && q1[1] != '\0' &&
                    lte_cmd(l, "AT+QICSGP=1,3,\"\",\"\",\"\",0", NULL, NULL, 0, LTE_CMD_MS) == 0) {
                    l->res.apn_reset = true;
                    (void)lte_cmd(l, "AT+CFUN=4", NULL, NULL, 0, LTE_CFUN_MS);   /* 비행 모드 → 다시 켜서 새 설정으로 붙기 */
                    (void)lte_cmd(l, "AT+CFUN=1", NULL, NULL, 0, LTE_CFUN_MS);
                }
            }
            go(l, LTE_S_REG, now);
        } else if (since(l, now) >= LTE_SIM_S) {
            fail(l, LTE_R_NO_SIM);
            go(l, LTE_S_QPOWD, now);
        }
        break;

    case LTE_S_REG:
        if (lte_cmd(l, "AT+CEREG?", "+CEREG:", v, sizeof(v), LTE_CMD_MS) == 0) {
            const char *comma = strchr(v, ',');   /* "+CEREG: n,stat[,tac,ci,AcT[,cause_type,reject_cause]]" */
            if (comma != NULL) {
                l->res.reg = (uint8_t)atoi(comma + 1);
            }
            const char *f = v;
            for (int k = 0; k < 6 && f != NULL; k++) {
                f = strchr(f, ',');
                if (f != NULL) {
                    f++;
                }
            }
            if (f != NULL && atoi(f) > 0) {
                l->res.rej = (uint16_t)atoi(f);   /* 마지막 거절 사유를 남김 (등록되면 그대로 두어 지난 거절을 봄) */
            }
        }
        /* 2G(+CREG) 등록은 받지 않음 — LTE 만 씀 (12/3, lte_only) */
        if (l->res.reg == 1u || l->res.reg == 5u) {
            go(l, LTE_S_INFO, now);
        } else if (since(l, now) >= LTE_REG_S) {
            fail(l, LTE_R_NO_NET);
            go(l, LTE_S_INFO, now);             /* 그래도 신호 세기는 읽어 둠 */
        }
        break;

    case LTE_S_INFO:
        if (lte_cmd(l, "AT+CSQ", "+CSQ:", v, sizeof(v), LTE_CMD_MS) == 0) {
            l->res.csq = (uint8_t)atoi(v);      /* "rssi,ber" */
        }
        if (lte_cmd(l, "AT+COPS?", "+COPS:", v, sizeof(v), LTE_CMD_MS) == 0) {
            const char *q1 = strchr(v, '"');    /* 0,0,"이름",7 */
            const char *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
            if (q1 != NULL && q2 != NULL) {
                size_t n = (size_t)(q2 - q1 - 1);
                if (n >= sizeof(l->res.oper)) {
                    n = sizeof(l->res.oper) - 1u;
                }
                memcpy(l->res.oper, q1 + 1, n);
                l->res.oper[n] = '\0';
            }
        }
        go(l, ((l->data_on || l->link_on) && (l->res.reg == 1u || l->res.reg == 5u)) ? LTE_S_APN : LTE_S_QPOWD, now);
        break;

    case LTE_S_APN:
        /* 이미 열려 있으면(MCU 만 다시 켜져 모듈은 켜진 채) 그대로 씀 — 열린 연결에 AT+QIACT=1 을 보내면 ERROR (11/30 17:37 실물) */
        l->act_reused = false;
        if (lte_cmd(l, "AT+QIACT?", "+QIACT:", v, sizeof(v), LTE_CMD_MS) == 0 && strncmp(v, "1,1,", 4) == 0) {
            l->act_reused = true;
            act_done(l, v, now);
            break;
        }
        /* 1번 설정을 그대로 엶 — 망 붙기 때 생긴 기본 연결을 씀 (APN 을 다시 쓰지 않음, lte.h 11/30) */
        send_only(l, "AT+QIACT=1");
        go(l, LTE_S_ACT_WAIT, now);
        break;

    case LTE_S_ACT_WAIT:
        while (l->state == LTE_S_ACT_WAIT && read_line(l)) {
            if (strcmp(l->line, "OK") == 0) {
                if (lte_cmd(l, "AT+QIACT?", "+QIACT:", v, sizeof(v), LTE_CMD_MS) != 0) {
                    v[0] = '\0';
                }
                act_done(l, v, now);
            } else if (is_err(l->line)) {
                data_end(l, LTE_D_ACT_FAIL, false, now);
            }
        }
        if (l->state == LTE_S_ACT_WAIT && since(l, now) >= LTE_ACT_S) {
            data_end(l, LTE_D_ACT_FAIL, false, now);
        }
        break;

    case LTE_S_PING_WAIT:
        /* OK 뒤에 URC: 한 번마다 +QPING: 0,"8.8.8.8",32,45,255 · 마지막에 +QPING: 0,4,4,0,40,55,45 (보냄 · 받음 · 잃음 · 최소 · 최대 · 평균) */
        while (l->state == LTE_S_PING_WAIT && read_line(l)) {
            if (is_err(l->line)) {
                data_end(l, LTE_D_PING_ERR, true, now);
            } else if (strncmp(l->line, "+QPING:", 7) == 0) {
                if (strchr(l->line, '"') != NULL) {
                    l->res.ping_sent++;             /* 한 번 결과 (값은 마지막 요약에서) */
                    continue;
                }
                unsigned fin = 0, sent = 0, rcvd = 0, lost = 0, mn = 0, mx = 0, avg = 0;
                const int n = sscanf(l->line + 7, " %u,%u,%u,%u,%u,%u,%u", &fin, &sent, &rcvd, &lost, &mn, &mx, &avg);
                if (n >= 3) {
                    l->res.ping_sent = (uint8_t)(sent > 255u ? 255u : sent);
                    l->res.ping_rcvd = (uint8_t)(rcvd > 255u ? 255u : rcvd);
                    l->res.ping_ms = (uint16_t)(n >= 7 ? (avg > 65535u ? 65535u : avg) : 0u);
                    data_end(l, (fin == 0u && rcvd > 0u) ? LTE_D_OK : LTE_D_NO_REPLY, true, now);
                } else {
                    data_end(l, LTE_D_NO_REPLY, true, now);   /* 요약 없이 오류 번호만 (예: +QPING: 565) */
                }
            }
        }
        if (l->state == LTE_S_PING_WAIT && since(l, now) >= LTE_PING_S) {
            data_end(l, LTE_D_NO_REPLY, true, now);
        }
        break;

    case LTE_S_DEACT_WAIT:
        while (l->state == LTE_S_DEACT_WAIT && read_line(l)) {
            if (strcmp(l->line, "OK") == 0 || is_err(l->line)) {
                go(l, LTE_S_QPOWD, now);
            }
        }
        if (l->state == LTE_S_DEACT_WAIT && since(l, now) >= LTE_DEACT_S) {
            go(l, LTE_S_QPOWD, now);            /* 못 닫아도 AT+QPOWD 가 닫음 */
        }
        break;

    case LTE_S_TLS_CFG: {
        if (since(l, now) < (uint32_t)l->open_fails * LTE_TLS_BACKOFF_S) {
            break;                              /* 못 열 때마다 조금씩 더 쉼 */
        }
        (void)lte_cmd(l, "AT+QSSLCFG=\"sslversion\",1,4", NULL, NULL, 0, LTE_CMD_MS);
        (void)lte_cmd(l, "AT+QSSLCFG=\"ciphersuite\",1,0XFFFF", NULL, NULL, 0, LTE_CMD_MS);
        /* 서버 인증서를 확인하지 않음 [시험용 — 실제 서버를 정하면 인증서를 넣고 1 로] */
        (void)lte_cmd(l, "AT+QSSLCFG=\"seclevel\",1,0", NULL, NULL, 0, LTE_CMD_MS);
        /* 호스트 이름을 실어 보냄(SNI) — 터널 · 가상 호스트는 이게 있어야 맞는 서버로 감 */
        (void)lte_cmd(l, "AT+QSSLCFG=\"sni\",1,1", NULL, NULL, 0, LTE_CMD_MS);
        if (l->act_reused) {
            l->act_reused = false;                /* 지난번 TLS 소켓이 남아 있으면 열기가 ERROR — 한 번 닫고 엶 */
            (void)lte_cmd(l, "AT+QSSLCLOSE=0", NULL, NULL, 0, LTE_CMD_MS);
        }
        char cmd[LTE_LINK_HOST_MAX + 40u];
        snprintf(cmd, sizeof(cmd), "AT+QSSLOPEN=1,1,0,\"%s\",443,0", l->host);
        l->rx_pending = l->closed = false;
        inflight_reset(l);
        send_only(l, cmd);
        go(l, LTE_S_TLS_WAIT, now);
        break;
    }

    case LTE_S_TLS_WAIT:
        /* OK 뒤에 URC: +QSSLOPEN: 0,<err> (0 = 열림) */
        while (l->state == LTE_S_TLS_WAIT && read_line(l)) {
            if (strncmp(l->line, "+QSSLOPEN:", 10) == 0) {
                const char *comma = strchr(l->line, ',');
                const unsigned err = comma != NULL ? (unsigned)atoi(comma + 1) : 1u;
                if (err == 0u) {
                    /* 여기서 open_fails 를 안 지움: TLS 는 열리는데 서버가 대답을 안 하면(멈춘 수신기 · 터널 앞단만 삶)
                     * 쉼 · 한도 없이 끝없이 다시 열던 것 (12/3 검수 5번) — 200 대답(link_status)에서 지움 */
                    l->was_up = true;
                    l->res.data = LTE_D_LINK_UP;
                    l->res.link_err = 0;
                    l->res.link_reopens = (uint8_t)(l->link_reopens > 255u ? 255u : l->link_reopens);
                    l->res.secs = (uint16_t)((now - l->t_start) > 65535u ? 65535u : (now - l->t_start));
                    l->link_evt = true;
                    go(l, LTE_S_LINK, now);
                } else {
                    l->res.link_err = (uint16_t)(err > 65535u ? 65535u : err);
                    link_retry(l, now);
                }
            } else if (is_err(l->line)) {
                l->res.link_err = 1u;
                link_retry(l, now);
            }
        }
        if (l->state == LTE_S_TLS_WAIT && since(l, now) >= LTE_TLS_S) {
            l->res.link_err = 2u;
            link_retry(l, now);
        }
        break;

    case LTE_S_LINK:
        while (read_line(l)) {
            /* 알림 · 대답은 link_note 가 표시해 둠 */
        }
        if (l->pdp_lost) {
            l->pdp_lost = l->closed = false;    /* 데이터 연결이 끊김 → 연결부터 다시 */
            l->link_reopens++;
            inflight_reset(l);
            go(l, LTE_S_APN, now);
            break;
        }
        for (int i = 0; i < 3 && l->rx_pending; i++) {   /* 끊김 알림이 같이 왔어도 이미 받아 둔 대답은 먼저 읽음 */
            link_recv(l);
        }
        if (!l->closed && l->http_bad_run >= LTE_LINK_HTTP_BAD_MAX) {
            l->res.link_err = l->link_last_http;
            link_end(l, LTE_D_HTTP_FAIL, now);
            break;
        }
        if (!l->closed && l->tx_len > l->tx_sent && l->awaiting < 2u) {
            if (link_send(l) != 0) {
                l->closed = true;               /* 보낼 줄은 그대로 — 다시 연 뒤 보냄 (두 번 가면 서버가 걸러 냄) */
            }
        }
        if (!l->closed && l->awaiting > 0u && now - l->t_sent >= LTE_LINK_REPLY_S) {
            l->closed = true;                   /* 대답이 없음 — 죽은 연결로 봄 */
        }
        if (l->closed) {
            l->closed = false;
            /* 보낼 줄 · 대답 기다리는 줄이 남은 채 끊김 = 실패로 셈 → 쉬었다 다시, 잇달아 LTE_LINK_RETRY_MAX 번이면 끔.
             * 다 답한 뒤 서버가 닫은 것은 안 셈 (12/3 검수 5번) */
            const bool unfinished = l->awaiting > 0u || l->tx_len > l->tx_sent;
            inflight_reset(l);                  /* 대답 못 받은 줄도 다시 연 뒤 다시 보냄 (두 번 가면 수신기가 걸러 냄) */
            if (unfinished) {
                l->res.link_err = 2u;
                link_retry(l, now);             /* 한도면 '연결 끊김'(9)으로 끔 */
                break;
            }
            l->link_reopens++;
            (void)lte_cmd(l, "AT+QSSLCLOSE=0", NULL, NULL, 0, LTE_CMD_MS);
            go(l, LTE_S_TLS_CFG, now);
        }
        break;

    case LTE_S_QPOWD:
        (void)lte_cmd(l, "AT+QPOWD=1", NULL, NULL, 0, LTE_CMD_MS);
        l->io.io_on(l->io.ctx, false);
        l->off_way = LTE_OFF_QPOWD;
        go(l, LTE_S_WAIT_OFF, now);
        break;

    case LTE_S_WAIT_OFF:
        if (!l->io.status(l->io.ctx)) {
            finish(l, now);
        } else if (since(l, now) >= LTE_OFF_S) {
            if (l->off_way == LTE_OFF_QPOWD) {
                key_off(l, now);
            } else if (!l->reset_done) {
                l->io.rst(l->io.ctx, true);     /* 100 ms 이상 — 다음 단계(1 s 뒤)에 놓음 */
                go(l, LTE_S_RESET, now);
            } else {
                finish(l, now);                 /* 못 끔 — 결과에 남김 */
            }
        }
        break;

    case LTE_S_KEY_OFF:
        if (!l->io.status(l->io.ctx)) {
            /* 누르는 동안 이미 꺼짐(앞선 AT+QPOWD 가 늦게 먹음 등) → 바로 놓음.
             * 꺼진 모듈에 2 s 넘게 눌려 있으면 다시 켜지기 때문 */
            l->io.pwrkey(l->io.ctx, false);
            if (l->off_way == LTE_OFF_FAILED) {
                l->off_way = LTE_OFF_KEY;
            }
            finish(l, now);
        } else if (since(l, now) >= LTE_KEY_OFF_S) {
            l->io.pwrkey(l->io.ctx, false);
            if (l->off_way != LTE_OFF_RESET) {
                l->off_way = LTE_OFF_KEY;
            }
            go(l, LTE_S_WAIT_OFF, now);
        }
        break;

    case LTE_S_RESET:
        if (since(l, now) >= 1u) {
            l->io.rst(l->io.ctx, false);
            l->reset_done = true;
            l->off_way = LTE_OFF_RESET;
            /* 리셋하면 모듈이 다시 켜짐 → 켜질 시간을 두고 PWRKEY 로 한 번 더 끔 */
            if (since(l, now) >= 1u + LTE_STATUS_ON_S || l->io.status(l->io.ctx)) {
                key_off(l, now);
            }
        }
        break;
    }
    return lte_busy(l);
}

size_t lte_result_encode(const lte_result_t *r, uint8_t out[LTE_RESULT_LEN])
{
    out[0] = 2u;
    out[1] = (uint8_t)r->code;
    out[2] = (uint8_t)r->off;
    out[3] = r->reg;
    out[4] = r->csq;
    out[5] = (uint8_t)(r->secs >> 8);
    out[6] = (uint8_t)r->secs;
    out[7] = (uint8_t)r->data;
    if (r->data == LTE_D_NONE) {                /* 데이터 안 함: 망 거절 사유 2 · 표시(비트 0 APN 비움 · 비트 1 LTE 만으로 바꿈) */
        out[8] = (uint8_t)(r->rej >> 8);
        out[9] = (uint8_t)r->rej;
        out[10] = (uint8_t)((r->apn_reset ? 1u : 0u) | (r->mode_set ? 2u : 0u));   /* 비트 1 = 망 검색을 LTE 만으로 바꿔 씀 (12/3) */
        return LTE_RESULT_LEN;
    }
    if (r->data >= LTE_D_LINK_UP) {             /* 보고 연결: 오류 번호 2 · 다시 연 횟수 */
        out[8] = (uint8_t)(r->link_err >> 8);
        out[9] = (uint8_t)r->link_err;
        out[10] = r->link_reopens;
        return LTE_RESULT_LEN;
    }
    out[8] = r->ping_sent;
    out[9] = r->ping_rcvd;
    out[10] = (uint8_t)((r->ping_ms + 5u) / 10u > 255u ? 255u : (r->ping_ms + 5u) / 10u);   /* 10 ms 단위 */
    return LTE_RESULT_LEN;
}

const char *lte_data_name(lte_data_t d)
{
    switch (d) {
    case LTE_D_NONE:     return "안 함";
    case LTE_D_OK:       return "ping 받음";
    case LTE_D_APN_FAIL: return "APN 거절";
    case LTE_D_ACT_FAIL: return "데이터 연결 못 엶";
    case LTE_D_NO_REPLY: return "ping 대답 없음";
    case LTE_D_PING_ERR: return "ping 명령 안 됨";
    case LTE_D_ABORTED:  return "중간에 멈춤";
    case LTE_D_LINK_UP:  return "보고 연결 열림";
    case LTE_D_TLS_FAIL: return "TLS 못 엶";
    case LTE_D_LINK_LOST: return "연결 끊김";
    case LTE_D_HTTP_FAIL: return "서버가 거절";
    case LTE_D_LINK_STOP: return "보고 연결 닫음";
    default:             return "모름";
    }
}

const char *lte_code_name(lte_code_t c)
{
    switch (c) {
    case LTE_R_OK:       return "망 등록됨";
    case LTE_R_NO_POWER: return "안 켜짐";
    case LTE_R_NO_IO:    return "1.8 V 안 올라옴";
    case LTE_R_NO_AT:    return "AT 대답 없음";
    case LTE_R_NO_SIM:   return "유심 없음";
    case LTE_R_NO_NET:   return "망 등록 안 됨";
    case LTE_R_ABORTED:  return "중간에 멈춤";
    case LTE_R_LEFT_ON:  return "켜져 있어서 끔";
    case LTE_R_LOW_BATT: return "셀 낮아 안 함";
    case LTE_R_DROPPED:  return "도중에 꺼짐";
    case LTE_R_NO_LTE_ONLY: return "LTE 만 설정 못 함";
    default:             return "모름";
    }
}
