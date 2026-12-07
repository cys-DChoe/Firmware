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
    f->dat_lose_line = -1;
    f->cfun = 1;
}

static uint32_t T(fake_lte_t *f) { return *f->now; }

static void say(fake_lte_t *f, const char *s);
static void socks_close(fake_lte_t *f);
static void pump(fake_lte_t *f);

enum { FR_NONE = 0, FR_ANS, FR_DEACT, FR_ACT, FR_SLOW };   /* 오래 걸리는 명령 (run) */

/* 모듈 시각 (ms): 초 × 1000 + 그 초에 io.ms 를 부른 수. 한 걸음 안에서 오래 기다리면(10 s 닫기 등) 초를 넘어 가고, 뒤로는 안 감 (12/7 6차) */
static uint32_t mt(fake_lte_t *f)
{
    if (f->ms_sec != T(f)) {
        f->ms_sec = T(f);
        f->ms_base = f->ms;
    }
    uint32_t t = T(f) * 1000u + (f->ms - f->ms_base);
    if (t < f->mt_last) {
        t = f->mt_last;
    }
    f->mt_last = t;
    return t;
}

/* 초로 준 걸리는 시간 → 끝나는 모듈 시각 (초 눈금에 맞춤 — 예전 '이 초에 대답'과 같게) */
static uint32_t end_s(fake_lte_t *f, uint32_t secs)
{
    const uint32_t e = (T(f) + secs) * 1000u, m = mt(f);
    return e > m ? e : m;
}

/* 명령 대답 — s 는 "\r\n줄\r\n" 을 이어 붙인 꼴. 줄 잃기(cur_lose) · 알림 끼우기(urc_mid: 끝 줄 앞)를 여기서 */
static void reply(fake_lte_t *f, const char *s)
{
    const char *ln[8];
    int len[8], n = 0;
    for (const char *p = s; *p != '\0' && n < 8;) {
        while (*p == '\r' || *p == '\n') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char *e = p;
        while (*e != '\0' && *e != '\r' && *e != '\n') {
            e++;
        }
        ln[n] = p;
        len[n++] = (int)(e - p);
        p = e;
    }
    for (int i = 0; i < n; i++) {
        if ((f->cur_lose && (f->cur_lose_line == i || (f->cur_lose_line < 0 && i == n - 1))) ||
            (f->cur_lose2 && (f->cur_lose2_line == i || (f->cur_lose2_line < 0 && i == n - 1)))) {
            f->lost++;                          /* 이 줄은 잃음 (UART 잡음) */
            continue;
        }
        if (f->pdp_line > 0 && --f->pdp_line == 0) {
            fake_lte_pdpdeact(f);               /* 이 줄 앞에 진짜 끊김 (7차) */
        }
        if (i == n - 1 && f->urc_mid != NULL) {
            say(f, "\r\n");
            say(f, f->urc_mid);
            say(f, "\r\n");
            f->urc_given++;
        }
        char b[200];
        snprintf(b, sizeof(b), "\r\n%.*s\r\n", len[i], ln[i]);
        say(f, b);
    }
    f->cur_lose = f->cur_lose2 = false;
}

/* 오래 걸리는 명령 시작 — 끝(run_done)에 대답. 그동안 받은 명령은 기다림 */
static void run_start(fake_lte_t *f, uint8_t kind, uint32_t end)
{
    f->run = kind;
    f->run_end = end;
    f->run_lose = f->cur_lose;
    f->run_lose_line = f->cur_lose_line;
    f->run_lose2 = f->cur_lose2;
    f->run_lose2_line = f->cur_lose2_line;
    f->cur_lose = f->cur_lose2 = false;
}

static void tick(fake_lte_t *f)
{
    /* ping 결과는 시간이 지나 URC 로 옴 */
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
    if (f->on && f->udp_urc_at != 0u && T(f) >= f->udp_urc_at) {
        f->udp_urc_at = 0;
        unsigned err = f->udp_err;
        if (f->udp_fail_first > 0) {
            f->udp_fail_first--;
            err = 566;
        }
        if (!f->tls_no_urc) {
            char b[40];
            snprintf(b, sizeof(b), "\r\n+QIOPEN: 0,%u\r\n", err);
            say(f, b);
            f->udp_open = err == 0u;
        }
    }
    if (f->on && f->udp_open && f->udp_hold_n > 0 && T(f) >= f->udp_hold_at[0]) {
        /* 대답 패킷이 도착 (도착 시각이 된 것만, 차례대로): 버퍼가 비어 있었을 때만 알림 (버퍼 방식 — 남아 있으면 다시 안 알림) */
        const bool was_empty = f->udp_q_n == 0;
        int i = 0, off = 0;
        for (; i < f->udp_hold_n && T(f) >= f->udp_hold_at[i]; off += f->udp_hold_lens[i], i++) {
            if (f->udp_q_n < 32 && f->udp_q_len + f->udp_hold_lens[i] <= (int)sizeof(f->udp_q)) {
                memcpy(f->udp_q + f->udp_q_len, f->udp_hold + off, (size_t)f->udp_hold_lens[i]);
                f->udp_q_len += f->udp_hold_lens[i];
                f->udp_q_lens[f->udp_q_n++] = f->udp_hold_lens[i];
            }
        }
        memmove(f->udp_hold, f->udp_hold + off, (size_t)(f->udp_hold_len - off));
        f->udp_hold_len -= off;
        memmove(f->udp_hold_lens, f->udp_hold_lens + i, sizeof(f->udp_hold_lens[0]) * (size_t)(f->udp_hold_n - i));
        memmove(f->udp_hold_at, f->udp_hold_at + i, sizeof(f->udp_hold_at[0]) * (size_t)(f->udp_hold_n - i));
        f->udp_hold_n -= i;
        if (was_empty && f->udp_q_n > 0) {
            say(f, "\r\n+QIURC: \"recv\",0\r\n");
        }
    }
    if (f->on && f->off_at != 0u && T(f) >= f->off_at) {
        f->on = false;
        f->io = false;
        f->udp_open = false;
        f->udp_q_n = f->udp_q_len = f->udp_hold_n = f->udp_hold_len = 0;
        f->tls_open = false;
        f->sock_len = 0;
        f->resp_due = 0;
        f->late_len = f->body_n = f->bodies_len = 0;
        f->cq_n = 0;                    /* 받아 둔 명령 · 하던 명령은 사라짐 */
        f->run = FR_NONE;
        if (f->key_down) {
            f->key_t = f->off_at;       /* 꺼진 뒤에도 눌려 있으면 그때부터 '켜기 누름'으로 셈 (2 s 넘으면 다시 켜짐) */
        }
        f->off_at = 0;
    }
    pump(f);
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

static void say_raw(fake_lte_t *f, const uint8_t *b, int n)
{
    for (int i = 0; i < n; i++) {
        const int next = (f->rx_head + 1) % (int)sizeof(f->rx);
        if (next != f->rx_tail) {
            f->rx[f->rx_head] = (char)b[i];
            f->rx_head = next;
        }
    }
}

/* 읽기 대답의 데이터 n 바이트 — 시험이 고른 대답이면 그 안 바이트를 잃음 (11차) */
static void say_dat(fake_lte_t *f, const uint8_t *b, int n)
{
    int a = 0, e = 0;
    if (n > 0 && f->dat_lose_occ > 0 && ++f->dat_lose_seen == f->dat_lose_occ) {
        if (f->dat_lose_line >= 0) {
            int k = 0, i = 0;
            for (; i < n && k < f->dat_lose_line; i++) {
                if (b[i] == '\n') {
                    k++;
                }
            }
            a = e = i;
            while (e < n && b[e] != '\n') {
                e++;
            }
            if (e < n) {
                e++;                            /* 줄바꿈까지 */
            }
        } else {
            a = f->dat_lose_at < n ? f->dat_lose_at : n;
            e = a + f->dat_lose_n < n ? a + f->dat_lose_n : n;
        }
        f->dat_lost += e - a;
    }
    say_raw(f, b, a);
    say_raw(f, b + e, n - e);
}

static bool uart_up(fake_lte_t *f) { return f->on && f->io && T(f) >= f->boot_t + 3u; }

static void udp_push(fake_lte_t *f, const uint8_t *p, int n, uint32_t at)
{
    if (f->udp_hold_n < 32 && f->udp_hold_len + n <= (int)sizeof(f->udp_hold)) {
        memcpy(f->udp_hold + f->udp_hold_len, p, (size_t)n);
        f->udp_dn_bytes += n;
        f->udp_hold_len += n;
        f->udp_hold_at[f->udp_hold_n] = at;
        f->udp_hold_lens[f->udp_hold_n++] = n;
    }
}

/* UDP 서버 흉내: 패킷(f->req)을 풀어 기록을 글 줄로 되돌리고, 시험이 정한 대답 글(body_cb)을 조각 패킷으로 만들어 돌려줌 */
static void udp_datagram(fake_lte_t *f)
{
    static const char H[] = "0123456789ABCDEF";
    f->udp_sends++;
    if (f->send_fail) {
        say(f, "\r\nSEND FAIL\r\n");
        return;
    }
    say(f, "\r\nSEND OK\r\n");
    if (f->dead_conn) {
        return;
    }
    if (f->udp_lose_up > 0) {
        f->udp_lose_up--;
        return;
    }
    const uint8_t *pkt = (const uint8_t *)f->req;
    uint8_t plain[GMUDP_MAX];
    size_t n = 0;
    if (gmudp_open(&f->udp_keys, false, pkt, (size_t)f->req_len, NULL, plain, &n) != 0) {
        f->udp_bad++;                           /* 서명이 틀리면 서버는 아무 대답도 안 함 */
        return;
    }
    f->udp_got++;
    f->udp_last_len = f->req_len;
    f->udp_up_bytes += f->req_len;
    f->posts++;
    char text[8192];
    int tl = 0;
    for (size_t i = 0; i + 2u <= n && i + 2u + plain[i + 1u] <= n; i += 2u + plain[i + 1u]) {
        for (int k = 0; k < 8; k++) {
            text[tl++] = H[gmudp_eui(pkt)[k] >> 4];
            text[tl++] = H[gmudp_eui(pkt)[k] & 15];
        }
        tl += sprintf(text + tl, ",%u,", (unsigned)plain[i]);
        for (unsigned k = 0; k < plain[i + 1u]; k++) {
            text[tl++] = H[plain[i + 2u + k] >> 4];
            text[tl++] = H[plain[i + 2u + k] & 15];
        }
        text[tl++] = '\n';
        f->udp_lines++;
        if (plain[i] == 1u) f->lines_p1++;
        if (plain[i] == 5u) {
            f->lines_p5++;
            const unsigned k = (unsigned)(plain[i + 2u] >> 4) * 10u + (plain[i + 2u] & 15u);   /* HTTPS 흉내와 같이 16진 앞 두 자리를 10진으로 */
            if ((plain[i + 2u] >> 4) < 10u && (plain[i + 2u] & 15u) < 10u && k < 32u) f->got_mask |= 1u << k;
        }
    }
    text[tl] = '\0';
    if (f->udp_text_len + tl < (int)sizeof(f->udp_text)) {
        memcpy(f->udp_text + f->udp_text_len, text, (size_t)tl + 1u);
        f->udp_text_len += tl;
    }
    char body[4096];
    int bl = f->body_cb != NULL ? f->body_cb(f->body_ctx, text, body, (int)sizeof(body)) : 0;
    if (bl < 0 || bl > (int)sizeof(body)) {
        bl = 0;
    }
    const uint8_t *tag = pkt + f->req_len - GMUDP_TAG;
    uint8_t bind[GMUDP_TAG];
    memcpy(bind, (f->udp_stale && f->udp_prev_ok) ? f->udp_prev_tag : tag, GMUDP_TAG);
    memcpy(f->udp_prev_tag, tag, GMUDP_TAG);
    f->udp_prev_ok = true;
    if (f->udp_lose > 0 || f->no_reply) {
        if (f->udp_lose > 0) f->udp_lose--;
        return;
    }
    /* 평문 = [상태][전체 조각 수][글] (gmudp.h) — 먼저 줄 경계로 나눌 자리를 정하고 조각 수를 셈 */
    const int cap = (f->udp_part_max > 0 && f->udp_part_max < (int)GMUDP_PLAIN_MAX - 2) ? f->udp_part_max : (int)GMUDP_PLAIN_MAX - 2;
    int cut[33], np = 0;
    cut[0] = 0;
    for (int off = 0; (off < bl || np == 0) && np < 32;) {
        int m = bl - off < cap ? bl - off : cap;
        if (off + m < bl) {                     /* 줄 가운데서 안 끊음 */
            int e = m;
            while (e > 0 && body[off + e - 1] != '\n') e--;
            if (e > 0) m = e;
        }
        off += m;
        cut[++np] = off;
    }
    f->udp_parts_last = np;
    f->udp_resp_at = T(f) + f->resp_delay;
    if (f->udp_foreign_len > 0) {               /* 남의 데이터그램이 대답보다 먼저 옴 */
        udp_push(f, f->udp_foreign, f->udp_foreign_len, f->udp_resp_at);
        f->udp_foreign_len = 0;
    }
    if (f->udp_junk_blocks > 0) {               /* 머리는 그럴듯한 쓰레기: 서명 확인까지 가게 만듦 */
        static uint8_t junk[1500];
        const int js = f->udp_junk_size > 0 ? f->udp_junk_size : (int)(GMUDP_HDR + GMUDP_TAG);
        int jn = 0;
        memset(junk, 0xA2, sizeof(junk));
        for (int k = 0; k < f->udp_junk_blocks && jn + js <= (int)sizeof(junk); k++, jn += js) {
            uint8_t *q = junk + jn;
            q[1] = 0u;
            q[2] = 0u;
            q[3] = (uint8_t)(GMUDP_HDR + GMUDP_TAG);   /* 가장 작은 패킷 길이 (16 B 촘촘히일 땐 뒤 머리가 머리 서명 자리에 겹침) */
            memcpy(q + 4, pkt + 4, 12);         /* DevEUI · 순번 그대로 */
        }
        if (jn < (int)(GMUDP_HDR + GMUDP_TAG)) {
            jn = (int)(GMUDP_HDR + GMUDP_TAG);
        }
        udp_push(f, junk, jn, f->udp_resp_at);
        f->udp_junk_blocks = 0;
    }
    for (int part = 0; part < np; part++) {
        const int m = cut[part + 1] - cut[part];
        uint8_t pl[GMUDP_PLAIN_MAX], out[GMUDP_MAX];
        pl[0] = f->udp_status;
        pl[1] = f->udp_parts_force ? f->udp_parts_val : (uint8_t)np;
        memcpy(pl + 2, body + cut[part], (size_t)m);
        const size_t len = gmudp_seal(&f->udp_keys, true, (uint8_t)part, gmudp_eui(pkt), gmudp_ctr(pkt), bind, pl, (size_t)m + 2u, out);
        if (f->udp_bad_tag) {
            out[len - 1u] ^= 0x01u;
        }
        if (part < 8 && (f->udp_drop_mask & (1u << part)) != 0u) {
            continue;                           /* 이 조각은 길에서 사라짐 */
        }
        const uint32_t at = f->udp_resp_at + (f->udp_rest_delay > 0u ? (part > 0 ? f->udp_rest_delay : 0u) : (uint32_t)part * f->udp_part_delay);
        udp_push(f, out, (int)len, at);
        if (f->udp_dup) {
            udp_push(f, out, (int)len, at);
        }
    }
}

/* 연결 닫기(AT+QIDEACT=1)가 끝남 */
static void deact_finish(fake_lte_t *f)
{
    if (f->deact_busy > 0) {
        f->deact_busy--;
        reply(f, "\r\nERROR\r\n");           /* 바빠서 못 닫음 — 연결은 끊긴 채 남음 [가정] */
        return;
    }
    f->act_open = false;
    f->pdp_dead = false;
    f->deact_done_t = T(f);
    if (f->deact_silent) {
        f->lost++;                              /* 끝 줄을 잃음 */
        f->cur_lose = f->cur_lose2 = false;
    } else {
        reply(f, "\r\nOK\r\n");
    }
}

static void handle_now(fake_lte_t *f, const char *c);

/* 받은 명령 하나를 시작 (모듈이 놀고 있을 때 pump 가 부름) */
static void handle(fake_lte_t *f, const char *c)
{
    f->cmds++;
    f->cur_lose = f->lose_cmd != NULL && (f->lose_after == NULL || f->lose_armed) && strncmp(c, f->lose_cmd, strlen(f->lose_cmd)) == 0 &&
                  ++f->lose_seen == f->lose_occ;
    f->cur_lose_line = f->lose_line;
    f->cur_lose2 = f->lose2_cmd != NULL && (f->lose2_after == NULL || f->lose2_armed) && strncmp(c, f->lose2_cmd, strlen(f->lose2_cmd)) == 0 &&
                   ++f->lose2_seen == f->lose2_occ;
    f->cur_lose2_line = f->lose2_line;
    if (f->lose_after != NULL && strncmp(c, f->lose_after, strlen(f->lose_after)) == 0) {
        f->lose_armed = true;                   /* 이 명령 뒤부터 셈 */
    }
    if (f->lose2_after != NULL && strncmp(c, f->lose2_after, strlen(f->lose2_after)) == 0) {
        f->lose2_armed = true;
    }
    const bool slow_ok = f->slow_after == NULL || f->slow_armed;
    if (f->slow_after != NULL && strncmp(c, f->slow_after, strlen(f->slow_after)) == 0) {
        f->slow_armed = true;
    }
    if (slow_ok && f->slow_n > 0 && f->slow_cmd != NULL && strncmp(c, f->slow_cmd, strlen(f->slow_cmd)) == 0) {
        f->slow_n--;
        snprintf(f->run_cmd, sizeof(f->run_cmd), "%s", c);
        f->run_err = f->slow_err;
        run_start(f, FR_SLOW, mt(f) + f->slow_ms);   /* 오래 걸림 — 대답은 끝에 */
        return;
    }
    for (int i = 0; i < 4; i++) {                   /* 8차: 늦은 명령 자리 더 */
        const bool on = f->slows[i].cmd != NULL && (f->slows[i].after == NULL || f->slows[i].armed);
        if (f->slows[i].after != NULL && strncmp(c, f->slows[i].after, strlen(f->slows[i].after)) == 0) {
            f->slows[i].armed = true;
        }
        if (on && strncmp(c, f->slows[i].cmd, strlen(f->slows[i].cmd)) == 0 && ++f->slows[i].seen == f->slows[i].occ) {
            snprintf(f->run_cmd, sizeof(f->run_cmd), "%s", c);
            f->run_err = f->slows[i].err;
            run_start(f, FR_SLOW, mt(f) + f->slows[i].ms);
            return;
        }
    }
    handle_now(f, c);
}

/* 오래 걸리던 명령이 끝남 */
static void run_done(fake_lte_t *f)
{
    const uint8_t k = f->run;
    f->run = FR_NONE;
    f->cur_lose = f->run_lose;
    f->cur_lose_line = f->run_lose_line;
    f->cur_lose2 = f->run_lose2;
    f->cur_lose2_line = f->run_lose2_line;
    if (k == FR_ANS) {
        reply(f, "\r\nOK\r\n");
    } else if (k == FR_DEACT) {
        deact_finish(f);
    } else if (k == FR_ACT) {
        if (f->run_ok) {
            f->act_open = true;
            f->act_oks++;
            reply(f, "\r\nOK\r\n");
        } else {
            reply(f, f->act_fail ? "\r\n+CME ERROR: 567\r\n" : "\r\nERROR\r\n");
        }
    } else if (k == FR_SLOW) {
        if (f->run_err) {
            reply(f, "\r\nERROR\r\n");
        } else {
            handle_now(f, f->run_cmd);
        }
    }
}

static void pump(fake_lte_t *f)
{
    while (f->on) {
        if (f->run != FR_NONE) {
            if (mt(f) < f->run_end) {
                return;
            }
            run_done(f);
            continue;
        }
        if (f->cq_n == 0 || f->raw_left > 0) {
            return;                             /* '>' 뒤 본문을 받는 중엔 다음 명령을 안 함 */
        }
        char c[160];
        memcpy(c, f->cq[f->cq_head], sizeof(c));
        f->cq_head = (f->cq_head + 1) % 64;
        f->cq_n--;
        handle(f, c);
    }
}

static void handle_now(fake_lte_t *f, const char *c)
{
    char b[96];
    if (f->pdpdeact_n > 0 && f->pdpdeact_cmd != NULL && strncmp(c, f->pdpdeact_cmd, strlen(f->pdpdeact_cmd)) == 0) {
        f->pdpdeact_n--;
        fake_lte_pdpdeact(f);                   /* 대답보다 알림이 먼저 */
    }
    if (strcmp(c, "AT") == 0 || strcmp(c, "ATE0") == 0 || strcmp(c, "AT+CMEE=1") == 0) {
        reply(f, "\r\nOK\r\n");
    } else if (strcmp(c, "AT+CPIN?") == 0) {
        reply(f, f->sim ? "\r\n+CPIN: READY\r\n\r\nOK\r\n" : "\r\n+CME ERROR: 10\r\n");
    } else if (strcmp(c, "AT+CEREG=3") == 0) {
        f->cereg3 = true;
        reply(f, "\r\nOK\r\n");
    } else if (strcmp(c, "AT+CEREG?") == 0) {
        f->cereg_cmds++;
        const uint32_t t0 = f->cfun_t > f->boot_t ? f->cfun_t : f->boot_t;
        const bool blocked = f->apn_blocks && strcmp(f->apn, "data.mono") == 0;
        const unsigned st = f->cfun != 1u ? 0u :   /* 비행 모드면 찾지도 않음 (11차) */
                            (!blocked && f->scan_mode != 1u && T(f) - t0 >= f->reg_after) ? f->reg_stat : 2u;   /* GSM 만이면 LTE 등록 안 됨 */
        if (f->cereg3 && st != 1u && st != 5u && f->reject_cause != 0u) {
            snprintf(b, sizeof(b), "\r\n+CEREG: 3,%u,\"2E1C\",\"0B3A9F01\",7,0,%u\r\n\r\nOK\r\n", st, (unsigned)f->reject_cause);
        } else if (f->cereg3) {
            snprintf(b, sizeof(b), "\r\n+CEREG: 3,%u,\"2E1C\",\"0B3A9F01\",7\r\n\r\nOK\r\n", st);
        } else {
            snprintf(b, sizeof(b), "\r\n+CEREG: 0,%u\r\n\r\nOK\r\n", st);
        }
        reply(f, b);
    } else if (strcmp(c, "AT+QICSGP=1") == 0) {
        snprintf(b, sizeof(b), "\r\n+QICSGP: 1,\"%s\",\"\",\"\",0\r\n\r\nOK\r\n", f->apn);
        reply(f, b);
    } else if (strncmp(c, "AT+QICSGP=1,", 12) == 0) {
        f->qicsgp_sets++;
        if (f->apn_reject) {
            reply(f, "\r\nERROR\r\n");
        } else {
            const char *q1 = strchr(c, '"');
            const char *q2 = q1 != NULL ? strchr(q1 + 1, '"') : NULL;
            const size_t n = (q1 && q2) ? (size_t)(q2 - q1 - 1) : 0u;
            memcpy(f->apn, q1 ? q1 + 1 : "", n < sizeof(f->apn) - 1u ? n : sizeof(f->apn) - 1u);
            f->apn[n < sizeof(f->apn) - 1u ? n : sizeof(f->apn) - 1u] = '\0';
            reply(f, "\r\nOK\r\n");
        }
    } else if (strcmp(c, "AT+CFUN?") == 0) {
        f->cfunq_cmds++;
        snprintf(b, sizeof(b), "\r\n+CFUN: %u\r\n\r\nOK\r\n", (unsigned)f->cfun);
        reply(f, b);
    } else if (strncmp(c, "AT+CFUN=", 8) == 0) {
        f->cfun_cmds++;
        f->cfun = (uint8_t)atoi(c + 8);         /* 4 = 비행 모드 — 1 이 올 때까지 망에 안 붙음 (11차) */
        if (c[8] == '1') {
            f->cfun_t = T(f);
        }
        reply(f, "\r\nOK\r\n");
    } else if (strncmp(c, "AT+QCFG=\"nwscanmode\"", 20) == 0 && (f->scan_silent || f->scan_err_n > 0)) {
        if (!f->scan_silent) {
            f->scan_err_n--;
            reply(f, "\r\nERROR\r\n");
        }
    } else if (strcmp(c, "AT+QCFG=\"nwscanmode\"") == 0) {
        snprintf(b, sizeof(b), "\r\n+QCFG: \"nwscanmode\",%u\r\n\r\nOK\r\n", (unsigned)f->scan_mode);
        reply(f, b);
    } else if (strncmp(c, "AT+QCFG=\"nwscanmode\",", 21) == 0) {
        f->scan_sets++;
        const int m = atoi(c + 21);
        const char *e = strchr(c + 21, ',');
        const int effect = e != NULL ? atoi(e + 1) : 1;     /* 매뉴얼 4.4.1: 생략하면 바로 (가정) */
        if (f->scan_reject || (m != 0 && m != 1 && m != 3)) {
            reply(f, "\r\nERROR\r\n");
        } else {
            if (!f->scan_write_noop) {
                if (effect == 1) {
                    f->scan_mode = (uint8_t)m;
                } else {
                    f->scan_pending = (uint8_t)m;       /* 다시 켜야 적용 */
                }
            }
            reply(f, "\r\nOK\r\n");
        }
    } else if (strcmp(c, "AT+CREG?") == 0) {
        f->creg_cmds++;
        snprintf(b, sizeof(b), "\r\n+CREG: 0,%u\r\n\r\nOK\r\n", (unsigned)f->creg_stat);
        reply(f, b);
    } else if (strcmp(c, "AT+CSQ") == 0) {
        reply(f, "\r\n+CSQ: 18,99\r\n\r\nOK\r\n");
    } else if (strcmp(c, "AT+COPS?") == 0) {
        reply(f, "\r\n+COPS: 0,0,\"SKTelecom\",7\r\n\r\nOK\r\n");
    } else if (strcmp(c, "AT+QIACT=1") == 0) {
        f->qiact_cmds++;
        if (f->act_open) {
            f->qiact_errs++;
            f->act_open_errs++;
            reply(f, "\r\nERROR\r\n");          /* 이미 열린 연결 (실물 17:37) */
        } else if (f->pdp_dead || T(f) - f->deact_done_t < f->act_err_s) {
            f->qiact_errs++;                    /* 끊긴 연결을 아직 안 닫음 · 닫았는데 망 쪽이 아직 정리 중 [가정] */
            f->run_ok = false;
            if (f->act_err_ms > 0u) {
                run_start(f, FR_ACT, mt(f) + f->act_err_ms);
            } else {
                reply(f, "\r\nERROR\r\n");
            }
        } else {
            f->run_ok = !f->act_fail;           /* 여는 데 시간이 걸림 — 그동안 뒤 명령은 기다림 (직렬) */
            run_start(f, FR_ACT, f->act_ms > 0u ? mt(f) + f->act_ms : end_s(f, f->act_delay));
        }
    } else if (strcmp(c, "AT+QIACT?") == 0) {
        reply(f, (f->act_open || (f->pdp_dead && !f->deact_hide)) ? "\r\n+QIACT: 1,1,1,\"10.64.12.7\"\r\n\r\nOK\r\n" : "\r\nOK\r\n");
    } else if (strcmp(c, "AT+CGMI") == 0) {
        f->cgmi_cmds++;
        if (f->cgmi_mark_lose > 0) {
            f->cgmi_mark_lose--;
            f->lost++;                          /* 표시 줄을 잃음 (7차) */
            reply(f, "\r\nOK\r\n");
        } else {
            reply(f, "\r\nQuectel\r\n\r\nOK\r\n");
        }   /* 구분 명령 (12/7 6차) [가정 — 실물 대답 꼴 확인] */
    } else if (strncmp(c, "AT+QPING=1,", 11) == 0) {
        f->qping_cmds++;
        if (f->no_qping) {
            reply(f, "\r\nERROR\r\n");
        } else {
            reply(f, "\r\nOK\r\n");
            f->ping_due = true;
            f->ping_at = T(f) + 4u;
        }
    } else if (strcmp(c, "AT+QIDEACT=1") == 0) {
        f->qideact_cmds++;
        socks_close(f);                         /* 연결을 닫으면 그 위 소켓도 닫힘 (2차 L4) */
        if (f->deact_delay > 0u) {
            run_start(f, FR_DEACT, end_s(f, f->deact_delay));   /* 닫는 데 시간이 걸림 — 그동안 뒤 명령은 기다림 (직렬) */
        } else {
            deact_finish(f);
        }
    } else if (strncmp(c, "AT+QSSLCFG=", 11) == 0) {
        f->sslcfg_cmds++;
        reply(f, (f->sni_reject && strstr(c, "\"sni\"") != NULL) ? "\r\nERROR\r\n" : "\r\nOK\r\n");
    } else if (strncmp(c, "AT+QSSLOPEN=1,1,0,\"", 19) == 0) {
        f->sslopen_cmds++;
        const char *q = strchr(c + 19, '"');
        const size_t n = q != NULL ? (size_t)(q - (c + 19)) : 0u;
        memcpy(f->tls_host, c + 19, n < sizeof(f->tls_host) - 1u ? n : sizeof(f->tls_host) - 1u);
        f->tls_host[n < sizeof(f->tls_host) - 1u ? n : sizeof(f->tls_host) - 1u] = '\0';
        if (!f->act_open || f->tls_open) {
            reply(f, "\r\nERROR\r\n");                /* 데이터 연결이 없음 · 이미 열려 있음 */
        } else {
            reply(f, "\r\nOK\r\n");
            f->tls_urc_at = T(f) + f->tls_delay;
            if (f->pdpdeact_after_open) {
                fake_lte_pdpdeact(f);           /* OK 뒤 · 결과 알림 전 */
            }
        }
    } else if (strncmp(c, "AT+QSSLSEND=0,", 14) == 0) {
        if (!f->tls_open || f->pdp_dead) {
            reply(f, "\r\nERROR\r\n");
        } else {
            f->raw_left = atoi(c + 14);
            f->req_len = 0;
            if (f->prompt_lose > 0) {
                f->prompt_lose--;
                f->lost++;                      /* '>' 를 잃음 — 본문은 기다림 (8차) */
            } else {
                say(f, "\r\n> ");
            }
        }
    } else if (strncmp(c, "AT+QSSLRECV=0,", 14) == 0) {
        f->recv_cmds++;
        if (!f->tls_open && f->sock_len == 0) {
            reply(f, "\r\nERROR\r\n");
        } else {
            int n = atoi(c + 14);
            if (n > f->sock_len) {
                n = f->sock_len;
            }
            snprintf(b, sizeof(b), "\r\n+QSSLRECV: %d\r\n", n);
            say(f, b);
            say_dat(f, (const uint8_t *)f->sock, n);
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
        if (f->close_ms > 0u) {
            run_start(f, FR_ANS, mt(f) + f->close_ms);   /* 닫는 데 시간이 걸림 */
        } else {
            reply(f, "\r\nOK\r\n");
        }
    } else if (strncmp(c, "AT+QIOPEN=1,0,\"UDP\",\"", 21) == 0) {
        f->udpopen_cmds++;
        const char *q = strchr(c + 21, '"');
        const size_t n = q != NULL ? (size_t)(q - (c + 21)) : 0u;
        memcpy(f->tls_host, c + 21, n < sizeof(f->tls_host) - 1u ? n : sizeof(f->tls_host) - 1u);
        f->tls_host[n < sizeof(f->tls_host) - 1u ? n : sizeof(f->tls_host) - 1u] = '\0';
        f->udp_port = (q != NULL && q[1] == ',') ? (unsigned)atoi(q + 2) : 0u;
        if (!f->act_open || f->udp_open || q == NULL || strcmp(q, "\",") == 0 || strstr(q, ",0,0") == NULL) {
            reply(f, "\r\nERROR\r\n");                /* 데이터 연결이 없음 · 이미 열려 있음 · 문법 */
        } else {
            reply(f, "\r\nOK\r\n");
            f->udp_urc_at = T(f) + f->tls_delay;
            if (f->pdpdeact_after_open) {
                fake_lte_pdpdeact(f);           /* OK 뒤 · 결과 알림 전 */
            }
        }
    } else if (strncmp(c, "AT+QISEND=0,", 12) == 0) {
        if (!f->udp_open || f->pdp_dead) {
            reply(f, "\r\nERROR\r\n");
        } else {
            f->raw_left = atoi(c + 12);
            f->raw_udp = true;
            f->req_len = 0;
            if (f->prompt_lose > 0) {
                f->prompt_lose--;
                f->lost++;
            } else {
                say(f, "\r\n> ");
            }
        }
    } else if (strncmp(c, "AT+QIRD=0,", 10) == 0) {
        f->udp_rd_cmds++;
        if (f->udp_rd_silent > 0) {
            f->udp_rd_silent--;                 /* 대답 없음 */
        } else if (!f->udp_open) {
            reply(f, "\r\nERROR\r\n");
        } else {
            if (f->udp_rd_stray_ok) {
                f->udp_rd_stray_ok = false;
                say(f, "\r\nOK\r\n");          /* 앞 QIRD 의 늦은 끝 OK 가 먼저 옴 */
            }
            int n = f->udp_q_n == 0 ? 0 : f->udp_concat ? f->udp_q_len : f->udp_q_lens[0];
            const bool cut = f->udp_cut_at > 0 && f->udp_cut_at < n;
            if (cut) {
                n = f->udp_cut_at;
            }
            if (n > atoi(c + 10)) {
                n = atoi(c + 10);
            }
            snprintf(b, sizeof(b), "\r\n+QIRD: %d\r\n", n);
            say(f, b);
            say_dat(f, f->udp_q, n);
            memmove(f->udp_q, f->udp_q + n, (size_t)(f->udp_q_len - n));
            f->udp_q_len -= n;
            if (cut) {
                f->udp_q_lens[0] -= n;          /* 나머지는 다음 읽기에 */
                f->udp_cut_at = 0;
            } else if (f->udp_concat) {
                f->udp_q_n = f->udp_q_len > 0 ? 1 : 0;      /* 한 번에 다 못 준 나머지는 다음 읽기에 */
                f->udp_q_lens[0] = f->udp_q_len;
            } else if (f->udp_q_n > 0) {
                memmove(f->udp_q_lens, f->udp_q_lens + 1, sizeof(f->udp_q_lens) - sizeof(f->udp_q_lens[0]));
                f->udp_q_n--;
            }
            say(f, n > 0 ? "\r\n\r\nOK\r\n" : "\r\nOK\r\n");
        }
    } else if (strcmp(c, "AT+QISDE=0") == 0) {
        f->qisde_cmds++;
        reply(f, "\r\nOK\r\n");
    } else if (strcmp(c, "AT+QICLOSE=0") == 0) {
        f->udpclose_cmds++;
        f->udp_open = false;
        f->udp_urc_at = 0;
        f->udp_q_n = f->udp_q_len = f->udp_hold_n = f->udp_hold_len = 0;
        if (f->close_ms > 0u) {
            run_start(f, FR_ANS, mt(f) + f->close_ms);   /* 닫는 데 시간이 걸림 */
        } else {
            reply(f, "\r\nOK\r\n");
        }
    } else if (strcmp(c, "AT+QPOWD=1") == 0) {
        reply(f, "\r\nOK\r\n");
        if (!f->qpowd_ignored) {
            f->off_at = T(f) + f->qpowd_delay;
        }
    } else {
        reply(f, "\r\nERROR\r\n");
    }
}

/* 연결 위 소켓을 다 닫음 (AT+QIDEACT) — 알림은 안 냄 */
static void socks_close(fake_lte_t *f)
{
    f->udp_open = false;
    f->udp_urc_at = 0;
    f->udp_q_n = f->udp_q_len = f->udp_hold_n = f->udp_hold_len = 0;
    f->tls_open = false;
    f->tls_urc_at = 0;
    f->sock_len = 0;
    f->resp_due = 0;
    f->late_len = f->body_n = f->bodies_len = 0;
}

/* AT+QIDEACT=1 이 아직 기다리거나 하는 중 */
static bool deact_pending(const fake_lte_t *f)
{
    if (f->run == FR_DEACT) {
        return true;
    }
    for (int i = 0; i < f->cq_n; i++) {
        if (strcmp(f->cq[(f->cq_head + i) % 64], "AT+QIDEACT=1") == 0) {
            return true;
        }
    }
    return false;
}

/* 명령 한 줄을 받음: 적고 차례에 넣음 (12/7 6차 직렬) */
static void fake_lte_take(fake_lte_t *f, const char *c)
{
    const int cl = (int)strlen(c);
    if (f->cmd_log_len + cl + 2 <= (int)sizeof(f->cmd_log)) {
        memcpy(f->cmd_log + f->cmd_log_len, c, (size_t)cl);
        f->cmd_log_len += cl;
        f->cmd_log[f->cmd_log_len++] = '\n';
        f->cmd_log[f->cmd_log_len] = '\0';
    }
    if (strcmp(c, "AT+CGMI") != 0 && strcmp(c, "AT+QPOWD=1") != 0 && deact_pending(f)) {
        if (f->early++ == 0) {                  /* 닫기가 안 끝났는데 다른 명령 (끄기 AT+QPOWD 빼고) */
            snprintf(f->early_cmd, sizeof(f->early_cmd), "%s", c);
        }
    }
    if (f->cq_n >= 64) {
        f->cq_drop++;
        return;
    }
    snprintf(f->cq[(f->cq_head + f->cq_n) % 64], sizeof(f->cq[0]), "%s", c);
    f->cq_n++;
    pump(f);
}

static int w(void *ctx, const char *s, size_t n)
{
    fake_lte_t *f = ctx;
    tick(f);
    f->wr_bytes += (long)n;
    for (size_t i = 0; i < n; i++) {
        if (f->raw_left > 0) {                  /* '>' 뒤: 본문을 그대로 받음 */
            if (s[i] == '\r') {
                f->fill_bytes++;
            }
            if (f->req_len < (int)sizeof(f->req) - 1) {
                f->req[f->req_len++] = s[i];
                f->req[f->req_len] = '\0';
            }
            if (f->raw_left == 1) {
                for (int k = 0; k + 2 < f->req_len; k++) {
                    if (f->req[k] == 'A' && f->req[k + 1] == 'T' && f->req[k + 2] == '+') {
                        f->eaten++;             /* 명령이 본문으로 먹힘 (9차 — 본문은 CR · 'POST' 머리 · 16진 줄 · 암호문뿐) */
                        break;
                    }
                }
            }
            if (--f->raw_left == 0 && f->raw_udp) {
                f->raw_udp = false;
                udp_datagram(f);
            } else if (f->raw_left == 0) {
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
                fake_lte_take(f, f->tx);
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
    pump(f);
    if (f->rx_tail == f->rx_head) {
        return -1;
    }
    const int c = (unsigned char)f->rx[f->rx_tail];
    f->rx_tail = (f->rx_tail + 1) % (int)sizeof(f->rx);
    return c;
}

static uint32_t ms(void *ctx)
{
    fake_lte_t *f = ctx;
    const uint32_t m = f->ms++;
    pump(f);                                    /* 대답을 기다리는 중에 오래 걸리던 명령이 끝남 */
    return m;
}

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
        f->cfun = 1;
        if (f->scan_pending != 0xFF) { f->scan_mode = f->scan_pending; f->scan_pending = 0xFF; }
        f->off_at = 0;
        f->cq_n = 0;
        f->run = FR_NONE;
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
            f->cfun = 1;
        if (f->scan_pending != 0xFF) { f->scan_mode = f->scan_pending; f->scan_pending = 0xFF; }
            f->off_at = 0;
            f->io = false;
            f->key_ignored_until_reset = false;
            f->cq_n = 0;
            f->run = FR_NONE;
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

void fake_lte_pdpdeact(fake_lte_t *f)
{
    f->act_open = false;
    if (f->run == FR_ACT) {
        f->run_ok = false;                      /* 여는 중이던 AT+QIACT=1 은 ERROR 로 끝남 */
    }
    f->pdp_dead = true;
    say(f, "\r\n+QIURC: \"pdpdeact\",1\r\n");
}
