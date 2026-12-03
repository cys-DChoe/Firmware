#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fake_lte.h"

void fake_lte_new(fake_lte_t *f, uint32_t *now)
{
    memset(f, 0, sizeof(*f));
    f->now = now;
    f->sim = true;
    f->reg_after = 20;
    f->reg_stat = 1;
    f->qpowd_delay = 3;
    f->scan_pending = 0xFF;
    f->act_delay = 3;
    f->tls_delay = 2;
    f->http_status = 200;
    f->resp_delay = 1;
}

static uint32_t T(fake_lte_t *f) { return *f->now; }

static void say(fake_lte_t *f, const char *s);
static void tick(fake_lte_t *f)
{
    /* 데이터 연결 · ping 결과는 시간이 지나 URC 로 옴 */
    if (f->on && f->act_ok_at != 0u && T(f) >= f->act_ok_at) {
        f->act_ok_at = 0;
        f->act_open = !f->act_fail;
        say(f, f->act_fail ? "\r\n+CME ERROR: 567\r\n" : "\r\nOK\r\n");
    }
    if (f->on && f->ping_due && T(f) >= f->ping_at) {
        f->ping_due = false;
        if (f->ping_lost) {
            say(f, "\r\n+QPING: 569\r\n");
        } else {
            for (int i = 0; i < 4; i++) {
                say(f, "\r\n+QPING: 0,\"8.8.8.8\",32,45,115\r\n");
            }
            say(f, "\r\n+QPING: 0,4,4,0,40,52,45\r\n");
        }
    }
    if (f->on && f->tls_urc_at != 0u && T(f) >= f->tls_urc_at) {
        f->tls_urc_at = 0;
        unsigned err = f->tls_err;
        if (f->tls_fail_first > 0) {
            f->tls_fail_first--;
            err = 579;
        }
        if (!f->tls_no_urc) {
            char b[40];
            snprintf(b, sizeof(b), "\r\n+QSSLOPEN: 0,%u\r\n", err);
            say(f, b);
            f->tls_open = err == 0u;
        }
    }
    if (f->on && f->tls_open && f->resp_due > 0 && !f->no_reply && T(f) >= f->resp_at) {
        /* 서버 대답 (터널 앞단이 붙이는 머리글 흉내 — 128자를 넘는 줄도 있음) */
        const int sock0 = f->sock_len;
        while (f->resp_due > 0) {
            f->resp_due--;
            /* 본문: 시험이 정한 것(body_cb)이 있으면 그것, 없으면 기본 */
            const char *body = "{\"ok\": true, \"n\": 1}";
            int blen = 20;
            char own[4096];
            if (f->body_n > 0) {
                if (f->body_len[0] > 0) {
                    blen = f->body_len[0];
                    memcpy(own, f->bodies, (size_t)blen);
                    body = own;
                }
                memmove(f->bodies, f->bodies + f->body_len[0], (size_t)(f->bodies_len - f->body_len[0]));
                f->bodies_len -= f->body_len[0];
                memmove(f->body_len, f->body_len + 1, sizeof(f->body_len) - sizeof(f->body_len[0]));
                f->body_n--;
            }
            char len_hdr[48];
            if (f->chunked) {
                snprintf(len_hdr, sizeof(len_hdr), "Transfer-Encoding: chunked\r\n");
            } else {
                snprintf(len_hdr, sizeof(len_hdr), "Content-Length: %d\r\n", blen);
            }
            char one[6144];
            int n = snprintf(one, sizeof(one),
                "HTTP/1.1 %u %s\r\nDate: Mon, 30 Nov 2026 07:42:00 GMT\r\nContent-Type: application/json; charset=utf-8\r\n"
                "%sConnection: keep-alive\r\n%s"
                "Report-To: {\"endpoints\":[{\"url\":\"https:\\/\\/a.nel.cloudflare.com\\/report\\/v4?s=AbCdEfGhIjKlMnOpQrStUvWxYz0123456789AbCdEfGhIjKlMnOpQrStUvWxYz0123456789AbCdEfGhIjKlMnOpQrStUvWxYz\"}],\"group\":\"cf-nel\",\"max_age\":604800}\r\n"
                "NEL: {\"success_fraction\":0,\"report_to\":\"cf-nel\",\"max_age\":604800}\r\nServer: cloudflare\r\n"
                "CF-RAY: a62836852e0bdd08-ICN\r\nalt-svc: h3=\":443\"; ma=86400\r\n\r\n",
                f->http_status, f->http_status == 200u ? "OK" : "Not Found", len_hdr, f->hdr_extra != NULL ? f->hdr_extra : "");
            if (f->chunked) {
                n += snprintf(one + n, sizeof(one) - (size_t)n, "%X\r\n", (unsigned)blen);
            }
            if (f->split_body_at > 0 && f->split_at == 0 && f->split_body_at < blen) {
                f->split_at = f->sock_len - sock0 + n + f->split_body_at;
                f->split_body_at = 0;
            }
            memcpy(one + n, body, (size_t)blen);
            n += blen;
            if (f->chunked) {
                memcpy(one + n, "\r\n0\r\n\r\n", 7);
                n += 7;
            }
            if (f->sock_len + n <= (int)sizeof(f->sock)) {
                memcpy(f->sock + f->sock_len, one, (size_t)n);
                f->sock_len += n;
            }
        }
        if (f->split_at > 0 && f->late_len == 0 && f->sock_len - sock0 > f->split_at) {
            /* 대답이 두 조각으로 옴: 뒤쪽은 앞쪽을 다 읽어 간 뒤에 도착 */
            f->late_len = f->sock_len - sock0 - f->split_at;
            memcpy(f->late, f->sock + sock0 + f->split_at, (size_t)f->late_len);
            f->sock_len = sock0 + f->split_at;
            f->split_at = 0;
        }
        if (sock0 == 0 && f->sock_len > 0) {
            say(f, "\r\n+QSSLURC: \"recv\",0\r\n");
        }
        if (f->close_after_posts > 0 && f->posts >= f->close_after_posts) {
            f->close_after_posts = 0;
            f->tls_open = false;
            say(f, "\r\n+QSSLURC: \"closed\",0\r\n");
        }
    }
    if (f->on && f->tls_open && f->late_len > 0 && f->sock_len == 0) {
        /* 나눠 온 대답의 뒤쪽 조각이 도착 → 알림이 한 번 더 */
        memcpy(f->sock, f->late, (size_t)f->late_len);
        f->sock_len = f->late_len;
        f->late_len = 0;
        say(f, "\r\n+QSSLURC: \"recv\",0\r\n");
    }
    if (f->on && f->off_at != 0u && T(f) >= f->off_at) {
        f->on = false;
        f->io = false;
        f->tls_open = false;
        f->sock_len = 0;
        f->resp_due = 0;
        f->late_len = f->body_n = f->bodies_len = 0;
        if (f->key_down) {
            f->key_t = f->off_at;       /* 꺼진 뒤에도 눌려 있으면 그때부터 '켜기 누름'으로 셈 (2 s 넘으면 다시 켜짐) */
        }
        f->off_at = 0;
    }
}

static void say(fake_lte_t *f, const char *s)
{
    for (const char *p = s; *p; p++) {
        const int next = (f->rx_head + 1) % (int)sizeof(f->rx);
        if (next != f->rx_tail) {
            f->rx[f->rx_head] = *p;
            f->rx_head = next;
        }
    }
}

static bool uart_up(fake_lte_t *f) { return f->on && f->io && T(f) >= f->boot_t + 3u; }

static void handle(fake_lte_t *f, const char *c)
{
    f->cmds++;
    char b[96];
    if (strcmp(c, "AT") == 0 || strcmp(c, "ATE0") == 0 || strcmp(c, "AT+CMEE=1") == 0) {
        say(f, "\r\nOK\r\n");
    } else if (strcmp(c, "AT+CPIN?") == 0) {
        say(f, f->sim ? "\r\n+CPIN: READY\r\n\r\nOK\r\n" : "\r\n+CME ERROR: 10\r\n");
    } else if (strcmp(c, "AT+CEREG=3") == 0) {
        f->cereg3 = true;
        say(f, "\r\nOK\r\n");
    } else if (strcmp(c, "AT+CEREG?") == 0) {
        f->cereg_cmds++;
        const uint32_t t0 = f->cfun_t > f->boot_t ? f->cfun_t : f->boot_t;
        const bool blocked = f->apn_blocks && strcmp(f->apn, "data.mono") == 0;
        const unsigned st = (!blocked && f->scan_mode != 1u && T(f) - t0 >= f->reg_after) ? f->reg_stat : 2u;   /* GSM 만이면 LTE 등록 안 됨 */
        if (f->cereg3 && st != 1u && st != 5u && f->reject_cause != 0u) {
            snprintf(b, sizeof(b), "\r\n+CEREG: 3,%u,\"2E1C\",\"0B3A9F01\",7,0,%u\r\n\r\nOK\r\n", st, (unsigned)f->reject_cause);
        } else if (f->cereg3) {
            snprintf(b, sizeof(b), "\r\n+CEREG: 3,%u,\"2E1C\",\"0B3A9F01\",7\r\n\r\nOK\r\n", st);
        } else {
            snprintf(b, sizeof(b), "\r\n+CEREG: 0,%u\r\n\r\nOK\r\n", st);
        }
        say(f, b);
    } else if (strcmp(c, "AT+QICSGP=1") == 0) {
        snprintf(b, sizeof(b), "\r\n+QICSGP: 1,\"%s\",\"\",\"\",0\r\n\r\nOK\r\n", f->apn);
        say(f, b);
    } else if (strncmp(c, "AT+QICSGP=1,", 12) == 0) {
        f->qicsgp_sets++;
        if (f->apn_reject) {
            say(f, "\r\nERROR\r\n");
        } else {
            const char *q1 = strchr(c, '"');
            const char *q2 = q1 != NULL ? strchr(q1 + 1, '"') : NULL;
            const size_t n = (q1 && q2) ? (size_t)(q2 - q1 - 1) : 0u;
            memcpy(f->apn, q1 ? q1 + 1 : "", n < sizeof(f->apn) - 1u ? n : sizeof(f->apn) - 1u);
            f->apn[n < sizeof(f->apn) - 1u ? n : sizeof(f->apn) - 1u] = '\0';
            say(f, "\r\nOK\r\n");
        }
    } else if (strncmp(c, "AT+CFUN=", 8) == 0) {
        f->cfun_cmds++;
        if (c[8] == '1') {
            f->cfun_t = T(f);
        }
        say(f, "\r\nOK\r\n");
    } else if (strncmp(c, "AT+QCFG=\"nwscanmode\"", 20) == 0 && (f->scan_silent || f->scan_err_n > 0)) {
        if (!f->scan_silent) {
            f->scan_err_n--;
            say(f, "\r\nERROR\r\n");
        }
    } else if (strcmp(c, "AT+QCFG=\"nwscanmode\"") == 0) {
        snprintf(b, sizeof(b), "\r\n+QCFG: \"nwscanmode\",%u\r\n\r\nOK\r\n", (unsigned)f->scan_mode);
        say(f, b);
    } else if (strncmp(c, "AT+QCFG=\"nwscanmode\",", 21) == 0) {
        f->scan_sets++;
        const int m = atoi(c + 21);
        const char *e = strchr(c + 21, ',');
        const int effect = e != NULL ? atoi(e + 1) : 1;     /* 매뉴얼 4.4.1: 생략하면 바로 (가정) */
        if (f->scan_reject || (m != 0 && m != 1 && m != 3)) {
            say(f, "\r\nERROR\r\n");
        } else {
            if (!f->scan_write_noop) {
                if (effect == 1) {
                    f->scan_mode = (uint8_t)m;
                } else {
                    f->scan_pending = (uint8_t)m;       /* 다시 켜야 적용 */
                }
            }
            say(f, "\r\nOK\r\n");
        }
    } else if (strcmp(c, "AT+CREG?") == 0) {
        f->creg_cmds++;
        snprintf(b, sizeof(b), "\r\n+CREG: 0,%u\r\n\r\nOK\r\n", (unsigned)f->creg_stat);
        say(f, b);
    } else if (strcmp(c, "AT+CSQ") == 0) {
        say(f, "\r\n+CSQ: 18,99\r\n\r\nOK\r\n");
    } else if (strcmp(c, "AT+COPS?") == 0) {
        say(f, "\r\n+COPS: 0,0,\"SKTelecom\",7\r\n\r\nOK\r\n");
    } else if (strcmp(c, "AT+QIACT=1") == 0) {
        if (f->act_open) {
            say(f, "\r\nERROR\r\n");          /* 이미 열린 연결 (실물 17:37) */
        } else {
            f->act_ok_at = T(f) + f->act_delay;    /* OK 는 나중에 (tick) */
        }
    } else if (strcmp(c, "AT+QIACT?") == 0) {
        say(f, f->act_open ? "\r\n+QIACT: 1,1,1,\"10.64.12.7\"\r\n\r\nOK\r\n" : "\r\nOK\r\n");
    } else if (strncmp(c, "AT+QPING=1,", 11) == 0) {
        f->qping_cmds++;
        if (f->no_qping) {
            say(f, "\r\nERROR\r\n");
        } else {
            say(f, "\r\nOK\r\n");
            f->ping_due = true;
            f->ping_at = T(f) + 4u;
        }
    } else if (strcmp(c, "AT+QIDEACT=1") == 0) {
        f->qideact_cmds++;
        f->act_open = false;
        if (!f->deact_silent) {
            say(f, "\r\nOK\r\n");
        }
    } else if (strncmp(c, "AT+QSSLCFG=", 11) == 0) {
        f->sslcfg_cmds++;
        say(f, (f->sni_reject && strstr(c, "\"sni\"") != NULL) ? "\r\nERROR\r\n" : "\r\nOK\r\n");
    } else if (strncmp(c, "AT+QSSLOPEN=1,1,0,\"", 19) == 0) {
        f->sslopen_cmds++;
        const char *q = strchr(c + 19, '"');
        const size_t n = q != NULL ? (size_t)(q - (c + 19)) : 0u;
        memcpy(f->tls_host, c + 19, n < sizeof(f->tls_host) - 1u ? n : sizeof(f->tls_host) - 1u);
        f->tls_host[n < sizeof(f->tls_host) - 1u ? n : sizeof(f->tls_host) - 1u] = '\0';
        if (!f->act_open || f->tls_open) {
            say(f, "\r\nERROR\r\n");                /* 데이터 연결이 없음 · 이미 열려 있음 */
        } else {
            say(f, "\r\nOK\r\n");
            f->tls_urc_at = T(f) + f->tls_delay;
        }
    } else if (strncmp(c, "AT+QSSLSEND=0,", 14) == 0) {
        if (!f->tls_open) {
            say(f, "\r\nERROR\r\n");
        } else {
            f->raw_left = atoi(c + 14);
            f->req_len = 0;
            say(f, "\r\n> ");
        }
    } else if (strncmp(c, "AT+QSSLRECV=0,", 14) == 0) {
        f->recv_cmds++;
        if (!f->tls_open && f->sock_len == 0) {
            say(f, "\r\nERROR\r\n");
        } else {
            int n = atoi(c + 14);
            if (n > f->sock_len) {
                n = f->sock_len;
            }
            snprintf(b, sizeof(b), "\r\n+QSSLRECV: %d\r\n", n);
            say(f, b);
            for (int i = 0; i < n; i++) {
                const char one[2] = {f->sock[i], '\0'};
                say(f, one);
            }
            memmove(f->sock, f->sock + n, (size_t)(f->sock_len - n));
            f->sock_len -= n;
            say(f, "\r\n\r\nOK\r\n");
        }
    } else if (strncmp(c, "AT+QSSLCLOSE=0", 14) == 0) {
        f->sslclose_cmds++;
        f->tls_open = false;
        f->tls_urc_at = 0;
        f->sock_len = 0;
        f->resp_due = 0;
        f->late_len = f->body_n = f->bodies_len = 0;
        say(f, "\r\nOK\r\n");
    } else if (strcmp(c, "AT+QPOWD=1") == 0) {
        say(f, "\r\nOK\r\n");
        if (!f->qpowd_ignored) {
            f->off_at = T(f) + f->qpowd_delay;
        }
    } else {
        say(f, "\r\nERROR\r\n");
    }
}

static int w(void *ctx, const char *s, size_t n)
{
    fake_lte_t *f = ctx;
    tick(f);
    for (size_t i = 0; i < n; i++) {
        if (f->raw_left > 0) {                  /* '>' 뒤: 본문을 그대로 받음 */
            if (f->req_len < (int)sizeof(f->req) - 1) {
                f->req[f->req_len++] = s[i];
                f->req[f->req_len] = '\0';
            }
            if (--f->raw_left == 0) {
                if (f->send_fail) {
                    say(f, "\r\nSEND FAIL\r\n");
                } else if (f->dead_conn) {
                    say(f, "\r\nSEND OK\r\n");     /* 모듈은 보냈다고 하지만 어디에도 안 닿음 */
                } else {
                    say(f, "\r\nSEND OK\r\n");
                    f->posts++;
                    const char *body = strstr(f->req, "\r\n\r\n");
                    for (const char *p = body; p != NULL && (p = strstr(p, ",")) != NULL; p++) {
                        if (p[1] == '1' && p[2] == ',') f->lines_p1++;
                        if (p[1] == '5' && p[2] == ',') {
                            f->lines_p5++;
                            if (p[3] >= '0' && p[3] <= '9' && p[4] >= '0' && p[4] <= '9') {
                                const int k = (p[3] - '0') * 10 + (p[4] - '0');
                                if (k < 32) f->got_mask |= 1u << k;
                            }
                        }
                    }
                    if (f->body_cb != NULL && f->body_n < (int)(sizeof(f->body_len) / sizeof(f->body_len[0]))) {
                        /* 시험이 정하는 대답 본문 — 이 POST 의 본문을 보고 만듦 (줄 달라 → F 줄 등) */
                        char out[4096];
                        int n = f->body_cb(f->body_ctx, body != NULL ? body + 4 : "", out, (int)sizeof(out));
                        if (n < 0 || n > (int)sizeof(out) || f->bodies_len + n > (int)sizeof(f->bodies)) {
                            n = 0;
                        }
                        memcpy(f->bodies + f->bodies_len, out, (size_t)n);
                        f->bodies_len += n;
                        f->body_len[f->body_n++] = n;
                    }
                    if (f->resp_due++ == 0) {
                        f->resp_at = T(f) + f->resp_delay;
                    }
                }
            }
            continue;
        }
        if (s[i] == '\r') {
            continue;
        }
        if (s[i] == '\n') {
            f->tx[f->tx_len] = '\0';
            if (uart_up(f)) {
                handle(f, f->tx);
            }
            f->tx_len = 0;
        } else if (f->tx_len < (int)sizeof(f->tx) - 1) {
            f->tx[f->tx_len++] = s[i];
        }
    }
    return 0;
}

static int g(void *ctx)
{
    fake_lte_t *f = ctx;
    if (f->rx_tail == f->rx_head) {
        return -1;
    }
    const int c = (unsigned char)f->rx[f->rx_tail];
    f->rx_tail = (f->rx_tail + 1) % (int)sizeof(f->rx);
    return c;
}

static uint32_t ms(void *ctx) { return ((fake_lte_t *)ctx)->ms++; }

static void key(void *ctx, bool press)
{
    fake_lte_t *f = ctx;
    tick(f);
    if (press) {
        f->presses++;
        f->key_down = true;
        f->key_t = T(f);
        return;
    }
    if (!f->key_down) {
        return;
    }
    f->key_down = false;
    const uint32_t held = T(f) - f->key_t;
    if (!f->on && !f->dead && held >= 2u) {
        f->on = true;
        f->boot_t = T(f);
        if (f->scan_pending != 0xFF) { f->scan_mode = f->scan_pending; f->scan_pending = 0xFF; }
        f->off_at = 0;
    } else if (f->on && held >= 3u && !f->key_off_ignored && !f->key_ignored_until_reset) {
        f->off_at = T(f) + 5u;
    }
}

static void rst(void *ctx, bool assert)
{
    fake_lte_t *f = ctx;
    tick(f);
    if (assert) {
        f->rst_down = true;
        f->resets++;
    } else if (f->rst_down) {
        f->rst_down = false;
        if (!f->dead) {                 /* 리셋 = 다시 켜짐 */
            f->on = true;
            f->boot_t = T(f);
        if (f->scan_pending != 0xFF) { f->scan_mode = f->scan_pending; f->scan_pending = 0xFF; }
            f->off_at = 0;
            f->io = false;
            f->key_ignored_until_reset = false;
        }
    }
}

static bool st(void *ctx)
{
    fake_lte_t *f = ctx;
    tick(f);
    return f->on && T(f) >= f->boot_t + 4u;
}

static bool io(void *ctx, bool on)
{
    fake_lte_t *f = ctx;
    tick(f);
    if (!on) {
        f->io = false;
        return true;
    }
    if (f->no_vddio2 || !f->on || T(f) < f->boot_t + 2u) {
        return false;
    }
    f->io = true;
    return true;
}

void fake_lte_io(fake_lte_t *f, lte_io_t *o)
{
    o->write = w;
    o->getc = g;
    o->ms = ms;
    o->pwrkey = key;
    o->rst = rst;
    o->status = st;
    o->io_on = io;
    o->ctx = f;
}

void fake_lte_urc(fake_lte_t *f, const char *s)
{
    say(f, s);
}
