/* HSC 만 읽히는 판(PCB3_2)의 이틀 남짓한 흐름을 계산 모듈에 넣고 분 기록 · 이벤트 · 누적을 줄로 찍음 (12/17 검수).
 * run.sh 가 12/17 앞 meter.c(git 에서 꺼냄)와 지금 meter.c 로 각각 묶어 돌리고 출력이 글자까지 같은지 봄
 * — SDP810 이 없는 판은 누적뿐 아니라 조리 횟수 · '흐름 있음' 분 · 고갈까지 옛 판과 같아야 함.
 * 옛 meter.h 에 없는 칸은 -DNEWM 일 때만 건드림 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "meter.h"

static unsigned long long st = 88172645463325252ULL;
static double rnd(void)
{
    st ^= st << 13;
    st ^= st >> 7;
    st ^= st << 17;
    return (double)(st >> 11) / 9007199254740992.0;
}

static void pop_all(meter_t *m, long t)
{
    meter_ev_t e;
    while (meter_event_pop(m, &e)) {
        printf("E %ld k%u %.1f %.1f %.9f %.9f\n", t, (unsigned)e.kind, e.start_clk, e.dur_s, e.m3, e.nm3);
    }
}

int main(void)
{
    meter_cfg_t c;
    meter_default_cfg(&c);
#ifdef NEWM
    c.vent_learn = false;       /* 방출 규칙(평탄 · 배우기)은 12/17 에 일부러 바꾼 것 — 이 흐름에선 정압이 기준에 못 미쳐 양쪽 다 방출 없음 */
#endif
    meter_t *m = malloc(sizeof(*m));
    if (m == NULL) {
        return 2;
    }
    meter_init(m, &c);
    meter_set_zero(m, 2.0);
    double dp = 0.0;
    int phase = 0;
    long left = 0;
    const long day2 = 86400L * 2L;
    for (long t = 1; t <= day2 + 8L * 3600L; t++) {
        double target, pg0 = 1500.0;
        if (t <= day2) {
            if (left-- <= 0) {
                phase = (int)(rnd() * 6.0);
                left = 30 + (long)(rnd() * 900.0);
            }
            /* 이틀: 쉼 · 컷오프 둘레(0.5 · 1.2 Pa) · 조리(20 · 60 Pa) · 끝 문턱 아래(0.2 Pa) 를 오감 */
            target = phase == 0 ? 0.0 : phase == 1 ? 0.5 : phase == 2 ? 1.2 : phase == 3 ? 20.0 : phase == 4 ? 60.0 : 0.2;
        } else {
            /* 그 뒤 8시간: 쉼 1 h → 약한 차압 0.5 Pa 3 h(누설 B) → 쉼 1 h → 조리 20분 뒤 정압이 꺼지며 유량이 줄어듦(고갈) → 쉼 */
            const long u = t - day2;
            target = u <= 3600 ? 0.0 : u <= 4 * 3600 ? 0.5 : u <= 5 * 3600 ? 0.0 : u <= 5 * 3600 + 1200 ? 20.0 : u <= 5 * 3600 + 1500 ? 3.0 : 0.0;
            if (u > 5 * 3600 + 1200 && u <= 5 * 3600 + 1500) {
                pg0 = 300.0;
            }
        }
        dp += (target - dp) * 0.3;
        meter_sample_t s;
        memset(&s, 0, sizeof(s));
        s.dp_raw_pa = 2.0 + dp + (rnd() - 0.5) * 0.5;
        s.pg_pa = pg0 - dp * 5.0 + (rnd() - 0.5) * 4.0;
        s.t_gas_c = 25.0;
        s.patm_pa = 82000.0;
        meter_step(m, &s, (t % 97 == 0) ? 3.0 : 1.0);
        pop_all(m, t);
        if (t % 60 == 0) {
            meter_minute_t r;
            meter_minute(m, &r);
            printf("M %u %.3f %.6f %.9f %.9f fl%d v%d oor%d d%d lk%d %.9f tot %.12f %.12f\n", (unsigned)r.minute, r.secs, r.dp_mean_pa, r.flow_m3h,
                   r.flow_nm3h, r.flowing, r.venting, r.out_of_range, r.depleted, m->leak_active, m->leak_flow_m3h, m->total_m3, m->total_nm3);
            pop_all(m, t);
        }
    }
    printf("TOTAL %.12f %.12f ev %u depl %u vent %u leaks %u\n", m->total_m3, m->total_nm3, (unsigned)m->events.count, (unsigned)m->depletions,
           (unsigned)m->vent_minutes, (unsigned)m->leaks);
    free(m);
    return 0;
}
