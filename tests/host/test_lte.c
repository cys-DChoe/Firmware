/* LTE 켜기 · 망 확인 · 끄기 맥 시험 (가짜 EG915U) */
#include <stdio.h>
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

int main(void)
{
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
    ok("LoRa 로 올릴 11 바이트(형식 2): 02 00 01 01 12 secs 00 00 00 00", lte_result_encode(&L.res, b) == 11u && b[0] == 2 && b[1] == 0 &&
                                                       b[2] == 1 && b[3] == 1 && b[4] == 18 && ((b[5] << 8) | b[6]) == L.res.secs &&
                                                       b[7] == 0 && b[8] == 0 && b[9] == 0 && b[10] == 0);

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

    printf("LTE 는 없고 2G 만 되는 곳 (+CREG)\n");
    fresh();
    F.reg_after = 100000;
    F.creg_stat = 1;
    lte_start(&L, now);
    run(600);
    ok("2G 등록도 등록됨으로 봄", L.res.code == LTE_R_OK && L.res.reg == 1u && !F.on);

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
    ok("연결 닫고(QIDEACT) AT+QPOWD 로 끔", F.qideact_cmds == 1 && !F.act_open && L.res.off == LTE_OFF_QPOWD && !F.on);
    ok("켜서 끌 때까지 2분 안", L.res.secs < 120u);
    lte_result_encode(&L.res, b);
    ok("11 바이트: 데이터 1 · 보냄 4 · 받음 4 · 45 ms → 5 (10 ms 단위)", b[7] == 1 && b[8] == 4 && b[9] == 4 && b[10] == 5);

    printf("데이터 시험: APN 거절\n");
    fresh(); L.data_on = true; F.apn_reject = true;
    lte_start(&L, now); run(600);
    ok("등록은 됨 · 데이터 'APN 거절' · 연결 안 열어서 닫기 없음 · 꺼짐", L.res.code == LTE_R_OK && L.res.data == LTE_D_APN_FAIL &&
                                                                         F.qideact_cmds == 0 && !F.on);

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

    printf("\n%d / %d 통과\n", checks - fails, checks);
    return fails ? 1 : 0;
}
