/* SUM 맥 시험 — 열전대 환산 · 기록 묶기 · 변환기 계산 · 저장(가짜 플래시) · 블루투스 규약
 * 벡터 파일(인자 1)에 C 가 묶은 바이트를 써서 파이썬 · JS 풀기 코드와 맞대 봄
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ads1118.h"
#include "fake_w25q.h"
#include "sumlog.h"
#include "summeas.h"
#include "sumproto.h"
#include "sumrec.h"
#include "tc_k.h"

static int fails = 0, checks = 0;
static FILE *vec;

static void ok(const char *what, bool v)
{
    checks++;
    if (!v) {
        fails++;
    }
    printf("  %s %s\n", v ? "ok  " : "FAIL", what);
}

static void hex(FILE *f, const uint8_t *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        fprintf(f, "%02x", b[i]);
    }
}

/* ---------- K형 열전대: NIST ITS-90 표 값 (Monograph 175) ---------- */
static void test_tc(void)
{
    printf("K형 열전대 환산 (NIST 표 17점)\n");
    static const double tab[][2] = {
        {-200, -5.891}, {-100, -3.554}, {0, 0.000}, {25, 1.000}, {50, 2.023}, {100, 4.096}, {200, 8.138},
        {300, 12.209}, {400, 16.397}, {500, 20.644}, {600, 24.905}, {700, 29.129}, {800, 33.275},
        {900, 37.326}, {1000, 41.276}, {1200, 48.838}, {1372, 54.886},
    };
    double worst_mv = 0, worst_c = 0;
    for (size_t i = 0; i < sizeof(tab) / sizeof(tab[0]); i++) {
        const double mv = tc_k_mv_from_c(tab[i][0]);
        worst_mv = fmax(worst_mv, fabs(mv - tab[i][1]));
        double c;
        tc_k_c_from_mv(tab[i][1], &c);
        /* 표 mV 가 0.0005 mV 까지 반올림돼 있어 그만큼(÷ 기울기)을 빼고 봄 */
        const double slope = (tc_k_mv_from_c(tab[i][0] + 0.5) - tc_k_mv_from_c(tab[i][0] - 0.5));
        worst_c = fmax(worst_c, fabs(c - tab[i][0]) - 0.0005 / slope);
    }
    printf("    정방향 최대 차 %.4f mV · 역방향 최대 차(표 반올림 뺌) %.3f °C\n", worst_mv, worst_c);
    ok("온도 → mV 가 표와 0.001 mV 안 (표가 소수 셋째 자리)", worst_mv <= 0.0006);
    ok("mV → 온도 가 표와 0.05 °C 안 (NIST 역다항식 오차 ±0.05)", worst_c <= 0.05);
    double round_worst = 0;
    for (double t = -190; t <= 1370; t += 1.0) {
        double back;
        tc_k_c_from_mv(tc_k_mv_from_c(t), &back);
        round_worst = fmax(round_worst, fabs(back - t));
    }
    printf("    −190–1370 °C 1 °C 간격 왕복 최대 차 %.3f °C\n", round_worst);
    ok("왕복(온도 → mV → 온도) 0.06 °C 안", round_worst <= 0.06);
    double c;
    ok("범위 밖(60 mV) → false", !tc_k_c_from_mv(60.0, &c) && c > 1370.0);
    /* 냉접점 보상: 보드 25 °C, 뜨거운 쪽 300 °C → 잰 전압 = E(300) − E(25) */
    double hot;
    tc_k_hot_c((12.209 - 1.000) * 1000.0, 25.0, &hot);
    ok("냉접점 25 °C + 11.209 mV → 300 °C (±0.1)", fabs(hot - 300.0) < 0.1);
}

/* ---------- 기록 8 B ---------- */
static void test_rec(void)
{
    printf("기록 묶기 · 풀기 (8 B)\n");
    const sumrec_t r = {.time_s = 0x6A1B2C3Du, .tc_dc = 2873, .board_c = 31, .batt_mv = 3010, .tc_open = false, .time_unset = false};
    uint8_t b[8];
    sumrec_pack(&r, b);
    const uint8_t want[8] = {0x3D, 0x2C, 0x1B, 0x6A, 0x39, 0x0B, 0x1F, 0x14};   /* 3010 mV → (1010+25)/50 = 20 = 0x14 */
    ok("정해진 바이트와 같음", memcmp(b, want, 8) == 0);
    sumrec_t u;
    ok("풀면 같은 값", sumrec_unpack(b, &u) && u.time_s == r.time_s && u.tc_dc == 2873 && u.board_c == 31 && u.batt_mv == 3000);
    fprintf(vec, "rec ");
    hex(vec, b, 8);
    fprintf(vec, " %u 2873 31 3000 0 0\n", r.time_s);

    const sumrec_t n = {.time_s = 125, .tc_dc = -405, .board_c = -12, .batt_mv = 1900, .tc_open = true, .time_unset = true};
    sumrec_pack(&n, b);
    ok("음수 온도 · 전지 바닥 · 표시 비트", b[4] == 0x6B && b[5] == 0xFE && b[6] == 0xF4 && b[7] == 0x60);
    fprintf(vec, "rec ");
    hex(vec, b, 8);
    fprintf(vec, " 125 -405 -12 2000 1 1\n");
    const sumrec_t hi = {.time_s = 1, .tc_dc = SUMREC_TC_FAIL, .board_c = 0, .batt_mv = 3700};
    sumrec_pack(&hi, b);
    ok("실패 값 32767 · 전지 꼭대기 3.55 V", b[4] == 0xFF && b[5] == 0x7F && (b[7] & 0x1F) == 31 && sumrec_is_valid(b));
    fprintf(vec, "rec ");
    hex(vec, b, 8);
    fprintf(vec, " 1 32767 0 3550 0 0\n");
    sumrec_fill_invalid(b);
    ok("FFh × 8 은 없는 기록", !sumrec_is_valid(b) && !sumrec_unpack(b, &u));
    ok("온도 잘라 넣기: 4000 °C → 32766 (실패 값과 안 겹침)", sumrec_tc_from_c(4000.0) == 32766 && sumrec_tc_from_c(NAN) == SUMREC_TC_FAIL);
}

/* ---------- 변환기 계산 ---------- */
static int16_t fake_tc, fake_cj;
static uint16_t last_cfg;
static uint32_t fake_waited;

static int fake_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t n)
{
    (void)ctx;
    (void)n;
    const uint16_t cfg = (uint16_t)(tx[0] << 8 | tx[1]);
    if (cfg & 0x8000u) {
        last_cfg = cfg;   /* 변환 시작 */
    }
    const int16_t v = (last_cfg & 0x0010u) ? fake_cj : fake_tc;
    rx[0] = (uint8_t)((uint16_t)v >> 8);
    rx[1] = (uint8_t)v;
    return 0;
}

static void fake_delay(void *ctx, uint32_t ms)
{
    (void)ctx;
    fake_waited += ms;
}

static void test_ads(void)
{
    printf("ADS1118 설정 · 환산\n");
    ok("열전대 설정 = 8B0Bh (AIN0−AIN1 · ±0.256 V · 단발 · 8 SPS)", ads1118_cfg_adc(0, 5, 0) == 0x8B0Bu);
    ok("칩 온도 설정 = 811Bh (8 SPS)", ads1118_cfg_temp(0) == 0x811Bu);
    ok("칩 온도 0x0C80 → 25.0 °C (데이터시트 표 예)", fabs(ads1118_temp_c(0x0C80) - 25.0) < 1e-9);
    ok("칩 온도 0xFF00 → −2.0 °C", fabs(ads1118_temp_c((int16_t)0xFF00) + 2.0) < 1e-9);
    ok("ADC 1 LSB = 7.8125 µV (±0.256 V)", fabs(ads1118_uv(1, 5) - 7.8125) < 1e-9);
    ok("변환 시간: 8 SPS 151 ms · 128 SPS 11 ms", ads1118_conv_ms(0) == 151u && ads1118_conv_ms(4) == 11u);

    const ads1118_bus_t bus = {fake_xfer, fake_delay, NULL};
    fake_cj = 0x0C80;                                    /* 25 °C */
    fake_tc = (int16_t)lround(11209.0 / 7.8125);         /* 11.209 mV → 300 °C */
    summeas_raw_t m = {.batt_mv = 2950};
    m.tc_ok = ads1118_read(&bus, ads1118_cfg_adc(0, 5, 0), &m.tc_raw) == 0;
    m.cj_ok = ads1118_read(&bus, ads1118_cfg_temp(0), &m.cj_raw) == 0;
    ok("가짜 칩 읽기 두 번, 기다림 302 ms", m.tc_ok && m.cj_ok && fake_waited == 302u);
    sumrec_t r;
    summeas_to_rec(&m, 1000, false, &r);
    ok("300 °C 로 계산 (±0.2, 1 LSB = 약 0.2 °C)", abs(r.tc_dc - 3000) <= 2 && r.board_c == 25 && !r.tc_open);
    m.tc_raw = 0x7FFF;
    summeas_to_rec(&m, 1000, false, &r);
    ok("꽉 찬 값 → 열전대 끊김 · 실패 값", r.tc_open && r.tc_dc == SUMREC_TC_FAIL);
    m.tc_raw = 17934;                                    /* SUM v0.1 실측: 안 꽂으면 +140 mV */
    summeas_to_rec(&m, 1000, false, &r);
    ok("K형 범위 밖 전압(+140 mV) → 끊김", r.tc_open && r.tc_dc == SUMREC_TC_FAIL);
    m.cj_ok = false;
    m.tc_raw = 100;
    summeas_to_rec(&m, 1000, false, &r);
    ok("냉접점 못 재면 열전대도 실패 값", r.tc_dc == SUMREC_TC_FAIL);
}

/* ---------- 저장 ---------- */
static void mk(uint32_t i, uint8_t *b)
{
    const sumrec_t r = {.time_s = 1000u + 60u * i, .tc_dc = (int16_t)(i % 3000u), .board_c = 20, .batt_mv = 3000};
    sumrec_pack(&r, b);
}

static bool has(const sumlog_t *l, uint32_t seq)
{
    uint8_t b[8], w[8];
    mk(seq, w);
    return sumlog_read(l, seq, 1, b) == SUMLOG_OK && memcmp(b, w, 8) == 0;
}

static void append_many(sumlog_t *l, uint32_t from, uint32_t n)
{
    uint8_t buf[32 * 8];
    while (n > 0u) {
        const uint32_t k = n < 32u ? n : 32u;
        for (uint32_t i = 0; i < k; i++) {
            mk(from + i, buf + i * 8u);
        }
        sumlog_append(l, buf, k, NULL);
        from += k;
        n -= k;
    }
}

static void test_log(void)
{
    printf("기록 저장 (가짜 플래시, 기록 섹터 4개 = 2,040건)\n");
    chip_new();
    C.jedec = SUMLOG_P25Q64_JEDEC;
    ok("P25Q64 ID 85 60 17 확인", sumlog_check_id(&DEV, SUMLOG_P25Q64_JEDEC) == SUMLOG_OK);
    ok("다른 ID 면 거름", sumlog_check_id(&DEV, 0xEF4017u) == SUMLOG_E_ID);
    sumlog_t l;
    ok("빈 플래시 → 새로 시작 (log_id 1234ABCDh)", sumlog_mount(&l, &DEV, 0, 4, 0x1234ABCDu) == SUMLOG_OK && l.log_id == 0x1234ABCDu && l.next_seq == 0);
    append_many(&l, 0, 100);
    ok("100건 쓰고 읽기", l.next_seq == 100 && has(&l, 0) && has(&l, 57) && has(&l, 99));
    sumlog_t l2;
    sumlog_mount(&l2, &DEV, 0, 4, 0x99999999u);
    ok("다시 켜도 같은 log_id · 다음 번호 100", l2.log_id == 0x1234ABCDu && l2.next_seq == 100 && has(&l2, 99));
    sumrec_t last;
    uint32_t lseq;
    ok("마지막 기록 = 99번 (시각 1000 + 60 × 99)", sumlog_last(&l2, &last, &lseq) == SUMLOG_OK && lseq == 99 && last.time_s == 1000u + 5940u);

    append_many(&l2, 100, 2000);   /* 2,100건 > 2,040 → 첫 섹터가 지워짐 */
    ok("2,100건: 다음 번호 2100 · 가장 오래된 510", l2.next_seq == 2100 && l2.oldest_seq == 510);
    ok("지워진 0–509 는 없음 · 510 · 2099 는 있음", !has(&l2, 0) && !has(&l2, 509) && has(&l2, 510) && has(&l2, 2099));
    uint8_t blk[5 * 8];
    sumlog_read(&l2, 508, 5, blk);
    ok("범위 읽기 508–512: 앞 2건 FFh, 뒤 3건 기록", !sumrec_is_valid(blk) && !sumrec_is_valid(blk + 8) && sumrec_is_valid(blk + 16));
    sumlog_mount(&l, &DEV, 0, 4, 1);
    ok("한 바퀴 돈 뒤 다시 켜도 같음", l.next_seq == 2100 && l.oldest_seq == 510 && has(&l, 1500));

    printf("쓰다 끊김 · 확인 번호\n");
    C.cut_program_at = 5;   /* 다음 쓰기에서 5 바이트만 쓰고 전원 끊김 */
    append_many(&l, 2100, 1);
    C.dead = false;
    sumlog_mount(&l, &DEV, 0, 4, 1);
    ok("쓰다 끊긴 칸은 없는 기록, 다음 번호는 그 뒤 (2101)", l.next_seq == 2101 && !has(&l, 2100));
    append_many(&l, 2101, 3);
    ok("이어 쓴 2101–2103 은 있음", has(&l, 2101) && has(&l, 2103));
    ok("확인 번호 저장", sumlog_set_ack(&l, 2000) == SUMLOG_OK);
    sumlog_mount(&l2, &DEV, 0, 4, 1);
    ok("다시 켜도 확인 번호 2000", l2.ack_next == 2000);
    for (uint32_t i = 0; i < SUMLOG_META_SLOTS + 3u; i++) {
        sumlog_set_ack(&l2, 2001u + (i % 50u));
    }
    sumlog_mount(&l, &DEV, 0, 4, 1);
    ok("메타 섹터 다 찬 뒤 지우고 이어 써도 최신 값", l.ack_next == 2001u + ((SUMLOG_META_SLOTS + 2u) % 50u));
    ok("다음 번호보다 큰 확인은 거름", sumlog_set_ack(&l, l.next_seq + 1u) == SUMLOG_E_ARG);
    ok("포맷하면 새 log_id · 번호 0", sumlog_format(&l, 0x55AA55AAu) == SUMLOG_OK && l.next_seq == 0 && l.log_id == 0x55AA55AAu && !has(&l, 2101));
}

/* ---------- 블루투스 규약 ---------- */
static void test_proto(void)
{
    printf("블루투스 규약\n");
    const sumstatus_t s = {.fw_version = 0x0001, .device_id = {1, 2, 3, 4, 5, 6, 7, 8}, .log_id = 0x1234ABCDu,
                           .device_time = 1796880000u, .oldest_seq = 510, .next_seq = 2104, .ack_next = 2000,
                           .batt_mv = 2987, .time_unset = true, .sending = false};
    uint8_t st[SUMPROTO_STATUS_LEN];
    sumproto_status(&s, st);
    ok("상태 36 B: 버전 1 · 형식 1 · 다음 번호 2104", st[0] == 1 && st[1] == 1 && st[24] == 0x38 && st[25] == 0x08 && st[34] == 1);
    fprintf(vec, "status ");
    hex(vec, st, sizeof(st));
    fprintf(vec, "\n");

    sumcmd_t c;
    const uint8_t t[] = {1, 0x80, 0x5A, 0x1B, 0x6B};
    ok("01 시각 맞춤", sumproto_parse(t, 5, &c) && c.op == SUMCMD_SET_TIME && c.a == 0x6B1B5A80u);
    const uint8_t r[] = {2, 0xFE, 0x01, 0, 0, 0x10, 0, 0, 0};
    ok("02 범위 요청 510번부터 16건", sumproto_parse(r, 9, &c) && c.op == SUMCMD_RANGE && c.a == 510 && c.b == 16);
    const uint8_t r0[] = {2, 0, 0, 0, 0, 0, 0, 0, 0};
    ok("0건 요청은 거름", !sumproto_parse(r0, 9, &c));
    const uint8_t bp[] = {4, 3};
    ok("04 부저 3번 · 길이 틀리면 거름", sumproto_parse(bp, 2, &c) && c.a == 3 && !sumproto_parse(bp, 1, &c));
    const uint8_t x[] = {9};
    ok("모르는 명령은 거름", !sumproto_parse(x, 1, &c));
    ok("묶음 크기: MTU 23 → 2건 · 247 → 30건", sumproto_recs_per_chunk(23) == 2u && sumproto_recs_per_chunk(247) == 30u);
    uint32_t f = 0, n = 5000;
    ok("범위 자르기: 0+5000 → 510+1594", sumproto_clip_range(510, 2104, &f, &n) && f == 510 && n == 1594);
    f = 3000;
    n = 10;
    ok("다 지난 범위는 false", !sumproto_clip_range(510, 2104, &f, &n));
    f = 0xFFFFFFF0u;
    n = 0x100u;
    ok("넘치는 범위도 안전", !sumproto_clip_range(510, 2104, &f, &n));

    /* 묶음 벡터: 저장된 2101–2103 + 없는 2100 */
    sumlog_t l;
    chip_new();
    sumlog_mount(&l, &DEV, 0, 4, 7);
    append_many(&l, 0, 3);
    uint8_t ch[SUMPROTO_CHUNK_HDR + 4 * 8];
    sumproto_chunk_hdr(0, ch);
    sumlog_read(&l, 0, 4, ch + SUMPROTO_CHUNK_HDR);
    ok("묶음: 3건 + 없는 1건(FFh)", sumrec_is_valid(ch + 4) && !sumrec_is_valid(ch + 4 + 24));
    fprintf(vec, "chunk ");
    hex(vec, ch, sizeof(ch));
    fprintf(vec, "\n");
}

int main(int argc, char **argv)
{
    vec = fopen(argc > 1 ? argv[1] : "/dev/null", "w");
    test_tc();
    test_rec();
    test_ads();
    test_log();
    test_proto();
    fclose(vec);
    printf("\n%d / %d 통과\n", checks - fails, checks);
    return fails ? 1 : 0;
}
