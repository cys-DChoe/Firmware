/* LTE UDP 보고 패킷 (암호화 + 서명) 맥 시험 — RFC 벡터 · 만들고 풀기 · 변조 거르기 · 머리 서명(값싼 거름) · 파이썬(gm_udp.py)과 맞대 볼 벡터 쓰기 */
#include <stdio.h>
#include <string.h>
#include "gmudp.h"

static int fails = 0, checks = 0;
static void ok(const char *what, bool v)
{
    checks++;
    if (!v) {
        fails++;
    }
    printf("  %s %s\n", v ? "ok  " : "FAIL", what);
}

static void hexs(const uint8_t *b, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++) {
        sprintf(out + 2 * i, "%02x", b[i]);
    }
    out[2 * n] = '\0';
}

static bool same_hex(const uint8_t *b, size_t n, const char *want)
{
    char h[4096];
    hexs(b, n, h);
    return strcmp(h, want) == 0;
}

int main(int argc, char **argv)
{
    printf("-- 기본 계산 (RFC 벡터)\n");
    {
        uint8_t key[32], buf[114];
        const uint8_t nonce[12] = {0, 0, 0, 0, 0, 0, 0, 0x4A, 0, 0, 0, 0};
        for (int i = 0; i < 32; i++) {
            key[i] = (uint8_t)i;
        }
        memcpy(buf, "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.", 114);
        gmudp_chacha20(key, nonce, 1u, buf, sizeof(buf));
        ok("ChaCha20 — RFC 8439 2.4.2", same_hex(buf, sizeof(buf),
           "6e2e359a2568f98041ba0728dd0d6981e97e7aec1d4360c20a27afccfd9fae0bf91b65c5524733ab8f593dabcd62b3571639d624e65152ab8f530c359f0861d8"
           "07ca0dbf500d6a6156a38e088a22b65e52bc514d16ccf806818ce91ab77937365af90bbf74a35be6b40b8eedf2785e42874d"));
        gmudp_chacha20(key, nonce, 1u, buf, sizeof(buf));
        ok("한 번 더 돌리면 원래 글", memcmp(buf, "Ladies and Gentlemen", 20) == 0);
        uint8_t m[32];
        gmudp_hmac((const uint8_t *)"Jefe", 4, (const uint8_t *)"what do ya ", 11, (const uint8_t *)"want for ", 9, (const uint8_t *)"nothing?", 8, m);
        ok("HMAC-SHA256 — RFC 4231 2번 (세 토막으로 나눠 넣음)", same_hex(m, 32, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
        uint8_t big[131];
        memset(big, 0xAA, sizeof(big));
        gmudp_hmac(big, sizeof(big), (const uint8_t *)"Test Using Larger Than Block-Size Key - Hash Key First", 54, NULL, 0, NULL, 0, m);
        ok("HMAC-SHA256 — RFC 4231 6번 (긴 키)", same_hex(m, 32, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"));
    }

    uint8_t master[32];
    for (int i = 0; i < 32; i++) {
        master[i] = (uint8_t)(0xC0 + i * 7);
    }
    const uint8_t eui[8] = {0x89, 0x92, 0xA0, 0x32, 0x78, 0xA7, 0x9D, 0x8B};
    gmudp_keys_t k;
    gmudp_derive(master, &k);

    printf("-- 크기\n");
    ok("머리 24 B (16 + 머리 서명 8) · 서명 12 B · 평문 최대 1164 B", GMUDP_HDR == 24u && GMUDP_HM == 8u && GMUDP_TAG == 12u &&
       GMUDP_PLAIN_MAX == 1164u && GMUDP_HDR + GMUDP_PLAIN_MAX + GMUDP_TAG == GMUDP_MAX);
    ok("1분 줄 31개(1116 B)가 한 패킷에 들어감", GMUDP_PLAIN_MAX >= 31u * 36u);

    printf("-- 만들고 풀기\n");
    uint8_t plain[GMUDP_PLAIN_MAX], pkt[GMUDP_MAX + 8], out[GMUDP_MAX], up_tag[GMUDP_TAG];
    size_t n = 0;
    for (size_t i = 0; i < sizeof(plain); i++) {
        plain[i] = (uint8_t)(i * 13 + 5);
    }
    {
        const size_t len = gmudp_seal(&k, false, 0, eui, 0x6B160001u, NULL, plain, 72, pkt);
        ok("올림 72 B → 패킷 108 B · 머리 값", len == 108u && pkt[0] == GMUDP_T_UP && gmudp_len(pkt) == 108u && gmudp_part(pkt) == 0u &&
           memcmp(gmudp_eui(pkt), eui, 8) == 0 && gmudp_ctr(pkt) == 0x6B160001u);
        ok("암호문은 평문과 다름", memcmp(pkt + GMUDP_HDR, plain, 72) != 0);
        ok("풀면 같은 평문", gmudp_open(&k, false, pkt, len, NULL, out, &n) == 0 && n == 72u && memcmp(out, plain, 72) == 0);
        memcpy(up_tag, pkt + len - GMUDP_TAG, GMUDP_TAG);
        ok("내림으로는 안 풀림 (종류가 다름)", gmudp_open(&k, true, pkt, len, NULL, out, &n) != 0);
        bool all = true;
        for (size_t i = 0; i < len; i++) {      /* 어느 바이트든 한 비트만 바뀌어도 거름 */
            pkt[i] ^= 0x04u;
            all = all && gmudp_open(&k, false, pkt, len, NULL, out, &n) != 0;
            pkt[i] ^= 0x04u;
        }
        ok("어느 바이트를 바꿔도 거름 (머리 · 머리 서명 · 암호문 · 서명)", all);
        ok("머리 확인: 맞음", gmudp_head_ok(&k, false, pkt, len, NULL));
        bool head_all = true, body_pass = true;
        for (size_t i = 0; i < len; i++) {      /* 머리 24 B 는 한 비트만 바뀌어도 머리 확인에서 거름 · 그 뒤(암호문 · 서명)는 머리 확인은 지나고 풀기에서 거름 */
            pkt[i] ^= 0x01u;
            if (i < GMUDP_HDR) {
                head_all = head_all && !gmudp_head_ok(&k, false, pkt, len, NULL);
            } else {
                body_pass = body_pass && gmudp_head_ok(&k, false, pkt, len, NULL) && gmudp_open(&k, false, pkt, len, NULL, out, &n) != 0;
            }
            pkt[i] ^= 0x01u;
        }
        ok("머리 24 B 어느 비트를 바꿔도 머리 확인에서 거름 (종류 · 조각 · 길이 · DevEUI · ctr · 머리 서명)", head_all);
        ok("암호문 · 서명만 바꾸면 머리 확인은 지나고 풀기에서 거름", body_pass);
        {
            /* 진짜 DevEUI · 새 ctr · 아무 머리 서명 (키 없는 위조) → 머리 확인에서 거름, 풀기는 평문 칸을 안 건드림 (풀지도 않음) */
            uint8_t f[GMUDP_MAX];
            memcpy(f, pkt, len);
            f[15] ^= 0x40u;                     /* ctr 를 새 값으로 */
            bool forged = true;
            for (unsigned r = 0; r < 64u; r++) {
                for (unsigned i = 0; i < GMUDP_HM; i++) {
                    f[16 + i] = (uint8_t)(r * 37u + i * 11u + 1u);
                }
                memset(out, 0x5A, sizeof(out));
                forged = forged && !gmudp_head_ok(&k, false, f, len, NULL) && gmudp_open(&k, false, f, len, NULL, out, &n) != 0 &&
                         out[0] == 0x5Au && out[71] == 0x5Au && n == 0u;
            }
            ok("위조(진짜 DevEUI · 새 ctr · 아무 머리 서명 64개) → 머리 확인에서 거름 · 풀기도 평문 칸을 안 건드림", forged);
            memcpy(f, pkt, len);
            f[12] ^= 0x01u;
            ok("머리 서명은 그대로 두고 ctr 만 바꿔도 거름", !gmudp_head_ok(&k, false, f, len, NULL));
        }
        ok("머리 확인: 종류(내림으로) · 길이 칸과 다른 len · 너무 짧음 · 너무 김 → 거름",
           !gmudp_head_ok(&k, true, pkt, len, NULL) && !gmudp_head_ok(&k, false, pkt, len - 1u, NULL) &&
           !gmudp_head_ok(&k, false, pkt, len + 1u, NULL) && !gmudp_head_ok(&k, false, pkt, GMUDP_HDR + GMUDP_TAG - 1u, NULL) &&
           !gmudp_head_ok(&k, false, pkt, GMUDP_MAX + 1u, NULL));
        ok("길이를 줄여 주면 거름", gmudp_open(&k, false, pkt, len - 1u, NULL, out, &n) != 0);
        gmudp_keys_t other;
        master[0] ^= 1u;
        gmudp_derive(master, &other);
        master[0] ^= 1u;
        ok("다른 기기 키로는 안 풀림 · 머리 확인도 안 됨", gmudp_open(&other, false, pkt, len, NULL, out, &n) != 0 &&
           !gmudp_head_ok(&other, false, pkt, len, NULL));
        uint8_t p2[GMUDP_MAX];
        const size_t l2 = gmudp_seal(&k, false, 0, eui, 0x6B160002u, NULL, plain, 72, p2);
        ok("순번만 달라도 머리 서명 · 암호문 · 서명이 통째로 달라짐", l2 == len && memcmp(p2 + 16, pkt + 16, GMUDP_HM) != 0 &&
           memcmp(p2 + GMUDP_HDR, pkt + GMUDP_HDR, 72) != 0 && memcmp(p2 + len - GMUDP_TAG, up_tag, GMUDP_TAG) != 0);
    }
    {
        /* 제자리 만들기: 평문을 패킷 칸의 머리 뒤에 미리 써 둠 (lte.c 가 이렇게 씀) */
        uint8_t a[GMUDP_MAX], b[GMUDP_MAX];
        memcpy(a + GMUDP_HDR, plain, 300);
        const size_t la = gmudp_seal(&k, false, 0, eui, 7u, NULL, a + GMUDP_HDR, 300, a);
        const size_t lb = gmudp_seal(&k, false, 0, eui, 7u, NULL, plain, 300, b);
        ok("제자리에서 만든 것 = 따로 만든 것", la == lb && memcmp(a, b, la) == 0);
        ok("가장 큰 평문(1164 B) → 1200 B", gmudp_seal(&k, false, 0, eui, 8u, NULL, plain, GMUDP_PLAIN_MAX, pkt) == GMUDP_MAX &&
           gmudp_open(&k, false, pkt, GMUDP_MAX, NULL, out, &n) == 0 && n == GMUDP_PLAIN_MAX && memcmp(out, plain, n) == 0);
        ok("그보다 크면 안 만듦", gmudp_seal(&k, false, 0, eui, 8u, NULL, plain, GMUDP_PLAIN_MAX + 1u, pkt) == 0u);
        ok("빈 평문도 됨 (36 B)", gmudp_seal(&k, false, 0, eui, 9u, NULL, plain, 0, pkt) == 36u && gmudp_head_ok(&k, false, pkt, 36, NULL) &&
           gmudp_open(&k, false, pkt, 36, NULL, out, &n) == 0 && n == 0u);
    }
    {
        const uint8_t reply[] = "\0A,0000123\nC,090BB80C800BB8,1D0F\n";
        const size_t len = gmudp_seal(&k, true, 1, eui, 0x6B160001u, up_tag, reply, sizeof(reply) - 1u, pkt);
        ok("내림: 올림 서명을 묶어 풀면 같은 글", gmudp_open(&k, true, pkt, len, up_tag, out, &n) == 0 && n == sizeof(reply) - 1u &&
           memcmp(out, reply, n) == 0 && gmudp_part(pkt) == 1u);
        uint8_t other_tag[GMUDP_TAG];
        memcpy(other_tag, up_tag, GMUDP_TAG);
        other_tag[3] ^= 0x80u;
        ok("다른 올림에 대한 대답이면 거름 (옛 대답 다시 보내기)", gmudp_open(&k, true, pkt, len, other_tag, out, &n) != 0);
        ok("묶음 없이도 안 풀림", gmudp_open(&k, true, pkt, len, NULL, out, &n) != 0);
        ok("내림 머리 확인: 맞는 묶음만 (다른 올림 서명 · 묶음 없음 · 올림으로는 거름)", gmudp_head_ok(&k, true, pkt, len, up_tag) &&
           !gmudp_head_ok(&k, true, pkt, len, other_tag) && !gmudp_head_ok(&k, true, pkt, len, NULL) && !gmudp_head_ok(&k, false, pkt, len, up_tag));
        bool dn_body = true;
        for (size_t i = GMUDP_HDR; i < len; i++) {   /* 내림 암호문 · 서명만 바뀜 → 머리 확인은 지나고 풀기에서 거름 */
            pkt[i] ^= 0x80u;
            dn_body = dn_body && gmudp_head_ok(&k, true, pkt, len, up_tag) && gmudp_open(&k, true, pkt, len, up_tag, out, &n) != 0;
            pkt[i] ^= 0x80u;
        }
        ok("내림 암호문 · 서명 변조 → 풀기에서 거름", dn_body);
    }

    if (argc > 1) {
        /* 파이썬과 맞대 볼 벡터: "U|D <기기 키> <묶음(없으면 -)> <조각> <ctr> <평문> <패킷>" */
        FILE *f = fopen(argv[1], "w");
        if (f == NULL) {
            printf("  FAIL 벡터 파일을 못 엶\n");
            return 1;
        }
        static const size_t sizes[] = {0, 1, 36, 63, 64, 65, 300, 1116, GMUDP_PLAIN_MAX};
        char hm[65], hb[25], hp[2 * GMUDP_PLAIN_MAX + 1], hk[2 * GMUDP_MAX + 1];
        hexs(master, 32, hm);
        hexs(up_tag, GMUDP_TAG, hb);
        for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
            for (int down = 0; down < 2; down++) {
                const uint32_t ctr = 0x6B160000u + (uint32_t)i * 977u;
                const size_t len = gmudp_seal(&k, down != 0, (uint8_t)(down ? i % 8u : 0u), eui, ctr, down ? up_tag : NULL, plain, sizes[i], pkt);
                hexs(plain, sizes[i], hp);
                hexs(pkt, len, hk);
                fprintf(f, "%c %s %s %u %lu %s %s\n", down ? 'D' : 'U', hm, down ? hb : "-", (unsigned)(down ? i % 8u : 0u),
                        (unsigned long)ctr, sizes[i] ? hp : "-", hk);
            }
        }
        fclose(f);
    }
    printf("gmudp: %d개 중 %d개 실패\n", checks, fails);
    return fails == 0 ? 0 : 1;
}
