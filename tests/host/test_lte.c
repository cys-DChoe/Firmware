/* LTE 켜기 · 망 확인 · 끄기 맥 시험 (가짜 EG915U) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fake_lte.h"
#include "lte.h"

static int fails = 0, checks = 0;
static void ok(const char *what, bool v)
{
    checks++;
    if (!v) {
        fails++;
    }
    printf("  %s %s\n", v ? "ok  " : "FAIL", what);
}

static uint32_t now;
static fake_lte_t F;
static lte_t L;

static void fresh(void)
{
    now = 1000;
    fake_lte_new(&F, &now);
    lte_io_t io;
    fake_lte_io(&F, &io);
    lte_init(&L, &io);
}

/* 1 s 마다 부름. 끝날 때까지 (최대 limit 초) */
static uint32_t run(uint32_t limit)
{
    const uint32_t t0 = now;
    while (lte_step(&L, now) && now - t0 < limit) {
        now++;
    }
    return now - t0;
}

/* ---------- 서버가 대답 본문에 실어 준 줄 (12/1 원격 갱신) ---------- */
static char got[16][LTE_LINE_MAX];
static int got_n, got_tag;
static int got_signed, got_unsigned;   /* 넘어올 때 L.line_signed 가 켜진 · 꺼진 줄 수 (12/17) */
static void on_line(void *ctx, const char *line)
{
    got_tag = *(int *)ctx;
    if (L.line_signed) {
        got_signed++;
    } else {
        got_unsigned++;
    }
    if (got_n < 16) {
        snprintf(got[got_n], sizeof(got[0]), "%s", line);
    }
    got_n++;
}
/* 가짜 서버: 정해 둔 본문을 그대로 돌려줌 */
static const char *srv_body;
static int srv_calls;
static int body_fixed(void *ctx, const char *req, char *out, int cap)
{
    (void)ctx;
    (void)req;
    srv_calls++;
    if (srv_body == NULL) {
        return 0;
    }
    return snprintf(out, (size_t)cap, "%s", srv_body);
}
/* 갱신 줄 모양(108자) — CRC 는 여기서 안 봄(ota.c 가 봄) */
static void f_line(unsigned idx, char *out)
{
    int n = snprintf(out, 128, "F,%04X,", idx);
    for (int i = 0; i < 48; i++) {
        n += snprintf(out + n, 128u - (size_t)n, "%02X", (unsigned)((idx * 7u + (unsigned)i) & 0xFFu));
    }
    snprintf(out + n, 128u - (size_t)n, ",%04X", (idx * 0x1021u) & 0xFFFFu);
}
/* 줄 하나를 POST 하고 대답을 다 읽을 때까지 */
static void post_wait(const char *line, int secs)
{
    lte_link_put(&L, line, strlen(line));
    for (int i = 0; i < secs; i++) {
        now++;
        lte_step(&L, now);
    }
}

/* ---------- 보고 연결: UDP 길 (12/7) ---------- */
static const uint8_t U_EUI[8] = {0x89, 0x92, 0xA0, 0x32, 0x78, 0xA7, 0x9D, 0x8B};
static uint8_t u_key[32];

static void steps(int n)
{
    for (int i = 0; i < n; i++) {
        now++;
        lte_step(&L, now);
    }
}

/* 켜서 UDP 보고 연결이 열릴 때까지 */
static void udp_up(void)
{
    fresh();
    for (int i = 0; i < 32; i++) {
        u_key[i] = (uint8_t)(0x11 + i * 5);
    }
    gmudp_derive(u_key, &F.udp_keys);
    lte_link_cfg_udp(&L, "udp.example.com", 8092, U_EUI, u_key, 0x6B160000u);
    lte_udp_ctr_allow(&L, 0x6B160000u + 100000u);
    lte_link_start(&L, now);
    for (int i = 0; i < 80 && !lte_link_up(&L); i++) {
        now++;
        lte_step(&L, now);
    }
    L.link_evt = false;
}

/* 포트 p · 내용 n 바이트(첫 바이트 = tag)짜리 줄 */
static size_t u_line(char *out, unsigned port, unsigned tag, size_t n)
{
    size_t k = (size_t)sprintf(out, "8992A03278A79D8B,%u,", port);
    for (size_t i = 0; i < n; i++) {
        k += (size_t)sprintf(out + k, "%02X", (unsigned)((i == 0u ? tag : tag * 3u + i) & 0xFFu));
    }
    return k;
}

static void test_udp(void)
{
    static char body[4096];
    char ln[600], want[8192];
    int tag = 7;
    uint8_t b[LTE_RESULT_LEN];

    printf("UDP 길: 보낼 곳 · 키 넣기\n");
    fresh();
    for (int i = 0; i < 32; i++) {
        u_key[i] = (uint8_t)(0x11 + i * 5);
    }
    ok("이상한 값은 거절 (빈 이름 · 포트 0 · 따옴표 · 너무 긴 이름)", !lte_link_cfg_udp(&L, "", 8092, U_EUI, u_key, 1) &&
       !lte_link_cfg_udp(&L, "h.example.com", 0, U_EUI, u_key, 1) && !lte_link_cfg_udp(&L, "a\"b", 8092, U_EUI, u_key, 1) &&
       !lte_link_cfg_udp(&L, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.example.com", 8092, U_EUI, u_key, 1) && !L.udp_set);
    ok("UDP 가 안 정해졌으면 UDP 로 못 바꿈 · HTTPS 주소도 없으면 시작 안 됨", !lte_link_use_udp(&L, true) && !lte_link_start(&L, now));
    udp_up();
    ok("HTTPS 주소 없이도 열림 · 결과: 보고 연결 열림", lte_link_up(&L) && L.res.code == LTE_R_OK && L.res.data == LTE_D_LINK_UP);
    ok("AT+QIOPEN 으로 서버 이름 · 포트를 그대로 엶 · TLS 명령은 하나도 안 씀", F.udpopen_cmds == 1 && strcmp(F.tls_host, "udp.example.com") == 0 &&
       F.udp_port == 8092u && F.sslopen_cmds == 0 && F.sslcfg_cmds == 0 && F.udp_open && !F.tls_open);
    ok("칸은 2880 B (HTTPS 는 640 B)", lte_link_room(&L) == LTE_LINK_BUF_UDP && lte_link_cap(&L) == LTE_LINK_BUF_UDP);
    ok("켠 중에는 길을 못 바꿈 · 보낼 곳도 못 바꿈", !lte_link_use_udp(&L, false) && !lte_link_cfg_udp(&L, "x.example.com", 1, U_EUI, u_key, 1));

    printf("UDP 길: 한 줄 보내기\n");
    lte_set_line_cb(&L, on_line, &tag);
    got_n = 0;
    got_signed = got_unsigned = 0;
    const size_t n1 = u_line(ln, 5, 2, 21);
    ok("줄 쌓기", lte_link_put(&L, ln, n1));
    steps(1);
    ok("패킷 하나 나감 · 줄은 대답 올 때까지 칸에 남김", F.udp_sends == 1 && L.link_posts == 1u && L.tx_len == n1 + 1u && L.tx_sent == n1 + 1u && L.awaiting == 1u);
    ok("패킷 길이 = 머리 24 + [포트 · 길이 · 21 B] + 서명 12 = 59 B (HTTPS 는 같은 줄에 머리글까지 200 B 쯤)", F.udp_last_len == 59 && F.req_len == 59);
    ok("패킷 안에 줄 글자가 그대로 안 보임 (암호문)", memmem(F.req, (size_t)F.req_len, "\x05\x15\x02", 3) == NULL && (uint8_t)F.req[0] == GMUDP_T_UP &&
       memcmp(F.req + 4, U_EUI, 8) == 0);
    snprintf(want, sizeof(want), "%s\n", ln);
    ok("서버가 풀면 같은 줄", F.udp_got == 1 && F.udp_bad == 0 && strcmp(F.udp_text, want) == 0);
    steps(3);
    ok("대답(줄 없음)을 받아 200 으로 셈 · 칸에서 뺌 · 기다리는 것 없음", L.link_ok == 1u && L.link_last_http == 200u && L.awaiting == 0u && L.tx_len == 0u &&
       L.tx_sent == 0u && got_n == 0 && F.udp_q_n == 0);
    ok("그대로 켜져 있음", lte_link_up(&L) && F.on);

    printf("UDP 길: 대답에 실린 줄 (A · C · F) 은 HTTPS 와 같이 넘김\n");
    F.body_cb = body_fixed;
    srv_body = "A,0010,1234\nC,090BB80C800BB8,1D0F\nX,nope\na,0010,1234\n";
    got_n = 0;
    lte_link_put(&L, ln, n1);
    steps(4);
    ok("A · C 줄만 넘김 (모르는 줄 · 소문자는 안 넘김) · 받는 쪽 ctx 그대로", got_n == 2 && strcmp(got[0], "A,0010,1234") == 0 &&
       strcmp(got[1], "C,090BB80C800BB8,1D0F") == 0 && got_tag == 7 && L.link_ok == 2u);
    ok("  UDP 대답 줄은 '서명 확인됨' 표시(line_signed)가 켜진 채 넘어오고 넘긴 뒤엔 꺼짐 — 교정 명령 05 는 이때만 받음 (12/17)",
       got_signed >= 2 && got_unsigned == 0 && !L.line_signed);
    {
        char longl[400];
        memset(longl, '7', sizeof(longl));
        memcpy(longl, "F,0003,", 7);
        longl[300] = '\0';
        snprintf(body, sizeof(body), "%s\nA,0011,0000", longl);
        srv_body = body;
        got_n = 0;
        lte_link_put(&L, ln, n1);
        steps(4);
        ok("칸보다 긴 줄은 127자로 잘려 넘어감 · 줄바꿈 없는 끝 줄도 넘김", got_n == 2 && strlen(got[0]) == LTE_LINE_MAX - 1u &&
           strncmp(got[0], "F,0003,777", 10) == 0 && strcmp(got[1], "A,0011,0000") == 0);
    }
    lte_set_line_cb(&L, NULL, NULL);
    srv_body = "A,0010,1234\n";
    got_n = 0;
    lte_link_put(&L, ln, n1);
    steps(4);
    ok("받을 곳이 없어도 대답은 셈", got_n == 0 && L.link_ok == 4u && L.awaiting == 0u);
    lte_set_line_cb(&L, on_line, &tag);
    fake_lte_urc(&F, "\r\nA,0099,0000\r\nHTTP/1.1 200 OK\r\n");
    steps(2);
    ok("AT 줄로 끼어든 글은 대답으로 안 침 (UDP 길은 서명 맞는 패킷만)", got_n == 0 && L.link_ok == 4u);
    srv_body = NULL;

    printf("UDP 길: 한 시간 묶음 — 1분 줄 31개가 패킷 하나\n");
    {
        const int got0 = F.udp_got, sends0 = F.udp_sends;
        int wl = 0;
        F.udp_text_len = 0;
        for (unsigned i = 0; i < 31u; i++) {
            const size_t k = u_line(ln, 1, i + 1u, 34);
            lte_link_put(&L, ln, k);
            wl += sprintf(want + wl, "%s\n", ln);
        }
        ok("31줄 = 2728 B 가 칸에 다 들어감 · 남은 자리 152 B · 버린 줄 없음", L.tx_len == 31u * 88u && lte_link_room(&L) == 152u && L.link_dropped == 0u);
        steps(1);
        ok("패킷 하나로 나감: 24 + 31 × 36 + 12 = 1152 B", F.udp_sends == sends0 + 1 && F.udp_got == got0 + 1 && F.udp_last_len == 1152);
        ok("서버가 풀면 31줄이 순서대로 같음", strcmp(F.udp_text, want) == 0 && F.lines_p1 == 31);
        steps(3);
        ok("대답 하나로 31줄을 다 뺌", L.tx_len == 0u && L.awaiting == 0u && lte_link_room(&L) == lte_link_cap(&L));
    }

    printf("UDP 길: 한 패킷에 안 들어가면 나눠 보냄 (대답을 받고 다음 것)\n");
    {
        const int got0 = F.udp_got;
        int wl = 0;
        bool one_at_a_time = true;
        F.udp_text_len = 0;
        for (unsigned i = 0; i < 13u; i++) {            /* 내용 100 B 줄 13개 = 줄인 것 1326 B > 1164 B */
            const size_t k = u_line(ln, 7, 0x40u + i, 100);
            lte_link_put(&L, ln, k);
            wl += sprintf(want + wl, "%s\n", ln);
        }
        for (int i = 0; i < 10; i++) {
            steps(1);
            one_at_a_time = one_at_a_time && L.awaiting <= 1u;
            if (i == 0) {
                ok("첫 패킷: 11줄 (24 + 11 × 102 + 12 = 1158 B — 12줄은 1224 B > 1164 B) · 나머지 2줄은 칸에", F.udp_got == got0 + 1 && F.udp_last_len == 1158 &&
                   L.tx_len == 13u * 220u && L.tx_sent == 11u * 220u);
            }
        }
        ok("둘째 패킷: 2줄 (24 + 2 × 102 + 12 = 240 B) · 한 번에 하나씩만 · 순서 그대로 · 칸 비움", F.udp_got == got0 + 2 && F.udp_last_len == 240 && one_at_a_time &&
           strcmp(F.udp_text, want) == 0 && L.tx_len == 0u);
    }

    printf("UDP 길: 모양이 다른 줄은 버리고 나머지는 보냄\n");
    {
        const uint32_t d0 = L.link_dropped;
        const int got0 = F.udp_got;
        F.udp_text_len = 0;
        lte_link_put(&L, "8992A03278A79D8B,5,02ZZ", 23);                   /* 16진 아님 */
        lte_link_put(&L, "1111111111111111,5,0200", 23);                   /* 남의 DevEUI */
        lte_link_put(&L, "8992A03278A79D8B,5,020", 22);                    /* 글자 수가 홀수 */
        lte_link_put(&L, "8992A03278A79D8B;5,0200", 23);                   /* 쉼표 자리 */
        lte_link_put(&L, "8992a03278a79d8b,9,aabb", 23);                   /* 소문자 16진은 됨 */
        steps(4);
        ok("넷 버림 · 하나만 감 (24 + 4 + 12 = 40 B) · 칸 비움", L.link_dropped == d0 + 4u && F.udp_got == got0 + 1 && F.udp_last_len == 40 &&
           strcmp(F.udp_text, "8992A03278A79D8B,9,AABB\n") == 0 && L.tx_len == 0u && L.awaiting == 0u);
        lte_link_put(&L, "8992A03278A79D8B,5,02ZZ", 23);
        steps(3);
        ok("버릴 줄뿐이면 아무것도 안 보냄 · 대답도 안 기다림", L.link_dropped == d0 + 5u && F.udp_got == got0 + 1 && L.awaiting == 0u && L.tx_len == 0u);
    }

    printf("UDP 길: 대답이 여러 조각 (원격 갱신 줄 16개)\n");
    {
        int bl = 0;
        for (unsigned i = 0; i < 16u; i++) {
            char fl[128];
            f_line(i, fl);
            bl += sprintf(body + bl, "%s\n", fl);
        }
        srv_body = body;
        const size_t k = u_line(ln, 7, 1, 8);
        for (int mode = 0; mode < 4; mode++) {
            const uint32_t ok0 = L.link_ok, bad0 = L.udp_bad;
            F.udp_part_max = 600;                       /* 조각 4개로 */
            F.udp_concat = mode == 1;
            F.udp_dup = mode == 2;
            if (mode == 3) { F.udp_cut_at = 100; }
            got_n = 0;
            lte_link_put(&L, ln, k);
            steps(6);
            bool all = got_n == 16;
            for (unsigned i = 0; i < 16u && all; i++) {
                char fl[128];
                f_line(i, fl);
                all = strcmp(got[i], fl) == 0;
            }
            ok(mode == 0 ? "조각마다 따로 읽음: 16줄이 한 번씩 순서대로 · 200 은 한 번만 셈" :
               mode == 1 ? "모듈이 조각 넷을 한 번에 붙여 줘도 같음" :
               mode == 2 ? "조각이 두 번씩 와도 줄은 한 번씩만" : "모듈이 패킷 하나를 둘로 나눠 줘도 같음",
               all && L.link_ok == ok0 + 1u && L.awaiting == 0u && L.udp_bad == bad0 && F.udp_q_n == 0);
        }
        F.udp_part_max = 0;
        F.udp_concat = F.udp_dup = false;
        srv_body = NULL;
    }

    printf("UDP 길: 대답이 안 오면 8 s 뒤 닫고 다시 열어 새 패킷으로 다시 보냄\n");
    {
        const int got0 = F.udp_got, close0 = F.udpclose_cmds;
        const uint32_t ok0 = L.link_ok, re0 = L.link_reopens;
        const size_t k = u_line(ln, 5, 9, 21);
        F.udp_lose = 1;                                 /* 서버는 받았는데 대답이 길에서 사라짐 */
        lte_link_put(&L, ln, k);
        steps(1);
        const uint32_t ctr0 = L.udp_ctr_sent;
        uint8_t tag0[GMUDP_TAG];
        memcpy(tag0, L.udp_tag, GMUDP_TAG);
        steps(6);
        ok("7 s 까지는 기다림 (줄은 칸에)", lte_link_up(&L) && L.awaiting == 1u && L.tx_len == k + 1u);
        steps(4);
        ok("닫고 다시 여는 중 · 줄은 그대로", !lte_link_up(&L) && lte_busy(&L) && F.udpclose_cmds == close0 + 1 && L.link_reopens == re0 + 1u &&
           L.tx_len == k + 1u && L.tx_sent == 0u);
        steps(15);
        ok("다시 열어 같은 줄을 새 순번 · 새 서명으로 보냄 → 서버엔 두 번 닿음(수신기가 겹침을 거름) · 대답 받음", lte_link_up(&L) && F.udp_got == got0 + 2 &&
           L.link_ok == ok0 + 1u && L.tx_len == 0u && L.udp_ctr_sent == ctr0 + 1u && memcmp(tag0, L.udp_tag, GMUDP_TAG) != 0);
        ok("다시 열린 것은 알림(link_evt)으로 올림", L.link_evt);
        L.link_evt = false;
        F.udp_lose_up = 1;                              /* 이번엔 올림 패킷이 사라짐 */
        lte_link_put(&L, ln, k);
        steps(30);
        ok("올림이 사라져도 같음: 다시 보내 닿음", F.udp_got == got0 + 3 && L.link_ok == ok0 + 2u && L.tx_len == 0u && lte_link_up(&L));
    }

    printf("UDP 길: 서명이 틀린 대답 · 옛 대답은 안 받음\n");
    {
        const uint32_t ok0 = L.link_ok, bad0 = L.udp_bad;
        const size_t k = u_line(ln, 5, 3, 21);
        F.body_cb = body_fixed;
        srv_body = "C,090BB80C800BB8,1D0F\n";
        got_n = 0;
        F.udp_bad_tag = true;
        lte_link_put(&L, ln, k);
        steps(5);
        ok("서명 한 비트가 틀리면: 줄 안 넘김 · 200 안 셈 · 버린 패킷으로 셈 · 계속 기다림", got_n == 0 && L.link_ok == ok0 && L.udp_bad == bad0 + 1u && L.awaiting == 1u);
        F.udp_bad_tag = false;
        steps(25);
        ok("대답 없음으로 다시 보내면 제대로 된 대답을 받음", got_n == 1 && L.link_ok == ok0 + 1u && L.awaiting == 0u);
        got_n = 0;
        F.udp_stale = true;                             /* 앞 패킷에 묶인 대답 (옛 명령을 다시 보내는 공격) */
        const uint32_t bad1 = L.udp_bad;
        lte_link_put(&L, ln, k);
        steps(5);
        ok("앞 패킷에 대한 대답을 다시 보내면: 명령 줄 안 넘김 · 안 셈", got_n == 0 && L.link_ok == ok0 + 1u && L.udp_bad == bad1 + 1u && L.awaiting == 1u);
        F.udp_stale = false;
        steps(25);
        ok("그 뒤 제대로 된 대답은 받음", got_n == 1 && L.link_ok == ok0 + 2u);
        srv_body = NULL;
        F.body_cb = NULL;
    }

    printf("UDP 길: 서버가 거절(상태 ≠ 0)\n");
    {
        const uint32_t err0 = L.link_http_err;
        const size_t k = u_line(ln, 5, 4, 21);
        F.udp_status = 1;
        lte_link_put(&L, ln, k);
        steps(4);
        ok("400 으로 셈 · 그 줄은 뺌 (다시 보내도 같음)", L.link_http_err == err0 + 1u && L.link_last_http == 400u && L.tx_len == 0u && L.awaiting == 0u);
        for (int i = 0; i < 12 && lte_link_up(&L); i++) {
            lte_link_put(&L, ln, k);
            steps(4);
        }
        run(120);
        ok("잇달아 8번이면 끔 · 결과: 서버가 거절(10) · 오류 400", L.done && L.res.data == LTE_D_HTTP_FAIL && L.res.link_err == 400u && !F.on);
        F.udp_status = 0;
    }

    printf("UDP 길: 서버가 키를 모름 (대답이 끝내 없음)\n");
    udp_up();
    {
        F.udp_keys.mac[0] ^= 1u;
        const size_t k = u_line(ln, 5, 5, 21);
        lte_link_put(&L, ln, k);
        const uint32_t t0 = now;
        run(600);
        ok("서버는 서명 틀림으로 다 버림 · 대답 없음", F.udp_got == 0 && F.udp_bad == (int)LTE_LINK_RETRY_MAX);
        ok("다섯 번 해 보고 끔 · 결과: 연결 끊김(9) · 오류 3(대답을 한 번도 못 받음 — 키 · 주소 의심) · 3분 안", L.done && L.res.data == LTE_D_LINK_LOST &&
           L.res.link_err == 3u && !L.udp_heard && !F.on && now - t0 < 180u);
        lte_result_encode(&L.res, b);
        ok("11 바이트: 데이터 9 · 오류 00 03 · 다시 연 횟수", b[7] == 9 && b[8] == 0 && b[9] == 3 && b[10] == LTE_LINK_RETRY_MAX);
        printf("       (걸린 시간 %u s · 패킷 %d개)\n", (unsigned)(now - t0), F.udp_sends);
    }

    printf("UDP 길: 소켓이 처음 두 번 안 열림\n");
    fresh();
    gmudp_derive(u_key, &F.udp_keys);
    F.udp_fail_first = 2;
    lte_link_cfg_udp(&L, "udp.example.com", 8092, U_EUI, u_key, 5);
    lte_udp_ctr_allow(&L, 100000u);
    lte_link_start(&L, now);
    for (int i = 0; i < 120 && !lte_link_up(&L); i++) { steps(1); }
    ok("쉬었다 다시 열어 세 번째에 열림", lte_link_up(&L) && F.udpopen_cmds == 3 && L.link_reopens == 2u);
    {
        const size_t k = u_line(ln, 5, 6, 21);
        lte_link_put(&L, ln, k);
        steps(4);
        ok("보내고 대답 받음 → 실패 셈을 지움", L.link_ok == 1u && L.open_fails == 0u);
    }
    lte_stop(&L);
    run(120);
    ok("시켜서 닫음(11) · 꺼짐", L.done && L.res.data == LTE_D_LINK_STOP && !F.on);
    L.done = false;

    printf("두 길이 같이 있음: UDP ↔ HTTPS 를 바꿔 엶\n");
    ok("HTTPS 주소가 없으면 HTTPS 로 못 바꿈", !lte_link_use_udp(&L, false) && L.udp);
    ok("HTTPS 주소를 넣고 HTTPS 로 바꿈", lte_link_cfg(&L, "h.example.com", "/lte/tok") && lte_link_use_udp(&L, false) && !L.udp);
    {
        const int uo = F.udpopen_cmds;
        lte_link_start(&L, now);
        for (int i = 0; i < 80 && !lte_link_up(&L); i++) { steps(1); }
        ok("TLS 로 열림 (AT+QSSLOPEN) · UDP 소켓은 안 엶 · 칸 640 B", lte_link_up(&L) && F.sslopen_cmds == 1 && F.udpopen_cmds == uo && F.tls_open && !F.udp_open &&
           lte_link_cap(&L) == LTE_LINK_BUF);
        const size_t k = u_line(ln, 5, 8, 21);
        lte_link_put(&L, ln, k);
        steps(5);
        ok("같은 줄이 HTTPS POST 로 감 · 200", strstr(F.req, "POST /lte/tok HTTP/1.1\r\n") != NULL && strstr(F.req, ln) != NULL && L.link_ok == 1u);
        lte_stop(&L);
        run(120);
        L.done = false;
        ok("다시 UDP 로", lte_link_use_udp(&L, true) && L.udp);
        lte_link_start(&L, now);
        for (int i = 0; i < 80 && !lte_link_up(&L); i++) { steps(1); }
        const int g0 = F.udp_got;
        lte_link_put(&L, ln, k);
        steps(4);
        ok("UDP 로 열려 패킷이 감 · 순번은 앞에서 이어짐", lte_link_up(&L) && F.udpopen_cmds == uo + 1 && F.udp_got == g0 + 1 && L.udp_ctr_sent == 7u && L.link_ok == 1u);
        lte_stop(&L);
        run(120);
    }
}

/* ---------- UDP 길 12/7 검수 고1 · 고2 · 고3 · 작1 · 작3 · 확인 못 한 것 2 ---------- */

/* 포트 7 요청에만 F 줄 16개로 대답 (다른 포트는 줄 없음) */
static int body_f16(void *ctx, const char *req, char *out, int cap)
{
    (void)ctx;
    if (strstr(req, ",7,") == NULL) {
        return 0;
    }
    int n = 0;
    for (unsigned i = 0; i < 16u && n + 128 < cap; i++) {
        char fl[128];
        f_line(i, fl);
        n += snprintf(out + n, (size_t)(cap - n), "%s\n", fl);
    }
    return n;
}

/* 받은 줄 got[0..n) 이 F 줄 first.. 과 같나 */
static bool f_got(unsigned first, int n)
{
    if (got_n != n) {
        return false;
    }
    for (int i = 0; i < n && i < 16; i++) {
        char fl[128];
        f_line(first + (unsigned)i, fl);
        if (strcmp(got[i], fl) != 0) {
            return false;
        }
    }
    return true;
}

/* cmd_log 안에서 a 가 b 보다 앞에 있나 (둘 다 있어야) */
static bool before(const char *a, const char *b)
{
    const char *pa = strstr(F.cmd_log, a), *pb = strstr(F.cmd_log, b);
    return pa != NULL && pb != NULL && pa < pb;
}

static void test_udp_1207(void)
{
    char ln[600], ln2[600];
    int tag = 7;
    uint8_t b[LTE_RESULT_LEN];

    printf("UDP 길 (12/7 검수 확인 못 한 것 2): 소켓을 열 때마다 AT+QISDE=0 한 번 (메아리 끔)\n");
    udp_up();
    ok("열기 한 번 · QISDE 한 번 · QIOPEN 앞", F.udpopen_cmds == 1 && F.qisde_cmds == 1 && before("AT+QISDE=0", "AT+QIOPEN="));
    lte_stop(&L);
    run(120);
    fresh();
    gmudp_derive(u_key, &F.udp_keys);
    F.udp_fail_first = 2;
    lte_link_cfg_udp(&L, "udp.example.com", 8092, U_EUI, u_key, 5);
    lte_udp_ctr_allow(&L, 100000u);
    lte_link_start(&L, now);
    for (int i = 0; i < 120 && !lte_link_up(&L); i++) { steps(1); }
    ok("세 번 열면 세 번 (결과는 안 봄)", lte_link_up(&L) && F.udpopen_cmds == 3 && F.qisde_cmds == 3);
    lte_stop(&L);
    run(120);

    printf("UDP 길 (고1): 대답 조각이 1 s 늦게 옴 — 조각을 다 받을 때까지 다음 패킷을 안 보냄\n");
    udp_up();
    lte_set_line_cb(&L, on_line, &tag);
    F.body_cb = body_f16;
    {
        const size_t k = u_line(ln, 7, 1, 8), k2 = u_line(ln2, 1, 2, 34);
        const uint32_t ok0 = L.link_ok, bad0 = L.udp_bad;
        const int s0 = F.udp_sends;
        F.udp_part_delay = 1;
        got_n = 0;
        lte_link_put(&L, ln, k);
        steps(1);
        const int np = F.udp_parts_last;
        lte_link_put(&L, ln2, k2);                  /* 대답을 기다리는 사이 1분 줄이 들어옴 */
        steps(1);
        ok("조각 0 (줄 10개)만 옴: 줄은 바로 넘김 · 대답은 아직 안 셈 · 1분 줄은 안 보냄", np == 2 && f_got(0, 10) && L.link_ok == ok0 &&
           L.awaiting == 1u && F.udp_sends == s0 + 1);
        steps(1);
        ok("조각 1 이 늦게 와도 받음: F 줄 16개 다 · 버린 패킷 없음 · 그때 셈하고 1분 줄을 보냄", f_got(0, 16) && L.udp_bad == bad0 &&
           L.link_ok == ok0 + 1u && F.udp_sends == s0 + 2);
        steps(3);
        ok("1분 줄 대답도 받음 · 칸 비움", L.link_ok == ok0 + 2u && L.tx_len == 0u && L.awaiting == 0u && L.udp_bad == bad0);
        F.udp_part_delay = 0;
    }

    printf("UDP 길 (고1): 대답 조각 하나가 사라짐 — 첫 조각 뒤 2 s 에 받은 것만으로 셈\n");
    for (int lost = 1; lost >= 0; lost--) {
        const size_t k = u_line(ln, 7, 1, 8), k2 = u_line(ln2, 1, 3, 34);
        const uint32_t ok0 = L.link_ok, re0 = L.link_reopens;
        const int s0 = F.udp_sends;
        F.udp_drop_mask = (uint8_t)(1u << lost);
        got_n = 0;
        lte_link_put(&L, ln, k);
        steps(1);
        F.udp_drop_mask = 0;                        /* 이 대답만 (조각은 보낼 때 정해짐) */
        lte_link_put(&L, ln2, k2);
        steps(2);
        ok(lost == 1 ? "조각 1 사라짐: 1 s 뒤엔 아직 기다림 (줄 10개는 넘김)" : "조각 0 사라짐: 1 s 뒤엔 아직 기다림 (조각 1 의 줄 6개는 넘김)",
           (lost == 1 ? f_got(0, 10) : f_got(10, 6)) && L.link_ok == ok0 && L.awaiting == 1u && F.udp_sends == s0 + 1);
        steps(1);
        ok(lost == 1 ? "2 s 에 셈 · 1분 줄을 보냄 · 다시 열지 않음 · 빠진 6줄은 그냥 없음" : "조각 0 이 없어도 같음 (빠진 10줄은 없음)",
           L.link_ok == ok0 + 1u && F.udp_sends == s0 + 2 && got_n == (lost == 1 ? 10 : 6) && L.link_reopens == re0 && lte_link_up(&L));
        steps(3);
        ok("다음 대답은 보통대로", L.link_ok == ok0 + 2u && L.tx_len == 0u && L.awaiting == 0u);
    }

    printf("UDP 길 (고1): 조각 4개 · 8개가 한꺼번에 옴 (한 걸음에 읽기 9번까지 — 3차 L3)\n");
    for (int pm = 450; pm >= 218; pm -= 232) {
        const size_t k = u_line(ln, 7, 1, 8), k2 = u_line(ln2, 1, 4, 34);
        const uint32_t ok0 = L.link_ok, bad0 = L.udp_bad;
        const int s0 = F.udp_sends;
        F.udp_part_max = pm;
        got_n = 0;
        lte_link_put(&L, ln, k);
        steps(1);
        const int np = F.udp_parts_last;
        lte_link_put(&L, ln2, k2);
        steps(2);
        ok(pm == 450 ? "조각 4개: 16줄 다 · 버린 패킷 없음 · 다 받은 뒤 셈하고 다음 패킷" : "조각 8개(한도): 같음 (같은 걸음에 다 읽음)",
           np == (pm == 450 ? 4 : 8) && f_got(0, 16) && L.udp_bad == bad0 && L.link_ok >= ok0 + 1u && F.udp_sends == s0 + 2);
        steps(3);
        ok("칸 비움", L.tx_len == 0u && L.awaiting == 0u && L.link_ok == ok0 + 2u);
        F.udp_part_max = 0;
    }

    printf("UDP 길 (고1): 조각 수 칸이 틀린 대답(0 · 9)은 안 받음\n");
    F.body_cb = body_fixed;
    srv_body = "C,090BB80C800BB8,1D0F\n";
    for (int v = 0; v <= 9; v += 9) {
        const size_t k = u_line(ln, 5, 5, 21);
        const uint32_t ok0 = L.link_ok, bad0 = L.udp_bad;
        F.udp_parts_force = true;
        F.udp_parts_val = (uint8_t)v;
        got_n = 0;
        lte_link_put(&L, ln, k);
        steps(3);
        ok(v == 0 ? "조각 수 0: 버림 · 줄 안 넘김 · 안 셈" : "조각 수 9 (> 8): 같음", got_n == 0 && L.link_ok == ok0 && L.udp_bad > bad0 && L.awaiting == 1u);
        F.udp_parts_force = false;
        steps(25);
        ok("대답 없음으로 다시 보내면 받음", got_n == 1 && L.link_ok == ok0 + 1u && L.tx_len == 0u);
    }

    printf("UDP 길 (고2): 남의 데이터그램(0xA2 · 길이 1200 인 30 B)이 대답 앞에 옴\n");
    srv_body = "A,0010,1234\n";
    for (int concat = 0; concat < 2; concat++) {
        const size_t k = u_line(ln, 5, 6, 21);
        const uint32_t ok0 = L.link_ok, re0 = L.link_reopens, bad0 = L.udp_bad;
        memset(F.udp_foreign, 0x5A, 30);
        F.udp_foreign[0] = 0xA2;
        F.udp_foreign[1] = 0x00;
        F.udp_foreign[2] = 0x04;
        F.udp_foreign[3] = 0xB0;
        F.udp_foreign_len = 30;
        F.udp_concat = concat == 1;
        got_n = 0;
        lte_link_put(&L, ln, k);
        steps(2);
        ok(concat == 0 ? "따로 읽어도: 같은 걸음에 대답 받음 · 줄 넘김 · 다시 열지 않음 · 쓰레기는 버린 것으로 셈" : "한 번에 붙어 와도 같음",
           L.link_ok == ok0 + 1u && got_n == 1 && L.awaiting == 0u && L.link_reopens == re0 && L.udp_bad > bad0 && L.udp_bad <= bad0 + 2u && L.udp_rx_len == 0u);
        F.udp_concat = false;
    }

    printf("UDP 길 (고2): 0xA2 투성이 쓰레기\n");
    {
        const size_t k = u_line(ln, 5, 7, 21);
        uint32_t ok0 = L.link_ok, re0 = L.link_reopens, bad0 = L.udp_bad;
        memset(F.udp_foreign, 0xA2, 1500);
        F.udp_foreign_len = 1500;
        got_n = 0;
        lte_link_put(&L, ln, k);
        steps(2);
        ok("0xA2 만 1500 B: 서명 확인 없이 버림 · 같은 걸음에 대답 받음", L.link_ok == ok0 + 1u && got_n == 1 && L.link_reopens == re0 &&
           L.udp_bad > bad0 && L.udp_bad <= bad0 + 2u && L.udp_rx_len == 0u);
        ok0 = L.link_ok;
        F.udp_junk_blocks = 40;                     /* 머리 · DevEUI · 순번이 맞는 36 B 가짜 40개 = 1440 B (머리 서명 · 서명은 틀림) */
        got_n = 0;
        lte_link_put(&L, ln, k);
        steps(1);
        bad0 = L.udp_bad;
        uint32_t op0 = L.udp_opens;
        steps(1);
        printf("       (버린 가짜 %lu · 풀기 %lu)\n", (unsigned long)(L.udp_bad - bad0), (unsigned long)(L.udp_opens - op0));
        ok("가짜 40개: 머리 서명에서 다 걸러 풀기는 진짜 대답 1번뿐 · 같은 걸음에 대답 받음 · 다시 열지 않음 · 칸 비움",
           L.udp_bad - bad0 >= 40u && L.udp_bad - bad0 <= 41u &&   /* 41: 다음 읽기로 넘어간 꼬리 35 B 를 쓰레기 하나로 더 셈 */
           L.udp_opens - op0 == 1u && L.link_ok == ok0 + 1u && got_n == 1 && L.link_reopens == re0 && L.udp_rx_len == 0u && L.tx_len == 0u);
        ok0 = L.link_ok;
        F.udp_junk_blocks = 90;                     /* 꼴만 맞춘 머리 16 B 를 촘촘히 90개 = 1440 B — 자리마다 머리 확인 한 번 */
        F.udp_junk_size = 16;
        got_n = 0;
        lte_link_put(&L, ln, k);
        steps(1);
        bad0 = L.udp_bad;
        op0 = L.udp_opens;
        steps(1);
        printf("       (버린 가짜 %lu · 풀기 %lu)\n", (unsigned long)(L.udp_bad - bad0), (unsigned long)(L.udp_opens - op0));
        ok("촘촘한 가짜 90개(한 번 읽기 머리 확인 한도 64 넘음): 다음 읽기에 이어 훑어 다 버림 · 풀기는 진짜 대답 1번 · 같은 걸음에 대답 받음",
           L.udp_bad - bad0 == 90u && L.udp_opens - op0 == 1u && L.link_ok == ok0 + 1u && got_n == 1 && L.link_reopens == re0 && L.udp_rx_len == 0u);
        F.udp_junk_size = 0;
    }

    printf("UDP 길 (고2): 기다리는 것이 없을 때 온 패킷 · 칸에 자리가 모자랄 때\n");
    {
        const uint32_t bad0 = L.udp_bad, ok0 = L.link_ok;
        memset(F.udp_foreign, 0xA2, 1500);
        F.udp_foreign_len = 1500;                   /* 다음 대답 앞에 끼움 */
        L.udp_rx_len = sizeof(L.udp_rx) - 100u;     /* 앞서 쌓인 쓰레기로 칸이 거의 참 */
        memset(L.udp_rx, 0x00, L.udp_rx_len);
        const size_t k = u_line(ln, 5, 8, 21);
        lte_link_put(&L, ln, k);
        steps(1);                                   /* 보낼 때 칸을 비움 */
        ok("(보낼 때 칸 비움)", L.udp_rx_len == 0u);
        L.udp_rx_len = sizeof(L.udp_rx) - 100u;     /* 대답 오기 직전 다시 채움 */
        steps(1);
        ok("칸이 차 있으면 읽기 전에 자리를 냄 → 막히지 않고 같은 걸음에 대답 받음", L.link_ok == ok0 + 1u && L.udp_bad > bad0 && L.udp_rx_len == 0u);
    }

    printf("UDP 길 (작1): 대답을 받다가 서버가 멈추면 오류 2 (한 번도 못 받으면 3)\n");
    {
        ok("(이번 연결에서 대답 받음)", L.udp_heard);
        F.no_reply = true;
        const size_t k = u_line(ln, 5, 9, 21);
        lte_link_put(&L, ln, k);
        run(600);
        ok("연결 끊김(9) · 오류 2", L.done && L.res.data == LTE_D_LINK_LOST && L.res.link_err == 2u && !F.on);
        lte_result_encode(&L.res, b);
        ok("11 바이트: 데이터 9 · 오류 00 02", b[7] == 9 && b[8] == 0 && b[9] == 2);
        F.no_reply = false;
        L.done = false;
    }

    printf("UDP 길 (작3): +QIOPEN 결과는 150 s 까지 기다림 (TLS 는 60 s 그대로)\n");
    {
        fresh();
        gmudp_derive(u_key, &F.udp_keys);
        F.tls_no_urc = true;
        lte_link_cfg_udp(&L, "udp.example.com", 8092, U_EUI, u_key, 5);
        lte_udp_ctr_allow(&L, 100000u);
        lte_link_start(&L, now);
        for (int i = 0; i < 80 && L.state != LTE_S_TLS_WAIT; i++) { steps(1); }
        const uint32_t t0 = now;
        steps(100);
        ok("100 s 뒤에도 그대로 기다림 (한 번만 엶)", L.state == LTE_S_TLS_WAIT && F.udpopen_cmds == 1);
        for (int i = 0; i < 60 && L.state == LTE_S_TLS_WAIT; i++) { steps(1); }
        ok("150 s 가 지나면 닫고 쉬었다 다시 해 봄", now - t0 == LTE_UDP_OPEN_S && F.udpopen_cmds == 1 && L.state == LTE_S_TLS_CFG &&
           L.link_reopens == 1u && F.udpclose_cmds >= 1 && L.res.link_err == 2u);
        lte_stop(&L);
        run(120);
    }

    printf("UDP 길 (막1 · 앞서 넣음): 순번 한도를 안 늘리면 안 보냄\n");
    {
        fresh();
        gmudp_derive(u_key, &F.udp_keys);
        lte_link_cfg_udp(&L, "udp.example.com", 8092, U_EUI, u_key, 1000u);
        lte_link_start(&L, now);
        for (int i = 0; i < 80 && !lte_link_up(&L); i++) { steps(1); }
        const size_t k = u_line(ln, 5, 10, 21);
        lte_link_put(&L, ln, k);
        steps(3);
        ok("한도 = 시작값 → 줄은 칸에 · 아무것도 안 보냄 · 막힌 걸음 셈", lte_link_up(&L) && F.udp_sends == 0 && L.tx_len == k + 1u &&
           L.awaiting == 0u && L.udp_ctr_blocked > 0u && lte_udp_ctr_last(&L) == 1000u);
        lte_udp_ctr_allow(&L, 1002u);
        steps(3);
        ok("한도를 1002 로 → 순번 1001 로 보냄 · 대답 받음", F.udp_sends == 1 && L.udp_ctr_sent == 1001u && L.link_ok == 1u && L.tx_len == 0u);
        lte_link_put(&L, ln, k);
        steps(3);
        ok("다음은 1002", F.udp_sends == 2 && L.udp_ctr_sent == 1002u && L.tx_len == 0u);
        lte_udp_ctr_allow(&L, 900u);                /* 줄이는 것은 안 먹음 */
        lte_link_put(&L, ln, k);
        steps(3);
        ok("한도를 다 씀 → 다시 막힘 · 낮추려 해도 그대로", F.udp_sends == 2 && L.tx_len == k + 1u && L.udp_ctr_max == 1002u && lte_udp_ctr_last(&L) == 1002u);
        lte_udp_ctr_allow(&L, 1010u);
        steps(3);
        ok("늘리면 이어서 1003", F.udp_sends == 3 && L.udp_ctr_sent == 1003u && L.tx_len == 0u);
        lte_stop(&L);
        run(120);
    }

    printf("UDP 길 (고3): 데이터 연결 끊김(pdpdeact) → QICLOSE → QIDEACT → QIACT → 다시 엶\n");
    {
        udp_up();
        lte_set_line_cb(&L, on_line, &tag);
        const int so0 = F.udpopen_cmds, sd0 = F.qisde_cmds;
        F.cmd_log_len = 0;
        F.cmd_log[0] = '\0';
        const size_t k = u_line(ln, 5, 11, 21);
        lte_link_put(&L, ln, k);
        F.udp_lose = 1;                             /* 대답 기다리는 중에 끊김 */
        steps(1);
        fake_lte_pdpdeact(&F);
        steps(1);
        ok("소켓 닫고 AT+QIDEACT=1 보냄 · 대답 기다리는 중 (막지 않음)", L.state == LTE_S_DEACT_WAIT && L.deact_reopen && before("AT+QICLOSE=0", "AT+QIDEACT=1"));
        for (int i = 0; i < 30 && !lte_link_up(&L); i++) { steps(1); }
        ok("QIDEACT 뒤 QIACT=1 → QISDE → QIOPEN · 다시 열림 · 다시 엶 셈 1", lte_link_up(&L) && before("AT+QIDEACT=1", "AT+QIACT=1") &&
           before("AT+QIACT=1", "AT+QISDE=0") && before("AT+QISDE=0", "AT+QIOPEN=") && F.udpopen_cmds == so0 + 1 && F.qisde_cmds == sd0 + 1 &&
           L.link_reopens == 1u && L.res.data == LTE_D_LINK_UP);
        steps(3);
        ok("대답 못 받은 줄은 다시 보내 받음", L.tx_len == 0u && L.link_ok == 1u);
        lte_stop(&L);
        run(120);
    }
    printf("HTTPS 길 (고3): 같음 — QSSLCLOSE → QIDEACT → QIACT → QSSLOPEN\n");
    {
        fresh();
        lte_link_cfg(&L, "h.example.com", "/lte/t");
        lte_link_start(&L, now);
        run(60);
        F.cmd_log_len = 0;
        F.cmd_log[0] = '\0';
        fake_lte_pdpdeact(&F);
        for (int i = 0; i < 30 && (i == 0 || !lte_link_up(&L)); i++) { steps(1); }
        ok("차례대로 닫고 다시 열림 · 다시 엶 1 · 열기 2번째", lte_link_up(&L) && before("AT+QSSLCLOSE=0", "AT+QIDEACT=1") &&
           before("AT+QIDEACT=1", "AT+QIACT=1") && before("AT+QIACT=1", "AT+QSSLOPEN=") && F.sslopen_cmds == 2 && L.link_reopens == 1u &&
           F.qideact_cmds == 1);
        const char *hl = "8992A03278A79D8B,5,0200DD00000000000000000000F2000A0000000000";
        post_wait(hl, 4);
        ok("그 뒤 보내기 · 200", L.link_ok == 1u && L.tx_len == 0u);
        lte_stop(&L);
        run(120);
    }
    printf("고3 → 6차: QIDEACT 대답 줄을 잃음 · 오래 닫는 중 멈춤 · 그동안 꺼짐\n");
    for (int k = 0; k < 3; k++) {
        udp_up();
        F.deact_silent = k == 0;                    /* 6차: 대답 없음 = 그 줄을 잃음 (직렬 모듈은 대답을 꼭 함) */
        F.deact_delay = k == 0 ? 0u : 45u;          /* 멈춤 · 꺼짐은 닫는 중(45 s)에 */
        fake_lte_pdpdeact(&F);
        steps(1);
        ok("(QIDEACT 대답 기다림)", L.state == LTE_S_DEACT_WAIT && L.deact_reopen);
        if (k == 0) {
            for (int i = 0; i < 10 && !lte_link_up(&L); i++) { steps(1); }
            ok("대답 줄을 잃어도 구분 명령이 끝나면 닫힌 것 — 40 s 안 기다리고 다시 엶 · QIDEACT 대답은 '잃음'", lte_link_up(&L) &&
               L.res.data == LTE_D_LINK_UP && !L.deact_reopen && L.deact_res == LTE_ANS_LOST && F.qideact_cmds == 1);
            lte_stop(&L);
        } else if (k == 1) {
            steps(10);
            ok("(45 s 닫는 중 — 아직 기다림)", L.state == LTE_S_DEACT_WAIT);
            lte_stop(&L);
        } else {
            steps(10);
            F.off_at = now;
        }
        run(120);
        ok(k == 0 ? "그 뒤 멈춤 → 보고 연결 닫음(11)" : k == 1 ? "닫는 중 멈춤 → 데이터 '보고 연결 닫음'(11) · 결과 정상 (예전과 같음)" :
                    "닫는 중 꺼짐 → 데이터 '연결 끊김'(9) · '도중에 꺼짐' (예전과 같음)",
           L.done && (k == 2 ? (L.res.data == LTE_D_LINK_LOST && L.res.code == LTE_R_DROPPED) : (L.res.data == LTE_D_LINK_STOP && L.res.code == LTE_R_OK)));
        F.deact_silent = false;
        F.deact_delay = 0;
        L.done = false;
    }
    F.body_cb = NULL;
    srv_body = NULL;
    lte_set_line_cb(&L, NULL, NULL);
}

/* ---------- 12/7 2차 검수 L1 · L2 · L3 · L4 ---------- */

/* 보고 연결 켜기 (열릴 때까지는 안 돌림): https 면 HTTPS 길, 아니면 UDP 길 */
static void link_begin(int https)
{
    fresh();
    for (int i = 0; i < 32; i++) {
        u_key[i] = (uint8_t)(0x11 + i * 5);
    }
    if (https) {
        lte_link_cfg(&L, "h.example.com", "/lte/t");
    } else {
        gmudp_derive(u_key, &F.udp_keys);
        lte_link_cfg_udp(&L, "udp.example.com", 8092, U_EUI, u_key, 5);
        lte_udp_ctr_allow(&L, 100000u);
    }
}

static void log_clear(void)
{
    F.cmd_log_len = 0;
    F.cmd_log[0] = '\0';
}

static int opens(int https) { return https ? F.sslopen_cmds : F.udpopen_cmds; }

static void test_r2(void)
{
    char ln[600];
    uint8_t b[LTE_RESULT_LEN];
    const char *hl = "8992A03278A79D8B,5,0200DD00000000000000000000F2000A0000000000";

    for (int https = 0; https < 2; https++) {
        const char *nm = https ? "HTTPS" : "UDP";
        const char *cl = https ? "AT+QSSLCLOSE=0" : "AT+QICLOSE=0";
        const char *op = https ? "AT+QSSLOPEN=" : "AT+QIOPEN=";

        printf("%s 길 (2차 L1): 한 번 못 열고 쉬는 중에 pdpdeact → 연결부터 다시 엶\n", nm);
        link_begin(https);
        if (https) {
            F.tls_fail_first = 1;
        } else {
            F.udp_fail_first = 1;
        }
        lte_link_start(&L, now);
        for (int i = 0; i < 120 && !(L.state == LTE_S_TLS_CFG && L.open_fails == 1u); i++) { steps(1); }
        ok("(한 번 못 열고 쉬는 중)", L.state == LTE_S_TLS_CFG && L.open_fails == 1u);
        log_clear();
        fake_lte_pdpdeact(&F);
        for (int i = 0; i < 60 && !lte_link_up(&L); i++) { steps(1); }
        ok("소켓 닫기 → QIDEACT → QIACT → 열기 · 다시 열림 · 못 연 셈 2 (끊김도 하나로 셈) · 다시 엶 2", lte_link_up(&L) &&
           F.qideact_cmds == 1 && before(cl, "AT+QIDEACT=1") && before("AT+QIDEACT=1", "AT+QIACT=1") && before("AT+QIACT=1", op) &&
           opens(https) == 2 && L.open_fails == 2u && L.link_reopens == 2u && L.res.data == LTE_D_LINK_UP);
        lte_stop(&L);
        run(120);

        printf("%s 길 (2차 L1): 설정 명령(%s) 대답을 기다리는 중에 pdpdeact\n", nm, https ? "QSSLCFG sni" : "QISDE");
        link_begin(https);
        F.pdpdeact_cmd = https ? "AT+QSSLCFG=\"sni\"" : "AT+QISDE";
        F.pdpdeact_n = 1;
        lte_link_start(&L, now);
        for (int i = 0; i < 80 && L.state != LTE_S_DEACT_WAIT && !lte_link_up(&L); i++) { steps(1); }
        ok("열기 명령은 안 보내고 바로 닫으러 감 (실패 셈 1)", L.state == LTE_S_DEACT_WAIT && L.deact_reopen && opens(https) == 0 &&
           L.open_fails == 1u && F.qideact_cmds == 1);
        for (int i = 0; i < 40 && !lte_link_up(&L); i++) { steps(1); }
        ok("다시 열림 · 열기 1번 · 다시 엶 1", lte_link_up(&L) && opens(https) == 1 && L.link_reopens == 1u && F.qideact_cmds == 1);
        post_wait(hl, 4);
        ok("그 뒤 보내기 · 받음", L.link_ok == 1u && L.tx_len == 0u);
        lte_stop(&L);
        run(120);

        for (int order = 0; order < 2; order++) {
            printf("%s 길 (2차 L1): 열기 오류 565 와 pdpdeact 가 한 번에 옴 (%s)\n", nm, order == 0 ? "오류가 먼저" : "알림이 먼저");
            link_begin(https);
            lte_link_start(&L, now);
            for (int i = 0; i < 80 && L.state != LTE_S_TLS_WAIT; i++) { steps(1); }
            if (https) {
                F.tls_urc_at = 0;
            } else {
                F.udp_urc_at = 0;
            }
            F.act_open = false;
            F.pdp_dead = true;
            const char *er = https ? "\r\n+QSSLOPEN: 0,565\r\n" : "\r\n+QIOPEN: 0,565\r\n";
            const char *pd = "\r\n+QIURC: \"pdpdeact\",1\r\n";
            fake_lte_urc(&F, order == 0 ? er : pd);
            fake_lte_urc(&F, order == 0 ? pd : er);
            log_clear();
            steps(1);
            ok("소켓만 다시 열지 않고 QIDEACT (실패 셈 1)", L.state == LTE_S_DEACT_WAIT && F.qideact_cmds == 1 && L.open_fails == 1u &&
               before(cl, "AT+QIDEACT=1"));
            for (int i = 0; i < 40 && !lte_link_up(&L); i++) { steps(1); }
            ok("QIACT 다시 → 열림 · 열기 2번", lte_link_up(&L) && before("AT+QIDEACT=1", "AT+QIACT=1") && opens(https) == 2 && F.qideact_cmds == 1);
            lte_stop(&L);
            run(120);
        }

        printf("%s 길 (2차 L1): 보내기 대답을 기다리는 중에 pdpdeact · 보내기 실패\n", nm);
        link_begin(https);
        lte_link_start(&L, now);
        for (int i = 0; i < 80 && !lte_link_up(&L); i++) { steps(1); }
        F.pdpdeact_cmd = https ? "AT+QSSLSEND" : "AT+QISEND";
        F.pdpdeact_n = 1;
        log_clear();
        size_t k = https ? strlen(hl) : u_line(ln, 5, 12, 21);
        lte_link_put(&L, https ? hl : ln, k);
        steps(1);
        ok("보내기 실패를 못 연 것으로 안 셈 · 소켓 닫고 QIDEACT", L.state == LTE_S_DEACT_WAIT && L.open_fails == 0u && F.qideact_cmds == 1 &&
           before(cl, "AT+QIDEACT=1") && L.res.link_err == 0u);
        for (int i = 0; i < 40 && !lte_link_up(&L); i++) { steps(1); }
        steps(3);
        ok("다시 열림 · 못 보낸 줄을 보내 받음 · 다시 엶 1", lte_link_up(&L) && before("AT+QIDEACT=1", "AT+QIACT=1") && L.link_ok == 1u &&
           L.tx_len == 0u && L.link_reopens == 1u && opens(https) == 2);
        lte_stop(&L);
        run(120);

        printf("%s 길 (2차 L2): 열 때마다 pdpdeact — 한도(5번)에서 끔\n", nm);
        link_begin(https);
        F.pdpdeact_cmd = https ? "AT+QSSLOPEN" : "AT+QIOPEN";
        F.pdpdeact_n = 100;
        lte_link_start(&L, now);
        const uint32_t t0 = now;
        run(900);
        printf("       (%u s · 열기 %d · QIDEACT %d · 다시 엶 %u)\n", (unsigned)(now - t0), opens(https), F.qideact_cmds, (unsigned)L.link_reopens);
        ok("'TLS 못 엶'(8) · 오류 4 · 열기 5번 · QIDEACT 5번(다시 4 + 끝 1) · 꺼짐 · 결과 정상", L.done && L.res.data == LTE_D_TLS_FAIL &&
           L.res.link_err == 4u && opens(https) == 5 && F.qideact_cmds == 5 && !F.on && L.res.code == LTE_R_OK && L.res.link_reopens == 5u);
        lte_result_encode(&L.res, b);
        ok("11 바이트: 데이터 8 · 오류 00 04", b[7] == 8 && b[8] == 0 && b[9] == 4);
        L.done = false;

        printf("%s 길 (2차 L2): 열렸던 뒤 끊기고 다시 열 때마다 pdpdeact — 한도에서 '연결 끊김'(9)\n", nm);
        link_begin(https);
        lte_link_start(&L, now);
        for (int i = 0; i < 80 && !lte_link_up(&L); i++) { steps(1); }
        F.pdpdeact_cmd = https ? "AT+QSSLOPEN" : "AT+QIOPEN";
        F.pdpdeact_n = 100;
        fake_lte_pdpdeact(&F);
        run(900);
        ok("'연결 끊김'(9) · 오류 4 · 열기 1 + 5번 · 꺼짐", L.done && L.res.data == LTE_D_LINK_LOST && L.res.link_err == 4u &&
           opens(https) == 6 && !F.on);
        L.done = false;
        F.pdpdeact_n = 0;
    }

    printf("2차 L2: 처음 열기 전 pdpdeact 로 다시 여는 중 멈춤 · 꺼짐 → 여는 중과 같은 결과\n");
    for (int k = 0; k < 4; k++) {
        link_begin(0);
        F.pdpdeact_cmd = "AT+QISDE";
        F.pdpdeact_n = 1;
        F.deact_delay = k < 2 ? 45u : 0u;           /* 6차: QIDEACT 가 오래 걸림 (예전: 대답 없음 — 이젠 줄 잃기라 구분 명령이 바로 끝냄) */
        lte_link_start(&L, now);
        for (int i = 0; i < 80 && L.state != LTE_S_DEACT_WAIT; i++) { steps(1); }
        if (k >= 2) {
            F.act_delay = 100;
            for (int i = 0; i < 10 && L.state != LTE_S_ACT_WAIT; i++) { steps(1); }
        }
        const lte_state_t st = L.state;
        if (k % 2 == 0) {
            lte_stop(&L);
        } else {
            F.off_at = now;
        }
        run(120);
        printf("       (멈춘 단계 %d · code %d · data %d)\n", (int)st, (int)L.res.code, (int)L.res.data);
        ok(k == 0 ? "QIDEACT 기다리는 중 멈춤 → '보고 연결 닫음'(11) · 결과 정상" : k == 1 ? "QIDEACT 기다리는 중 꺼짐 → 'TLS 못 엶'(8) · '도중에 꺼짐'" :
           k == 2 ? "QIACT 기다리는 중 멈춤 → 11 · 결과 정상 (전엔 '중간에 멈춤')" : "QIACT 기다리는 중 꺼짐 → 8 · '도중에 꺼짐' (전엔 데이터 '안 함')",
           st == (k < 2 ? LTE_S_DEACT_WAIT : LTE_S_ACT_WAIT) && L.done &&
           (k % 2 == 0 ? (L.res.data == LTE_D_LINK_STOP && L.res.code == LTE_R_OK) : (L.res.data == LTE_D_TLS_FAIL && L.res.code == LTE_R_DROPPED)));
        L.done = false;
    }

    printf("UDP 길 (3차 L3): 조각 0 뒤 조각 7개가 1 s · 2 s 늦게 한꺼번에 옴 — 전엔 한 걸음에 읽기 3번이라 조각이 모듈에 남은 채 셈했음\n");
    {
        int tag = 7;
        char ln2[600];
        udp_up();
        lte_set_line_cb(&L, on_line, &tag);
        F.body_cb = body_f16;
        F.udp_part_max = 218;                       /* 조각 8개 (조각마다 F 줄 2개) */
        const size_t k = u_line(ln, 7, 1, 8), k2 = u_line(ln2, 1, 2, 34);
        for (uint32_t d = 1; d <= 2; d++) {
            const uint32_t ok0 = L.link_ok, bad0 = L.udp_bad, re0 = L.link_reopens;
            const int s0 = F.udp_sends;
            F.udp_rest_delay = d;
            got_n = 0;
            lte_link_put(&L, ln, k);
            steps(1);
            lte_link_put(&L, ln2, k2);
            steps(1);                               /* 조각 0 */
            steps((int)d - 1);
            ok(d == 1 ? "1 s: 조각 0 만 받음(2줄) · 아직 안 셈 · 다음 패킷 안 보냄" : "2 s: 1 s 뒤에도 조각 0 만 · 기다림",
               F.udp_parts_last == 8 && got_n == 2 && L.link_ok == ok0 && L.awaiting == 1u && F.udp_sends == s0 + 1);
            steps(1);
            ok(d == 1 ? "1 s: 나머지 7개가 온 걸음에 다 읽음 → 16줄 다 · 셈 · 다음 패킷 · 버린 것 없음" :
                        "2 s: 첫 조각 뒤 2 s 걸음에 7개를 다 읽음 (모듈에 안 남김) → 16줄 다 · 셈 · 다음 패킷 · 버린 것 없음",
               f_got(0, 16) && L.link_ok == ok0 + 1u && F.udp_sends == s0 + 2 && L.udp_bad == bad0 && F.udp_q_n == 0);
            steps(3);
            ok("다음 대답도 받음 · 칸 비움 · 다시 열지 않음 · 늦게 읽혀 버린 조각 없음", L.link_ok == ok0 + 2u && L.tx_len == 0u && L.link_reopens == re0 &&
               L.udp_bad == bad0);
        }
        F.udp_rest_delay = 0;

        printf("UDP 길 (3차 L3): 조각 0 뒤 QIRD 가 계속 대답을 안 함 — 조각 기다림은 2 + 3 s 에서 끝남 · 한 걸음 읽기는 9 s 안\n");
        {
            const uint32_t ok0 = L.link_ok, re0 = L.link_reopens;
            const int s0 = F.udp_sends;
            uint32_t ms_max = 0;
            F.udp_rest_delay = 1;
            got_n = 0;
            lte_link_put(&L, ln, k);
            steps(1);
            lte_link_put(&L, ln2, k2);
            steps(1);                               /* 조각 0 */
            F.udp_rd_silent = 1000;
            const uint32_t t_part = now;
            while (L.link_ok == ok0 && now - t_part < 10u) {
                const uint32_t m0 = F.ms;
                steps(1);
                if (L.link_ok == ok0 && F.ms - m0 > ms_max) {
                    ms_max = F.ms - m0;
                }
            }
            printf("       (셈한 때 첫 조각 뒤 %u s · 한 걸음 읽기 최대 %u ms)\n", (unsigned)(now - t_part), (unsigned)ms_max);
            ok("2 s 엔 모듈에 남은 것이 있어 더 기다리고 5 s 에 받은 것(조각 0)만으로 셈 · 다음 패킷 · 다시 열지 않음",
               now - t_part == LTE_UDP_PART_WAIT_S + LTE_UDP_PART_MORE_S && L.link_ok == ok0 + 1u && got_n == 2 && F.udp_sends == s0 + 2 &&
               L.link_reopens == re0 && lte_link_up(&L));
            ok("대답 없는 QIRD 가 이어져도 한 걸음 읽기는 9 s 안 (워치독 30 s)", ms_max > 0u && ms_max <= 9000u);
            F.udp_rd_silent = 0;
            steps(3);
            ok("QIRD 가 살아나면 남은 옛 조각은 버리고 다음 대답 받음", L.link_ok == ok0 + 2u && L.tx_len == 0u && L.link_reopens == re0);
            F.udp_rest_delay = 0;
        }
        F.udp_part_max = 0;

        printf("UDP 길 (2차 L3): QIRD 가 대답을 안 함 · QIRD 대답 앞에 늦은 OK\n");
        for (int v = 0; v < 2; v++) {
            const uint32_t okv = L.link_ok, rev = L.link_reopens, badv = L.udp_bad;
            if (v == 0) {
                F.udp_rd_silent = 1;
            } else {
                F.udp_rd_stray_ok = true;
            }
            F.body_cb = NULL;
            lte_link_put(&L, ln, k);
            steps(2);
            ok(v == 0 ? "대답 없는 읽기 뒤 rx_pending 을 다시 켜 바로 다시 읽음 → 같은 걸음에 받음 (8 s 안 기다림)" :
                        "늦은 OK 는 넘기고 +QIRD 를 기다려 받음 (암호문을 줄로 버리지 않음)",
               L.link_ok == okv + 1u && L.link_reopens == rev && L.udp_bad == badv && L.tx_len == 0u && L.awaiting == 0u);
        }
        lte_set_line_cb(&L, NULL, NULL);
        lte_stop(&L);
        run(120);
    }

    for (int https = 0; https < 2; https++) {
        printf("%s 길 (2차 L4): 가짜 모듈 — AT+QIDEACT 는 그 위 소켓도 닫음\n", https ? "HTTPS" : "UDP");
        link_begin(https);
        lte_link_start(&L, now);
        for (int i = 0; i < 80 && !lte_link_up(&L); i++) { steps(1); }
        ok("(열림)", lte_link_up(&L) && (https ? F.tls_open : F.udp_open));
        ok("QIDEACT → 연결 · 소켓 닫힘", lte_cmd(&L, "AT+QIDEACT=1", NULL, NULL, 0, LTE_CMD_MS) == 0 && !F.act_open && !F.udp_open && !F.tls_open);
        lte_stop(&L);
        run(120);

        printf("%s 길 (2차 L4 → 6차): 소켓 닫기가 한도를 넘겨 늦은 OK 가 QIDEACT 무렵에 옴 → 그 OK 를 QIDEACT 대답으로 안 셈\n", https ? "HTTPS" : "UDP");
        link_begin(https);
        lte_link_start(&L, now);
        for (int i = 0; i < 80 && !lte_link_up(&L); i++) { steps(1); }
        F.close_ms = (https ? LTE_CMD_MS : LTE_UDP_CLOSE_MS) + 2000u;
        F.deact_delay = 3;
        F.early = 0;
        log_clear();
        const int qa0 = F.qiact_cmds;
        fake_lte_pdpdeact(&F);
        steps(1);
        ok("(QIDEACT 대답 기다림)", L.state == LTE_S_DEACT_WAIT && L.deact_reopen);
        steps(2);
        ok("늦은 OK 가 와도 QIDEACT 가 끝나기 전엔 AT+QIACT? · AT+QIACT=1 안 보냄 (구분 명령만)", L.state == LTE_S_DEACT_WAIT &&
           strstr(F.cmd_log, "AT+QIACT") == NULL && strstr(F.cmd_log, "AT+CGMI") != NULL);
        for (int i = 0; i < 40 && !lte_link_up(&L); i++) { steps(1); }
        ok("QIDEACT 가 끝난 뒤 QIACT → 다시 열림 · '연결 못 엶'(3)으로 안 끝남 · QIDEACT 대답을 앎", lte_link_up(&L) && before("AT+QIDEACT=1", "AT+QIACT=1") &&
           F.qideact_cmds == 1 && L.link_reopens == 1u && L.res.data == LTE_D_LINK_UP && F.qiact_cmds == qa0 + 1 && F.qiact_errs == 0 &&
           F.early == 0 && L.deact_res == LTE_ANS_OK);
        F.deact_delay = 0;
        F.close_ms = 0;
        lte_stop(&L);
        run(120);

        for (int how = 0; how < 2; how++) {
            printf("%s 길 (3차 L4 → 6차): 앞 걸음 소켓 닫기(%s)가 한도를 넘기고 그 늦은 OK 가 pdp_reopen 의 닫기 대답 자리에 옴\n", https ? "HTTPS" : "UDP",
                   how == 0 ? "못 열어 다시 — link_retry" : "다 답한 뒤 서버가 닫음");
            link_begin(https);
            if (how == 0) {
                if (https) {
                    F.tls_fail_first = 1;
                } else {
                    F.udp_fail_first = 1;
                }
            }
            lte_link_start(&L, now);
            if (how == 0) {
                for (int i = 0; i < 80 && L.state != LTE_S_TLS_WAIT; i++) { steps(1); }
                F.close_ms = (https ? LTE_CMD_MS : LTE_UDP_CLOSE_MS) + 2000u;   /* link_retry 의 닫기가 시간을 넘김 */
                for (int i = 0; i < 30 && !(L.state == LTE_S_TLS_CFG && L.open_fails == 1u); i++) { steps(1); }
            } else {
                for (int i = 0; i < 80 && !lte_link_up(&L); i++) { steps(1); }
                F.close_ms = (https ? LTE_CMD_MS : LTE_UDP_CLOSE_MS) + 2000u;
                if (https) {
                    F.tls_open = false;
                    fake_lte_urc(&F, "\r\n+QSSLURC: \"closed\",0\r\n");
                } else {
                    F.udp_open = false;
                    fake_lte_urc(&F, "\r\n+QIURC: \"closed\",0\r\n");
                }
                steps(1);
            }
            ok("(닫기가 시간을 넘긴 채 다시 열 준비 · 모듈은 아직 닫는 중)", L.state == LTE_S_TLS_CFG && F.run != 0);
            F.deact_delay = 3;
            F.early = 0;
            log_clear();
            const int qa0 = F.qiact_cmds;
            fake_lte_pdpdeact(&F);
            for (int i = 0; i < 3 && L.state != LTE_S_DEACT_WAIT; i++) { steps(1); }
            ok("(pdpdeact → 소켓 닫기 · QIDEACT · 구분 명령 → 기다림 — QIDEACT 대답은 셈 자리로, 6차 3)", L.state == LTE_S_DEACT_WAIT &&
               before(https ? "AT+QSSLCLOSE=0" : "AT+QICLOSE=0", "AT+QIDEACT=1") && before("AT+QIDEACT=1", "AT+CGMI"));
            steps(2);
            ok("늦은 OK 들을 QIDEACT 대답으로 안 믿음: QIDEACT 가 끝나기 전엔 AT+QIACT? · AT+QIACT=1 안 보냄", L.state == LTE_S_DEACT_WAIT &&
               strstr(F.cmd_log, "AT+QIACT") == NULL && F.qiact_cmds == qa0);
            for (int i = 0; i < 40 && !lte_link_up(&L); i++) { steps(1); }
            ok("QIDEACT 가 끝난 뒤 QIACT=1 (ERROR 없음) → 다시 열림 · '연결 못 엶'(3)으로 안 끝남 · QIDEACT 대답을 앎", lte_link_up(&L) &&
               before("AT+QIDEACT=1", "AT+CGMI") && before("AT+QIDEACT=1", "AT+QIACT=1") &&
               F.qiact_cmds == qa0 + 1 && F.qiact_errs == 0 && F.qideact_cmds == 1 && L.res.data == LTE_D_LINK_UP && L.res.code == LTE_R_OK &&
               F.early == 0 && L.deact_res == LTE_ANS_OK);
            post_wait(https ? hl : ln, 0);
            if (!https) {
                const size_t k = u_line(ln, 5, 13, 21);
                lte_link_put(&L, ln, k);
            }
            steps(4);
            ok("그 뒤 보내기 · 받음", L.link_ok >= 1u && L.tx_len == 0u);
            F.deact_delay = 0;
            F.close_ms = 0;
            lte_stop(&L);
            run(120);
        }
    }

    for (int https = 0; https < 2; https++) {
        const char *nm = https ? "HTTPS" : "UDP";
        for (int v = 0; v < 3; v++) {
            printf("%s 길 (3차 L2): 열 때마다 열기 OK 뒤 · 결과 알림 전에 pdpdeact (%s)\n", nm,
                   v == 0 ? "처음부터" : v == 1 ? "열렸던 뒤 끊김" : "열림 결과가 알림 바로 뒤 같은 걸음에 옴");
            link_begin(https);
            if (v == 2) {
                F.tls_delay = 0;
            }
            lte_link_start(&L, now);
            if (v == 1) {
                for (int i = 0; i < 80 && !lte_link_up(&L); i++) { steps(1); }
                ok("(열림)", lte_link_up(&L));
            }
            F.pdpdeact_after_open = true;
            if (v == 1) {
                fake_lte_pdpdeact(&F);
            }
            const uint32_t t0 = now;
            run(900);
            printf("       (%u s · 열기 %d · QIDEACT %d · 다시 엶 %u)\n", (unsigned)(now - t0), opens(https), F.qideact_cmds, (unsigned)L.link_reopens);
            ok(v == 1 ? "한도(5번)에서 '연결 끊김'(9) · 오류 4 · 열기 1 + 5번 · 꺼짐" : "한도(5번)에서 'TLS 못 엶'(8) · 오류 4 · 열기 5번 · 꺼짐 (전엔 끝없이 되풀이)",
               L.done && L.res.data == (v == 1 ? LTE_D_LINK_LOST : LTE_D_TLS_FAIL) && L.res.link_err == 4u && opens(https) == (v == 1 ? 6 : 5) &&
               !F.on && L.res.code == LTE_R_OK && now - t0 < 900u);
            lte_result_encode(&L.res, b);
            ok("11 바이트: 오류 00 04", b[7] == (v == 1 ? 9 : 8) && b[8] == 0 && b[9] == 4);
            L.done = false;
        }
    }
}

/* ---------- 12/7 6차: 직렬 모듈 · 대답 셈 · 구분 명령 ----------
 * 가짜 모듈이 직렬(명령 차례대로 하나씩, 오래 걸리는 명령 뒤 명령은 기다림)이라 엉뚱한 OK · ERROR 는 시간을 넘긴 명령의 늦은 대답뿐.
 * 4 · 5차 시험(빈 OK · 빈 ERROR 를 아무 데나 끼움)은 실제로 생길 수 있는 차례(늦은 대답 · 줄 잃기)로 바꿔 같은 뜻을 봄 */

static uint32_t sx_worst;               /* 걸음 하나가 io.ms 로 기다린 최대 (ms) — 워치독 30 s 안이어야 */
static void sx_steps(int n)
{
    for (int i = 0; i < n; i++) {
        now++;
        const uint32_t m0 = F.ms;
        lte_step(&L, now);
        if (F.ms - m0 > sx_worst) {
            sx_worst = F.ms - m0;
        }
    }
}

typedef struct {
    const char *what;
    int https;
    uint32_t deact_s;                   /* AT+QIDEACT=1 이 끝나는 데 걸리는 초 */
    bool hide;                          /* 끊긴 연결이 AT+QIACT? 에 안 보임 */
    int busy;                           /* 처음 이만큼의 QIDEACT 는 못 닫고 ERROR */
    uint32_t close_ms;                  /* 소켓 닫기 대답까지 ms (드라이버 한도 1 s · 10 s 를 넘기면 늦은 대답) */
    bool prev_close;                    /* pdpdeact 앞 걸음에 소켓 닫기(못 열어 다시 — link_retry)가 시간을 넘김 */
    const char *slow_cmd;               /* 그 밖에 시간을 넘기는 명령 (늦은 대답) */
    uint32_t slow_ms;
    int slow_n;
    bool slow_err;
    const char *slow_after;             /* 있으면 그 명령 뒤부터 늦음 (6차 3) */
    uint32_t act_ms;                    /* AT+QIACT=1 OK 까지 ms (0 = 3 s) */
    uint32_t act_err_s, act_err_ms;     /* 닫힌 뒤 이 초 안 AT+QIACT=1 은 ERROR (그 ERROR 까지 ms) */
    const char *lose_cmd;               /* 줄 잃기: 그 명령의 lose_occ 번째 대답의 lose_line 번째 줄 */
    int lose_occ, lose_line;
    const char *lose_after;             /* 있으면 그 명령 뒤부터 셈 (6차 2) */
    const char *lose2_cmd, *lose2_after;   /* 둘째 잃는 줄 (6차 2 — 검수 F1 · F2 · F3: 줄 둘) */
    int lose2_occ, lose2_line;
    bool opt;                           /* 그 줄이 이 길엔 없을 수 있음 (예: AT+QIACT=1 이 빨리 답해 그 뒤 구분 명령이 없음) — 못 잃어도 됨 */
    const char *urc;                    /* 대답마다 끝 줄 앞에 끼울 알림 */
    void (*pre)(int https);             /* 열린 뒤 pdpdeact 앞에 할 일 (검수 S3 · S4: 시간을 넘긴 명령 · 대답을 안 읽은 send_only 를 남김) */
    uint32_t pd2_s;                     /* 첫 pdpdeact 뒤 이 초에 pdpdeact 를 또 (다시 여는 중일 때만 — 검수 둘째 pdpdeact, 0 = 안 함) */
    int want_deact;                     /* AT+QIDEACT=1 수 (0 = 안 봄) */
    int want_reopens;                   /* 다시 엶 수 (0 = 안 봄) */
    bool again;                         /* 열린 뒤 pdpdeact 를 한 번 더 (흠 없이) — 줄 둘을 잃어 남은 꼬리(잃었는지 하는 중인지 모름)가 다음 다시 열기에서 풀림 */
    int fb;                             /* 설계상 못 살림 — 0 아님: 그 데이터 결과(lte_data_t)로 끝나야 함 */
    int pd_line;                        /* 7차: 첫 pdpdeact 뒤 모듈 대답 줄 이 번째(1 부터) 앞에 진짜 pdpdeact 를 또 (0 = 안 함) */
    int cgmi_ml;                        /* 7차: 첫 pdpdeact 뒤 이만큼의 AT+CGMI 는 표시 줄을 잃음 (OK 만 옴) */
    bool dl;                            /* 7차: QIDEACT 대답을 '잃음'으로 알아도 됨 (꼬리 OK 를 셈 자리로 먹어 셈이 밀렸을 수 있음) */
} sx_t;

static int sx_na;                       /* 잃을 줄이 그 길에 없어 못 잃은 경우 (opt) */
static int sx_pre_opens;                /* pre 가 보낸 열기 명령이 아직 모듈 차례에 남음 (pdpdeact 뒤에 처리돼 열기 수에 들어감) */

static const char *sx_close(int https);
static int sx_cases, sx_fb_cases;
static int32_t sx_up_max;               /* 닫기가 끝난 뒤 열릴 때까지 최대 (초) */

/* 열린 보고 연결에 pdpdeact → 다시 열기를 끝까지 돌림 */
static void sx_case(const sx_t *c)
{
    char ln[600];
    const char *hl = "8992A03278A79D8B,5,0200DD00000000000000000000F2000A0000000000";
    const int https = c->https;
    sx_cases++;
    printf("%s 길 (6차): %s — QIDEACT %u s%s%s · 닫기 %u ms%s%s%s%s · QIACT=1 %u ms · 닫힌 뒤 ERROR %u s(%u ms) · 잃음 %s%s%s#%d[%d]%s%s%s%s%s",
           https ? "HTTPS" : "UDP", c->what, (unsigned)c->deact_s, c->hide ? " · 안 보임" : "", c->busy ? " · 바빠서 ERROR" : "",
           (unsigned)c->close_ms, c->prev_close ? " · 앞 걸음 닫기 늦음" : "", c->slow_cmd ? " · 늦은 " : "", c->slow_cmd ? c->slow_cmd : "",
           c->slow_err ? "(ERROR)" : "", (unsigned)c->act_ms, (unsigned)c->act_err_s, (unsigned)c->act_err_ms, c->lose_cmd ? c->lose_cmd : "-",
           c->lose_after ? "/뒤 " : "", c->lose_after ? c->lose_after : "", c->lose_occ, c->lose_line, c->lose2_cmd ? " + " : "",
           c->lose2_cmd ? c->lose2_cmd : "", c->lose2_after ? "/뒤 " : "", c->lose2_after ? c->lose2_after : "", c->urc ? " · 알림 끼움" : "");
    if (c->lose2_cmd != NULL) {
        printf("#%d[%d]", c->lose2_occ, c->lose2_line);
    }
    printf("%s\n", c->pd2_s ? " · 둘째 pdpdeact" : "");
    link_begin(https);
    sx_worst = 0;
    if (c->prev_close) {
        if (https) {
            F.tls_fail_first = 1;
        } else {
            F.udp_fail_first = 1;
        }
    }
    lte_link_start(&L, now);
    if (c->prev_close) {
        for (int i = 0; i < 80 && L.state != LTE_S_TLS_WAIT; i++) { sx_steps(1); }
        F.close_ms = (https ? LTE_CMD_MS : LTE_UDP_CLOSE_MS) + 2000u;   /* link_retry 의 닫기가 시간을 넘김 */
        for (int i = 0; i < 30 && !(L.state == LTE_S_TLS_CFG && L.open_fails == 1u); i++) { sx_steps(1); }
        ok("(한 번 못 열고 닫기가 시간을 넘긴 채 쉬는 중)", L.state == LTE_S_TLS_CFG && L.open_fails == 1u && F.run != 0);
    } else {
        for (int i = 0; i < 80 && !lte_link_up(&L); i++) { sx_steps(1); }
        ok("(열림)", lte_link_up(&L));
    }
    sx_pre_opens = 0;
    if (c->pre != NULL) {
        c->pre(https);
    }
    F.deact_delay = c->deact_s;
    F.deact_hide = c->hide;
    F.deact_busy = c->busy;
    if (!c->prev_close || c->close_ms > 0u) {
        F.close_ms = c->close_ms;
    }
    F.slow_cmd = c->slow_cmd;
    F.slow_ms = c->slow_ms;
    F.slow_n = c->slow_n;
    F.slow_err = c->slow_err;
    F.slow_after = c->slow_after;
    F.slow_armed = false;
    F.act_ms = c->act_ms;
    F.act_err_s = c->act_err_s;
    F.act_err_ms = c->act_err_ms;
    F.lose_cmd = c->lose_cmd;
    F.lose_occ = c->lose_occ;
    F.lose_line = c->lose_line;
    F.lose_seen = F.lost = 0;
    F.lose_after = c->lose_after;
    F.lose2_cmd = c->lose2_cmd;
    F.lose2_after = c->lose2_after;
    F.lose2_occ = c->lose2_occ;
    F.lose2_line = c->lose2_line;
    F.lose2_seen = 0;
    F.lose_armed = F.lose2_armed = false;
    F.urc_mid = c->urc;
    F.urc_given = F.early = 0;
    log_clear();
    const int a0 = F.act_oks, oe0 = F.act_open_errs, o0 = opens(https), d0 = F.qideact_cmds, q0 = F.qiact_cmds, e0 = F.qiact_errs;
    const uint32_t t0 = now, ok0 = L.link_ok, re0 = L.link_reopens;
    fake_lte_pdpdeact(&F);
    F.pdp_line = c->pd_line;
    F.cgmi_mark_lose = c->cgmi_ml;
    sx_steps(1);
    ok("(pdpdeact → 닫으러 감)", !lte_link_up(&L));
    bool pd2_hit = false;
    int pd2_log = 0;
    for (int i = 0; i < 600 && !(lte_link_up(&L) && (c->pd2_s == 0u || now - t0 > c->pd2_s)) && !L.done; i++) {   /* 600: 둘째 pdpdeact · QIACT=1 139 s 두 번 (6차 3) */
        if (c->pd2_s != 0u && now - t0 == c->pd2_s && (L.state == LTE_S_DEACT_WAIT || L.state == LTE_S_APN || L.state == LTE_S_ACT_WAIT)) {
            pd2_hit = true;
            pd2_log = F.cmd_log_len;
            fake_lte_pdpdeact(&F);
        }
        sx_steps(1);
    }
    const int32_t up_after = (int32_t)(now - F.deact_done_t);
    printf("       (%u s · 닫힘 뒤 %d s · QIACT=1 %d 번(열림 %d · ERROR %d · 열린 데 %d) · QIDEACT %d · 열기 %d · 구분 명령 %d · 잃은 줄 %d · 알림 %d · 닫기 전 명령 %d · QIDEACT 대답 %u · 걸음 최악 %u ms · 데이터 %u)\n",
           (unsigned)(now - t0), (int)up_after, F.qiact_cmds - q0, F.act_oks - a0, F.qiact_errs, F.act_open_errs - oe0, F.qideact_cmds - d0,
           opens(https) - o0, F.cgmi_cmds, F.lost, F.urc_given, F.early, (unsigned)L.deact_res, (unsigned)sx_worst, (unsigned)L.res.data);
    const int nl = (c->lose_cmd != NULL) + (c->lose2_cmd != NULL);
    if (c->opt && F.lost < nl + c->cgmi_ml) {
        sx_na++;
    } else if (nl > 0 || c->cgmi_ml > 0) {
        ok(nl + c->cgmi_ml == 1 ? "그 줄을 정말 잃음 (시험이 그 자리를 건드림)" : "그 줄들을 정말 잃음", F.lost == nl + c->cgmi_ml);
    }
    if (c->pd_line > 0) {
        ok("진짜 pdpdeact 를 그 줄 앞에 끼움", F.pdp_line == 0);
    }
    if (c->pd2_s != 0u) {
        ok("둘째 pdpdeact 가 다시 여는 중(닫기 · 열기)에 옴", pd2_hit);
        const char *pd = strstr(F.cmd_log + pd2_log, "AT+QIDEACT=1"), *pa = strstr(F.cmd_log + pd2_log, "AT+QIACT=1");
        if (c->want_reopens != 1) {             /* 닫는 중 온 알림(그 닫기가 닫음)은 빼고 */
            ok("그 뒤 AT+QIACT=1 은 AT+QIDEACT=1 뒤에만", pa == NULL || (pd != NULL && pd < pa));
        }
    }
    if (c->urc != NULL) {
        ok("알림을 대답 사이에 끼움", F.urc_given > 0);
    }
    if (c->slow_cmd != NULL) {
        ok("늦은 대답을 만듦 (시간을 넘긴 명령이 있음)", F.slow_n < c->slow_n);
    }
    ok("닫기(QIDEACT)가 끝나기 전엔 연결을 묻거나 믿지 않음 (그동안 구분 명령만)", F.early == 0);
    ok("걸음 하나 최악 30 s 안 (워치독)", sx_worst < 30000u);
    if (c->fb == 0 && c->lose_cmd == NULL && c->slow_cmd == NULL && c->close_ms == 0u && !c->prev_close && c->pd2_s == 0u && c->pre == NULL &&
        c->pd_line == 0 && c->cgmi_ml == 0) {
        ok("헛기다림 없음 — 걸음 최악 1 s 안 (구분 명령 표시 줄 · 그 OK 를 바로 셈)", sx_worst < LTE_CMD_MS);
    }
    if (c->busy > 0 && c->fb == 0 && c->lose_cmd == NULL && c->act_err_s == 0u && c->pd2_s == 0u) {
        ok("QIDEACT 가 ERROR 였음을 알아 못 닫힌 연결에 AT+QIACT=1 을 안 보냄 (안 보여도)", F.qiact_errs == e0);
    }
    if (c->fb != 0) {
        sx_fb_cases++;
        for (int i = 0; i < 400 && !L.done; i++) { sx_steps(1); }
        ok("설계상 못 살림 — 정해진 대로 끝나고 꺼짐", L.done && (int)L.res.data == c->fb && !F.on);
    } else {
        ok("다시 열림 · 데이터 7 · 오류 0", lte_link_up(&L) && L.res.data == LTE_D_LINK_UP && L.res.link_err == 0u && L.res.code == LTE_R_OK);
        ok(c->pd_line ? "열린 AT+QIACT=1 은 끊길 때마다 하나 · 열린 연결에 다시 보내지 않음" : "열린 AT+QIACT=1 은 꼭 하나 · 열린 연결에 다시 보내지 않음",
           F.act_oks - a0 >= 1 && F.act_oks - a0 <= (c->pd_line ? 2 : 1) && F.act_open_errs == oe0);
        ok("소켓 열기 한 번에 열림", opens(https) - o0 == 1 + sx_pre_opens);
        if (nl <= 1) {
            ok("구분 명령 꼬리가 안 남음 (표시 줄 하나를 잃어도 하는 중으로 안 봄)", L.bar_tail == 0u);
        }
        if (c->want_deact > 0) {
            ok(c->want_deact == 1 ? "AT+QIDEACT=1 한 번" : "AT+QIDEACT=1 두 번 (못 닫았음을 알고 한 번 더)", F.qideact_cmds - d0 == c->want_deact);
        }
        if (c->want_reopens > 0) {
            ok(c->want_reopens == 1 ? "다시 열기 한 번 (닫는 중 온 끊김 알림은 그 닫기가 닫은 연결 것)" : "다시 열기 수", (int)(L.link_reopens - re0) == c->want_reopens);
        }
        /* QIDEACT 대답을 누구 것인지 앎: QIDEACT 끝 줄을 잃었으면 '잃음' (QIDEACT 를 다시 안 보냈을 때), 아니면 OK
         * (앞 닫기의 늦은 OK 를 QIDEACT 것으로 안 셈 — 바빠 ERROR 였으면 다시 보낸 것의 OK). 6차 3: 소켓 닫기 · QIDEACT 를 잇달아 쓰므로
         * 닫기 끝 줄을 잃으면 QIDEACT 대답이 닫기 자리로 밀려 '잃음' (6차 2 엔 앎). 구분 명령이 늦으면(하는 중 · 줄 둘 잃음과 같아 보임) OK · 잃음 */
        const bool lost_c = c->lose_cmd != NULL && c->lose_after == NULL && strcmp(c->lose_cmd, sx_close(https)) == 0 && c->lose_occ == 1 &&
                            c->lose_line < 0;
        const bool lost_d = (c->lose_cmd != NULL && strcmp(c->lose_cmd, "AT+QIDEACT=1") == 0) ||
                            (c->lose2_cmd != NULL && strcmp(c->lose2_cmd, "AT+QIDEACT=1") == 0) || lost_c;
        const bool re_d = F.qideact_cmds - d0 > 1;
        if ((nl >= 2 || c->dl || (c->slow_cmd != NULL && strcmp(c->slow_cmd, "AT+CGMI") == 0)) && !(lost_d && !re_d)) {
            /* 줄 둘: QIDEACT OK 뒤 구분 명령 두 줄을 다 잃은 것과 QIDEACT ERROR 줄 + 표시 줄을 잃은 것(검수 F2)은 받은 줄이 같음 → '잃음'도 맞음 */
            ok("줄 둘 — QIDEACT 대답을 OK 로 알거나 모른다고 앎 (ERROR 를 OK 로 안 셈)", L.deact_res == LTE_ANS_OK || L.deact_res == LTE_ANS_LOST);
        } else {
            ok(lost_d && !re_d ? "QIDEACT 대답 줄을 잃음 → '잃음' 으로 앎 (늦은 닫기 OK 를 그것으로 안 셈)" : "QIDEACT 대답을 그 명령 것으로 앎 (앞 닫기의 늦은 OK 와 안 섞임)",
               L.deact_res == (lost_d && !re_d ? LTE_ANS_LOST : LTE_ANS_OK));
        }
        /* 닫힌 뒤 열릴 때까지: QIACT=1 시간 + 닫힌 뒤 ERROR 동안 + 쉼 · 구분 명령 하나(줄을 잃었을 때) + TLS · UDP 열기 2 s + 걸음 몇 개.
         * 앞 걸음에 못 연 것이 있으면(prev_close) 못 연 셈 2 의 쉼(2 × LTE_TLS_BACKOFF_S)이 소켓 열기 앞에 더해짐 — 다시 열기와 상관없는 예전 규칙 */
        const uint32_t act_s = c->act_ms > 0u ? (c->act_ms + 999u) / 1000u : 3u;
        /* 둘째 pdpdeact 가 AT+QIACT=1 하는 중에 오면 다시 여는 걸음이 그것이 끝나길 소켓 닫기 한도(UDP 10 s)까지 기다림 — 그동안 시험 시계는 1 s 만 감
         * (소켓 닫기가 오래 걸려도 같음: 모듈 시각이 시험 시계보다 앞섬). 줄 둘을 잃으면 구분 명령 꼬리를 비우는 데 구분 명령 하나 더 */
        const uint32_t blk = (c->pd2_s ? LTE_UDP_CLOSE_MS / 1000u : (c->close_ms + 999u) / 1000u) +
                             (c->slow_cmd ? (c->slow_ms * (uint32_t)c->slow_n + 999u) / 1000u + LTE_BAR_S : 0u);   /* 늦은 명령 · 그 뒤 꼬리 비우기 */
        const int32_t bound = (int32_t)(act_s + c->act_err_s + LTE_ACT_PAUSE_S + LTE_BAR_S * ((nl > 1 ? 3u : 1u) + (uint32_t)c->cgmi_ml) + 6u +
                                        (c->prev_close ? 2u * LTE_TLS_BACKOFF_S : 0u) + blk);
        if (up_after > sx_up_max) {
            sx_up_max = up_after;
        }
        ok("닫기가 끝난 뒤 곧 열림 (QIACT=1 시간 + ERROR 동안 + 쉼 + 구분 명령 하나(잃은 줄마다) + 6 s 안 · 앞서 못 연 쉼)", up_after >= 0 && up_after <= bound);
        if (https) {
            lte_link_put(&L, hl, strlen(hl));
        } else {
            const size_t k = u_line(ln, 5, 13, 21);
            lte_link_put(&L, ln, k);
        }
        sx_steps(4);
        ok("그 뒤 보내기 · 받음", L.link_ok > ok0 && L.tx_len == 0u);
        if (c->again) {
            F.lose_cmd = F.lose2_cmd = F.urc_mid = NULL;
            F.act_err_s = 0;
            const int a1 = F.act_oks;
            fake_lte_pdpdeact(&F);
            sx_steps(1);
            for (int i = 0; i < 120 && !lte_link_up(&L) && !L.done; i++) { sx_steps(1); }
            ok("한 번 더 끊겨도 열림 · QIDEACT 대답을 앎(꼬리가 풀림) · 꼬리 0 · 연 QIACT=1 하나", lte_link_up(&L) && L.res.data == LTE_D_LINK_UP &&
               L.deact_res == LTE_ANS_OK && L.bar_tail == 0u && F.act_oks - a1 == 1 && F.act_open_errs == oe0);
        }
    }
    F.close_ms = F.slow_ms = F.act_ms = F.act_err_s = F.act_err_ms = 0;
    F.deact_delay = 0;
    F.slow_n = F.deact_busy = F.pdp_line = F.cgmi_mark_lose = 0;
    F.slow_cmd = F.slow_after = F.lose_cmd = F.urc_mid = F.lose_after = F.lose2_cmd = F.lose2_after = NULL;
    F.deact_hide = F.slow_err = false;
    lte_stop(&L);
    run(400);
    L.done = false;
}

static const char *sx_close(int https) { return https ? "AT+QSSLCLOSE=0" : "AT+QICLOSE=0"; }
static uint32_t sx_late_close(int https) { return (https ? LTE_CMD_MS : LTE_UDP_CLOSE_MS) + 2000u; }

/* 4차 L4 → 6차: '늦게 온 빈 OK' 를 시간을 넘긴 명령의 늦은 OK 로. k = 늦은 대답 수
 * (1 = pdp_reopen 의 소켓 닫기 · 2 = + 앞 걸음 link_retry 의 닫기 · 3 = + 처음 AT+QIACT? 물음도 늦음) · eat = AT+QIACT? 대답을 잃음 */
static void r4_case(int https, const char *what, uint32_t ddelay, bool hide, int busy, bool eat, int k, int want_deact)
{
    sx_t c = {.what = what, .https = https, .deact_s = ddelay, .hide = hide, .busy = busy, .close_ms = sx_late_close(https),
              .prev_close = k >= 2, .want_deact = want_deact};
    if (k >= 3) {
        c.slow_cmd = "AT+QIACT?";
        c.slow_ms = 1500;
        c.slow_n = 1;
    }
    if (eat) {
        c.lose_cmd = "AT+QIACT?";
        c.lose_occ = 1;
        c.lose_line = -1;
    }
    sx_case(&c);
}

static void test_r4(void)
{
    for (int https = 0; https < 2; https++) {
        for (int k = 1; k <= 3; k++) {
            r4_case(https, "4차 → 늦은 OK · QIDEACT 3 s", 3, false, 0, false, k, 1);
            r4_case(https, "4차 → 늦은 OK · QIDEACT 8 s · AT+QIACT? 대답 잃음", 8, false, 0, true, k, 1);
            r4_case(https, "4차 → 늦은 OK · QIDEACT 8 s · 닫는 중 안 보임", 8, true, 0, false, k, 1);
            r4_case(https, "4차 → 늦은 OK · QIDEACT 8 s · 안 보임 · QIDEACT 가 바빠 ERROR", 8, true, 1, false, k, 2);
            r4_case(https, "4차 → 늦은 OK · QIDEACT 45 s (LTE_DEACT_S 넘음) · 바빠 ERROR", LTE_DEACT_S + 5u, false, 1, false, k, 2);
        }
    }
}

/* 5차 L4 → 6차: '엉뚱한 ERROR' 를 시간을 넘긴 물음의 늦은 ERROR 로 · '닫는 중 AT+QIACT=1 ERROR' 는 닫힌 뒤 망 쪽 정리 중 ERROR(늦게 옴) 로 */
static void r5_first(int https, int en, bool err, uint32_t act_ms)
{
    char ln[600];
    const char *hl = "8992A03278A79D8B,5,0200DD00000000000000000000F2000A0000000000";
    printf("%s 길 (5차 → 6차): 처음 열기 — 앞 명령(AT+CSQ · AT+COPS?) %d 개가 시간을 넘겨 늦은 %s 가 AT+QIACT=1 무렵에 옴 · OK %u ms\n",
           https ? "HTTPS" : "UDP", en, err ? "ERROR" : "OK", (unsigned)act_ms);
    link_begin(https);
    sx_worst = 0;
    lte_link_start(&L, now);
    for (int i = 0; i < 80 && L.state != LTE_S_INFO; i++) { sx_steps(1); }
    F.slow_cmd = en == 1 ? "AT+COPS?" : "AT+C";
    F.slow_n = en;
    F.slow_ms = 1500;
    F.slow_err = err;
    F.act_ms = act_ms;
    log_clear();
    for (int i = 0; i < 200 && !lte_link_up(&L) && !L.done; i++) { sx_steps(1); }
    printf("       (QIACT=1 %d 번 · 구분 명령 %d · 데이터 %u · 걸음 최악 %u ms)\n", F.qiact_cmds, F.cgmi_cmds, (unsigned)L.res.data, (unsigned)sx_worst);
    ok("늦은 대답을 만듦", F.slow_n == 0);
    ok("늦은 대답을 AT+QIACT=1 대답으로 안 봄 → 구분 명령 뒤 열림 · 데이터 7 · AT+QIACT=1 한 번 · 소켓 열기 한 번",
       lte_link_up(&L) && L.res.data == LTE_D_LINK_UP && F.qiact_cmds == 1 && F.act_oks == 1 && opens(https) == 1 && before("AT+CGMI", "AT+QIACT=1"));
    if (https) {
        lte_link_put(&L, hl, strlen(hl));
    } else {
        const size_t k = u_line(ln, 5, 13, 21);
        lte_link_put(&L, ln, k);
    }
    const uint32_t ok0 = L.link_ok;
    sx_steps(4);
    ok("그 뒤 보내기 · 받음", L.link_ok > ok0 && L.tx_len == 0u);
    ok("걸음 하나 최악 30 s 안 (워치독)", sx_worst < 30000u);
    F.slow_cmd = NULL;
    F.slow_n = 0;
    F.slow_err = false;
    F.act_ms = 0;
    lte_stop(&L);
    run(400);
    L.done = false;
}

static void test_r5(void)
{
    static const uint32_t dd[2] = {8u, LTE_DEACT_S + 5u};
    static const uint32_t lm[4] = {0u, 300u, 1000u, 2000u};
    for (int https = 0; https < 2; https++) {
        for (int di = 0; di < 2; di++) {
            for (int hide = 0; hide < 2; hide++) {
                /* (A) 빈 ERROR → AT+QIACT? 물음이 시간을 넘기고 그 ERROR 가 늦게 옴 (한 번 · 다시 물은 것도) */
                for (int n = 1; n <= 2; n++) {
                    for (int sm = 0; sm < 2; sm++) {
                        const sx_t c = {.what = "5차 A → 물음의 늦은 ERROR", .https = https, .deact_s = dd[di], .hide = hide,
                                        .close_ms = sx_late_close(https), .slow_cmd = "AT+QIACT?", .slow_ms = sm ? 2500u : 1500u, .slow_n = n,
                                        .slow_err = true, .want_deact = 1};
                        sx_case(&c);
                    }
                }
                /* (B) 닫는 중 AT+QIACT=1 의 ERROR 가 늦게 옴 → 닫힌 뒤 망 쪽 정리 중 ERROR (늦음 0 · 0.3 · 1 · 2 s) */
                for (int li = 0; li < 4; li++) {
                    const sx_t c = {.what = "5차 B → 닫힌 뒤 ERROR 가 늦게 옴", .https = https, .deact_s = dd[di], .hide = hide,
                                    .act_err_s = 3, .act_err_ms = lm[li]};
                    sx_case(&c);
                    /* 섞음: + 물음의 늦은 ERROR + AT+QIACT? 대답 잃음 (5차 c7 '한계 — 못 살림' 이었던 것: 이젠 살림) */
                    const sx_t c7 = {.what = "5차 c7 → 늦은 ERROR + 물음 대답 잃음 + 닫힌 뒤 ERROR", .https = https, .deact_s = dd[di], .hide = hide,
                                     .close_ms = sx_late_close(https), .slow_cmd = "AT+QIACT?", .slow_ms = 1500, .slow_n = 1, .slow_err = true,
                                     .act_err_s = 3, .act_err_ms = lm[li], .lose_cmd = "AT+QIACT?", .lose_occ = 2, .lose_line = -1};
                    sx_case(&c7);
                }
                /* 늦은 OK (0.3 · 2.5 · 5 s — 5 s 는 구분 명령이 AT+QIACT=1 뒤에서 기다림) + 물음의 늦은 ERROR · 여는 중 또 보내면 ERROR 는 안 생김 */
                static const uint32_t om[3] = {300u, 2500u, 5000u};
                for (int oi = 0; oi < 3; oi++) {
                    const sx_t c = {.what = "5차 c6 → 늦은 OK + 물음의 늦은 ERROR", .https = https, .deact_s = dd[di], .hide = hide,
                                    .slow_cmd = "AT+QIACT?", .slow_ms = 1500, .slow_n = 1, .slow_err = true, .act_ms = om[oi], .want_deact = 1};
                    sx_case(&c);
                }
            }
        }
        r5_first(https, 1, true, 300u);
        r5_first(https, 2, true, 0u);
        r5_first(https, 1, false, 2500u);
        r5_first(https, 2, false, 0u);
    }
}

/* 가짜 모듈 차례에 남은(아직 안 한) 명령 중 p 로 시작하는 수 */
static int sx_queued(const char *p)
{
    int n = 0;
    for (int i = 0; i < F.cq_n; i++) {
        n += strncmp(F.cq[(F.cq_head + i) % 64], p, strlen(p)) == 0;
    }
    return n;
}

/* 6차 2 검수 S4: 보고 연결 중 서버가 소켓을 닫음(보낼 것 없음) → 소켓 닫기가 한도를 넘김 → 바로 설정 명령(QISDE · QSSLCFG)도 넘김 →
 * 열기 명령(send_only — 대답을 아직 안 읽음) → 그 대답 전에 pdpdeact. 셈 밖에서 남은 대답 3개 이상 (셈은 그중 시간을 넘긴 것만 앎) */
static void pre_srv_close(int https)
{
    F.close_ms = (https ? LTE_CMD_MS : LTE_UDP_CLOSE_MS) + 2000u;
    if (https) {
        F.tls_open = false;
        fake_lte_urc(&F, "\r\n+QSSLURC: \"closed\",0\r\n");
    } else {
        F.udp_open = false;
        fake_lte_urc(&F, "\r\n+QIURC: \"closed\",0\r\n");
    }
    /* 7차 P1: UDP 는 대답 못 받은 명령(닫기 · QISDE)이 있어 열기 명령 대신 구분 명령을 보내고 기다림 (전엔 열기 명령을 써서 그 대답이 셈 밖).
     * HTTPS 는 닫기의 늦은 OK 가 설정 명령 중에 와서 열기 명령만 남음 */
    for (int i = 0; i < 30 && !(L.state == LTE_S_TLS_CFG && L.sync_on) && L.state != LTE_S_TLS_WAIT; i++) { sx_steps(1); }
    sx_pre_opens = sx_queued(https ? "AT+QSSLOPEN" : "AT+QIOPEN");
    ok(https ? "(서버가 닫음 → 닫기 · 설정 명령이 시간을 넘긴 채 열기 명령을 보냄)" :
               "(서버가 닫음 → 닫기 · AT+QISDE 가 시간을 넘김 · 모듈은 아직 닫는 중 → 열기 전 구분 명령을 기다림)",
       https ? (L.state == LTE_S_TLS_WAIT && L.out_n >= 1u)
             : (L.state == LTE_S_TLS_CFG && L.sync_on && L.bar_n > 0u && L.owed_n >= 2u && sx_pre_opens == 0 && F.run != 0));
}

/* 6차 2 검수 S3: UDP 받기 AT+QIRD 하나가 8 s 걸림 → 읽기가 1 s 씩 여러 번 시간을 넘김 (send_only — 셈 밖) → 그다음 걸음에 pdpdeact */
static void pre_slow_qird(int https)
{
    char ln[600];
    (void)https;
    F.slow_cmd = "AT+QIRD";
    F.slow_ms = 8000;
    F.slow_n = 1;
    const size_t k = u_line(ln, 5, 14, 21);
    lte_link_put(&L, ln, k);
    for (int i = 0; i < 6 && !(F.run != 0 && sx_queued("AT+QIRD") >= 2); i++) { sx_steps(1); }
    ok("(AT+QIRD 가 오래 걸려 읽기 명령 여럿이 대답을 못 받음 · 연결은 그대로)", F.slow_n == 0 && F.run != 0 && sx_queued("AT+QIRD") >= 2 && lte_link_up(&L));
    F.slow_cmd = NULL;
}

/* 6차: 다시 여는 길 가로세로 — UDP · HTTPS × QIDEACT 8 · 45 s × 안 보임 × 소켓 닫기(바로 · 한도 넘김) × AT+QIACT=1(OK 3 s · 8 s · 닫힌 뒤 ERROR)
 * × 줄 하나 잃기(없음 · 판단 자리마다) × 알림 끼우기.
 * 6차 2: 잃는 자리를 '그 명령 뒤 첫 구분 명령' 꼴로 (드라이버가 소켓 닫기 뒤 구분 명령을 하나 더 보내도 같은 자리) · 검수 F1 · F2 · F3 · S1 · S3 · S4 ·
 * 둘째 pdpdeact 를 늘 도는 경우로 · 줄 둘 잃기 짝 가로세로 */
typedef struct {
    const char *cmd, *after;
    int occ, line;
    bool opt;
    const char *nm;
} sx_pos_t;

static const sx_pos_t *sx_pos(int https, int *n)
{
    static sx_pos_t p[2][14];
    for (int h = 0; h < 2; h++) {
        const char *cl = sx_close(h);
        const sx_pos_t q[14] = {
            {NULL, NULL, 0, 0, false, "없음"},
            {cl, NULL, 1, -1, false, "소켓 닫기 OK"},
            {"AT+CGMI", NULL, 1, 0, false, "닫기 뒤 구분 명령 표시 줄"},
            {"AT+CGMI", NULL, 1, -1, false, "닫기 뒤 구분 명령 OK"},
            {"AT+QIDEACT=1", NULL, 1, -1, false, "QIDEACT 끝 줄"},
            {"AT+CGMI", "AT+QIDEACT=1", 1, 0, false, "QIDEACT 뒤 구분 명령 표시 줄"},
            {"AT+CGMI", "AT+QIDEACT=1", 1, -1, false, "QIDEACT 뒤 구분 명령 OK"},
            {"AT+QIACT?", NULL, 1, 0, true, "APN 물음 정보 줄 (보일 때만)"},
            {"AT+QIACT?", NULL, 1, -1, false, "APN 물음 OK"},
            {"AT+QIACT=1", NULL, 1, -1, false, "QIACT=1 끝 줄"},
            {"AT+CGMI", "AT+QIACT=1", 1, 0, true, "QIACT=1 뒤 구분 명령 표시 줄 (늦을 때만)"},
            {"AT+CGMI", "AT+QIACT=1", 1, -1, true, "QIACT=1 뒤 구분 명령 OK (늦을 때만)"},
            {"AT+QIACT?", "AT+QIACT=1", 1, 0, true, "QIACT=1 뒤 물음 정보 줄"},
            {"AT+QIACT?", "AT+QIACT=1", 1, -1, true, "QIACT=1 뒤 물음 OK"},
        };
        memcpy(p[h], q, sizeof(q));
    }
    *n = 14;
    return p[https];
}

static void test_r6(void)
{
    static const uint32_t dd[2] = {8u, LTE_DEACT_S + 5u};
    sx_cases = sx_fb_cases = sx_na = 0;
    sx_up_max = 0;
    const int c0 = checks, f0 = fails;
    for (int https = 0; https < 2; https++) {
        int np = 0;
        const sx_pos_t *ps = sx_pos(https, &np);
        for (int di = 0; di < 2; di++) {
            for (int hide = 0; hide < 2; hide++) {
                for (int cl = 0; cl < 2; cl++) {
                    for (int act = 0; act < 3; act++) {
                        for (int lp = 0; lp < np; lp++) {
                            for (int urc = 0; urc < 2; urc++) {
                                const sx_t c = {.what = ps[lp].nm, .https = https, .deact_s = dd[di], .hide = hide,
                                                .close_ms = cl ? sx_late_close(https) : 0u, .act_ms = act == 1 ? 8000u : 0u,
                                                .act_err_s = act == 2 ? 3u : 0u, .act_err_ms = act == 2 ? 300u : 0u,
                                                .lose_cmd = ps[lp].cmd, .lose_after = ps[lp].after, .lose_occ = ps[lp].occ, .lose_line = ps[lp].line,
                                                .opt = ps[lp].opt || (act == 2 && ps[lp].after != NULL && strcmp(ps[lp].after, "AT+QIACT=1") == 0),
                                                .urc = urc ? "+QIND: \"act\",\"LTE\"" : NULL};
                                sx_case(&c);
                            }
                        }
                    }
                }
            }
            /* 닫기가 바빠 ERROR(한 번) × 안 보임 × 그 ERROR 를 잃음 · 앞 걸음 닫기가 늦음 */
            for (int hide = 0; hide < 2; hide++) {
                for (int lp = 0; lp < 2; lp++) {
                    for (int pc = 0; pc < 2; pc++) {
                        const sx_t c = {.what = "QIDEACT 바빠 ERROR", .https = https, .deact_s = dd[di], .hide = hide, .busy = 1,
                                        .close_ms = sx_late_close(https), .prev_close = pc, .lose_cmd = lp ? "AT+QIDEACT=1" : NULL,
                                        .lose_occ = 1, .lose_line = -1, .want_deact = 2};
                        sx_case(&c);
                    }
                }
            }
        }
        /* 설계상 못 살림 (정해진 결과): 닫기가 두 번 다 실패 · 모듈이 QIDEACT 에서 멈춤 */
        {
            const sx_t c1 = {.what = "못 살림: QIDEACT 가 두 번 다 바빠 ERROR · 연결이 보임 → 예전처럼 그대로 씀 → 소켓 열기 5번 실패", .https = https,
                             .deact_s = 8, .busy = 2, .fb = LTE_D_LINK_LOST};
            sx_case(&c1);
            const sx_t c2 = {.what = "못 살림: QIDEACT 가 두 번 다 바빠 ERROR · 안 보임 → AT+QIACT=1 ERROR 되풀이 → 연결 못 엶", .https = https,
                             .deact_s = 8, .hide = true, .busy = 2, .fb = LTE_D_ACT_FAIL};
            sx_case(&c2);
            const sx_t c3 = {.what = "못 살림: 모듈이 QIDEACT 에서 멈춤 (대답 없음) → LTE_DEACT_WAIT_S · LTE_ACT_S 뒤 연결 못 엶 · 끔", .https = https,
                             .deact_s = 100000, .fb = LTE_D_ACT_FAIL};
            sx_case(&c3);
        }

        /* ---- 6차 2: 검수에서 나온 것 ---- */
        static const uint32_t d4[4] = {0u, 3u, 8u, LTE_DEACT_S + 5u};
        for (int di = 0; di < 4; di++) {
            for (int hide = 0; hide < 2; hide++) {
                /* F1: 닫힌 뒤 AT+QIACT=1 ERROR(0.3 s) — 그 ERROR 줄 + 5 s 뒤 구분 명령 표시 줄을 잃음. 구분 명령 OK 가 셈으로는 QIACT=1 대답 자리 →
                 * 묶음 끝에 표시 줄 · 끝 줄이 다 모자람을 보고 '잃음'으로 내려 AT+QIACT? 로 봄 (전엔 OK 로 믿고 연결 없이 소켓 열기 5번 → 9) */
                const sx_t f1 = {.what = "검수 F1: QIACT=1 ERROR 줄 + 그 뒤 구분 명령 표시 줄을 잃음", .https = https, .deact_s = d4[di], .hide = hide,
                                 .act_err_s = 3, .act_err_ms = 300, .lose_cmd = "AT+QIACT=1", .lose_occ = 1, .lose_line = -1,
                                 .lose2_cmd = "AT+CGMI", .lose2_after = "AT+QIACT=1", .lose2_occ = 1, .lose2_line = 0, .want_deact = 1, .again = true};
                sx_case(&f1);
                /* 같은 관찰의 다른 경우: QIACT=1 OK(8 s) + 그 뒤 구분 명령 표시 줄 · 그 OK 를 둘 다 잃음 → 그대로 엶 */
                const sx_t f1b = {.what = "검수 F1 짝: QIACT=1 OK(8 s) + 그 뒤 구분 명령 두 줄 다 잃음", .https = https, .deact_s = d4[di], .hide = hide,
                                  .act_ms = 8000, .lose_cmd = "AT+CGMI", .lose_after = "AT+QIACT=1", .lose_occ = 1, .lose_line = 0,
                                  .lose2_cmd = "AT+CGMI", .lose2_after = "AT+QIACT=1", .lose2_occ = 1, .lose2_line = -1, .want_deact = 1, .again = true};
                sx_case(&f1b);
                for (int pc = 0; pc < 2; pc++) {
                    /* F1 + 앞 걸음 닫기 늦음 (prev=1 이면 data 8 · le 1 이었음) */
                    sx_t f1c = f1;
                    f1c.what = pc ? "검수 F1 + 앞 걸음 닫기 늦음" : "검수 F1 + 닫기 늦음";
                    f1c.close_ms = sx_late_close(https);
                    f1c.prev_close = pc;
                    sx_case(&f1c);
                }
            }
            /* F2: QIDEACT 바빠 ERROR + 안 보임 — QIDEACT 의 ERROR 줄 + 그 뒤 첫 구분 명령 표시 줄을 잃음 → 구분 명령 OK 를 QIDEACT 대답으로 셀 뻔 →
             * 묶음 끝 맞춰 보기로 '잃음' → AT+QIACT=1 ERROR 뒤 한 번 더 닫음 (전엔 OK 로 믿고 QIACT=1 ERROR 20번 → 3) */
            if (d4[di] >= 8u) {
                for (int pc = 0; pc < 2; pc++) {
                    const sx_t f2 = {.what = "검수 F2: QIDEACT 바빠 ERROR 줄 + 그 뒤 구분 명령 표시 줄을 잃음 · 안 보임", .https = https, .deact_s = d4[di],
                                     .hide = true, .busy = 1, .prev_close = pc, .lose_cmd = "AT+QIDEACT=1", .lose_occ = 1, .lose_line = -1,
                                     .lose2_cmd = "AT+CGMI", .lose2_after = "AT+QIDEACT=1", .lose2_occ = 1, .lose2_line = 0, .want_deact = 2};
                    sx_case(&f2);
                    /* F2 짝: 늦은 닫기의 OK 대신 QIDEACT ERROR 를 잃는 것과 같은 꼴 — 닫기 늦음 + 표시 줄 둘 중 첫째 */
                    sx_t f2b = f2;
                    f2b.what = "검수 F2 + 소켓 닫기 늦음";
                    f2b.close_ms = sx_late_close(https);
                    sx_case(&f2b);
                }
            }
            /* F3: 어떤 손잡이도 없이 QIACT=1 OK 줄 + 뒤이은 AT+QIACT? 정보 줄을 잃음 → 셈은 '잃음', 물음은 '없음' → 쉬고 APN 에서 보임 →
             * 옛 연결은 OK 로 닫혔고 이번에 QIACT=1 을 보냈으니 자기 것 → 그대로 엶 (전엔 자기 연결에 QIDEACT 다시 → 두 번 엶 · 오래면 3) */
            for (int am = 0; am < 2; am++) {
                const sx_t f3 = {.what = am ? "검수 F3: QIACT=1(80 s) OK 줄 + 뒤 물음 정보 줄을 잃음" : "검수 F3: QIACT=1 OK 줄 + 뒤 물음 정보 줄을 잃음",
                                 .https = https, .deact_s = d4[di], .act_ms = am ? 80000u : 0u, .lose_cmd = "AT+QIACT=1", .lose_occ = 1, .lose_line = -1,
                                 .lose2_cmd = "AT+QIACT?", .lose2_after = "AT+QIACT=1", .lose2_occ = 1, .lose2_line = 0, .want_deact = 1};
                sx_case(&f3);
            }
        }
        /* F 작은 것: 바빠 ERROR · 안 보임 · QIDEACT ERROR 줄 하나만 잃음 · QIACT=1 이 120 s — QIACT=1 ERROR 뒤 다시 닫고 엶.
         * 여는 시간 LTE_ACT_S 를 다시 닫은 뒤부터 새로 셈 (전엔 첫 QIACT=1 부터라 모자라 3) */
        {
            for (int am = 0; am < 2; am++) {
                const sx_t fs = {.what = "검수 F 작은 것: QIDEACT(45 s) ERROR 줄 잃음 · 안 보임 · QIACT=1 110 · 140 s", .https = https, .deact_s = LTE_DEACT_S + 5u,
                                 .hide = true, .busy = 1, .act_ms = am ? 140000u : 110000u, .lose_cmd = "AT+QIDEACT=1", .lose_occ = 1, .lose_line = -1,
                                 .want_deact = 2};
                sx_case(&fs);
            }
        }
        /* S4: 서버가 닫은 뒤 닫기 · 설정 명령이 시간을 넘기고 열기 명령(send_only)의 대답 전에 pdpdeact · QIDEACT 바빠 ERROR · 안 보임.
         * 다시 여는 길이 소켓 닫기 뒤 구분 명령부터라 셈 밖에서 남은 대답이 몇 개든 QIDEACT 대답을 앎 → 한 번 더 닫고 엶 (전엔 늦은 닫기 OK 를
         * QIDEACT 것으로 → QIACT=1 ERROR 21번 → 3) */
        for (int v = 0; v < 2; v++) {
            const sx_t s4 = {.what = v ? "검수 S4 (바빠 ERROR · 안 보임)" : "검수 S4 (기본)", .https = https, .deact_s = 8, .hide = v, .busy = v,
                             .close_ms = sx_late_close(https), .pre = pre_srv_close, .want_deact = v ? 2 : 1};
            sx_case(&s4);
        }
        /* S3: AT+QIRD 가 오래 걸려 읽기 명령 여럿이 대답 없이 남음(UDP) → pdpdeact · 닫기 0.5 s · 바빠 ERROR · 안 보임 */
        if (!https) {
            for (int v = 0; v < 2; v++) {
                const sx_t s3 = {.what = v ? "검수 S3 (바빠 ERROR · 안 보임)" : "검수 S3 (기본)", .https = 0, .deact_s = 8, .hide = v, .busy = v,
                                 .close_ms = 500, .pre = pre_slow_qird, .want_deact = v ? 2 : 1};
                sx_case(&s3);
            }
        }
        /* 둘째 pdpdeact (검수): 다시 여는 중(닫기 뒤 · 여는 중)에 망이 또 끊음 — 안 보임 · 보임 + 첫 QIDEACT 바빠 ERROR · QIDEACT 45 s.
         * 알림을 보면 닫기부터 다시 (닫기 한도도 새로 — 못 연 것 하나로 셈, LTE_LINK_RETRY_MAX 안) */
        for (uint32_t t = 10; t <= 16; t++) {
            const sx_t a = {.what = "검수 둘째 pdpdeact · 안 보임 · QIDEACT 8 s · QIACT=1 8 s", .https = https, .deact_s = 8, .hide = true, .act_ms = 8000,
                            .pd2_s = t};
            sx_case(&a);
        }
        for (uint32_t t = 8; t <= 16; t++) {
            const sx_t b2 = {.what = "검수 둘째 pdpdeact · 보임 · 첫 QIDEACT 바빠 ERROR · 3 s · QIACT=1 8 s", .https = https, .deact_s = 3, .busy = 1,
                             .act_ms = 8000, .pd2_s = t};
            sx_case(&b2);
        }
        for (uint32_t t = 46; t <= 54; t += 2) {
            const sx_t c45 = {.what = "검수 둘째 pdpdeact · 안 보임 · QIDEACT 45 s", .https = https, .deact_s = LTE_DEACT_S + 5u, .hide = true,
                              .act_ms = 8000, .pd2_s = t};
            sx_case(&c45);
        }
        /* 검수 0 의 '늦은 명령' 중 구분 명령 자신이 늦음 (AT+CGMI 1.5 s · 6 s × 2) — 표시 줄을 본 뒤에도 하는 중인 구분 명령이 남음 →
         * 꼬리로 넘겨 그 줄이 QIDEACT 묶음을 끝내지 않게 (안 넘기면 QIDEACT 가 끝나기 전에 AT+QIACT? — 닫기 전 명령) */
        for (int di = 0; di < 2; di++) {
            for (int v = 0; v < 4; v++) {
                const sx_t sc = {.what = "늦은 구분 명령 (AT+CGMI 1.5 s · 6 s × 2)", .https = https, .deact_s = di ? LTE_DEACT_S + 5u : 3u, .hide = v & 1,
                                 .busy = v >> 1, .slow_cmd = "AT+CGMI", .slow_ms = (v & 1) ? 6000u : 1500u, .slow_n = (v & 1) ? 2 : 1,
                                 .want_deact = (v >> 1) ? 2 : 1};
                sx_case(&sc);
            }
            /* + 늦은 둘째 구분 명령의 표시 줄을 잃음 — 그 OK 가 QIDEACT 대답 자리에 옴 → 꼬리가 남은 동안 온 끝 줄은 '잃음' (바빠 ERROR · 안 보임) */
            const sx_t sl = {.what = "늦은 구분 명령 (6.9 s × 2) + 그 표시 줄 잃음 · 바빠 ERROR · 안 보임", .https = https, .deact_s = di ? LTE_DEACT_S + 5u : 0u,
                             .hide = true, .busy = 1, .close_ms = 2200, .prev_close = true, .slow_cmd = "AT+CGMI", .slow_ms = 6900, .slow_n = 2,
                             .lose_cmd = "AT+CGMI", .lose_occ = 2, .lose_line = 0, .want_deact = 2};
            sx_case(&sl);
        }
        /* 둘째 pdpdeact 가 오래 걸리는 AT+QIACT=1(120 s) 중에 옴 → 닫기 뒤 구분 명령이 LTE_DEACT_WAIT_S 를 넘김 → APN 에서 QIDEACT 부터
         * (+ 줄 둘: 뒤 물음 정보 줄 · AT+QIACT=1 끝 줄 — 버린 하네스가 찾은 것. 전엔 QIDEACT 없이 옛 연결을 자기 것으로 믿음 → 9) */
        {
            const sx_t pl = {.what = "둘째 pdpdeact · 120 s AT+QIACT=1 중 · 줄 둘", .https = https, .deact_s = 8, .close_ms = 6359, .act_ms = 120614,
                             .lose_cmd = "AT+QIACT?", .lose_after = "AT+QIDEACT=1", .lose_occ = 2, .lose_line = 0, .lose2_cmd = "AT+QIACT=1",
                             .lose2_after = "AT+QIACT?", .lose2_occ = 2, .lose2_line = 0, .pd2_s = 18, .opt = true};
            sx_case(&pl);
            for (int hide = 0; hide < 2; hide++) {
                const sx_t pn = {.what = "둘째 pdpdeact · 120 s AT+QIACT=1 중 (닫기 뒤 구분 명령이 LTE_DEACT_WAIT_S 넘김)", .https = https, .deact_s = 8,
                                 .hide = hide, .act_ms = 120000, .pd2_s = 18};
                sx_case(&pn);
            }
        }
        /* 닫는 중(QIDEACT 하는 중)에 끊김 알림이 또 옴 → 그 QIDEACT 가 닫으니 다시 열기를 또 하지 않음 */
        for (uint32_t t = 2; t <= 6; t += 2) {
            const sx_t pq = {.what = "QIDEACT 하는 중 끊김 알림 또", .https = https, .deact_s = 8, .pd2_s = t, .want_deact = 1, .want_reopens = 1};
            sx_case(&pq);
        }
        /* ---- 6차 3: 검수 3차 ---- */
        /* 3차 1: QIDEACT 바빠 ERROR 뒤 구분 명령 둘이 다 늦고(1.5 · 6 s) 둘째(· 첫째) 표시 줄(· OK)을 잃음 — 늦은 구분 명령은 꼬리로.
         * 전엔 꼬리를 두고 QIDEACT ERROR 를 '잃음'으로 내림 → 꼬리 구분 명령의 OK 를 AT+QIACT? 대답('없음')으로 가져가고 QIACT=1 ERROR 도 '잃음' →
         * 옛 연결을 자기 것으로 믿음 → 소켓 열기 5번 실패(9). 이젠 ERROR 는 안 내리고(구분 명령은 OK 로만 대답) 꼬리 동안 온 셈 밖 OK 는 먹음 */
        for (int di = 0; di < 2; di++) {
            for (int hide = 0; hide < 2; hide++) {
                for (int sm = 0; sm < 2; sm++) {
                    for (int lo = 1; lo <= 2; lo++) {
                        for (int ll = -1; ll <= 0; ll++) {
                            const sx_t g1 = {.what = "검수 3차 1: QIDEACT 바빠 ERROR · 뒤 구분 명령 둘 다 늦음 · 그 줄 하나 잃음", .https = https,
                                             .deact_s = di ? LTE_DEACT_S + 5u : 8u, .hide = hide, .busy = 1, .slow_cmd = "AT+CGMI",
                                             .slow_ms = sm ? 6000u : 1500u, .slow_n = 2, .slow_after = "AT+QIDEACT=1", .lose_cmd = "AT+CGMI",
                                             .lose_after = "AT+QIDEACT=1", .lose_occ = lo, .lose_line = ll, .want_deact = 2};
                            sx_case(&g1);
                        }
                    }
                }
            }
        }
        /* 3차 2: 둘째 pdpdeact 가 오래 걸리는 AT+QIACT=1(43 · 60 · 100 · 139 s) 중 구분 명령 3개가 나가 있을 때 옴 + 새 묶음 구분 명령도 늦음
         * (4 · 8 · 20 s). 전엔 꼬리로 먹은 앞 묶음 표시 줄을 지금 묶음 것으로도 빼서(bar_tk) 늦은 구분 명령이 꼬리에서 빠짐 → 그 표시 줄이
         * QIDEACT 묶음을 끝냄 → QIDEACT 가 끝나기 전에 AT+QIACT? (닫기 전 명령). 이젠 꼬리 동안 온 표시 줄은 지금 묶음에 안 셈 */
        {
            static const uint32_t am[4] = {43000u, 60000u, 100000u, 139000u};
            static const uint32_t sm[3] = {4000u, 8000u, 20000u};
            for (int ai = 0; ai < 4; ai++) {
                for (int si = 0; si < 3; si++) {
                    for (uint32_t t = 30; t <= 40; t += 5) {
                        const sx_t g2 = {.what = "검수 3차 2: 둘째 pdpdeact · 긴 AT+QIACT=1 중 구분 명령 3개 · 새 묶음 구분 명령 늦음", .https = https,
                                         .deact_s = 8, .act_ms = am[ai], .pd2_s = t, .slow_cmd = "AT+CGMI", .slow_ms = sm[si], .slow_n = 5,
                                         .slow_after = "AT+QIACT=1", .opt = true};
                        sx_case(&g2);
                    }
                }
            }
        }
        /* 줄 둘 잃기 짝 가로세로 (6차 2): 판단 자리 짝 × QIDEACT 3 · 45 s × 안 보임 × 바빠 ERROR × QIACT=1(OK 3 s · 8 s · 닫힌 뒤 ERROR) */
        for (int i = 1; i < np; i++) {
            for (int j = i + 1; j < np; j++) {
                for (int di = 0; di < 2; di++) {
                    for (int hide = 0; hide < 2; hide++) {
                        for (int busy = 0; busy < 2; busy++) {
                            for (int act = 0; act < 3; act++) {
                                const sx_t c = {.what = "줄 둘 잃기", .https = https, .deact_s = di ? LTE_DEACT_S + 5u : 3u, .hide = hide, .busy = busy,
                                                .act_ms = act == 1 ? 8000u : 0u, .act_err_s = act == 2 ? 3u : 0u, .act_err_ms = act == 2 ? 300u : 0u,
                                                .lose_cmd = ps[i].cmd, .lose_after = ps[i].after, .lose_occ = ps[i].occ, .lose_line = ps[i].line,
                                                .lose2_cmd = ps[j].cmd, .lose2_after = ps[j].after, .lose2_occ = ps[j].occ, .lose2_line = ps[j].line,
                                                .opt = true};
                                sx_case(&c);
                            }
                        }
                    }
                }
            }
        }
    }
    printf("6차 가로세로: 경우 %d (그중 정해진 결과 %d · 잃을 줄이 그 길에 없음 %d) · 닫힘 뒤 열릴 때까지 최대 %d s · 확인 %d 중 실패 %d\n", sx_cases,
           sx_fb_cases, sx_na, (int)sx_up_max, checks - c0, fails - f0);
}

/* 6차 3 (검수 3차 3): 다시 여는 길 중간에 MCU 만 다시 켜짐 — 소켓 닫기가 한도를 넘기는 동안(HTTPS 2 · 4 · 8 s / UDP 10.5 · 12 · 14 s) 1–6 걸음 뒤.
 * 6차 2 는 닫기 뒤 구분 명령이 끝나야 QIDEACT 를 써서 그 사이 다시 켜지면 끊긴 연결이 안 닫힌 채 남음 → 보이면 그대로 써서 소켓 열기 5번 실패(8) ·
 * 안 보이면 처음 열기 AT+QIACT=1 ERROR(3). 이젠 소켓 닫기 · QIDEACT 를 같은 걸음에 써서 모듈엔 QIDEACT 가 들어가 있음 */
static void test_r6_reboot(void)
{
    static const uint32_t cu[3] = {10500u, 12000u, 14000u}, ch[3] = {2000u, 4000u, 8000u};
    int n = 0, up = 0, no_at_n = 0;
    for (int https = 0; https < 2; https++) {
        for (int ci = 0; ci < 3; ci++) {
            for (int hide = 0; hide < 2; hide++) {
                for (int k = 1; k <= 6; k++) {
                    const uint32_t cm = https ? ch[ci] : cu[ci];
                    link_begin(https);
                    lte_link_start(&L, now);
                    for (int i = 0; i < 80 && !lte_link_up(&L); i++) { steps(1); }
                    F.deact_delay = 3;
                    F.deact_hide = hide;
                    F.close_ms = cm;
                    log_clear();
                    const int d0 = F.qideact_cmds;
                    fake_lte_pdpdeact(&F);
                    steps(k);
                    const int d1 = F.qideact_cmds;
                    const bool dw = strstr(F.cmd_log, "AT+QIDEACT=1") != NULL;
                    /* MCU 만 다시 켜짐: 드라이버는 처음부터 (모듈은 켜진 채 · 받은 명령을 이어 함) */
                    lte_io_t io;
                    fake_lte_io(&F, &io);
                    lte_init(&L, &io);
                    if (https) {
                        lte_link_cfg(&L, "h.example.com", "/lte/t");
                    } else {
                        lte_link_cfg_udp(&L, "udp.example.com", 8092, U_EUI, u_key, 50000u);
                        lte_udp_ctr_allow(&L, 200000u);
                    }
                    lte_link_start(&L, now);
                    for (int i = 0; i < 300 && !lte_link_up(&L) && !L.done; i++) { steps(1); }
                    n++;
                    up += lte_link_up(&L) && L.res.data == LTE_D_LINK_UP;
                    /* 닫기 14 s + QIDEACT 3 s 가 다시 켜진 뒤 "AT" 기다림(LTE_AT_S 15 s)보다 길면 'AT 대답 없음'으로 PWRKEY 로 끔 — 모듈이 꺼져
                     * 끊긴 연결도 안 남음 (6차 2 전 lte.c 도 같음 · 다음 켜기는 처음부터). 다시 여는 길이 아닌 켜기 기다림 한도 */
                    const bool no_at = !lte_link_up(&L) && L.res.code == LTE_R_NO_AT;
                    if (no_at) {
                        run(100);
                        no_at_n++;
                    }
                    printf("%s 길 (6차 3 · 검수 3차 3): pdpdeact · 닫기 %u ms · QIDEACT 3 s%s · %d 걸음 뒤 MCU 만 다시 켜짐 → QIDEACT 씀 %d(모듈 %d) · 데이터 %u · 오류 %u\n",
                           https ? "HTTPS" : "UDP", (unsigned)cm, hide ? " · 안 보임" : "", k, dw, d1 - d0, (unsigned)L.res.data, (unsigned)L.res.link_err);
                    ok("다시 켜지기 전에 QIDEACT 를 씀 (소켓 닫기와 같은 걸음)", dw);
                    ok(no_at ? "모듈이 닫기 · QIDEACT 를 하느라 LTE_AT_S 넘게 대답 안 함 → 'AT 대답 없음' · 끔 (끊긴 연결이 켜진 채 안 남음)"
                             : "다시 켜진 뒤 열림 · 데이터 7 · 오류 0",
                       no_at ? (L.done && !F.on && !https && k == 1 && cm > LTE_AT_S * 1000u - 3000u)
                             : (lte_link_up(&L) && L.res.data == LTE_D_LINK_UP && L.res.link_err == 0u));
                    F.close_ms = 0;
                    F.deact_delay = 0;
                    F.deact_hide = false;
                    lte_stop(&L);
                    run(400);
                    L.done = false;
                }
            }
        }
    }
    printf("6차 3 MCU 다시 켜짐: %d 중 %d 열림 · %d 은 AT 대답 없음으로 끔\n", n, up, no_at_n);
}

/* ---------- 12/7 7차: 검수 R1 · R2 · P1 · 빠른 고침 q1 · q2 · q3 ---------- */

/* 처음 열기 (path 0 = ping · 1 = HTTPS · 2 = UDP) — 가짜 모듈 흠을 켜고 켜기부터 끝까지 */
typedef struct {
    int path;
    uint32_t act_ms;                    /* AT+QIACT=1 OK 까지 ms (0 = 3 s) */
    const char *slow_cmd, *slow_after;
    uint32_t slow_ms;
    int slow_n;
    bool slow_err;
    const char *lose_cmd, *lose_after;
    int lose_occ, lose_line;
} r7_t;

static int r7_cases, r7_fails, r7_na;
static uint32_t r7_up_max;

static void r7_first(const r7_t *c)
{
    char ln[600];
    const char *hl = "8992A03278A79D8B,5,0200DD00000000000000000000F2000A0000000000";
    static const char *pn[3] = {"ping", "HTTPS", "UDP"};
    const int f0 = fails;
    r7_cases++;
    printf("%s 처음 열기 (7차): QIACT=1 %u ms · 늦은 %s%s%s %u ms × %d%s · 잃음 %s%s%s#%d[%d]\n", pn[c->path], (unsigned)c->act_ms,
           c->slow_cmd ? c->slow_cmd : "-", c->slow_after ? "/뒤 " : "", c->slow_after ? c->slow_after : "", (unsigned)c->slow_ms, c->slow_n,
           c->slow_err ? "(ERROR)" : "", c->lose_cmd ? c->lose_cmd : "-", c->lose_after ? "/뒤 " : "", c->lose_after ? c->lose_after : "",
           c->lose_occ, c->lose_line);
    if (c->path == 0) {
        fresh();
        L.data_on = true;
    } else {
        link_begin(c->path == 1);
    }
    sx_worst = 0;
    F.act_ms = c->act_ms;
    F.slow_cmd = c->slow_cmd;
    F.slow_after = c->slow_after;
    F.slow_ms = c->slow_ms;
    F.slow_n = c->slow_n;
    F.slow_err = c->slow_err;
    F.slow_armed = false;
    F.lose_cmd = c->lose_cmd;
    F.lose_after = c->lose_after;
    F.lose_occ = c->lose_occ;
    F.lose_line = c->lose_line;
    F.lose_seen = F.lost = 0;
    F.lose_armed = false;
    const uint32_t t0 = now;
    if (c->path == 0) {
        lte_start(&L, now);
    } else {
        lte_link_start(&L, now);
    }
    for (int i = 0; i < 400 && !L.done && !lte_link_up(&L); i++) { sx_steps(1); }
    const uint32_t up = now - t0;
    printf("       (%u s · QIACT=1 %d 번(열림 %d · 열린 데 %d) · 구분 명령 %d · 잃은 줄 %d · 열기 %d · 버린 줄 %u · 걸음 최악 %u ms · 데이터 %u)\n",
           (unsigned)up, F.qiact_cmds, F.act_oks, F.act_open_errs, F.cgmi_cmds, F.lost, c->path ? opens(c->path == 1) : 0,
           (unsigned)L.link_dropped, (unsigned)sx_worst, (unsigned)L.res.data);
    if (c->lose_cmd != NULL && F.lost == 0) {
        r7_na++;                                /* 그 물음이 이 길엔 없음 (구분 명령이 일찍 끝나 물음을 한 번만 함) */
    } else if (c->lose_cmd != NULL) {
        ok("그 줄을 정말 잃음", F.lost == 1);
    }
    if (c->slow_cmd != NULL) {
        ok("늦은 대답을 만듦", F.slow_n < c->slow_n);
    }
    ok("걸음 하나 최악 30 s 안 (워치독)", sx_worst < 30000u);
    ok("연결을 연 AT+QIACT=1 은 하나", F.act_oks == 1);
    if (c->path == 0) {
        ok("ping 받음 (데이터 1)", L.done && L.res.data == LTE_D_OK);
    } else {
        ok("열림 · 데이터 7 · 오류 0 · 소켓 열기 한 번 (늦은 ERROR 를 열기 실패로 안 셈)",
           lte_link_up(&L) && L.res.data == LTE_D_LINK_UP && L.res.link_err == 0u && opens(c->path == 1) == 1 && L.open_fails == 0u);
        if (up > r7_up_max) {
            r7_up_max = up;
        }
        if (c->path == 1) {
            lte_link_put(&L, hl, strlen(hl));
        } else {
            const size_t k = u_line(ln, 5, 13, 21);
            lte_link_put(&L, ln, k);
        }
        const uint32_t ok0 = L.link_ok;
        sx_steps(4);
        ok("그 뒤 보내기 · 받음", L.link_ok > ok0 && L.tx_len == 0u);
    }
    F.act_ms = 0;
    F.slow_cmd = F.slow_after = F.lose_cmd = F.lose_after = NULL;
    F.slow_n = 0;
    F.slow_err = false;
    lte_stop(&L);
    run(400);
    L.done = false;
    r7_fails += fails - f0;
}

static void test_r7(void)
{
    const int c0 = checks, f0 = fails;
    r7_cases = r7_fails = r7_na = 0;
    r7_up_max = 0;
    /* R1 A: 처음 열기 — AT+QIACT=1 이 5 s 넘게 걸려 구분 명령 2–3개가 나감 → OK 뒤 늦은 구분 명령이 아직(꼬리)이라 묶음 끝 맞춰 보기가 OK 를 '잃음'으로
     * 내림 → 첫 물음은 꼬리 뒤에 줄 서서 시간을 넘김 → 다음 물음의 "+QIACT: 1,1,1" 줄을 잃음 → '없음'. 전엔 '잃음 + 없음' 을 못 엶(3)으로 끝냄 (연결은 열려 있음).
     * 이젠 쉬고 APN 에서 다시 물음. R1 B: QIACT=1 120 s + 구분 명령 12 s × 3 — OK 뒤 꼬리를 기다리다 LTE_ACT_S 를 넘김 (내려간 '잃음'에도 더 기다림) */
    static const uint32_t am[6] = {6000u, 11000u, 16000u, 30000u, 60000u, 120000u};
    static const uint32_t cm[6] = {1500u, 1500u, 3500u, 6000u, 12000u, 12000u};
    static const int cn[6] = {2, 3, 2, 3, 2, 3};
    for (int path = 0; path < 3; path++) {
        for (int ai = 0; ai < 6; ai++) {
            for (int ci = 0; ci < 6; ci++) {
                for (int lo = 0; lo < 4; lo++) {
                    const r7_t c = {.path = path, .act_ms = am[ai], .slow_cmd = "AT+CGMI", .slow_ms = cm[ci], .slow_n = cn[ci],
                                    .lose_cmd = lo ? "AT+QIACT?" : NULL, .lose_after = "AT+QIACT=1", .lose_occ = lo == 3 ? 1 : lo, .lose_line = lo == 3 ? -1 : 0};
                    r7_first(&c);
                }
            }
        }
        /* q2 (처음 열기): QIACT=1 OK 가 149.5 s (문서 최대 150 s 안) · 136 s + IP 물음 16.8 s 늦음 */
        const r7_t q2a = {.path = path, .act_ms = 149500u};
        r7_first(&q2a);
        const r7_t q2b = {.path = path, .act_ms = 136000u, .slow_cmd = "AT+QIACT?", .slow_after = "AT+QIACT=1", .slow_ms = 16800u, .slow_n = 1};
        r7_first(&q2b);
    }
    /* P1 (처음 열기): UDP AT+QISDE=0 의 ERROR 가 늦게 옴 · HTTPS k 번째 AT+QSSLCFG 의 ERROR 가 늦게 옴 — 열기 명령을 쓴 뒤 오면 열기 실패로 셌음
     * (못 연 것 1 · 소켓 열기 2번). 이젠 대답 못 받은 명령이 있으면 구분 명령 뒤에 엶 */
    {
        static const uint32_t qm[5] = {1200u, 3000u, 4900u, 10000u, 35000u};
        for (int i = 0; i < 5; i++) {
            const r7_t p1 = {.path = 2, .slow_cmd = "AT+QISDE=0", .slow_ms = qm[i], .slow_n = 1, .slow_err = true};
            r7_first(&p1);
        }
        static const char *kc[4] = {"AT+QSSLCFG=\"sslversion\"", "AT+QSSLCFG=\"ciphersuite\"", "AT+QSSLCFG=\"seclevel\"", "AT+QSSLCFG=\"sni\""};
        static const uint32_t km[4] = {4900u, 4000u, 2200u, 1200u};
        for (int k = 0; k < 4; k++) {
            for (int e = 0; e < 2; e++) {
                const r7_t p1 = {.path = 1, .slow_cmd = kc[k], .slow_ms = km[k] + (uint32_t)e * 6000u, .slow_n = 1, .slow_err = true};
                r7_first(&p1);
            }
        }
    }
    printf("7차 처음 열기: 경우 %d (잃을 줄이 그 길에 없음 %d) · 열릴 때까지 최대 %u s · 실패 %d\n", r7_cases, r7_na, (unsigned)r7_up_max, r7_fails);

    static const uint32_t dd[2] = {8u, LTE_DEACT_S + 5u};
    static const uint32_t a4[4] = {0u, 8000u, 20000u, 60000u};
    for (int https = 0; https < 2; https++) {
        /* R2: QIDEACT 7 s · QIACT=1 30 s · 그 중(구분 명령 3개가 나가 있음) 둘째 pdpdeact · QIACT=1 뒤 첫 AT+CGMI 표시 줄을 잃음 · 소켓 닫기는 0.5 s 뒤 ERROR.
         * 꼬리 구분 명령의 OK 를 닫기 자리로 먹어 셈이 한 칸 밀림 → 닫기 ERROR 가 QIDEACT 자리에 → QIDEACT ERROR 로 알고 한 번 더 닫았음 (최대 40 s 헛씀).
         * 이젠 꼬리보다 먼저 쓴 명령 자리를 셈(bar_pre) — 그 뒤 꼬리 동안 OK 를 셈 자리로 먹으면 그 묶음 남은 대답은 다 '잃음' */
        for (uint32_t t = 18; t <= 37; t++) {
            const sx_t r2 = {.what = "검수 R2: 꼬리 OK 를 셈 자리로 먹어 밀림 · 닫기 ERROR", .https = https, .deact_s = 7, .act_ms = 30000,
                             .slow_cmd = sx_close(https), .slow_after = "AT+QIACT=1", .slow_ms = 500, .slow_n = 1, .slow_err = true,
                             .lose_cmd = "AT+CGMI", .lose_after = "AT+QIACT=1", .lose_occ = 1, .lose_line = 0, .pd2_s = t, .want_deact = 2,
                             .dl = true};
            sx_case(&r2);
        }
        /* P1 (다시 열기): UDP AT+QISDE=0 ERROR 1.2–35 s 늦음 · HTTPS k 번째 AT+QSSLCFG ERROR 늦음 × QIDEACT 8 · 45 s × 안 보임 × QIACT=1 3 · 8 · 20 · 60 s */
        for (int di = 0; di < 2; di++) {
            for (int hide = 0; hide < 2; hide++) {
                for (int ai = 0; ai < 4; ai++) {
                    static const uint32_t qm[4] = {1200u, 4900u, 10000u, 35000u};
                    static const char *kc[4] = {"AT+QSSLCFG=\"sslversion\"", "AT+QSSLCFG=\"ciphersuite\"", "AT+QSSLCFG=\"seclevel\"", "AT+QSSLCFG=\"sni\""};
                    for (int k = 0; k < 4; k++) {
                        const sx_t p1 = {.what = https ? "검수 P1: 설정 명령의 늦은 ERROR" : "검수 P1: AT+QISDE=0 의 늦은 ERROR", .https = https,
                                         .deact_s = dd[di], .hide = hide, .act_ms = a4[ai], .slow_cmd = https ? kc[k] : "AT+QISDE=0",
                                         .slow_ms = https ? 4900u - 1200u * (uint32_t)k : qm[k], .slow_n = 1, .slow_err = true, .want_deact = 1};
                        sx_case(&p1);
                    }
                }
            }
        }
        /* q1: AT+QIACT=1 OK 뒤 IP 물음이 1 s 를 넘김(act_ipq) → 늦은 물음 대답 · 그 뒤 구분 명령 사이에 진짜 pdpdeact. 구분 명령이 끝난 뒤
         * act_done 이 끊김 표시를 지우기 전에 봐야 함 (전엔 끊긴 연결로 소켓 열기 5번 → 9). 대답 줄 6–10 번째 앞 (늦은 "+QIACT:" · OK · "Quectel" · OK · 그 뒤) */
        static const uint32_t qs[4] = {1500u, 3000u, 5000u, 12000u};
        for (int si = 0; si < 4; si++) {
            for (int k = 6; k <= 11; k++) {
                const sx_t q1 = {.what = "q1: IP 물음 늦음 · 그 뒤 진짜 pdpdeact", .https = https, .slow_cmd = "AT+QIACT?", .slow_after = "AT+QIACT=1",
                                 .slow_ms = qs[si], .slow_n = 1, .pd_line = k, .opt = true};
                sx_case(&q1);
            }
        }
        /* q2: AT+QIACT=1 OK 가 149.5 s · 136 s + IP 물음 16.8 s 늦음 — OK 뒤 구분 명령 · 물음 몫으로 더 기다림 (전엔 3) */
        const sx_t q2a = {.what = "q2: QIACT=1 OK 149.5 s", .https = https, .deact_s = 3, .act_ms = 149500, .want_deact = 1};
        sx_case(&q2a);
        const sx_t q2b = {.what = "q2: QIACT=1 OK 136 s + IP 물음 16.8 s 늦음", .https = https, .deact_s = 3, .act_ms = 136000,
                          .slow_cmd = "AT+QIACT?", .slow_after = "AT+QIACT=1", .slow_ms = 16800, .slow_n = 1, .want_deact = 1};
        sx_case(&q2b);
        /* q3: 다시 여는 길의 AT+CGMI 1 · 2 · 3 개가 표시 줄만 잃음 (OK 는 옴) × QIDEACT 0–30 s — 표시 줄 없이 OK 로만 끝난 구분 명령만큼 더 보냄 (전엔 멈춤 → 3) */
        static const uint32_t q3d[5] = {0u, 3u, 8u, 20u, 30u};
        for (int di = 0; di < 5; di++) {
            for (int ml = 1; ml <= 3; ml++) {
                const sx_t q3 = {.what = "q3: 구분 명령 표시 줄만 잃음", .https = https, .deact_s = q3d[di], .cgmi_ml = ml, .want_deact = 1};
                sx_case(&q3);
            }
        }
    }
    printf("7차: 확인 %d 중 실패 %d\n", checks - c0, fails - f0);
}

/* ---------- 12/7 8차 ----------
 * PROMPT: 보내기 명령(AT+QSSLSEND · AT+QISEND)의 '>' 가 1 s 넘게 늦음 · 끝내 ERROR · '>' 를 잃음. 모듈은 '>' 뒤 n 바이트를 본문으로 먹음 —
 *   7차 P1 구분 명령(9 B)이 본문 몫을 못 채워 표시 줄이 안 오고 열 때마다 60 s 를 넘겨 5번이면 끔(9) 이었음. 이젠 시간을 넘기면 n 바이트를 CR 로 채움
 *   (늦은 '>' 를 보면 그때 또) → 모듈이 명령 모드로 돌아오고 구분 명령이 통함. 줄 8개를 10 s 마다 넣고 다 닿아야 함.
 * TAIL_OUTN: UDP 처음 열기 — 꼬리 구분 명령(표시 줄 잃음)의 OK 가 셈 밖에서 AT+QISDE=0 대답으로 가고 out_n 을 0 으로 → 열기 앞 구분 명령 없이 열어
 *   늦은 QISDE ERROR 를 열기 실패로 셈. 이젠 꼬리가 남았으면 열기 앞에 구분 명령 */
static int r8_cases, r8_fails;
static uint32_t r8_reopen_max, r8_done_max;

static void r8_line(int https, int k, char *ln, size_t *n)
{
    if (https) {
        *n = (size_t)snprintf(ln, 600, "8992A03278A79D8B,5,0%dDD00000000000000000000F2000A0000000000", k);
    } else {
        *n = u_line(ln, 5, (unsigned)k, 21);
    }
}

/* 열린 연결에 보내기 명령이 늦음 (ev 0 = '>' 가 늦게 옴 · 1 = 늦게 ERROR · 2 = '>' 를 잃음) × times 번, 줄 8개를 10 s 마다 */
static void r8_prompt(int https, int ev, int times, uint32_t ms)
{
    static const char *en[3] = {"'>' 늦음", "늦은 ERROR", "'>' 잃음"};
    char ln[600];
    size_t n;
    const int f0 = fails;
    r8_cases++;
    printf("%s 길 (8차 PROMPT): 보내기 %s %u ms × %d\n", https ? "HTTPS" : "UDP", en[ev], (unsigned)ms, times);
    link_begin(https);
    lte_link_start(&L, now);
    for (int i = 0; i < 120 && !lte_link_up(&L); i++) { sx_steps(1); }
    ok("(열림)", lte_link_up(&L));
    sx_worst = 0;
    F.got_mask = 0;
    F.lost = F.fill_bytes = 0;
    if (ev == 2) {
        F.prompt_lose = times;
    } else {
        F.slow_cmd = https ? "AT+QSSLSEND=" : "AT+QISEND=";
        F.slow_after = NULL;
        F.slow_ms = ms;
        F.slow_n = times;
        F.slow_err = ev == 1;
    }
    const uint32_t r0 = L.link_reopens;
    for (int k = 0; k < 8; k++) {
        r8_line(https, k, ln, &n);
        ok("(줄 넣음)", lte_link_put(&L, ln, n));
        sx_steps(10);
    }
    int extra = 0;
    for (; extra < 150 && !(L.tx_len == 0u && L.awaiting == 0u && lte_link_up(&L)); extra++) { sx_steps(1); }
    printf("       (다시 엶 %u · 열기 %d · 끝까지 %d s 더 · 줄 %02X · 남은 %u B · 채움 CR %d · 데이터 %u · 오류 %u · 걸음 최악 %u ms)\n",
           (unsigned)(L.link_reopens - r0), opens(https), extra, (unsigned)(F.got_mask & 0xFFu), (unsigned)L.tx_len, F.fill_bytes,
           (unsigned)L.res.data, (unsigned)L.res.link_err, (unsigned)sx_worst);
    if (ev != 1) {
        ok("본문을 CR 로 채움 (시간 넘김 · 늦은 '>')", L.pr_fills >= (uint32_t)times && F.fill_bytes > 0);
    }
    if (ev == 2) {
        ok("'>' 를 정말 잃음", F.prompt_lose == 0 && F.lost == times);
    } else {
        ok("늦은 대답을 만듦", F.slow_n == 0);
    }
    ok("줄 8개 다 닿음 · 남은 것 없음", (F.got_mask & 0xFFu) == 0xFFu && L.tx_len == 0u);
    ok("연결 열림 · 데이터 7 · 안 꺼짐", lte_link_up(&L) && L.res.data == LTE_D_LINK_UP && !L.done && L.open_fails < LTE_LINK_RETRY_MAX);
    ok("걸음 하나 최악 30 s 안 (워치독)", sx_worst < 30000u);
    if (L.link_reopens - r0 > r8_reopen_max) {
        r8_reopen_max = L.link_reopens - r0;
    }
    if ((uint32_t)extra > r8_done_max) {
        r8_done_max = (uint32_t)extra;
    }
    F.slow_cmd = NULL;
    F.slow_n = 0;
    F.slow_err = false;
    F.prompt_lose = 0;
    lte_stop(&L);
    run(400);
    L.done = false;
    r8_fails += fails - f0;
}

/* TAIL_OUTN: UDP 처음 열기 — QIACT=1 13 s(그동안 구분 명령 2) · IP 물음 9.5 s 늦음(act_ipq) · 다음 묶음 구분 명령 2 중 둘째(4번째 AT+CGMI) cg ms 늦음 ·
 * mk 번째 AT+CGMI 표시 줄 잃음 · AT+QISDE=0 qs ms 뒤 ERROR */
static int r8_tail_bad;
static void r8_tail(uint32_t cg, int mk, uint32_t qs)
{
    const int f0 = fails;
    r8_cases++;
    printf("UDP 처음 열기 (8차 TAIL_OUTN): CGMI#4 %u ms · CGMI#%d 표시 줄 잃음 · QISDE ERROR %u ms\n", (unsigned)cg, mk, (unsigned)qs);
    link_begin(0);
    sx_worst = 0;
    F.act_ms = 13000u;
    F.slow_cmd = "AT+QIACT?";
    F.slow_after = "AT+QIACT=1";
    F.slow_ms = 9500u;
    F.slow_n = 1;
    F.slow_armed = false;
    memset(F.slows, 0, sizeof(F.slows));
    F.slows[0].cmd = "AT+CGMI";
    F.slows[0].occ = 4;
    F.slows[0].ms = cg;
    F.slows[1].cmd = "AT+QISDE=0";
    F.slows[1].occ = 1;
    F.slows[1].ms = qs;
    F.slows[1].err = true;
    F.lose_cmd = "AT+CGMI";
    F.lose_after = NULL;
    F.lose_occ = mk;
    F.lose_line = 0;
    F.lose_seen = F.lost = 0;
    F.lose_armed = false;
    const uint32_t t0 = now;
    log_clear();
    lte_link_start(&L, now);
    for (int i = 0; i < 400 && !L.done && !lte_link_up(&L); i++) { sx_steps(1); }
    printf("       (%u s · 구분 명령 %d · 잃은 줄 %d · 열기 %d · 못 연 셈 %u · 오류 %u · 꼬리 %u · 걸음 최악 %u ms)\n", (unsigned)(now - t0),
           F.cgmi_cmds, F.lost, F.udpopen_cmds, (unsigned)L.open_fails, (unsigned)L.res.link_err, (unsigned)L.bar_tail, (unsigned)sx_worst);
    ok("늦은 대답 · 잃은 줄을 만듦", F.slow_n == 0 && F.slows[0].seen >= 4 && F.slows[1].seen >= 1 && F.lost == 1);
    const bool good = lte_link_up(&L) && L.res.data == LTE_D_LINK_UP && L.res.link_err == 0u && F.udpopen_cmds == 1 && L.open_fails == 0u;
    if (!good) {
        r8_tail_bad++;
        printf("       명령 차례:\n%s", F.cmd_log);
    }
    ok("열림 · 오류 0 · 소켓 열기 한 번 (늦은 QISDE ERROR 를 열기 실패로 안 셈)", good);
    ok("걸음 하나 최악 30 s 안 (워치독)", sx_worst < 30000u);
    char ln[600];
    const size_t k = u_line(ln, 5, 13, 21);
    lte_link_put(&L, ln, k);
    const uint32_t ok0 = L.link_ok;
    sx_steps(4);
    ok("그 뒤 보내기 · 받음", L.link_ok > ok0 && L.tx_len == 0u);
    F.act_ms = 0;
    F.slow_cmd = F.slow_after = F.lose_cmd = NULL;
    F.slow_n = 0;
    memset(F.slows, 0, sizeof(F.slows));
    lte_stop(&L);
    run(400);
    L.done = false;
    r8_fails += fails - f0;
}

static void test_r8(void)
{
    const int c0 = checks, f0 = fails;
    r8_cases = r8_fails = r8_tail_bad = 0;
    r8_reopen_max = r8_done_max = 0;
    for (int https = 0; https < 2; https++) {
        for (int ev = 0; ev < 2; ev++) {
            for (int times = 1; times <= 3; times++) {
                for (uint32_t ms = 1100u; ms <= 12100u; ms += 1000u) {
                    r8_prompt(https, ev, times, ms);
                }
            }
        }
        for (int times = 1; times <= 3; times++) {
            r8_prompt(https, 2, times, 0u);
        }
    }
    printf("8차 PROMPT: 경우 %d · 다시 엶 최대 %u · 줄 넣은 뒤 다 받기까지 최대 %u s 더\n", r8_cases, (unsigned)r8_reopen_max, (unsigned)r8_done_max);
    for (uint32_t cg = 1100u; cg <= 1400u; cg += 100u) {
        for (int mk = 1; mk <= 4; mk++) {
            for (uint32_t qs = 1200u; qs <= 2400u; qs += 400u) {
                r8_tail(cg, mk, qs);
            }
        }
    }
    printf("8차: 경우 %d · TAIL 실패 %d · 확인 %d 중 실패 %d\n", r8_cases, r8_tail_bad, checks - c0, fails - f0);
}

/* ---------- 12/7 9차 ----------
 * COMBO: 같은 보내기 명령이 늦고(1 s 넘게 — 바로 채운 CR 은 모듈이 명령을 하는 중이라 명령 모드에서 버려짐) '>' 도 잃음 → 모듈은 '>' 없이 본문을
 *   기다리고 늦은 '>' 가 없어 둘째 채움도 없음 → 뒤 명령(닫기 · QIDEACT · 구분 명령 · QPOWD)이 본문으로 먹힘. 그사이 pdpdeact 면 줄 0 · 꺼짐.
 *   이젠 그 보내기의 끝 줄(셈 자리) · 늦은 '>' · 뒤 묶음 표시 줄을 볼 때까지 채움 몫을 두고, 명령을 쓸 때마다 앞에 채움 → 먹히는 명령 없음.
 * TAIL: 처음 열기 설정 명령의 늦은 ERROR 로 셈이 켜진 때 첫 AT+CGMI 두 줄을 다 잃으면 가짜 꼬리 1 — 다시 열 때마다 구분 명령 2개 · 9 s.
 * REBOOT: 보내기 명령이 늦는 동안 MCU 만 다시 켜짐 → 늦은 '>' 뒤 모듈이 첫 "AT" 를 본문으로 먹어 'AT 대답 없음'(PWRKEY 로 끔) */
static int r9_cases, r9_fails, r9_lim;
static uint32_t r9_done_max, r9_worst;

/* 줄 8개를 gap[k] 초 사이로 넣음. pd ≥ 0 이면 첫 줄 뒤 pd 걸음에 pdpdeact */
static void r9_combo(int https, uint32_t ms, int sn, int plose, int pd, const int gap[8], const char *what, int pdl, int ulose)
{
    char ln[600];
    size_t n;
    const int f0 = fails;
    r9_cases++;
    link_begin(https);
    F.deact_delay = 3;
    lte_link_start(&L, now);
    for (int i = 0; i < 120 && !lte_link_up(&L); i++) { sx_steps(1); }
    ok("(열림)", lte_link_up(&L));
    sx_worst = 0;
    F.got_mask = 0;
    F.lost = F.fill_bytes = F.eaten = 0;
    F.slow_cmd = https ? "AT+QSSLSEND=" : "AT+QISEND=";
    F.slow_after = NULL;
    F.slow_ms = ms;
    F.slow_n = sn;
    F.slow_err = false;
    F.prompt_lose = plose;
    F.pdp_line = pdl;                           /* 0 아니면 이 번째 대답 줄 앞에 진짜 pdpdeact */
    F.udp_lose = https ? 0 : ulose;             /* UDP 대답 잃음 (서버는 받음) */
    const uint32_t r0 = L.link_reopens;
    int st = 0;
    for (int k = 0; k < 8; k++) {
        r8_line(https, k, ln, &n);
        lte_link_put(&L, ln, n);
        for (int j = 0; j < gap[k]; j++, st++) {
            if (st == pd) {
                fake_lte_pdpdeact(&F);
            }
            sx_steps(1);
        }
    }
    int extra = 0;
    for (; extra < 300 && !L.done && !(L.tx_len == 0u && L.awaiting == 0u && lte_link_up(&L)); extra++) { sx_steps(1); }
    const bool good = (F.got_mask & 0xFFu) == 0xFFu && L.tx_len == 0u && lte_link_up(&L) && L.res.data == LTE_D_LINK_UP && !L.done;
    printf("%s 길 (9차 %s): 보내기 %u ms × %d · '>' 잃음 %d · pdpdeact %d · 줄 자리 %d · UDP 대답 잃음 %d → 먹힘 %d · 다시 엶 %u · 줄 %02X · 데이터 %u · 오류 %u · "
           "꼬리 %u · 구분 명령 %d · %d s 더 · 걸음 최악 %u ms\n",
           https ? "HTTPS" : "UDP", what, (unsigned)ms, sn, plose, pd, pdl, ulose, F.eaten, (unsigned)(L.link_reopens - r0), (unsigned)(F.got_mask & 0xFFu),
           (unsigned)L.res.data, (unsigned)L.res.link_err, (unsigned)L.bar_tail, F.cgmi_cmds, extra, (unsigned)sx_worst);
    ok("꼬리가 안 쌓임 (많아야 1)", L.bar_tail <= 1u);
    ok("늦은 보내기 · '>' 잃음을 만듦 (첫 보내기에 겹침)", F.slow_n < sn && F.prompt_lose < plose);
    ok("본문으로 먹힌 명령 없음 · 모듈이 본문을 기다리는 채 안 남음", F.eaten == 0 && F.raw_left == 0);
    ok("걸음 하나 최악 30 s 안 (워치독)", sx_worst < 30000u);
    if (L.done && L.res.link_err == 4u && L.open_fails >= LTE_LINK_RETRY_MAX) {
        r9_lim++;                               /* 열 때마다 끊김 · 늦음 — 잇달아 5번 한도 (설계, 먹힘은 위에서 봄) */
    } else {
        ok("줄 8개 다 닿음 · 연결 열림 · 데이터 7 · 안 꺼짐", good);
    }
    if ((uint32_t)extra > r9_done_max) {
        r9_done_max = (uint32_t)extra;
    }
    if (sx_worst > r9_worst) {
        r9_worst = sx_worst;
    }
    F.slow_cmd = NULL;
    F.slow_n = 0;
    F.prompt_lose = 0;
    F.deact_delay = 0;
    F.pdp_line = 0;
    F.udp_lose = 0;
    lte_stop(&L);
    run(400);
    L.done = false;
    r9_fails += fails - f0;
}

/* 처음 열기에서 설정 명령(UDP AT+QISDE=0 · HTTPS "sni")이 1.2 s 늦게 ERROR · 첫 AT+CGMI 두 줄을 다 잃음 → 그 뒤 '닫힘' 알림으로 5번 다시 엶 */
static uint32_t r9_tail_max;
static void r9_tail(int https, uint32_t qs)
{
    char ln[600];
    size_t n;
    const int f0 = fails;
    r9_cases++;
    link_begin(https);
    sx_worst = 0;
    memset(F.slows, 0, sizeof(F.slows));
    F.slows[0].cmd = https ? "AT+QSSLCFG=\"sni\"" : "AT+QISDE=0";
    F.slows[0].occ = 1;
    F.slows[0].ms = qs;
    F.slows[0].err = true;
    F.lose_cmd = F.lose2_cmd = "AT+CGMI";
    F.lose_after = F.lose2_after = NULL;
    F.lose_occ = F.lose2_occ = 1;
    F.lose_line = 0;
    F.lose2_line = -1;
    F.lose_seen = F.lose2_seen = F.lost = 0;
    F.lose_armed = F.lose2_armed = false;
    lte_link_start(&L, now);
    for (int i = 0; i < 200 && !L.done && !lte_link_up(&L); i++) { sx_steps(1); }
    ok("(열림)", lte_link_up(&L));
    const int lost = F.lost;
    uint32_t wmax = 0;
    int cg_max = 0;
    for (int r = 0; r < 5 && lte_link_up(&L); r++) {
        r8_line(https, r, ln, &n);
        lte_link_put(&L, ln, n);
        sx_steps(4);
        fake_lte_urc(&F, https ? "\r\n+QSSLURC: \"closed\",0\r\n" : "\r\n+QIURC: \"closed\",0\r\n");
        sx_steps(1);
        const uint32_t t0 = now;
        const int c0 = F.cgmi_cmds;
        for (int i = 0; i < 120 && !L.done && !(lte_link_up(&L) && L.state == LTE_S_LINK); i++) { sx_steps(1); }
        if (now - t0 > wmax) {
            wmax = now - t0;
        }
        if (F.cgmi_cmds - c0 > cg_max) {
            cg_max = F.cgmi_cmds - c0;
        }
    }
    printf("%s 길 (9차 TAIL): 처음 열기 설정 ERROR %u ms 늦음 · 첫 AT+CGMI 두 줄 잃음(%d) → 다시 엶 5번 최대 %u s · 구분 명령 최대 %d · 꼬리 %u · 걸음 최악 %u ms\n",
           https ? "HTTPS" : "UDP", (unsigned)qs, lost, (unsigned)wmax, cg_max, (unsigned)L.bar_tail, (unsigned)sx_worst);
    ok("연결 열림 · 데이터 7 · 오류 0", lte_link_up(&L) && L.res.data == LTE_D_LINK_UP && L.res.link_err == 0u);
    ok("두 줄을 정말 잃음", lost == 2);
    /* 가짜 꼬리 1 은 못 가림 (두 줄을 다 잃은 것과 아주 늦은 것이 같아 보임) — 다시 열 때마다 구분 명령 2 · 꼬리 없을 때(3 s)보다 1 s 만 더.
     * 8차는 LTE_BAR_S 를 기다려 8 s */
    ok("다시 열기 4 s 안 · 구분 명령 많아야 2", wmax <= 4u && cg_max <= 2);
    ok("걸음 하나 최악 30 s 안 (워치독)", sx_worst < 30000u);
    if (wmax > r9_tail_max) {
        r9_tail_max = wmax;
    }
    memset(F.slows, 0, sizeof(F.slows));
    F.lose_cmd = F.lose2_cmd = NULL;
    lte_stop(&L);
    run(400);
    L.done = false;
    r9_fails += fails - f0;
}

/* 열린 연결에서 보내기 명령이 ms 늦게 '>' (lose 면 '>' 도 잃음) — 그 사이 k 걸음 뒤 MCU 만 다시 켜짐 → 처음부터 다시 엶 */
static int r9_reboot_na;
static void r9_reboot(int https, uint32_t ms, int lose, int k)
{
    char ln[600];
    size_t n;
    const int f0 = fails;
    r9_cases++;
    link_begin(https);
    lte_link_start(&L, now);
    for (int i = 0; i < 120 && !lte_link_up(&L); i++) { sx_steps(1); }
    ok("(열림)", lte_link_up(&L));
    F.slow_cmd = https ? "AT+QSSLSEND=" : "AT+QISEND=";
    F.slow_after = NULL;
    F.slow_ms = ms;
    F.slow_n = 1;
    F.slow_err = false;
    F.prompt_lose = lose;
    F.eaten = 0;
    r8_line(https, 1, ln, &n);
    lte_link_put(&L, ln, n);
    sx_steps(k);
    /* MCU 만 다시 켜짐: 드라이버는 처음부터 (모듈은 켜진 채 · 하던 보내기를 이어 함) */
    lte_io_t io;
    fake_lte_io(&F, &io);
    lte_init(&L, &io);
    if (https) {
        lte_link_cfg(&L, "h.example.com", "/lte/t");
    } else {
        lte_link_cfg_udp(&L, "udp.example.com", 8092, U_EUI, u_key, 50000u);
        lte_udp_ctr_allow(&L, 200000u);
    }
    sx_worst = 0;
    F.got_mask = 0;
    lte_link_start(&L, now);
    for (int i = 0; i < 300 && !lte_link_up(&L) && !L.done; i++) { sx_steps(1); }
    lte_link_put(&L, ln, n);
    for (int i = 0; i < 30 && lte_link_up(&L) && L.tx_len > 0u; i++) { sx_steps(1); }
    printf("%s 길 (9차 REBOOT): 보내기 '>' %u ms 늦음%s · %d 걸음 뒤 MCU 만 다시 켜짐 → 코드 %u · 데이터 %u · 먹힘 %d · 줄 %02X · 걸음 최악 %u ms\n",
           https ? "HTTPS" : "UDP", (unsigned)ms, lose ? " · '>' 잃음" : "", k, (unsigned)L.res.code, (unsigned)L.res.data, F.eaten,
           (unsigned)(F.got_mask & 0xFFu), (unsigned)sx_worst);
    ok("다시 켜진 뒤 열림 · 데이터 7 · 줄 닿음 (AT 를 본문으로 안 먹힘)", lte_link_up(&L) && L.res.data == LTE_D_LINK_UP && (F.got_mask & 2u) != 0u);
    ok("걸음 하나 최악 30 s 안 (워치독)", sx_worst < 30000u);
    F.slow_cmd = NULL;
    F.slow_n = 0;
    F.prompt_lose = 0;
    lte_stop(&L);
    run(400);
    L.done = false;
    r9_fails += fails - f0;
}

/* REBOOT 2 (무작위 시험에서 찾음): 읽기 명령(AT+QSSLRECV · AT+QIRD)이 rd ms 늦는 동안 보내기 명령을 씀 → 뒤에 줄 섬 · '>' 잃음 → k 걸음 뒤 MCU 만
 * 다시 켜짐. 새 드라이버의 "AT" 는 읽기 명령의 늦은 OK 를 제 대답으로 받을 수 있음 → 그 뒤 ATE0 · 켠 뒤 명령이 본문으로 먹힘 (첫 AT 앞에만 채우면 못 막음) */
static void r9_reboot2(int https, uint32_t rd, int k)
{
    char ln[600];
    size_t n;
    const int f0 = fails;
    r9_cases++;
    link_begin(https);
    lte_link_start(&L, now);
    for (int i = 0; i < 120 && !lte_link_up(&L); i++) { sx_steps(1); }
    ok("(열림)", lte_link_up(&L));
    memset(F.slows, 0, sizeof(F.slows));
    F.slows[0].cmd = https ? "AT+QSSLRECV=" : "AT+QIRD=";
    F.slows[0].occ = 1;
    F.slows[0].ms = rd;
    F.prompt_lose = 1;
    F.eaten = 0;
    fake_lte_urc(&F, https ? "\r\n+QSSLURC: \"recv\",0\r\n" : "\r\n+QIURC: \"recv\",0\r\n");
    r8_line(https, 2, ln, &n);
    lte_link_put(&L, ln, n);
    sx_steps(k);
    lte_io_t io;
    fake_lte_io(&F, &io);
    lte_init(&L, &io);
    if (https) {
        lte_link_cfg(&L, "h.example.com", "/lte/t");
    } else {
        lte_link_cfg_udp(&L, "udp.example.com", 8092, U_EUI, u_key, 50000u);
        lte_udp_ctr_allow(&L, 200000u);
    }
    sx_worst = 0;
    F.got_mask = 0;
    lte_link_start(&L, now);
    for (int i = 0; i < 300 && !lte_link_up(&L) && !L.done; i++) { sx_steps(1); }
    lte_link_put(&L, ln, n);
    for (int i = 0; i < 30 && lte_link_up(&L) && L.tx_len > 0u; i++) { sx_steps(1); }
    printf("%s 길 (9차 REBOOT 2): 읽기 %u ms 늦음 · 그 뒤 보내기 '>' 잃음 · %d 걸음 뒤 MCU 만 다시 켜짐 → 코드 %u · 데이터 %u · 먹힘 %d · 줄 %02X · 걸음 최악 %u ms\n",
           https ? "HTTPS" : "UDP", (unsigned)rd, k, (unsigned)L.res.code, (unsigned)L.res.data, F.eaten, (unsigned)(F.got_mask & 0xFFu), (unsigned)sx_worst);
    ok("본문으로 먹힌 명령 없음", F.eaten == 0 && F.raw_left == 0);
    ok("다시 켜진 뒤 열림 · 데이터 7 · 줄 닿음", lte_link_up(&L) && L.res.data == LTE_D_LINK_UP && (F.got_mask & 4u) != 0u);
    ok("걸음 하나 최악 30 s 안 (워치독)", sx_worst < 30000u);
    memset(F.slows, 0, sizeof(F.slows));
    F.prompt_lose = 0;
    lte_stop(&L);
    run(400);
    L.done = false;
    r9_fails += fails - f0;
}

static void test_r9(void)
{
    const int c0 = checks, f0 = fails;
    r9_cases = r9_fails = r9_lim = r9_reboot_na = 0;
    r9_done_max = r9_worst = r9_tail_max = 0;
    static const int g10[8] = {10, 10, 10, 10, 10, 10, 10, 10};
    /* COMBO (검수 s2): 늦은 보내기 1.1–20 s × 1–2번 · '>' 잃음 1–2번 × pdpdeact 없음 · 첫 줄 뒤 0–27 걸음 (QIDEACT 3 s) */
    static const uint32_t cm[5] = {1100u, 2100u, 4950u, 9100u, 20000u};
    static const int pds[10] = {-1, 0, 1, 2, 3, 5, 8, 13, 20, 27};
    for (int https = 0; https < 2; https++) {
        for (int mi = 0; mi < 5; mi++) {
            for (int sn = 1; sn <= 2; sn++) {
                for (int pl = 1; pl <= 2; pl++) {
                    for (int pi = 0; pi < 10; pi++) {
                        r9_combo(https, cm[mi], sn, pl, pds[pi], g10, "COMBO", 0, 0);
                    }
                }
            }
        }
    }
    /* s10 (1): 보내기 4.95 s × 2 · '>' 잃음 2 · 줄 사이 1–12 s (시드마다) */
    uint32_t seed = 1900u;
    for (int https = 0; https < 2; https++) {
        for (int r = 0; r < 20; r++) {
            int gap[8];
            for (int k = 0; k < 8; k++) {
                seed = seed * 1103515245u + 12345u;
                gap[k] = 1 + (int)((seed >> 16) % 12u);
            }
            r9_combo(https, r < 10 ? 4950u : 1100u + 600u * (uint32_t)r, 2, 2, -1, gap, "s10 간격", 0, 0);
        }
    }
    /* s10 (2): 보내기 4.3 s 늦음 + '>' 잃음 + 진짜 pdpdeact(대답 줄 20–36 번째 앞) + UDP 대답 잃음 2 — 구분 명령이 본문으로 먹혀 꼬리가 3 → 9 로
     * 불고 열 때마다 AT+CGMI 4개를 더 보내 5번 한도로 끔(9)이었음 */
    for (int https = 0; https < 2; https++) {
        for (int pdl = 20; pdl <= 36; pdl += 2) {
            r9_combo(https, 4299u, 1, 1, -1, g10, "s10 꼬리", pdl, 2);
        }
    }
    printf("9차 COMBO: 경우 %d · 5번 한도로 끔 %d · 줄 넣은 뒤 끝까지 최대 %u s · 걸음 최악 %u ms\n", r9_cases, r9_lim, (unsigned)r9_done_max,
           (unsigned)r9_worst);
    /* TAIL (검수 s9): 설정 ERROR 1.2 · 1.8 · 2.4 s 늦음 · 첫 AT+CGMI 두 줄 잃음 */
    for (int https = 0; https < 2; https++) {
        for (uint32_t qs = 1200u; qs <= 2400u; qs += 600u) {
            r9_tail(https, qs);
        }
    }
    printf("9차 TAIL: 다시 열기 최대 %u s\n", (unsigned)r9_tail_max);
    /* REBOOT (검수 s7): '>' 3.1 · 6.1 · 12.1 s 늦음 (· 잃음) × 1–11 걸음 뒤 MCU 만 다시 켜짐 */
    static const uint32_t rm[3] = {3100u, 6100u, 12100u};
    for (int https = 0; https < 2; https++) {
        for (int mi = 0; mi < 3; mi++) {
            for (int lose = 0; lose < 2; lose++) {
                for (int k = 1; k <= 11 && (uint32_t)k * 1000u < rm[mi] + 1000u; k++) {
                    r9_reboot(https, rm[mi], lose, k);
                }
            }
        }
    }
    for (int https = 0; https < 2; https++) {
        for (uint32_t rd = 3000u; rd <= 9000u; rd += 3000u) {
            for (int k = 1; k <= 8; k++) {
                r9_reboot2(https, rd, k);
            }
        }
    }
    printf("9차: 경우 %d · 실패 확인 %d · 확인 %d 중 실패 %d\n", r9_cases, r9_fails, checks - c0, fails - f0);
}

/* ---------- 12/7 10차 ---------- */
static int r10_cases, r10_fails;
static uint32_t r10_worst;

/* 걸음마다 UART 시간까지 셈: 잰 ms + 쓴 바이트 × 10 비트 / 115200 bps */
static uint32_t r10_wu;
static void r10_steps(int n)
{
    for (int i = 0; i < n; i++) {
        now++;
        const uint32_t m0 = F.ms;
        const long b0 = F.wr_bytes;
        lte_step(&L, now);
        if (F.ms - m0 > sx_worst) {
            sx_worst = F.ms - m0;
        }
        const uint32_t u = (F.ms - m0) + (uint32_t)((F.wr_bytes - b0) * 10000L / 115200L);
        if (u > r10_wu) {
            r10_wu = u;
        }
    }
}

/* EARLY_CLEAR (HTTPS): 서버 본문 body(NULL = 기본 JSON) — 첫 AT+QSSLRECV rd ms 늦음 · send_ms 면 둘째 AT+QSSLSEND 도 늦음 · '>' plose 번 잃음.
 * 줄 0 넣고 d 걸음 뒤 줄 1, 그 뒤 줄 2–7 을 10 s 마다. 늦은 읽기 대답의 본문 줄("OK" · "ERROR" · "SEND OK")을 끝 줄로 세면 채움 몫을 일찍 지워
 * 늦은 '>' 를 안 채우고 뒤 명령(QSSLCLOSE · QSSLCFG)이 본문으로 먹혔음 */
static void r10_https(const char *body, uint32_t rd, uint32_t send_ms, int plose, int d)
{
    char ln[600];
    size_t n;
    const int f0 = fails;
    r10_cases++;
    link_begin(1);
    F.body_cb = body_fixed;
    srv_body = body;
    lte_link_start(&L, now);
    for (int i = 0; i < 120 && !lte_link_up(&L); i++) { r10_steps(1); }
    ok("(열림)", lte_link_up(&L));
    sx_worst = r10_wu = 0;
    F.got_mask = 0;
    F.lost = F.eaten = 0;
    memset(F.slows, 0, sizeof(F.slows));
    F.slows[0].cmd = "AT+QSSLRECV=";
    F.slows[0].occ = 1;
    F.slows[0].ms = rd;
    if (send_ms > 0u) {
        F.slows[1].cmd = "AT+QSSLSEND=";
        F.slows[1].occ = 2;
        F.slows[1].ms = send_ms;
    }
    F.prompt_lose = plose;
    const uint32_t r0 = L.link_reopens;
    for (int k = 0; k < 8; k++) {
        r8_line(1, k, ln, &n);
        lte_link_put(&L, ln, n);
        r10_steps(k == 0 ? d : 10);
    }
    int extra = 0;
    for (; extra < 300 && !L.done && !(L.tx_len == 0u && L.awaiting == 0u && lte_link_up(&L)); extra++) { r10_steps(1); }
    printf("HTTPS 길 (10차 EARLY_CLEAR): 본문 %s · 읽기 %u ms 늦음 · 보내기 %u ms · '>' 잃음 %d · 줄 1 은 %d 걸음 뒤 → 먹힘 %d · 다시 엶 %u · 줄 %02X · "
           "데이터 %u · %d s 더 · 걸음 최악 %u ms (UART 더해 %u)\n",
           body != NULL ? body : "(JSON)", (unsigned)rd, (unsigned)send_ms, plose, d, F.eaten, (unsigned)(L.link_reopens - r0),
           (unsigned)(F.got_mask & 0xFFu), (unsigned)L.res.data, extra, (unsigned)sx_worst, (unsigned)r10_wu);
    ok("늦은 읽기를 만듦", F.slows[0].seen >= 1 && F.prompt_lose == 0);
    ok("본문으로 먹힌 명령 없음 · 모듈이 본문을 기다리는 채 안 남음", F.eaten == 0 && F.raw_left == 0);
    ok("줄 8개 다 닿음 · 연결 열림 · 데이터 7 · 안 꺼짐", (F.got_mask & 0xFFu) == 0xFFu && L.tx_len == 0u && lte_link_up(&L) &&
                                                          L.res.data == LTE_D_LINK_UP && !L.done);
    ok("걸음 하나 최악 30 s 안 (워치독, UART 시간 더해)", r10_wu < 30000u);
    if (r10_wu > r10_worst) {
        r10_worst = r10_wu;
    }
    memset(F.slows, 0, sizeof(F.slows));
    F.prompt_lose = 0;
    F.body_cb = NULL;
    srv_body = NULL;
    lte_stop(&L);
    run(400);
    L.done = false;
    r10_fails += fails - f0;
}

/* EARLY_CLEAR (UDP): 대답 앞에 남의 데이터그램(줄 꼴 "OK" · "SEND OK" · "ERROR" · 줄 첫 '>')이 옴 — 그것을 읽는 AT+QIRD 가 rd ms 늦음.
 * 늦은 "+QIRD: n" 뒤 바이트를 줄로 읽으면 끝 줄로 세거나 '>' 로 봄. 이젠 데이터로 모아 두고 뒤에 훑음 (대답이면 받음) */
static void r10_udp(int ev, uint32_t rd, int occ, int plose, uint32_t send_ms)
{
    static const char *ev_s[4] = {"\r\nOK\r\n", "\r\nSEND OK\r\n> ", "\r\nERROR\r\n>", "> \r\nOK\r\n\r\nSEND FAIL\r\n>\r\nOK\r\n"};
    char ln[600];
    const int f0 = fails;
    r10_cases++;
    link_begin(0);
    lte_link_start(&L, now);
    for (int i = 0; i < 120 && !lte_link_up(&L); i++) { r10_steps(1); }
    ok("(열림)", lte_link_up(&L));
    sx_worst = r10_wu = 0;
    F.got_mask = 0;
    F.lost = F.eaten = 0;
    memset(F.slows, 0, sizeof(F.slows));
    F.slows[0].cmd = "AT+QIRD=";
    F.slows[0].occ = occ;
    F.slows[0].ms = rd;
    if (send_ms > 0u) {
        F.slows[1].cmd = "AT+QISEND=";
        F.slows[1].occ = 2;
        F.slows[1].ms = send_ms;
    }
    F.prompt_lose = plose;
    const size_t el = strlen(ev_s[ev]);
    memcpy(F.udp_foreign, ev_s[ev], el);
    F.udp_foreign_len = (int)el;
    const uint32_t r0 = L.link_reopens;
    for (int k = 0; k < 8; k++) {
        if (k == 4) {
            memcpy(F.udp_foreign, ev_s[ev], el);    /* 한 번 더 (늦은 읽기 없이 — 줄 꼴 데이터가 제때 와도) */
            F.udp_foreign_len = (int)el;
        }
        const size_t m = u_line(ln, 5, (unsigned)k, 21);
        lte_link_put(&L, ln, m);
        r10_steps(k == 0 ? 1 : 10);
    }
    int extra = 0;
    for (; extra < 300 && !L.done && !(L.tx_len == 0u && L.awaiting == 0u && lte_link_up(&L)); extra++) { r10_steps(1); }
    printf("UDP 길 (10차 EARLY_CLEAR): 남의 데이터그램 %d · AT+QIRD %d 번째 %u ms 늦음 · '>' 잃음 %d · 보내기 %u ms → 먹힘 %d · 다시 엶 %u · 줄 %02X · 데이터 %u · "
           "%d s 더 · 걸음 최악 %u ms (UART 더해 %u)\n",
           ev, occ, (unsigned)rd, plose, (unsigned)send_ms, F.eaten, (unsigned)(L.link_reopens - r0), (unsigned)(F.got_mask & 0xFFu),
           (unsigned)L.res.data, extra, (unsigned)sx_worst, (unsigned)r10_wu);
    ok("늦은 읽기를 만듦", F.slows[0].seen >= occ && F.prompt_lose == 0);
    ok("본문으로 먹힌 명령 없음 · 모듈이 본문을 기다리는 채 안 남음", F.eaten == 0 && F.raw_left == 0);
    ok("줄 8개 다 닿음 · 연결 열림 · 데이터 7 · 안 꺼짐", (F.got_mask & 0xFFu) == 0xFFu && L.tx_len == 0u && lte_link_up(&L) &&
                                                          L.res.data == LTE_D_LINK_UP && !L.done);
    if (send_ms == 0u && plose == 0) {
        ok("늦은 읽기 대답도 데이터로 받음 — 다시 안 엶", L.link_reopens == r0);
    }
    ok("걸음 하나 최악 30 s 안 (워치독, UART 시간 더해)", r10_wu < 30000u);
    if (r10_wu > r10_worst) {
        r10_worst = r10_wu;
    }
    memset(F.slows, 0, sizeof(F.slows));
    F.prompt_lose = 0;
    F.udp_foreign_len = 0;
    lte_stop(&L);
    run(400);
    L.done = false;
    r10_fails += fails - f0;
}

/* WATCHDOG (SIM 걸음): 모듈에 옛 APN → 비우고 AT+CFUN=4 · AT+CFUN=1, 두 OK 를 다 잃음 + 앞 명령 slow 개가 990 ms (제때지만 느림).
 * reboot 면 MCU 만 다시 켜짐(이미 켜진 모듈 — 명령마다 1200 B 채움). 한 걸음이 15 + 15 s + α 로 IWDG 30 s 를 넘었음 */
static void r10_sim(int reboot, int slow)
{
    static const char *sc[4] = {"AT+CPIN?", "AT+CEREG=3", "AT+QICSGP=1", "AT+QICSGP=1,"};
    const int f0 = fails;
    r10_cases++;
    fresh();
    snprintf(F.apn, sizeof(F.apn), "%s", "data.mono");
    F.apn_blocks = true;
    if (reboot) {
        lte_start(&L, now);
        for (int i = 0; i < 60 && L.state != LTE_S_MODE; i++) { r10_steps(1); }
        lte_io_t io;
        fake_lte_io(&F, &io);
        lte_init(&L, &io);                      /* MCU 만 다시 켜짐 — 모듈은 켜진 채 */
    }
    memset(F.slows, 0, sizeof(F.slows));
    for (int i = 0; i < slow && i < 4; i++) {
        F.slows[i].cmd = sc[i];
        F.slows[i].occ = 1;
        F.slows[i].ms = 990u;
    }
    F.lose_cmd = "AT+CFUN=4";
    F.lose2_cmd = "AT+CFUN=1";
    F.lose_after = F.lose2_after = NULL;
    F.lose_occ = F.lose2_occ = 1;
    F.lose_line = F.lose2_line = -1;
    F.lose_seen = F.lose2_seen = F.lost = 0;
    F.lose_armed = F.lose2_armed = false;
    sx_worst = r10_wu = 0;
    ok("(시작)", lte_start(&L, now));
    const bool on0 = reboot != 0;
    for (int i = 0; i < 400 && lte_busy(&L); i++) { r10_steps(1); }
    printf("SIM 걸음 (10차 WATCHDOG): %s · 앞 명령 %d 개 990 ms · AT+CFUN 두 OK 잃음(%d) → 코드 %u · APN 비움 %d · CFUN %d · 걸음 최악 %u ms (UART 더해 %u)\n",
           on0 ? "MCU 만 다시 켜짐" : "처음 켬", slow, F.lost, (unsigned)L.res.code, (int)L.res.apn_reset, F.cfun_cmds, (unsigned)sx_worst,
           (unsigned)r10_wu);
    ok("두 OK 를 정말 잃음 · APN 비우고 CFUN=4 · CFUN=1 차례대로", F.lost == 2 && L.res.apn_reset && F.cfun_cmds == 2 &&
                                                                    before("AT+CFUN=4", "AT+CFUN=1") && F.apn[0] == '\0');
    ok("망 등록됨 · 꺼짐", L.res.code == LTE_R_OK && (L.res.reg == 1u || L.res.reg == 5u) && !F.on);
    ok("걸음 하나 최악 넉넉히 30 s 안 (UART 시간 더해 25 s 안)", r10_wu < 25000u);
    if (r10_wu > r10_worst) {
        r10_worst = r10_wu;
    }
    memset(F.slows, 0, sizeof(F.slows));
    F.lose_cmd = F.lose2_cmd = NULL;
    L.done = false;
    r10_fails += fails - f0;
}

static void test_r10(void)
{
    const int c0 = checks, f0 = fails;
    r10_cases = r10_fails = 0;
    r10_worst = 0;
    static const char *bodies[4] = {"OK", "ERROR", "SEND OK", NULL};
    /* s3 그리드: 본문 OK · ERROR · SEND OK × 읽기 1.5 · 2.5 · 3.5 s 늦음 × '>' 잃음 0 · 1 (줄 1 은 다음 걸음) */
    for (int b = 0; b < 3; b++) {
        for (uint32_t rd = 1500u; rd <= 3500u; rd += 1000u) {
            for (int pl = 0; pl < 2; pl++) {
                r10_https(bodies[b], rd, 0u, pl, 1);
            }
        }
    }
    /* s9 · 넓힌 그리드: 읽기 1.1–5 s × 둘째 보내기 0 · 1.5 · 2.5 · 4 s 늦음 × 줄 1 은 1–3 걸음 뒤 × '>' 잃음 0 · 1 × 본문 4 가지 */
    static const uint32_t rds[5] = {1100u, 1500u, 2500u, 3500u, 5000u};
    static const uint32_t sds[4] = {0u, 1500u, 2500u, 4000u};
    for (int b = 0; b < 4; b++) {
        for (int ri = 0; ri < 5; ri++) {
            for (int si = 0; si < 4; si++) {
                for (int d = 1; d <= 3; d++) {
                    for (int pl = 0; pl < 2; pl++) {
                        r10_https(bodies[b], rds[ri], sds[si], pl, d);
                    }
                }
            }
        }
    }
    /* UDP: 줄 꼴 데이터그램 4 가지 × QIRD 1 · 2 번째 × 1.5–5 s 늦음 × '>' 잃음 0 · 1 × 둘째 보내기 0 · 2.5 s 늦음 */
    for (int ev = 0; ev < 4; ev++) {
        for (int occ = 1; occ <= 2; occ++) {
            for (int ri = 1; ri < 5; ri++) {
                for (int pl = 0; pl < 2; pl++) {
                    for (int si = 0; si < 2; si++) {
                        r10_udp(ev, rds[ri], occ, pl, si ? 2500u : 0u);
                    }
                }
            }
        }
    }
    /* WATCHDOG: 처음 켬 · MCU 만 다시 켜짐 × 앞 명령 0–4 개 느림 */
    for (int rb = 0; rb < 2; rb++) {
        for (int s = 0; s <= 4; s++) {
            r10_sim(rb, s);
        }
    }
    printf("10차: 경우 %d · 실패 확인 %d · 걸음 최악(UART 더해) %u ms · 확인 %d 중 실패 %d\n", r10_cases, r10_fails, (unsigned)r10_worst, checks - c0,
           fails - f0);
}

/* ---------- 12/7 11차 ---------- */
static int r11_cases, r11_fails;
static uint32_t r11_worst;
static int r11_nl;                      /* 서버 본문 F 줄 수 (0 = 기본 JSON) */
static int r11_fok, r11_fbad;           /* 받은 F 줄: 온전 · 깨짐 */

static int body_r11(void *ctx, const char *req, char *out, int cap)
{
    (void)ctx;
    (void)req;
    int n = 0;
    for (int i = 0; i < r11_nl && n < cap - 120; i++) {
        char ln[128];
        f_line((unsigned)i, ln);
        n += snprintf(out + n, (size_t)(cap - n), "%s\n", ln);
    }
    return n;
}

static void r11_on_line(void *ctx, const char *line)
{
    (void)ctx;
    char want[128];
    unsigned idx = 0;
    if (line[0] == 'F' && sscanf(line, "F,%4X,", &idx) == 1) {
        f_line(idx, want);
        if (strcmp(line, want) == 0) {
            r11_fok++;
            return;
        }
    }
    r11_fbad++;
}

/* DATN (HTTPS): 서버 본문 nl 개 F 줄(0 = JSON) · 데이터가 있는 occ 번째 AT+QSSLRECV 대답의 데이터에서 at 부터 n 바이트(line ≥ 0 이면 그 줄)를 잃음 ·
 * 첫 읽기 rd ms 늦음. 10차는 남은 dat_n 이 뒤 모듈 줄(끝 OK · '>' · SEND OK · 구분 명령)을 데이터로 먹고 다시 열어도 안 지워져 3–5 번 다시 엶 */
static void r11_https(int nl, int occ, int at, int n, int line, uint32_t rd, int posts)
{
    char ln[600];
    size_t m;
    const int f0 = fails;
    r11_cases++;
    link_begin(1);
    r11_nl = nl;
    F.body_cb = body_r11;
    lte_set_line_cb(&L, r11_on_line, NULL);
    lte_link_start(&L, now);
    for (int i = 0; i < 120 && !lte_link_up(&L); i++) { r10_steps(1); }
    ok("(열림)", lte_link_up(&L));
    sx_worst = r10_wu = 0;
    F.got_mask = 0;
    F.lost = F.eaten = 0;
    r11_fok = r11_fbad = 0;
    F.dat_lose_occ = occ;
    F.dat_lose_at = at;
    F.dat_lose_n = n;
    F.dat_lose_line = line;
    F.dat_lose_seen = F.dat_lost = 0;
    memset(F.slows, 0, sizeof(F.slows));
    if (rd > 0u) {
        F.slows[0].cmd = "AT+QSSLRECV=";
        F.slows[0].occ = 1;
        F.slows[0].ms = rd;
    }
    const uint32_t r0 = L.link_reopens;
    const int cg0 = F.cgmi_cmds;
    for (int k = 0; k < posts; k++) {
        r8_line(1, k, ln, &m);
        lte_link_put(&L, ln, m);
        r10_steps(10);
    }
    int extra = 0;
    for (; extra < 300 && !L.done && !(L.tx_len == 0u && L.awaiting == 0u && lte_link_up(&L)); extra++) { r10_steps(1); }
    r10_steps(3);                               /* 남은 대답 읽기 */
    const unsigned all = (1u << posts) - 1u;
    const int total = nl * posts;
    /* 잃은 바이트가 걸친 줄 + 1500 B 읽기 경계에서 잘리는 줄(예전부터) 만큼은 깨져도 됨 */
    const int hdr = 560, per = 550 + nl * 109;
    const int touched = nl > 0 ? (F.dat_lost + 108) / 109 + 2 : 0;
    const int bound = nl > 0 ? touched + posts * ((per + 1499) / 1500) : 0;
    (void)hdr;
    printf("HTTPS 길 (11차 DATN): 본문 F %d 줄 · 읽기 %d 번째 · %s %d%s · 읽기 %u ms 늦음 → 잃음 %d B · 다시 엶 %u · 구분 명령 %d · 줄 %02X · 먹힘 %d · "
           "F 온전 %d/%d (깨짐 %d) · 데이터 %u · %d s 더 · 걸음 최악 %u ms (UART 더해 %u)\n",
           nl, occ, line >= 0 ? "줄" : "바이트", line >= 0 ? line : at, line >= 0 ? "" : (n >= 1000 ? " +1000" : n >= 600 ? " +600" : n >= 200 ? " +200" : " +50"),
           (unsigned)rd, F.dat_lost, (unsigned)(L.link_reopens - r0), F.cgmi_cmds - cg0, (unsigned)(F.got_mask & 0xFFu), F.eaten, r11_fok, total,
           r11_fbad, (unsigned)L.res.data, extra, (unsigned)sx_worst, (unsigned)r10_wu);
    ok("데이터 안 바이트를 정말 잃음", F.dat_lost > 0);
    ok("다시 안 엶 (상태 줄을 잃으면 그 대답을 못 세어 30 s 뒤 한 번까지)", L.link_reopens - r0 <= (line == 0 ? 1u : 0u));
    ok("본문으로 먹힌 명령 없음 · 모듈이 본문을 기다리는 채 안 남음", F.eaten == 0 && F.raw_left == 0);
    ok("줄 다 닿음 · 연결 열림 · 데이터 7 · 안 꺼짐", (F.got_mask & all) == all && L.tx_len == 0u && lte_link_up(&L) &&
                                                      L.res.data == LTE_D_LINK_UP && !L.done);
    ok("데이터 몫이 안 남음", L.dat_n == 0u);
    ok("다 보내기까지 빨리 (40 s 안)", extra < 40);
    if (nl > 0) {
        ok("받은 F 줄 — 잃은 곳 · 읽기 경계 말고는 온전", r11_fok >= total - bound);
    }
    ok("걸음 하나 최악 30 s 안 (워치독, UART 시간 더해)", r10_wu < 30000u);
    if (r10_wu > r11_worst) {
        r11_worst = r10_wu;
    }
    memset(F.slows, 0, sizeof(F.slows));
    F.dat_lose_occ = 0;
    F.dat_lose_line = -1;
    F.body_cb = NULL;
    lte_set_line_cb(&L, NULL, NULL);
    lte_stop(&L);
    run(400);
    L.done = false;
    r11_fails += fails - f0;
}

/* DATN (UDP): occ 번째 AT+QIRD 데이터에서 at 부터 n 바이트를 잃음 → 그 대답은 깨져 못 씀(대답 없음 8 s 로 한 번 다시 엶까지) — 뒤 줄은 안 먹음 */
static void r11_udp(int occ, int at, int n, uint32_t rd)
{
    char ln[600];
    const int f0 = fails;
    r11_cases++;
    link_begin(0);
    lte_link_start(&L, now);
    for (int i = 0; i < 120 && !lte_link_up(&L); i++) { r10_steps(1); }
    ok("(열림)", lte_link_up(&L));
    sx_worst = r10_wu = 0;
    F.got_mask = 0;
    F.lost = F.eaten = 0;
    F.dat_lose_occ = occ;
    F.dat_lose_at = at;
    F.dat_lose_n = n;
    F.dat_lose_line = -1;
    F.dat_lose_seen = F.dat_lost = 0;
    memset(F.slows, 0, sizeof(F.slows));
    if (rd > 0u) {
        F.slows[0].cmd = "AT+QIRD=";
        F.slows[0].occ = occ;
        F.slows[0].ms = rd;
    }
    const uint32_t r0 = L.link_reopens;
    for (int k = 0; k < 8; k++) {
        const size_t m = u_line(ln, 5, (unsigned)k, 21);
        lte_link_put(&L, ln, m);
        r10_steps(10);
    }
    int extra = 0;
    for (; extra < 300 && !L.done && !(L.tx_len == 0u && L.awaiting == 0u && lte_link_up(&L)); extra++) { r10_steps(1); }
    printf("UDP 길 (11차 DATN): AT+QIRD %d 번째 데이터 %d 부터 %d B 잃음 · 읽기 %u ms 늦음 → 잃음 %d B · 다시 엶 %u · 줄 %02X · 먹힘 %d · 데이터 %u · %d s 더 · "
           "걸음 최악 %u ms (UART 더해 %u)\n",
           occ, at, n, (unsigned)rd, F.dat_lost, (unsigned)(L.link_reopens - r0), (unsigned)(F.got_mask & 0xFFu), F.eaten, (unsigned)L.res.data, extra,
           (unsigned)sx_worst, (unsigned)r10_wu);
    ok("데이터 안 바이트를 정말 잃음", F.dat_lost > 0);
    ok("다시 엶 한 번까지 (깨진 대답 = 대답 없음)", L.link_reopens - r0 <= 1u);
    ok("본문으로 먹힌 명령 없음 · 모듈이 본문을 기다리는 채 안 남음", F.eaten == 0 && F.raw_left == 0);
    ok("줄 8개 다 닿음 · 연결 열림 · 데이터 7 · 안 꺼짐", (F.got_mask & 0xFFu) == 0xFFu && L.tx_len == 0u && lte_link_up(&L) &&
                                                          L.res.data == LTE_D_LINK_UP && !L.done);
    ok("데이터 몫이 안 남음", L.dat_n == 0u);
    ok("걸음 하나 최악 30 s 안 (워치독, UART 시간 더해)", r10_wu < 30000u);
    if (r10_wu > r11_worst) {
        r11_worst = r10_wu;
    }
    memset(F.slows, 0, sizeof(F.slows));
    F.dat_lose_occ = 0;
    lte_stop(&L);
    run(400);
    L.done = false;
    r11_fails += fails - f0;
}

/* 걸음마다 그 걸음이 기다린 시간만큼 시계도 감 (15 s 기다린 걸음 뒤 다음 걸음은 15 s 뒤 — 가짜 모듈 시각과 드라이버 since 가 같이 감) */
static void r11_rt_steps(int n)
{
    for (int i = 0; i < n; i++) {
        const uint32_t m0 = F.ms;
        r10_steps(1);
        now += (F.ms - m0) / 1000u;
    }
}

/* CFUN: 모듈에 옛 APN → SIM 걸음이 비우고 AT+CFUN=4 (다음 걸음에 CFUN=1) → 그 사이 MCU 만 다시 켜짐. 새 드라이버는 APN 이 비어 있어 CFUN=1 을 안 써
 * 모듈이 비행 모드에 남았음 (10차 회귀, 등록 안 됨 → 180 s 뒤 NO_NET). path 0 = 망만 · 1 = HTTPS · 2 = UDP.
 * l4 · l1: CFUN=4 · CFUN=1 의 OK 를 잃음, s4: CFUN=4 가 이만큼 ms 걸림 (20 s 면 다시 켜질 때 아직 하는 중), q: 1 = "+CFUN:" 줄을 잃음 · 2 = AT+CFUN? 1.5 s 늦음 */
static void r11_cfun(int path, int l4, int l1, uint32_t s4, int q)
{
    char ln[600];
    size_t m;
    const int f0 = fails;
    r11_cases++;
    if (path == 0) {
        fresh();
    } else {
        link_begin(path == 1);
    }
    snprintf(F.apn, sizeof(F.apn), "%s", "data.mono");
    F.apn_blocks = true;
    memset(F.slows, 0, sizeof(F.slows));
    if (s4 > 0u) {
        F.slows[0].cmd = "AT+CFUN=4";
        F.slows[0].occ = 1;
        F.slows[0].ms = s4;
    }
    if (q == 2) {
        F.slows[1].cmd = "AT+CFUN?";
        F.slows[1].occ = 1;
        F.slows[1].ms = 1500u;
    }
    F.lose_cmd = l4 ? "AT+CFUN=4" : (q == 1 ? "AT+CFUN?" : NULL);
    F.lose_line = l4 ? -1 : 0;
    F.lose2_cmd = l1 ? "AT+CFUN=1" : NULL;
    F.lose2_line = -1;
    F.lose_after = F.lose2_after = NULL;
    F.lose_occ = F.lose2_occ = 1;
    F.lose_seen = F.lose2_seen = F.lost = 0;
    F.lose_armed = F.lose2_armed = false;
    if (path == 0) {
        lte_start(&L, now);
    } else {
        lte_link_start(&L, now);
    }
    sx_worst = r10_wu = 0;
    for (int i = 0; i < 60 && !L.cfun_due; i++) { r11_rt_steps(1); }
    ok("(CFUN=4 걸음을 지남)", L.cfun_due && F.apn[0] == '\0');
    /* MCU 만 다시 켜짐 — 다음 걸음(AT+CFUN=1) 전 */
    lte_io_t io;
    fake_lte_io(&F, &io);
    lte_init(&L, &io);
    if (path == 1) {
        lte_link_cfg(&L, "h.example.com", "/lte/t");
    } else if (path == 2) {
        lte_link_cfg_udp(&L, "udp.example.com", 8092, U_EUI, u_key, 50000u);
        lte_udp_ctr_allow(&L, 200000u);
    }
    if (q == 1) {
        F.lose_cmd = "AT+CFUN?";                /* 새 드라이버의 물음 대답 줄을 잃음 */
        F.lose_line = 0;
        F.lose_seen = 0;
    }
    log_clear();
    F.got_mask = 0;
    const int c0 = F.cfun_cmds;
    const uint32_t t0 = now;
    if (path == 0) {
        ok("(다시 시작)", lte_start(&L, now));
        for (int i = 0; i < 400 && lte_busy(&L) && L.state != LTE_S_INFO && L.state != LTE_S_QPOWD; i++) { r11_rt_steps(1); }
    } else {
        ok("(다시 시작)", lte_link_start(&L, now));
        for (int i = 0; i < 400 && !lte_link_up(&L) && !L.done; i++) { r11_rt_steps(1); }
        r8_line(path == 1, 1, ln, &m);
        lte_link_put(&L, ln, m);
        for (int i = 0; i < 30 && lte_link_up(&L) && L.tx_len > 0u; i++) { r11_rt_steps(1); }
    }
    const uint32_t took = now - t0;
    printf("%s (11차 CFUN): CFUN=4 OK 잃음 %d · CFUN=1 OK 잃음 %d · CFUN=4 %u ms · 물음 %s → 등록 %u · 코드 %u · 모듈 CFUN %u · CFUN 명령 %d · 물음 %d · %u s · "
           "데이터 %u · 줄 %02X · 걸음 최악 %u ms (UART 더해 %u)\n",
           path == 0 ? "망만" : path == 1 ? "HTTPS" : "UDP", l4, l1, (unsigned)s4, q == 0 ? "그대로" : q == 1 ? "줄 잃음" : "1.5 s 늦음", (unsigned)L.res.reg,
           (unsigned)L.res.code, (unsigned)F.cfun, F.cfun_cmds - c0, F.cfunq_cmds, (unsigned)took, (unsigned)L.res.data,
           (unsigned)(F.got_mask & 0xFFu), (unsigned)sx_worst, (unsigned)r10_wu);
    ok("다시 켜진 뒤 AT+CFUN=1 을 씀 · 모듈 비행 모드 아님", strstr(F.cmd_log, "AT+CFUN=1") != NULL && F.cfun == 1u);
    ok("망 등록됨 (NO_NET 아님) · 60 s 안", L.res.code == LTE_R_OK && (L.res.reg == 1u || L.res.reg == 5u) && took < 60u);
    if (path != 0) {
        ok("보고 연결 열림 · 줄 닿음", lte_link_up(&L) && L.res.data == LTE_D_LINK_UP && (F.got_mask & 2u) != 0u && F.eaten == 0);
    }
    ok("걸음 하나 최악 넉넉히 30 s 안 (UART 시간 더해 25 s 안)", r10_wu < 25000u);
    if (r10_wu > r11_worst) {
        r11_worst = r10_wu;
    }
    memset(F.slows, 0, sizeof(F.slows));
    F.lose_cmd = F.lose2_cmd = NULL;
    lte_stop(&L);
    run(400);
    L.done = false;
    r11_fails += fails - f0;
}

/* QICSGP (예전부터): SIM 걸음의 명령 하나가 ms 늦음(err 면 늦은 ERROR) → AT+QICSGP=1 물음이 대답을 못 받거나 앞 명령의 늦은 OK 를 받음 →
 * 옛 APN 을 못 비우고 REG 로 가 180 s 뒤 NO_NET 이었음. 이젠 물음 대답(+QICSGP 줄)을 받을 때까지 다음 걸음에 다시 물음 (LTE_SIM_S 까지) */
static void r11_qicsgp(const char *cmd, uint32_t ms, int err)
{
    const int f0 = fails;
    r11_cases++;
    fresh();
    snprintf(F.apn, sizeof(F.apn), "%s", "data.mono");
    F.apn_blocks = true;
    memset(F.slows, 0, sizeof(F.slows));
    F.slows[0].cmd = cmd;
    F.slows[0].occ = 1;
    F.slows[0].ms = ms;
    F.slows[0].err = err != 0;
    sx_worst = r10_wu = 0;
    ok("(시작)", lte_start(&L, now));
    for (int i = 0; i < 400 && lte_busy(&L); i++) { r10_steps(1); }
    printf("SIM 걸음 (11차 QICSGP): %s %u ms 늦음%s → 코드 %u · APN 비움 %d · 모듈 APN '%s' · CFUN %d · 걸음 최악 %u ms (UART 더해 %u)\n", cmd, (unsigned)ms,
           err ? " · ERROR" : "", (unsigned)L.res.code, (int)L.res.apn_reset, F.apn, F.cfun_cmds, (unsigned)sx_worst, (unsigned)r10_wu);
    ok("느린 명령을 만듦", F.slows[0].seen >= 1);
    ok("옛 APN 을 비우고 CFUN=4 · 1 · 망 등록됨", L.res.apn_reset && F.apn[0] == '\0' && F.cfun_cmds == 2 && L.res.code == LTE_R_OK &&
                                                 (L.res.reg == 1u || L.res.reg == 5u) && !F.on);
    ok("걸음 하나 최악 넉넉히 30 s 안 (UART 시간 더해 25 s 안)", r10_wu < 25000u);
    if (r10_wu > r11_worst) {
        r11_worst = r10_wu;
    }
    memset(F.slows, 0, sizeof(F.slows));
    L.done = false;
    r11_fails += fails - f0;
}

static void test_r11(void)
{
    const int c0 = checks, f0 = fails;
    r11_cases = r11_fails = 0;
    r11_worst = 0;
    /* 검수 s4: JSON 본문 · 첫(둘째) 읽기 대답 데이터의 줄 하나(0 상태 줄 · 5 Report-To 약 250 B · 11 본문)를 잃음 × 읽기 0 · 1.5 s 늦음 */
    for (int line = 0; line <= 11; line++) {
        for (int occ = 1; occ <= 2; occ++) {
            for (int rdi = 0; rdi < 2; rdi++) {
                r11_https(0, occ, 0, 0, line, rdi ? 1500u : 0u, 8);
            }
        }
    }
    /* 검수 s8: F 줄 3 · 14 · 28 개 본문 · 첫(둘째) 읽기 데이터 301 번째 바이트부터 50 · 200 · 600 · 1000 B 잃음 × 읽기 0 · 1.5 s 늦음, POST 4 개 */
    static const int nls[3] = {3, 14, 28};
    static const int lns[4] = {50, 200, 600, 1000};
    for (int a = 0; a < 3; a++) {
        for (int occ = 1; occ <= 2; occ++) {
            for (int b = 0; b < 4; b++) {
                for (int rdi = 0; rdi < 2; rdi++) {
                    r11_https(nls[a], occ, 301, lns[b], -1, rdi ? 1500u : 0u, 4);
                }
            }
        }
    }
    /* UDP: 첫(둘째) QIRD 데이터(대답 패킷 36 B 쯤)의 0 · 10 · 30 번째부터 1 · 20 · 200 B 잃음 × 읽기 0 · 1.5 s 늦음 */
    static const int uat[3] = {0, 10, 30}, un[3] = {1, 20, 200};
    for (int occ = 1; occ <= 2; occ++) {
        for (int a = 0; a < 3; a++) {
            for (int b = 0; b < 3; b++) {
                for (int rdi = 0; rdi < 2; rdi++) {
                    r11_udp(occ, uat[a], un[b], rdi ? 1500u : 0u);
                }
            }
        }
    }
    /* CFUN: 3 길 × CFUN=4 OK 잃음 0 · 1 × CFUN=1 OK 잃음 0 · 1 × CFUN=4 0 · 14.9 · 20 s, + 물음 줄 잃음 · 물음 늦음 */
    static const uint32_t s4s[3] = {0u, 14900u, 20000u};
    for (int path = 0; path < 3; path++) {
        for (int l4 = 0; l4 < 2; l4++) {
            for (int l1 = 0; l1 < 2; l1++) {
                for (int si = 0; si < 3; si++) {
                    r11_cfun(path, l4, l1, s4s[si], 0);
                }
            }
        }
        r11_cfun(path, 0, 0, 0u, 1);
        r11_cfun(path, 0, 0, 0u, 2);
    }
    /* QICSGP (예전부터 · 고침): SIM 걸음 명령 하나가 1.1 · 2.5 · 5 s 늦음 (OK · ERROR) */
    static const char *qc[3] = {"AT+CEREG=3", "AT+QICSGP=1", "AT+QICSGP=1,"};
    static const uint32_t qms[3] = {1100u, 2500u, 5000u};
    for (int c = 0; c < 3; c++) {
        for (int i = 0; i < 3; i++) {
            for (int e = 0; e < (c == 2 ? 1 : 2); e++) {
                r11_qicsgp(qc[c], qms[i], e);
            }
        }
    }
    printf("11차: 경우 %d · 실패 확인 %d · 걸음 최악(UART 더해) %u ms · 확인 %d 중 실패 %d\n", r11_cases, r11_fails, (unsigned)r11_worst, checks - c0,
           fails - f0);
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "r11") == 0) {
        test_r11();                             /* 11차만 */
        printf("\n%d / %d 통과\n", checks - fails, checks);
        return fails ? 1 : 0;
    }
    if (argc > 1 && strcmp(argv[1], "r10") == 0) {
        test_r10();                             /* 10차만 */
        printf("\n%d / %d 통과\n", checks - fails, checks);
        return fails ? 1 : 0;
    }
    if (argc > 1 && strcmp(argv[1], "r9") == 0) {
        test_r9();                              /* 9차만 (고치는 중 빠르게) */
        printf("\n%d / %d 통과\n", checks - fails, checks);
        return fails ? 1 : 0;
    }
    printf("정상: 켜고 → 유심 → 망 등록 → 신호 · 통신사 → AT+QPOWD 로 끔\n");
    fresh();
    ok("시작", lte_start(&L, now));
    ok("하는 중엔 다시 시작 안 됨", !lte_start(&L, now));
    ok("PWRKEY 누름", F.key_down);
    run(600);
    ok("결과: 망 등록됨 · 집 망(1)", L.done && L.res.code == LTE_R_OK && L.res.reg == 1u);
    ok("신호 18 (−77 dBm) · 통신사 이름", L.res.csq == 18u && strcmp(L.res.oper, "SKTelecom") == 0);
    ok("AT+QPOWD 로 꺼짐 · STATUS 낮음 · 1.8 V 핀 꺼둠 · PWRKEY 놓음", L.res.off == LTE_OFF_QPOWD && !F.on && !F.io &&
                                                                         !F.key_down);
    ok("켜서 끌 때까지 1분 안 (등록 20 s 가정)", L.res.secs > 20u && L.res.secs < 60u);
    printf("       (걸린 시간 %u s)\n", (unsigned)L.res.secs);
    uint8_t b[LTE_RESULT_LEN];
    ok("데이터 시험은 켜야만 (기본 꺼짐) → 데이터 '안 함' · ping 명령 없음", L.res.data == LTE_D_NONE && F.qping_cmds == 0);
    ok("LoRa 로 올릴 11 바이트(형식 2): 02 00 01 01 12 secs 00 00 00 02 (비트 1 = 처음 켬이라 LTE 만으로 바꿈)", lte_result_encode(&L.res, b) == 11u && b[0] == 2 && b[1] == 0 &&
                                                       b[2] == 1 && b[3] == 1 && b[4] == 18 && ((b[5] << 8) | b[6]) == L.res.secs &&
                                                       b[7] == 0 && b[8] == 0 && b[9] == 0 && b[10] == 2);

    printf("로밍(5) 도 등록으로 봄\n");
    fresh();
    F.reg_stat = 5;
    lte_start(&L, now);
    run(600);
    ok("로밍 → 등록됨", L.res.code == LTE_R_OK && L.res.reg == 5u);

    printf("유심 없음\n");
    fresh();
    F.sim = false;
    lte_start(&L, now);
    run(600);
    ok("유심 없음 → AT 로 끔", L.res.code == LTE_R_NO_SIM && L.res.off == LTE_OFF_QPOWD && !F.on);

    printf("망 등록이 안 됨 (3분 기다림)\n");
    fresh();
    F.reg_after = 100000;
    lte_start(&L, now);
    const uint32_t took = run(1000);
    ok("등록 안 됨 → 신호는 읽고 끔", L.res.code == LTE_R_NO_NET && L.res.reg == 2u && L.res.csq == 18u && !F.on);
    ok("약 3분 기다리고 그만둠", took >= LTE_REG_S && took < LTE_REG_S + 60u);

    printf("모듈이 안 켜짐 (전원 없음)\n");
    fresh();
    F.dead = true;
    lte_start(&L, now);
    run(600);
    ok("안 켜짐 → 끌 것도 없음", L.res.code == LTE_R_NO_POWER && L.res.off == LTE_OFF_NONE && !F.key_down);

    printf("1.8 V(VDDIO2)가 안 올라옴\n");
    fresh();
    F.no_vddio2 = true;
    lte_start(&L, now);
    run(600);
    ok("UART 를 못 켬 → PWRKEY 로 끔", L.res.code == LTE_R_NO_IO && L.res.off == LTE_OFF_KEY && !F.on);

    printf("AT+QPOWD 를 안 들음 → PWRKEY 로 끔\n");
    fresh();
    F.qpowd_ignored = true;
    lte_start(&L, now);
    run(600);
    ok("PWRKEY 로 꺼짐", L.res.code == LTE_R_OK && L.res.off == LTE_OFF_KEY && !F.on && F.presses == 2);

    printf("AT · PWRKEY 둘 다 안 들음 → 리셋 뒤 PWRKEY\n");
    fresh();
    F.qpowd_ignored = true;
    F.key_ignored_until_reset = true;
    lte_start(&L, now);
    run(900);
    ok("리셋 한 번 뒤 꺼짐", L.res.off == LTE_OFF_RESET && !F.on && F.resets == 1 && !F.rst_down);

    printf("아무것도 안 들음 → 못 끔으로 남김\n");
    fresh();
    F.qpowd_ignored = true;
    F.key_off_ignored = true;
    lte_start(&L, now);
    run(900);
    ok("못 끔 표시 · 일은 끝냄", !lte_busy(&L) && L.res.off == LTE_OFF_FAILED && F.on && F.resets == 1);

    printf("중간에 멈추라고 함 (셀 낮음)\n");
    fresh();
    F.reg_after = 100000;
    lte_start(&L, now);
    run(15);
    lte_stop(&L);
    const uint32_t t_stop = run(600);
    ok("멈춤 → 바로 AT 로 끔", L.res.code == LTE_R_ABORTED && L.res.off == LTE_OFF_QPOWD && !F.on && t_stop < 15u);
    fresh();
    lte_start(&L, now);
    lte_stop(&L);                                   /* 켜지는 중에 멈춤 */
    run(600);
    ok("켜지는 중에 멈춰도 결국 꺼짐", L.res.code == LTE_R_ABORTED && !F.on && !lte_busy(&L));

    printf("이미 켜져 있는 모듈 (MCU 만 다시 켜진 뒤)\n");
    fresh();
    F.on = true;
    F.boot_t = now - 100u;
    ok("켜져 있음을 읽음", lte_is_on(&L));
    lte_start(&L, now);
    ok("PWRKEY 를 누르지 않고 바로 진행 (누르면 꺼짐)", !F.key_down && F.presses == 0 && L.state == LTE_S_IO);
    run(600);
    ok("시험은 그대로 끝나고 꺼짐", L.res.code == LTE_R_OK && L.res.off == LTE_OFF_QPOWD && !F.on && F.presses == 0);

    printf("켜진 채 남은 모듈을 끄기만 함\n");
    fresh();
    ok("꺼져 있으면 아무것도 안 함", !lte_off_start(&L, now) && !lte_busy(&L) && F.presses == 0);
    F.on = true;
    F.boot_t = now - 100u;
    ok("켜져 있으면 끄기 시작", lte_off_start(&L, now) && F.key_down);
    run(600);
    ok("PWRKEY 로 꺼짐 · 결과 '켜져 있어서 끔'", L.done && L.res.code == LTE_R_LEFT_ON && L.res.off == LTE_OFF_KEY && !F.on);

    printf("AT+QPOWD 가 늦게 먹음 (37 s) → PWRKEY 를 누르는 중에 꺼짐\n");
    fresh();
    F.qpowd_delay = 37;
    lte_start(&L, now);
    run(600);
    ok("누르던 PWRKEY 를 바로 놓아 다시 켜지지 않음", !F.on && !F.key_down && L.res.off == LTE_OFF_QPOWD && F.resets == 0);
    now += 10;
    ok("10 s 뒤에도 꺼져 있음", !lte_is_on(&L));

    printf("LTE 만 씀 (12/3): 망 검색이 자동(2G 포함)이면 LTE 만으로 바꿔 씀\n");
    fresh();
    lte_start(&L, now);
    run(600);
    ok("nwscanmode 3 으로 한 번 씀 · 표시 · 등록 · 끔", F.scan_mode == 3u && F.scan_sets == 1 && L.res.mode_set &&
       L.res.code == LTE_R_OK && L.res.reg == 1u && !F.on);
    lte_start(&L, now);
    run(600);
    ok("다음번엔 이미 3 이라 다시 안 씀 (모듈 저장 아낌)", F.scan_sets == 1 && !L.res.mode_set && L.res.code == LTE_R_OK);

    printf("LTE 는 없고 2G 만 되는 곳 (+CREG 등록됨)\n");
    fresh();
    F.reg_after = 100000;
    F.creg_stat = 1;
    lte_start(&L, now);
    run(600);
    ok("2G 등록은 등록됨으로 안 봄 → 망 등록 안 됨 · +CREG 안 물음 · 끔", L.res.code == LTE_R_NO_NET && L.res.reg != 1u &&
       F.creg_cmds == 0 && F.cereg_cmds > 0 && !F.on);

    printf("nwscanmode 쓰기가 ERROR (LTE 만으로 못 맞춤)\n");
    fresh();
    F.scan_reject = true;
    lte_start(&L, now);
    run(600);
    ok("망에 붙지 않고 끔 · 결과 'LTE 만 설정 못 함'", L.res.code == LTE_R_NO_LTE_ONLY && F.cereg_cmds == 0 && !F.on &&
       L.res.off == LTE_OFF_QPOWD && strcmp(lte_code_name(L.res.code), "LTE 만 설정 못 함") == 0);

    printf("켠 직후 nwscanmode 가 ERROR 2번 → 1 s 뒤 다시 물어 맞춤 (12/3 검수 b-3)\n");
    fresh();
    F.scan_err_n = 2;
    lte_start(&L, now);
    run(600);
    ok("다시 물어 LTE 만으로 맞춤 · 등록 · 끔", F.scan_mode == 3u && L.mode_tries >= 2u && L.res.mode_ok && L.res.code == LTE_R_OK && !F.on);

    printf("nwscanmode 에 대답이 아예 없음\n");
    fresh();
    F.scan_silent = true;
    lte_start(&L, now);
    run(600);
    ok("10 s 동안 다시 묻다가 'LTE 만 설정 못 함' · 등록 안 물음 · 끔", L.res.code == LTE_R_NO_LTE_ONLY && L.mode_tries >= 3u &&
       F.cereg_cmds == 0 && !F.on && !L.res.mode_ok);

    printf("쓰기는 OK 인데 다시 읽으면 그대로 0\n");
    fresh();
    F.scan_write_noop = true;
    lte_start(&L, now);
    run(600);
    ok("확인이 안 되면 'LTE 만 설정 못 함' · 끔", L.res.code == LTE_R_NO_LTE_ONLY && F.scan_mode == 0u && F.cereg_cmds == 0 && !F.on);

    printf("보고 연결 길(lte_link_start)에서도 같은 검사\n");
    fresh();
    F.scan_reject = true;
    ok("보고 연결 시작", lte_link_cfg(&L, "h.example.com", "/lte/tok") && lte_link_start(&L, now));
    run(600);
    ok("'LTE 만 설정 못 함' · TLS 안 엶 · 끔", L.res.code == LTE_R_NO_LTE_ONLY && !F.tls_open && F.cereg_cmds == 0 && !F.on && L.done);

    printf("nwscanmode 값 읽기 (12/3 검수 b 작은 것 5)\n");
    ok("\"nwscanmode\",3 → 3 · ,30 → 30 (3 으로 안 봄) · ,1 → 1 · 엉뚱한 글 → −1",
       lte_scan_mode_of("\"nwscanmode\",3") == 3 && lte_scan_mode_of("\"nwscanmode\",30") == 30 &&
       lte_scan_mode_of("\"nwscanmode\",1") == 1 && lte_scan_mode_of("\"band\",3") == -1 && lte_scan_mode_of("\"nwscanmode\",") == -1);

    printf("GSM 만(1)으로 저장돼 있던 모듈\n");
    fresh();
    F.scan_mode = 1;
    lte_start(&L, now);
    run(600);
    ok("LTE 만으로 바꾸고 등록", F.scan_mode == 3u && L.res.mode_set && L.res.code == LTE_R_OK);

    printf("망 찾는 도중에 모듈이 스스로 꺼짐\n");
    fresh();
    F.reg_after = 100000;
    lte_start(&L, now);
    run(20);
    F.off_at = now;                                  /* 셀 처짐 등으로 꺼짐 */
    run(600);
    ok("'도중에 꺼짐' 으로 바로 끝 (끌 것 없음)", L.res.code == LTE_R_DROPPED && L.res.off == LTE_OFF_NONE && !F.key_down);

    printf("PWRKEY 켜기 누름은 2 s 보다 넉넉히\n");
    fresh();
    lte_start(&L, now);
    uint32_t held = 0;
    while (F.key_down && held < 10u) {
        lte_step(&L, now);
        now++;
        held++;
    }
    ok("누름 3 s 이상 (최소 2 s)", held >= 3u);

    printf("데이터 시험 (11/30): 등록 → APN → 데이터 연결 → ping → 닫기 → 끔\n");
    fresh();
    L.data_on = true;
    lte_start(&L, now);
    run(600);
    ok("등록됨 · ping 4/4 · 평균 45 ms · IP 받음", L.res.code == LTE_R_OK && L.res.data == LTE_D_OK && L.res.ping_sent == 4u &&
                                                   L.res.ping_rcvd == 4u && L.res.ping_ms == 45u && strcmp(L.res.ip, "10.64.12.7") == 0);
    ok("처음 열기: 늦은 대답이 없으면 구분 명령 없이 예전 명령 차례 그대로 · AT+QIACT=1 한 번 (12/7 6차)", F.cgmi_cmds == 0 && F.qiact_cmds == 1);
    ok("연결 닫고(QIDEACT) AT+QPOWD 로 끔", F.qideact_cmds == 1 && !F.act_open && L.res.off == LTE_OFF_QPOWD && !F.on);
    ok("켜서 끌 때까지 2분 안", L.res.secs < 120u);
    lte_result_encode(&L.res, b);
    ok("11 바이트: 데이터 1 · 보냄 4 · 받음 4 · 45 ms → 5 (10 ms 단위)", b[7] == 1 && b[8] == 4 && b[9] == 4 && b[10] == 5);

    printf("데이터 시험: 1번 연결 설정에 APN 이 남아 망이 안 받아 줌 (11/30 실물) → 비우고 다시 붙음\n");
    fresh(); L.data_on = true; F.apn_blocks = true; strcpy(F.apn, "data.mono");
    lte_start(&L, now); run(600);
    ok("APN 을 비움 · 비행 모드 껐다 켬 · 등록 · ping 받음", F.apn[0] == '\0' && F.qicsgp_sets == 1 && F.cfun_cmds == 2 &&
       L.res.code == LTE_R_OK && L.res.data == LTE_D_OK && L.res.apn_reset);
    ok("데이터 연결 땐 APN 을 다시 안 씀 (QICSGP 쓰기 1번뿐)", F.qicsgp_sets == 1);
    printf("데이터 시험: APN 이 이미 비어 있으면 아무것도 안 바꿈\n");
    fresh(); L.data_on = true;
    lte_start(&L, now); run(600);
    ok("쓰기 · 비행 모드 없음 · 표시 없음", F.qicsgp_sets == 0 && F.cfun_cmds == 0 && !L.res.apn_reset && L.res.data == LTE_D_OK);
    printf("데이터 시험: APN 비우기가 거절돼도 하던 대로 계속\n");
    fresh(); L.data_on = true; F.apn_reject = true; strcpy(F.apn, "data.mono");
    lte_start(&L, now); run(600);
    ok("비행 모드 안 함 · 등록 · ping 받음 (막는 흉내는 꺼 둠)", F.cfun_cmds == 0 && !L.res.apn_reset && L.res.data == LTE_D_OK);

    printf("망 등록 실패: 거절 사유를 결과에 실음\n");
    fresh(); F.reg_after = 100000; F.reject_cause = 15;
    lte_start(&L, now); run(900);
    ok("등록 안 됨 · 거절 사유 15 (+CEREG=3 켬)", F.cereg3 && L.res.code == LTE_R_NO_NET && L.res.rej == 15u);
    lte_result_encode(&L.res, b);
    ok("11 바이트: 데이터 0 · 사유 00 0F · APN 비움 0 (비트 0) · LTE 만으로 바꿈 (비트 1)", b[7] == 0 && b[8] == 0 && b[9] == 15 && b[10] == 2);
    printf("APN 이 막혀 있고 비우기도 거절 → 등록 못 함 · 표시로 보임\n");
    fresh(); F.apn_blocks = true; F.apn_reject = true; strcpy(F.apn, "data.mono"); F.reject_cause = 19;
    lte_start(&L, now); run(900);
    ok("등록 안 됨 · 사유 19 · APN 비움 표시 없음", L.res.code == LTE_R_NO_NET && L.res.rej == 19u && !L.res.apn_reset);

    printf("데이터 시험: 데이터 연결 실패\n");
    fresh(); L.data_on = true; F.act_fail = true;
    lte_start(&L, now); run(600);
    ok("데이터 '연결 못 엶' · ping 안 함 · 꺼짐", L.res.data == LTE_D_ACT_FAIL && F.qping_cmds == 0 && !F.on);

    printf("데이터 시험: 데이터 연결이 끝내 대답 없음 (150 s)\n");
    fresh(); L.data_on = true; F.act_delay = 100000;
    lte_start(&L, now); run(900);
    ok("150 s 뒤 '연결 못 엶' 으로 넘어가 꺼짐", L.res.data == LTE_D_ACT_FAIL && !F.on && L.res.secs < 260u);

    printf("데이터 시험: ping 대답 없음 · ping 명령 없음\n");
    fresh(); L.data_on = true; F.ping_lost = true;
    lte_start(&L, now); run(600);
    ok("ping 대답 없음 → 연결 닫고 끔", L.res.data == LTE_D_NO_REPLY && L.res.ping_rcvd == 0u && F.qideact_cmds == 1 && !F.on);
    fresh(); L.data_on = true; F.no_qping = true;
    lte_start(&L, now); run(600);
    ok("ping 명령 거절 → 'ping 명령 안 됨' · 연결 닫고 끔", L.res.data == LTE_D_PING_ERR && F.qideact_cmds == 1 && !F.on);

    printf("데이터 시험: 망 등록 못 하면 데이터 시험 안 함\n");
    fresh(); L.data_on = true; F.reg_after = 100000;
    lte_start(&L, now); run(900);
    ok("등록 안 됨 → 데이터 '안 함' · APN 안 보냄", L.res.code == LTE_R_NO_NET && L.res.data == LTE_D_NONE && F.qping_cmds == 0);

    printf("데이터 시험 중 멈춤 (셀 낮음 등)\n");
    fresh(); L.data_on = true; F.act_delay = 100000;
    lte_start(&L, now); run(40);
    lte_stop(&L); run(600);
    ok("'중간에 멈춤' · 데이터도 '중간에 멈춤' · AT+QPOWD 로 끔", L.res.code == LTE_R_ABORTED && L.res.data == LTE_D_ABORTED && !F.on);

    /* ───── 보고 연결 (11/30): 켜 둔 채 TLS 소켓으로 HTTP POST ───── */
    printf("보고 연결: 켜고 → 등록 → 데이터 연결 → TLS 열기 → 켜 둠\n");
    fresh();
    ok("주소 없이는 시작 안 됨", !lte_link_start(&L, now) && !lte_busy(&L));
    ok("주소가 이상하면 거절 (경로가 / 로 안 시작 · 너무 긺 · 따옴표)", !lte_link_cfg(&L, "a.example.com", "lte") &&
       !lte_link_cfg(&L, "a\"b", "/x") &&
       !lte_link_cfg(&L, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.example.com", "/x"));
    ok("주소 넣음", lte_link_cfg(&L, "tunnel-name.trycloudflare.com", "/lte/AbCdEfGhIjKlMnOpQrStUvWx"));
    ok("시작", lte_link_start(&L, now));
    ok("여는 중엔 아직 '열림' 아님", !lte_link_up(&L));
    run(60);
    ok("TLS 열림 · 모듈은 켜진 채 · 하는 중", lte_link_up(&L) && F.on && F.tls_open && lte_busy(&L) && !L.done);
    ok("열림 알림(link_evt) · 결과: 등록됨 · 데이터 '보고 연결 열림' · IP", L.link_evt && L.res.code == LTE_R_OK &&
       L.res.data == LTE_D_LINK_UP && strcmp(L.res.ip, "10.64.12.7") == 0);
    ok("ping 은 안 함 · TLS 설정 4개 · 서버 이름을 그대로 엶", F.qping_cmds == 0 && F.sslcfg_cmds == 4 && F.sslopen_cmds == 1 &&
       strcmp(F.tls_host, "tunnel-name.trycloudflare.com") == 0);
    lte_result_encode(&L.res, b);
    ok("11 바이트: 데이터 7 · 오류 0 · 다시 엶 0", b[7] == 7 && b[8] == 0 && b[9] == 0 && b[10] == 0);
    L.link_evt = false;

    printf("보고 연결: 한 줄 보내기\n");
    const char *ln = "8992A03278A79D8B,5,0200DD00000000000000000000F2000A0000000000";
    ok("줄 쌓기", lte_link_put(&L, ln, strlen(ln)));
    now++; lte_step(&L, now);
    ok("POST 하나 나감 · 줄은 대답 올 때까지 칸에 남김", F.posts == 1 && L.link_posts == 1u && L.tx_len == 62u && L.tx_sent == 62u &&
                                                     L.awaiting == 1u);
    ok("요청: POST 경로 · Host · 길이 · 본문 한 줄(줄바꿈으로 끝)",
       strncmp(F.req, "POST /lte/AbCdEfGhIjKlMnOpQrStUvWx HTTP/1.1\r\n", 44) == 0 &&
       strstr(F.req, "\r\nHost: tunnel-name.trycloudflare.com\r\n") != NULL &&
       strstr(F.req, "\r\nContent-Length: 62\r\n\r\n8992A03278A79D8B,5,0200DD") != NULL && F.req[F.req_len - 1] == '\n');
    now++; lte_step(&L, now); now++; lte_step(&L, now); now++; lte_step(&L, now);
    ok("대답 200 을 읽어 셈 · 기다리는 것 없음 · 모듈 버퍼 비움", L.link_ok == 1u && L.awaiting == 0u && F.sock_len == 0 && F.recv_cmds >= 1 &&
       L.link_last_http == 200u);
    ok("대답을 받은 줄은 칸에서 빠짐", L.tx_len == 0u && L.tx_sent == 0u);
    ok("그대로 켜져 있음", lte_link_up(&L) && F.on);

    printf("보고 연결: 5초마다 60번 (5분)\n");
    for (int i = 0; i < 300; i++) {
        if (i % 5 == 0) {
            lte_link_put(&L, ln, strlen(ln));
        }
        now++; lte_step(&L, now);
    }
    now += 3; lte_step(&L, now); now++; lte_step(&L, now);
    ok("POST 61 · 200 대답 61 · 다시 엶 0 · 버린 줄 0", F.posts == 61 && L.link_posts == 61u && L.link_ok == 61u && L.link_reopens == 0u &&
       L.link_dropped == 0u);
    printf("       (POST %d · 200 %lu · 읽기 명령 %d)\n", F.posts, (unsigned long)L.link_ok, F.recv_cmds);

    printf("보고 연결: 서버가 끊음 → 다시 엶 · 그 사이 줄은 모았다가 한 번에\n");
    F.close_after_posts = F.posts + 1;
    lte_link_put(&L, ln, strlen(ln));
    for (int i = 0; i < 4; i++) { now++; lte_step(&L, now); }
    ok("끊긴 것을 알고 다시 여는 중", !lte_link_up(&L) && lte_busy(&L) && L.link_reopens == 1u);
    ok("여는 중에도 줄이 쌓임 (2줄)", lte_link_put(&L, ln, strlen(ln)) && lte_link_put(&L, ln, strlen(ln)) && L.tx_len == 2u * 62u);
    for (int i = 0; i < 10; i++) { now++; lte_step(&L, now); }
    ok("다시 열림 · 쌓인 2줄을 POST 하나로 보냄 (길이 124)", lte_link_up(&L) && F.sslopen_cmds == 2 && L.tx_len == 0u &&
       strstr(F.req, "Content-Length: 124\r\n") != NULL);
    ok("다시 열린 것은 알림(link_evt)으로 또 올림", L.link_evt);
    L.link_evt = false;

    printf("보고 연결: 줄이 넘치면 오래된 것부터 버림\n");
    F.no_reply = true;                               /* 대답이 없어 보내기가 밀림 */
    for (int i = 0; i < 12; i++) { char t[80]; snprintf(t, sizeof(t), "8992A03278A79D8B,5,%02d00DD00000000000000000000F2000A0000000000", i); lte_link_put(&L, t, strlen(t)); now++; lte_step(&L, now); }
    ok("칸(640 B)을 안 넘김 · 버린 줄을 셈", L.tx_len <= LTE_LINK_BUF && L.link_dropped > 0u);
    ok("남은 맨 앞 줄이 온전함 (줄 머리에서 시작)", strncmp(L.tx, "8992A03278A79D8B,5,", 19) == 0);
    printf("       (버린 줄 %lu)\n", (unsigned long)L.link_dropped);

    printf("보고 연결: 대답이 30 s 없으면 닫고 다시 엶\n");
    const uint32_t re0 = L.link_reopens;
    for (int i = 0; i < 40; i++) { now++; lte_step(&L, now); }
    ok("다시 엶", L.link_reopens > re0 && F.sslclose_cmds >= 1);
    F.no_reply = false;
    for (int i = 0; i < 20; i++) { now++; lte_step(&L, now); }
    ok("대답이 돌아오면 다시 정상", lte_link_up(&L) && L.awaiting == 0u);
    ok("대답 못 받고 남은 줄을 다시 연 뒤 보냄 (마지막 줄 11 이 나감) · 칸 비움", strstr(F.req, ",5,1100DD") != NULL && L.tx_len == 0u &&
       L.tx_sent == 0u);

    printf("보고 연결: 대답 없이 닫힌 POST 는 다시 보냄 (11/30 검수 고칠 것 1)\n");
    {
        const char *u = "8992A03278A79D8B,5,0201AA00000000000000000000F2000A0000000000";
        const int p0 = F.posts, l0 = F.lines_p5;
        F.no_reply = true;
        lte_link_put(&L, u, strlen(u));
        now++; lte_step(&L, now);
        ok("한 번 나감 · 대답 기다림", F.posts == p0 + 1 && L.awaiting == 1u && L.tx_sent == 62u);
        const uint32_t r0 = L.link_reopens;
        for (int i = 0; i < 45; i++) { now++; lte_step(&L, now); }   /* 30 s + 실패 1번 쉼 5 s (12/3 검수 5번) + 다시 열기 */
        ok("30 s 대답 없음 → 다시 엶 · 같은 줄을 다시 보냄 (지우지 않음)", L.link_reopens > r0 && F.posts >= p0 + 2 && L.tx_len == 62u);
        F.no_reply = false;
        for (int i = 0; i < 40; i++) { now++; lte_step(&L, now); }
        ok("대답이 돌아오면 그 줄이 대답을 받고 칸에서 빠짐", strstr(F.req, ",5,0201AA") != NULL && L.tx_len == 0u && L.awaiting == 0u &&
           F.lines_p5 >= l0 + 2);
    }

    printf("보고 연결: 5초마다 줄을 넣는데 연결이 소리 없이 죽음 → 다시 연 뒤 7줄이 다 닿음 (12/1 검수 고칠 것 1)\n");
    {
        const uint32_t d0 = L.link_dropped, r0 = L.link_reopens;
        F.got_mask = 0;
        F.dead_conn = true;                          /* SEND OK 는 오지만 서버엔 안 닿음 · 대답 없음 */
        for (int i = 0; i <= 30; i++) {              /* 0 · 5 · … · 30 s 에 줄 0–6 */
            if (i % 5 == 0) {
                char t[80];
                snprintf(t, sizeof(t), "8992A03278A79D8B,5,%02d00EE00000000000000000000F2000A0000000000", i / 5);
                lte_link_put(&L, t, strlen(t));
            }
            now++; lte_step(&L, now);
        }
        F.dead_conn = false;                         /* 다시 연 연결은 정상 */
        for (int i = 0; i < 40; i++) { now++; lte_step(&L, now); }
        printf("       (닿은 줄 %08lx · 버린 줄 %lu · 다시 엶 %lu)\n", (unsigned long)F.got_mask, (unsigned long)(L.link_dropped - d0),
               (unsigned long)(L.link_reopens - r0));
        ok("30 s 대답 없음 → 다시 엶", L.link_reopens > r0);
        ok("죽은 동안 넣은 줄 0–6 이 모두 서버에 닿음 · 버린 줄 0", F.got_mask == 0x7Fu && L.link_dropped == d0);
        ok("칸 비움", L.tx_len == 0u && L.awaiting == 0u && lte_link_up(&L));
    }

    printf("보고 연결: 대답 기다리는 동안 다음 줄은 따로 POST (겹쳐 2개까지)\n");
    {
        const int p0 = F.posts;
        F.resp_delay = 3;
        lte_link_put(&L, ln, strlen(ln)); now++; lte_step(&L, now);
        lte_link_put(&L, ln, strlen(ln)); now++; lte_step(&L, now);
        ok("POST 2 · 둘 다 대답 기다림 · 칸 124", F.posts == p0 + 2 && L.awaiting == 2u && L.tx_len == 124u && L.tx_sent == 124u);
        lte_link_put(&L, ln, strlen(ln)); now++; lte_step(&L, now);
        ok("3번째 줄은 기다림 (겹침 2개까지)", F.posts == p0 + 2 && L.tx_len == 186u && L.tx_sent == 124u);
        for (int i = 0; i < 12; i++) { now++; lte_step(&L, now); }
        printf("       (posts %d · tx_len %u · awaiting %u)\n", F.posts - p0, (unsigned)L.tx_len, (unsigned)L.awaiting);
        ok("대답 오면 앞 2줄 빠지고 3번째 나가서 다 비움", F.posts == p0 + 3 && L.tx_len == 0u && L.awaiting == 0u);
        F.resp_delay = 1;
    }

    printf("보고 연결 중 모듈이 스스로 꺼짐 (11/30 검수 고칠 것 3)\n");
    {
        F.off_at = now;                              /* 셀 처짐 등 */
        now++; lte_step(&L, now);
        ok("끝 · 결과 '도중에 꺼짐' · 데이터 '연결 끊김'(9) — '열림' 으로 안 남음", L.done && L.res.code == LTE_R_DROPPED &&
           L.res.data == LTE_D_LINK_LOST);
        lte_result_encode(&L.res, b);
        ok("11 바이트: 결과 9 · 데이터 9", b[1] == 9 && b[7] == 9);
        L.done = false;
        fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t"); F.tls_no_urc = true;
        lte_link_start(&L, now); run(40);
        ok("(TLS 대답 기다리는 중)", L.state == LTE_S_TLS_WAIT);
        F.off_at = now; now++; lte_step(&L, now);
        printf("       (done %d · code %d · data %d · state %d)\n", L.done, (int)L.res.code, (int)L.res.data, (int)L.state);
        ok("열린 적 없이 TLS 기다리다 꺼짐 → 데이터 'TLS 못 엶'(8)", L.done && L.res.code == LTE_R_DROPPED && L.res.data == LTE_D_TLS_FAIL);
        fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t");
        lte_link_start(&L, now); run(60);
        ok("(다시 열림)", lte_link_up(&L));
        F.act_open = false; F.act_delay = 100;       /* 데이터 연결이 끊김 → 다시 여는 데 오래 걸림 */
        fake_lte_urc(&F, "\r\n+QIURC: \"pdpdeact\",1\r\n");
        for (int i = 0; i < 6 && L.state != LTE_S_ACT_WAIT; i++) { now++; lte_step(&L, now); }   /* 닫힘을 두 걸음에 걸쳐 확인 (4차 L4) */
        ok("(데이터 연결 다시 여는 중)", L.state == LTE_S_ACT_WAIT);
        F.off_at = now; now++; lte_step(&L, now);
        printf("       (done %d · code %d · data %d)\n", L.done, (int)L.res.code, (int)L.res.data);
        ok("데이터 연결 다시 여는 중 꺼짐 → 데이터 '연결 끊김'(9) (12/1 검수 고칠 것 3)", L.done && L.res.code == LTE_R_DROPPED &&
           L.res.data == LTE_D_LINK_LOST);
        fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t");
        lte_link_start(&L, now); run(60);
        F.act_open = false; F.act_delay = 100;
        fake_lte_urc(&F, "\r\n+QIURC: \"pdpdeact\",1\r\n");
        for (int i = 0; i < 6 && L.state != LTE_S_ACT_WAIT; i++) { now++; lte_step(&L, now); }
        lte_stop(&L); run(120);
        ok("데이터 연결 다시 여는 중 멈춤 → 데이터 '보고 연결 닫음'(11) · 결과 정상", L.done && L.res.code == LTE_R_OK &&
           L.res.data == LTE_D_LINK_STOP);
        fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t");
        lte_link_start(&L, now); run(60);
    }

    printf("보고 연결: 멈춤 (길에서 뺌 · 셀 낮음)\n");
    lte_stop(&L);
    ok("멈추는 중엔 줄을 안 받음", !lte_link_put(&L, ln, strlen(ln)));
    run(120);
    ok("끝 · 꺼짐 · 결과: 등록됨 그대로 · 데이터 '보고 연결 닫음'", L.done && !F.on && L.res.code == LTE_R_OK && L.res.data == LTE_D_LINK_STOP &&
       L.res.off == LTE_OFF_QPOWD);
    lte_result_encode(&L.res, b);
    ok("11 바이트: 데이터 11 · 다시 연 횟수", b[7] == 11 && b[10] == (uint8_t)L.link_reopens);
    ok("끈 뒤엔 '열림' 아님 · 줄 안 받음", !lte_link_up(&L) && !lte_link_put(&L, ln, strlen(ln)));

    printf("보고 연결: TLS 가 처음 두 번 실패(579) → 쉬었다 다시 → 열림\n");
    fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t"); F.tls_fail_first = 2;
    lte_link_start(&L, now); run(120);
    ok("세 번째에 열림 · 다시 엶 2", lte_link_up(&L) && F.sslopen_cmds == 3 && L.link_reopens == 2u && L.res.data == LTE_D_LINK_UP);
    lte_stop(&L); run(120);

    printf("보고 연결: TLS 가 계속 실패 → 5번 뒤 끔 · 오류 번호를 남김\n");
    fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t"); F.tls_err = 579;
    lte_link_start(&L, now); run(900);
    ok("'TLS 못 엶' · 오류 579 · 5번 해 봄 · 닫고 꺼짐", L.done && L.res.data == LTE_D_TLS_FAIL && L.res.link_err == 579u && F.sslopen_cmds == 5 &&
       F.qideact_cmds == 1 && !F.on);
    lte_result_encode(&L.res, b);
    ok("11 바이트: 데이터 8 · 오류 0x0243", b[7] == 8 && b[8] == 0x02 && b[9] == 0x43);
    ok("열린 적이 없어 열림 알림은 없음", !L.link_evt);

    printf("보고 연결: TLS 는 열리는데 서버가 대답을 안 함 → 5번 뒤 끔 (12/3 검수 5번 — 전엔 쉼 · 한도 없이 끝없이 다시 엶)\n");
    {
        fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t"); F.no_reply = true;
        lte_link_start(&L, now); run(60);
        ok("(열림)", lte_link_up(&L));
        for (int i = 0; i < 1200 && lte_busy(&L); i++) {
            if (i % 60 == 0) {
                lte_link_put(&L, ln, strlen(ln));   /* 1분마다 한 줄 */
            }
            now++; lte_step(&L, now);
        }
        printf("       (TLS 연 횟수 %d · 다시 엶 %lu)\n", F.sslopen_cmds, (unsigned long)L.link_reopens);
        ok("'연결 끊김'(9) · 오류 2 · 꺼짐", L.done && L.res.data == LTE_D_LINK_LOST && L.res.link_err == 2u && !F.on);
        ok("TLS 는 많아야 5번 엶 (쉼이 늘어남)", F.sslopen_cmds <= 5);
        F.no_reply = false;
    }

    printf("보고 연결: 대답이 한 번 오면 실패 셈이 지워짐 (가끔 끊기는 연결은 안 끔)\n");
    {
        fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t");
        lte_link_start(&L, now); run(60);
        for (int k = 0; k < 8; k++) {
            F.no_reply = true;                  /* 한 번 대답 없음 → 다시 엶 */
            lte_link_put(&L, ln, strlen(ln));
            for (int i = 0; i < 40; i++) { now++; lte_step(&L, now); }
            F.no_reply = false;                 /* 다시 연 뒤 대답 → 셈 지움 */
            for (int i = 0; i < 30; i++) { now++; lte_step(&L, now); }
        }
        ok("대답 없음이 8번 있었지만 사이사이 200 이라 안 끔", lte_link_up(&L) && L.open_fails == 0u && L.tx_len == 0u);
        lte_stop(&L); run(120);
    }

    printf("보고 연결: TLS 결과가 끝내 안 옴\n");
    fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t"); F.tls_no_urc = true;
    lte_link_start(&L, now); run(1200);
    ok("'TLS 못 엶' · 오류 2(대답 없음) · 꺼짐", L.done && L.res.data == LTE_D_TLS_FAIL && L.res.link_err == 2u && !F.on);

    printf("보고 연결: 'sni' 설정을 모르는 모듈 펌웨어\n");
    fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t"); F.sni_reject = true;
    lte_link_start(&L, now); run(60);
    ok("그래도 열기는 해 봄", lte_link_up(&L));
    lte_stop(&L); run(120);

    printf("보고 연결: 서버가 계속 404 (주소가 바뀜 · 토큰 틀림)\n");
    fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t"); F.http_status = 404;
    lte_link_start(&L, now); run(60);
    for (int i = 0; i < 100 && lte_busy(&L); i++) {
        if (i % 5 == 0) {
            lte_link_put(&L, ln, strlen(ln));
        }
        now++; lte_step(&L, now);
    }
    run(120);
    ok("8번 뒤 '서버가 거절' · 오류 404 · 닫고 꺼짐 (계속 보내지 않음)", L.done && L.res.data == LTE_D_HTTP_FAIL && L.res.link_err == 404u &&
       L.link_http_err == 8u && !F.on);

    printf("보고 연결: 서버 거절로 닫는 중에 멈춤 · 꺼짐 → 거절 결과(10)가 남음 (12/1 재검수 고칠 것 2)\n");
    for (int k = 0; k < 2; k++) {
        fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t"); F.http_status = 404; F.deact_silent = true;
        lte_link_start(&L, now); run(60);
        for (int i = 0; i < 100 && L.state != LTE_S_DEACT_WAIT; i++) {
            if (i % 5 == 0) {
                lte_link_put(&L, ln, strlen(ln));
            }
            now++; lte_step(&L, now);
        }
        ok(k == 0 ? "(닫는 중 — QIDEACT 대답 기다림)" : "(닫는 중)", L.state == LTE_S_DEACT_WAIT && L.res.data == LTE_D_HTTP_FAIL);
        if (k == 0) {
            lte_stop(&L);
        } else {
            F.off_at = now;
        }
        run(120);
        printf("       (%s: done %d · code %d · data %d)\n", k == 0 ? "멈춤" : "꺼짐", L.done, (int)L.res.code, (int)L.res.data);
        ok(k == 0 ? "닫는 중 멈춤 → 데이터 '서버가 거절'(10) 그대로" : "닫는 중 꺼짐 → 데이터 '서버가 거절'(10) 그대로 · 결과 '도중에 꺼짐'",
           L.done && L.res.data == LTE_D_HTTP_FAIL && L.res.link_err == 404u && (k == 0 || L.res.code == LTE_R_DROPPED));
    }

    printf("보고 연결: 보내기가 SEND FAIL\n");
    fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t");
    lte_link_start(&L, now); run(60);
    F.send_fail = true;
    lte_link_put(&L, ln, strlen(ln)); now++; lte_step(&L, now);
    ok("닫고 다시 엶 · 줄은 그대로 둠", !lte_link_up(&L) && L.tx_len == 62u && L.link_reopens == 1u);
    F.send_fail = false;
    for (int i = 0; i < 12; i++) { now++; lte_step(&L, now); }
    ok("다시 열려 그 줄을 보냄", lte_link_up(&L) && L.tx_len == 0u && F.posts == 1);
    lte_stop(&L); run(120);

    printf("보고 연결: 망 등록을 못 함 · 데이터 연결을 못 엶\n");
    fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t"); F.reg_after = 100000;
    lte_link_start(&L, now); run(900);
    ok("등록 안 됨 → TLS 안 엶 · 꺼짐", L.done && L.res.code == LTE_R_NO_NET && F.sslopen_cmds == 0 && !F.on);
    fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t"); F.act_fail = true;
    lte_link_start(&L, now); run(900);
    ok("데이터 '연결 못 엶' · TLS 안 엶 · 꺼짐", L.done && L.res.data == LTE_D_ACT_FAIL && F.sslopen_cmds == 0 && !F.on);

    printf("MCU 만 다시 켜짐: 모듈은 켜진 채 · 데이터 연결 · TLS 소켓이 살아 있음 (11/30 17:37 실물)\n");
    fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t");
    F.on = true; F.boot_t = now - 600; F.io = true; F.act_open = true; F.tls_open = true;
    ok("시작 (켜진 모듈엔 PWRKEY 안 누름)", lte_link_start(&L, now) && !F.key_down);
    run(30);
    ok("열린 데이터 연결을 그대로 씀 · 옛 TLS 소켓 닫고 다시 열어 30 s 안에 열림", lte_link_up(&L) && F.sslclose_cmds >= 1 && F.sslopen_cmds == 1 &&
       L.res.data == LTE_D_LINK_UP && strcmp(L.res.ip, "10.64.12.7") == 0);
    lte_stop(&L); run(120);
    printf("MCU 만 다시 켜짐 · ping 시험도 같음\n");
    fresh(); L.data_on = true; F.on = true; F.boot_t = now - 600; F.io = true; F.act_open = true;
    lte_start(&L, now); run(600);
    ok("열린 연결 그대로 ping 받음", L.res.data == LTE_D_OK && L.res.ping_rcvd == 4u);
    ok("MCU 만 다시 켜짐 · 처음 열기: 늦은 대답이 없으면 구분 명령 없이 예전 명령 차례 그대로 (12/7 6차)", F.cgmi_cmds == 0 && F.qiact_cmds == 0);

    /* 검수 S1 (12/7 6차 2): 첫 AT+QIACT? 의 연결 줄만 잃음 → '없음'으로 보고 AT+QIACT=1 → ERROR(이미 열림). 처음 열기 ERROR 도 AT+QIACT? 로
     * 다시 봐서 열려 있으면 그대로 씀 (6차에서 빠졌던 것 — 6차 전엔 있었음). 연결 줄을 잃은 이상 AT+QIACT=1 하나(ERROR)는 피할 수 없음 */
    for (int v = 0; v < 3; v++) {
        printf("검수 S1: MCU 만 다시 켜짐 · 첫 AT+QIACT? 연결 줄을 잃음 (%s)\n", v == 0 ? "HTTPS 보고" : v == 1 ? "UDP 보고" : "ping 시험");
        if (v == 1) {
            link_begin(0);
        } else {
            fresh();
        }
        if (v == 0) {
            lte_link_cfg(&L, "h.example.com", "/lte/t");
        }
        F.on = true; F.boot_t = now - 600; F.io = true; F.act_open = true; F.tls_open = v == 0; F.udp_open = v == 1;
        F.lose_cmd = "AT+QIACT?"; F.lose_occ = 1; F.lose_line = 0; F.lose_seen = F.lost = 0;
        if (v == 2) {
            L.data_on = true;
            lte_start(&L, now);
            run(600);
            ok("줄을 잃음 · AT+QIACT=1 ERROR 하나 뒤 열린 연결 그대로 ping 받음 (데이터 1 · 4/4)", F.lost == 1 && L.res.data == LTE_D_OK &&
               L.res.ping_rcvd == 4u && F.act_open_errs == 1 && F.act_oks == 0);
        } else {
            lte_link_start(&L, now);
            for (int i = 0; i < 60 && !lte_link_up(&L) && !L.done; i++) { steps(1); }
            ok("줄을 잃음 · AT+QIACT=1 ERROR 하나 뒤 열린 연결 그대로 씀 · 옛 소켓 닫고 열기 한 번 · 데이터 7", F.lost == 1 && lte_link_up(&L) &&
               L.res.data == LTE_D_LINK_UP && F.act_open_errs == 1 && F.act_oks == 0 && opens(v == 0) == 1 &&
               (v == 0 ? F.sslclose_cmds : F.udpclose_cmds) >= 1);
            lte_stop(&L);
            run(120);
        }
        F.lose_cmd = NULL;
        L.done = false;
    }

    printf("보고 연결 뒤의 보통 시험은 예전 그대로 (ping)\n");
    lte_link_cfg(&L, "h.example.com", "/lte/t"); F.act_fail = false; L.data_on = true; L.done = false;
    ok("시작", lte_start(&L, now));
    run(600);
    ok("ping 4/4 · 보고 연결 아님 · 꺼짐", L.res.data == LTE_D_OK && L.res.ping_rcvd == 4u && !L.link_on && F.sslopen_cmds == 0 && !F.on);

    printf("서버 대답 본문의 줄 넘겨받기: \"F,\" · \"C,\" 로 시작하는 줄만 (12/1 원격 갱신)\n");
    {
        const char *req = "8992A03278A79D8B,7,016B0E600000000010";
        char l0[128], l1[128], l2[128], body[1024];
        f_line(0, l0); f_line(1, l1); f_line(2, l2);
        int tag = 7;
        lte_stop(&L); run(120); L.done = false;
        fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t");
        lte_set_line_cb(&L, on_line, &tag);
        F.body_cb = body_fixed;
        lte_link_start(&L, now); run(60);
        ok("(열림)", lte_link_up(&L));

        srv_body = NULL;                             /* 기본 본문 {"ok": true, "n": 1} */
        got_n = 0;
        post_wait(req, 4);
        ok("보통 대답(머리글 · JSON 본문)에선 안 부름 · 200 은 셈", got_n == 0 && srv_calls == 1 && L.link_ok == 1u && L.awaiting == 0u && L.tx_len == 0u);

        snprintf(body, sizeof(body), "%s\n%s\nC,0102\n%s\n", l0, l1, l2);
        srv_body = body;
        got_n = 0;
        got_signed = got_unsigned = 0;
        post_wait(req, 4);
        ok("F 줄 3 · C 줄 1 을 온 차례대로 그대로 넘김 · 넘겨준 ctx 그대로", got_n == 4 && got_tag == 7 && strcmp(got[0], l0) == 0 &&
           strcmp(got[1], l1) == 0 && strcmp(got[2], "C,0102") == 0 && strcmp(got[3], l2) == 0);
        ok("  HTTPS 본문 줄은 '서명 확인됨' 표시 없이 넘어옴 (12/17)", got_unsigned == 4 && got_signed == 0 && !L.line_signed);
        ok("본문이 있어도 200 은 한 번만 셈 · 칸 비움 · 다시 엶 없음", L.link_ok == 2u && L.link_http_err == 0u && L.awaiting == 0u && L.tx_len == 0u &&
           L.link_reopens == 0u);

        snprintf(body, sizeof(body), "%s\r\nC,07AABB\r\n%s\r\n", l0, l1);
        got_n = 0;
        post_wait(req, 4);
        ok("줄 끝이 CRLF 여도 같음 (\\r 은 안 딸려 옴)", got_n == 3 && strcmp(got[0], l0) == 0 && strcmp(got[1], "C,07AABB") == 0 && strcmp(got[2], l1) == 0);

        snprintf(body, sizeof(body), "%s\n%s", l0, l1);    /* 끝 줄에 줄바꿈 없음 */
        got_n = 0;
        post_wait(req, 4);
        ok("본문 끝 줄에 줄바꿈이 없어도 끝 줄까지 넘김", got_n == 2 && strcmp(got[1], l1) == 0 && L.link_ok == 4u);

        snprintf(body, sizeof(body), "f,0000,AA\nc,0102\n F,0001\nFX,1\nF\nC\n{\"F,\": 1}\nOKAY\n");
        got_n = 0;
        post_wait(req, 4);
        ok("비슷한 줄(소문자 · 앞 공백 · 쉼표 없음 · JSON)은 안 넘김", got_n == 0 && L.link_ok == 5u);

        /* 머리글이 더 붙음: 128자를 넘는 줄 · F, C, 가 줄 가운데 든 줄 */
        static char hdr[700];
        int hn = snprintf(hdr, sizeof(hdr), "X-Long: ");
        for (int i = 0; i < 300; i++) {
            hdr[hn++] = (char)('a' + i % 26);
        }
        snprintf(hdr + hn, sizeof(hdr) - (size_t)hn, "\r\nX-Note: F,0000,not-a-line\r\nSet-Cookie: C,0102; Path=/\r\nVia: 1.1 F,C,\r\n");
        F.hdr_extra = hdr;
        snprintf(body, sizeof(body), "%s\nC,0102\n", l2);
        got_n = 0;
        post_wait(req, 4);
        ok("머리글이 늘고 128자를 넘겨도 본문 줄만 넘김 · 200 셈", got_n == 2 && strcmp(got[0], l2) == 0 && strcmp(got[1], "C,0102") == 0 && L.link_ok == 6u);
        F.hdr_extra = NULL;

        /* 너무 긴 줄: 줄 칸(128)에서 잘림 — 넘치지 않고, 잘린 채 넘어감 (갱신 줄은 길이 · CRC 로 걸러짐) */
        static char big[900];
        int bn = snprintf(big, sizeof(big), "F,0003,");
        for (int i = 0; i < 400; i++) {
            big[bn++] = (char)("0123456789ABCDEF"[i % 16]);
        }
        snprintf(big + bn, sizeof(big) - (size_t)bn, "\nC,");
        bn += 3;
        for (int i = 0; i < 300; i++) {
            big[bn++] = '5';
        }
        snprintf(big + bn, sizeof(big) - (size_t)bn, "\n%s\n", l1);
        srv_body = big;
        got_n = 0;
        post_wait(req, 4);
        ok("400자 F 줄 · 300자 C 줄 → 127자로 잘려 넘어감 · 다음 줄은 온전", got_n == 3 && strlen(got[0]) == LTE_LINE_MAX - 1u &&
           strncmp(got[0], "F,0003,0123", 11) == 0 && strlen(got[1]) == LTE_LINE_MAX - 1u && strcmp(got[2], l1) == 0 && L.link_ok == 7u);
        srv_body = body;

        printf("대답이 두 조각으로 옴 (읽기 두 번): 줄 한가운데 · 줄 경계\n");
        snprintf(body, sizeof(body), "%s\n%s\n%s\n", l0, l1, l2);
        F.split_body_at = 109 + 50;                  /* 둘째 줄의 50자 뒤 */
        got_n = 0;
        const int rc0 = F.recv_cmds;
        post_wait(req, 6);
        ok("읽기 두 번", F.recv_cmds == rc0 + 2);
        ok("끊긴 줄은 앞 토막(50자)만 넘어가고 뒤 토막은 안 넘김 · 앞뒤 줄은 온전", got_n == 3 && strcmp(got[0], l0) == 0 && strlen(got[1]) == 50u &&
           strncmp(got[1], l1, 50) == 0 && strcmp(got[2], l2) == 0);
        ok("200 은 한 번 · 다시 엶 없음", L.link_ok == 8u && L.awaiting == 0u && L.link_reopens == 0u);
        F.split_body_at = 109;                       /* 첫 줄 줄바꿈 바로 뒤 */
        got_n = 0;
        post_wait(req, 6);
        ok("줄 경계에서 끊기면 세 줄 다 온전", got_n == 3 && strcmp(got[0], l0) == 0 && strcmp(got[1], l1) == 0 && strcmp(got[2], l2) == 0 && L.link_ok == 9u);
        /* 뒤 토막이 하필 "C," 로 시작: 둘째 줄 끝 16진 한 글자(C) 앞에서 끊김 → 뒤 토막 "C,<CRC 4자>" 가 명령 줄처럼 보임 */
        {
            char lc[128];
            f_line(1, lc);
            lc[102] = 'C';                           /* 내용 끝 글자 */
            snprintf(body, sizeof(body), "%s\n%s\n", l0, lc);
            F.split_body_at = 109 + 102;
            got_n = 0;
            post_wait(req, 6);
            printf("       (뒤 토막: %s)\n", got_n >= 3 ? got[2] : "-");
            /* 지금은 뒤 토막 "C,1021" 이 명령 줄처럼 넘어감 (받는 쪽 app.c 가 명령 번호 · 길이로 거름) — 읽기 사이 줄 잇기를 넣으면 달라짐 */
            ok("앞 줄은 온전 · 끊긴 줄 앞 토막은 F 줄 머리로 넘어감", got_n >= 2 && strcmp(got[0], l0) == 0 && strlen(got[1]) == 102u && strncmp(got[1], lc, 102) == 0);
        }

        printf("본문이 chunked 로 옴 (Content-Length 없음)\n");
        F.chunked = true;
        snprintf(body, sizeof(body), "%s\nC,0102\n%s\n", l0, l1);
        got_n = 0;
        const uint32_t ok0 = L.link_ok;
        post_wait(req, 4);
        ok("조각 길이 줄은 안 넘기고 본문 줄만 · 200 셈", got_n == 3 && strcmp(got[0], l0) == 0 && strcmp(got[1], "C,0102") == 0 && strcmp(got[2], l1) == 0 &&
           L.link_ok == ok0 + 1u && L.awaiting == 0u);
        F.chunked = false;

        printf("대답 두 개가 한 번에 옴 · 첫 본문 끝에 줄바꿈 없음 → 둘째 상태 줄이 F 줄 끝에 붙음\n");
        {
            snprintf(body, sizeof(body), "%s\n%s", l0, l1);    /* 줄바꿈 없이 끝남 */
            const uint32_t ok1 = L.link_ok, re1 = L.link_reopens;
            const int p1 = F.posts;
            F.resp_delay = 3;
            got_n = 0;
            lte_link_put(&L, req, strlen(req)); now++; lte_step(&L, now);
            lte_link_put(&L, req, strlen(req)); now++; lte_step(&L, now);
            ok("(POST 2 · 둘 다 대답 기다림)", F.posts == p1 + 2 && L.awaiting == 2u);
            for (int i = 0; i < 6; i++) { now++; lte_step(&L, now); }
            printf("       (줄 %d · 200 +%lu · 기다림 %u · 둘째 줄 길이 %u)\n", got_n, (unsigned long)(L.link_ok - ok1), (unsigned)L.awaiting,
                   got_n >= 2 ? (unsigned)strlen(got[1]) : 0u);
            ok("상태 줄 둘 다 셈 (대답 기다림 0 · 칸 비움)", L.link_ok == ok1 + 2u && L.awaiting == 0u && L.tx_len == 0u);
            ok("붙어 온 F 줄은 상태 줄을 떼고 108자 그대로 넘김 · 네 줄 다 옴", got_n == 4 && strcmp(got[1], l1) == 0 && strcmp(got[3], l1) == 0);
            for (int i = 0; i < 40; i++) { now++; lte_step(&L, now); }
            ok("그 뒤 30 s 대답 없음으로 다시 열지 않음", L.link_reopens == re1 && lte_link_up(&L));
            F.resp_delay = 1;
        }

        printf("받은 순번 알림 \"A,\" 줄도 넘김 (12/1) · 칸 남은 자리\n");
        {
            snprintf(body, sizeof(body), "A,0010,1234\na,0010,1234\n A,0011,0000\nAX,1\n%s\n", l0);
            got_n = 0;
            const uint32_t ok3 = L.link_ok;
            ok("빈 칸이면 남은 자리 640 B", lte_link_room(&L) == LTE_LINK_BUF);
            lte_link_put(&L, req, strlen(req));
            ok("한 줄 넣으면 그만큼 (줄바꿈 포함) 줄어듦", lte_link_room(&L) == LTE_LINK_BUF - strlen(req) - 1u);
            post_wait(req, 4);
            ok("A 줄은 그대로 넘김 · 소문자 · 앞 공백 · 쉼표 없음은 안 넘김 · 200 셈", got_n == 2 && strcmp(got[0], "A,0010,1234") == 0 &&
               strcmp(got[1], l0) == 0 && L.link_ok == ok3 + 1u && lte_link_room(&L) == LTE_LINK_BUF);
        }

        printf("받을 곳이 없으면 (lte_set_line_cb 안 함 · NULL) 그냥 지나감\n");
        lte_set_line_cb(&L, NULL, NULL);
        snprintf(body, sizeof(body), "%s\nC,0102\n%s", l0, l1);
        got_n = 0;
        const uint32_t ok2 = L.link_ok;
        post_wait(req, 4);
        ok("안 죽음 · 안 부름 · 200 은 그대로 셈", got_n == 0 && L.link_ok == ok2 + 1u && L.awaiting == 0u && lte_link_up(&L));
        lte_set_line_cb(&L, on_line, &tag);
        F.resp_delay = 3;
        got_n = 0;
        lte_set_line_cb(&L, NULL, NULL);
        lte_link_put(&L, req, strlen(req)); now++; lte_step(&L, now);
        lte_link_put(&L, req, strlen(req)); now++; lte_step(&L, now);
        for (int i = 0; i < 6; i++) { now++; lte_step(&L, now); }
        ok("받을 곳이 없어도 F 줄 끝에 붙은 상태 줄은 셈", L.link_ok == ok2 + 3u && L.awaiting == 0u);
        F.resp_delay = 1;

        printf("보고 연결이 아닐 때(LTE 시험)는 줄을 안 넘김\n");
        lte_stop(&L); run(120); L.done = false;
        fresh();
        lte_set_line_cb(&L, on_line, &tag);
        got_n = 0;
        lte_start(&L, now);
        for (int i = 0; i < 30; i++) { now++; lte_step(&L, now); }
        fake_lte_urc(&F, "\r\nF,0000,AABB\r\nC,0102\r\n");
        run(600);
        ok("안 부름", got_n == 0 && L.done);
        ok("보고 연결이 아니면 남은 자리 0", lte_link_room(&L) == 0u);
        F.body_cb = NULL;
    }

    test_udp();
    test_udp_1207();
    test_r2();
    test_r4();
    test_r5();
    test_r6();
    test_r6_reboot();
    test_r7();
    test_r8();
    test_r9();
    test_r10();
    test_r11();

    printf("\n%d / %d 통과\n", checks - fails, checks);
    return fails ? 1 : 0;
}
