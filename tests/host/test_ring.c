/* 외부 플래시(W25Q128) · 1분 기록 링 맥 시험
 * 가짜 칩은 데이터시트대로 움직임: 쓰기 허용(WEL) 없으면 무시 · 비트는 1 → 0 만 · 페이지 끝에서 앞으로 감음 ·
 * 지우기 = FFh · 잠(B9h) 중엔 ABh 만 받음 · BUSY 를 몇 번 보여 줌. 전원 끊김은 "몇 바이트만 쓰고 멈춤"으로 흉내냄.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ring.h"
#include "w25q.h"

static int fails = 0, checks = 0;

static void ok(const char *what, bool v)
{
    checks++;
    if (!v) {
        fails++;
    }
    printf("  %s %s\n", v ? "ok  " : "FAIL", what);
}

#include "fake_w25q.h"

static void rep_for(uint32_t i, uint8_t *rep)
{
    for (uint32_t k = 0; k < RING_REPORT_SIZE; k++) {
        rep[k] = (uint8_t)(i * 7u + k);
    }
}

static bool read_matches(const ring_t *r, uint32_t seq, uint32_t i)
{
    ring_rec_t rec;
    uint8_t rep[RING_REPORT_SIZE];
    rep_for(i, rep);
    return ring_read(r, seq, &rec) == RING_OK && rec.seq == seq && memcmp(rec.report, rep, sizeof(rep)) == 0;
}

/* ---------- 시험 ---------- */

static void test_w25q(void)
{
    printf("W25Q128 명령 (가짜 칩)\n");
    chip_new();
    ok("JEDEC EF 40 18 → 시작 OK", w25q_init(&DEV) == W25Q_OK);
    C.jedec = 0xC22018;   /* 다른 회사 칩 */
    ok("다른 칩 ID → 오류", w25q_init(&DEV) == W25Q_E_ID);
    C.jedec = W25Q_JEDEC;
    ok("잠 → 시작하면 ABh 로 깨워서 OK", w25q_sleep(&DEV) == W25Q_OK && C.asleep && w25q_init(&DEV) == W25Q_OK && !C.asleep);

    const uint8_t d[4] = {0x12, 0x34, 0x56, 0x78};
    uint8_t got[4];
    C.busy_after_write = 3;
    ok("페이지 쓰기 → 다시 읽기 같음 (BUSY 3번 기다림)",
       w25q_program(&DEV, 0x1000, d, 4) == W25Q_OK && w25q_read(&DEV, 0x1000, got, 4) == W25Q_OK && memcmp(d, got, 4) == 0);
    const uint8_t z[1] = {0xF0};
    w25q_program(&DEV, 0x1000, z, 1);
    w25q_read(&DEV, 0x1000, got, 1);
    ok("이미 쓴 바이트에 또 쓰면 1 → 0 만 (12 & F0 = 10)", got[0] == 0x10);
    ok("페이지 끝 넘는 쓰기는 막음", w25q_program(&DEV, 0x10FE, d, 4) == W25Q_E_ARG);
    ok("섹터 지우기 → FFh", w25q_erase_sector(&DEV, 0x1000) == W25Q_OK && w25q_read(&DEV, 0x1000, got, 4) == W25Q_OK &&
                               got[0] == 0xFF && got[3] == 0xFF);
    ok("섹터 경계 아닌 지우기는 막음", w25q_erase_sector(&DEV, 0x1100) == W25Q_E_ARG);
    ok("칩 끝 넘는 읽기는 막음", w25q_read(&DEV, W25Q_SIZE - 2, got, 4) == W25Q_E_ARG);
    C.busy_after_write = 100000;
    ok("BUSY 가 안 풀리면 시간 초과", w25q_program(&DEV, 0x2000, d, 4) == W25Q_E_TIMEOUT);
    C.busy_polls = 0;
    C.busy_after_write = 0;
}

static void test_ring_basic(void)
{
    printf("링 — 처음 · 쓰기 · 다시 켜기\n");
    chip_new();
    ring_t r;
    ok("빈 칩 → 순번 0 부터", ring_mount(&r, &DEV, 0, RING_DEFAULT_SECTORS) == RING_OK && r.next_seq == 0);
    ok("기본 칸 수 196,608 ≥ 90일(129,600)", r.slots == 196608u && r.slots >= RING_90_DAYS);
    uint8_t rep[RING_REPORT_SIZE];
    uint32_t seq = 99;
    for (uint32_t i = 0; i < 3; i++) {
        rep_for(i, rep);
        ring_append(&r, rep, &seq);
    }
    ok("세 개 쓰면 순번 0 · 1 · 2", seq == 2 && r.next_seq == 3);
    ok("읽은 값 = 쓴 값", read_matches(&r, 0, 0) && read_matches(&r, 2, 2));
    ok("아직 안 쓴 순번 3 은 없음", !read_matches(&r, 3, 3));
    ok("첫 칸 쓸 때 섹터 한 번 지움", C.erases == 1);
    const uint8_t *raw = C.mem + 64;
    bool tail_ff = true;
    for (int k = 36; k < 64; k++) {
        tail_ff = tail_ff && raw[k] == 0xFF;
    }
    ok("칸 배치(64 B): 순번(작은 쪽 먼저) · 보고 28 B · 표시 FFh · 예비 FFh · CRC(0–31) · 36–63 FFh",
       raw[0] == 1 && raw[1] == 0 && raw[4] == 7 && raw[31] == (uint8_t)(7 + 27) && raw[32] == 0xFF && raw[33] == 0xFF &&
           (raw[34] | raw[35] << 8) == ring_crc16(raw, 32) && tail_ff);

    ring_t r2;
    ok("다시 켜면 다음 순번 3", ring_mount(&r2, &DEV, 0, RING_DEFAULT_SECTORS) == RING_OK && r2.next_seq == 3);
    ring_rec_t last;
    ok("마지막 기록 = 순번 2 (누적량 되살리기)", ring_last(&r2, &last) == RING_OK && last.seq == 2);
    ok("CRC-16/CCITT-FALSE \"123456789\" = 29B1", ring_crc16((const uint8_t *)"123456789", 9) == 0x29B1);
}

static void test_ring_wrap(void)
{
    printf("링 — 한 바퀴 넘기기 (4섹터 = 256칸으로 줄여 시험)\n");
    chip_new();
    ring_t r;
    ring_mount(&r, &DEV, 0x100000, 4);
    uint8_t rep[RING_REPORT_SIZE];
    for (uint32_t i = 0; i < 600; i++) {
        rep_for(i, rep);
        ring_append(&r, rep, NULL);
    }
    ok("600개 쓰면 다음 순번 600", r.next_seq == 600);
    ok("가장 오래 남은 순번 384 (쓰는 섹터 576–639 바로 다음 섹터부터)", r.oldest_seq == 384);
    ok("순번 383 없음 · 384 있음 · 599 있음", !read_matches(&r, 383, 383) && read_matches(&r, 384, 384) && read_matches(&r, 599, 599));
    ok("섹터 지우기 10번 (600칸 ÷ 64칸, 섹터 첫 칸마다)", C.erases == 10);
    ok("링 밖(0x100000 앞) 은 안 건드림", C.mem[0x0FFFFF] == 0xFF && C.mem[0x104000] == 0xFF);
    ring_t r2;
    ring_mount(&r2, &DEV, 0x100000, 4);
    ok("다시 켜도 600 · 384", r2.next_seq == 600 && r2.oldest_seq == 384);
}

static void test_ring_power_cut(void)
{
    printf("링 — 쓰다가 전원 끊김\n");
    chip_new();
    ring_t r;
    ring_mount(&r, &DEV, 0, 8);   /* 8섹터 = 512칸 (64칸/섹터) */
    uint8_t rep[RING_REPORT_SIZE];
    for (uint32_t i = 0; i < 300; i++) {
        rep_for(i, rep);
        ring_append(&r, rep, NULL);
    }
    C.cut_program_at = 10;                    /* 순번 300 을 10바이트만 쓰고 끊김 */
    rep_for(300, rep);
    ring_append(&r, rep, NULL);
    C.dead = false;
    ring_t r2;
    ring_mount(&r2, &DEV, 0, 8);
    ok("다시 켜면 깨진 칸 건너 다음 순번 301", r2.next_seq == 301);
    ok("깨진 300 은 없음 · 299 는 있음", !read_matches(&r2, 300, 300) && read_matches(&r2, 299, 299));
    ring_rec_t last;
    ok("마지막 기록은 깨진 칸 앞 299", ring_last(&r2, &last) == RING_OK && last.seq == 299);
    rep_for(301, rep);
    uint32_t seq;
    ok("이어서 쓰면 301", ring_append(&r2, rep, &seq) == RING_OK && seq == 301 && read_matches(&r2, 301, 301));

    printf("링 — 새 섹터 첫 칸에서 끊김\n");
    for (uint32_t i = 302; i < 384; i++) {
        rep_for(i, rep);
        ring_append(&r2, rep, NULL);
    }
    C.cut_program_at = 5;                     /* 순번 384 = 섹터 6 첫 칸 */
    rep_for(384, rep);
    ring_append(&r2, rep, NULL);
    C.dead = false;
    ring_t r3;
    ring_mount(&r3, &DEV, 0, 8);
    ok("깨진 첫 칸 섹터는 무시 → 다음 순번 384 (다시 지우고 씀)", r3.next_seq == 384);
    const int erases = C.erases;
    rep_for(384, rep);
    ok("384 다시 씀 · 섹터 다시 지움", ring_append(&r3, rep, &seq) == RING_OK && seq == 384 && C.erases == erases + 1 &&
                                             read_matches(&r3, 384, 384));

    printf("링 — 섹터 지우다 끊김 (반만 지워짐)\n");
    for (uint32_t i = 385; i < 512; i++) {
        rep_for(i, rep);
        ring_append(&r3, rep, NULL);
    }
    C.cut_erase_at = 2048;                    /* 순번 512 = 섹터 0 두 바퀴째, 반만 지워짐 */
    rep_for(512, rep);
    ring_append(&r3, rep, NULL);              /* 지우는 중 끊김 → 쓰기는 못 함 */
    C.dead = false;
    ring_t r4;
    ring_mount(&r4, &DEV, 0, 8);
    ok("다시 켜면 이어 쓸 순번 512", r4.next_seq == 512);
    ok("지워진 앞 반(순번 10)은 없음 · 남은 뒤 반(순번 40)은 옛 값 그대로",
       !read_matches(&r4, 10, 10) && read_matches(&r4, 40, 40));
    rep_for(512, rep);
    ok("512 를 쓰면 섹터를 처음부터 다시 다 지움", ring_append(&r4, rep, &seq) == RING_OK && seq == 512 &&
                                                         read_matches(&r4, 512, 512) && !read_matches(&r4, 40, 40));
    ring_t r5;
    ring_mount(&r5, &DEV, 0, 8);
    ok("다시 켜면 513", r5.next_seq == 513);
}

static void test_ring_sent(void)
{
    printf("링 — 보냄 표시 · 못 보낸 것 찾기\n");
    chip_new();
    ring_t r;
    ring_mount(&r, &DEV, 0, 4);
    uint8_t rep[RING_REPORT_SIZE];
    for (uint32_t i = 0; i < 20; i++) {
        rep_for(i, rep);
        ring_append(&r, rep, NULL);
    }
    for (uint32_t s = 0; s < 20; s++) {
        if (s != 12 && s != 15) {
            ring_mark_sent(&r, s);
        }
    }
    uint32_t seq = 0;
    ok("최근 10칸에서 못 보낸 가장 오래된 것 = 12", ring_find_unsent(&r, 10, &seq) == RING_OK && seq == 12);
    ok("최근 6칸에서는 15", ring_find_unsent(&r, 6, &seq) == RING_OK && seq == 15);
    ok("최근 4칸엔 없음", ring_find_unsent(&r, 4, &seq) == RING_E_MISSING);
    ring_rec_t rec;
    ok("표시를 고쳐도 보고 내용 · CRC 그대로", ring_read(&r, 11, &rec) == RING_OK && rec.sent && read_matches(&r, 11, 11));
    ok("두 번 표시해도 OK", ring_mark_sent(&r, 11) == RING_OK);
    const uint8_t *raw = C.mem + 11 * 64;
    ok("표시 바이트 FEh · 예비 FFh", raw[32] == 0xFE && raw[33] == 0xFF);
    ring_t r2;
    ring_mount(&r2, &DEV, 0, 4);
    ok("다시 켜도 12 가 못 보낸 것으로 남음", ring_find_unsent(&r2, 100, &seq) == RING_OK && seq == 12);
    ok("없는 순번 표시 → 없음", ring_mark_sent(&r2, 25) == RING_E_MISSING);
}

static void test_ring_verify(void)
{
    printf("링 — 써도 안 써지는 칸(불량)\n");
    chip_new();
    ring_t r;
    ring_mount(&r, &DEV, 0, 4);
    uint8_t rep[RING_REPORT_SIZE];
    rep_for(0, rep);
    ring_append(&r, rep, NULL);
    C.stuck_program = 1;
    rep_for(1, rep);
    uint32_t seq = 0;
    ok("한 번 안 써지면 같은 칸(순번 1)에 다시 씀 · 안 버림 (12/3)", ring_append(&r, rep, &seq) == RING_OK && seq == 1 && r.skipped == 0);
    C.stuck_program = 2;
    rep_for(2, rep);
    ok("같은 칸이 두 번 다 안 써지면 그 칸을 버리고 다음 칸(순번 3)에 씀", ring_append(&r, rep, &seq) == RING_OK && seq == 3 && r.skipped == 1);
    ok("순번 2 는 없음 · 3 은 그 내용", !read_matches(&r, 2, 2) && read_matches(&r, 3, 2));
    C.stuck_program = 4;
    ok("네 번 다 안 써지면 확인 실패", ring_append(&r, rep, &seq) == RING_E_VERIFY);
    ok("섹터 경계 아닌 시작 주소 거부", ring_mount(&r, &DEV, 100, 4) == RING_E_ARG);
}

static void test_ring_first_slot(void)
{
    printf("링 — 섹터 첫 칸을 버린 채 다시 켬 (12/3 검수 1번)\n");
    chip_new();
    ring_t r;
    ring_mount(&r, &DEV, 0, 4);
    uint8_t rep[RING_REPORT_SIZE];
    for (uint32_t i = 0; i < RING_PER_SECTOR; i++) {
        rep_for(i, rep);
        ring_append(&r, rep, NULL);
    }
    C.stuck_program = 2;                    /* 순번 64(둘째 섹터 첫 칸)가 두 번 다 안 써짐 → 버리고 65 에 씀 */
    rep_for(65, rep);
    uint32_t seq = 0;
    ok("섹터 첫 칸 버리고 65 에 씀", ring_append(&r, rep, &seq) == RING_OK && seq == 65 && r.skipped == 1);
    rep_for(66, rep);
    ring_append(&r, rep, NULL);
    ring_t r2;
    ok("다시 켜면 다음 순번 67 (64 로 되돌아가 섹터를 지우지 않음)", ring_mount(&r2, &DEV, 0, 4) == RING_OK && r2.next_seq == 67);
    rep_for(67, rep);
    const int er0 = C.erases;
    ok("다음 쓰기에 지우기 없음 · 65 · 66 이 남음", ring_append(&r2, rep, &seq) == RING_OK && seq == 67 && C.erases == er0 &&
                                                     read_matches(&r2, 65, 65) && read_matches(&r2, 66, 66) && read_matches(&r2, 63, 63));
    /* 빈 섹터는 그대로 빈 것으로 (첫 3칸 다 FFh) */
    chip_new();
    ring_mount(&r, &DEV, 0, 4);
    ok("빈 링은 순번 0", r.next_seq == 0);
}

static void test_ring_ext(void)
{
    printf("링 — 긴 내용 · 포트 (12/1: 1분 보고 v3 34 B · 다른 포트 기록)\n");
    chip_new();
    ring_t r;
    ring_mount(&r, &DEV, 0, 4);
    uint8_t old[RING_REPORT_SIZE], v3[34], ev[22];
    rep_for(0, old);
    for (unsigned k = 0; k < sizeof(v3); k++) {
        v3[k] = (uint8_t)(0x30 + k);
    }
    for (unsigned k = 0; k < sizeof(ev); k++) {
        ev[k] = (uint8_t)(0x90 + k);
    }
    uint32_t s0 = 9, s1 = 9, s2 = 9;
    ok("옛 모양(28 B) · v3(34 B) · 다른 포트 22 B 차례로 씀",
       ring_append(&r, old, &s0) == RING_OK && ring_append_rec(&r, 1, v3, 34, &s1) == RING_OK &&
           ring_append_rec(&r, 8, ev, 22, &s2) == RING_OK && s0 == 0 && s1 == 1 && s2 == 2);
    const uint8_t *raw1 = C.mem + 64;
    ok("v3 칸: 앞 28 B 는 4–31 · 뒤 6 B 는 36–41 · 길이 34 · 포트 1 · 뒤쪽 CRC",
       raw1[4] == 0x30 && raw1[31] == 0x30 + 27 && raw1[36] == 0x30 + 28 && raw1[41] == 0x30 + 33 && raw1[42] == 0xFF &&
           raw1[60] == 34 && raw1[61] == 1 && (raw1[62] | raw1[63] << 8) == ring_crc16(raw1 + 36, 26) &&
           (raw1[34] | raw1[35] << 8) == ring_crc16(raw1, 32));
    ring_rec_t rec;
    ok("옛 칸 읽기: 길이 28 · 포트 1 · 안 보냄",
       ring_read(&r, 0, &rec) == RING_OK && rec.len == 28 && rec.port == 1 && !rec.sent &&
           memcmp(rec.report, old, 28) == 0);
    ok("v3 읽기: 34 B 그대로", ring_read(&r, 1, &rec) == RING_OK && rec.len == 34 && rec.port == 1 && memcmp(rec.report, v3, 34) == 0);
    ok("다른 포트 읽기: 22 B · 포트 8", ring_read(&r, 2, &rec) == RING_OK && rec.len == 22 && rec.port == 8 &&
                                      memcmp(rec.report, ev, 22) == 0);
    ok("보냄 표시 → FEh", ring_mark_sent(&r, 1) == RING_OK && raw1[32] == 0xFE && ring_read(&r, 1, &rec) == RING_OK && rec.sent);
    ok("표시를 고쳐도 내용 · 두 CRC 그대로", ring_read(&r, 1, &rec) == RING_OK && memcmp(rec.report, v3, 34) == 0);
    ok("길이 0 · 53 · 포트 FFh 거부", ring_append_rec(&r, 1, v3, 0, NULL) == RING_E_ARG &&
                                         ring_append_rec(&r, 1, v3, 53, NULL) == RING_E_ARG &&
                                         ring_append_rec(&r, 0xFF, v3, 34, NULL) == RING_E_ARG);
    uint32_t us = 99;
    ok("포트로 골라 찾기: 포트 1 은 0 · 포트 8 은 2 · 포트 9 는 없음 · 모두면 0",
       ring_find_unsent_port(&r, 10, 1, &us) == RING_OK && us == 0 && ring_find_unsent_port(&r, 10, 8, &us) == RING_OK &&
           us == 2 && ring_find_unsent_port(&r, 10, 9, &us) == RING_E_MISSING && ring_find_unsent(&r, 10, &us) == RING_OK &&
           us == 0);
    ring_t r2;
    ring_mount(&r2, &DEV, 0, 4);
    ok("다시 켜도 다음 순번 3", r2.next_seq == 3);

    printf("링 — 뒤쪽(36–63)을 쓰다 끊김\n");
    C.cut_program_at = 10;                  /* 뒤쪽을 먼저 씀 (12/1 검수) — 뒤쪽 10 B 만 쓰이고 앞은 아직 안 씀 */
    ring_append_rec(&r2, 1, v3, 34, NULL);
    C.dead = false;
    ring_t r3;
    ring_mount(&r3, &DEV, 0, 4);
    ok("다시 켜면 깨진 칸 건너 다음 순번 4", r3.next_seq == 4);
    ok("깨진 3 은 없는 기록 (앞이 안 쓰임) · 2 는 그대로", ring_read(&r3, 3, &rec) == RING_E_MISSING &&
                                                             ring_read(&r3, 2, &rec) == RING_OK && rec.port == 8);
    ok("마지막 기록은 깨진 칸 앞 2", ring_last(&r3, &rec) == RING_OK && rec.seq == 2);

    /* 12/1 검수: 칸을 쓰는 어느 바이트에서 끊겨도 v3 기록이 옛 칸(28 B)으로 읽히면 안 됨 — 없는 기록이거나 34 B 그대로.
     * 한 번에 64 B 를 쓰던 때는 앞 36 B 만 쓰이고 끊기면 '28 B · 포트 1 · 앞 바이트 3' 기록으로 읽혀 다시 보낼 때 28 B 로 나갔음 */
    printf("링 — v3 칸을 쓰는 어느 자리에서 끊겨도 반쪽 기록으로 안 읽힘\n");
    int half = 0, whole = 0, missing = 0;
    for (int cut = 0; cut <= 64; cut++) {
        chip_new();
        ring_t w;
        ring_mount(&w, &DEV, 0, 4);
        ring_append(&w, old, NULL);
        C.cut_program_at = cut;               /* 이 칸을 쓰는 페이지 쓰기 중 이 바이트 수를 넘는 첫 쓰기에서 끊김 */
        ring_append_rec(&w, 1, v3, 34, NULL);
        C.cut_program_at = -1;
        C.dead = false;
        ring_t w2;
        ring_mount(&w2, &DEV, 0, 4);
        const ring_err_t e = ring_read(&w2, 1, &rec);
        if (e == RING_E_MISSING) {
            missing++;
        } else if (e == RING_OK && rec.len == 34 && rec.port == 1 && memcmp(rec.report, v3, 34) == 0) {
            whole++;
        } else {
            half++;
        }
    }
    ok("끊긴 자리 65곳: 반쪽 기록 0 · 없는 기록 또는 34 B 그대로", half == 0 && missing > 0 && whole > 0);
}

int main(void)
{
    test_w25q();
    test_ring_basic();
    test_ring_wrap();
    test_ring_power_cut();
    test_ring_sent();
    test_ring_verify();
    test_ring_first_slot();
    test_ring_ext();
    free(C.mem);
    printf("\n%d / %d 통과\n", checks - fails, checks);
    return fails ? 1 : 0;
}
