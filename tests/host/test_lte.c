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
static void on_line(void *ctx, const char *line)
{
    got_tag = *(int *)ctx;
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
        for (int i = 0; i < 3; i++) { now++; lte_step(&L, now); }
        ok("(데이터 연결 다시 여는 중)", L.state == LTE_S_ACT_WAIT);
        F.off_at = now; now++; lte_step(&L, now);
        printf("       (done %d · code %d · data %d)\n", L.done, (int)L.res.code, (int)L.res.data);
        ok("데이터 연결 다시 여는 중 꺼짐 → 데이터 '연결 끊김'(9) (12/1 검수 고칠 것 3)", L.done && L.res.code == LTE_R_DROPPED &&
           L.res.data == LTE_D_LINK_LOST);
        fresh(); lte_link_cfg(&L, "h.example.com", "/lte/t");
        lte_link_start(&L, now); run(60);
        F.act_open = false; F.act_delay = 100;
        fake_lte_urc(&F, "\r\n+QIURC: \"pdpdeact\",1\r\n");
        for (int i = 0; i < 3; i++) { now++; lte_step(&L, now); }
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
        post_wait(req, 4);
        ok("F 줄 3 · C 줄 1 을 온 차례대로 그대로 넘김 · 넘겨준 ctx 그대로", got_n == 4 && got_tag == 7 && strcmp(got[0], l0) == 0 &&
           strcmp(got[1], l1) == 0 && strcmp(got[2], "C,0102") == 0 && strcmp(got[3], l2) == 0);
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

    printf("\n%d / %d 통과\n", checks - fails, checks);
    return fails ? 1 : 0;
}
