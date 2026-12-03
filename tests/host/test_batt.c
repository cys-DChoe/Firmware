/* 셀 전압 계산 맥 시험 */
#include <stdio.h>
#include <string.h>
#include "app.h"            /* APP_BATT_GONE_* — 펌웨어가 쓰는 문턱 그대로 시험 */
#include "batt.h"

static int fails = 0, checks = 0;
static void ok(const char *what, int v)
{
    checks++;
    if (!v) fails++;
    printf("  %s %s\n", v ? "ok  " : "FAIL", what);
}

/* ---------- 배터리 없음 의심 (12/2) ---------- */
static const batt_gone_cfg_t GC = {APP_BATT_GONE_JUMP_MV, APP_BATT_GONE_QUIET_MV, APP_BATT_GONE_WINDOW, APP_BATT_GONE_JUMPS,
                                   APP_BATT_GONE_CLEAR_N, APP_BATT_GONE_HIGH_MV, APP_BATT_GONE_CLEAR_LONG};

/* 1분 측정 n 개를 차례로 넣음 (load = 그 분에 LTE 가 켜져 있나, NULL 이면 늘 꺼짐).
 * 처음 의심이 선 자리(0부터, 없으면 −1)를 돌려주고 끝 상태를 *end 에 */
static int feed(batt_gone_t *g, const uint16_t *mv, const bool *load, int n, bool *end)
{
    int first = -1;
    bool st = g->gone;
    for (int i = 0; i < n; i++) {
        st = batt_gone_step(g, &GC, mv[i], load != NULL && load[i]);
        if (st && first < 0) {
            first = i;
        }
    }
    if (end != NULL) {
        *end = st;
    }
    return first;
}

static void test_gone(void)
{
    batt_gone_t g;
    bool end;

    printf("\n배터리 없음 의심: 건강한 배터리 → 의심 안 함\n");
    {
        /* 12/1 기록 모양: 한 시간에 10 mV 쯤 내려가고 ±10 mV 흔들림 */
        uint16_t mv[180];
        for (int i = 0; i < 180; i++) {
            mv[i] = (uint16_t)(3550 - i / 6 + ((i % 3) == 0 ? 10 : 0));
        }
        memset(&g, 0, sizeof(g));
        ok("3시간 잔잔 (±10 mV)", feed(&g, mv, NULL, 180, &end) < 0 && !end);
    }
    {
        /* LoRa 송신에 걸려 잰 분: 수십–300 mV 꺼졌다 돌아옴 (매 3분) */
        uint16_t mv[60];
        for (int i = 0; i < 60; i++) {
            mv[i] = (uint16_t)(3700 - ((i % 3) == 1 ? 300 : 0));
        }
        memset(&g, 0, sizeof(g));
        ok("송신 때마다 300 mV 꺼짐 (1시간) — 뜀 문턱 아래", feed(&g, mv, NULL, 60, &end) < 0 && !end);
    }
    {
        /* LTE 한 시간 묶음: 셀이 낮을 때(쉴 때 3.75 V) LTE 가 켜지면 3.30 V 근처까지 꺼지고 그 안에서 흔들림, 끄면 돌아옴.
         * 켜짐 · 꺼짐이 바뀐 사이의 차(450–700 mV)는 안 견줌 */
        const uint16_t mv[] = {3750, 3750, 3740, 3300, 3350, 3280, 3420, 3310, 3740, 3750, 3750, 3050, 3100, 3750, 3750};
        const bool on[] = {false, false, false, true, true, true, true, true, false, false, false, true, true, false, false};
        memset(&g, 0, sizeof(g));
        ok("LTE 묶음 동안 3.3 V 까지 꺼짐 · 짧은 묶음(700 mV 꺼짐)이 바로 이어져도", feed(&g, mv, on, 15, &end) < 0 && !end);
    }
    {
        /* LTE 를 켜 둔 빌드(LTE_MINUTE): 늘 켜짐 — 보낼 때마다 200–300 mV 흔들림 */
        uint16_t mv[60];
        bool on[60];
        for (int i = 0; i < 60; i++) {
            mv[i] = (uint16_t)(3600 - ((i % 2) ? 280 : 0));
            on[i] = true;
        }
        memset(&g, 0, sizeof(g));
        ok("LTE 켜 둔 채 매분 280 mV 흔들림", feed(&g, mv, on, 60, &end) < 0 && !end);
    }
    {
        /* 12/2 13:53–14:22 기록: 전원 장치로 2분마다 100 mV 씩 내리다 한 번에 +990, 8분 뒤 한 번에 −1080 */
        const uint16_t mv[] = {3660, 3660, 3470, 3470, 3380, 3380, 3280, 3280, 3170, 3170, 3070, 3070, 2980, 2980, 2880, 2880,
                               2790, 2790, 2700, 2700, 2600, 2600, 3590, 3590, 3590, 3590, 3590, 3590, 3590, 3590, 2510, 2510,
                               2510, 2510, 2510, 2510};
        memset(&g, 0, sizeof(g));
        ok("한 번 크게 뛰고 잔잔 (충전기 꽂음 · 전원 장치 전압 바꿈, 실제 기록) — 뜀 1번으로는 의심 안 함",
           feed(&g, mv, NULL, (int)(sizeof(mv) / sizeof(mv[0])), &end) < 0 && !end);
    }
    {
        const uint16_t mv[] = {3700, 0, 0, 3700, 0, 3690};
        memset(&g, 0, sizeof(g));
        ok("못 잰 분(0)은 건너뜀", feed(&g, mv, NULL, 6, &end) < 0 && !end && g.prev_mv == 3690u);
    }

    printf("배터리 없음 의심: 배터리 없이 J_PV 만 (12/2 실제 기록)\n");
    {
        const uint16_t mv[] = {4170, 4130, 4140, 3270, 4170, 3080, 2500, 2500, 3980, 3380, 4170};   /* 14:45–14:56 #2820–2830 */
        memset(&g, 0, sizeof(g));
        const int at = feed(&g, mv, NULL, 11, &end);
        printf("       (%d 번째 측정에서 의심 = 켠 뒤 %d 분 · 처음 낮게 읽힌 뒤 %d 분)\n", at + 1, at, at - 3);
        ok("오후 기록: 5번째 측정(4170 ← 3270 ← 4140)에서 의심 · 끝까지 유지", at == 4 && end);
    }
    {
        const uint16_t mv[] = {2680, 4170, 2500, 4160};                                             /* 10:18–10:21 #2675–2678 */
        memset(&g, 0, sizeof(g));
        ok("오전 기록: 3번째 측정에서 의심", feed(&g, mv, NULL, 4, &end) == 2 && end);
    }
    {
        /* LTE 가 켜졌다 꺼졌다 해도(전원이 모자라 다시 켜기를 되풀이) 같은 상태끼리의 뜀 2번이면 의심 */
        const uint16_t mv[] = {4170, 3100, 4160, 4170, 3000, 4150, 2500};
        const bool on[] = {false, true, true, false, false, false, false};
        memset(&g, 0, sizeof(g));
        /* 견주는 짝: 2·3번째(켜짐끼리 +1060) · 4·5번째(꺼짐끼리 −1170) → 5번째 측정에서 뜀 2번 */
        ok("LTE 가 오락가락해도 의심 (5번째 측정)", feed(&g, mv, on, 7, &end) == 4 && end);
    }

    printf("배터리 없음 의심: 풀림\n");
    {
        const uint16_t gone[] = {4170, 3270, 4170};
        memset(&g, 0, sizeof(g));
        ok("(의심이 섬)", feed(&g, gone, NULL, 3, &end) == 2 && end);
        /* 배터리를 꽂음: 4170 → 3490 한 번 뛰고 잔잔 (12/2 10:23 기록 3490 근처) */
        uint16_t back[12];
        for (int i = 0; i < 12; i++) {
            back[i] = (uint16_t)(3490 - (i % 2) * 10);
        }
        int cleared = -1;
        for (int i = 0; i < 12; i++) {
            if (!batt_gone_step(&g, &GC, back[i], false) && cleared < 0) {
                cleared = i;
            }
        }
        printf("       (배터리 꽂은 뒤 %d 번째 측정에서 풀림)\n", cleared + 1);
        ok("배터리가 돌아오면 잔잔한 분 10번 뒤 저절로 풀림 (꽂은 분은 뜀이라 안 셈)", cleared == (int)APP_BATT_GONE_CLEAR_N && !g.gone);
        const uint16_t calm[] = {3480, 3480, 3490, 3480, 3480, 3490};
        ok("풀린 뒤 잔잔하면 그대로", feed(&g, calm, NULL, 6, &end) < 0 && !end);
        const uint16_t again[] = {4170, 2500, 4170};
        ok("다시 빼면 다시 의심 (풀린 뒤 새로 셈 — 뜀 2번)", feed(&g, again, NULL, 3, &end) == 1 && end);
    }
    {
        /* 없을 때 높은 쪽만 몇 분 이어 읽혀도(4.13–4.17) 10분이 안 되면 안 풀림 · 150 mV 흔들림은 잔잔함으로 안 셈 */
        const uint16_t gone[] = {4170, 3270, 4170};
        const uint16_t high[] = {4130, 4140, 4170, 4160, 4170, 4150, 4170, 4140, 4170};          /* 잔잔 9번 */
        const uint16_t mid[] = {4010, 4170, 4160, 4170, 4160, 4170, 4160, 4170, 4160, 4170, 4160}; /* 160 mV 내려갔다 올라옴 → 잔잔 9번 */
        memset(&g, 0, sizeof(g));
        (void)feed(&g, gone, NULL, 3, &end);
        (void)feed(&g, high, NULL, 9, &end);
        const bool still9 = end && g.quiet_n == 9u;
        (void)feed(&g, mid, NULL, 11, &end);
        ok("잔잔 9번으로는 안 풀림 · 중간에 160 mV 흔들리면 처음부터 다시 셈", still9 && end && g.quiet_n == 9u);
        const uint16_t one[] = {4170};
        ok("높은 값만이면 잔잔 10번째에도 안 풀림 (배터리 없이 충전 칩만, 12/3 검수 12번)", feed(&g, one, NULL, 1, &end) == 0 && end);
        uint16_t hold[60];
        for (int i = 0; i < 60; i++) {
            hold[i] = (uint16_t)(4160 + (i % 2) * 10);
        }
        int cl = -1;
        for (int i = 0; i < 60 && cl < 0; i++) {
            if (!batt_gone_step(&g, &GC, hold[i], false)) {
                cl = i;
            }
        }
        ok("높은 값만 1시간 이어지면 풀림 (잔잔 60번)", cl >= 0 && g.quiet_n >= APP_BATT_GONE_CLEAR_LONG && !g.gone);
    }
    printf("배터리 없음 의심: 약한 셀이 LTE 켜진 동안 한 분만 처짐 (12/3 검수 11번)\n");
    {
        const uint16_t mv[] = {3800, 3800, 3780, 3250, 3780, 3800, 3790, 3240, 3790, 3800};
        const bool on[] = {false, false, true, true, true, false, true, true, true, false};
        memset(&g, 0, sizeof(g));
        ok("켜짐끼리 530 mV 처졌다 돌아와도(높은 쪽 4.05 V 아래) 의심 안 함", feed(&g, mv, on, 10, &end) < 0 && !end);
    }
    {
        /* 배터리 없이 높은 값 사이 흔들림은 그대로 잡음 */
        const uint16_t mv[] = {4150, 2500, 4150, 4150, 4150};
        memset(&g, 0, sizeof(g));
        ok("4150 ↔ 2500 은 그대로 의심 (3번째)", feed(&g, mv, NULL, 5, &end) == 2 && end);
        uint16_t high[30];
        for (int i = 0; i < 30; i++) {
            high[i] = 4150;
        }
        ok("그 뒤 4150 만 30분 이어져도 안 풀림 (전엔 10분에 풀림 → 섬 · 돌아옴 되풀이)", feed(&g, high, NULL, 30, &end) == 0 && end);
        const uint16_t again[] = {2500, 4150};
        ok("다시 꺼져도 이미 의심 중 (새 '돌아옴' 없음)", feed(&g, again, NULL, 2, &end) == 0 && end && g.gone);
    }
    ok("문턱: 뜀 500 mV · 창 5분 · 뜀 2번 · 잔잔 100 mV · 풀림 10번 (app.h)", APP_BATT_GONE_JUMP_MV == 500u && APP_BATT_GONE_WINDOW == 5u &&
                                                                              APP_BATT_GONE_JUMPS == 2u && APP_BATT_GONE_QUIET_MV == 100u &&
                                                                              APP_BATT_GONE_CLEAR_N == 10u);
}

int main(void)
{
    printf("VDDA 구하기 (VREFINT)\n");
    /* VREFINT 1.212 V 를 3.3 V 에서 잰 공장값 ≈ 1504 */
    const uint16_t cal = 1504;
    ok("3.3 V 그대로면 3300 mV", batt_vdda_mv(1504, cal) == 3300u);
    ok("3V3 가 3.25 V 로 낮으면 원값 1527 → 3250 mV", batt_vdda_mv(1527, cal) == 3250u);
    ok("원값 0 → 0 (나눗셈 막음)", batt_vdda_mv(0, cal) == 0u);

    printf("셀 전압 (÷2 나눔)\n");
    ok("3.7 V 셀 · VDDA 3250 → 원값 2331 → 3700 mV", batt_cell_mv(2331, 3250, 0) == 3700u);
    printf("       (%u mV)\n", batt_cell_mv(2331, 3250, 0));
    ok("VDDA 를 3300 으로 잘못 가정했다면 3757 mV (+57) — VREFINT 로 이 오차를 없앰", batt_cell_mv(2331, 3300, 0) == 3757u);
    ok("1점 보정 −20 mV", batt_cell_mv(2331, 3250, -20) == 3680u);
    ok("한 눈금 ≈ 1.6 mV", batt_cell_mv(2332, 3250, 0) - batt_cell_mv(2331, 3250, 0) <= 2u);
    ok("원값 최대 → 6500 mV (VDDA × 2)", batt_cell_mv(4095, 3250, 0) == 6500u);
    ok("음수로 가면 0", batt_cell_mv(10, 3250, -500) == 0u);
    ok("문턱 3.5 V 근처: 원값 2205 → 3500 mV", batt_cell_mv(2205, 3250, 0) >= 3499u && batt_cell_mv(2205, 3250, 0) <= 3501u);

    test_gone();

    printf("\n%d / %d 통과\n", checks - fails, checks);
    return fails ? 1 : 0;
}
