/* 1분 보고 묶기 맥 시험 — 묶고 풀어서 같은지, 자르기, 배터리 비트
 * 시험 벡터를 파일로 써서 파이썬 풀기(tools/report_decode.py)와도 대조함.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "report.h"

static int fails = 0, checks = 0;

static void ok(const char *what, bool v)
{
    checks++;
    if (!v) {
        fails++;
    }
    printf("  %s %s\n", v ? "ok  " : "FAIL", what);
}

static bool close(double a, double b, double tol) { return fabs(a - b) <= tol + 1e-12; }

static void write_vector(FILE *f, const report_t *r)
{
    uint8_t b[REPORT_LEN];
    report_encode(r, b);
    report_t d;
    report_decode(b, REPORT_LEN, &d);   /* 잘림 비트가 붙었을 수 있으니 실제 flags 는 풀어 낸 값 */
    /* 둘째 줄: 같은 값의 옛 v2(28 B, 링에 남은 기록을 다시 보낸 것) — 함체 온도 · 실제 부피는 없음 (12/1 검수) */
    for (int v2 = 0; v2 < 2; v2++) {
        const unsigned n = v2 ? REPORT_V2_LEN : REPORT_LEN;
        if (v2) {
            b[0] = 2u;
            report_set_resent(b, n);
        }
        for (unsigned i = 0; i < n; i++) {
            fprintf(f, "%02x", b[i]);
        }
        fprintf(f, "|%u|%u|%.6f|%.6f|%.3f|%.4f|%.3f|%.3f|%u|%u|%.4f|%.4f|%.4f|%.6f\n", r->seq, r->unix_s, r->total_nm3,
                r->flow_nm3h, r->pg_pa, r->dp_pa, r->t_c, r->patm_pa, r->batt_mv,
                (unsigned)(v2 ? (d.flags | REPORT_F_RESENT) : d.flags), r->sdp_dp_pa, r->t_probe_c, v2 ? NAN : r->t_box_c,
                v2 ? NAN : r->total_m3);
    }
}

int main(int argc, char **argv)
{
    printf("크기\n");
    ok("34바이트 (v3, 12/1 — LoRa 가장 느린 속도 한도 51 안) · v2 28 · v1 24",
       REPORT_LEN == 34 && REPORT_LEN <= 51 && REPORT_V2_LEN == 28 && REPORT_V1_LEN == 24);

    printf("평소 값: 묶고 풀면 눈금 안에서 같음\n");
    report_t r = {
        .seq = 258, .unix_s = 1794816000u, .total_nm3 = 123.4567, .flow_nm3h = 0.372,
        .pg_pa = 300.0, .dp_pa = 32.4, .t_c = 22.0, .patm_pa = 82501.3, .batt_mv = 3912,
        .flags = REPORT_F_FLOWING, .sdp_dp_pa = 31.87, .t_probe_c = 21.4375, .t_box_c = 27.125, .total_m3 = 140.9876,
    };
    uint8_t b[REPORT_LEN];
    ok("길이 34 를 돌려줌", report_encode(&r, b) == REPORT_LEN);
    ok("첫 바이트 = 형식 버전 3", b[0] == 3);
    ok("순번 258 = 01 02 (큰 쪽 먼저)", b[1] == 0x01 && b[2] == 0x02);
    report_t d;
    ok("풀기 성공", report_decode(b, REPORT_LEN, &d));
    ok("순번 · 시각 그대로", d.seq == 258 && d.unix_s == 1794816000u);
    ok("누적 0.0001 Nm³ 눈금", close(d.total_nm3, 123.4567, 0.00005));
    ok("유량 1 L/h 눈금", close(d.flow_nm3h, 0.372, 0.0005));
    ok("정압 1 Pa", close(d.pg_pa, 300.0, 0.5));
    ok("차압 0.05 Pa", close(d.dp_pa, 32.4, 0.025));
    ok("온도 0.1 °C", close(d.t_c, 22.0, 0.05));
    ok("대기압 1 Pa", close(d.patm_pa, 82501.3, 0.5));
    ok("배터리 10 mV", d.batt_mv == 3910 || d.batt_mv == 3920);
    ok("상태 비트 그대로 (잘림 없음)", d.flags == REPORT_F_FLOWING);
    ok("SDP810 0.02 Pa 눈금 (31.87 → 1594 = 06 3A)", close(d.sdp_dp_pa, 31.87, 0.01) && b[24] == 0x06 && b[25] == 0x3A);
    ok("DS18B20 0.01 °C 눈금 (21.4375 → 2144 = 08 60)", close(d.t_probe_c, 21.4375, 0.005) && b[26] == 0x08 && b[27] == 0x60);
    ok("함체 안 온도 0.01 °C 눈금 (27.125 → 2713 = 0A 99, 12/1)", close(d.t_box_c, 27.125, 0.005) && b[28] == 0x0A && b[29] == 0x99);
    ok("실제 부피 누적 0.1 L 눈금 (140.9876 → 1409876 = 00 15 83 54)", close(d.total_m3, 140.9876, 0.00005) &&
       b[30] == 0x00 && b[31] == 0x15 && b[32] == 0x83 && b[33] == 0x54);
    ok("풀면 형식 3", d.version == 3u);

    printf("SDP810 · DS18B20 이 없으면 0x8000, 잘림 아님\n");
    {
        report_t n = r;
        n.sdp_dp_pa = NAN;
        n.t_probe_c = NAN;
        n.t_box_c = NAN;
        report_encode(&n, b);
        report_decode(b, REPORT_LEN, &d);
        ok("24 · 26 · 28 번 = 80 00", b[24] == 0x80 && b[25] == 0x00 && b[26] == 0x80 && b[27] == 0x00 && b[28] == 0x80 && b[29] == 0x00);
        ok("풀면 NAN 셋", isnan(d.sdp_dp_pa) && isnan(d.t_probe_c) && isnan(d.t_box_c));
        ok("CLIPPED 안 켜짐", (d.flags & REPORT_F_CLIPPED) == 0);
        n.sdp_dp_pa = -700.0;               /* SDP810-500Pa 범위(±500)를 넘는 값 */
        report_encode(&n, b);
        report_decode(b, REPORT_LEN, &d);
        ok("SDP810 −700 Pa → −655.34 Pa 로 잘리고(0x8000 은 안 씀) CLIPPED", close(d.sdp_dp_pa, -655.34, 1e-9) &&
                                                                         (d.flags & REPORT_F_CLIPPED) != 0);
    }

    printf("옛 v2(28 B · 링에 남은 기록) 도 풂 — v3 두 칸은 없음 (12/1)\n");
    {
        report_encode(&r, b);
        uint8_t v2[REPORT_V2_LEN];
        memcpy(v2, b, REPORT_V2_LEN);
        v2[0] = 2;
        ok("v2 28 B 풀기 성공 · 값 같음 · 함체 온도 · 실제 부피 NAN", report_decode(v2, REPORT_V2_LEN, &d) && d.version == 2u &&
           d.seq == 258 && close(d.t_probe_c, 21.4375, 0.005) && isnan(d.t_box_c) && isnan(d.total_m3));
        b[0] = 2;
        const bool v2_34 = report_decode(b, REPORT_LEN, &d);
        b[0] = 3;
        ok("버전 2 + 34 B 거부 · 버전 3 + 28 B 거부", !v2_34 && !report_decode(b, REPORT_V2_LEN, &d));
        uint16_t sq = 0;
        ok("다시 보냄 비트만 켬: v2 는 v2 그대로 · 다른 바이트 안 바뀜", report_set_resent(v2, REPORT_V2_LEN) &&
           report_decode(v2, REPORT_V2_LEN, &d) && d.version == 2u && (d.flags & REPORT_F_RESENT) &&
           (d.flags & ~REPORT_F_RESENT) == REPORT_F_FLOWING && memcmp(v2 + 1, b + 1, 21) == 0 &&
           report_peek_seq(v2, REPORT_V2_LEN, &sq) && sq == 258u);
        ok("모르는 모양엔 비트를 안 켬", !report_set_resent(v2, 27u) && !report_peek_seq(v2, 27u, &sq));
    }

    printf("옛 v1(24 B) 도 풂 — 두 칸은 없음\n");
    {
        report_encode(&r, b);
        uint8_t v1[REPORT_V1_LEN];
        memcpy(v1, b, REPORT_V1_LEN);
        v1[0] = 1;
        ok("v1 24 B 풀기 성공 · 값 같음 · 두 칸 NAN", report_decode(v1, REPORT_V1_LEN, &d) && d.seq == 258 &&
                                                        close(d.pg_pa, 300.0, 0.5) && isnan(d.sdp_dp_pa) && isnan(d.t_probe_c));
        b[0] = 1;
        ok("버전 1 + 28 B 거부", !report_decode(b, REPORT_V2_LEN, &d));
    }

    printf("누설 크기의 작은 차압도 남음\n");
    r.dp_pa = 0.4;
    report_encode(&r, b);
    report_decode(b, REPORT_LEN, &d);
    ok("0.4 Pa → 0.40 Pa", close(d.dp_pa, 0.4, 1e-9));

    printf("음수 값\n");
    r.pg_pa = -50.0;
    r.dp_pa = -1.35;
    r.t_c = -5.3;
    report_encode(&r, b);
    report_decode(b, REPORT_LEN, &d);
    ok("정압 −50 Pa", close(d.pg_pa, -50.0, 0.5));
    ok("차압 −1.35 Pa", close(d.dp_pa, -1.35, 0.025));
    ok("온도 −5.3 °C", close(d.t_c, -5.3, 0.05));

    printf("범위를 넘으면 끝값으로 자르고 CLIPPED 표시\n");
    report_t big = r;
    big.dp_pa = 2000.0;             /* HSC 만점 1,000 Pa 를 크게 넘는 이상값 */
    report_encode(&big, b);
    report_decode(b, REPORT_LEN, &d);
    ok("차압 1,638.35 Pa 에서 잘림", close(d.dp_pa, 1638.35, 1e-9));
    ok("CLIPPED 켜짐", (d.flags & REPORT_F_CLIPPED) != 0);
    big = r;
    big.patm_pa = NAN;              /* 기압 센서 실패 */
    report_encode(&big, b);
    report_decode(b, REPORT_LEN, &d);
    ok("NaN 은 잘림 표시", (d.flags & REPORT_F_CLIPPED) != 0);
    big = r;
    big.batt_mv = 2000;
    report_encode(&big, b);
    report_decode(b, REPORT_LEN, &d);
    ok("배터리 2.0 V 는 2.50 V 로 잘림", d.batt_mv == 2500 && (d.flags & REPORT_F_CLIPPED));

    printf("잘못된 입력은 거부\n");
    ok("길이 23 거부", !report_decode(b, 23, &d));
    uint8_t v4[REPORT_LEN];
    report_encode(&r, v4);
    v4[0] = 4;
    ok("모르는 버전 거부", !report_decode(v4, REPORT_LEN, &d));
    big = r;
    big.total_m3 = -1.0;
    report_encode(&big, b);
    report_decode(b, REPORT_LEN, &d);
    ok("실제 부피 음수 → 0 으로 잘림 · CLIPPED", d.total_m3 == 0.0 && (d.flags & REPORT_F_CLIPPED));

    printf("배터리 비트 (3.5 V 경고 · 3.35 V 품질, 오르내림 폭 ±50 mV)\n");
    uint16_t f = 0;
    f = report_battery_flags(3460, f);
    ok("3.46 V: 아직 경고 아님 (내려갈 땐 3.45 V 부터)", f == 0);
    f = report_battery_flags(3440, f);
    ok("3.44 V: 경고", f == REPORT_F_BATT_WARN);
    f = report_battery_flags(3540, f);
    ok("3.54 V: 경고 유지 (다시 풀리려면 3.55 V)", f == REPORT_F_BATT_WARN);
    f = report_battery_flags(3560, f);
    ok("3.56 V: 경고 풀림", f == 0);
    f = report_battery_flags(3290, f);
    ok("3.29 V: 경고 + 품질", f == (REPORT_F_BATT_WARN | REPORT_F_BATT_QUALITY));

    printf("횟수 보고 (포트 3)\n");
    {
        const report_counts_t c = {0x0102, 0x03040506u, 7u, 0x00010000u, 2u};
        uint8_t cb[REPORT_COUNTS_LEN];
        ok("19 바이트", report_counts_encode(&c, cb) == 19u && REPORT_COUNTS_LEN == 19u);
        const uint8_t want[19] = {1, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0, 0, 0, 7, 0, 1, 0, 0, 0, 0, 0, 2};
        ok("바이트 배치 (큰 쪽 먼저)", memcmp(cb, want, 19) == 0);
        report_counts_t d;
        ok("풀면 같은 값", report_counts_decode(cb, 19, &d) && d.seq == c.seq && d.cooking == c.cooking &&
                               d.depletions == 7u && d.vent_minutes == 0x00010000u && d.leaks == 2u);
        cb[0] = 2;
        ok("버전 다르면 안 풂", !report_counts_decode(cb, 19, &d));
        ok("길이 다르면 안 풂", !report_counts_decode(want, 18, &d));
    }

    printf("이벤트 기록 (포트 9, 12/1)\n");
    {
        const report_event_t e = {REPORT_EV_COOK, 0x0A0B, 1794819600u, 754u, 0.1234, 0.13579, {0, 0, 0}, 0};
        uint8_t eb[REPORT_EVENT_LEN];
        ok("20 바이트 · 포트 9", report_event_encode(&e, eb) == 20u && REPORT_EVENT_LEN == 20u && REPORT_EVENT_PORT == 9u);
        /* 1794819600 = 6A FA C6 10 · 754 = 02 F2 · 1234 = 04 D2 · 1358 = 05 4E (0.13579 → 1357.9 반올림) */
        const uint8_t want[20] = {1, 1, 0x0A, 0x0B, 0x6A, 0xFA, 0xC6, 0x10, 0, 0, 0x02, 0xF2,
                                  0, 0, 0x04, 0xD2, 0, 0, 0x05, 0x4E};
        ok("바이트 배치 (큰 쪽 먼저)", memcmp(eb, want, 20) == 0);
        report_event_t d;
        ok("풀면 같은 값 (0.1 L 안)", report_event_decode(eb, 20, &d) && d.kind == 1u && d.seq == 0x0A0B &&
                                         d.start_s == 1794819600u && d.dur_s == 754u && fabs(d.nm3 - 0.1234) < 1e-9 &&
                                         fabs(d.m3 - 0.1358) < 1e-9);
        report_event_t big = e;
        big.kind = REPORT_EV_LEAK;
        big.nm3 = 500000.0;                         /* 0.1 L 로 50억 → 넘침 */
        big.m3 = NAN;                               /* 모름 */
        report_event_encode(&big, eb);
        ok("넘침 · 모름은 FFFFFFFF → 풀면 NAN", eb[12] == 0xFF && eb[15] == 0xFF && eb[16] == 0xFF && eb[19] == 0xFF &&
                                                   report_event_decode(eb, 20, &d) && isnan(d.nm3) && isnan(d.m3) &&
                                                   d.kind == REPORT_EV_LEAK);
        big.nm3 = -0.5;
        big.m3 = 0.0;
        report_event_encode(&big, eb);
        ok("음수는 0", report_event_decode(eb, 20, &d) && d.nm3 == 0.0 && d.m3 == 0.0);
        ok("길이 · 형식 · 종류가 틀리면 안 풂", !report_event_decode(eb, 19, &d) && !report_event_decode(want, 21, &d));
        uint8_t bad[20];
        memcpy(bad, want, 20);
        bad[0] = 2;
        const bool v_bad = !report_event_decode(bad, 20, &d);
        bad[0] = 1;
        bad[1] = 0;
        const bool k0 = !report_event_decode(bad, 20, &d);
        bad[1] = REPORT_EV_MAX + 1u;
        ok("형식 2 · 종류 0 · 8 거부", v_bad && k0 && !report_event_decode(bad, 20, &d));
        /* 배터리 없음 의심 (12/2): 종류 5 = 의심 중 · 6 = 돌아옴, 부피 칸은 뜻 없음(FFFFFFFF) */
        const report_event_t g = {REPORT_EV_BATT_GONE, 0x0102, 1794819600u, 600u, NAN, NAN, {0, 0, 0}, 0};
        const uint8_t gw[20] = {1, 5, 0x01, 0x02, 0x6A, 0xFA, 0xC6, 0x10, 0, 0, 0x02, 0x58,
                                0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        report_event_encode(&g, eb);
        ok("배터리 없음 의심(종류 5): 바이트 배치 · 풀면 같은 값 · 부피 NAN", memcmp(eb, gw, 20) == 0 && report_event_decode(eb, 20, &d) &&
                                                                              d.kind == REPORT_EV_BATT_GONE && d.seq == 0x0102 &&
                                                                              d.start_s == 1794819600u && d.dur_s == 600u &&
                                                                              isnan(d.nm3) && isnan(d.m3));
        eb[1] = REPORT_EV_BATT_BACK;
        ok("배터리 돌아옴(종류 6)도 풂 · 종류 번호는 5 · 6 (서버와 약속)", report_event_decode(eb, 20, &d) && d.kind == 6u &&
                                                                          REPORT_EV_BATT_GONE == 5u && REPORT_EV_MAX == 7u);
        /* 셀 문턱 (12/3): 종류 7 — 8–19 바이트 = 멈춤 · 다시 · LTE mV · 넣은 칸 비트 · FF × 5 */
        const report_event_t t = {REPORT_EV_BATT_THR, 0x012E, 1794819600u, 0u, NAN, NAN, {3000u, 3200u, 3300u}, 3u};
        const uint8_t tw[20] = {1, 7, 0x01, 0x2E, 0x6A, 0xFA, 0xC6, 0x10, 0x0B, 0xB8, 0x0C, 0x80,
                                0x0C, 0xE4, 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        report_event_encode(&t, eb);
        ok("셀 문턱(종류 7): 바이트 배치 · 풀면 같은 값", memcmp(eb, tw, 20) == 0 && report_event_decode(eb, 20, &d) && d.kind == 7u &&
                                                          d.thr_mv[0] == 3000u && d.thr_mv[1] == 3200u && d.thr_mv[2] == 3300u &&
                                                          d.thr_set == 3u && d.dur_s == 0u && isnan(d.nm3));
        uint16_t sq;
        ok("1분 보고로 보지 않음 (순번 엿보기 · 다시 보냄 비트 안 됨)", !report_peek_seq(want, 20, &sq) &&
                                                                      !report_set_resent(bad, 20));
    }

    /* 파이썬 대조용 벡터 */
    if (argc > 1) {
        FILE *vf = fopen(argv[1], "w");
        if (vf != NULL) {
            report_t a = {1, 1794816000u, 0.0, 0.0, 0.0, 0.0, 0.0, 101325.0, 4200, 0, NAN, NAN, NAN, 0.0, 0};
            write_vector(vf, &a);
            report_t b2 = {258, 1794816060u, 123.4567, 0.372, 300.0, 32.4, 22.0, 82501.3, 3912,
                           REPORT_F_FLOWING | REPORT_F_LEAK_B, 31.87, 21.4375, 27.125, 140.98765, 0};
            write_vector(vf, &b2);
            report_t c = {65535, 4102444800u, 429496.0, 2.5, -120.0, -0.35, -12.4, 50000.0, 3350,
                          REPORT_F_VENTING | REPORT_F_BATT_WARN | REPORT_F_BATT_QUALITY | REPORT_F_RESENT, -0.42, -12.5,
                          -15.0, 429496.0, 0};
            write_vector(vf, &c);
            report_t e = {7, 1794816120u, 0.5100, 0.0544, 1960.0, 999.95, 35.5, 115535.0, 5050,
                          REPORT_F_DEPLETED | REPORT_F_OUT_OF_RANGE | REPORT_F_ZERO_UNSET |
                          REPORT_F_TIME_UNSYNCED | REPORT_F_INCOMPLETE, 499.98, 85.5, 60.01, 0.6123, 0};
            write_vector(vf, &e);
            const report_counts_t cv[2] = {{0, 0, 0, 0, 0}, {65535, 4000000000u, 70000u, 123456u, 3u}};
            for (int k = 0; k < 2; k++) {
                uint8_t cb[REPORT_COUNTS_LEN];
                report_counts_encode(&cv[k], cb);
                fprintf(vf, "C:");
                for (size_t i = 0; i < REPORT_COUNTS_LEN; i++) {
                    fprintf(vf, "%02x", cb[i]);
                }
                fprintf(vf, "|%u|%u|%u|%u|%u\n", cv[k].seq, cv[k].cooking, cv[k].depletions, cv[k].vent_minutes,
                        cv[k].leaks);
            }
            /* 이벤트 기록 — 배터리 없음 의심 · 돌아옴 (12/2): 16진|종류|순번|시작|길이|표준 원값|실제 원값 */
            const report_event_t ev[2] = {{REPORT_EV_BATT_GONE, 300u, 1794819600u, 1200u, NAN, NAN, {0, 0, 0}, 0},
                                          {REPORT_EV_BATT_BACK, 301u, 1794819600u, 4260u, NAN, NAN, {0, 0, 0}, 0}};
            for (int k = 0; k < 2; k++) {
                uint8_t evb[REPORT_EVENT_LEN];
                report_event_encode(&ev[k], evb);
                fprintf(vf, "E:");
                for (size_t i = 0; i < REPORT_EVENT_LEN; i++) {
                    fprintf(vf, "%02x", evb[i]);
                }
                fprintf(vf, "|%u|%u|%lu|%lu|%lu|%lu\n", (unsigned)ev[k].kind, (unsigned)ev[k].seq, (unsigned long)ev[k].start_s,
                        (unsigned long)ev[k].dur_s, (unsigned long)REPORT_EV_NONE32, (unsigned long)REPORT_EV_NONE32);
            }
            fclose(vf);
        }
    }

    printf("\n%d / %d 통과\n", checks - fails, checks);
    return fails ? 1 : 0;
}
