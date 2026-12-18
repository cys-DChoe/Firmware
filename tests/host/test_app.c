/* 전체 흐름 맥 시험 — 가짜 센서 · 가짜 시계 · 가짜 외부 플래시(W25Q128) · 가짜 LoRa 모듈(RAK3172)로 통째로 돌림 */
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "app.h"
#include "board_check.h"
#include "fake_lte.h"
#include "fake_rak.h"
#include "fake_w25q.h"
#include "lowpower.h"
#include "nv_w25q.h"

static int fails = 0, checks = 0;

static void ok(const char *what, bool v)
{
    checks++;
    if (!v) {
        fails++;
    }
    printf("  %s %s\n", v ? "ok  " : "FAIL", what);
}

/* ---------- 가짜 보드 ---------- */
typedef struct {
    uint32_t now;
    meter_sample_t s;
    bool sensors_ok;
    double pg_fs;               /* 앱이 알려 준 정압 센서 만점 */
    bool saving;                /* 셀이 낮아 쉬는 중 (센서 · LED 끔) */
    bool sdp_on;                /* 앱이 알려 준 SDP810 켜짐 (설정 04) */
    int sdp_calls;
    int save_calls;
    int led_green, led_red1, led_red2, led_red3, led_red4;   /* LED 깜빡임 횟수 (초록 1번 · 빨강 1 · 2 · 3 · 4번) */
    bool time_ok;
    bool set_time_fail;         /* RTC 쓰기 실패 흉내 (12/3) */
    uint16_t batt;
    int flash_on_calls;
    char last_log[96];
    char zero_log[96];      /* '영점' 이 든 마지막 로그 (1분 로그에 밀리지 않게 따로) */
    int minute_logs;            /* "1분 #" 로 시작하는 로그 수 */
    int probe_logs;             /* "DS18B20:" 로 시작하는 로그 수 */
    char probe_log[160];
    char minute_log[420];
    int mode_set_logs, mode_fail_logs;   /* "LTE: 망 검색을 LTE 만으로 바꿔 씀" · "… 못 맞춤" 로그 수 (12/3) */
    int udp_ctr_fail_logs;      /* "UDP 순번 저장 실패" 로그 수 (12/7) */
} board_t;

static board_t B;

static bool b_read(void *ctx, meter_sample_t *s)
{
    board_t *b = ctx;
    *s = b->s;
    return b->sensors_ok;
}
static uint32_t b_now(void *ctx) { return ((board_t *)ctx)->now; }
static bool b_time(void *ctx) { return ((board_t *)ctx)->time_ok; }
static app_t A;
/* 실제 보드처럼 잰 값에 저장된 보정값이 더해짐 */
static uint16_t b_batt(void *ctx)
{
    const board_t *b = ctx;
    return b->batt != 0u ? (uint16_t)(b->batt + A.settings.batt_cal_mv) : 0u;
}
static void b_flash(void *ctx, bool on)
{
    if (on) {
        ((board_t *)ctx)->flash_on_calls++;
        (void)w25q_init(&DEV);                     /* 보드 hw_flash 와 같게 실제로 깨우고 재움 (11/24 검수 2차) */
    } else {
        (void)w25q_sleep(&DEV);
    }
}
static void b_log(void *ctx, const char *m)
{
    board_t *b = ctx;
    snprintf(b->last_log, sizeof(b->last_log), "%s", m);
    if (strstr(m, "켤 때 영점") != NULL || strstr(m, "임시 영점") != NULL) {
        snprintf(b->zero_log, sizeof(b->zero_log), "%s", m);
    }
    if (strncmp(m, "1분 #", strlen("1분 #")) == 0) {
        b->minute_logs++;
        snprintf(b->minute_log, sizeof(b->minute_log), "%s", m);
    }
    if (strstr(m, "LTE 만으로 바꿔 씀") != NULL) {
        b->mode_set_logs++;
    }
    if (strstr(m, "LTE 만으로 못 맞춤") != NULL) {
        b->mode_fail_logs++;
    }
    if (strstr(m, "UDP 순번 저장 실패") != NULL) {
        b->udp_ctr_fail_logs++;
    }
    if (strncmp(m, "DS18B20:", strlen("DS18B20:")) == 0) {
        b->probe_logs++;
        snprintf(b->probe_log, sizeof(b->probe_log), "%s", m);
    }
}
static bool b_set_time(void *ctx, uint32_t t)
{
    board_t *b = ctx;
    if (b->set_time_fail) {
        return false;
    }
    b->now = t;
    b->time_ok = true;
    return true;
}

static void b_set_pg_fs(void *ctx, double pa) { ((board_t *)ctx)->pg_fs = pa; }
static void b_power_save(void *ctx, bool off)
{
    board_t *b = ctx;
    b->saving = off;
    b->save_calls++;
}
static void b_led(void *ctx, bool red, uint8_t blinks)
{
    board_t *b = ctx;
    if (!red) {
        b->led_green++;
    } else if (blinks == 1u) {
        b->led_red1++;
    } else if (blinks == 2u) {
        b->led_red2++;
    } else if (blinks == 3u) {
        b->led_red3++;
    } else {
        b->led_red4++;
    }
}
static void b_set_sdp(void *ctx, bool on)
{
    board_t *b = ctx;
    b->sdp_on = on;
    b->sdp_calls++;
}
static void led_zero(void) { B.led_green = B.led_red1 = B.led_red2 = B.led_red3 = B.led_red4 = 0; }
static const app_hw_t HW = {b_read, b_now, b_time, b_batt, b_flash, b_log, &B, b_set_time, b_set_pg_fs, b_power_save, b_led, b_set_sdp};

static fake_lte_t FL;
static lte_t LT;
static ring_t RING;
static nvlog_t NS, NC, NCAL;
static flash_ops_t OPS;
static app_t A;

/* 전원을 껐다 켠 것처럼: 플래시 내용은 그대로, 나머지는 새로 */
static void boot(void)
{
    (void)w25q_init(&DEV);                         /* main 처럼: 켤 때 플래시를 깨우고 시작 */
    ring_mount(&RING, &DEV, 0, 4);                 /* 시험용으로 링을 4섹터(512칸)로 */
    nv_w25q_ops(&OPS, &DEV);
    nvlog_mount(&NS, &OPS, PERSIST_SETTINGS_BASE);
    nvlog_mount(&NC, &OPS, PERSIST_COUNTER_BASE);
    nvlog_mount(&NCAL, &OPS, PERSIST_CAL_BASE);    /* main 처럼 app_init 앞 (그 뒤엔 플래시가 잠듦) */
    app_init(&A, &HW, &RING, &NS, &NC, &R);
    app_set_cal(&A, &NCAL);
    app_set_lte(&A, &LT);
}

/* 설정 05 kk vvvvvvvv 만들기 (float32 큰 쪽 먼저) */
static void cal_cmd(uint8_t out[6], uint8_t k, float v)
{
    uint32_t u;
    memcpy(&u, &v, 4);
    out[0] = APP_CFG_CAL;
    out[1] = k;
    out[2] = (uint8_t)(u >> 24);
    out[3] = (uint8_t)(u >> 16);
    out[4] = (uint8_t)(u >> 8);
    out[5] = (uint8_t)u;
}

/* 여러 칸 한 명령: out = 05 + (kk f32)×n, 길이 돌려줌 */
static uint8_t cal_multi(uint8_t *out, const uint8_t *ks, const float *vs, int n)
{
    out[0] = APP_CFG_CAL;
    for (int i = 0; i < n; i++) {
        uint8_t one[6];
        cal_cmd(one, ks[i], vs[i]);
        memcpy(out + 1 + 5 * i, one + 1, 5);
    }
    return (uint8_t)(1 + 5 * n);
}

/* 교정값 보고 시험 벡터 — run.sh 가 파이썬(tools/report_decode.py) · ChirpStack 코덱으로 풀어 맞대 봄 (검수 2차 낮음) */
static FILE *g_vec;
static void dump_cal(void)
{
    if (g_vec == NULL) {
        return;
    }
    uint8_t b[APP_CAL_LEN];
    app_cal_encode(&A, b);
    fprintf(g_vec, "K:");
    for (unsigned i = 0; i < APP_CAL_LEN; i++) {
        fprintf(g_vec, "%02X", b[i]);
    }
    fprintf(g_vec, "|%u", (unsigned)A.cal.has);
    for (unsigned k = 0; k < CAL_N; k++) {
        fprintf(g_vec, "|%.9g", app_cal_value(&A, k));
    }
    /* 12/17 형식 2: 지금 영점(없으면 nan) · 영점 출처 */
    fprintf(g_vec, "|%.9g|%u\n", A.settings.zero_set ? A.meter.zero_pa : NAN, (unsigned)app_zero_src(&A));
}

static const char *last_send(const char *prefix)
{
    const char *hit = NULL;
    for (int i = 0; i < F.nlog; i++) {
        if (strncmp(F.log[i], prefix, strlen(prefix)) == 0) {
            hit = F.log[i];
        }
    }
    return hit;
}

/* 앱이 돌려준 간격대로 시간을 흘리며 돌림 */
static void run_for(uint32_t secs)
{
    const uint32_t end = B.now + secs;
    while (B.now < end) {
        const uint32_t ms = app_step(&A);
        B.now += ms / 1000u;
        F.clock += ms;
    }
}

static void idle_gas(void)
{
    B.s.dp_raw_pa = 0.0;
    B.s.pg_pa = 600.0;
    B.s.t_gas_c = 25.0;
    B.s.patm_pa = 101000.0;
}

/* run_for 와 같되, 모듈이 보낼 때마다 '송신 끝'을 알려 주는 가짜 (정상 망) */
static void run_ack(uint32_t secs)
{
    const uint32_t end = B.now + secs;
    while (B.now < end) {
        const uint32_t ms = app_step(&A);
        if (R.tx_pending) {
            push(&F, "+EVT:TX_DONE\r\n");
        }
        B.now += ms / 1000u;
        F.clock += ms;
    }
}

/* 시험이 플래시를 직접 볼 때는 먼저 깨움 — 앱은 일이 끝나면 플래시를 재움 (보드와 같음) */
static void wake(void) { (void)w25q_init(&DEV); }
static ring_err_t t_find_unsent(uint32_t back, uint32_t *seq) { wake(); return ring_find_unsent(&RING, back, seq); }
static ring_err_t t_ring_read(uint32_t seq, ring_rec_t *rec) { wake(); return ring_read(&RING, seq, rec); }
static w25q_err_t t_erase(uint32_t addr) { wake(); return w25q_erase_sector(&DEV, addr); }
static ring_err_t t_ring_append(const uint8_t *rep, uint32_t *seq) { wake(); return ring_append_rec(&RING, RING_PORT_REPORT, rep, REPORT_LEN, seq); }

static bool last_report(report_t *r)
{
    ring_rec_t rec;
    wake();
    return ring_last(&RING, &rec) == RING_OK && report_decode(rec.report, rec.len, r);
}

/* ---------- 원격 갱신 (12/1): 가짜 받을 자리(RAM) · 가짜 서버 ---------- */
#define OF_SIZE (64u * 1024u)
typedef struct {
    uint8_t mem[OF_SIZE];
    int erases, writes, activates;
    bool sig_ok;                /* 서명 검사 결과 */
    bool act_fail;              /* 은행 바꾸기가 실패하고 돌아옴 */
    int fail_write_at;          /* 이 번째 쓰기에서 실패 (0 = 안 함) */
    bool saved_ok;              /* 은행 바꾸는 순간: 누적 기록이 읽힘 */
    double saved_total, meter_total;    /* 그때 저장돼 있던 누적 · 계산 중인 누적 */
    uint32_t saved_unix, act_unix;
    uint32_t keep_at_act;       /* 은행 바꾸는 순간의 백업 칸 (12/17 — LTE 표식이 지워져 있어야 함) */
} otafl_t;
static otafl_t OF;
static ota_t OT;
static uint32_t KEEPW;          /* 가짜 백업 칸 — '다시 켜도' 남음 (시험이 0 으로 하면 전원이 완전히 나간 것, 12/17) */

static int of_erase(void *c, uint32_t off, uint32_t len)
{
    otafl_t *f = c;
    if (off + len > OF_SIZE) return -1;
    memset(f->mem + off, 0xFF, len);
    f->erases++;
    return 0;
}
static int of_write(void *c, uint32_t off, const uint8_t *b, size_t n)
{
    otafl_t *f = c;
    if (off + n > OF_SIZE || n % 16u != 0u) return -1;
    if (f->fail_write_at != 0 && f->writes + 1 == f->fail_write_at) return -1;
    for (size_t i = 0; i < n; i++) {
        if (f->mem[off + i] != 0xFFu) return -1;      /* 지운 자리에 한 번만 */
    }
    memcpy(f->mem + off, b, n);
    f->writes++;
    return 0;
}
static int of_read(void *c, uint32_t off, uint8_t *b, size_t n)
{
    otafl_t *f = c;
    if (off + n > OF_SIZE) return -1;
    memcpy(b, f->mem + off, n);
    return 0;
}
static int of_verify(void *c, const uint8_t hash[32], const uint8_t sig[OTA_SIG_LEN])
{
    (void)hash;
    (void)sig;
    return ((otafl_t *)c)->sig_ok ? 0 : -1;
}
static int of_activate(void *c)
{
    otafl_t *f = c;
    f->activates++;
    counter_t k;
    wake();
    f->saved_ok = counter_load(&NC, &k) == NVLOG_OK;
    f->saved_total = k.total_nm3;
    f->saved_unix = k.unix_s;
    f->meter_total = A.meter.total_nm3;
    f->act_unix = B.now;
    f->keep_at_act = KEEPW;
    return f->act_fail ? -1 : 0;
}
static const ota_ops_t OTA_OPS = {of_erase, of_write, of_read, of_verify, of_activate, &OF};

/* 가짜 서버: 계량기가 POST 한 본문을 읽어 "줄 달라"엔 F 줄을, 상태는 적어 둠. 대답 본문은 fake_lte 가 HTTP 로 싸서 줌 */
typedef struct {
    uint8_t file[OF_SIZE];
    uint32_t size, ver;
    uint16_t lines;
    uint8_t sent[OF_SIZE / OTA_LINE_BYTES];   /* 줄마다 준 횟수 */
    int reqs, st_n, dropped, garbled, other_lines, offers;
    int cal_lines;                  /* 교정값 보고(포트 4) 줄 수 (12/17) */
    char last_cal[2 * APP_CAL_LEN + 1];
    uint8_t st[48][APP_OTA_STATUS_LEN];       /* 받은 상태 (온 차례대로) */
    char first_req[48];
    bool lossy;                 /* 처음 줄 때: 7줄에 하나는 빼고 · 11줄에 하나는 깨서 줌 */
    bool silent;                /* 줄 달라는 말에 줄을 안 줌 (대답은 함) */
    bool crlf;                  /* 줄 끝을 CRLF 로 */
    bool no_last_nl;            /* 본문 끝 줄에 줄바꿈 없음 */
    const char *offer;          /* 다음 대답에 한 번 실을 줄 ("C,<hex>") */
    bool down;                  /* 터널만 살고 서버는 죽음 (502): 상태 줄이 서버에 안 닿음 — down_st 에만 셈 (12/1 검수 c-7) */
    int down_st;
} srv_t;
static srv_t SV;
static int m17_ev(uint8_t kind, report_event_t *last);   /* 링에서 종류 kind 인 이벤트 기록 수 (정의는 아래 12/17 시험) */

/* 명령 줄 "C,<hex>,<CRC-16 4 hex>" (app.c on_lte_line 규칙) — 부를 때마다 새 칸 (8개 돌려 씀) */
static const char *cline(const char *hex)
{
    static char buf[8][64];
    static unsigned k;
    char *o = buf[k++ & 7u];
    uint8_t b[32];
    const size_t n = strlen(hex) / 2u;
    for (size_t i = 0; i < n; i++) {
        unsigned v = 0;
        (void)sscanf(hex + 2u * i, "%2x", &v);
        b[i] = (uint8_t)v;
    }
    snprintf(o, 64, "C,%s,%04X", hex, ota_crc16(b, n));
    return o;
}

static void srv_line(const srv_t *s, uint16_t idx, char *out)
{
    uint8_t b[2 + OTA_LINE_BYTES];
    b[0] = (uint8_t)(idx >> 8);
    b[1] = (uint8_t)idx;
    memcpy(b + 2, s->file + (size_t)idx * OTA_LINE_BYTES, OTA_LINE_BYTES);
    int n = snprintf(out, 128, "F,%04X,", idx);
    for (size_t i = 0; i < OTA_LINE_BYTES; i++) {
        n += snprintf(out + n, 128u - (size_t)n, "%02X", b[2 + i]);
    }
    snprintf(out + n, 128u - (size_t)n, ",%04X", ota_crc16(b, sizeof(b)));
}

static int hex1(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

static int srv_reply(void *ctx, const char *req, char *out, int cap)
{
    srv_t *s = ctx;
    const char *nl = s->crlf ? "\r\n" : "\n";
    int n = 0;
    if (s->offer != NULL) {
        n += snprintf(out + n, (size_t)(cap - n), "%s%s", s->offer, nl);
        s->offer = NULL;
        s->offers++;
    }
    for (const char *p = req; *p != '\0';) {
        const char *e = strchr(p, '\n');
        const size_t len = e != NULL ? (size_t)(e - p) : strlen(p);
        uint8_t b[16];
        const size_t nb = len >= 19u ? (len - 19u) / 2u : 0u;
        if (len >= 19u && strncmp(p, "AC1F09FFFE0A1B2C,7,", 19) == 0 && nb <= sizeof(b)) {
            for (size_t i = 0; i < nb; i++) {
                b[i] = (uint8_t)(hex1(p[19u + 2u * i]) << 4 | hex1(p[20u + 2u * i]));
            }
            if (nb == 8u && b[0] == 1u) {
                s->reqs++;
                if (s->first_req[0] == '\0') {
                    snprintf(s->first_req, sizeof(s->first_req), "%.*s", (int)len, p);
                }
                const uint32_t ver = (uint32_t)b[1] << 24 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 8 | b[4];
                const uint16_t idx = (uint16_t)(b[5] << 8 | b[6]);
                for (uint16_t i = idx; ver == s->ver && !s->silent && i < idx + b[7] && i < s->lines; i++) {
                    char l[128];
                    srv_line(s, i, l);
                    const bool first = s->sent[i] == 0u;
                    if (s->sent[i] < 255u) {
                        s->sent[i]++;
                    }
                    if (s->lossy && first && i % 7u == 3u) {
                        s->dropped++;
                        continue;
                    }
                    if (s->lossy && first && i % 11u == 5u) {
                        l[20] = l[20] == '0' ? '1' : '0';     /* 내용 한 글자를 바꿈 → CRC 틀림 */
                        s->garbled++;
                    }
                    if (n + 112 < cap) {
                        n += snprintf(out + n, (size_t)(cap - n), "%s%s", l, nl);
                    }
                }
            } else if (nb == APP_OTA_STATUS_LEN && b[0] == 2u && s->down) {
                s->down_st++;
            } else if (nb == APP_OTA_STATUS_LEN && b[0] == 2u) {
                if (s->st_n < 48) {
                    memcpy(s->st[s->st_n], b, APP_OTA_STATUS_LEN);
                }
                s->st_n++;
            }
        } else if (len == 19u + 2u * APP_CAL_LEN && strncmp(p, "AC1F09FFFE0A1B2C,4,", 19) == 0) {
            s->cal_lines++;
            snprintf(s->last_cal, sizeof(s->last_cal), "%.*s", (int)(2u * APP_CAL_LEN), p + 19);
        } else if (len > 0u) {
            s->other_lines++;
        }
        if (e == NULL) {
            break;
        }
        p = e + 1;
    }
    if (s->no_last_nl && n > 0) {
        n -= (int)strlen(nl);
    }
    return n;
}

/* 시험용 파일: bin + 설명 16 B + 서명(아무 값) — 전체 n_lines × 48 B */
static void srv_new(uint16_t n_lines, uint32_t ver, uint8_t board)
{
    memset(&SV, 0, sizeof(SV));
    SV.lines = n_lines;
    SV.size = (uint32_t)n_lines * OTA_LINE_BYTES;
    SV.ver = ver;
    const uint32_t n_bin = SV.size - OTA_TRAILER_LEN;
    for (uint32_t i = 0; i < n_bin; i++) {
        SV.file[i] = (uint8_t)(i * 7u + (i >> 8) + (ver & 0xFFu));
    }
    uint8_t *m = SV.file + n_bin;
    memcpy(m, "GMOT", 4);
    m[4] = (uint8_t)(ver >> 24); m[5] = (uint8_t)(ver >> 16); m[6] = (uint8_t)(ver >> 8); m[7] = (uint8_t)ver;
    m[8] = (uint8_t)(n_bin >> 24); m[9] = (uint8_t)(n_bin >> 16); m[10] = (uint8_t)(n_bin >> 8); m[11] = (uint8_t)n_bin;
    m[12] = board; m[13] = OTA_FMT; m[14] = 0; m[15] = 0;
    for (uint32_t i = 0; i < OTA_SIG_LEN; i++) {
        m[16u + i] = (uint8_t)(0xA0u + i);
    }
}

/* 명령 07 판4 길이3 보드1 */
static void ota_offer(uint8_t c[9], uint32_t ver, uint32_t size, uint8_t board)
{
    c[0] = APP_CFG_OTA;
    c[1] = (uint8_t)(ver >> 24); c[2] = (uint8_t)(ver >> 16); c[3] = (uint8_t)(ver >> 8); c[4] = (uint8_t)ver;
    c[5] = (uint8_t)(size >> 16); c[6] = (uint8_t)(size >> 8); c[7] = (uint8_t)size;
    c[8] = board;
}

/* 포트 7 상태 12 B 를 16진으로 (LoRa 로 나간 것 · 서버가 받은 것과 맞대 봄) */
static const char *st_hex(uint32_t ver, unsigned state, unsigned err, unsigned pct, uint32_t run)
{
    static char h[4][32];
    static int k;
    k = (k + 1) % 4;
    snprintf(h[k], sizeof(h[0]), "02%08lX%02X%02X%02X%08lX", (unsigned long)ver, state, err, pct, (unsigned long)run);
    return h[k];
}

/* LoRa 포트 7 로 나간 것 (가짜 모듈의 명령 기록이 64줄뿐이라 걸음마다 걷어 둠) */
static char lora7[32][40];
static int lora7_n;
static uint32_t ota_ms;         /* 마지막 app_step 이 돌려준 간격 */
static void ota_tick(bool ack)
{
    ota_ms = app_step(&A);
    if (ack && R.tx_pending) {
        push(&F, "+EVT:TX_DONE\r\n");
    }
    for (int i = 0; i < F.nlog; i++) {
        if (strncmp(F.log[i], "AT+SEND=7:", 10) == 0 && lora7_n < 32) {
            snprintf(lora7[lora7_n++], sizeof(lora7[0]), "%s", F.log[i] + 10);
        }
    }
    F.nlog = 0;
    B.now += ota_ms / 1000u;
    F.clock += ota_ms;
}
static void ota_run(uint32_t secs)
{
    const uint32_t end = B.now + secs;
    while (B.now < end) {
        ota_tick(true);
    }
}
/* 상태가 될 때까지 (최대 limit 초). 걸린 초를 돌려줌 */
static uint32_t ota_until(ota_state_t st, uint32_t limit)
{
    const uint32_t t0 = B.now;
    while (OT.state != st && B.now - t0 < limit) {
        ota_tick(true);
    }
    return B.now - t0;
}
/* 그 상태가 LoRa 로 나간 횟수 · 서버가 LTE 로 받은 횟수 */
static int lora7_has(const char *hex)
{
    int n = 0;
    for (int i = 0; i < lora7_n; i++) {
        n += strcmp(lora7[i], hex) == 0;
    }
    return n;
}
static int srv_has(const char *hex)
{
    int n = 0;
    for (int i = 0; i < SV.st_n && i < 48; i++) {
        char h[2 * APP_OTA_STATUS_LEN + 1];
        for (unsigned k = 0; k < APP_OTA_STATUS_LEN; k++) {
            snprintf(h + 2u * k, 3, "%02X", SV.st[i][k]);
        }
        n += strcmp(h, hex) == 0;
    }
    return n;
}
/* 가짜 LTE 모듈을 새것으로 (꺼진 채) · 보낼 곳 · 갱신 줄 받을 곳을 다시 연결 */
static void ota_lte_fresh(void)
{
    fake_lte_new(&FL, &B.now);
    lte_io_t lio;
    fake_lte_io(&FL, &lio);
    lte_init(&LT, &lio);
    (void)app_set_lte_link(&A, "h.example.com", "/lte/tok");
    app_set_ota(&A, A.ota);
    FL.body_cb = srv_reply;
    FL.body_ctx = &SV;
}
/* 갱신 시험 하나를 새로: 서버 파일 · 받을 자리 · 갱신 상태(다시 켠 것처럼) · 가짜 LTE */
static void ota_fresh(uint16_t n_lines, uint32_t ver, uint32_t run_ver)
{
    srv_new(n_lines, ver, 2);
    memset(&OF, 0, sizeof(OF));
    OF.sig_ok = true;
    ota_init(&OT, &OTA_OPS, 2, run_ver);
    app_set_ota(&A, &OT);
    ota_lte_fresh();
    lora7_n = 0;
}

static const uint8_t DEV_EUI[8] = {0xAC, 0x1F, 0x09, 0xFF, 0xFE, 0x0A, 0x1B, 0x2C};
static const uint8_t APP_EUI[8] = {0, 0, 0, 0, 0, 0, 0, 1};
static const uint8_t APP_KEY[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                                    0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};

/* ---------- 이벤트 기록 (포트 9, 12/1) ---------- */
#define EV_CAP 16
static char ev_hex[EV_CAP][2 * REPORT_EVENT_LEN + 1];   /* LoRa 포트 9 로 나간 내용 (온 차례대로) */
static int ev_n, p1_n;
static uint32_t ev_made_at;                 /* 이벤트 기록이 마지막으로 만들어진 시각 */
static int lte9_n;                          /* LTE 로 서버에 닿은 포트 9 줄 */
static char lte9_last[2 * REPORT_EVENT_LEN + 1];

static int ev_srv(void *ctx, const char *req, char *out, int cap)
{
    (void)ctx;
    (void)out;
    (void)cap;
    for (const char *p = strstr(req, "AC1F09FFFE0A1B2C,9,"); p != NULL; p = strstr(p + 1, "AC1F09FFFE0A1B2C,9,")) {
        lte9_n++;
        snprintf(lte9_last, sizeof(lte9_last), "%.40s", p + 19);
    }
    return 0;
}

static void (*cap_pre)(void);                /* run_cap 이 걸음마다 먼저 부름 (없으면 NULL) — 12/2 배터리 없음 의심 시험 */

/* run_ack 처럼 돌리되 모듈에 간 송신을 잡아 둠. fail 이면 송신마다 실패 소식 */
static void run_cap(uint32_t secs, bool fail)
{
    const uint32_t end = B.now + secs;
    while (B.now < end) {
        if (cap_pre != NULL) {
            cap_pre();
        }
        F.nlog = 0;
        const uint32_t made = A.evt_made;
        const uint32_t ms = app_step(&A);
        if (A.evt_made != made) {
            ev_made_at = B.now;
        }
        for (int i = 0; i < F.nlog; i++) {
            if (strncmp(F.log[i], "AT+SEND=9:", 10) == 0) {
                snprintf(ev_hex[ev_n % EV_CAP], sizeof(ev_hex[0]), "%s", F.log[i] + 10);
                ev_n++;
            } else if (strncmp(F.log[i], "AT+SEND=1:", 10) == 0) {
                p1_n++;
            }
        }
        if (R.tx_pending) {
            push(&F, fail ? "+EVT:SEND_CONFIRMED_FAILED\r\n" : "+EVT:TX_DONE\r\n");
        }
        B.now += ms / 1000u;
        F.clock += ms;
    }
}

static bool ev_of_hex(const char *h, report_event_t *e)
{
    uint8_t b[REPORT_EVENT_LEN];
    if (strlen(h) != 2u * REPORT_EVENT_LEN) {
        return false;
    }
    for (unsigned i = 0; i < REPORT_EVENT_LEN; i++) {
        b[i] = (uint8_t)(hex1(h[2 * i]) << 4 | hex1(h[2 * i + 1]));
    }
    return report_event_decode(b, REPORT_EVENT_LEN, e);
}

/* 링에서 포트 9 기록 중 이벤트 순번 seq 인 것 */
static bool ring_ev(uint16_t seq, ring_rec_t *rec, report_event_t *e)
{
    wake();
    for (uint32_t s = RING.oldest_seq; s < RING.next_seq; s++) {
        if (ring_read(&RING, s, rec) == RING_OK && rec->port == REPORT_EVENT_PORT && report_event_decode(rec->report, rec->len, e) &&
            e->seq == seq) {
            return true;
        }
    }
    return false;
}

static void ev_join(void)
{
    app_lora_start(&A);
    push(&F, "+EVT:JOINED\r\n");
    F.joined = true;
}

static void test_events(void)
{
    printf("이벤트 기록 (포트 9, 12/1): 새 계량기로 처음부터\n");
    chip_new();
    fresh();
    memset(&B, 0, sizeof(B));
    fake_lte_new(&FL, &B.now);
    lte_io_t lio;
    fake_lte_io(&FL, &lio);
    lte_init(&LT, &lio);
    B.now = 1794819600u + 5u;
    B.time_ok = true;
    B.sensors_ok = true;
    B.batt = 3800;
    idle_gas();
    boot();
    app_set_keys(&A, DEV_EUI, APP_EUI, APP_KEY);
    ev_join();
    run_cap(4 * 60, false);
    {
        /* 12/17: 켤 때 영점이 잡히면 영점 기록(종류 10)이 하나 — 이벤트 순번 0 을 씀 (아래 조리 기록은 1 부터) */
        report_event_t ez;
        ok("켤 때 영점 잡힘 · 가입 · 영점 기록(종류 10 · 순번 0) 하나가 포트 9 로 · 다른 이벤트 없음",
           A.settings.zero_set && R.joined && ev_n == 1 && ev_of_hex(ev_hex[0], &ez) && ez.kind == REPORT_EV_ZERO && ez.seq == 0u &&
               ez.ext[4] == REPORT_ZERO_M_BOOT && ez.ext[5] == REPORT_ZERO_R_OK && A.counter.evt_seq == 1u && A.evt_sent == 1u);
    }

    printf("조리 한 번 → 포트 9 기록 하나 (시작 · 길이 · 부피)\n");
    {
        ev_n = p1_n = 0;
        const uint32_t r0 = A.reports;
        const uint16_t s0 = A.counter.report_seq;
        const double m0 = A.meter.total_m3, n0 = A.meter.total_nm3;
        const uint32_t t1 = B.now;                  /* 이 걸음에 처음 흐름을 읽음 → 흐름은 그 1 s 앞부터 (12/1 보수적 적산) */
        B.s.dp_raw_pa = 40.0;
        run_cap(5 * 60, false);
        const uint32_t t2 = B.now;                  /* 이 걸음에 처음 0 을 읽음 */
        B.s.dp_raw_pa = 0.0;
        run_cap(59, false);
        ok("끝 확정(60 s) 전엔 기록 없음", A.evt_made == 1u && ev_n == 0);
        run_cap(3 * 60, false);
        report_event_t e;
        ok("LoRa 포트 9 로 하나 · 조리 · 순번 1", ev_n == 1 && ev_of_hex(ev_hex[0], &e) && e.kind == REPORT_EV_COOK && e.seq == 1u);
        printf("       (시작 %lu = 처음 읽은 때 %lu − 1 · 길이 %lu s · %.4f m3 · %.4f Nm3)\n", (unsigned long)e.start_s,
               (unsigned long)t1, (unsigned long)e.dur_s, e.m3, e.nm3);
        ok("시작 = 처음 흐름을 읽은 때 − 1 s · 길이 = 흐름이 이어진 시간", e.start_s == t1 - 1u && e.dur_s == t2 - t1);
        ok("부피 = 그동안 늘어난 누적 (0.1 L 안, 실제 · 표준)", fabs(e.m3 - (A.meter.total_m3 - m0)) < 0.0001 + 1e-9 &&
                                                                   fabs(e.nm3 - (A.meter.total_nm3 - n0)) < 0.0001 + 1e-9 && e.m3 > 0.01);
        ok("부피 = 계산 모듈의 마지막 이벤트 값", fabs(e.m3 - A.meter.events.last_volume_m3) < 0.0001);
        ring_rec_t rec;
        report_event_t er;
        ok("링에 포트 9 · 20 B 로 남고 '보냄' 표시", ring_ev(1, &rec, &er) && rec.len == 20u && rec.sent &&
                                                         er.start_s == e.start_s && A.evt_sent == 2u);
        ok("1분 보고는 그대로: 만든 만큼 포트 1 로 한 번씩 · 순번 이어짐", p1_n == (int)(A.reports - r0) && p1_n >= 8 &&
                                                                         A.counter.report_seq == (uint16_t)(s0 + p1_n));
        uint32_t useq;
        ok("못 보낸 기록 없음", t_find_unsent(64, &useq) == RING_E_MISSING);
        ok("이벤트 순번 저장 (다음 2)", A.counter.evt_seq == 2u);
    }

    printf("고갈: 조리 중 정압이 0.3 × P_idle 아래 · 유량이 반 아래 60 s 넘음 → 조리 끝에 고갈 기록도\n");
    {
        ev_n = 0;
        B.s.dp_raw_pa = 40.0;
        run_cap(3 * 60, false);
        const uint32_t td = B.now;
        B.s.dp_raw_pa = 5.0;                        /* 유량 약 1/3 */
        B.s.pg_pa = 100.0;                          /* P_idle 600 × 0.3 = 180 아래 */
        run_cap(2 * 60, false);
        const uint32_t te = B.now;
        B.s.dp_raw_pa = 0.0;
        run_cap(3 * 60, false);
        idle_gas();
        report_event_t ec, ed;
        ok("고갈 1회 · 조리 · 고갈 기록 차례로 (순번 2 · 3)", A.meter.depletions == 1u && ev_n == 2 && ev_of_hex(ev_hex[0], &ec) &&
                                                             ev_of_hex(ev_hex[1], &ed) && ec.kind == REPORT_EV_COOK &&
                                                             ed.kind == REPORT_EV_DEPLETION && ec.seq == 2u && ed.seq == 3u);
        printf("       (고갈 시작 %lu · 길이 %lu s · %.4f m3)\n", (unsigned long)ed.start_s, (unsigned long)ed.dur_s, ed.m3);
        ok("고갈 시작 = 정압이 떨어진 읽기 − 1 s · 끝 = 조리 끝 (흐름이 멎은 때)", ed.start_s == td - 1u && ed.dur_s == te - td &&
                                                                                ec.start_s + ec.dur_s == ed.start_s + ed.dur_s);
        ok("고갈 부피는 그 구간 적산 (조리 부피보다 작음)", ed.m3 > 0.0 && ed.m3 < ec.m3);
    }

    printf("방출: 이어진 방출 분 → 기록 하나 (방출이 끝난 분 경계에서)\n");
    {
        ev_n = 0;
        const uint8_t vset[3] = {APP_CFG_VENT_P, 0x03, 0xD5};
        app_downlink(&A, APP_CFG_PORT, vset, 3);
        B.s.pg_pa = 960.0;
        const uint32_t v0 = A.meter.vent_minutes;
        run_cap(20 * 60, false);
        const uint32_t nv = A.meter.vent_minutes - v0;
        ok("방출 중엔 기록 없음", nv >= 8u && ev_n == 0);
        B.s.pg_pa = 600.0;
        run_cap(3 * 60, false);
        report_event_t e;
        ok("방출 기록 하나 · 길이 = 방출 분 × 60 s", ev_n == 1 && ev_of_hex(ev_hex[0], &e) && e.kind == REPORT_EV_VENT &&
                                                        e.dur_s == 60u * (A.meter.vent_minutes - v0) && e.m3 == 0.0);
        ok("끝 = 방출 아닌 분의 앞 경계 (그 분이 끝날 때 나옴)", e.start_s + e.dur_s + 60u == ev_made_at);
        const uint8_t vback[3] = {APP_CFG_VENT_P, 0x00, 0x00};
        app_downlink(&A, APP_CFG_PORT, vback, 3);
    }

    printf("누설 B: 켜짐 → 꺼짐, 누설 중 다시 켜져도 시작을 이음\n");
    {
        ev_n = 0;
        idle_gas();
        const uint32_t ton = B.now;
        B.s.dp_raw_pa = 0.35;                       /* 누설 문턱 0.3 Pa 위, 조리 문턱 아래 */
        run_cap(2u * 3600u + 50u * 60u, false);     /* 30분 구간 4개 + 앞 구간이 걸칠 몫 */
        ok("누설 판정 · 기록은 아직", A.meter.leak_active && A.meter.leaks == 1u && ev_n == 0);
        const uint32_t ls = A.counter.leak_start_s;
        printf("       (누설 시작 저장 %lu, 차압 켠 때 %lu)\n", (unsigned long)ls, (unsigned long)ton);
        ok("누설 시작 저장 = 첫 30분 구간 앞 (차압 켠 때 ± 30분)", ls + 1800u >= ton && ls <= ton + 1800u);
        boot();                                     /* 누설 중 다시 켜짐 */
        ev_join();
        ok("다시 켜도 누설 중 · 시작 그대로 · 이벤트 순번 이어짐", A.meter.leak_active && A.counter.leak_start_s == ls &&
                                                                  A.counter.evt_seq == 5u);
        run_cap(65u * 60u, false);
        const double q = A.meter.leak_flow_m3h;
        const uint32_t toff = B.now;
        B.s.dp_raw_pa = 0.0;
        run_cap(40u * 60u, false);
        report_event_t e;
        ok("누설 기록 하나 · 순번 5 · 다시 세지 않음", ev_n == 1 && ev_of_hex(ev_hex[0], &e) && e.kind == REPORT_EV_LEAK &&
                                                        e.seq == 5u && A.meter.leaks == 1u && !A.meter.leak_active);
        printf("       (시작 %lu · 길이 %lu s · %.4f m3 · 누설 유량 %.4f m3/h)\n", (unsigned long)e.start_s, (unsigned long)e.dur_s,
               e.m3, q);
        ok("시작 = 켜기 전 저장한 시작 (±1 s)", e.start_s + 1u >= ls && e.start_s <= ls + 1u);
        ok("끝 = 차압을 끈 때 ± 30분", e.start_s + e.dur_s + 1800u >= toff && e.start_s + e.dur_s <= toff + 1800u);
        ok("부피 = 누설 유량 × 길이 (켠 뒤 잰 평균으로 채움, 2 % 안)", fabs(e.m3 - q * e.dur_s / 3600.0) < 0.02 * e.m3 + 1e-6 &&
                                                                         e.nm3 > 0.0 && e.nm3 < e.m3);
        ok("누설 끝나면 저장한 시작도 0", A.counter.leak_start_s == 0u);
    }

    printf("송신이 실패한 이벤트 기록 → 다시 켜도 남아 있고 다시 보냄\n");
    {
        ev_n = 0;
        B.s.dp_raw_pa = 40.0;
        run_cap(3 * 60, true);
        B.s.dp_raw_pa = 0.0;
        run_cap(3 * 60, true);
        report_event_t e0;
        ok("조리 기록을 보냈지만 실패 (순번 6)", ev_n >= 1 && ev_of_hex(ev_hex[0], &e0) && e0.seq == 6u);
        ring_rec_t rec;
        report_event_t er;
        ok("링에 '안 보냄' 으로 남음", ring_ev(6, &rec, &er) && !rec.sent);
        char want[2 * REPORT_EVENT_LEN + 1];
        snprintf(want, sizeof(want), "%s", ev_hex[0]);
        boot();
        ev_join();
        ok("다시 켜도 이벤트 순번 이어짐", A.counter.evt_seq == 7u);
        ev_n = 0;
        const uint32_t res0 = A.evt_resends;
        run_cap(3 * 60, false);
        ok("다시 보냄: 같은 바이트 (순번 · 시작 그대로)", ev_n >= 1 && strcmp(ev_hex[0], want) == 0 && A.evt_resends > res0);
        ok("이제 '보냄'", ring_ev(6, &rec, &er) && rec.sent);
        const int n1 = ev_n;
        run_cap(5 * 60, false);
        ok("보낸 뒤로는 안 보냄", ev_n == n1);
    }

    printf("못 보낸 것은 오래된 것부터 · 7일 넘은 것은 안 보냄 · 1분에 하나\n");
    {
        ev_n = 0;
        const uint32_t t = B.now;
        report_event_t old = {REPORT_EV_COOK, 100u, t - 8u * 86400u, 600u, 0.1, 0.12, {0, 0, 0}, 0, {0}};
        report_event_t d2 = {REPORT_EV_COOK, 101u, t - 2u * 86400u, 600u, 0.1, 0.12, {0, 0, 0}, 0, {0}};
        report_event_t d1 = {REPORT_EV_VENT, 102u, t - 1u * 86400u, 600u, 0.0, 0.0, {0, 0, 0}, 0, {0}};
        uint8_t b[REPORT_EVENT_LEN];
        uint32_t rs;
        wake();
        report_event_encode(&old, b);
        ring_append_rec(&RING, REPORT_EVENT_PORT, b, REPORT_EVENT_LEN, &rs);
        report_event_encode(&d2, b);
        ring_append_rec(&RING, REPORT_EVENT_PORT, b, REPORT_EVENT_LEN, &rs);
        report_event_encode(&d1, b);
        ring_append_rec(&RING, REPORT_EVENT_PORT, b, REPORT_EVENT_LEN, &rs);
        run_cap(30, false);
        report_event_t a1, a2;
        ok("30 s 안엔 하나만 · 2일 전 것 먼저", ev_n == 1 && ev_of_hex(ev_hex[0], &a1) && a1.seq == 101u);
        run_cap(70, false);
        ok("1분 뒤 1일 전 것", ev_n == 2 && ev_of_hex(ev_hex[1], &a2) && a2.seq == 102u);
        run_cap(5 * 60, false);
        ring_rec_t rec;
        report_event_t er;
        ok("8일 전 것은 안 보냄 (링엔 '안 보냄' 그대로)", ev_n == 2 && ring_ev(100, &rec, &er) && !rec.sent);
        ok("1분 보고는 계속 나감", A.tx_failed == false && p1_n > 0);
    }

    printf("링엔 썼는데 누적 저장 전에 끊김 → 켤 때 링의 이벤트 순번 다음부터\n");
    {
        const uint16_t es = A.counter.evt_seq;
        report_event_t x = {REPORT_EV_COOK, es, B.now - 100u, 60u, 0.01, 0.01, {0, 0, 0}, 0, {0}};
        uint8_t b[REPORT_EVENT_LEN];
        uint32_t rs;
        report_event_encode(&x, b);
        wake();
        ring_append_rec(&RING, REPORT_EVENT_PORT, b, REPORT_EVENT_LEN, &rs);
        boot();
        ok("이벤트 순번 = 링 마지막 + 1", A.counter.evt_seq == (uint16_t)(es + 1u));
        ev_join();
    }

    printf("LTE 보고 연결이 열려 있으면 이벤트 기록을 한 줄로도 (<DevEUI>,9,<40 hex>)\n");
    {
        ev_n = 0;
        lte9_n = 0;
        FL.body_cb = ev_srv;
        FL.body_ctx = NULL;
        ok("보낼 곳 넣기", app_set_lte_link(&A, "h.example.com", "/lte/tok"));
        app_set_lte_keep(&A, true);
        run_cap(90, false);
        ok("연결 열림", lte_link_up(&LT));
        B.s.dp_raw_pa = 40.0;
        run_cap(2 * 60, false);
        B.s.dp_raw_pa = 0.0;
        run_cap(3 * 60, false);
        printf("       (LTE 로 넘김 %lu · 서버가 받은 줄 %d · LoRa %d)\n", (unsigned long)A.evt_lte_sent, lte9_n, ev_n);
        /* LoRa 쪽엔 앞 시험에서 링에만 넣은(안 보낸) 기록도 다시 보내져 2개 — LTE 는 만들 때 한 번만 */
        bool same = false;
        report_event_t el;
        for (int i = 0; i < ev_n && i < EV_CAP; i++) {
            same = same || strcmp(lte9_last, ev_hex[i]) == 0;
        }
        ok("LTE 줄 하나 · LoRa 로 나간 것과 같은 바이트 · 새 조리 기록", A.evt_lte_sent == 1u && lte9_n == 1 && same &&
                                                                        ev_of_hex(lte9_last, &el) && el.kind == REPORT_EV_COOK &&
                                                                        el.seq == (uint16_t)(A.counter.evt_seq - 1u));
        app_set_lte_keep(&A, false);
        run_cap(90, false);
        FL.body_cb = NULL;
    }
}

/* ---------- 배터리 없음 의심 (12/2, app.h APP_BATT_GONE_*) ---------- */
static void sag_with_lte(void) { B.batt = lte_busy(&LT) ? 3350 : 4050; }   /* LTE 가 켜져 있는 동안 700 mV 꺼지는 약한 셀 */

/* LoRa 로 나간 포트 9 기록 가운데 종류 kind 인 것의 수. 마지막 것을 *last 에 */
static int ev_kind_n(uint8_t kind, report_event_t *last)
{
    int n = 0;
    for (int i = 0; i < ev_n && i < EV_CAP; i++) {
        report_event_t e;
        if (ev_of_hex(ev_hex[i], &e) && e.kind == kind) {
            n++;
            if (last != NULL) {
                *last = e;
            }
        }
    }
    return n;
}

static void test_batt_gone(void)
{
    printf("배터리 없음 의심 (12/2): 건강한 배터리 — LoRa 송신 · LTE 켜짐에 꺼져도 기록 없음\n");
    chip_new();
    fresh();
    memset(&B, 0, sizeof(B));
    fake_lte_new(&FL, &B.now);
    lte_io_t lio;
    fake_lte_io(&FL, &lio);
    lte_init(&LT, &lio);
    B.now = 1794819600u + 5u;
    B.time_ok = true;
    B.sensors_ok = true;
    B.batt = 3800;
    idle_gas();
    boot();
    app_set_keys(&A, DEV_EUI, APP_EUI, APP_KEY);
    ev_join();
    ev_n = p1_n = lte9_n = 0;
    run_cap(4 * 60, false);
    ev_n = 0;                                       /* 12/17: 켤 때 영점 기록(종류 10) 하나가 이 사이에 나감 — 아래는 그 뒤부터 셈 (evt_made 1) */
    {
        /* 매분 송신에 걸려 250 mV 씩 오르내림 (실제 기록은 20 mV 안 — 넉넉히 잡음) */
        for (int i = 0; i < 20; i++) {
            B.batt = (i % 2) ? 3550 : 3800;
            run_cap(60, false);
        }
        ok("20분 동안 250 mV 오르내림 → 의심 없음 · 포트 9 기록 없음", !A.gone_on && A.gone_sets == 0u && ev_n == 0 && A.evt_made == 1u);
        /* LTE 를 켜 둔 3분 동안 3.35 V 까지 700 mV 꺼졌다가 끄면 돌아옴 — 켜짐 · 꺼짐이 바뀐 사이는 안 견줌 */
        FL.body_cb = ev_srv;
        FL.body_ctx = NULL;
        ok("(LTE 보낼 곳 넣기)", app_set_lte_link(&A, "h.example.com", "/lte/tok"));
        cap_pre = sag_with_lte;
        run_cap(2 * 60, false);
        const uint32_t m0 = A.minute_lte_sent;
        app_set_lte_keep(&A, true);
        run_cap(4 * 60, false);
        const bool was_up = lte_link_up(&LT) && A.minute_lte_sent > m0;
        app_set_lte_keep(&A, false);
        run_cap(4 * 60, false);
        cap_pre = NULL;
        report_t r;
        ok("LTE 세션(700 mV 꺼짐 · 3–4분) 한 번 → 의심 없음", was_up && !lte_busy(&LT) && !A.gone_on && A.gone_sets == 0u && ev_n == 0 &&
                                                              A.evt_made == 1u && lte9_n == 0);
        ok("1분 보고는 그대로 34 B · 셀 4050 mV", last_report(&r) && r.batt_mv == 4050u && REPORT_LEN == 34u);
    }

    printf("배터리 없이 켬 (12/2 14:45–14:56 실제 기록) → 5번째 1분 측정에서 의심 · 포트 9 종류 5\n");
    uint32_t t_set = 0;
    uint16_t seq0 = 0;
    {
        static const uint16_t MV[] = {4170, 4130, 4140, 3270, 4170, 3080, 2500, 2500, 3980, 3380, 4170};
        boot();                                     /* 배터리를 빼고 J_PV 만으로 다시 켜짐 — 판정은 처음부터 */
        ev_join();
        ok("(LTE 보낼 곳 다시 넣기)", app_set_lte_link(&A, "h.example.com", "/lte/tok"));
        B.batt = MV[0];
        run_cap(60, false);                         /* 켠 분은 1분 보고가 없음 — 다음 분 경계부터 한 번에 하나씩 잼 */
        ev_n = 0;
        seq0 = A.counter.evt_seq;
        int at = -1;
        bool off_seen = false;
        for (int i = 0; i < 11; i++) {
            B.batt = MV[i];
            const uint32_t r0 = A.reports;
            run_cap(60, false);
            if (A.reports != r0 + 1u) {
                at = -100;                          /* 한 번에 1분 보고 하나씩이어야 아래 셈이 맞음 */
            }
            if (A.gone_on && at == -1) {
                at = i;
                t_set = A.gone_unix;
            }
            off_seen = off_seen || A.batt_off;
        }
        printf("       (%d 번째 측정에서 의심 · 의심이 선 때 %lu)\n", at + 1, (unsigned long)t_set);
        ok("5번째 측정(켠 뒤 5–6분)에서 의심 · 한 번만 섬", at == 4 && A.gone_on && A.gone_sets == 1u && A.gone_clears == 0u);
        report_event_t e;
        ok("LoRa 포트 9 로 종류 5 하나 · 시작 = 의심이 선 때 · 길이 0 · 부피 칸 없음(NAN)",
           ev_kind_n(REPORT_EV_BATT_GONE, &e) == 1 && e.seq == seq0 && e.start_s == t_set && e.dur_s == 0u && isnan(e.nm3) && isnan(e.m3));
        ring_rec_t rec;
        report_event_t er;
        ok("링에 포트 9 · 20 B · '보냄'", ring_ev(seq0, &rec, &er) && rec.len == 20u && rec.sent && er.kind == REPORT_EV_BATT_GONE);
        ok("셀이 낮게 읽힌 분엔 전처럼 보내기 쉼(BATT_OFF)도 걸렸다가 풀림 — 그대로 둠", off_seen && !A.batt_off);
        ok("로그로 알림", A.evt_made == 1u);
    }

    printf("의심이 이어지면 10분마다 다시 (시작 그대로 · 길이만 늘어남) — LTE 보고 연결로도 같은 줄\n");
    {
        lte9_n = 0;
        app_set_lte_keep(&A, true);
        for (int i = 0; i < 22; i++) {
            B.batt = (i % 2) ? 4170 : 3400;         /* 3.25 V 위라 보내기는 안 쉼 */
            run_cap(60, false);
        }
        report_event_t e;
        const int n5 = ev_kind_n(REPORT_EV_BATT_GONE, &e);
        printf("       (LoRa 종류 5: %d개 · 마지막 길이 %lu s · LTE 줄 %d)\n", n5, (unsigned long)e.dur_s, lte9_n);
        ok("LoRa 로 종류 5 가 3개 (처음 + 10분 · 20분)", n5 == 3 && A.gone_on && A.gone_sets == 1u);
        ok("마지막 것: 시작 그대로 · 길이 20분 (±30 s) · 순번 이어짐", e.start_s == t_set && e.dur_s >= 1170u && e.dur_s <= 1230u &&
                                                                       e.seq == (uint16_t)(seq0 + 2u));
        report_event_t el;
        ok("LTE 로도 한 줄씩 (연결이 열린 뒤 만든 것) · LoRa 와 같은 바이트", lte_link_up(&LT) && lte9_n >= 1 && ev_of_hex(lte9_last, &el) &&
                                                                              el.kind == REPORT_EV_BATT_GONE && el.start_s == t_set &&
                                                                              el.seq == e.seq && el.dur_s == e.dur_s);
    }

    printf("배터리를 다시 꽂음 → 잔잔한 분 10번 뒤 저절로 풀림 · 종류 6 한 번\n");
    {
        const int l0 = lte9_n;
        B.batt = 3700;
        int n = 0;
        while (A.gone_on && n < 20) {
            run_cap(60, false);
            n++;
        }
        const uint32_t t_clear = B.now;
        run_cap(60, false);
        report_event_t e;
        printf("       (꽂은 뒤 %d 분에 풀림)\n", n);
        ok("11분 안에 풀림 (꽂은 분은 뜀이라 안 셈)", !A.gone_on && n >= 10 && n <= 11 && A.gone_clears == 1u);
        ok("LoRa 포트 9 종류 6 하나 · 시작 = 의심이 선 때 · 끝 = 풀린 때", ev_kind_n(REPORT_EV_BATT_BACK, &e) == 1 && e.start_s == t_set &&
                                                                           e.start_s + e.dur_s <= t_clear && e.start_s + e.dur_s + 70u > t_clear &&
                                                                           e.seq == (uint16_t)(A.counter.evt_seq - 1u));
        report_event_t el;
        /* 풀리기 전 10분 사이에 종류 5 가 한 번 더 나갈 수 있음 — 마지막 줄이 종류 6 */
        ok("LTE 로도 종류 6 한 줄 (마지막 줄)", lte9_n > l0 && lte9_n <= l0 + 2 && ev_of_hex(lte9_last, &el) &&
                                               el.kind == REPORT_EV_BATT_BACK && el.seq == e.seq && el.dur_s == e.dur_s);
        const int n5 = ev_kind_n(REPORT_EV_BATT_GONE, NULL);
        const uint32_t made = A.evt_made;
        run_cap(25 * 60, false);
        ok("그 뒤 25분 잔잔 → 더 안 냄 (다시 내기도 멈춤)", A.evt_made == made && ev_kind_n(REPORT_EV_BATT_GONE, NULL) == n5 &&
                                                            ev_kind_n(REPORT_EV_BATT_BACK, NULL) == 1 && !A.gone_on);
        app_set_lte_keep(&A, false);
        run_cap(90, false);
        FL.body_cb = NULL;
        const uint16_t es = A.counter.evt_seq;
        boot();
        ok("다시 켜도 이벤트 순번 이어짐 (링 끝이 종류 6 이어도) · 의심은 처음부터", A.counter.evt_seq == es && !A.gone_on && !A.gone.gone);
        ev_join();
    }
}

/* ---------- 받은 순번 알림 · 7일 다시 보내기 · LTE 한 시간 묶음 (12/1) ---------- */
#define SQ_MAX 8192
typedef struct {
    uint16_t seq[SQ_MAX];       /* LoRa 로 나간 1분 보고 순번 (나간 차례) */
    bool rs[SQ_MAX];            /* '다시 보냄' 비트 */
    uint32_t t[SQ_MAX];
    int n;
    int tx_fail;                /* 1 = 송신 실패로 답함 */
    int port2;                  /* LoRa 포트 2 (LTE 결과) 송신 수 */
    bool lte_seen_on;           /* 가짜 LTE 모듈이 켜진 적 있음 */
    int lc, joins;              /* AT+LINKCHECK=1 · AT+JOIN 보낸 수 (12/3) */
    bool lc_answer, auto_join;  /* 링크 확인에 성공 답 · 가입 명령에 JOINED 답 */
} sq_t;
static sq_t SQ;

/* 가짜 서버: LoRa(송신 끝) · LTE 줄로 받은 1분 보고 순번을 적고 대답 본문에 "A,<S>,<CRC>" */
typedef struct {
    uint8_t got[65536 / 8];
    uint16_t base, next;        /* 처음 기대하는 순번 · 아직 못 받은 가장 작은 순번 */
    bool lora_lost;             /* LoRa 는 송신 끝인데 서버엔 안 닿음 */
    bool ack_on, bad_crc;
    uint16_t lte_seq[SQ_MAX];   /* LTE 로 받은 순번 (온 차례) */
    int lte_n, posts, max_lines, other;
    int p9;                     /* LTE 로 받은 포트 9(이벤트) 줄 */
    uint32_t t_line;            /* 0 이 아니면 대답에 서버 시각 "T,…" 도 실음 (12/15) */
    bool t_bad;                 /* T 줄 CRC 를 틀리게 */
} srv2_t;
static srv2_t S2;
static bool s2_active;

static void s2_got(uint16_t q)
{
    S2.got[q >> 3] = (uint8_t)(S2.got[q >> 3] | (1u << (q & 7u)));
    while ((S2.got[S2.next >> 3] >> (S2.next & 7u)) & 1u) {
        S2.next++;
    }
}

static int s2_reply(void *ctx, const char *req, char *out, int cap)
{
    (void)ctx;
    int lines = 0;
    S2.posts++;
    for (const char *p = req; *p != '\0';) {
        const char *e = strchr(p, '\n');
        const size_t len = e != NULL ? (size_t)(e - p) : strlen(p);
        if (len >= 25u && strncmp(p, "AC1F09FFFE0A1B2C,1,", 19) == 0) {
            const uint16_t q = (uint16_t)(hex1(p[21]) << 12 | hex1(p[22]) << 8 | hex1(p[23]) << 4 | hex1(p[24]));
            if (S2.lte_n < SQ_MAX) {
                S2.lte_seq[S2.lte_n++] = q;
            }
            s2_got(q);
            lines++;
        } else if (len > 0u) {
            S2.other++;
            if (strncmp(p, "AC1F09FFFE0A1B2C,9,", 19) == 0) {
                S2.p9++;
            }
        }
        if (e == NULL) {
            break;
        }
        p = e + 1;
    }
    if (lines > S2.max_lines) {
        S2.max_lines = lines;
    }
    int n;
    if (!S2.ack_on || S2.next == S2.base) {
        n = snprintf(out, (size_t)cap, "ok\n");
    } else {
        const uint16_t a = (uint16_t)(S2.next - 1u);
        const uint8_t b[2] = {(uint8_t)(a >> 8), (uint8_t)a};
        n = snprintf(out, (size_t)cap, "A,%04X,%04X\n", (unsigned)a, (unsigned)(ota_crc16(b, 2) ^ (S2.bad_crc ? 1u : 0u)));
    }
    if (S2.t_line != 0u && n > 0 && n < cap) {
        const uint32_t t = S2.t_line;
        const uint8_t b[4] = {(uint8_t)(t >> 24), (uint8_t)(t >> 16), (uint8_t)(t >> 8), (uint8_t)t};
        n += snprintf(out + n, (size_t)(cap - n), "T,%08X,%04X\n", (unsigned)t, (unsigned)(ota_crc16(b, 4) ^ (S2.t_bad ? 1u : 0u)));
    }
    return n;
}

static void sq_tick(void)
{
    const uint32_t ms = app_step(&A);
    const bool fail = SQ.tx_fail != 0;
    if (R.tx_pending) {
        push(&F, fail ? "+EVT:SEND_CONFIRMED_FAILED\r\n" : "+EVT:TX_DONE\r\n");
    }
    for (int i = 0; i < F.nlog; i++) {
        const char *l = F.log[i];
        if (strncmp(l, "AT+SEND=2:", 10) == 0) {
            SQ.port2++;
        }
        if (strcmp(l, "AT+LINKCHECK=1") == 0) {
            SQ.lc++;
            if (SQ.lc_answer) {
                push(&F, "+EVT:LINKCHECK:0,20,1,-60,8\r\n");
            }
        }
        if (strncmp(l, "AT+JOIN=", 8) == 0) {
            SQ.joins++;
            if (SQ.auto_join) {
                push(&F, "+EVT:JOINED\r\n");
                F.joined = true;
            }
        }
        if (strncmp(l, "AT+SEND=1:", 10) != 0 || strlen(l) < 10u + 48u) {
            continue;
        }
        const char *h = l + 10;
        const uint16_t q = (uint16_t)(hex1(h[2]) << 12 | hex1(h[3]) << 8 | hex1(h[4]) << 4 | hex1(h[5]));
        if (SQ.n < SQ_MAX) {
            SQ.seq[SQ.n] = q;
            SQ.rs[SQ.n] = (hex1(h[45]) & 0x2) != 0;      /* 바이트 22 비트 1 = REPORT_F_RESENT */
            SQ.t[SQ.n] = B.now;
            SQ.n++;
        }
        if (s2_active && !fail && !S2.lora_lost) {
            s2_got(q);
        }
    }
    F.nlog = 0;
    if (FL.on) {
        SQ.lte_seen_on = true;
    }
    B.now += ms / 1000u;
    F.clock += ms;
}
static void sq_run(uint32_t secs)
{
    const uint32_t end = B.now + secs;
    while (B.now < end) {
        sq_tick();
    }
}
/* i0 번째 송신부터: 다시 보낸 것 수 */
static int sq_resent_since(int i0)
{
    int n = 0;
    for (int i = i0; i < SQ.n; i++) {
        n += SQ.rs[i];
    }
    return n;
}
static int sq_count(int i0, uint16_t q, bool resent)
{
    int n = 0;
    for (int i = i0; i < SQ.n; i++) {
        n += SQ.seq[i] == q && SQ.rs[i] == resent;
    }
    return n;
}
/* 08 SS SS 를 LoRa 내려받기로 (모듈 줄 그대로) */
static void lora_ack(uint16_t s)
{
    char m[64];
    snprintf(m, sizeof(m), "+EVT:RX_1:-70:8:UNICAST:10:08%04X\r\n", (unsigned)s);
    push(&F, m);
}
/* 새 칩 · 새 모듈로 켜고 가입까지 */
static void sq_boot(void)
{
    chip_new();
    fresh();
    fake_lte_new(&FL, &B.now);
    lte_io_t lio;
    fake_lte_io(&FL, &lio);
    lte_init(&LT, &lio);
    idle_gas();
    B.batt = 3700;
    B.sensors_ok = true;
    boot();
    (void)app_set_keys(&A, DEV_EUI, APP_EUI, APP_KEY);
    (void)app_lora_start(&A);
    push(&F, "+EVT:JOINED\r\n");
    F.joined = true;
    memset(&SQ, 0, sizeof(SQ));
}

/* S2 가짜 서버 + LTE 한 시간 묶음 켜기 (sq_boot 뒤) */
static void s2_hourly(void)
{
    memset(&S2, 0, sizeof(S2));
    S2.base = S2.next = A.counter.report_seq;
    S2.ack_on = true;
    s2_active = true;
    (void)app_set_lte_link(&A, "h.example.com", "/lte/tok");
    app_set_lte_hourly(&A, true);
    FL.body_cb = s2_reply;
    FL.body_ctx = &S2;
}
static void s2_off(void)
{
    s2_active = false;
    FL.body_cb = NULL;
}
static void ack_dl(uint16_t s)
{
    const uint8_t d[3] = {APP_CFG_ACK, (uint8_t)(s >> 8), (uint8_t)s};
    (void)app_downlink(&A, APP_CFG_PORT, d, 3);
}

/* 12/1 검수 c-1 · c-3 · c-4 · 작은 것(시계 맞춤) */
static void test_ack_fix(void)
{
    printf("안 보낸 기록은 S 이하여도 한 번은 보냄 (12/1 검수 c-1)\n");
    {
        sq_boot();
        sq_run(5 * 60);
        const uint16_t sent_hi = (uint16_t)(A.counter.report_seq - 1u);
        SQ.tx_fail = 1;                     /* LoRa 30분 실패 → '보냄' 표시 없는 기록 30개쯤 */
        const int f0 = SQ.n;
        sq_run(30 * 60);
        const uint16_t top = (uint16_t)(A.counter.report_seq - 1u);
        ack_dl(top);                        /* 서버가 그보다 새 순번부터 세기 시작 → S 가 다 덮음 */
        SQ.tx_fail = 0;
        A.rs_hour_s = A.up_s;
        A.rs_hour_n = 0u;
        const int i0 = SQ.n;
        sq_run(2 * 3600);
        int miss = 0, nfail = 0;
        for (uint16_t q = (uint16_t)(sent_hi + 1u); q <= top; q++) {
            bool tried = false;
            for (int i = f0; i < i0; i++) {
                tried = tried || SQ.seq[i] == q;
            }
            if (tried) {
                nfail++;
                miss += sq_count(i0, q, true) == 0;
            }
        }
        int old_rs = 0;
        for (uint16_t q = 0; q <= sent_hi; q++) {
            old_rs += sq_count(i0, q, true);
        }
        printf("       (실패한 기록 %d · S 뒤 다시 보냄 %d · 안 나간 것 %d)\n", nfail, sq_resent_since(i0), miss);
        ok("S 가 덮어도 실패한 기록은 다 한 번씩 다시 보냄", A.rs_ackmode && nfail >= 25 && miss == 0);
        ok("송신 끝 · 받음인 기록은 다시 안 보냄", old_rs == 0);
    }

    printf("링 저장 실패한 1분 보고는 RAM 에서 LoRa 로 한 번 (12/1 검수 c-3)\n");
    {
        sq_boot();
        sq_run(3 * 60);
        const uint32_t r0 = A.reports;
        const int i0 = SQ.n;
        C.dead = true;
        for (int g = 0; g < 200 && A.reports == r0; g++) {
            sq_tick();
        }
        const uint16_t q = (uint16_t)(A.counter.report_seq - 1u);
        const bool failed = A.store_failed && A.reports == r0 + 1u;
        C.dead = false;
        sq_run(2 * 60);
        ok("(저장 실패)", failed);
        ok("그 순번이 LoRa 로 한 번 나감 (다시 보냄 비트 없이)", sq_count(i0, q, false) == 1 && sq_count(i0, q, true) == 0);
        ok("다음 기록부터는 평소대로", A.reports >= r0 + 2u && !A.store_failed && sq_count(i0, (uint16_t)(q + 1u), false) == 1);
    }

    printf("켤 때 링을 못 엶 → 링 없이 계속 (12/3 검수 10번 — 전엔 재시작만 되풀이)\n");
    {
        sq_boot();
        ring_set_dead(&RING);               /* main 이 ring_mount 실패 때 하는 것 */
        const double tot0 = A.meter.total_nm3;
        const uint16_t q0 = A.counter.report_seq;
        const int i0 = SQ.n;
        B.s.dp_raw_pa = 30.0;               /* 조리 */
        sq_run(10 * 60);
        int sent = 0;
        for (uint16_t q = q0; q != A.counter.report_seq; q++) {
            sent += sq_count(i0, q, false) == 1;
        }
        printf("       (1분 보고 %u · LoRa 로 나간 것 %d)\n", (unsigned)(uint16_t)(A.counter.report_seq - q0), sent);
        ok("계량은 이어짐 (누적이 늚)", A.meter.total_nm3 > tot0);
        ok("1분 보고가 RAM 에서 LoRa 로 거의 다 나감 (10분에 9개 이상)", (uint16_t)(A.counter.report_seq - q0) >= 9u && sent >= 9);
        ok("링 함수는 플래시를 안 건드리고 실패", RING.dead && RING.next_seq == 0u && A.store_failed);
        ok("LED: 저장 실패", A.led_state == APP_LED_STORE);
        B.s.dp_raw_pa = 0.0;
        boot();                             /* 다음 켬: 플래시가 멀쩡하면 다시 엶 */
        ok("다음에 켜면 링을 다시 엶 · 누적 이어짐", !RING.dead && A.meter.total_nm3 > tot0);
    }

    printf("영영 빈 순번: S 가 6시간 멈추면 받음 없음 동작 → 다시 보냄 폭주 없음 (12/1 검수 c-3)\n");
    {
        sq_boot();
        s2_hourly();
        sq_run(2 * 3600);
        ok("(묶음 알림으로 받음 있음)", A.rs_ackmode && A.ack_ok);
        const uint16_t gap = A.counter.report_seq;
        A.counter.report_seq++;             /* 순번 하나를 건너뜀 — 어느 길로도 안 나감 */
        int lines[11], rsn[11];
        for (int h = 0; h < 11; h++) {
            const int l0 = S2.lte_n;
            const uint32_t r0 = A.resends;
            sq_run(3600);
            lines[h] = S2.lte_n - l0;
            rsn[h] = (int)(A.resends - r0);
        }
        printf("       (시간마다 LTE 줄:");
        for (int h = 0; h < 11; h++) printf(" %d", lines[h]);
        printf(" · LoRa 다시 보냄:");
        for (int h = 0; h < 11; h++) printf(" %d", rsn[h]);
        printf(" · S #%u)\n", (unsigned)A.ack_seq);
        ok("S 는 빈 순번 앞에서 멈춤", A.ack_seq == (uint16_t)(gap - 1u));
        ok("멈춘 뒤 받음 없음 동작 · 마지막 2시간 LTE 한 줄씩 · LoRa 다시 보냄 0", !A.rs_ackmode && lines[9] <= 2 && lines[10] <= 2 &&
           rsn[9] == 0 && rsn[10] == 0);
        s2_got(gap);                        /* 서버가 빈 칸을 건너뜀(7일) — S 가 다시 움직임 */
        sq_run(2 * 3600);
        ok("S 가 움직이면 다시 받음 있음", A.rs_ackmode && A.ack_seq != (uint16_t)(gap - 1u));
        s2_off();
    }

    printf("옛 상태로 돌아간 서버(뒤로 간 S)가 받음 있음을 붙잡지 않음 (12/1 검수 c-3)\n");
    {
        sq_boot();
        sq_run(10 * 60);
        ack_dl((uint16_t)(A.counter.report_seq - 1u));
        sq_run(30 * 60);
        ack_dl((uint16_t)(A.counter.report_seq - 1u));
        const uint16_t s_old = (uint16_t)(A.ack_seq - 20u);
        const uint32_t up0 = A.ack_up_s;
        ok("(받음 있음)", A.rs_ackmode);
        int rs_last = 0;
        for (int k = 0; k < 16; k++) {      /* 8시간 동안 30분마다 옛 S */
            ack_dl(s_old);
            const uint32_t r0 = A.resends;
            sq_run(30 * 60);
            if (k >= 14) rs_last += (int)(A.resends - r0);
        }
        printf("       (마지막 1시간 다시 보냄 %d · 받음 있음 %d)\n", rs_last, A.rs_ackmode);
        ok("뒤로 간 알림은 알림 시각을 안 고침", A.ack_up_s == up0);
        ok("6시간 뒤 받음 없음 동작 · 다시 보냄 0", !A.rs_ackmode && rs_last == 0);
    }

    printf("LTE 묶음이 안 보낸 이벤트 기록(포트 9)을 건너뛰지 않음 (12/1 검수 c-4)\n");
    {
        sq_boot();
        memset(&S2, 0, sizeof(S2));
        S2.base = S2.next = A.counter.report_seq;
        S2.ack_on = true;
        s2_active = true;
        sq_run(10 * 60);                    /* LoRa 로 1분 보고가 다 나감 */
        report_event_t e;
        memset(&e, 0, sizeof(e));
        e.kind = 3u;
        e.seq = 77u;
        e.start_s = B.now - 120u;
        e.dur_s = 60u;
        e.nm3 = 0.01;
        e.m3 = 0.01;
        uint8_t b[REPORT_EVENT_LEN];
        report_event_encode(&e, b);
        uint32_t eq;
        wake();
        ok("(링에 안 보낸 이벤트 기록)", ring_append_rec(&RING, APP_EVT_PORT, b, REPORT_EVENT_LEN, &eq) == RING_OK);
        SQ.tx_fail = 1;                     /* 바로 LoRa 가 죽음 — 이벤트 · 뒤 1분 보고가 다 못 나감 */
        sq_run(20 * 60);
        (void)app_set_lte_link(&A, "h.example.com", "/lte/tok");
        app_set_lte_hourly(&A, true);
        FL.body_cb = s2_reply;
        FL.body_ctx = &S2;
        sq_run(2 * 3600);
        ring_rec_t rec;
        printf("       (묶음 %lu · 포트 9 줄 %d · 1분 줄 %d)\n", (unsigned long)A.hb_sessions, S2.p9, S2.lte_n);
        ok("묶음이 이벤트 기록을 실음 · '보냄' 표시", A.hb_sessions >= 2u && S2.p9 >= 1 && t_ring_read(eq, &rec) == RING_OK && rec.sent);
        SQ.tx_fail = 0;
        s2_off();
    }

    printf("시계를 뒤로 맞추면 이벤트 다시 보내기 시각도 옮김 (12/1 검수 c 작은 것)\n");
    {
        sq_boot();
        sq_run(5 * 60);
        const uint32_t real = B.now - 2u * 3600u;
        lp_civil_t c;
        lp_civil_from_unix(real, &c);
        snprintf(F.ltime, sizeof(F.ltime), "%02uh%02um%02us on %02u/%02u/%04u", c.hour, c.min, c.sec, c.month, c.day, c.year);
        A.time_synced = false;
        A.timereq_on = false;
        const uint32_t sy0 = A.time_syncs;
        for (int g = 0; g < 20000 && A.time_syncs == sy0; g++) {
            sq_tick();
        }
        const int32_t left = (int32_t)(A.next_evt_s - B.now);
        printf("       (맞춘 뒤 다음 이벤트 살핌까지 %ld s)\n", (long)left);
        ok("시계 2시간 뒤로 → 이벤트 살핌은 60 s 안", A.time_syncs == sy0 + 1u && B.now < real + 600u && left <= (int32_t)APP_EVT_GAP_S);
    }
}

/* ---------- LoRa 세션 잃음 · 시각 맞춤 꼬임 (12/3 검수 3 · 4번) ---------- */
/* 12/3 검수 b: 망 검색을 LTE 만으로 못 맞춤 → 간격을 늘려 다시 · LED · 로그 · 맞추면 처음으로 */
static void test_lte_mode_fail(void)
{
    printf("LTE 만 설정 실패: 다시 켜는 간격을 30분부터 두 배씩 · LED 빨강 1번 · 맞추면 처음으로 (12/3 검수 b-1 · 2 · 4)\n");
    {
        sq_boot();
        B.mode_set_logs = B.mode_fail_logs = 0;
        FL.scan_reject = true;                  /* nwscanmode 쓰기를 모듈이 거절 */
        ok("LTE 보낼 곳", app_set_lte_link(&A, "h.example.com", "/lte/tok"));
        app_set_lte_keep(&A, true);             /* 보고 연결을 늘 열어 두는 판 (LTE_MINUTE) — 전엔 5분마다 다시 켰음 */
        const uint32_t st0 = A.lte_link_starts;
        const int p20 = SQ.port2;
        sq_run(3 * 3600);
        printf("       (3시간: 켬 %lu번 · 실패 이어짐 %u · 로그 %d · 포트 2 %d)\n", (unsigned long)(A.lte_link_starts - st0),
               (unsigned)A.lte_mode_fails, B.mode_fail_logs, SQ.port2 - p20);
        ok("3시간에 3번만 켬 (0 · 30 · 90분 — 5분마다면 36번)", A.lte_link_starts - st0 == 3u && A.lte_mode_fails == 3u);
        ok("실패마다 로그 한 줄 · 결과 코드 10 을 LoRa 포트 2 로 올림", B.mode_fail_logs == 3 && SQ.port2 - p20 == 3 &&
           A.lte_last.code == LTE_R_NO_LTE_ONLY);
        ok("LED: 가입 · 송신은 정상이어도 빨강 1번 (통신)", A.led_state == APP_LED_LORA);
        ok("그동안 TLS 를 한 번도 안 엶 · 모듈 꺼짐", !FL.tls_open && !FL.on && FL.cereg_cmds == 0);
        /* 모듈이 받아들이게 되면(다음 시도는 90 + 120 = 210분) → 맞추고 연결 · 처음으로 */
        FL.scan_reject = false;
        for (int g = 0; g < 4 * 3600 && !lte_link_up(&LT); g++) {
            sq_tick();
        }
        sq_run(20);
        ok("다음 시도에 LTE 만으로 바꿔 쓰고 연결 열림", lte_link_up(&LT) && FL.scan_mode == 3u);
        ok("실패 셈 처음으로 · LED 초록", A.lte_mode_fails == 0u && A.led_state == APP_LED_OK);
        ok("'바꿔 씀' 로그가 연결이 열릴 때 바로 한 번 (열어 두는 판에서도 보임)", B.mode_set_logs == 1);
        app_set_lte_keep(&A, false);
        sq_run(120);
    }
    printf("LTE 만 설정 실패: 한 시간 묶음도 기다리는 동안 건너뜀\n");
    {
        sq_boot();
        s2_hourly();
        FL.scan_reject = true;
        sq_run(6 * 3600);
        printf("       (6시간: 묶음 %lu · 건너뜀 %lu · 실패 이어짐 %u)\n", (unsigned long)A.hb_sessions, (unsigned long)A.hb_skips,
               (unsigned)A.lte_mode_fails);
        ok("기다리는 동안은 묶음을 안 켬 (6시간에 6번 아님)", A.hb_skips >= 1u && A.hb_sessions < 6u && A.lte_mode_fails >= 2u);
        ok("모듈 꺼짐 · TLS 안 엶", !FL.on && !FL.tls_open);
        s2_off();
    }
}

static void test_rejoin_timesync(void)
{
    printf("LoRa: 망이 48시간 답 안 하면 다시 가입 (12/3 검수 3번)\n");
    {
        sq_boot();
        SQ.auto_join = true;
        sq_run(3600);
        ok("(켤 때 가입됨 · 링크 확인 아직 안 함)", R.joined && SQ.lc == 0);
        const int jb = SQ.joins;
        SQ.lc_answer = true;                /* 살아 있는 세션: 링크 확인에 답이 옴 */
        sq_run(72u * 3600u);
        printf("       (72시간 · 링크 확인 %d번 · 그 사이 가입 %d번)\n", SQ.lc, SQ.joins - jb);
        ok("6시간마다 링크 확인 · 답이 오면 다시 가입 안 함", SQ.lc >= 11 && SQ.lc <= 13 && A.rejoins == 0u && SQ.joins == jb);
        SQ.lc_answer = false;               /* 망 쪽 세션이 사라짐: 송신은 TX_DONE 그대로, 답은 안 옴 */
        const int j0 = SQ.joins;
        sq_run(47u * 3600u);
        ok("47시간까지는 그대로", A.rejoins == 0u && SQ.joins == j0);
        sq_run(8u * 3600u);
        ok("48시간 답 없으면 다시 가입 한 번", A.rejoins == 1u && SQ.joins == j0 + 1 && R.joined);
        const int n0 = SQ.n;
        sq_run(3600);
        ok("다시 가입한 뒤 1분 보고가 이어서 나감", SQ.n >= n0 + 55);
        SQ.lc_answer = true;
        sq_run(60u * 3600u);
        ok("다시 답이 오면 더는 가입 안 함", A.rejoins == 1u);
    }

    printf("시각 맞춤 꼬임 (12/3 검수 4번)\n");
    {
        sq_boot();
        SQ.auto_join = true;
        sq_run(10 * 60);
        /* (가) 시각 요청을 건 뒤 답 전에 모듈만 리셋 → 다시 가입: 요청이 다시 걸려야 함 */
        A.timereq_on = true;
        A.time_synced = false;
        R.joined = false;
        A.next_join_s = B.now;
        sq_run(5 * 60);
        ok("다시 가입하면 시각 요청을 다시 걺 (AT+TIMEREQ=1)", R.joined && val_of(&F, "AT+TIMEREQ") != NULL &&
                                                               strcmp(val_of(&F, "AT+TIMEREQ"), "1") == 0 && A.timereq_on);
        /* (나) 망 시각은 받았는데 RTC 쓰기 실패 → 맞춘 것으로 치지 않고 다시 해 봄 */
        const uint32_t real = B.now + 3600u;
        lp_civil_t c;
        lp_civil_from_unix(real, &c);
        snprintf(F.ltime, sizeof(F.ltime), "%02uh%02um%02us on %02u/%02u/%04u", c.hour, c.min, c.sec, c.month, c.day, c.year);
        B.set_time_fail = true;
        sq_run(5 * 60);
        ok("RTC 쓰기 실패면 '맞춤'으로 안 침 · 시계 그대로", !A.time_synced && B.now < real);
        B.set_time_fail = false;
        sq_run(5 * 60);
        ok("쓰기가 되면 다음 송신 뒤 맞춤", A.time_synced && B.now >= real);
    }
}

/* 서버 대답의 "T," 줄로 시계 맞춤 — LoRa 시각 없이 (12/15) */
static void test_lte_timesync(void)
{
    printf("LTE 대답 T 줄로 시계 맞춤 (12/15)\n");
    sq_boot();
    s2_hourly();
    A.time_synced = false;
    S2.t_line = B.now + 7200u;
    S2.t_bad = true;
    sq_run(8 * 60);
    ok("CRC 틀린 T 줄은 버림 · 시계 그대로", A.hb_sessions == 1u && !A.time_synced && B.now < S2.t_line);
    S2.t_bad = false;
    S2.t_line = B.now + 3600u;
    const uint32_t want = S2.t_line;
    for (int g = 0; g < 4000 && !A.time_synced; g++) {
        sq_tick();
    }
    ok("다음 묶음 대답의 T 줄로 맞춤 (2시간 안 기다리고 바로 · 받은 뒤 흐른 초 더함)", A.time_synced && B.now >= want && B.now < want + 120u &&
       A.last_minute == B.now / 60u);
    S2.t_line = 1700000000u;   /* 2023 — 2026 앞 값 */
    /* 12/17: 맞추자마자 시계 맞춤 기록(종류 12) 줄이 LTE 로 나가고, 그 대답은 위에서 t_line 을 바꾸기 앞에 이미 만들어져 옛(맞는) T 줄을 한 번 더 실음 —
     * 그 대답이 지나간 뒤부터 '2026 앞 시각' 을 봄 (전엔 맞춘 걸음에 나가는 줄이 없었음) */
    sq_run(30);
    A.time_synced = false;
    const uint32_t before = B.now;
    sq_run(61 * 60);
    ok("2026 년 앞 시각은 안 받음", !A.time_synced && B.now >= before);
    S2.t_line = 0u;
    s2_off();
}

/* ---------- 원격 갱신 상태: OTA 끈 판 · 닿을 때까지 다시 올림 · 되돌린 판 거절 · 버린 표식 (12/1 검수 c-6 · 7 · 9 · 진단) ---------- */
/* LoRa 송신마다: 포트 7 이면 fail_ota 대로 실패 · 아니면 송신 끝 */
static void otc_tick(bool fail_ota)
{
    const bool ota_live = A.tx_live && A.tx_is_ota && R.tx_pending;
    if (ota_live) {
        push(&F, fail_ota ? "+EVT:SEND_CONFIRMED_FAILED\r\n" : "+EVT:TX_DONE\r\n");
    }
    ota_tick(!ota_live);
}

static void test_ota_c(void)
{
    const uint32_t RUN = 0x6B0E5000u, NEW = 0x6B0E6000u;
    printf("원격 갱신 상태 (12/1 검수 c): 새 계량기 · OTA 를 끈 빌드 · 1분 보고용 LTE 연결 열어 둠\n");
    chip_new();
    fresh();
    memset(&B, 0, sizeof(B));
    fake_lte_new(&FL, &B.now);
    lte_io_t lio;
    fake_lte_io(&FL, &lio);
    lte_init(&LT, &lio);
    B.now = 1794819600u + 5u;
    B.time_ok = true;
    B.sensors_ok = true;
    B.batt = 3800;
    idle_gas();
    boot();
    app_set_keys(&A, DEV_EUI, APP_EUI, APP_KEY);
    ev_join();
    srv_new(100, NEW, 2);
    (void)app_set_lte_link(&A, "h.example.com", "/lte/tok");
    FL.body_cb = srv_reply;
    FL.body_ctx = &SV;
    app_set_fw_version(&A, RUN);
    app_set_lte_keep(&A, true);
    lora7_n = 0;
    ota_run(120);
    ok("(ota 없음 · LTE 연결 열림)", A.ota == NULL && lte_link_up(&LT));

    /* c-6: OTA 를 끈 판도 보드 알림을 LTE 로 · 지금 판 = FW_VERSION */
    app_ota_note(&A, APP_OTA_ST_CONFIRMED, RUN);
    ota_run(30);
    ok("c-6 OTA 끈 판: 확정(7)이 LTE 로 감 · 지금 판 칸 = 판 번호 (전엔 0 이라 서버가 확정으로 안 침)",
       srv_has(st_hex(RUN, 7, 0, 0, RUN)) == 1 && !A.ota_lte_pending);
    ok("c-6 LoRa 로도 같은 바이트", lora7_has(st_hex(RUN, 7, 0, 0, RUN)) == 1 && !A.ota_lora_pending);

    /* 진단: 켤 때 표식을 버림 → 상태 9 (까닭 13 · 비트: 은행 바뀜 · 시험 상태 · 켠 횟수 1) */
    app_ota_mark_dropped(&A, APP_OTA_E_MK_SWAP, 0x4F540101u, NEW, true);
    ota_run(30);
    ok("진단: 버린 표식(BKP4R 4F540101 · 은행 바뀜)을 상태 9 · 까닭 13 · 비트 91 로 LTE · LoRa 한 번씩",
       srv_has(st_hex(NEW, 9, 13, 0x91, RUN)) == 1 && lora7_has(st_hex(NEW, 9, 13, 0x91, RUN)) == 1);

    /* c-7 LTE: 확정을 올릴 때 서버가 죽어 터널이 502 (12/1 15:24–15:36 처럼 12분) */
    {
        const char *h7 = st_hex(NEW, 7, 0, 0, RUN);
        SV.down = true;
        FL.http_status = 502;
        app_ota_note(&A, APP_OTA_ST_CONFIRMED, NEW);
        ota_run(12 * 60);
        printf("       (죽은 12분: 실은 횟수 %u · 터널까지 간 상태 줄 %d)\n", (unsigned)A.ota_lte_tries, SV.down_st);
        ok("c-7 502 동안: 서버엔 0개 · 아직 올릴 것으로 남음 · 간격을 두고 다시 실음", srv_has(h7) == 0 && A.ota_lte_pending &&
           A.ota_lte_tries >= 2u && A.ota_lte_tries <= 6u);
        SV.down = false;
        FL.http_status = 200;
        ota_run(15 * 60);
        ok("c-7 서버가 돌아온 뒤 15분 안에 상태 7 이 닿음 → 그만 올림 (전엔 0개)", srv_has(h7) >= 1 && !A.ota_lte_pending);
        const int n7 = srv_has(h7);
        ota_run(30 * 60);
        ok("c-7 닿은 뒤엔 더 안 올림", srv_has(h7) == n7);

        SV.down = true;
        FL.http_status = 502;
        SV.down_st = 0;
        app_ota_note(&A, APP_OTA_ST_TRIAL, NEW);
        for (int g = 0; g < 20000 && A.ota_lte_pending; g++) {
            ota_tick(true);
        }
        printf("       (서버가 끝내 안 살아남: 실은 횟수 %u · 터널까지 간 줄 %d)\n", (unsigned)A.ota_lte_tries, SV.down_st);
        ok("c-7 끝내 안 닿으면 24번 실어 보고 그만둠", !A.ota_lte_pending && A.ota_lte_tries == APP_OTA_ST_LTE_TRIES &&
           SV.down_st >= 20 && SV.down_st <= (int)APP_OTA_ST_LTE_TRIES);
        SV.down = false;
        FL.http_status = 200;
    }

    /* c-7 LoRa: 송신 끝을 못 받음 → 다시 */
    {
        lora7_n = 0;
        const char *h8 = st_hex(NEW, 8, 0, 0, RUN);
        app_ota_note(&A, APP_OTA_ST_ROLLED, NEW);
        bool failed = false;                        /* 첫 송신만 실패 */
        for (int g = 0; g < 300 && lora7_has(h8) < 2; g++) {
            const bool live = A.tx_live && A.tx_is_ota && R.tx_pending;
            otc_tick(!failed);
            failed = failed || live;
        }
        ota_run(60);
        ok("c-7 LoRa 송신 실패 → 다음 차례에 다시 보냄 · 송신 끝이면 끝 (전엔 한 번뿐)", lora7_has(h8) == 2 && !A.ota_lora_pending);
        lora7_n = 0;
        const char *h6 = st_hex(NEW, 6, 0, 0, RUN);
        app_ota_note(&A, APP_OTA_ST_TRIAL, NEW);
        for (int g = 0; g < 3000; g++) {
            otc_tick(true);
        }
        ok("c-7 LoRa 가 계속 실패하면 5번 보내 보고 그만둠", lora7_has(h6) == (int)APP_OTA_ST_LORA_TRIES && !A.ota_lora_pending);
    }

    /* c-9: 되돌린 판을 또 알리면 거절 */
    {
        memset(&OF, 0, sizeof(OF));
        OF.sig_ok = true;
        ota_init(&OT, &OTA_OPS, 2, RUN);
        ota_refuse(&OT, NEW);
        app_set_ota(&A, &OT);
        lora7_n = 0;
        uint8_t cmd[9];
        ota_offer(cmd, NEW, SV.size, 2);
        ok("c-9 되돌린 판(BKP5R)을 또 알림 → 안 받음 · 지우지도 않음", app_downlink(&A, APP_CFG_PORT, cmd, 9) && OT.state == OTA_IDLE && OF.erases == 0);
        ota_run(60);
        ok("c-9 상태 5 · 까닭 12(방금 되돌린 판)를 LoRa · LTE 로", lora7_has(st_hex(NEW, 5, 12, 0, RUN)) == 1 &&
           srv_has(st_hex(NEW, 5, 12, 0, RUN)) == 1);
        ota_offer(cmd, NEW + 0x100u, SV.size, 2);
        ok("c-9 더 새 판은 받음", app_downlink(&A, APP_CFG_PORT, cmd, 9) && ota_active(&OT));
        ota_abort(&OT, OTA_E_ABORT);
        ota_run(60);
    }
    app_set_lte_keep(&A, false);
    ota_run(90);
    ok("(LTE 닫고 끔)", !lte_busy(&LT) && !FL.on);
    FL.body_cb = NULL;
}

/* ---------- LTE 한 시간 묶음을 UDP 길로 (12/7) ---------- */
static void test_udp_hourly(void)
{
    printf("LTE 한 시간 묶음을 UDP 로 (12/7): 같은 묶음 · 받음 알림이 암호화 · 서명한 패킷으로\n");
    uint8_t key[32];
    for (int i = 0; i < 32; i++) {
        key[i] = (uint8_t)(0x5A ^ (i * 11));
    }
    sq_boot();
    memset(&S2, 0, sizeof(S2));
    S2.base = S2.next = A.counter.report_seq;
    S2.ack_on = true;
    s2_active = true;
    gmudp_derive(key, &FL.udp_keys);
    ok("UDP 보낼 곳 넣기 (HTTPS 주소 없이) · 기본은 두 길", app_set_lte_udp(&A, "udp.example.com", 8092, key) && A.lte_link_set && LT.udp &&
       A.live_paths == 3u && memcmp(LT.udp_eui, DEV_EUI, 8) == 0);
    ok("이상한 값은 거절", !app_set_lte_udp(&A, "", 8092, key) && !app_set_lte_udp(&A, "udp.example.com", 0, key));
    app_set_lte_hourly(&A, true);
    FL.body_cb = s2_reply;
    FL.body_ctx = &S2;
    sq_run(8 * 60);
    ok("켠 뒤 5분에 첫 묶음: 한 줄 · UDP 소켓으로 (TLS 명령 없음) · 대답 받고 닫고 끔", A.hb_sessions == 1u && A.hb_sent == 1u && S2.lte_n == 1 &&
       FL.udpopen_cmds == 1 && FL.sslopen_cmds == 0 && FL.sslcfg_cmds == 0 && A.hb_ok == 1u && !A.hb_on && !FL.on && !lte_busy(&LT) && SQ.port2 == 0);
    printf("       (첫 묶음: 올림 %ld B · 내림 %ld B — IP · UDP 머리 빼고)\n", FL.udp_up_bytes, FL.udp_dn_bytes);
    sq_run(60 * 60);
    ok("다음 시간: 대답 패킷의 A 줄로 받음 있음 · 다 받았으니 한 줄로 끝 · 끔", A.hb_sessions == 2u && A.ack_ok &&
       (uint16_t)(S2.next - 1u - A.ack_seq) <= 3u && A.hb_ok == 2u && A.hb_sent == 2u && !FL.on);

    /* LoRa 는 송신 끝인데 서버엔 안 닿음 → 한 시간 쌓인 것을 다음 묶음이 UDP 로 */
    S2.lora_lost = true;
    const uint16_t s_before = A.ack_seq;
    const int l0 = S2.lte_n, p0 = S2.posts, sends0 = FL.udp_sends;
    const long up0 = FL.udp_up_bytes, dn0 = FL.udp_dn_bytes;
    S2.max_lines = 0;
    for (int g = 0; g < 20000 && A.hb_sessions == 2u; g++) {
        sq_tick();
    }
    for (int g = 0; g < 600 && A.hb_on; g++) {
        sq_tick();
    }
    const uint16_t top = (uint16_t)(A.counter.report_seq - 1u);
    sq_run(60);
    bool inorder = S2.lte_n > l0 + 2 && S2.lte_seq[l0] == (uint16_t)(s_before + 1u);
    for (int i = l0 + 1; i < S2.lte_n; i++) {
        const uint16_t d = (uint16_t)(S2.lte_seq[i] - S2.lte_seq[i - 1]);
        inorder = inorder && d >= 1u && d < 0x8000u && (i == l0 + 1 || d == 1u);
    }
    printf("       (셋째 묶음: 줄 %d (#%u → #%u) · 패킷 %d · 한 패킷 최대 %d 줄 · 버린 줄 %lu · 걸린 %lu s)\n", S2.lte_n - l0, (unsigned)S2.lte_seq[l0],
           (unsigned)S2.lte_seq[S2.lte_n - 1], S2.posts - p0, S2.max_lines, (unsigned long)LT.link_dropped, (unsigned long)(A.hb_end_s - A.hb_start_s));
    printf("       (셋째 묶음 데이터: 올림 %ld B · 내림 %ld B · 패킷마다 IP · UDP 머리 28 B 를 더하면 %ld B)\n", FL.udp_up_bytes - up0, FL.udp_dn_bytes - dn0,
           FL.udp_up_bytes - up0 + FL.udp_dn_bytes - dn0 + 56L * (S2.posts - p0));
    ok("안 받은 것을 오래된 것부터 빠짐없이 차례로", inorder && S2.lte_seq[S2.lte_n - 1] == top);
    ok("2880 B 칸: 한 패킷에 31줄 · 60줄 남짓이 패킷 서너 개 (HTTPS 는 6줄씩 POST 열한 번) · 버린 줄 없음", S2.max_lines == 31 && S2.posts - p0 <= 4 &&
       FL.udp_sends - sends0 == S2.posts - p0 && LT.link_dropped == 0u && LT.udp_bad == 0u);
    ok("한 시간 치가 3 KB 안 (IP · UDP 머리 포함)", FL.udp_up_bytes - up0 + FL.udp_dn_bytes - dn0 + 56L * (S2.posts - p0) < 3000L);
    ok("서버가 다 받음 → A 줄로 받음 알림이 끝까지 · '보냄' 표시", A.ack_seq == top && (uint16_t)(S2.next - 1u) == top);
    ok("다 보내고 닫고 끔 · LoRa 로 안 올림", A.hb_ok == 3u && !FL.on && !lte_busy(&LT) && SQ.port2 == 0);

    /* 대답 패킷이 한 번 사라짐 → 그 묶음 안에서 다시 보내 끝냄 */
    FL.udp_lose = 1;
    const uint32_t ok0 = A.hb_ok;
    for (int g = 0; g < 20000 && A.hb_sessions == 3u; g++) {
        sq_tick();
    }
    for (int g = 0; g < 600 && A.hb_on; g++) {
        sq_tick();
    }
    const uint16_t top2 = (uint16_t)(A.counter.report_seq - 1u);
    sq_run(60);
    ok("대답 패킷이 한 번 사라져도: 다시 열어 보내 그 묶음 안에서 끝 · 받음 알림 끝까지", A.hb_sessions == 4u && A.hb_ok == ok0 + 1u && LT.link_reopens >= 1u &&
       (uint16_t)(top2 - A.ack_seq) <= 1u && !FL.on);
    s2_off();
}

/* ---------- UDP 순번 ctr 예약 (12/7 검수 막1) ---------- */
static uint32_t uc_max;         /* 지금까지 쓴 가장 큰 ctr */
static bool uc_unsaved;         /* 플래시의 예약 끝보다 큰 ctr 를 쓴 걸음이 있었음 */
static void uc_tick(void)
{
    sq_tick();
    const uint32_t c = lte_udp_ctr_last(&LT);
    if (c > uc_max) {
        uc_max = c;
    }
    if (c == A.udp_ctr_ok && A.udp_ctr_saves == 0u && LT.udp_ctr_max == c) {
        return;                 /* 시작값 그대로 (아직 한 번도 안 씀 · 예약 전 — 2차 A2) */
    }
    counter_t k;
    wake();
    if (counter_load(&NC, &k) != NVLOG_OK || k.udp_ctr < c) {
        uc_unsaved = true;
    }
    (void)w25q_sleep(&DEV);
}
static void uc_run(uint32_t secs)
{
    const uint32_t end = B.now + secs;
    while (B.now < end) {
        uc_tick();
    }
}
static uint32_t uc_saved(void)
{
    counter_t k;
    wake();
    const bool got = counter_load(&NC, &k) == NVLOG_OK;
    (void)w25q_sleep(&DEV);
    return got ? k.udp_ctr : 0u;
}
/* 플래시는 그대로 두고 MCU · LTE 모듈만 다시 켬 */
static void uc_reboot(const uint8_t key[32])
{
    fake_lte_new(&FL, &B.now);
    lte_io_t lio;
    fake_lte_io(&FL, &lio);
    lte_init(&LT, &lio);
    gmudp_derive(key, &FL.udp_keys);
    fresh();
    boot();
    (void)app_set_keys(&A, DEV_EUI, APP_EUI, APP_KEY);
    (void)app_lora_start(&A);
    push(&F, "+EVT:JOINED\r\n");
    F.joined = true;
}

static void test_udp_ctr(void)
{
    printf("UDP 순번 ctr 예약 (12/7 검수 막1): 플래시에 먼저 적은 데까지만 씀 · 다시 켜도 · RTC 가 뒤로 가도 안 되돌아감\n");
    uint8_t key[32];
    for (int i = 0; i < 32; i++) {
        key[i] = (uint8_t)(0x3C ^ (i * 7));
    }
    sq_boot();
    gmudp_derive(key, &FL.udp_keys);
    uc_max = 0u;
    uc_unsaved = false;
    B.udp_ctr_fail_logs = 0;
    const uint32_t t0 = B.now;
    ok("새 칩: 계수 기록의 예약 끝 0", A.counter.udp_ctr == 0u);
    ok("UDP 보낼 곳 넣기", app_set_lte_udp(&A, "udp.example.com", 8092, key));
    ok("시작값 = RTC 초 · 넣기만으론 저장 · 허락 안 함 (2차 A2: 보낼 때 예약)",
       lte_udp_ctr_last(&LT) == t0 && uc_saved() == 0u && LT.udp_ctr_max == t0 && A.udp_ctr_ok == t0 && A.udp_ctr_saves == 0u &&
           !A.udp_ctr_failing);
    (void)app_set_lte_link(&A, "h.example.com", "/lte/tok");
    ok("HTTPS 주소를 뒤에 넣어도 로그가 UDP 길이라고 말함 (작은 것 8) · 길은 UDP 그대로", strstr(B.last_log, "UDP 로 보냄") != NULL && LT.udp);

    /* 2차 A2: 켜기만 하고 안 보내며 여러 번 다시 켬 → 묶음을 안 태움 (ctr 가 RTC 보다 앞서 가지 않음) */
    uc_run(3 * 60);
    ok("보고 연결이 꺼져 있으면 예약 안 함 (3분 돌려도 저장 0 · 한도 그대로)", A.udp_ctr_saves == 0u && LT.udp_ctr_max == t0 && !FL.on);
    for (int i = 0; i < 5; i++) {
        uc_reboot(key);
        (void)app_set_lte_udp(&A, "udp.example.com", 8092, key);
        uc_run(30);
    }
    const uint32_t t1 = B.now;
    uc_reboot(key);
    ok("5번 다시 켜도 (보낸 것 없음) 예약 끝은 저장 안 됨 · 시작값 = 지금 RTC", A.counter.udp_ctr == 0u &&
       app_set_lte_udp(&A, "udp.example.com", 8092, key) && lte_udp_ctr_last(&LT) == t1 && A.udp_ctr_saves == 0u);
    (void)app_set_lte_link(&A, "h.example.com", "/lte/tok");

    /* 빠른 보고 5 s 를 LTE 로만 → 패킷이 잦음 */
    app_set_live_paths(&A, APP_PATH_LTE);
    app_set_live(&A, 5u);
    uc_tick();
    ok("보고 연결을 켜는 걸음엔 예약 안 함 (모듈만 켬 · 망 등록 전 — 3차 A2)",
       lte_busy(&LT) && LT.link_on && !lte_link_up(&LT) && uc_saved() == 0u && LT.udp_ctr_max == t1 && A.udp_ctr_saves == 0u);
    bool pre_ok = true, at_up = false;
    for (int g = 0; g < 120 && A.udp_ctr_saves == 0u; g++) {
        const bool up = lte_link_up(&LT), queued = LT.tx_len > LT.tx_sent;
        uc_tick();
        if (A.udp_ctr_saves != 0u) {
            at_up = up && (queued || FL.udp_sends == 1);   /* 예약한 걸음 앞에 연결이 열려 있었고 그 걸음에 보낼 줄이 있어 바로 보냄 */
        } else if (FL.udp_sends != 0 || uc_saved() != 0u) {
            pre_ok = false;
        }
    }
    ok("연결이 열리고 보낼 줄이 생긴 걸음에 한 묶음(256)을 플래시에 먼저 적고 그만큼만 허락 · 그 전엔 패킷 · 저장 없음",
       pre_ok && at_up && uc_saved() == t1 + APP_UDP_CTR_BLOCK && LT.udp_ctr_max == t1 + APP_UDP_CTR_BLOCK &&
           A.udp_ctr_ok == t1 + APP_UDP_CTR_BLOCK && A.udp_ctr_saves == 1u && lte_udp_ctr_last(&LT) <= t1 + 1u && LT.udp_ctr_blocked == 0u);
    uc_run(5 * 60);
    const int got5 = FL.udp_got;
    ok("보냄: 서버가 서명 맞는 패킷을 받음 · 한도에 막힌 걸음 없음", got5 > 30 && LT.udp_ctr_blocked == 0u && FL.udp_bad == 0);
    ok("첫 패킷 순번 = 시작값 + 1 · 쓴 순번은 늘 플래시 예약 안", uc_max > t1 && !uc_unsaved);

    /* 한 묶음(256)보다 많이 보냄 → 예약이 앞서 감 */
    for (int g = 0; g < 4 * 3600 && FL.udp_got < 2 * (int)APP_UDP_CTR_BLOCK + 50; g++) {
        uc_tick();
    }
    const uint32_t res = uc_saved();
    printf("       (패킷 %d · 쓴 ctr 시작+%lu · 예약 저장 %lu번 · 예약 끝 시작+%lu)\n", FL.udp_got, (unsigned long)(uc_max - t1),
           (unsigned long)A.udp_ctr_saves, (unsigned long)(res - t1));
    ok("묶음 두 개 넘게 보냄 · 예약 저장 3번 이상 (묶음마다 한 번)", FL.udp_got > 2 * (int)APP_UDP_CTR_BLOCK && A.udp_ctr_saves >= 3u &&
       A.udp_ctr_saves <= 4u);
    ok("쓰기 전에 늘 저장 (플래시 예약보다 큰 순번을 쓴 걸음 없음) · 한도에 막힌 걸음 없음 (틈 없이 보냄)",
       !uc_unsaved && LT.udp_ctr_blocked == 0u && FL.udp_bad == 0 && res == A.udp_ctr_ok && res >= uc_max &&
           res - uc_max <= APP_UDP_CTR_BLOCK);
    uc_run(60);   /* 1분 보고 저장(계수 통째)도 예약 끝을 그대로 남김 */
    ok("1분 누적 저장 뒤에도 예약 끝 그대로", uc_saved() == A.udp_ctr_ok && A.counter.udp_ctr == A.udp_ctr_ok);

    /* 다시 켬 + RTC 가 사흘 뒤로 (초기화 · 잘못 맞춤 흉내) */
    const uint32_t before = uc_max, res0 = uc_saved();
    B.now -= 3u * 86400u;
    uc_reboot(key);
    ok("다시 켜면 계수 기록에서 예약 끝을 읽음", A.counter.udp_ctr == res0);
    ok("UDP 보낼 곳 넣기 (다시 켠 뒤)", app_set_lte_udp(&A, "udp.example.com", 8092, key));
    ok("RTC 가 사흘 뒤로 가도 시작값 = 저장한 예약 끝 (RTC 보다 큼) → 다시 켜기 전 순번보다 뒤 · 아직 저장 안 함",
       B.now < before && lte_udp_ctr_last(&LT) == res0 && res0 >= before && uc_saved() == res0 && A.udp_ctr_saves == 0u);
    app_set_live_paths(&A, APP_PATH_LTE);
    app_set_live(&A, 5u);
    for (int g = 0; g < 120 && A.udp_ctr_saves == 0u; g++) {
        uc_tick();
    }
    ok("연결이 열려 보낼 때 그 위 한 묶음을 저장", uc_saved() == res0 + APP_UDP_CTR_BLOCK && LT.udp_ctr_max == res0 + APP_UDP_CTR_BLOCK &&
       A.udp_ctr_saves == 1u && LT.udp_ctr_blocked == 0u);
    const uint32_t floor_ctr = before;
    uc_max = 0u;
    uc_run(3 * 60);
    ok("다시 켠 뒤 보냄 · 쓴 순번은 모두 전 것보다 큼 · 예약 안", FL.udp_got > 10 && uc_max > floor_ctr && lte_udp_ctr_last(&LT) > res0 &&
       !uc_unsaved && LT.udp_ctr_blocked == 0u);

    /* 저장이 안 됨 → UDP 안 보냄 → 저장이 되면 다시 */
    printf("UDP 순번 예약 저장 실패: 그동안 안 보냄 · 로그 한 번 · 60 s 마다 다시 · 되면 이어서\n");
    const uint32_t res1 = uc_saved();
    uc_reboot(key);
    C.stuck_program = 1000000;
    ok("UDP 보낼 곳 넣기 (저장 실패해도 넣기는 됨 · 아직 예약 시도 안 함)", app_set_lte_udp(&A, "udp.example.com", 8092, key) &&
       !A.udp_ctr_failing && A.udp_ctr_save_fails == 0u && B.udp_ctr_fail_logs == 0);
    app_set_live_paths(&A, APP_PATH_LTE);
    app_set_live(&A, 5u);
    for (int g = 0; g < 120 && A.udp_ctr_save_fails == 0u; g++) {
        uc_tick();
    }
    ok("연결이 열려 보낼 때 예약 저장 실패 → LTE 쪽 한도 = 시작값 (아무것도 못 보냄) · 로그 한 번", lte_link_up(&LT) &&
       A.udp_ctr_failing && A.udp_ctr_saves == 0u && LT.udp_ctr_max == res1 && lte_udp_ctr_last(&LT) == res1 && B.udp_ctr_fail_logs == 1);
    const int g0 = FL.udp_got;
    uc_run(3 * 60 + 10);
    printf("       (3분: 막힌 걸음 %lu · 저장 시도 %lu번 · 연결 열림 %d)\n", (unsigned long)LT.udp_ctr_blocked,
           (unsigned long)A.udp_ctr_save_fails, FL.udp_open ? 1 : 0);
    ok("저장이 안 되는 동안 UDP 패킷 0 · 순번 안 씀 · 막힌 걸음 셈", FL.udp_got == g0 && FL.udp_sends == 0 && lte_udp_ctr_last(&LT) == res1 &&
       LT.udp_ctr_blocked > 0u);
    ok("다시 저장은 걸음마다 말고 60 s 마다 (3분 남짓에 4–5번) · 로그는 한 번", A.udp_ctr_save_fails >= 4u && A.udp_ctr_save_fails <= 5u &&
       B.udp_ctr_fail_logs == 1);
    C.stuck_program = 0;
    const uint32_t lines0 = A.live_lte_sent;
    uc_run(90);
    ok("저장이 되면 예약 · 허락 → 다시 보냄 (기다린 줄 포함) · 쓴 순번은 예약 안", !A.udp_ctr_failing && A.udp_ctr_saves == 1u &&
       uc_saved() == res1 + APP_UDP_CTR_BLOCK && FL.udp_got > g0 && lte_udp_ctr_last(&LT) > res1 && !uc_unsaved &&
       strstr(B.last_log, "저장 실패") == NULL);
    printf("       (되고 90 s: 패킷 %d · 빠른 보고 줄 %lu · 버린 줄 %lu)\n", FL.udp_got - g0, (unsigned long)(A.live_lte_sent - lines0),
           (unsigned long)LT.link_dropped);
    app_set_live(&A, 0u);

    /* 3차 A2: 켤 때부터 연결을 켜 두는 빌드(LTE_MINUTE · app_set_lte_keep) — 첫 패킷 전에 다시 켜지기를 되풀이해도 묶음을 안 태움 */
    printf("UDP 순번 예약: 켤 때부터 연결을 켜 두는 빌드가 첫 패킷 전에 다시 켜지기를 되풀이 (12/7 검수 3차 A2)\n");
    uc_run(60);
    const uint32_t res2 = uc_saved(), used2 = uc_max;
    bool keep_on = true, keep_q = true, keep_nosave = true;
    for (int i = 0; i < 6; i++) {
        uc_reboot(key);
        FL.reg_after = 1000000u;                /* 망 등록이 안 됨 (안테나 · 망 문제 흉내) */
        (void)app_set_lte_udp(&A, "udp.example.com", 8092, key);
        app_set_lte_keep(&A, true);             /* 켜자마자 보고 연결 켜기 → lte_busy (2차 판은 여기서 예약했음) */
        if (i % 2 == 1) {
            app_set_live_paths(&A, APP_PATH_LTE);
            app_set_live(&A, 5u);               /* 빠른 보고 줄도 쌓임 */
        }
        uc_run(i < 2 ? 3 * 60 : 70);            /* 1분 보고 줄이 칸에 쌓임 (연결을 여는 중에도 쌓임) */
        keep_on = keep_on && FL.on && LT.link_on && lte_busy(&LT) && !lte_link_up(&LT);
        keep_q = keep_q && LT.tx_len > LT.tx_sent;
        keep_nosave = keep_nosave && A.udp_ctr_saves == 0u && A.udp_ctr_save_fails == 0u && LT.udp_ctr_max == res2 &&
                      lte_udp_ctr_last(&LT) == res2 && FL.udp_sends == 0;
    }
    ok("6번 다 모듈 켜짐 · 보고 연결 켜는 중 · 망 등록 안 됨 · 보낼 줄은 쌓임", keep_on && keep_q);
    ok("등록 전엔 예약 저장 0 · 한도 · 쓴 순번 그대로 · 패킷 0 (켤 때마다 묶음을 안 태움)", keep_nosave && uc_saved() == res2);
    /* 등록 · 연결은 되는데 첫 줄(1분 보고)이 쌓이기 전에 다시 켜짐 — 1분 보고는 RTC 분 경계라 분이 막 바뀐 뒤 켬 */
    bool up_nosave = true;
    int ups = 0, idle = 0;
    for (int i = 0; i < 3; i++) {
        B.now += 60u - B.now % 60u + 1u;        /* 꺼진 동안 시간이 감 · 분 경계 1 s 뒤에 켬 */
        uc_reboot(key);
        (void)app_set_lte_udp(&A, "udp.example.com", 8092, key);
        app_set_lte_keep(&A, true);
        for (int g = 0; g < 50 && !lte_link_up(&LT); g++) {
            uc_tick();
        }
        ups += lte_link_up(&LT) ? 1 : 0;
        while (lte_link_up(&LT) && LT.tx_len == LT.tx_sent && B.now % 60u < 55u) {
            uc_tick();                          /* 열려 있고 보낼 줄 없음 */
            idle++;
        }
        up_nosave = up_nosave && LT.tx_len == LT.tx_sent && A.udp_ctr_saves == 0u && uc_saved() == res2 && LT.udp_ctr_max == res2 &&
                    FL.udp_sends == 0;
    }
    printf("       (연결 열림 %d번 · 열린 채 보낼 줄 없던 걸음 %d)\n", ups, idle);
    ok("연결이 열려도 보낼 줄이 없으면 예약 안 함 (3번 다 1분 보고 전에 열림)", ups == 3 && idle > 30 && up_nosave);
    /* 이번엔 그대로 둠 → 1분 보고가 쌓이고 연결이 열려 있음 → 그때 한 묶음 예약 · 보냄 */
    const uint32_t seed2 = lte_udp_ctr_last(&LT);
    for (int g = 0; g < 3 * 60 && FL.udp_got == 0; g++) {
        uc_tick();
    }
    uc_run(5);
    ok("첫 1분 보고 때 한 묶음만 저장 · 보냄 · 시작값 = 전 예약 끝 (켤 때마다 안 태움)", seed2 == res2 && A.udp_ctr_saves == 1u &&
       uc_saved() == res2 + APP_UDP_CTR_BLOCK && FL.udp_got >= 1 && lte_udp_ctr_last(&LT) > used2 && !uc_unsaved && LT.udp_ctr_blocked == 0u);
    app_set_lte_keep(&A, false);
    uc_run(60);
}


/* ---------- 켤 때 되살린 누적 + UDP 순번 예약 저장 (12/7 검수 2차 A1) ---------- */
/* 다시 켜고 UDP 를 넣고 보고 연결을 켜 예약을 저장(계수 기록 통째)하되, 첫 1분 저장 전에 또 끊김 */
static void ub_boot_reserve(const uint8_t key[32])
{
    /* 예약은 연결이 열리고 줄이 생길 때(켠 뒤 30 s 남짓 — 3차 A2) · 1분 보고는 RTC 분 경계 → 분이 막 바뀐 뒤 켜야 예약이 첫 1분 저장보다 앞섬 */
    B.now += 60u - B.now % 60u + 1u;
    uc_reboot(key);
    (void)app_set_lte_udp(&A, "udp.example.com", 8092, key);
    app_set_live_paths(&A, APP_PATH_LTE);
    app_set_live(&A, 5u);
    for (int g = 0; g < 55 && A.udp_ctr_saves == 0u; g++) {
        uc_tick();                              /* 예약은 연결이 열리고 빠른 보고 줄이 생길 때 (3차 A2) — 첫 1분 저장 전 */
    }
}

static void test_udp_boot_totals(void)
{
    printf("켤 때 되살린 누적이 UDP 순번 예약 저장에 덮이지 않음 (12/7 검수 2차 A1)\n");
    uint8_t key[32];
    for (int i = 0; i < 32; i++) {
        key[i] = (uint8_t)(0x71 ^ (i * 5));
    }
    sq_boot();
    gmudp_derive(key, &FL.udp_keys);
    B.s.dp_raw_pa = 40.0;                           /* 조리 몇 분 → 누적이 생김 */
    sq_run(5 * 60);
    idle_gas();
    sq_run(2 * 60);
    const double total = A.counter.total_nm3, total_m3 = A.counter.total_m3;
    const uint16_t next_report = A.counter.report_seq;
    printf("       (누적 %.4f Nm3 · 실제 %.4f m3 · 다음 보고 #%u)\n", total, total_m3, (unsigned)next_report);

    /* (A) 계수 기록을 잃음 → 링 마지막 보고로 되살림 → 첫 1분 저장 전에 예약 저장 → 그 사이 끊김, 두 번 */
    t_erase(PERSIST_COUNTER_BASE);
    t_erase(PERSIST_COUNTER_BASE + W25Q_SECTOR);
    ub_boot_reserve(key);
    ok("(A) 기록 잃고 켬: 링에서 되살린 누적을 계수 기록(RAM)에도 맞춤", total > 0.0 && fabs(A.meter.total_nm3 - total) < 0.0001 + 1e-9 &&
       A.counter.total_nm3 == A.meter.total_nm3 && A.counter.total_m3 == A.meter.total_m3 && A.counter.report_seq == next_report);
    ok("(A) 첫 1분 저장 전에 UDP 순번 예약이 계수 기록을 저장함", A.udp_ctr_saves == 1u && A.reports == 0u);
    ub_boot_reserve(key);
    ok("(A) 그 사이 끊기고 다시 켜도 누적 · 순번 그대로 (0 이 아님)", fabs(A.meter.total_nm3 - total) < 0.0001 + 1e-9 &&
       A.counter.report_seq == next_report && A.udp_ctr_saves == 1u && A.reports == 0u);
    ub_boot_reserve(key);
    ok("(A) 한 번 더 끊기고 켜도 그대로", fabs(A.meter.total_nm3 - total) < 0.0001 + 1e-9 && A.counter.report_seq == next_report);
    app_set_live(&A, 0u);
    uc_run(3 * 60);                                 /* 1분 저장이 다시 돌게 */

    /* (B) 링엔 썼는데 누적 저장 전에 끊김 (링이 한 분 앞섬) → 되살림 → 예약 저장 → 또 끊김, 두 번 */
    {
        const double t0 = A.counter.total_nm3, m0 = A.counter.total_m3;
        const uint16_t rs0 = A.counter.report_seq;
        report_t rr;
        memset(&rr, 0, sizeof(rr));
        rr.seq = rs0;
        rr.total_nm3 = t0 + 0.0123;
        rr.total_m3 = m0 + 0.0125;
        uint8_t bytes[REPORT_LEN];
        report_encode(&rr, bytes);
        uint32_t rseq;
        t_ring_append(bytes, &rseq);
        ub_boot_reserve(key);
        ok("(B) 링이 한 분 앞섬: 링 값으로 이음 · 계수 기록(RAM)도 같은 값", fabs(A.meter.total_nm3 - (t0 + 0.0123)) < 0.0001 + 1e-9 &&
           A.counter.total_nm3 == A.meter.total_nm3 && A.counter.total_m3 == A.meter.total_m3 && A.counter.report_seq == (uint16_t)(rs0 + 1u));
        ok("(B) 첫 1분 저장 전에 예약 저장", A.udp_ctr_saves == 1u && A.reports == 0u);
        ub_boot_reserve(key);
        ok("(B) 그 사이 끊기고 다시 켜도 그 분이 안 사라짐", fabs(A.meter.total_nm3 - (t0 + 0.0123)) < 0.0001 + 1e-9 &&
           fabs(A.meter.total_m3 - (m0 + 0.0125)) < 0.0001 + 1e-9 && A.counter.report_seq == (uint16_t)(rs0 + 1u) && A.reports == 0u);
        ub_boot_reserve(key);
        ok("(B) 한 번 더 끊기고 켜도 그대로", fabs(A.meter.total_nm3 - (t0 + 0.0123)) < 0.0001 + 1e-9 &&
           A.counter.report_seq == (uint16_t)(rs0 + 1u));
        app_set_live(&A, 0u);
        uc_run(70);
        report_t r2;
        ok("(B) 1분 보고가 그 다음 순번부터 이어짐 · 누적은 이어서", A.reports >= 1u && last_report(&r2) &&
           r2.seq == (uint16_t)(rs0 + A.reports) &&
           r2.total_nm3 >= t0 + 0.0123 - 0.0001);
    }
}

/* ---------- UDP 순번 저장 실패 동안 한 시간 묶음 (12/7 검수 2차 A3) ---------- */
static void test_udp_hourly_ctr_fail(void)
{
    printf("UDP 순번 예약 저장이 안 되면 한 시간 묶음은 LTE 를 안 켜고 건너뜀 (12/7 검수 2차 A3)\n");
    uint8_t key[32];
    for (int i = 0; i < 32; i++) {
        key[i] = (uint8_t)(0x2D ^ (i * 3));
    }
    sq_boot();
    memset(&S2, 0, sizeof(S2));
    S2.base = S2.next = A.counter.report_seq;
    S2.ack_on = true;
    s2_active = true;
    gmudp_derive(key, &FL.udp_keys);
    (void)app_set_lte_udp(&A, "udp.example.com", 8092, key);
    app_set_lte_hourly(&A, true);
    FL.body_cb = s2_reply;
    FL.body_ctx = &S2;
    B.udp_ctr_fail_logs = 0;
    sq_run(4 * 60);                                 /* 링에 기록이 쌓임 · 첫 묶음(5분) 전 */
    const uint32_t starts0 = A.lte_link_starts;
    const int presses0 = FL.presses;
    C.stuck_program = 1000000;                      /* 플래시에 안 써짐 */
    sq_run(3 * 60);
    ok("예약 저장 실패 · 쓸 순번 없음 → 이번 묶음 건너뜀 (셈) · LTE 안 켬", A.hb_skips == 1u && A.hb_sessions == 0u &&
       A.lte_link_starts == starts0 && FL.presses == presses0 && !FL.on && !lte_busy(&LT) && A.udp_ctr_failing &&
       A.udp_ctr_save_fails == 1u && B.udp_ctr_fail_logs == 1);
    sq_run(60 * 60);
    ok("다음 시간도 저장이 안 되면 또 건너뜀 (시간에 한 번만 저장해 봄) · 실패 로그는 한 번", A.hb_skips == 2u && A.hb_sessions == 0u &&
       A.lte_link_starts == starts0 && A.udp_ctr_save_fails == 2u && !FL.on && B.udp_ctr_fail_logs == 1);
    C.stuck_program = 0;
    sq_run(60 * 60);
    ok("저장이 되면 다음 시간에 예약 · 켜서 보냄 · 닫고 끔", A.hb_sessions == 1u && A.hb_ok == 1u && A.hb_skips == 2u && !A.udp_ctr_failing &&
       A.udp_ctr_saves == 1u && S2.lte_n >= 1 && !FL.on && !lte_busy(&LT));
    s2_off();

    printf("HTTPS 길은 그대로: 플래시가 안 써져도 한 시간 묶음은 켬\n");
    sq_boot();
    s2_hourly();
    sq_run(4 * 60);
    C.stuck_program = 1000000;
    sq_run(4 * 60);
    ok("HTTPS: 건너뛰지 않고 켬", A.hb_sessions == 1u && A.hb_skips == 0u && A.lte_link_starts >= 1u);
    C.stuck_program = 0;
    sq_run(5 * 60);
    s2_off();
}


/* ---------- 12/17 유섭님 결정: 1 s 측정 · 차압 센서 둘 · 흐름 시작 문턱 · SDP810 기준 영점 · 원격 영점 · 교정값 칸 09–0E ---------- */

/* 새 계량기를 처음 켬 (빈 플래시 · 시계 맞음). sdp = 가짜 보드에 SDP810 이 있음 */
static void m17_new(bool sdp, double hsc_raw, double sdp_pa)
{
    chip_new();
    fresh();
    memset(&B, 0, sizeof(B));
    fake_lte_new(&FL, &B.now);
    lte_io_t lio;
    fake_lte_io(&FL, &lio);
    lte_init(&LT, &lio);
    B.now = 1794819600u + 5u;
    B.time_ok = true;
    B.sensors_ok = true;
    B.batt = 3800;
    idle_gas();
    B.s.dp_raw_pa = hsc_raw;
    B.s.dp2_ok = sdp;
    B.s.dp2_pa = sdp_pa;
    boot();
}

/* 링에서 종류 kind 인 이벤트 기록 수. 가장 새 것을 *last 에 */
static int m17_ev(uint8_t kind, report_event_t *last)
{
    int n = 0;
    wake();
    for (uint32_t q = RING.oldest_seq; q < RING.next_seq; q++) {
        ring_rec_t rec;
        report_event_t e;
        if (ring_read(&RING, q, &rec) == RING_OK && rec.port == REPORT_EVENT_PORT && report_event_decode(rec.report, rec.len, &e) &&
            e.kind == kind) {
            n++;
            if (last != NULL) {
                *last = e;
            }
        }
    }
    return n;
}

static int m17_i16(const report_event_t *e, unsigned at)    /* ext[at] 의 부호 16비트 (0.01 Pa) */
{
    return (int16_t)(uint16_t)(e->ext[at] << 8 | e->ext[at + 1u]);
}

static float m17_f32(const uint8_t *b)
{
    const uint32_t u = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
    float f;
    memcpy(&f, &u, 4);
    return f;
}

/* 서명 확인된 UDP 대답으로 온 명령 줄처럼 넣음 (signed_ = false 면 HTTPS 본문 줄) — hex 는 명령 바이트 */
static void m17_lte_cmd(const uint8_t *cmd, size_t n, bool signed_)
{
    char line[2 + 2 * 40 + 6];
    int at = snprintf(line, sizeof(line), "C,");
    for (size_t i = 0; i < n; i++) {
        at += snprintf(line + at, sizeof(line) - (size_t)at, "%02X", cmd[i]);
    }
    snprintf(line + at, sizeof(line) - (size_t)at, ",%04X", ota_crc16(cmd, n));
    LT.line_signed = signed_;
    LT.on_line(LT.on_line_ctx, line);
    LT.line_signed = false;
}

static void test_1217(void)
{
    report_t r;
    report_event_t e;
    uint8_t cb[APP_CAL_LEN];
    uint8_t mc[64];

    printf("12/17 측정은 늘 1 s · 1분 기록 = 1 s 값 60개의 평균\n");
    m17_new(false, 0.0, 0.0);
    run_for(3 * 60);
    while (B.now % 60u != 1u) {
        B.now += app_step(&A) / 1000u;
    }
    {
        const uint32_t rep0 = A.reports;
        int steps = 0;
        bool all_1s = true;
        for (int k = 0; k < 60; k++) {
            B.s.pg_pa = 600.0 + 2.0 * k;            /* 평균 659 */
            const uint32_t ms = app_step(&A);
            all_1s = all_1s && ms == 1000u;
            B.now += ms / 1000u;
            steps++;
        }
        ok("쉴 때도 걸음마다 1 s · 60번에 1분 기록 하나", all_1s && steps == 60 && A.reports == rep0 + 1u);
        ok("그 기록의 정압 = 60개 평균(659 Pa) · 측정 시간이 꽉 참('모자람' 비트 없음)", last_report(&r) && r.pg_pa == 659.0 &&
                                                                                       !(r.flags & REPORT_F_INCOMPLETE));
        idle_gas();
    }

    printf("12/17 SDP810 기준 켤 때 영점: (HSC − SDP810) 30쌍 · 흐름 없음 · 고름 → 확인된 영점\n");
    m17_new(true, 3.75, 0.20);
    ok("방출 기준을 안 넣은 판은 방출 높이를 스스로 배움 · 영점 방식 기본 15(다 켬)", A.meter.cfg.vent_learn && app_zero_mode(&A) == APP_ZM_DEFAULT &&
                                                                                 app_zero_src(&A) == REPORT_ZERO_M_NONE);
    run_for(29);
    ok("29번 읽은 것으로는 아직", !A.settings.zero_set && A.zero_events == 0u);
    run_for(2);
    ok("30번째에 영점 = HSC − SDP810 평균 3.55 Pa · 확인된 영점(임시 아님) · 출처 3", A.settings.zero_set && !A.settings.zero_auto &&
       fabs(A.settings.zero_pa - 3.55) < 1e-9 && fabs(A.meter.zero_pa - 3.55) < 1e-9 && app_zero_src(&A) == REPORT_ZERO_M_SDP && A.boot_zero_done);
    ok("영점 기록(종류 10): 앞 영점 없음 → 3.55 · 방법 3 · 잡음 · SDP810 평균 0.20 · 잰 값 3.55 · 흔들림 0 · 켤 때",
       m17_ev(REPORT_EV_ZERO, &e) == 1 && e.ext[0] == 0x80 && e.ext[1] == 0x00 && m17_i16(&e, 2) == 355 && e.ext[4] == REPORT_ZERO_M_SDP &&
           e.ext[5] == REPORT_ZERO_R_OK && m17_i16(&e, 6) == 20 && m17_i16(&e, 8) == 355 && e.ext[10] == 0 && e.ext[11] == REPORT_ZERO_BY_BOOT &&
           e.dur_s == 0u);
    run_for(2 * 60);
    ok("1분 보고: '영점 없음' 비트 꺼짐 · 유량 0 · 차압 칸 = HSC 평균(영점 뺀 0.20) · SDP810 칸 0.20", last_report(&r) &&
       !(r.flags & REPORT_F_ZERO_UNSET) && r.flow_nm3h == 0.0 && fabs(r.dp_pa - 0.20) < 0.026 && fabs(r.sdp_dp_pa - 0.20) < 0.011);
    (void)app_cal_encode(&A, cb);
    ok("교정값 보고 형식 2: 51 B · 형식 02 · 넣은 칸 0000 · 센서 0 + 영점 출처 3 (0x30) · 영점 방식 0F · 지금 영점 3.55 Pa (0163)",
       APP_CAL_LEN == 51u && cb[0] == 2u && cb[1] == 0u && cb[2] == 0u && cb[47] == 0x30u && cb[48] == 0x0Fu && cb[49] == 0x01u && cb[50] == 0x63u);
    ok("  기본값: SDP810 a 0.93671 · b −134.55 · Re 최소 1774 · 흐름 문턱 0", fabsf(m17_f32(&cb[35]) - 0.93671f) < 1e-6f &&
       fabsf(m17_f32(&cb[39]) + 134.55f) < 1e-4f && cb[43] == 0x06u && cb[44] == 0xEEu && cb[45] == 0u && cb[46] == 0u &&
       fabsf(m17_f32(&cb[3]) - 0.97739f) < 1e-6f);
    ok("영점이 바뀌면 교정값 보고(지금 영점 · 출처)를 올릴 차례로 둠", A.cal_report_pending && A.cal_lte_pending);
    dump_cal();
    boot();
    B.s.dp_raw_pa = 9.0;                            /* 다시 켠 뒤 HSC 가 달라져 있어도 */
    run_for(2 * 60);
    ok("다시 켜도 영점 · 출처 그대로 — 확인된 영점은 켤 때 다시 안 잡음", fabs(A.settings.zero_pa - 3.55) < 1e-9 && app_zero_src(&A) == REPORT_ZERO_M_SDP &&
                                                                         !A.settings.zero_auto && A.zero_events == 0u && m17_ev(REPORT_EV_ZERO, NULL) == 1);

    printf("12/17 켤 때 SDP810 이 흐름을 보면 미루고, 그친 뒤 알아서 잡음\n");
    m17_new(true, 33.75, 30.0);                     /* 조리 중에 켜짐 */
    run_for(3 * 60);
    ok("흐름 중(|SDP810| > 1 Pa)엔 안 잡음 · 영점 없음 그대로 · 기록 없음", !A.settings.zero_set && !A.boot_zero_done && A.zero_events == 0u &&
                                                                         strstr(B.zero_log, "미룸") != NULL);
    ok("그동안 조리는 두 센서 평균으로 계량 (영점 없이)", A.meter.total_m3 > 0.0 && A.meter.src_last == METER_SRC_AVG);
    for (int k = 0; k < 90; k++) {                  /* 흐름이 그쳤지만 HSC 가 ±5 Pa 로 흔들림 */
        B.s.dp_raw_pa = 3.75 + ((k & 1) ? 5.0 : -5.0);
        B.s.dp2_pa = 0.0;
        B.now += app_step(&A) / 1000u;
    }
    ok("차이가 10 Pa 로 흔들리는 동안도 안 잡음 (최대 − 최소 ≥ 3 Pa)", !A.settings.zero_set && A.zero_events == 0u);
    B.s.dp_raw_pa = 3.75;
    run_for(29);
    ok("고른 값이 30번 다 차기 전엔 아직 (흔들린 값이 하나만 남아 있어도 최대 − 최소 5 Pa)", !A.settings.zero_set);
    run_for(2);
    ok("다 차면 알아서 잡음 → 3.75 Pa · 확인된 영점", A.settings.zero_set && !A.settings.zero_auto && fabs(A.settings.zero_pa - 3.75) < 1e-9 &&
                                                      app_zero_src(&A) == REPORT_ZERO_M_SDP);
    m17_new(true, 25.0, 0.0);
    run_for(3 * 60);
    ok("두 센서 차이가 ±20 Pa 를 넘으면 안 잡음 (센서 이상 · 관 빠짐)", !A.settings.zero_set && A.zero_events == 0u);

    printf("12/17 SDP810 이 없으면 전처럼 HSC 만 (임시) — 다음에 켤 때 SDP810 이 있으면 SDP810 기준으로 바꿈\n");
    m17_new(false, 3.75, 0.0);
    run_for(60);
    ok("SDP810 없는 판: HSC 평균 3.75 Pa 를 임시 영점으로 · 출처 1", A.settings.zero_set && A.settings.zero_auto && fabs(A.settings.zero_pa - 3.75) < 1e-9 &&
                                                                    app_zero_src(&A) == REPORT_ZERO_M_BOOT);
    ok("영점 기록: 방법 1 · SDP810 없음(8000) · 잰 값 3.75", m17_ev(REPORT_EV_ZERO, &e) == 1 && e.ext[4] == REPORT_ZERO_M_BOOT &&
                                                          e.ext[6] == 0x80 && e.ext[7] == 0x00 && m17_i16(&e, 8) == 375 && m17_i16(&e, 2) == 375);
    B.s.dp2_ok = true;
    B.s.dp2_pa = 0.10;
    run_for(2 * 60);
    ok("같은 켜짐에서 SDP810 이 뒤늦게 보여도 그대로 (켤 때 영점은 끝남)", A.settings.zero_auto && fabs(A.settings.zero_pa - 3.75) < 1e-9);
    A.meter.cfg.zero_track_tau_s = 0.0;
    boot();
    run_for(40);
    ok("다시 켜면: 임시 영점 → SDP810 기준 3.65 Pa 로 바꾸고 확인된 영점 · 출처 3", !A.settings.zero_auto && fabs(A.settings.zero_pa - 3.65) < 1e-9 &&
                                                                                app_zero_src(&A) == REPORT_ZERO_M_SDP);
    ok("영점 기록: 앞 3.75 → 3.65 · 방법 3", m17_ev(REPORT_EV_ZERO, &e) == 2 && m17_i16(&e, 0) == 375 && m17_i16(&e, 2) == 365 &&
                                            e.ext[4] == REPORT_ZERO_M_SDP && e.ext[11] == REPORT_ZERO_BY_BOOT);
    {
        /* 12/17 앞 펌웨어가 저장한 설정(17번 바이트 비트 5–7 = 0): 출처를 zero_auto 로 가림 */
        A.settings.zero_src = 0u;
        A.settings.zero_auto = true;
        const bool s1 = app_zero_src(&A) == REPORT_ZERO_M_BOOT;
        A.settings.zero_auto = false;
        ok("앞 펌웨어의 영점: 임시였으면 출처 1 · 아니면 2(버튼)", s1 && app_zero_src(&A) == REPORT_ZERO_M_BUTTON);
        A.settings.zero_src = REPORT_ZERO_M_SDP;
    }

    printf("12/17 버튼 영점: SDP810 이 있으면 그것을 기준으로 — 흐름이 있으면 거절\n");
    {
        const double z0 = A.settings.zero_pa;
        B.s.dp_raw_pa = 34.0;
        B.s.dp2_pa = 30.0;
        run_for(40);
        const uint32_t ze = A.zero_events;
        ok("흐름 중에 누르면 거절 · 영점 그대로", !app_zero(&A) && A.settings.zero_pa == z0 && A.zero_events == ze + 1u);
        run_for(2);
        ok("  거절 기록: 방법 3 · 결과 2(흐름) · 버튼 · 앞 = 지금 영점 · SDP810 30 Pa", m17_ev(REPORT_EV_ZERO, &e) == 3 && e.ext[4] == REPORT_ZERO_M_SDP &&
           e.ext[5] == REPORT_ZERO_R_FLOW && e.ext[11] == REPORT_ZERO_BY_BUTTON && m17_i16(&e, 0) == m17_i16(&e, 2) && m17_i16(&e, 6) == 3000);
        B.s.dp_raw_pa = 4.0;
        B.s.dp2_pa = 0.0;
        run_for(150);                               /* 조리 끝(60 s) + 30번 */
        ok("흐름 없을 때 누르면 SDP810 기준 4.0 Pa · 출처 3", app_zero(&A) && fabs(A.settings.zero_pa - 4.0) < 1e-9 && app_zero_src(&A) == REPORT_ZERO_M_SDP);
        B.s.dp2_ok = false;
        B.s.dp_raw_pa = 5.0;
        run_for(40);
        ok("SDP810 이 없으면(꺼 둠 · 못 읽음) 전처럼 HSC 평균 5.0 Pa · 출처 2", app_zero(&A) && fabs(A.settings.zero_pa - 5.0) < 1e-9 &&
                                                                              app_zero_src(&A) == REPORT_ZERO_M_BUTTON && !A.settings.zero_auto);
        boot();
        ok("  다시 켜도 출처 2", app_zero_src(&A) == REPORT_ZERO_M_BUTTON && fabs(A.settings.zero_pa - 5.0) < 1e-9);
        run_for(5);
        const uint8_t zm_nobtn[6] = {APP_CFG_CAL, 0x0E, 0x41, 0x30, 0x00, 0x00};     /* 0E = 11.0 (비트 2 버튼 끔) */
        ok("영점 방식 0E = 11 (버튼 영점 끔) 받음", app_downlink(&A, APP_CFG_PORT, zm_nobtn, 6) && app_zero_mode(&A) == 11u);
        ok("  그러면 버튼을 눌러도 거절 (결과 6)", !app_zero(&A) && fabs(A.settings.zero_pa - 5.0) < 1e-9);
        run_for(2);
        ok("  거절 기록: 방법 0 · 결과 6 · 버튼", m17_ev(REPORT_EV_ZERO, &e) >= 1 && e.ext[4] == REPORT_ZERO_M_NONE && e.ext[5] == REPORT_ZERO_R_MODE &&
                                               e.ext[11] == REPORT_ZERO_BY_BUTTON);
        const uint8_t zm_def[6] = {APP_CFG_CAL, 0x8E, 0, 0, 0, 0};
        ok("  8E → 영점 방식 기본값(15)", app_downlink(&A, APP_CFG_PORT, zm_def, 6) && app_zero_mode(&A) == 15u);
    }

    printf("12/17 원격 영점 (설정 0A): SDP810 기준 절차만 — 안 맞으면 거절\n");
    {
        const uint8_t zcmd[1] = {APP_CFG_ZERO};
        const uint8_t zbad[2] = {APP_CFG_ZERO, 0x01};
        run_for(40);
        const double z0 = A.settings.zero_pa;       /* 5.0 (버튼 · SDP810 없음) */
        ok("길이가 1 B 가 아니면 모르는 명령", !app_downlink(&A, APP_CFG_PORT, zbad, 2));
        uint32_t ze = A.zero_events;
        ok("SDP810 이 없으면 거절 (원격으로는 HSC 만으로 안 잡음) · 영점 그대로", !app_downlink(&A, APP_CFG_PORT, zcmd, 1) && A.settings.zero_pa == z0 &&
                                                                              A.zero_events == ze + 1u);
        run_for(2);
        ok("  거절 기록: 방법 4 · 결과 1(SDP810 없음) · 원격", m17_ev(REPORT_EV_ZERO, &e) >= 1 && e.ext[4] == REPORT_ZERO_M_REMOTE &&
                                                           e.ext[5] == REPORT_ZERO_R_NO_SDP && e.ext[11] == REPORT_ZERO_BY_REMOTE);
        B.s.dp2_ok = true;
        B.s.dp2_pa = 0.3;
        B.s.dp_raw_pa = 5.5;
        run_for(10);
        ok("SDP810 값이 30번 다 차기 전엔 거절 (SDP810 없는 읽기가 섞임)", !app_downlink(&A, APP_CFG_PORT, zcmd, 1) && A.settings.zero_pa == z0);
        run_for(30);
        ze = A.zero_events;
        ok("조건이 맞으면 잡음 → HSC − SDP810 = 5.2 Pa · 출처 4 · 확인된 영점", app_downlink(&A, APP_CFG_PORT, zcmd, 1) &&
           fabs(A.settings.zero_pa - 5.2) < 1e-9 && fabs(A.meter.zero_pa - 5.2) < 1e-9 && app_zero_src(&A) == REPORT_ZERO_M_REMOTE &&
               !A.settings.zero_auto && A.zero_events == ze + 1u && A.cal_report_pending);
        run_for(2);
        /* 앞 영점: 버튼 5.0 에서 SDP810 이 보인 40 s 동안 5.2 쪽으로 조금 따라감 (τ 600 s → +0.01 Pa 쯤) */
        ok("  기록: 앞 5.0(따라가던 값) → 5.2 · 방법 4 · 잡음 · SDP810 0.30 · 원격", m17_ev(REPORT_EV_ZERO, &e) >= 1 && m17_i16(&e, 0) >= 500 &&
           m17_i16(&e, 0) <= 502 && m17_i16(&e, 2) == 520 &&
           e.ext[4] == REPORT_ZERO_M_REMOTE && e.ext[5] == REPORT_ZERO_R_OK && m17_i16(&e, 6) == 30 && e.ext[11] == REPORT_ZERO_BY_REMOTE);
        (void)app_cal_encode(&A, cb);
        ok("  교정값 보고: 영점 출처 4 (0x40) · 지금 영점 5.20 Pa (0208)", cb[47] == 0x40u && cb[49] == 0x02u && cb[50] == 0x08u);
        dump_cal();
        B.s.dp2_pa = 12.0;
        B.s.dp_raw_pa = 17.2;
        run_for(40);
        ok("흐름이 있으면(SDP810 12 Pa) 거절 · 영점 그대로", !app_downlink(&A, APP_CFG_PORT, zcmd, 1) && fabs(A.settings.zero_pa - 5.2) < 1e-9);
        run_for(2);
        ok("  거절 기록: 결과 2(흐름)", m17_ev(REPORT_EV_ZERO, &e) >= 1 && e.ext[5] == REPORT_ZERO_R_FLOW && e.ext[4] == REPORT_ZERO_M_REMOTE);
        B.s.dp2_pa = 0.0;
        B.s.dp_raw_pa = 5.2;
        run_for(120);
        const uint8_t zm_norem[6] = {APP_CFG_CAL, 0x0E, 0x40, 0xE0, 0x00, 0x00};     /* 0E = 7.0 (비트 3 원격 끔) */
        ok("영점 방식 0E = 7 (원격 영점 끔)이면 거절 (결과 6)", app_downlink(&A, APP_CFG_PORT, zm_norem, 6) && !app_downlink(&A, APP_CFG_PORT, zcmd, 1));
        run_for(2);
        ok("  거절 기록: 방법 0 · 결과 6 · 원격", m17_ev(REPORT_EV_ZERO, &e) >= 1 && e.ext[4] == REPORT_ZERO_M_NONE && e.ext[5] == REPORT_ZERO_R_MODE &&
                                               e.ext[11] == REPORT_ZERO_BY_REMOTE);
        const uint8_t zm_def[6] = {APP_CFG_CAL, 0x8E, 0, 0, 0, 0};
        (void)app_downlink(&A, APP_CFG_PORT, zm_def, 6);

        /* LTE 로는 서명이 확인된 UDP 대답 줄일 때만 (05 와 같음) */
        ok("(LTE 보낼 곳 넣기)", app_set_lte_link(&A, "h.example.com", "/lte/tok") && LT.on_line != NULL);
        B.s.dp_raw_pa = 5.6;                        /* HSC 가 0.4 Pa 흘렀음 */
        A.meter.cfg.zero_track_tau_s = 0.0;         /* (따라가기를 끄고 원격 영점만 봄) */
        run_for(40);
        ze = A.zero_events;
        m17_lte_cmd(zcmd, 1, false);
        run_for(3);
        ok("HTTPS 본문으로 온 0A 는 CRC 가 맞아도 무시", A.zero_events == ze && A.lte_cmd_len == 0u && fabs(A.settings.zero_pa - 5.2) < 1e-9);
        m17_lte_cmd(zcmd, 1, true);
        run_for(3);
        ok("서명 확인된 UDP 대답으로 온 0A 는 받음 → 5.6 Pa", A.zero_events == ze + 1u && fabs(A.settings.zero_pa - 5.6) < 1e-9 &&
                                                            app_zero_src(&A) == REPORT_ZERO_M_REMOTE);
    }

    printf("12/17 교정값 칸 09–0E: 범위 · 저장 눈금 · 다시 켜도 그대로 · 이벤트 기록 종류 11\n");
    {
        m17_new(true, 0.0, 0.0);
        run_for(40);
        const uint8_t k3[3] = {9, 10, 11};
        const float v3[3] = {0.95f, -140.0f, 1800.4f};
        uint32_t ce = A.cal_events;
        ok("09 · 0A · 0B (SDP810 a 0.95 · b −140 · Re 최소 1800.4) 한 명령에 → 받음 · Re 최소는 정수 1800 으로",
           app_downlink(&A, APP_CFG_PORT, mc, cal_multi(mc, k3, v3, 3)) && fabs(A.meter.cfg.sdp_c_re_a - 0.95) < 1e-6 && A.meter.cfg.sdp_c_re_b == -140.0 &&
               A.meter.cfg.sdp_c_re_min == 1800.0 && A.cal.has == 0x0700u && A.cal_events == ce + 1u);
        ok("HSC 식은 그대로", A.meter.cfg.c_re_a == 0.97739 && A.meter.cfg.c_re_b == -158.91 && A.meter.cfg.c_re_min == 1725.0);
        run_for(2);
        ok("교정값 기록(종류 11): 바뀐 칸 0700 · 가장 낮은 칸 9 · 온 길 0(직접) · 앞 0.93671 → 새 0.95", m17_ev(REPORT_EV_CAL, &e) == 1 &&
           e.ext[0] == 0x07 && e.ext[1] == 0x00 && e.ext[2] == 9 && e.ext[3] == 0 && fabsf(m17_f32(&e.ext[4]) - 0.93671f) < 1e-6f &&
               fabsf(m17_f32(&e.ext[8]) - 0.95f) < 1e-6f && e.dur_s == 0u);
        uint8_t c6[6];
        const uint16_t has0 = A.cal.has;
        cal_cmd(c6, 9, 1.5f);
        const bool r_a = !app_downlink(&A, APP_CFG_PORT, c6, 6);
        cal_cmd(c6, 10, -900.0f);                   /* Re 1800 에서 C = 0.45 */
        const bool r_b = !app_downlink(&A, APP_CFG_PORT, c6, 6);
        cal_cmd(c6, 11, 70000.0f);
        const bool r_re = !app_downlink(&A, APP_CFG_PORT, c6, 6);
        cal_cmd(c6, 12, 1.5f);
        const bool r_q = !app_downlink(&A, APP_CFG_PORT, c6, 6);
        cal_cmd(c6, 12, -0.1f);
        const bool r_qn = !app_downlink(&A, APP_CFG_PORT, c6, 6);
        cal_cmd(c6, 13, 3.0f);
        const bool r_s = !app_downlink(&A, APP_CFG_PORT, c6, 6);
        cal_cmd(c6, 13, 1.5f);
        const bool r_sf = !app_downlink(&A, APP_CFG_PORT, c6, 6);
        cal_cmd(c6, 14, 16.0f);
        const bool r_z = !app_downlink(&A, APP_CFG_PORT, c6, 6);
        cal_cmd(c6, 14, 2.5f);
        const bool r_zf = !app_downlink(&A, APP_CFG_PORT, c6, 6);
        ok("범위 밖은 무시: a 1.5 · b −900(C 0.45) · Re 70000 · 문턱 1.5 · −0.1 · 센서 3 · 1.5 · 영점 방식 16 · 2.5",
           r_a && r_b && r_re && r_q && r_qn && r_s && r_sf && r_z && r_zf && A.cal.has == has0 && A.cal_events == ce + 1u);
        cal_cmd(c6, 12, 0.20004f);
        ok("0C 0.20004 → 흐름 시작 문턱 0.2 m³/h (0.0001 단위)", app_downlink(&A, APP_CFG_PORT, c6, 6) && fabs(A.meter.cfg.q_start_m3h - 0.2) < 1e-7 &&
                                                               A.cal.v[CAL_Q_START] == 0.2f);
        cal_cmd(c6, 13, 2.0f);
        ok("0D 2 → SDP810 만", app_downlink(&A, APP_CFG_PORT, c6, 6) && A.meter.cfg.flow_src == METER_SRC_SDP);
        cal_cmd(c6, 14, 13.0f);
        ok("0E 13 → SDP810 따라가기 끔 (비트 1) · 나머지 켬", app_downlink(&A, APP_CFG_PORT, c6, 6) && app_zero_mode(&A) == 13u &&
                                                           A.meter.cfg.zero_track_tau_s == 0.0);
        ok("넣은 칸 표시 3F00 (칸 09–0E)", A.cal.has == 0x3F00u);
        {
            uint8_t raw[PERSIST_CAL_LEN];
            size_t got = 0;
            wake();
            ok("저장은 형식 2 (54 B)", nvlog_load(&NCAL, raw, sizeof(raw), &got) == NVLOG_OK && got == 54u && raw[0] == 2u);
        }
        (void)app_cal_encode(&A, cb);
        ok("교정값 보고: 넣은 칸 3F00 · a 0.95 · b −140 · Re 1800 (0708) · 문턱 2000 (07D0) · 센서 2 · 영점 방식 0D",
           cb[0] == 2u && cb[1] == 0x3Fu && cb[2] == 0x00u && fabsf(m17_f32(&cb[35]) - 0.95f) < 1e-7f && m17_f32(&cb[39]) == -140.0f &&
               cb[43] == 0x07u && cb[44] == 0x08u && cb[45] == 0x07u && cb[46] == 0xD0u && (cb[47] & 0x0Fu) == 2u && cb[48] == 0x0Du);
        dump_cal();
        boot();
        ok("다시 켜도 그대로 (칸 09–0E)", A.cal.has == 0x3F00u && fabs(A.meter.cfg.sdp_c_re_a - 0.95) < 1e-6 && A.meter.cfg.sdp_c_re_b == -140.0 &&
                                         A.meter.cfg.sdp_c_re_min == 1800.0 && fabs(A.meter.cfg.q_start_m3h - 0.2) < 1e-7 &&
                                         A.meter.cfg.flow_src == METER_SRC_SDP && app_zero_mode(&A) == 13u && A.meter.cfg.zero_track_tau_s == 0.0);
        run_for(5);
        ce = A.cal_events;
        cal_cmd(c6, 12, 0.2f);
        ok("같은 값을 또 보내도 받음 · 기록은 남김 (바뀐 칸 0000)", app_downlink(&A, APP_CFG_PORT, c6, 6) && A.cal_events == ce + 1u);
        run_for(2);
        ok("  기록: 바뀐 칸 0000 · 칸 0 · 앞 · 새 값 FFFFFFFF", m17_ev(REPORT_EV_CAL, &e) >= 1 && e.ext[0] == 0 && e.ext[1] == 0 && e.ext[2] == 0 &&
                                                              e.ext[4] == 0xFF && e.ext[11] == 0xFF);
        const uint8_t ask[2] = {APP_CFG_CAL, 0xFF};
        ok("05 FF (보고만)은 기록을 안 남김", app_downlink(&A, APP_CFG_PORT, ask, 2) && A.cal_events == ce + 1u);
        const uint8_t k2[2] = {0x8D, 0x8E};
        const float v2[2] = {0.0f, 0.0f};
        ok("8D · 8E → 센서 · 영점 방식만 기본값 (평균 · 15, 따라가기 다시 켬)", app_downlink(&A, APP_CFG_PORT, mc, cal_multi(mc, k2, v2, 2)) &&
           A.meter.cfg.flow_src == METER_SRC_AVG && app_zero_mode(&A) == 15u && A.meter.cfg.zero_track_tau_s == 600.0 && A.cal.has == 0x0F00u);
        run_for(2);
        ok("  기록: 바뀐 칸 3000 · 가장 낮은 칸 13 · 앞 2 → 새 0", m17_ev(REPORT_EV_CAL, &e) >= 1 && e.ext[0] == 0x30 && e.ext[1] == 0x00 && e.ext[2] == 13 &&
                                                               m17_f32(&e.ext[4]) == 2.0f && m17_f32(&e.ext[8]) == 0.0f);

        /* 한 명령에 담는 칸 수: LoRa 10칸(51 B), LTE 6칸(lte_cmd 32 B) */
        const uint8_t k11[11] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
        const float v11[11] = {0.97f, -150.0f, 1700.0f, 4.05f, 16.1f, 13.0f, 221.0f, 27.0f, 0.94f, -130.0f, 1750.0f};
        ok("11칸을 한 명령에 → 무시 (10칸까지)", !app_downlink(&A, APP_CFG_PORT, mc, cal_multi(mc, k11, v11, 11)) && A.meter.cfg.c_re_a == 0.97739);
        ok("10칸(51 B)은 받음", cal_multi(mc, k11, v11, 10) == 51u && app_downlink(&A, APP_CFG_PORT, mc, 51) && fabs(A.meter.cfg.c_re_a - 0.97) < 1e-6 &&
                               A.meter.cfg.sdp_c_re_b == -130.0 && A.cal.has == 0x0FFFu);
        ok("(LTE 보낼 곳 넣기)", app_set_lte_link(&A, "h.example.com", "/lte/tok") && LT.on_line != NULL);
        const uint8_t n7 = cal_multi(mc, k11, v11, 7);
        mc[2] = 0x3F;                               /* 칸 1 값을 조금 바꿈 (0.97 → 다른 값) — 들어가면 티가 나게 */
        mc[3] = 0x70;
        m17_lte_cmd(mc, n7, true);
        run_for(3);
        ok("LTE 로 7칸(36 B)은 칸이 넘쳐 버림 (6칸까지 — app.h)", A.lte_cmd_len == 0u && fabs(A.meter.cfg.c_re_a - 0.97) < 1e-6);
        const uint8_t k6[6] = {9, 10, 11, 12, 13, 14};
        const float v6[6] = {0.93f, -120.0f, 1900.0f, 0.15f, 1.0f, 15.0f};
        ce = A.cal_events;
        m17_lte_cmd(mc, cal_multi(mc, k6, v6, 6), true);
        run_for(3);
        ok("LTE(서명된 UDP)로 6칸(31 B)은 받음 — 칸 09–0E 를 한 번에", A.cal_events == ce + 1u && fabs(A.meter.cfg.sdp_c_re_a - 0.93) < 1e-6 &&
           A.meter.cfg.sdp_c_re_min == 1900.0 && fabs(A.meter.cfg.q_start_m3h - 0.15) < 1e-7 && A.meter.cfg.flow_src == METER_SRC_HSC &&
               app_zero_mode(&A) == 15u && A.cal.has == 0x3FFFu);
        ok("  기록의 온 길 = 2 (LTE)", m17_ev(REPORT_EV_CAL, &e) >= 1 && e.ext[3] == 2u && e.ext[2] == 9u);
        dump_cal();
        ev_join();
        app_set_keys(&A, DEV_EUI, APP_EUI, APP_KEY);
        ev_join();
        run_ack(30);
        ce = A.cal_events;
        push(&F, "+EVT:RX_1:-70:8:UNICAST:10:050C3E4CCCCD\r\n");      /* 05 0C 0.2 */
        run_ack(5);
        ok("LoRa 로 온 05 0C 0.2 → 받음 · 기록의 온 길 = 1 (LoRa)", A.cal_events == ce + 1u && fabs(A.meter.cfg.q_start_m3h - 0.2) < 1e-7 &&
                                                                 m17_ev(REPORT_EV_CAL, &e) >= 1 && e.ext[3] == 1u && e.ext[2] == 12u);
        const uint8_t reset[2] = {APP_CFG_CAL, 0x00};
        ok("05 00 → 칸 01–0E 다 기본값", app_downlink(&A, APP_CFG_PORT, reset, 2) && A.cal.has == 0u && A.meter.cfg.q_start_m3h == 0.0 &&
                                         A.meter.cfg.sdp_c_re_a == 0.93671 && A.meter.cfg.flow_src == METER_SRC_AVG && app_zero_mode(&A) == 15u);
        {
            uint8_t raw[PERSIST_CAL_LEN];
            size_t got = 0;
            wake();
            ok("새 칸이 다 빠지면 저장은 다시 형식 1 (40 B) — 앞 펌웨어도 읽음", nvlog_load(&NCAL, raw, sizeof(raw), &got) == NVLOG_OK && got == 40u &&
                                                                              raw[0] == 1u);
        }
    }

    printf("12/17 앞 펌웨어가 저장한 교정값(형식 1 · 40 B · 옛 34 B) · 설정을 그대로 이어받음 (원격 갱신으로 올라감)\n");
    {
        m17_new(false, 0.0, 0.0);
        run_for(60);
        uint8_t old40[40];
        memset(old40, 0, sizeof(old40));
        old40[0] = 1u;                              /* 형식 1 */
        old40[1] = 0x09u;                           /* 칸 1 · 4 */
        const float a = 0.95f, th = 4.1f;
        uint32_t u;
        memcpy(&u, &a, 4);
        old40[2] = (uint8_t)u; old40[3] = (uint8_t)(u >> 8); old40[4] = (uint8_t)(u >> 16); old40[5] = (uint8_t)(u >> 24);
        memcpy(&u, &th, 4);
        old40[14] = (uint8_t)u; old40[15] = (uint8_t)(u >> 8); old40[16] = (uint8_t)(u >> 16); old40[17] = (uint8_t)(u >> 24);
        old40[34] = 0xB8; old40[35] = 0x0B;         /* 셀 문턱 멈춤 3000 */
        old40[36] = 0x80; old40[37] = 0x0C;         /* 다시 3200 */
        wake();
        ok("(옛 40 B 기록을 저장 자리에 씀)", nvlog_save(&NCAL, old40, 40) == NVLOG_OK);
        const double tot = A.meter.total_nm3;
        const double zp = A.settings.zero_pa;
        boot();
        ok("옛 기록: 넣은 칸 0009 · a 0.95 · 목 4.1 mm · 셀 문턱 3000/3200 그대로", A.cal.has == 0x0009u && fabs(A.meter.cfg.c_re_a - 0.95) < 1e-6 &&
           fabs(A.meter.cfg.throat_d_m - 4.1e-3) < 1e-9 && app_batt_off_mv(&A) == 3000u && app_batt_on_mv(&A) == 3200u);
        ok("새 칸은 기본값: SDP810 식 · 문턱 0(끔) · 평균 · 영점 방식 15", A.meter.cfg.sdp_c_re_a == 0.93671 && A.meter.cfg.sdp_c_re_min == 1774.0 &&
                                                                       A.meter.cfg.q_start_m3h == 0.0 && A.meter.cfg.flow_src == METER_SRC_AVG &&
                                                                       app_zero_mode(&A) == 15u);
        ok("누적 · 영점(임시) 그대로", A.meter.total_nm3 == tot && A.settings.zero_pa == zp && A.settings.zero_auto);
        const uint8_t thr[7] = {APP_CFG_BATT, 0x0B, 0xEA, 0x0C, 0x80, 0x00, 0x00};   /* 멈춤 3050 */
        (void)app_downlink(&A, APP_CFG_PORT, thr, 7);
        {
            uint8_t raw[PERSIST_CAL_LEN];
            size_t got = 0;
            wake();
            ok("새 칸을 안 쓰는 동안은 새 펌웨어가 저장해도 형식 1 (40 B) — 갱신을 되돌려도 앞 펌웨어가 읽음",
               nvlog_load(&NCAL, raw, sizeof(raw), &got) == NVLOG_OK && got == 40u && raw[0] == 1u && raw[1] == 0x09u && raw[34] == 0xEAu);
        }
        uint8_t old34[34];
        memcpy(old34, old40, 34);
        wake();
        (void)nvlog_save(&NCAL, old34, 34);
        boot();
        ok("더 옛 34 B 기록도: 교정값 그대로 · 셀 문턱 기본값", A.cal.has == 0x0009u && fabs(A.meter.cfg.c_re_a - 0.95) < 1e-6 && app_batt_off_mv(&A) == 3250u);
    }

    printf("12/17 흐름 시작 문턱을 켜면 (0C 0.2): 약한 흐름은 유량 0 · 조리는 그대로\n");
    {
        m17_new(false, 0.0, 0.0);
        run_for(60);
        uint8_t c6[6];
        cal_cmd(c6, 12, 0.2f);
        (void)app_downlink(&A, APP_CFG_PORT, c6, 6);
        const double t0 = A.meter.total_m3;
        B.s.dp_raw_pa = 3.0;                        /* 약 0.10 m³/h — 컷오프(0.05) 위, 문턱(0.20) 아래 */
        run_for(10 * 60);
        ok("문턱 아래 흐름 10분: 적산 0 · 1분 보고 유량 0 · 조리 아님", A.meter.total_m3 == t0 && last_report(&r) && r.flow_nm3h == 0.0 &&
                                                                    !(r.flags & REPORT_F_FLOWING) && fabs(r.dp_pa - 3.0) < 0.026);
        B.s.dp_raw_pa = 40.0;
        run_for(5 * 60);
        ok("조리(40 Pa)는 그대로 셈 · '흐름' 비트", A.meter.total_m3 > t0 + 0.02 && last_report(&r) && (r.flags & REPORT_F_FLOWING) && r.flow_nm3h > 0.2);
        cal_cmd(c6, 0x8C, 0.0f);
        (void)app_downlink(&A, APP_CFG_PORT, c6, 6);
        idle_gas();
        run_for(3 * 60);
        const double t1 = A.meter.total_m3;
        B.s.dp_raw_pa = 3.0;
        run_for(5 * 60);
        ok("문턱을 끄면(8C) 전처럼 약한 흐름도 셈", A.meter.total_m3 > t1 + 0.005 && A.meter.cfg.q_start_m3h == 0.0);
        idle_gas();
    }

    printf("12/17 차압 센서 둘: 한쪽이 죽으면 남은 쪽으로 · 어긋나면 종류 8 · 둘 다 못 읽으면 종류 9\n");
    {
        m17_new(true, 0.0, 0.0);
        run_for(2 * 60);
        ok("(SDP810 기준으로 영점 0 Pa 잡힘)", A.settings.zero_set && !A.settings.zero_auto && fabs(A.settings.zero_pa) < 1e-9);
        led_zero();
        B.s.dp_raw_pa = 30.0;
        B.s.dp2_pa = 30.0;
        run_for(3 * 60);
        const double t0 = A.meter.total_m3;
        run_for(60);
        const double per_min = A.meter.total_m3 - t0;
        ok("둘 다 30 Pa: 평균으로 계량 · 센서 문제 없음 (LED 빨강 2번 없음)", per_min > 0.0 && A.meter.src_last == METER_SRC_AVG && !A.meter.mm_on &&
                                                                          B.led_red2 == 0);
        B.s.dp_bad = true;                          /* HSC 가 죽음 */
        B.s.dp_raw_pa = 0.0;
        led_zero();
        const double t1 = A.meter.total_m3;
        run_for(2 * 60);
        ok("HSC 를 못 읽어도 SDP810 만으로 계량이 이어짐 · LED 는 센서 문제(빨강 2번)", A.meter.total_m3 > t1 + 1.5 * per_min * 0.9 &&
           A.meter.src_last == METER_SRC_SDP && B.led_red2 > 0 && !A.meter.bad_on);
        ok("  그 분의 보고: 차압 칸(HSC) 0 + '잘림' 비트 · SDP810 칸 30 Pa · 유량 있음", last_report(&r) && r.dp_pa == 0.0 && (r.flags & REPORT_F_CLIPPED) &&
           fabs(r.sdp_dp_pa - 30.0) < 0.011 && r.flow_nm3h > 0.2);
        B.s.dp_bad = false;
        B.s.dp_raw_pa = 30.0;
        B.s.dp2_ok = false;                         /* 이번엔 SDP810 이 죽음 */
        const double t2 = A.meter.total_m3;
        run_for(2 * 60);
        ok("SDP810 을 못 읽으면 HSC 만으로", A.meter.total_m3 > t2 + 1.5 * per_min * 0.9 && A.meter.src_last == METER_SRC_HSC);
        B.s.dp2_ok = true;

        /* 어긋남: HSC 40 · SDP810 30 Pa */
        B.s.dp_raw_pa = 40.0;
        run_for(2 * 60);
        ok("어긋난 분 2번까지는 기록 없음", m17_ev(REPORT_EV_SENS_MISMATCH, NULL) == 0);
        run_for(2 * 60);
        ok("3분 이어지면 종류 8 기록 하나: 단계 0(선 때) · 길이 0 · HSC 40.00 · SDP810 30.00 Pa · 쓰는 센서 3(작은 쪽)",
           A.meter.mm_on && m17_ev(REPORT_EV_SENS_MISMATCH, &e) == 1 && e.ext[9] == REPORT_SENS_ONSET && e.dur_s == 0u && m17_i16(&e, 4) == 4000 &&
               m17_i16(&e, 6) == 3000 && e.ext[8] == METER_SRC_MIN && e.ext[10] == 0xFF && e.ext[11] == 0xFF);
        const uint32_t on_s = e.start_s;
        ok("  시작 = 상태가 선 분 경계 (1분 보고 시각)", on_s % 60u == 0u && on_s <= B.now && B.now - on_s < 180u);
        run_for(58 * 60);
        ok("  한 시간 안엔 더 안 냄", m17_ev(REPORT_EV_SENS_MISMATCH, NULL) == 1);
        run_for(5 * 60);
        ok("  한 시간마다 하나: 단계 1 · 시작 그대로 · 길이 3600 s", m17_ev(REPORT_EV_SENS_MISMATCH, &e) == 2 && e.ext[9] == REPORT_SENS_ONGOING &&
                                                                 e.start_s == on_s && e.dur_s == 3600u);
        B.s.dp_raw_pa = 30.0;
        run_for(2 * 60);
        ok("  맞는 분 2번까지는 그대로", A.meter.mm_on && m17_ev(REPORT_EV_SENS_MISMATCH, NULL) == 2);
        run_for(2 * 60);
        ok("  3분 맞으면 풀림 기록: 단계 2 · 시작 그대로 · 길이 = 이어진 시간 · 다시 평균", !A.meter.mm_on && m17_ev(REPORT_EV_SENS_MISMATCH, &e) == 3 &&
           e.ext[9] == REPORT_SENS_END && e.start_s == on_s && e.dur_s >= 3600u + 5u * 60u && e.dur_s <= 3600u + 9u * 60u && e.ext[8] == METER_SRC_AVG &&
               m17_i16(&e, 4) == 3000);

        /* 둘 다 못 읽음 */
        idle_gas();
        B.s.dp2_pa = 0.0;
        run_for(3 * 60);
        const double t3 = A.meter.total_m3;
        B.sensors_ok = false;
        B.s.dp_bad = true;
        B.s.dp2_ok = false;
        led_zero();
        run_for(2 * 60);
        ok("둘 다 못 읽는 분 2번까지는 기록 없음", m17_ev(REPORT_EV_SENS_BAD, NULL) == 0 && !A.meter.bad_on);
        run_for(2 * 60);
        ok("3분 이어지면 종류 9 기록: 단계 0 · 까닭 05(HSC · SDP810 못 읽음) · 차압 값 없음(8000) · LED 빨강 2번",
           A.meter.bad_on && m17_ev(REPORT_EV_SENS_BAD, &e) == 1 && e.ext[9] == REPORT_SENS_ONSET && e.ext[8] == 0x05 && e.ext[4] == 0x80 &&
               e.ext[5] == 0x00 && e.ext[6] == 0x80 && e.ext[7] == 0x00 && B.led_red2 > 0);
        const uint32_t bad_s = e.start_s;
        ok("  그동안 적산 0 · 1분 보고는 '모자람' 비트", A.meter.total_m3 == t3 && last_report(&r) && (r.flags & REPORT_F_INCOMPLETE));
        run_for(62 * 60);
        ok("  한 시간 뒤 단계 1 하나 더", m17_ev(REPORT_EV_SENS_BAD, &e) == 2 && e.ext[9] == REPORT_SENS_ONGOING && e.start_s == bad_s && e.dur_s == 3600u);
        B.sensors_ok = true;
        B.s.dp_bad = false;
        B.s.dp2_ok = true;
        run_for(4 * 60);
        ok("  3분 읽히면 풀림 기록: 단계 2 · 길이 = 이어진 시간", !A.meter.bad_on && m17_ev(REPORT_EV_SENS_BAD, &e) == 3 && e.ext[9] == REPORT_SENS_END &&
                                                           e.start_s == bad_s && e.dur_s > 3600u);
        ok("  정압 센서만 못 읽은 것(가짜 보드 기본)은 '둘 다 나쁨' 으로 안 셈", A.meter.bad_count == 1u);
        B.sensors_ok = false;                       /* 차압은 읽히는데 정압이 죽음 → 읽기 실패지만 차압 센서 탓이 아님 */
        run_for(5 * 60);
        ok("  (정압 실패 5분: 상태 안 섬)", !A.meter.bad_on && A.meter.bad_count == 1u);
        B.sensors_ok = true;
    }

    printf("12/17 방출 기준: 안 넣었으면 배우기 · 명령 03 으로 넣으면 그 값 · 0 으로 되돌리면 다시 배우기\n");
    {
        const uint8_t vset[3] = {APP_CFG_VENT_P, 0x03, 0xD5};
        const uint8_t vback[3] = {APP_CFG_VENT_P, 0x00, 0x00};
        ok("03 981 → 배우기 끔", app_downlink(&A, APP_CFG_PORT, vset, 3) && !A.meter.cfg.vent_learn && A.meter.cfg.vent_p_pa == 981.0);
        boot();
        ok("다시 켜도 넣은 값 · 배우기 끔", !A.meter.cfg.vent_learn && A.meter.cfg.vent_p_pa == 981.0);
        ok("03 0 → 다시 배우기", app_downlink(&A, APP_CFG_PORT, vback, 3) && A.meter.cfg.vent_learn);
    }
}

/* ---------- 12/17 둘째 묶음: 시계 맞춤 · 켜짐 · LTE 연결 요약 기록 (종류 12–14) · 간격 늘리기 · LTE 표식 · 링 없이 보내기 · A/T 줄 서명 ---------- */
static uint32_t k_get(void *c) { (void)c; return KEEPW; }
static void k_set(void *c, uint32_t v) { (void)c; KEEPW = v; }
static const app_keep_t KEEP = {k_get, k_set, NULL};
#define FWV 0x6941F2A0u

/* 링의 포트 9 기록 중 그 종류의 수 · 마지막 것 */
static int ring_kind_n(uint8_t kind, report_event_t *last)
{
    int n = 0;
    wake();
    for (uint32_t q = RING.oldest_seq; q < RING.next_seq; q++) {
        ring_rec_t rec;
        report_event_t e;
        if (ring_read(&RING, q, &rec) == RING_OK && rec.port == REPORT_EVENT_PORT && report_event_decode(rec.report, rec.len, &e) && e.kind == kind) {
            n++;
            if (last != NULL) {
                *last = e;
            }
        }
    }
    (void)w25q_sleep(&DEV);
    return n;
}
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* 묶음을 켠 때(up_s)를 적으며 돌림 */
static uint32_t hb_t[24];
static int hb_tn;
static void bo_run(uint32_t secs)
{
    const uint32_t end = B.now + secs;
    while (B.now < end) {
        const uint32_t s0 = A.hb_sessions;
        sq_tick();
        if (A.hb_sessions != s0 && hb_tn < 24) {
            hb_t[hb_tn++] = A.hb_start_s;
        }
    }
}
/* 묶음이 하나 더 켜질 때까지 (최대 limit 초) → 그 묶음이 끝나고 LTE 가 꺼질 때까지 */
static void bo_next(uint32_t limit)
{
    const uint32_t s0 = A.hb_sessions, end = B.now + limit;
    while (A.hb_sessions == s0 && B.now < end) {
        bo_run(1);
    }
    for (int g = 0; g < 900 && (A.hb_on || lte_busy(&LT)); g++) {
        bo_run(1);
    }
}

/* MCU 만 다시 켬 (플래시 · 백업 칸 · 가짜 서버 S2 는 그대로, LTE 모듈은 새로 = 같이 꺼졌다 켜짐). 켠 까닭 · 길 · 간격 늘리기를 main 처럼 넣음 */
static bool bk_no_lora;         /* LTE 전용 빌드처럼 LoRa 를 시작하지 않음 (키는 넣음 — DevEUI) */
static void bk_boot(uint8_t cause, bool udp, bool backoff, bool trial)
{
    static const uint8_t key[32] = {7, 1, 8, 2, 8, 1, 8, 2, 8, 4, 5, 9, 0, 4, 5, 2, 3, 5, 3, 6, 0, 2, 8, 7, 4, 7, 1, 3, 5, 2, 6, 6};
    fake_lte_new(&FL, &B.now);
    lte_io_t lio;
    fake_lte_io(&FL, &lio);
    lte_init(&LT, &lio);
    gmudp_derive(key, &FL.udp_keys);
    fresh();
    boot();
    app_set_keep(&A, &KEEP);
    const app_boot_t bi = {cause, cause == APP_BOOT_FAULT ? 2u : 0u, cause == APP_BOOT_FAULT || cause == APP_BOOT_IWDG ? 2u : 0u,
                           cause == APP_BOOT_FAULT ? 0x0800C1A4u : 0u};
    app_set_boot_info(&A, &bi);
    (void)app_set_keys(&A, DEV_EUI, APP_EUI, APP_KEY);
    if (!bk_no_lora) {
        (void)app_lora_start(&A);
        push(&F, "+EVT:JOINED\r\n");
        F.joined = true;
    }
    app_set_fw_version(&A, FWV);
    if (trial) {
        app_ota_note(&A, APP_OTA_ST_TRIAL, FWV);
    }
    if (udp) {
        (void)app_set_lte_udp(&A, "udp.example.com", 8092, key);
    } else {
        (void)app_set_lte_link(&A, "h.example.com", "/lte/tok");
    }
    app_set_lte_hourly(&A, true);
    if (backoff) {
        app_set_lte_backoff(&A, true);
    }
    FL.body_cb = s2_reply;
    FL.body_ctx = &S2;
    s2_active = true;
}
/* 새 칩 · 새 가짜 서버로 처음 켬 */
static void bk_new(uint8_t cause, bool udp, bool backoff)
{
    chip_new();
    memset(&B, 0, sizeof(B));
    B.now = 1794819600u + 7u;
    B.time_ok = true;
    idle_gas();
    B.batt = 3700;
    B.sensors_ok = true;
    KEEPW = 0u;
    memset(&S2, 0, sizeof(S2));
    S2.ack_on = true;
    memset(&SQ, 0, sizeof(SQ));
    hb_tn = 0;
    bk_boot(cause, udp, backoff, false);
    S2.base = S2.next = A.counter.report_seq;
}

static void test_1217b(void)
{
    printf("켜짐 기록 (종류 13, 12/17): 켤 때 하나 · 24시간마다 '주기' 하나 · 첫 1분 보고 비트는 그대로\n");
    {
        bk_new(APP_BOOT_FAULT, false, false);
        FL.body_cb = NULL;
        app_set_lte_hourly(&A, false);              /* LTE 없이 — 기록만 봄 */
        sq_run(3);
        report_event_t e;
        ok("첫 걸음에 종류 13 하나: 까닭 3(오류) · 코드 2 · 이어서 2 · 표식 없음 · 주소 · 판 번호", ring_kind_n(REPORT_EV_BOOT, &e) == 1 &&
           e.ext[0] == 0x33 && e.ext[1] == 2u && e.ext[2] == 2u && e.ext[3] == 0u && be32(&e.ext[4]) == 0x0800C1A4u && be32(&e.ext[8]) == FWV &&
           e.start_s >= 1794819600u && e.start_s < 1794819600u + 12u && A.boot_events == 1u);
        ok("이벤트 순번 0 을 씀 (새 계량기) · LoRa 포트 9 로도 나갈 차례", e.seq == 0u && A.counter.evt_seq >= 1u);
        sq_run(3 * 60);
        report_t r;
        bool got = false;
        wake();
        for (uint32_t q = RING.oldest_seq; q < RING.next_seq && !got; q++) {
            ring_rec_t rec;
            got = ring_read(&RING, q, &rec) == RING_OK && rec.port == RING_PORT_REPORT && report_decode(rec.report, rec.len, &r);
        }
        ok("첫 1분 보고의 BOOT · FAULT_RESET 비트는 전과 같음", got && (r.flags & REPORT_F_BOOT) != 0u && (r.flags & REPORT_F_FAULT_RESET) != 0u);
        /* 시험용 링은 4섹터(256칸 ≈ 4시간)라 하루 뒤엔 첫 기록이 밀려 나감 → 수는 app 셈으로, 내용은 낸 직후 링에서 */
        sq_run(24u * 3600u - 600u);
        ok("24시간 전까지는 더 안 냄", A.boot_events == 1u);
        for (int g = 0; g < 1200 && A.boot_events == 1u; g++) {
            sq_tick();
        }
        const uint32_t up2 = A.up_s;
        sq_run(3);
        ok("24시간 뒤 '주기' 하나: 까닭 6 + 켠 까닭 3 (0x36) · 같은 코드 · 주소 · 판 번호", A.boot_events == 2u && up2 == APP_BOOT_EVT_DAY_S &&
           ring_kind_n(REPORT_EV_BOOT, &e) == 1 && e.ext[0] == 0x36 && e.ext[1] == 2u && be32(&e.ext[4]) == 0x0800C1A4u && be32(&e.ext[8]) == FWV);
        sq_run(24u * 3600u);
        ok("그다음 24시간 뒤 또 하나", A.boot_events == 3u);
        /* 전원으로 켜짐: FAULT_RESET 없음 */
        bk_new(APP_BOOT_POWER, false, false);
        sq_run(3 * 60);
        ok("전원으로 켜짐: 까닭 0 · 표시 0 · 첫 보고는 BOOT 만", ring_kind_n(REPORT_EV_BOOT, &e) == 1 && e.ext[0] == 0x00 && e.ext[3] == 0u &&
           last_report(&r) && (r.flags & REPORT_F_FAULT_RESET) == 0u);
        /* app_set_boot_info 를 안 부르면 안 나감 (다른 맥 시험이 그대로인 까닭) */
        sq_boot();
        sq_run(3 * 60);
        ok("켠 까닭을 안 넣은 app 은 켜짐 기록을 안 냄", ring_kind_n(REPORT_EV_BOOT, NULL) == 0 && A.boot_events == 0u);
        s2_off();
    }

    printf("시계 맞춤 기록 (종류 12, 12/17): 고칠 때만 · 2 s 안쪽은 안 냄\n");
    {
        sq_boot();
        B.time_ok = false;                          /* 안 맞춘 시계 (전원이 완전히 나갔다 옴) */
        s2_hourly();
        const uint32_t old0 = B.now;
        S2.t_line = B.now + 86400u * 30u;
        const uint32_t want = S2.t_line;
        for (int g = 0; g < 4000 && !A.time_synced; g++) {
            sq_tick();
        }
        sq_run(5);
        report_event_t e;
        const int n1 = ring_kind_n(REPORT_EV_CLOCK, &e);
        ok("LTE T 줄로 맞춤 → 종류 12 하나: 앞 · 새 시각 · 안 맞춘 시계였음 · 온 길 2(LTE) · 시작 = 새 시각", A.time_synced && n1 == 1 &&
           A.clock_events == 1u && be32(&e.ext[0]) >= old0 && be32(&e.ext[0]) < old0 + 600u && be32(&e.ext[4]) >= want &&
           be32(&e.ext[4]) < want + 120u && e.start_s == be32(&e.ext[4]) && e.ext[8] == 1u && e.ext[9] == REPORT_CLOCK_LTE);
        ok("(새 − 앞) = 실제로 뛴 초", be32(&e.ext[4]) - be32(&e.ext[0]) >= 86400u * 30u - 600u && be32(&e.ext[4]) - be32(&e.ext[0]) <= 86400u * 30u);
        /* 2 s 안쪽: 서버가 매시간 T 줄을 실어도 기록은 안 남 */
        const uint32_t sy0 = A.time_syncs;
        for (int h = 0; h < 3; h++) {
            S2.t_line = B.now + 3600u + 301u;       /* 다음 묶음 때쯤의 시각 ±몇 초 — 아래에서 묶음 직전에 다시 맞춤 */
            const uint32_t s0 = A.hb_sessions;
            for (int g = 0; g < 4000 && A.hb_sessions == s0; g++) {
                S2.t_line = B.now + 1u;             /* 대답이 만들어질 때의 '지금' — 어긋남 0–2 s */
                sq_tick();
            }
            for (int g = 0; g < 600 && (A.hb_on || lte_busy(&LT)); g++) {
                S2.t_line = B.now + 1u;
                sq_tick();
            }
        }
        ok("어긋남 2 s 안쪽인 T 줄 세 번: 맞춘 것으로는 치지만(다음 맞춤 미룸) 기록은 안 냄", A.time_syncs > sy0 && A.clock_events == 1u &&
           ring_kind_n(REPORT_EV_CLOCK, NULL) == 1);
        /* 맞춘 시계에서 37 s 어긋남 → 기록 하나 · '안 맞춘 시계' 표시 없음 */
        {
            const uint32_t s0 = A.hb_sessions;
            for (int g = 0; g < 4000 && A.hb_sessions == s0; g++) {
                S2.t_line = B.now + 37u;
                sq_tick();
            }
            for (int g = 0; g < 600 && (A.hb_on || lte_busy(&LT)); g++) {
                if (A.clock_events == 1u) {
                    S2.t_line = B.now + 37u;
                } else {
                    S2.t_line = 0u;                 /* 한 번 고친 뒤엔 그만 */
                }
                sq_tick();
            }
            sq_run(5);
        }
        /* (시험에선 앞으로만 뜀 — 가짜 LTE 모듈이 같은 시계를 써서 뒤로 뛰면 모듈이 꺼진 것으로 보임. 뒤로 뛸 때의 바이트는 test_report.c) */
        ok("맞춘 시계가 37 s 늦어 있었음 → 종류 12 하나 더: 새 − 앞 ≈ +37 · '안 맞춘 시계' 표시 0", ring_kind_n(REPORT_EV_CLOCK, &e) == 2 &&
           A.clock_events == 2u && e.ext[8] == 0u && e.ext[9] == REPORT_CLOCK_LTE && be32(&e.ext[4]) - be32(&e.ext[0]) >= 34u &&
           be32(&e.ext[4]) - be32(&e.ext[0]) <= 40u);
        ok("서버가 두 기록을 LTE 줄로도 받음 (포트 9)", S2.p9 >= 2 && A.evt_lte_sent >= 2u);
        S2.t_line = 0u;
        s2_off();
        /* LoRa 망 시각 */
        sq_boot();
        SQ.auto_join = true;
        sq_run(5 * 60);
        const uint32_t real = B.now + 7200u;
        lp_civil_t c;
        lp_civil_from_unix(real, &c);
        snprintf(F.ltime, sizeof(F.ltime), "%02uh%02um%02us on %02u/%02u/%04u", c.hour, c.min, c.sec, c.month, c.day, c.year);
        A.time_synced = false;
        const uint32_t ce0 = A.clock_events;
        sq_run(5 * 60);
        sq_run(5);                                  /* 시계가 뛰어 위 5분이 맞춘 걸음에서 끝남 — 기록은 다음 걸음에 링으로 */
        ok("LoRa 망 시각으로 맞춤 → 종류 12 · 온 길 1(LoRa)", A.time_synced && A.clock_events == ce0 + 1u && ring_kind_n(REPORT_EV_CLOCK, &e) >= 1 &&
           e.ext[9] == REPORT_CLOCK_LORA && be32(&e.ext[4]) >= real && be32(&e.ext[4]) < real + 400u);
        B.set_time_fail = true;
        A.time_synced = false;
        lp_civil_from_unix(B.now + 7200u, &c);
        snprintf(F.ltime, sizeof(F.ltime), "%02uh%02um%02us on %02u/%02u/%04u", c.hour, c.min, c.sec, c.month, c.day, c.year);
        sq_run(3 * 60);
        ok("RTC 쓰기 실패면 기록도 안 냄", !A.time_synced && A.clock_events == ce0 + 1u);
        B.set_time_fail = false;
        F.ltime[0] = '\0';
    }

    printf("서버 · 망 실패: 간격 늘리기 1 → 2 → 4 → 6 → 6시간 · 대답을 받으면 1시간 · 연결 요약 (종류 14)\n");
    {
        bk_new(APP_BOOT_POWER, false, true);
        const uint32_t reg0 = FL.reg_after;
        FL.reg_after = 100000000u;                  /* 망 등록이 안 됨 */
        bo_run(22u * 3600u);
        printf("       (묶음을 켠 때:");
        for (int i = 0; i < hb_tn; i++) {
            printf(" %lu", (unsigned long)hb_t[i]);
        }
        printf(" s · 실패 %lu · 이어서 %u)\n", (unsigned long)A.ls_failed, (unsigned)A.ls_streak);
        ok("첫 묶음은 켠 뒤 5분", hb_tn >= 1 && hb_t[0] == APP_LTE_HOUR_FIRST_S);
        ok("실패가 이어지면 간격 1 · 2 · 4 · 6 · 6시간 (켠 때부터)", hb_tn == 6 && hb_t[1] - hb_t[0] == 3600u && hb_t[2] - hb_t[1] == 7200u &&
           hb_t[3] - hb_t[2] == 14400u && hb_t[4] - hb_t[3] == 21600u && hb_t[5] - hb_t[4] == 21600u);
        ok("실패 여섯 번을 셈 · 백업 칸에도 (이어진 실패 6 · 표식 지움)", A.ls_failed == 6u && A.ls_fails == 6u && A.ls_streak == 6u &&
           KEEPW == (APP_KEEP_MAGIC | (6u << 8)) && A.ls_sums == 0u && ring_kind_n(REPORT_EV_LTE, NULL) == 0);
        ok("결과는 전처럼 LoRa 포트 2 로도 (실패마다)", SQ.port2 == 6);
        ok("함수: 이어진 실패 0 · 1 → 1 h, 2 → 2 h, 3 → 4 h, 4 · 99 → 6 h", app_lte_backoff_s(0u) == 3600u && app_lte_backoff_s(1u) == 3600u &&
           app_lte_backoff_s(2u) == 7200u && app_lte_backoff_s(3u) == 14400u && app_lte_backoff_s(4u) == 21600u && app_lte_backoff_s(99u) == 21600u &&
           app_lte_backoff_step(4u) == 3u);
        FL.reg_after = reg0;                        /* 망이 돌아옴 */
        const int p9 = S2.p9;
        bo_next(7u * 3600u);
        sq_run(10);
        report_event_t e;
        ok("다음 묶음(6시간 뒤)에서 대답을 받음 → 이어진 실패 0 · 백업 칸도", hb_tn == 7 && hb_t[6] - hb_t[5] == 21600u && A.ls_streak == 0u &&
           KEEPW == APP_KEEP_MAGIC && A.hb_ok >= 1u);
        ok("연결 요약(종류 14) 하나: 실패 6 · 이어서 6 · 단계 3 + 간격 늘리기 켬(0x23) · 마지막 실패 = 망 등록 안 됨(5) · 데이터 0 · 오류 0",
           ring_kind_n(REPORT_EV_LTE, &e) == 1 && A.ls_sums == 1u && e.ext[0] == 0u && e.ext[1] == 6u && e.ext[2] == 6u && e.ext[3] == 0x23 &&
           e.ext[4] == (uint8_t)LTE_R_NO_NET && e.ext[5] == (uint8_t)LTE_D_NONE && e.ext[6] == 0u && e.ext[7] == 0u && e.ext[9] == 0xFF);
        const uint32_t on = (uint32_t)e.ext[10] << 8 | e.ext[11];
        printf("       (요약: 신호 %u · 켜 둔 %lu s)\n", (unsigned)e.ext[8], (unsigned long)on);
        ok("신호 = 이번 연결에서 읽은 +CSQ 18 · 켜 둔 초 = 실패 여섯 번(망 찾기 180 s 남짓씩) + 이번 연결", e.ext[8] == 18u && on > 6u * 180u && on < 6u * 260u + 120u);
        ok("그 요약이 같은 연결에서 LTE 줄로 나감", S2.p9 > p9);
        bo_next(2u * 3600u);
        ok("그 뒤로는 다시 1시간마다", hb_tn == 8 && hb_t[7] - hb_t[6] == 3600u && A.ls_streak == 0u);
        ok("실패가 없으면 요약을 더 안 냄 (하루 한 번만)", ring_kind_n(REPORT_EV_LTE, NULL) == 1);
        /* 한 번 실패하고 바로 됨: 간격은 그대로 1시간 · 요약은 하나 */
        FL.reg_after = 100000000u;
        bo_next(2u * 3600u);
        FL.reg_after = reg0;
        bo_next(2u * 3600u);
        sq_run(10);
        ok("한 번만 실패: 다음 묶음은 1시간 뒤 그대로 · 요약 하나 더 (실패 1 · 단계 0)", hb_tn == 10 && hb_t[9] - hb_t[8] == 3600u &&
           ring_kind_n(REPORT_EV_LTE, &e) == 2 && e.ext[1] == 1u && e.ext[2] == 1u && e.ext[3] == 0x20);
        s2_off();
    }

    printf("간격 늘리기를 안 켠 판 (PCB3_2): 실패해도 늘 1시간 · 요약만 나감\n");
    {
        bk_new(APP_BOOT_POWER, false, false);
        const uint32_t reg0 = FL.reg_after;
        FL.reg_after = 100000000u;
        bo_run(4u * 3600u + 600u);
        ok("실패가 이어져도 1시간마다 (전과 같음)", hb_tn == 5 && hb_t[0] == 300u && hb_t[1] - hb_t[0] == 3600u && hb_t[2] - hb_t[1] == 3600u &&
           hb_t[3] - hb_t[2] == 3600u && hb_t[4] - hb_t[3] == 3600u && A.ls_streak == 5u);
        FL.reg_after = reg0;
        bo_next(2u * 3600u);
        sq_run(10);
        report_event_t e;
        ok("대답을 받으면 요약 하나: 실패 5 · 이어서 5 · 단계 0 · 간격 늘리기 표시 없음", hb_t[5] - hb_t[4] == 3600u && ring_kind_n(REPORT_EV_LTE, &e) == 1 &&
           e.ext[1] == 5u && e.ext[2] == 5u && e.ext[3] == 0x00);
        s2_off();
    }

    printf("실패의 종류: 서버가 대답 안 함 (UDP — 서명 맞는 대답 없음) · 모듈이 안 켜짐\n");
    {
        bk_new(APP_BOOT_POWER, true, true);
        FL.no_reply = true;
        FL.udp_lose = 1000;                         /* 대답 패킷이 다 사라짐 */
        bo_next(3600u);
        ok("UDP: 대답을 한 번도 못 받고 끝남 → 실패 · 결과 0 · 데이터 9(연결 끊김) · 오류 3(서명 맞는 대답 없음)", A.ls_failed == 1u && A.ls_streak == 1u &&
           A.ls_code == (uint8_t)LTE_R_OK && A.ls_data == (uint8_t)LTE_D_LINK_LOST && A.ls_err == 3u);
        FL.no_reply = false;
        FL.udp_lose = 0;
        FL.dead = true;                             /* 모듈에 전원이 안 들어옴 */
        bo_next(2u * 3600u);
        ok("모듈이 안 켜짐 → 실패 · 결과 1(안 켜짐) · 다음 묶음은 2시간 뒤", A.ls_failed == 2u && A.ls_streak == 2u && A.ls_code == (uint8_t)LTE_R_NO_POWER &&
           hb_tn == 2 && hb_t[1] - hb_t[0] == 3600u && (int32_t)(A.hb_next_s - hb_t[1]) == 7200);
        FL.dead = false;
        bo_next(3u * 3600u);
        sq_run(10);
        report_event_t e;
        ok("되면: 요약에 UDP 표시(0x40) · 단계 1(2 h) · 마지막 실패 1/0", hb_tn == 3 && hb_t[2] - hb_t[1] == 7200u && ring_kind_n(REPORT_EV_LTE, &e) == 1 &&
           e.ext[1] == 2u && e.ext[2] == 2u && e.ext[3] == 0x61 && e.ext[4] == (uint8_t)LTE_R_NO_POWER && A.ls_streak == 0u);
        s2_off();
    }

    printf("LTE 표식 (16b): 모듈을 켜는 · 쓰는 중에 재시작되면 다음 켬이 실패로 세고 첫 묶음을 미룸\n");
    {
        bk_new(APP_BOOT_POWER, false, true);
        bo_run(APP_LTE_HOUR_FIRST_S - 2u);
        ok("묶음 전: 표식 없음 (백업 칸 = 표시만 · 아직 안 적었으면 0)", (KEEPW & APP_KEEP_MARK) == 0u && !lte_busy(&LT));
        bo_run(6);
        ok("모듈을 켜는 중: 표식이 적혀 있음", lte_busy(&LT) && A.hb_on && KEEPW == (APP_KEEP_MAGIC | APP_KEEP_MARK));
        /* 여기서 전압이 꺼짐 (BOR) → 켠 까닭 '전원' · 백업 칸은 남음 */
        bk_boot(APP_BOOT_POWER, false, true, false);
        ok("다시 켜짐: 표식이 남아 있었음 → 실패 1 로 셈 · 표식 지움 · 이어진 실패 1 · 이어서 켜진 수 1", A.boot_mark && A.boot_mark_counted &&
           A.ls_streak == 1u && A.ls_fails == 1u && A.ls_code == REPORT_LTE_CODE_MARK && A.ls_data == APP_BOOT_POWER &&
           KEEPW == (APP_KEEP_MAGIC | (1u << 16) | (1u << 8)));
        ok("첫 묶음은 5분 뒤가 아니라 1시간 뒤", A.hb_next_s == 3600u);
        hb_tn = 0;
        bo_run(3600u - 2u);
        report_event_t e;
        ok("그동안 LTE 를 안 켬 · 켜짐 기록(종류 13)의 표시 = 표식 남음 + 실패로 셈 + 이어서 1 (0x13)", hb_tn == 0 && FL.presses == 0 &&
           ring_kind_n(REPORT_EV_BOOT, &e) == 2 && e.ext[0] == 0x00 && e.ext[3] == 0x13);
        bo_run(8);
        ok("1시간 뒤 켬 · 다시 표식", hb_tn == 1 && hb_t[0] == 3600u && (KEEPW & APP_KEEP_MARK) != 0u);
        bk_boot(APP_BOOT_POWER, false, true, false);    /* 또 꺼짐 */
        ok("두 번째: 이어진 실패 2 → 첫 묶음 2시간 뒤 · 이어서 켜진 수 2", A.ls_streak == 2u && A.hb_next_s == 7200u &&
           KEEPW == (APP_KEEP_MAGIC | (2u << 16) | (2u << 8)));
        bk_boot(APP_BOOT_POWER, false, true, false);    /* LTE 를 켜기 전에(표식 없이) 그냥 다시 켜짐 */
        ok("표식 없이 다시 켜지면 안 셈: 첫 묶음 5분 · 이어진 실패는 그대로 2 · 이어서 켜진 수 0", !A.boot_mark && A.ls_streak == 2u &&
           A.hb_next_s == APP_LTE_HOUR_FIRST_S && KEEPW == (APP_KEEP_MAGIC | (2u << 8)));
        hb_tn = 0;
        const int p9 = S2.p9;
        bo_next(3600u);
        sq_run(10);
        ok("그 묶음이 되면: 표식 지움 · 이어진 실패 0 · 연결 요약 (RAM 실패 0 · 이어서 2 · 단계 1)", hb_tn == 1 && KEEPW == APP_KEEP_MAGIC &&
           ring_kind_n(REPORT_EV_LTE, &e) == 1 && e.ext[1] == 0u && e.ext[2] == 2u && e.ext[3] == 0x21 && e.ext[4] == REPORT_LTE_NONE && S2.p9 > p9);
        s2_off();

        /* 표식 + 켜지자마자 되는 경우: 요약의 마지막 실패 = 표식(0xF0) · 켠 까닭 */
        bk_new(APP_BOOT_POWER, false, true);
        bo_run(APP_LTE_HOUR_FIRST_S + 4u);
        bk_boot(APP_BOOT_IWDG, false, true, false);     /* LTE 중 워치독 */
        ok("워치독으로 다시 켜짐 + 표식: 실패로 셈 · 첫 보고 비트 FAULT_RESET 은 전과 같음", A.boot_mark_counted && A.ls_streak == 1u &&
           (A.boot_flags & REPORT_F_FAULT_RESET) != 0u && A.hb_next_s == 3600u);
        hb_tn = 0;
        bo_next(2u * 3600u);
        sq_run(10);
        ok("1시간 뒤 묶음이 됨 → 요약: 실패 1 · 이어서 1 · 마지막 실패 0xF0 · 켠 까닭 2(워치독)", hb_tn == 1 && hb_t[0] == 3600u &&
           ring_kind_n(REPORT_EV_LTE, &e) == 1 && e.ext[1] == 1u && e.ext[2] == 1u && e.ext[4] == REPORT_LTE_CODE_MARK && e.ext[5] == APP_BOOT_IWDG);
        s2_off();

        /* 일부러 다시 켠 것은 안 셈 */
        bk_new(APP_BOOT_POWER, false, true);
        bo_run(APP_LTE_HOUR_FIRST_S + 4u);
        bk_boot(APP_BOOT_PIN, false, true, false);
        ok("리셋 핀(디버거 · 버튼)으로 다시 켜짐 + 표식: 안 셈 · 첫 묶음 5분 · 표식은 지움", A.boot_mark && !A.boot_mark_counted && A.ls_streak == 0u &&
           A.hb_next_s == APP_LTE_HOUR_FIRST_S && KEEPW == APP_KEEP_MAGIC);
        sq_run(3);
        ok("켜짐 기록 표시 = 표식 남음만 (0x01) · 까닭 1", ring_kind_n(REPORT_EV_BOOT, &e) == 2 && e.ext[0] == 0x11 && e.ext[3] == 0x01);
        bo_run(APP_LTE_HOUR_FIRST_S + 4u);
        bk_boot(APP_BOOT_SOFT, false, true, false);
        ok("소프트웨어 재시작(원격 갱신이 은행을 바꿈 등) + 표식: 안 셈 · 첫 묶음 5분", !A.boot_mark_counted && A.hb_next_s == APP_LTE_HOUR_FIRST_S);
        /* 원격 갱신 시험 중인 판: 세기는 하되 첫 묶음은 5분 그대로 (30분 안에 보고를 내야 확정) */
        bo_run(APP_LTE_HOUR_FIRST_S + 4u);
        bk_boot(APP_BOOT_POWER, false, true, true);
        ok("시험 중인 판 + 표식: 실패로 세지만 첫 묶음은 5분 뒤", A.boot_mark_counted && A.ota_trial && A.ls_streak == 1u &&
           A.hb_next_s == APP_LTE_HOUR_FIRST_S);
        sq_run(3);
        ok("켜짐 기록 표시에 시험 중(0x08)", ring_kind_n(REPORT_EV_BOOT, &e) == 4 && (e.ext[3] & 0x0F) == 0x0B);
        /* 간격 늘리기를 안 켠 판: 세고 보이기만 */
        bo_run(APP_LTE_HOUR_FIRST_S + 4u);
        bk_boot(APP_BOOT_POWER, false, false, false);
        ok("간격 늘리기 끈 판 + 표식: 세지만 첫 묶음 5분 (PCB3_2 는 전과 같음)", A.boot_mark_counted && A.hb_next_s == APP_LTE_HOUR_FIRST_S);
        /* 백업 칸이 지워짐 (전원이 완전히 나감) */
        bo_run(APP_LTE_HOUR_FIRST_S + 4u);
        KEEPW = 0u;
        bk_boot(APP_BOOT_POWER, false, true, false);
        ok("백업 칸이 0 (전원이 완전히 나갔다 옴): 표식 없음 · 처음부터", !A.boot_mark && A.ls_streak == 0u && A.hb_next_s == APP_LTE_HOUR_FIRST_S &&
           KEEPW == 0u);
        /* 옛 판이 남긴 모르는 값 */
        KEEPW = 0x12345601u;
        bk_boot(APP_BOOT_POWER, false, true, false);
        ok("표시가 다른 값(옛 판 · 쓰레기)은 무시", !A.boot_mark && A.ls_streak == 0u && A.hb_next_s == APP_LTE_HOUR_FIRST_S);
        s2_off();
    }

    printf("원격 갱신이 은행을 바꾸며 다시 켤 때는 표식을 먼저 지움 (새 판이 'LTE 중 재시작' 으로 세지 않게)\n");
    {
        const uint32_t RUN = 0x6B0E5000u, NEW = 0x6B0E6000u;
        bk_new(APP_BOOT_POWER, false, true);
        ota_fresh(100, NEW, RUN);                   /* 갱신 붙임 · 가짜 LTE 새로 · 가짜 갱신 서버 */
        ota_run(60);
        push(&F, "+EVT:RX_1:-70:8:UNICAST:10:076B0E60000012C002\r\n");
        ota_tick(true);
        for (int g = 0; g < 60 && !lte_link_up(&LT); g++) {
            ota_tick(true);
        }
        ok("받는 동안(LTE 켜 둠) 표식이 적혀 있음", lte_busy(&LT) && (KEEPW & APP_KEEP_MARK) != 0u);
        (void)ota_until(OTA_READY, 1200);
        for (int i = 0; i < 20 && OF.activates == 0; i++) {
            ota_tick(true);
        }
        ok("은행을 바꾸는 순간에는 표식이 지워져 있음 (LTE 는 아직 켜져 있어도)", OF.activates == 1 && (OF.keep_at_act & APP_KEEP_MARK) == 0u &&
           (OF.keep_at_act & APP_KEEP_MAGIC_MASK) == APP_KEEP_MAGIC);
        /* 보드에선 여기서 다시 켜짐: 새 판 · 켠 까닭 소프트웨어 · 시험 중 */
        KEEPW = OF.keep_at_act;
        bk_boot(APP_BOOT_SOFT, false, true, true);
        ok("새 판으로 켜짐: 표식 없음 · 실패로 안 셈 · 첫 묶음 5분 뒤 (30분 안에 보고 → 확정)", !A.boot_mark && !A.boot_mark_counted && A.ls_streak == 0u &&
           A.hb_next_s == APP_LTE_HOUR_FIRST_S);
        bo_next(600u);
        ok("5분 뒤 묶음이 서버 대답을 받음 (main 이 확정에 쓰는 LTE 200 셈)", A.hb_sessions == 1u && LT.link_ok > 0u && A.hb_ok == 1u);
        s2_off();
        /* 은행 바꾸기가 실패하고 돌아오면 표식을 되돌려 둠 (LTE 가 아직 켜져 있음) */
        bk_new(APP_BOOT_POWER, false, true);
        ota_fresh(100, NEW, RUN);
        OF.act_fail = true;
        ota_run(60);
        push(&F, "+EVT:RX_1:-70:8:UNICAST:10:076B0E60000012C002\r\n");
        ota_tick(true);
        (void)ota_until(OTA_READY, 1200);
        for (int i = 0; i < 20 && OF.activates == 0; i++) {
            ota_tick(true);
        }
        ok("바꾸기 실패: 표식을 되돌림 (LTE 켜 둔 채) → 켬이 끝나면 지움", OF.activates == 1 && lte_busy(&LT) && (KEEPW & APP_KEEP_MARK) != 0u);
        for (int g = 0; g < 1200 && (A.hb_on || lte_busy(&LT)); g++) {
            ota_tick(true);                         /* 실패 상태를 올리고 · 그사이 시작된 5분 묶음까지 끝나 LTE 가 꺼질 때까지 */
        }
        ok("  (LTE 가 꺼진 뒤 표식 없음)", !lte_busy(&LT) && !FL.on && (KEEPW & APP_KEEP_MARK) == 0u);
        app_set_ota(&A, NULL);
        FL.body_cb = NULL;
    }

    printf("이어진 실패 수는 워치독 재시작에도 남음 · 정상으로 끝난 켬은 표식을 지움\n");
    {
        bk_new(APP_BOOT_POWER, false, true);
        const uint32_t reg0 = FL.reg_after;
        FL.reg_after = 100000000u;
        bo_next(3600u);
        bo_next(2u * 3600u);
        ok("실패 두 번 · 켬이 끝날 때마다 표식 지움", A.ls_streak == 2u && KEEPW == (APP_KEEP_MAGIC | (2u << 8)) && !lte_busy(&LT));
        bk_boot(APP_BOOT_IWDG, false, true, false);     /* LTE 가 꺼진 동안 워치독 */
        FL.reg_after = 100000000u;
        ok("워치독으로 다시 켜짐(표식 없음): 이어진 실패 2 그대로 · 첫 묶음 5분", !A.boot_mark && A.ls_streak == 2u && A.hb_next_s == APP_LTE_HOUR_FIRST_S);
        hb_tn = 0;
        bo_next(3600u);
        ok("그 묶음이 또 실패 → 3번째: 다음은 4시간 뒤", A.ls_streak == 3u && hb_tn == 1 && (int32_t)(A.hb_next_s - hb_t[0]) == 14400);
        FL.reg_after = reg0;
        s2_off();
    }

    printf("링(외부 플래시)을 못 쓸 때 (16c): LTE 전용 판의 한 시간 묶음이 RAM 의 마지막 1분 보고로 연결을 엶\n");
    {
        bk_no_lora = true;                          /* LTE 전용 빌드 (LoRa 를 시작 안 함) */
        bk_new(APP_BOOT_POWER, true, true);
        ring_set_dead(&RING);                       /* main 이 ring_mount 실패 때 하는 것 */
        S2.t_line = B.now + 86400u;                 /* 서버 시각도 받는지 */
        bo_run(APP_LTE_HOUR_FIRST_S - 5u);
        const uint16_t q1 = (uint16_t)(A.counter.report_seq - 1u);
        ok("(링 못 씀 · 1분 보고는 RAM 에 · 켜짐 · 켤 때 영점 기록은 링에 못 넣어 RAM 에 둠)", RING.dead && A.last_rep_ok && A.store_failed &&
           A.ev_ram_n == 2u && A.ev_ram[0][1] == REPORT_EV_BOOT && A.ev_ram[1][1] == REPORT_EV_ZERO);
        bo_next(600u);
        sq_run(5);
        ok("전엔 '보낼 것 없음' 으로 영영 안 켰음 → 이제 묶음을 엶 (링 없이)", A.hb_sessions == 1u && A.hb_ram_sessions == 1u && A.hb_ok == 1u);
        ok("마지막 1분 보고 한 줄 + RAM 의 이벤트 기록 둘(켜짐 · 영점)이 서버에 닿음 · RAM 칸 비움 · 닫고 끔", S2.lte_n == 1 &&
           (uint16_t)(S2.lte_seq[0] - q1) <= 1u && S2.p9 >= 2 && A.ev_ram_n == 0u && !FL.on && !lte_busy(&LT) && A.ls_streak == 0u);
        ok("서명된 대답의 T 줄로 시계도 맞춤 (링 없이도)", A.time_synced && A.clock_events == 1u);
        S2.t_line = 0u;
        const int n1 = S2.lte_n;
        bo_next(2u * 3600u);
        sq_run(5);
        ok("다음 시간에도 그때의 마지막 보고 한 줄", A.hb_sessions == 2u && A.hb_ram_sessions == 2u && S2.lte_n == n1 + 1 &&
           (uint16_t)(S2.lte_seq[n1] - S2.lte_seq[0]) >= 55u && A.ev_ram_n == 0u);
        ok("링 함수는 여전히 플래시를 안 건드림 · LED 는 저장 실패", RING.dead && RING.next_seq == 0u && A.led_state == APP_LED_STORE);
        /* 서버가 안 받으면 RAM 이벤트 기록은 남겨 둠 */
        A.boot_evt_next_s = A.up_s;                 /* 켜짐 '주기' 기록을 지금 하나 만들게 → 링에 못 넣어 RAM 으로 */
        sq_run(2);
        ok("(RAM 에 이벤트 기록 하나)", A.ev_ram_n == 1u);
        FL.udp_status = 1u;                         /* 서버가 거절 대답 */
        bo_next(2u * 3600u);
        ok("서버가 거절하면 RAM 이벤트 기록을 안 지움 (다음 묶음에 다시)", A.hb_sessions == 3u && A.ev_ram_n == 1u);
        FL.udp_status = 0u;
        const int p9 = S2.p9;
        bo_next(2u * 3600u);
        sq_run(5);
        ok("다음 묶음에서 닿으면 지움", A.ev_ram_n == 0u && S2.p9 > p9);
        /* RAM 칸이 차면 오래된 것부터 버림 */
        for (int i = 0; i < 6; i++) {
            A.boot_evt_next_s = A.up_s;
            sq_run(2);
        }
        ok("RAM 이벤트 칸은 4개까지 (넘치면 오래된 것부터 버림)", A.ev_ram_n == APP_EVRAM);
        S2.t_line = 0u;
        s2_off();
        /* 링이 멀쩡하면 RAM 길을 안 씀 */
        bk_new(APP_BOOT_POWER, true, true);
        bo_next(600u);
        ok("링이 멀쩡한 판은 전과 같이 링에서 (RAM 묶음 0)", A.hb_sessions == 1u && A.hb_ram_sessions == 0u && A.ev_ram_n == 0u && A.hb_ok == 1u);
        {
            /* LTE 전용 판의 첫 묶음: 켜짐 기록(종류 13)이 서버에 닿고 링에 '보냄' 으로 남음 · 1분 보고도 다 감 */
            ring_rec_t rec;
            report_event_t e;
            bool sent13 = false;
            wake();
            for (uint32_t q = RING.oldest_seq; q < RING.next_seq; q++) {
                if (ring_read(&RING, q, &rec) == RING_OK && rec.port == REPORT_EVENT_PORT && report_event_decode(rec.report, rec.len, &e) &&
                    e.kind == REPORT_EV_BOOT) {
                    sent13 = rec.sent;
                }
            }
            ok("켜짐 기록이 첫 묶음에 실려 감 (포트 9 줄 · 링에 '보냄') · 그 사이 1분 보고도 서버에", sent13 && S2.p9 >= 1 && S2.lte_n >= 4);
        }
        s2_off();
        /* LoRa 로 가입돼 있는 판(PCB3_2)은 전과 같음: 링을 못 쓰면 묶음을 안 켜고 1분 보고는 RAM 에서 LoRa 로 */
        bk_no_lora = false;
        bk_new(APP_BOOT_POWER, true, false);
        ring_set_dead(&RING);
        const int i0 = SQ.n;
        bo_run(2u * 3600u);
        ok("LoRa 가 되는 판: 링을 못 써도 LTE 묶음은 전처럼 안 켬 · 1분 보고는 LoRa 로 나감", A.hb_sessions == 0u && A.hb_ram_sessions == 0u &&
           FL.presses == 0 && SQ.n - i0 >= 100);
        s2_off();
    }

    printf("받음 알림(A) · 서버 시각(T) 줄은 서명된 대답에서만 (18a) — UDP 길이 있는 빌드\n");
    {
        /* UDP · HTTPS 둘 다 넣은 빌드에서 연결을 HTTPS 로 연 경우 (길 중간에서 넣은 본문 흉내) */
        bk_new(APP_BOOT_POWER, true, false);
        (void)app_set_lte_link(&A, "h.example.com", "/lte/tok");
        ok("(HTTPS 로 열게 바꿈)", lte_link_use_udp(&LT, false) && !LT.udp && A.udp_ctr_on);
        S2.t_line = B.now + 86400u;
        bo_next(600u);
        ok("HTTPS 본문의 A · T 줄: 서버는 받고 대답했지만 계량기는 버림 (받음 알림 0 · 시계 그대로)", A.hb_sessions == 1u && S2.lte_n >= 1 && LT.link_ok >= 1u &&
           A.acks == 0u && !A.ack_ok && !A.time_synced && !A.lte_time_pending && A.clock_events == 0u && FL.sslopen_cmds >= 1);
        ok("(UDP 로 되돌림)", lte_link_use_udp(&LT, true) && LT.udp);
        bo_next(2u * 3600u);
        sq_run(5);
        ok("서명이 확인된 UDP 대답의 A · T 줄은 받음", A.hb_sessions == 2u && A.acks >= 1u && A.ack_ok && A.time_synced && A.clock_events == 1u);
        S2.t_line = 0u;
        s2_off();
        /* HTTPS 주소만 있는 빌드는 전과 같음 */
        bk_new(APP_BOOT_POWER, false, false);
        S2.t_line = B.now + 86400u;
        bo_next(600u);
        bo_next(2u * 3600u);
        sq_run(5);
        ok("HTTPS 만 있는 빌드: A · T 줄을 전처럼 받음", !A.udp_ctr_on && A.acks >= 1u && A.ack_ok && A.time_synced);
        S2.t_line = 0u;
        s2_off();
    }

    printf("연결 요약 주기: 실패가 없어도 24시간마다 하나 (대답을 받은 연결에서)\n");
    {
        bk_new(APP_BOOT_POWER, true, true);
        bo_run(23u * 3600u);
        ok("23시간: 묶음마다 됨 · 요약 없음", A.hb_ok >= 22u && A.ls_failed == 0u && ring_kind_n(REPORT_EV_LTE, NULL) == 0);
        bo_run(2u * 3600u);
        report_event_t e;
        ok("24시간이 지난 첫 묶음에서 요약 하나: 실패 0 · 주기 표시 + 간격 늘리기 + UDP (0x70) · 마지막 실패 없음", ring_kind_n(REPORT_EV_LTE, &e) == 1 &&
           e.ext[0] == 0u && e.ext[1] == 0u && e.ext[2] == 0u && e.ext[3] == 0x70 && e.ext[4] == 0xFF && e.ext[5] == 0xFF && e.ext[6] == 0xFF &&
           e.ext[7] == 0xFF && e.ext[8] == 18u);
        const uint32_t on = (uint32_t)e.ext[10] << 8 | e.ext[11];
        printf("       (하루 동안 모듈을 켜 둔 초: %lu · 묶음 %lu)\n", (unsigned long)on, (unsigned long)A.hb_sessions);
        ok("켜 둔 초 = 그동안 묶음의 합 (묶음마다 30 s – 2분)", on > 24u * 30u && on < 25u * 120u);
        bo_run(23u * 3600u);
        ok("그다음 요약은 다시 24시간 뒤", A.ls_sums == 1u);     /* 시험용 링은 4시간 남짓만 남아 수는 app 셈으로 */
        bo_run(2u * 3600u);
        ok("…하나 더 · 주기 표시", A.ls_sums == 2u && ring_kind_n(REPORT_EV_LTE, &e) == 1 && e.ext[3] == 0x70);
        s2_off();
    }
}

/* ---------- 12/17 검수 뒤 고침: 켤 때 영점(SDP810 이 가끔 빠짐) · 뒤로 맞춘 시계 · 이벤트 순번 · 쉬러 가며 끊은 LTE · 교정값 보고 거절 · NaN ---------- */

/* SDP810 이 20번에 한 번 안 읽히는 판으로 secs 초 */
static uint32_t flaky_i;
static void flaky_run(uint32_t secs)
{
    const uint32_t end = B.now + secs;
    while (B.now < end) {
        B.s.dp2_ok = (flaky_i++ % 20u) != 7u;
        const uint32_t ms = app_step(&A);
        B.now += ms / 1000u;
        F.clock += ms;
    }
}

/* 한 걸음만 (run_for 는 시계가 뒤로 가면 그만큼 더 돎) */
static void step1(void)
{
    const uint32_t ms = app_step(&A);
    B.now += ms / 1000u;
    F.clock += ms;
}

/* 포트 4(교정값) · 3(횟수) 송신을 적으며 돌림 — 모듈이 받은 명령 줄 그대로 (거절한 것도) */
static int c4_n, c3_n;
static size_t c4_len[16];
static uint32_t c4_t[16];
static char c4_hex[2 * APP_CAL_LEN + 1];        /* 마지막 포트 4 내용 */
static void c4_run(uint32_t secs)
{
    const uint32_t end = B.now + secs;
    while (B.now < end) {
        F.nlog = 0;
        const uint32_t ms = app_step(&A);
        for (int i = 0; i < F.nlog; i++) {
            if (strncmp(F.log[i], "AT+SEND=4:", 10) == 0) {
                if (c4_n < 16) {
                    c4_len[c4_n] = strlen(F.log[i] + 10) / 2u;
                    c4_t[c4_n] = B.now;
                }
                snprintf(c4_hex, sizeof(c4_hex), "%s", F.log[i] + 10);
                c4_n++;
            } else if (strncmp(F.log[i], "AT+SEND=3:", 10) == 0) {
                c3_n++;
            }
        }
        if (R.tx_pending) {
            push(&F, "+EVT:TX_DONE\r\n");
        }
        B.now += ms / 1000u;
        F.clock += ms;
    }
}

static void test_1217c(void)
{
    report_t r;
    report_event_t e;

    printf("12/17 검수 1: SDP810 이 가끔(20번에 한 번) 빠지는 판 — 5분 기다린 뒤 HSC 만으로 임시 영점\n");
    m17_new(true, 3.5, 0.0);
    flaky_i = 0u;
    flaky_run(200);
    ok("200 s: 아직 SDP810 기준을 기다림 (영점 없음 · 기록 없음)", !A.settings.zero_set && A.zero_events == 0u && !A.boot_zero_done);
    flaky_run(140);
    ok("첫 시도 뒤 300 s 가 지나면 HSC 평균 3.5 Pa 를 임시 영점으로 (출처 1 · 그 켜짐에선 끝)", A.settings.zero_set && A.settings.zero_auto &&
       fabs(A.meter.zero_pa - 3.5) < 0.05 && app_zero_src(&A) == REPORT_ZERO_M_BOOT && A.boot_zero_done && A.zero_events == 1u);
    flaky_run(5);
    ok("영점 기록(종류 10) 하나: 방법 1(켤 때 HSC 만) · 결과 0 · 누가 1(켤 때)", m17_ev(REPORT_EV_ZERO, &e) == 1 && e.ext[4] == REPORT_ZERO_M_BOOT &&
       e.ext[5] == REPORT_ZERO_R_OK && e.ext[11] == REPORT_ZERO_BY_BOOT);
    const double tz = A.meter.total_m3;         /* 영점 앞 5분 남짓: SDP810 이 빠진 읽기(20번에 한 번)만 HSC 원값으로 셈 — 1 L 안쪽 */
    flaky_run(6u * 3600u);
    ok("6시간 뒤: 임시 그대로('영점 없음' 비트 켜짐) · 영점 뒤로 가짜 적산 없음 · 조리 0", A.settings.zero_auto && last_report(&r) &&
       (r.flags & REPORT_F_ZERO_UNSET) != 0u && tz < 0.001 && A.meter.total_m3 == tz && A.meter.events.count == 0u && A.zero_events == 1u);
    /* 흐름이 보이는 동안은 전처럼 계속 기다림 — 그친 뒤 300 s 를 다시 셈 */
    m17_new(true, 3.5 + 12.0, 12.0);
    flaky_i = 0u;
    flaky_run(900);
    ok("SDP810 이 흐름(12 Pa)을 보면 15분이 지나도 안 잡음", !A.settings.zero_set && A.zero_events == 0u && !A.boot_zero_done);
    B.s.dp_raw_pa = 3.5;
    B.s.dp2_pa = 0.0;
    flaky_run(250);
    ok("흐름이 그친 뒤 250 s: 아직 (300 s 를 다시 셈)", !A.settings.zero_set);
    flaky_run(100);
    ok("그친 뒤 300 s 남짓: HSC 만으로 임시 영점 3.5 Pa", A.settings.zero_set && A.settings.zero_auto && fabs(A.meter.zero_pa - 3.5) < 0.05);
    /* SDP810 이 늘 읽히는데 흐름 잡음(25 s 마다 1.2 Pa)이 있으면 전처럼 영영 기다림 */
    m17_new(true, 3.5, 0.0);
    for (int i = 0; i < 1800; i++) {
        B.s.dp2_pa = (i % 25) == 3 ? 1.2 : 0.0;
        B.s.dp_raw_pa = 3.5 + B.s.dp2_pa;
        run_for(1);
    }
    ok("SDP810 이 다 읽히고 흐름이 보이는 판은 30분이 지나도 HSC 만으로 안 넘어감", !A.settings.zero_set && !A.boot_zero_done && A.zero_events == 0u);

    printf("12/17 검수 4: 분 경계 바로 뒤에 시계를 몇 초 뒤로 맞춰도 같은 시각의 1분 보고가 또 안 나감\n");
    m17_new(false, 0.0, 0.0);
    while (B.now % 60u != 1u || A.reports < 2u) {
        run_for(1);
    }
    {
        report_t r1, r2;
        const uint32_t rep0 = A.reports, ce0 = A.clock_events;
        const bool g1 = last_report(&r1);
        A.lte_time_t = B.now - 3u;                  /* hh:mm:01 에 서버 시각이 3 s 뒤 (on_lte_line 이 받아 둔 꼴) */
        A.lte_time_up = A.up_s;
        A.lte_time_pending = true;
        for (int i = 0; i < 5; i++) {
            step1();                                /* :58 :59 :00 :01 :02 — 분 경계를 한 번 더 지남 */
        }
        ok("3 s 뒤로 맞춤(시계 기록 하나) → 방금 기록한 분 경계가 또 와도 1분 보고는 안 만듦", g1 && A.clock_events == ce0 + 1u && B.now % 60u == 3u &&
           A.reports == rep0);
        run_for(60);
        ok("다음 분 경계에 하나: 시각 +60 s · 순번 +1 · '모자람' 비트 없음", A.reports == rep0 + 1u && last_report(&r2) && r2.unix_s == r1.unix_s + 60u &&
           r2.seq == (uint16_t)(r1.seq + 1u) && (r2.flags & REPORT_F_INCOMPLETE) == 0u);
        /* 분 가운데서 뒤로 (경계를 안 넘음) · 앞으로 몇 초 · 뒤로 크게: 전과 같음 */
        while (B.now % 60u != 30u) {
            run_for(1);
        }
        const uint32_t rep1 = A.reports;
        A.lte_time_t = B.now - 5u;
        A.lte_time_up = A.up_s;
        A.lte_time_pending = true;
        step1();
        ok("분 가운데서 5 s 뒤로: 분 번호 그대로", A.last_minute == B.now / 60u && A.reports == rep1);
        A.lte_time_t = B.now + 4u;
        A.lte_time_up = A.up_s;
        A.lte_time_pending = true;
        step1();
        ok("4 s 앞으로: 전과 같음 (분 번호 = 새 시각의 분)", A.last_minute == B.now / 60u && A.reports == rep1);
        A.lte_time_t = B.now - 90u;
        A.lte_time_up = A.up_s;
        A.lte_time_pending = true;
        step1();
        ok("90 s 뒤로(60 s 넘음): 전처럼 분 번호를 새 시각으로 내림", A.last_minute == B.now / 60u && A.clock_events == ce0 + 4u);
    }

    printf("12/17 검수 5: 켜자마자 꺼지기를 64번 넘게 되풀이해도 이벤트 순번이 안 겹침\n");
    {
        bk_new(APP_BOOT_POWER, false, false);
        sq_run(200);                                /* 누적(이벤트 순번 포함)이 한 번은 저장됨 */
        const uint16_t saved = A.counter.evt_seq;
        for (int k = 0; k < 70; k++) {
            bk_boot(APP_BOOT_IWDG, false, false, false);
            sq_tick();                              /* 켜짐 기록(종류 13)만 링에 쓰고 — 누적 저장(1분) 전에 또 꺼짐 */
        }
        bk_boot(APP_BOOT_IWDG, false, false, false);
        sq_run(3);
        int n = 0, bad = 0;
        uint16_t prev = 0u;
        wake();
        for (uint32_t q = RING.oldest_seq; q < RING.next_seq; q++) {
            ring_rec_t rec;
            if (ring_read(&RING, q, &rec) == RING_OK && rec.port == REPORT_EVENT_PORT && report_event_decode(rec.report, rec.len, &e)) {
                bad += n > 0 && e.seq != (uint16_t)(prev + 1u);
                prev = e.seq;
                n++;
            }
        }
        (void)w25q_sleep(&DEV);
        ok("링의 이벤트 순번이 하나씩 이어짐 (겹침 없음) · 켜짐 기록 72개", bad == 0 && ring_kind_n(REPORT_EV_BOOT, NULL) == 72 &&
           prev == (uint16_t)(saved + 70u) && A.counter.evt_seq == (uint16_t)(prev + 1u));
        s2_off();
    }

    printf("12/17 검수 6: 셀이 낮아 쉬러 가며 끊은 LTE 묶음은 실패로 안 셈 (간격도 안 늘림)\n");
    {
        bk_new(APP_BOOT_POWER, false, true);
        const uint32_t reg0 = FL.reg_after;
        FL.reg_after = 100000000u;                  /* 망을 찾는 중 (그대로 두면 3분 남짓 뒤 실패로 끝날 연결) */
        for (int g = 0; g < 400 && A.hb_sessions == 0u; g++) {
            bo_run(1);
        }
        bo_run(5);
        const uint32_t next0 = A.hb_next_s;
        const bool on0 = A.ls_live && lte_busy(&LT) && !A.batt_off;
        B.batt = 3200;                              /* LTE 를 켜자 셀이 쉬기 문턱(3.25 V) 아래로 */
        for (int g = 0; g < 200 && !A.batt_off; g++) {
            bo_run(1);
        }
        const bool rest = A.batt_off;
        for (int g = 0; g < 120 && lte_busy(&LT); g++) {
            bo_run(1);
        }
        bo_run(3);
        ok("묶음 중 2분 이어 낮음 → 쉬러 가며 LTE 를 끔", on0 && rest && !lte_busy(&LT) && !A.ls_live && A.ls_sessions == 1u);
        ok("그 연결은 실패도 성공도 아님: 실패 0 · 이어진 실패 0 · 백업 칸 그대로 · 다음 묶음 때도 그대로", A.ls_failed == 0u && A.ls_fails == 0u &&
           A.ls_streak == 0u && KEEPW == APP_KEEP_MAGIC && A.hb_next_s == next0 && A.ls_code == REPORT_LTE_NONE);
        B.batt = 3700;                              /* 셀이 다시 오름 · 망도 됨 */
        FL.reg_after = reg0;
        bo_next(2u * 3600u);
        sq_run(10);
        ok("다음 묶음이 되면 요약(종류 14)은 안 냄 — 쌓인 실패가 없음", A.hb_ok >= 1u && A.ls_sums == 0u && ring_kind_n(REPORT_EV_LTE, NULL) == 0 &&
           A.ls_streak == 0u);
        /* 견줌: 쉬러 가지 않고 그냥 실패하면 전처럼 셈 */
        bk_new(APP_BOOT_POWER, false, true);
        FL.reg_after = 100000000u;
        bo_next(3600u);
        ok("(견줌) 쉬지 않고 망을 못 찾아 끝나면 전처럼 실패 1", A.ls_failed == 1u && A.ls_streak == 1u);
        FL.reg_after = reg0;
        s2_off();
    }

    printf("12/17 검수 8: 모듈이 교정값 보고(51 B)를 안 받아도 1분 뒤에 다시 — 다른 보고가 굶지 않음 · 길이 거절이면 형식 1(34 B)\n");
    {
        m17_new(false, 0.0, 0.0);
        F.max_app = 40u;                            /* 낮은 전송 속도: 40 B 넘는 것은 모듈이 거절 */
        F.long_at_err = true;                       /* 먼저 '그 밖의 오류'(AT_ERROR)로 */
        (void)app_set_keys(&A, DEV_EUI, APP_EUI, APP_KEY);
        ev_join();
        c4_n = c3_n = 0;
        c4_run(250);
        bool gap = c4_n >= 2;
        for (int i = 1; i < c4_n && i < 16; i++) {
            gap = gap && c4_t[i] - c4_t[i - 1] >= APP_CAL_RETRY_S && c4_len[i] == APP_CAL_LEN;
        }
        ok("AT_ERROR: 걸음마다가 아니라 60 s 마다 다시 (250 s 에 3–5번, 늘 51 B) · 보고는 아직 올릴 차례", c4_n >= 3 && c4_n <= 5 && gap &&
           A.cal_report_pending && !A.cal_short);
        ok("그동안 횟수 보고(포트 3)가 나감 — 굶지 않음", c3_n >= 1 && A.cnt_reports >= 1u);
        F.long_at_err = false;                      /* 길이 거절(AT_PARAM_ERROR) */
        c4_n = 0;
        c4_run(130);
        uint8_t cb[APP_CAL_LEN];
        char want[2 * APP_CAL_LEN_V1 + 1];
        (void)app_cal_encode(&A, cb);
        int at = snprintf(want, sizeof(want), "01%02X", cb[2]);
        for (unsigned i = 3; i < 3u + 32u; i++) {
            at += snprintf(want + at, sizeof(want) - (size_t)at, "%02X", cb[i]);
        }
        ok("길이 거절 · 새 칸(09–0E) 안 넣은 판: 51 B 한 번 → 60 s 뒤 형식 1(34 B)로 나감", c4_n == 2 && c4_len[0] == APP_CAL_LEN &&
           c4_len[1] == APP_CAL_LEN_V1 && c4_t[1] - c4_t[0] >= APP_CAL_RETRY_S && !A.cal_report_pending && !A.cal_short);
        ok("형식 1 내용 = 01 · 표시 1 B · 칸 01–08 (형식 2 의 3–34 번 바이트)", strcmp(c4_hex, want) == 0);
        /* 새 칸을 넣은 판은 형식 1 에 못 담음 → 이번은 건너뜀 */
        uint8_t c1[6];
        cal_cmd(c1, 0x0C, 0.2f);
        ok("흐름 시작 문턱(0C)을 넣음", app_downlink(&A, APP_CFG_PORT, c1, 6) && (A.cal.has & 0x3F00u) != 0u && A.cal_report_pending);
        c4_n = 0;
        c4_run(200);
        ok("새 칸이 있는 판: 51 B 를 한 번 해 보고 건너뜀 (형식 1 로 안 보냄 · 다음 하루 한 번 때 다시)", c4_n == 1 && c4_len[0] == APP_CAL_LEN &&
           !A.cal_report_pending && !A.cal_short);
        F.max_app = 0u;                             /* 전송 속도가 올라감 */
        const uint8_t ask[2] = {APP_CFG_CAL, 0xFF};
        c4_n = 0;
        ok("05 FF", app_downlink(&A, APP_CFG_PORT, ask, 2));
        c4_run(100);
        ok("받아 주면 전처럼 형식 2(51 B) 한 번", c4_n == 1 && c4_len[0] == APP_CAL_LEN && c4_hex[0] == '0' && c4_hex[1] == '2' && !A.cal_report_pending);
    }

    printf("12/17 검수 7: 센서가 NaN 을 내도 누적 · 영점이 NaN 이 안 됨\n");
    {
        m17_new(true, 3.75, 0.20);
        run_for(40);
        const double z0 = A.meter.zero_pa;
        B.s.dp_raw_pa = 3.75 + 30.0;
        B.s.dp2_pa = 30.2;
        run_for(120);
        const double t0 = A.meter.total_m3;
        B.s.dp_raw_pa = NAN;
        run_for(3);
        B.s.dp_raw_pa = 3.75 + 30.0;
        B.s.dp2_pa = NAN;
        run_for(3);
        B.s.dp2_pa = 30.2;
        B.s.pg_pa = NAN;
        run_for(3);
        B.s.pg_pa = 600.0;
        run_for(60);
        ok("HSC · SDP810 · 정압이 차례로 NaN 이었어도 누적은 유한하고 계속 늚 · 영점 그대로", A.settings.zero_set && t0 > 0.0 && isfinite(A.meter.total_m3) &&
           isfinite(A.meter.total_nm3) && A.meter.total_m3 > t0 && A.meter.zero_pa == z0 && isfinite(A.meter.last_flow_m3h));
        bool fin = true;
        for (unsigned i = 0; i < APP_ZERO_SAMPLES; i++) {
            fin = fin && isfinite(A.dp_hist[i]);
        }
        ok("영점용 기록에 NaN 이 안 들어감 · 1분 보고의 누적도 유한", fin && last_report(&r) && isfinite(r.total_m3) && isfinite(r.total_nm3));
    }
}

int main(int argc, char **argv)
{
    g_vec = argc > 1 ? fopen(argv[1], "w") : NULL;
    chip_new();
    fresh();
    memset(&B, 0, sizeof(B));
    {
        fake_lte_new(&FL, &B.now);          /* 가짜 LTE 모듈: 처음엔 꺼져 있음 */
        lte_io_t lio0;
        fake_lte_io(&FL, &lio0);
        lte_init(&LT, &lio0);
    }
    B.now = 1794819600u + 5u;    /* 분 경계 5초 뒤 */
    B.sensors_ok = true;
    B.batt = 3700;
    idle_gas();

    printf("처음 켜기 (빈 플래시 · 키 없음)\n");
    boot();
    ok("누적 0 · 영점 없음 · 대역 KR920", A.meter.total_nm3 == 0.0 && !A.settings.zero_set && A.settings.band == 7);
    ok("정압 만점 기본 6000 Pa (센서 · 범위 검사 둘 다)", B.pg_fs == 6000.0 && A.meter.cfg.pg_full_scale_pa == 6000.0);
    ok("LoRa: 속도 9600 으로 맞추고 키 없어서 기록만", app_lora_start(&A) == RAK_OK && !A.lora_ready && F.mod_baud == 9600);
    run_for(3 * 60 + 10);
    ok("3분 → 1분 보고 3개 + 켤 때 영점 기록(종류 10) 하나가 링에 쌓임", A.reports == 3 && RING.next_seq == 4 && A.zero_events == 1u);
    report_t r;
    {
        /* 켤 때 영점(11/30 · 12/17): 영점이 없으면 처음 30번(1 s 마다 → 30 s) 읽은 값으로 알아서 잡음 — SDP810 이 없는 판은
         * HSC 평균을 임시 영점으로. 그 기록(종류 10)이 링 0번, 첫 1분 보고(55 s 뒤)는 1번 — 임시라 '영점 없음' 비트는 켜 둠 */
        ring_rec_t recz;
        report_t rz;
        report_event_t ez;
        ok("링 0번 = 영점 기록: 켤 때 · HSC 만(임시) · 잡음 · 앞 영점 없음 → 0 Pa",
           t_ring_read(0, &recz) == RING_OK && recz.port == APP_EVT_PORT && report_event_decode(recz.report, recz.len, &ez) &&
               ez.kind == REPORT_EV_ZERO && ez.ext[0] == 0x80 && ez.ext[1] == 0x00 && ez.ext[2] == 0 && ez.ext[3] == 0 &&
               ez.ext[4] == REPORT_ZERO_M_BOOT && ez.ext[5] == REPORT_ZERO_R_OK && ez.ext[11] == REPORT_ZERO_BY_BOOT &&
               ez.start_s == 1794819600u + 5u + 29u);
        ok("첫 보고: 영점 없음 비트", t_ring_read(1, &recz) == RING_OK && report_decode(recz.report, recz.len, &rz) &&
                                          (rz.flags & REPORT_F_ZERO_UNSET));
    }
    ok("보고: 켤 때 영점은 임시라 '영점 없음' 켜 둠 · 시계 안 맞춤 비트", last_report(&r) && (r.flags & REPORT_F_ZERO_UNSET) &&
                                                                          (r.flags & REPORT_F_TIME_UNSYNCED));
    ok("켤 때 영점: 차압 0 → 영점 0 Pa 저장 (임시)", A.settings.zero_set && A.settings.zero_auto && fabs(A.settings.zero_pa) < 1e-9 &&
                                                       A.boot_zero_done);
    ok("보고: 정압 600 Pa · 온도 25 °C · 대기압 101000 Pa", r.pg_pa == 600.0 && fabs(r.t_c - 25.0) < 0.05 &&
                                                                r.patm_pa == 101000.0);
    ok("가스 안 쓸 때도 1초마다 깸 (12/17 — 전엔 10초)", app_step(&A) == 1000u);
    ok("LED: 키가 없으면 10 s 마다 빨강 1번 (초록 없음)", B.led_red1 >= 18 && B.led_green == 0 && B.led_red2 == 0);
    uint32_t seq;
    ok("세 개 모두 아직 안 보냄", t_find_unsent(60, &seq) == RING_OK && seq == 0);
    {
        ring_rec_t rec0;
        report_t r0;
        ok("켠 뒤 첫 기록에만 '켬' 비트 (이상 재시작 비트는 없음)",
           t_ring_read(1, &rec0) == RING_OK && report_decode(rec0.report, rec0.len, &r0) &&
               (r0.flags & REPORT_F_BOOT) && !(r0.flags & REPORT_F_FAULT_RESET) && !(r.flags & REPORT_F_BOOT));
    }

    printf("영점 버튼 (차압 센서가 0.8 Pa 로 치우쳐 있음)\n");
    B.s.dp_raw_pa = 0.8;
    run_for(200);
    ok("영점 잡기 → 0.8 Pa 저장", app_zero(&A) && fabs(A.settings.zero_pa - 0.8) < 1e-9 && A.settings.zero_set);

    printf("키 넣기 → 설정 · 가입 → 쌓인 기록 다시 보냄\n");
    ok("키 저장", app_set_keys(&A, DEV_EUI, APP_EUI, APP_KEY));
    ok("LoRa 설정 · 가입 시작", app_lora_start(&A) == RAK_OK && A.lora_ready && R.joining);
    ok("모듈에 키가 들어감", strcmp(val_of(&F, "AT+APPKEY"), "00112233445566778899AABBCCDDEEFF") == 0 &&
                                strcmp(val_of(&F, "AT+DEVEUI"), "AC1F09FFFE0A1B2C") == 0);
    push(&F, "+EVT:JOINED\r\n");
    F.joined = true;
    /* 모듈이 보낼 때마다 송신 끝을 알려 주는 가짜: 한 번 돌 때마다 TX_DONE 하나 */
    const uint32_t until = B.now + 400u;
    /* 끝에 막 보내기 시작한 기록이 있으면 송신 끝까지 (11/24: 0.8 Pa 치우침이 C(Re) 로는 조리로 안 잡혀 10 s 간격이 됨) */
    while (B.now < until || (R.tx_pending && B.now < until + 60u)) {
        const uint32_t ms = app_step(&A);
        if (R.tx_pending) {
            push(&F, "+EVT:TX_DONE\r\n");
        }
        if (getenv("DBG")) printf("    t=%u pend=%d live=%d joined=%d sent=%u res=%u fail=%u last=%s\n", B.now, R.tx_pending, A.tx_live, R.joined, A.sent, A.resends, A.send_fail, F.nlog ? F.log[F.nlog-1] : "");
        B.now += ms / 1000u;
        F.clock += ms;
    }
    ok("가입됨", R.joined);
    ok("보낸 게 있고 보낸 표시가 링에 남음", A.sent >= 3 && A.resends >= 3);
    ok("최근 기록 중 못 보낸 것 없음", t_find_unsent(60, &seq) == RING_E_MISSING);
    int sends = 0, len_ok = 0;
    for (int i = 0; i < F.nlog; i++) {
        if (strncmp(F.log[i], "AT+SEND=1:", 10) == 0) {
            sends++;
            len_ok += strspn(F.log[i] + 10, "0123456789ABCDEFabcdef") == 2u * REPORT_LEN;
        }
    }
    ok("포트 1 · 34바이트(68자, 보고 v3 — 12/1)로 보냄", sends >= 1 && len_ok == sends && REPORT_LEN == 34u);

    printf("조리 (차압 40 Pa) → 1초마다 깨고 누적이 늘어남\n");
    const double before = A.meter.total_nm3;
    B.s.dp_raw_pa = 40.8;                /* 영점 0.8 빼면 40 Pa */
    run_for(5 * 60);
    ok("흐름 중엔 1초마다 깸", app_step(&A) == 1000u);
    ok("누적이 늘어남", A.meter.total_nm3 > before);
    ok("보고에 조리 비트 · 영점 비트 꺼짐", last_report(&r) && (r.flags & REPORT_F_FLOWING) && !(r.flags & REPORT_F_ZERO_UNSET));
    printf("       (5분 누적 %.4f Nm³, 마지막 1분 유량 %.3f Nm³/h)\n", A.meter.total_nm3 - before, r.flow_nm3h);

    printf("전원 끊겼다 다시 켜기\n");
    const double total = A.counter.total_nm3;     /* 마지막 1분 경계에 저장한 값 (그 뒤 몇 초 분은 잃음) */
    const uint16_t next_report = A.counter.report_seq;
    const uint32_t ring_next = RING.next_seq;
    fresh();                             /* LoRa 모듈도 다시 켜짐 (속도 저장은 날아간 가짜) */
    boot();
    ok("누적량 = 마지막 1분 저장분", A.meter.total_nm3 == total && total > 0.0);
    ok("영점 그대로 · 키 그대로", A.settings.zero_set && fabs(A.settings.zero_pa - 0.8) < 1e-9 && A.settings.keys_set);
    ok("보고 순번 · 링 순번 이어짐", A.counter.report_seq == next_report && RING.next_seq == ring_next);

    printf("누적 저장 영역이 망가졌을 때 → 링 마지막 보고로 되살림\n");
    t_erase(PERSIST_COUNTER_BASE);
    t_erase(PERSIST_COUNTER_BASE + W25Q_SECTOR);
    boot();
    ok("누적 = 링 마지막 보고 값 (0.1 L 안)", fabs(A.meter.total_nm3 - total) < 0.0001 + 1e-9);
    ok("보고 순번도 이어짐", A.counter.report_seq == next_report);
    ok("로그로 알림", strstr(B.last_log, "되살림") != NULL);

    printf("링엔 썼는데 누적 저장 전에 전원이 끊김 → 켤 때 링 값으로\n");
    run_for(2 * 60);                                /* 누적 저장이 다시 생기게 */
    {
        const double t0 = A.counter.total_nm3;
        const uint16_t rs0 = A.counter.report_seq;
        report_t rr;
        memset(&rr, 0, sizeof(rr));
        rr.seq = rs0;                               /* 누적이 아직 안 센 다음 순번 */
        rr.total_nm3 = t0 + 0.0123;
        uint8_t bytes[REPORT_LEN];
        report_encode(&rr, bytes);
        uint32_t rseq;
        t_ring_append(bytes, &rseq);           /* 누적 저장은 안 함 = 그 사이 끊김 */
        boot();
        ok("누적 = 링 값 (0.1 L 안) · 다음 보고 순번 이어짐",
           fabs(A.meter.total_nm3 - (t0 + 0.0123)) < 0.0001 + 1e-9 && A.counter.report_seq == (uint16_t)(rs0 + 1u));
        ok("로그로 알림", strstr(B.last_log, "앞서") != NULL);
        boot();
        ok("한 번 더 켜도 같은 값 (두 번 더하지 않음)",
           fabs(A.meter.total_nm3 - (t0 + 0.0123)) < 0.0001 + 1e-9 && A.counter.report_seq == (uint16_t)(rs0 + 1u));
    }

    printf("같은 일인데 그 분에 가스를 안 씀 → 링 값(0.1 L 반올림)이 저장값보다 작아도 순번은 이음\n");
    run_for(2 * 60);                                /* 누적 저장을 다시 맞춤 */
    {
        const double t0 = A.counter.total_nm3;
        const uint16_t rs0 = A.counter.report_seq;
        report_t rr;
        memset(&rr, 0, sizeof(rr));
        rr.seq = rs0;
        rr.total_nm3 = t0 - 0.00004;                /* 반올림이 아래로 간 경우 */
        uint8_t bytes[REPORT_LEN];
        report_encode(&rr, bytes);
        uint32_t rseq;
        t_ring_append(bytes, &rseq);
        boot();
        ok("다음 보고 순번이 겹치지 않음", A.counter.report_seq == (uint16_t)(rs0 + 1u));
        ok("누적은 줄지 않음 (저장값 그대로)", A.meter.total_nm3 == t0);
        run_for(70);
        report_t r2;
        ok("실제 다음 보고가 다음 순번으로 나감", last_report(&r2) && r2.seq == (uint16_t)(rs0 + 1u));
    }

    printf("워치독 · 오류로 재시작했을 때\n");
    app_set_boot(&A, true);
    run_for(2 * 60);
    {
        ring_rec_t rb;
        report_t r1;
        ok("다음 첫 기록에 '켬' + '이상 재시작' 비트, 그다음 기록엔 없음",
           t_ring_read(RING.next_seq - 2u, &rb) == RING_OK && report_decode(rb.report, rb.len, &r1) &&
               (r1.flags & REPORT_F_BOOT) && (r1.flags & REPORT_F_FAULT_RESET) && last_report(&r) &&
               !(r.flags & (REPORT_F_BOOT | REPORT_F_FAULT_RESET)));
    }

    printf("센서가 안 될 때\n");
    B.sensors_ok = false;
    const uint32_t reports = A.reports;
    run_for(2 * 60);
    ok("그래도 1분 보고는 쌓임 (측정 시간 부족 비트)", A.reports == reports + 2 && last_report(&r) &&
                                                        (r.flags & REPORT_F_INCOMPLETE));
    B.sensors_ok = true;

    printf("배터리 낮음\n");
    B.batt = 3400;
    run_for(60);
    ok("3.4 V → 경고 비트", last_report(&r) && (r.flags & REPORT_F_BATT_WARN) && !(r.flags & REPORT_F_BATT_QUALITY) &&
                               r.batt_mv == 3400);

    printf("셀 3.3 V 종료: 낮으면 보내기만 멈추고 재기 · 기록은 계속, 오르면 다시 보냄 (12/1 유섭님)\n");
    {
        B.s.dp_raw_pa = 0.8;                        /* 영점 0.8 Pa — 흐름 없음 */
        B.batt = 3240;                              /* 한 번만 낮음 → 안 멈춤 */
        run_for(60);
        B.batt = 3700;
        run_for(60);
        ok("한 번 튄 낮은 값으로는 안 멈춤", !A.batt_off && A.batt_offs == 0u);

        const uint32_t reps = A.reports;
        const int saves0 = B.save_calls;
        B.batt = 3240;
        run_for(2 * 60 + 5);
        ok("2분 이어 3.25 V 아래 → 쉼 · 센서는 안 끔", A.batt_off && A.batt_offs == 1u && B.save_calls == saves0 && !B.saving);
        ok("마지막 기록에 '저전압 멈춤' 비트", last_report(&r) && (r.flags & REPORT_F_BATT_OFF) && A.reports == reps + 2u);
        ok("쉬는 동안도 평소 간격 (1 s, 12/17)", app_step(&A) == lp_tick_ms(false));

        const uint32_t reps_off = A.reports;
        const uint32_t ringn = RING.next_seq;
        const double tot = A.meter.total_nm3;
        B.s.dp_raw_pa = 30.8;                       /* 쉬는 동안 가스를 씀 */
        B.batt = 3400;                              /* 다시 켬 문턱(3.45 V) 아래 */
        run_for(30);
        ok("쉬어도 흐름 중엔 1 s 마다 깸", app_step(&A) == lp_tick_ms(true));
        const double m0 = A.meter.total_m3;
        const uint32_t tm0 = A.last_s;              /* 마지막으로 적산한 시각 */
        run_for(5 * 60);
        const double q = A.meter.last_flow_m3h / 3600.0;
        ok("쉬는 동안도 빈틈없이 적산 (5분 = 유량 × 시간)", q > 0.0 && fabs((A.meter.total_m3 - m0) - q * (double)(A.last_s - tm0)) < 1e-9);
        run_for(20 * 60);
        ok("쉬는 동안: 1분 기록이 매분 링에 쌓이고 사용량도 셈", A.reports - reps_off >= 25u && RING.next_seq - ringn == A.reports - reps_off &&
                                                                A.meter.total_nm3 > tot);
        ok("쉬는 동안 기록: 셀 전압 · 조리 비트 · 누적이 들어감 ('저전압 멈춤' 비트는 쉬러 간 기록에만)",
           last_report(&r) && r.batt_mv == 3400 && (r.flags & REPORT_F_FLOWING) && !(r.flags & REPORT_F_BATT_OFF) &&
               fabs(r.total_nm3 - A.counter.total_nm3) < 0.0001 + 1e-9 && r.total_nm3 > tot);
        ok("3.40 V 로는 다시 안 보냄 · 쉬러 간 횟수 그대로", A.batt_off && A.batt_offs == 1u);
        led_zero();
        run_for(5 * 60);
        ok("LED: 쉬는 동안은 안 깜빡임", B.led_green + B.led_red1 + B.led_red2 + B.led_red3 == 0);
        /* 켤 때 영점 · 영점 버튼: 센서가 켜져 있으니 쉬는 중에도 됨 (켠 뒤처럼 읽은 기록 · 영점을 비우고) */
        B.s.dp_raw_pa = 0.8;
        run_for(60);
        A.settings.zero_set = false;
        A.boot_zero_done = false;
        A.dp_n = 0u;
        A.dp_head = 0u;
        run_for(200);
        ok("쉬는 중에도 켤 때 영점을 잡음 (0.8 Pa)", A.batt_off && A.boot_zero_done && A.settings.zero_set && fabs(A.settings.zero_pa - 0.8) < 1e-9);
        ok("쉬는 중에도 영점 버튼이 먹음", app_zero(&A) && fabs(A.settings.zero_pa - 0.8) < 1e-9);

        B.batt = 3500;
        const uint32_t reps_on = A.reports;
        run_for(60);
        ok("3.45 V 넘으면 다음 1분 기록에서 다시 보냄 (그 기록엔 '저전압 멈춤' 없음)", !A.batt_off && A.reports == reps_on + 1u &&
                                                                               last_report(&r) && !(r.flags & REPORT_F_BATT_OFF) && r.batt_mv == 3500);
        led_zero();
        run_for(30);
        ok("LED 다시 깜빡임", B.led_green + B.led_red1 + B.led_red2 + B.led_red3 > 0);
        idle_gas();
        B.batt = 3700;
        run_for(2 * 60);
    }

    printf("망 시각으로 시계 맞추기\n");
    /* 지금 가짜 RTC 는 2026-11-16 09:xx. 망은 3시간 뒤라고 알려 줌 */
    const uint32_t real = B.now + 3u * 3600u;
    lp_civil_t c;
    lp_civil_from_unix(real, &c);
    snprintf(F.ltime, sizeof(F.ltime), "%02uh%02um%02us on %02u/%02u/%04u", c.hour, c.min, c.sec, c.month, c.day, c.year);
    app_lora_start(&A);
    push(&F, "+EVT:JOINED\r\n");
    F.joined = true;
    const double tot0 = A.meter.total_nm3;
    B.s.dp_raw_pa = 40.8;
    const uint32_t stop_at = B.now + 300u;
    while (B.now < stop_at && A.time_syncs == 0) {
        const uint32_t ms = app_step(&A);
        if (R.tx_pending) {
            push(&F, "+EVT:TX_DONE\r\n");
        }
        B.now += ms / 1000u;
        F.clock += ms;
    }
    ok("시각 요청을 켰다가(TIMEREQ=1) 맞춘 뒤 끔", A.time_syncs == 1 && strcmp(val_of(&F, "AT+TIMEREQ"), "0") == 0);
    ok("RTC 가 3시간 앞으로 맞춰짐", B.time_ok && B.now >= real && B.now < real + 120u);
    ok("시계가 뛴 3시간을 적산하지 않음 (유량 0.46 Nm³/h 면 1.4 Nm³ 가 될 뻔)", A.meter.total_nm3 - tot0 < 0.05);
    run_for(70);
    ok("그 뒤 보고엔 시계 안 맞춤 비트가 없음", last_report(&r) && !(r.flags & REPORT_F_TIME_UNSYNCED) && r.unix_s >= real);
    const uint32_t syncs = A.time_syncs;
    run_for(600);
    ok("하루가 안 지나면 다시 안 물음", A.time_syncs == syncs);

    printf("LoRa 모듈이 '송신 끝'을 안 줌 → 60 s 뒤 풀고 다시 보냄, 3번 이어지면 모듈 리셋\n");
    /* 앞 구간(시계 맞추기 뒤 10분)에서도 TX_DONE 을 안 넣어 이미 놓침 · 리셋이 일어남 → 다시 가입해 깨끗하게 시작 */
    app_lora_start(&A);
    push(&F, "+EVT:JOINED\r\n");
    run_for(5);
    const uint32_t to0 = A.tx_timeouts, rs0 = A.lora_restarts;
    const uint32_t fail0 = A.send_fail, resets0 = (uint32_t)F.resets, joins0 = A.joins;
    B.s.dp_raw_pa = 0.8;
    const uint32_t t_stuck = B.now;
    uint32_t first_free = 0;
    while (B.now < t_stuck + 400u && A.lora_restarts == rs0) {
        const uint32_t ms = app_step(&A);     /* TX_DONE 을 안 넣음 */
        if (first_free == 0 && A.tx_timeouts > to0) {
            first_free = B.now - t_stuck;
        }
        B.now += ms / 1000u;
        F.clock += ms;
    }
    ok("60 s 쯤에 기다림을 풂 (영영 안 멈춤)", first_free >= 50u && first_free <= 75u && A.send_fail > fail0);
    ok("3번 놓치자 모듈 리셋 → 설정 · 가입 다시", A.tx_timeouts == to0 + 3 && A.lora_restarts == rs0 + 1 &&
                                                    F.resets > (int)resets0 && A.lora_ready && R.joining && A.joins > joins0);
    ok("못 보낸 기록은 링에 남아 있음", t_find_unsent(60, &seq) == RING_OK);

    printf("가입 결과가 안 옴 → 300 s 뒤 풀고 10분 간격 다시 가입\n");
    const uint32_t j0 = A.joins, tj = B.now;
    run_for(310);
    ok("300 s 뒤 가입 기다림을 풂", !R.joining && A.joins == j0);
    run_for(600 - 310 + 20);
    ok("10분 뒤 다시 가입", R.joining && A.joins == j0 + 1 && B.now - tj >= 600u);
    push(&F, "+EVT:JOINED\r\n");
    run_for(20);
    ok("가입되면 놓침 횟수를 지움", R.joined && A.lora_misses == 0);

    printf("켤 때 모듈이 답 없음 → 10분마다 리셋하고 다시 해 봄\n");
    F.dead = true;
    ok("처음엔 실패", app_lora_start(&A) != RAK_OK && !A.lora_ready);
    const int r0 = F.resets;
    run_for(300);
    ok("10분 전엔 다시 안 함", !A.lora_ready && F.resets == r0);
    F.dead = false;
    run_for(320);
    ok("10분 뒤 리셋부터 다시 → 설정 · 가입 시작", A.lora_ready && F.resets > r0 && R.joining);


    printf("깨는 것이 10초 밀린 사이 조리가 시작되면 첫 간격은 마지막 1 s 만 셈 (12/1 보수적으로 — 전엔 반, 사다리꼴. 12/17 부터 평소에도 1 s 라 밀렸을 때만)\n");
    idle_gas();
    run_for(3 * 60);
    ok("쉴 때도 1초마다 깸", app_step(&A) == 1000u);
    {
        const double v0 = A.meter.total_m3;
        B.s.dp_raw_pa = 30.0;                       /* 이 10 s 사이 어딘가에서 불을 켬 */
        B.now += 10u;
        F.clock += 10000u;
        app_step(&A);
        const double q = A.meter.last_flow_m3h / 3600.0;
        ok("밀린 10 s 간격: 흐름을 본 1 s 치만 더함 (11/30 까지는 5 s 치)", q > 0.0 && fabs((A.meter.total_m3 - v0) - 1.0 * q) < 1e-9);
        const double v1 = A.meter.total_m3;
        B.now += 1u;
        F.clock += 1000u;
        app_step(&A);
        ok("그 뒤 1 s 간격은 그대로 1 s 치", fabs((A.meter.total_m3 - v1) - q) < 1e-9);
        /* 흐름 중에 간격이 길어지면(드묾) 그대로 반씩 — 앞 절반 지난 값 · 뒤 절반 이번 값 */
        const double v2 = A.meter.total_m3;
        B.s.dp_raw_pa = 50.0;
        B.now += 10u;
        F.clock += 10000u;
        app_step(&A);
        const double q2 = A.meter.last_flow_m3h / 3600.0;
        ok("흐름 중 10 s 간격: 지난 값 5 s + 이번 값 5 s (사다리꼴 그대로)", q2 > q &&
           fabs((A.meter.total_m3 - v2) - (5.0 * q + 5.0 * q2)) < 1e-9);
    }
    idle_gas();
    run_for(3 * 60);
    {
        /* 12/1 검수: 쉴 때 읽기가 한 번 실패한 뒤 첫 값에서 불이 켜져 있으면 — 전엔 그 값으로 10 s 를 다 채움 */
        const double v0 = A.meter.total_m3;
        B.sensors_ok = false;
        B.now += 10u;
        F.clock += 10000u;
        app_step(&A);
        B.sensors_ok = true;
        B.s.dp_raw_pa = 30.0;
        B.now += 10u;
        F.clock += 10000u;
        app_step(&A);
        const double q = A.meter.last_flow_m3h / 3600.0;
        ok("읽기 실패 뒤 첫 값에서 흐름: 그 값 1 s 치만 (10 s 치 아님)", q > 0.0 && fabs((A.meter.total_m3 - v0) - q) < 1e-9);
    }
    idle_gas();

    printf("정압 센서를 2.5 kPa 품번으로 갈았을 때 → 내려받기로 만점 바꿈\n");
    {
        const uint8_t bad_port[3] = {0x01, 0x09, 0xC4};
        ok("포트 1 로 오면 무시", !app_downlink(&A, 1, bad_port, 3) && B.pg_fs == 6000.0);
        const uint8_t too_small[3] = {0x01, 0x01, 0xF4};          /* 500 Pa */
        ok("범위 밖(500 Pa)은 무시", !app_downlink(&A, APP_CFG_PORT, too_small, 3) && B.pg_fs == 6000.0);
        const uint8_t unknown[2] = {0x7F, 0x00};
        ok("모르는 명령은 무시", !app_downlink(&A, APP_CFG_PORT, unknown, 2));
        if (!A.lora_ready) {                                       /* 앞 시험에서 리셋 중이면 다시 띄움 */
            (void)app_lora_start(&A);
        }
        push(&F, "+EVT:JOINED\r\n");
        run_for(5);
        push(&F, "+EVT:RX_1:-70:8:UNICAST:10:0109C4\r\n");      /* 01 · 2500 */
        run_for(2);
        ok("LoRa 로 받음 → 센서 · 범위 검사 2500 Pa", B.pg_fs == 2500.0 && A.meter.cfg.pg_full_scale_pa == 2500.0 &&
                                                        A.settings.pg_fs_pa == 2500u);
        B.pg_fs = 0.0;
        boot();
        ok("다시 켜도 2500 Pa (설정에 저장됨)", B.pg_fs == 2500.0 && A.meter.cfg.pg_full_scale_pa == 2500.0);
        const uint8_t again[3] = {0x01, 0x09, 0xC4};
        const uint32_t saves = NS.next_seq;
        ok("같은 값을 또 받으면 다시 저장하지 않음", app_downlink(&A, APP_CFG_PORT, again, 3) && NS.next_seq == saves &&
                                                       B.pg_fs == 2500.0);
        const uint8_t back[3] = {0x01, 0x00, 0x00};
        ok("0 을 보내면 기본 6000 으로", app_downlink(&A, APP_CFG_PORT, back, 3) && B.pg_fs == 6000.0 &&
                                           app_pg_fs_pa(&A) == 6000u);
    }

    printf("LED 상태 표시\n");
    {
        (void)app_lora_start(&A);
        push(&F, "+EVT:JOINED\r\n");
        run_ack(2 * 60);                            /* 보고가 한 번은 제대로 나가게 */
        led_zero();
        run_ack(60);
        ok("가입 · 송신 · 센서 정상 → 10 s 마다 초록 1번만 (1분에 6번)", B.led_green == 6 && B.led_red1 == 0 && B.led_red2 == 0);
        B.s.dp_raw_pa = 30.0;
        run_ack(5);
        led_zero();
        run_ack(60);
        ok("조리 중(1 s 깨기)에도 10 s 마다 한 번", B.led_green == 6 && B.led_red1 == 0);
        idle_gas();
        run_ack(2 * 60);
        led_zero();
        run_for(2 * 60 + 70);                       /* 송신 끝 소식이 안 옴 → 60 s 뒤 실패로 셈 */
        ok("송신이 실패하면 빨강 1번", B.led_red1 >= 1 && A.led_state == APP_LED_LORA);
        run_ack(2 * 60);
        B.sensors_ok = false;
        led_zero();
        run_ack(30);
        ok("센서를 못 읽으면 빨강 2번 (통신보다 먼저)", B.led_red2 >= 2 && B.led_green == 0 && A.led_state == APP_LED_SENSOR);
        B.sensors_ok = true;
        R.joined = false;
        R.joining = true;
        A.join_start_s = B.now;
        led_zero();
        run_for(30);
        ok("가입이 풀리면 빨강 1번", B.led_red1 >= 2 && B.led_green == 0 && A.led_state == APP_LED_LORA);
        push(&F, "+EVT:JOINED\r\n");
        run_ack(2 * 60);
        led_zero();
        run_ack(30);
        ok("다시 가입되고 보내지면 초록으로 돌아옴", B.led_green >= 2 && B.led_red1 == 0 && A.led_state == APP_LED_OK);
    }

    printf("LTE 1차 시험: LoRa 명령 02 로 켜고 · 망 확인 · 끄기, 결과는 LoRa 포트 2\n");
    {
        fake_lte_new(&FL, &B.now);
        lte_io_t lio;
        fake_lte_io(&FL, &lio);
        lte_init(&LT, &lio);
        const uint8_t cmd[1] = {APP_CFG_LTE_TEST};
        B.batt = 3290;
        ok("셀 3.29 V 면 안 함 (3.30 V 부터)", app_downlink(&A, APP_CFG_PORT, cmd, 1) && !lte_busy(&LT) && !A.lte_want &&
                                                 A.lte_refused == 1u);
        F.nlog = 0;
        run_ack(30);
        ok("'셀 낮아 안 함' 도 서버로 올림 (결과 코드 8)", A.lte_last.code == LTE_R_LOW_BATT && !A.lte_report_pending &&
                                                     count_writes("AT+SEND=2:") == 1);
        B.batt = 3800;
        const uint32_t reps = A.reports;
        F.nlog = 0;                                 /* 가짜 모듈의 명령 기록(64줄)을 비우고 셈 */
        const int sends2 = 0;
        ok("셀 3.80 V → 명령 받음", app_downlink(&A, APP_CFG_PORT, cmd, 1) && A.lte_want);
        ok("다음 걸음에 켜기 시작 · 그동안 1 s 마다 깸", app_step(&A) == 1000u && lte_busy(&LT) && FL.key_down);
        run_ack(3 * 60);
        ok("끝: 망 등록됨 · 모듈 꺼짐", !lte_busy(&LT) && A.lte_last.code == LTE_R_OK && A.lte_last.off == LTE_OFF_QPOWD && !FL.on);
        ok("결과를 LoRa 포트 2 로 한 번 올림", count_writes("AT+SEND=2:") == sends2 + 1 && !A.lte_report_pending);
        ok("그동안 1분 보고 · 측정은 그대로", A.reports >= reps + 2u);
        ok("로그에 결과", strstr(B.last_log, "LTE") != NULL || A.lte_last.code == LTE_R_OK);

        printf("LTE 하는 중에 셀이 낮아 쉬러 감 → LTE 먼저 끔\n");
        FL.reg_after = 100000;                      /* 망을 못 찾아 오래 걸리는 중에 */
        ok("다시 시작", app_lte_test(&A) && app_step(&A) == 1000u && lte_busy(&LT));
        B.batt = 3240;
        run_ack(3 * 60);
        ok("쉬러 감 · LTE 는 멈춤으로 끝 · 모듈 꺼짐", A.batt_off && !lte_busy(&LT) && A.lte_last.code == LTE_R_ABORTED && !FL.on);
        ok("쉬는 중이라 결과는 안 올림 · LTE 시험도 안 받음", !A.lte_report_pending && !app_lte_test(&A));
        B.batt = 3700;
        run_ack(11 * 60);
        ok("셀이 오르면 다시 시작", !A.batt_off);
    }

    printf("LTE 결과를 보내다 LoRa 를 다시 시작 → 다음 기록이 '보냄' 표시를 제대로 받음\n");
    {
        A.tx_is_lte = true;
        A.tx_live = true;
        (void)app_lora_start(&A);
        ok("다시 시작하면 'LTE 결과 보내는 중' 표시도 지움", !A.tx_is_lte && !A.tx_live);
        push(&F, "+EVT:JOINED\r\n");
        run_ack(3 * 60);
        uint32_t useq;
        ok("그 뒤 기록들은 모두 '보냄'", t_find_unsent(3, &useq) != RING_OK);
    }

    printf("켤 때 셀이 이미 낮음 → 가입 안 하고 1분 안에 쉼\n");
    {
        B.batt = 3200;
        boot();
        F.nlog = 0;
        ok("LoRa 시작 안 함 (가입 송신 없음)", app_lora_start(&A) != RAK_OK && !A.lora_ready &&
                                               count_writes("AT+JOIN") == 0);
        const uint32_t t0 = B.now;
        while (!A.batt_off && B.now - t0 < 5u * 60u) {
            run_for(10);
        }
        ok("첫 1분 보고로 바로 쉼 (전엔 2분 + 가입)", A.batt_off && B.now - t0 <= 2u * 60u);
        B.batt = 3700;
        run_ack(11 * 60);
        ok("셀이 오르면 다시 시작", !A.batt_off);
        (void)app_lora_start(&A);
        push(&F, "+EVT:JOINED\r\n");
        run_ack(60);
    }

    printf("LTE 로 망을 찾는 중에 시계가 뜀 (망 시각으로 맞춤) → LTE 는 안 흔들림\n");
    {
        fake_lte_new(&FL, &B.now);
        lte_io_t lio;
        fake_lte_io(&FL, &lio);
        lte_init(&LT, &lio);
        FL.reg_after = 60;                          /* 켜진 뒤 60 s 에 등록 */
        ok("시험 시작", app_lte_test(&A) && app_step(&A) == 1000u && lte_busy(&LT));
        run_ack(30);
        ok("망 찾는 중", LT.state == LTE_S_REG);
        const uint32_t jump = 5u * 3600u;           /* RTC 가 5시간 앞으로 */
        B.now += jump;
        A.last_s += jump;                           /* 앱의 시계 맞춤이 하는 일 (time_sync) */
        A.last_minute = B.now / 60u;
        FL.boot_t += jump;                          /* 모듈은 실제 시간으로 삶 */
        run_ack(5);
        ok("시계가 뛰어도 계속 망을 찾음 (전엔 바로 '등록 안 됨')", lte_busy(&LT) && LT.state == LTE_S_REG);
        run_ack(3 * 60);
        ok("끝: 망 등록됨 · 꺼짐", !lte_busy(&LT) && A.lte_last.code == LTE_R_OK && !FL.on);
    }

    printf("MCU 만 다시 켜졌는데 LTE 는 켜져 있음 → 켜자마자 끔\n");
    {
        fake_lte_new(&FL, &B.now);
        lte_io_t lio;
        fake_lte_io(&FL, &lio);
        lte_init(&LT, &lio);
        FL.on = true;
        FL.boot_t = B.now - 100u;
        boot();                                     /* 워치독 · 오류 재시작처럼 */
        (void)app_lora_start(&A);
        push(&F, "+EVT:JOINED\r\n");
        F.nlog = 0;
        run_ack(2 * 60);
        ok("켜진 걸 알아채고 끔", A.lte_left_on == 1u && !FL.on && A.lte_last.code == LTE_R_LEFT_ON);
        ok("서버에도 알림 (LoRa 포트 2)", count_writes("AT+SEND=2:") == 1);

        FL.on = true;                               /* 이번엔 끄기가 안 먹는 모듈 */
        FL.boot_t = B.now - 100u;
        FL.key_off_ignored = true;
        const uint32_t t_wait = B.now;
        while (A.lte_left_on < 2u && B.now - t_wait < 11u * 60u) {
            run_ack(10);                            /* 다음 살핌(10분 안)을 기다림 */
        }
        run_ack(3 * 60);                            /* 끄기 절차(누름 · 기다림 · 리셋 · 다시 누름)가 끝날 때까지 */
        ok("10분 안에 다시 알아채고, 못 끄면 '못 끔'으로 남김", A.lte_left_on == 2u && !lte_busy(&LT) &&
                                                             A.lte_last.off == LTE_OFF_FAILED && FL.on);
        FL.key_off_ignored = false;
        run_ack(11 * 60);
        ok("10분 뒤 다시 해서 끔", A.lte_left_on == 3u && !FL.on && A.lte_last.off != LTE_OFF_FAILED);
    }

    printf("기압을 못 재면 보고 · LED 에 보임 (11/18 검수)\n");
    {
        run_ack(60);
        B.s.patm_held = true;
        led_zero();
        run_ack(60);
        ok("그 분 보고에 BARO_HELD 비트", last_report(&r) && (r.flags & REPORT_F_BARO_HELD));
        ok("LED 빨강 2번 (센서 문제)", B.led_red2 > 0 && B.led_green == 0);
        A.no_baro = true;                           /* 기압계 자리가 없는 판(PCB3_2) */
        led_zero();
        run_ack(60);
        ok("기압계 없는 판: 보고 비트는 그대로 · LED 는 빨강 2번 아님(초록)",
           last_report(&r) && (r.flags & REPORT_F_BARO_HELD) && B.led_red2 == 0 && B.led_green > 0);
        A.no_baro = false;
        B.s.patm_held = false;
        run_ack(70);
        led_zero();
        run_ack(60);
        ok("다시 재면 비트 · 빨강 없음", last_report(&r) && !(r.flags & REPORT_F_BARO_HELD) && B.led_red2 == 0);
    }

    printf("1분 기록을 저장 못 하면 LED 빨강 3번\n");
    {
        C.dead = true;
        run_ack(70);                                /* 분 경계를 지나며 저장 실패 */
        led_zero();
        run_ack(20);
        ok("저장 실패 → 빨강 3번 (다른 표시보다 먼저)", A.store_failed && B.led_red3 > 0 && B.led_green == 0);
        C.dead = false;
        run_ack(70);
        led_zero();
        run_ack(30);
        ok("다시 저장되면 빨강 3번 꺼짐", !A.store_failed && B.led_red3 == 0);
    }

    printf("시계를 맞춘 바로 그 걸음에 LTE 결과를 보내도 '소식 없음'으로 안 셈 (11/18 검수)\n");
    {
        run_ack(70);
        const uint32_t real2 = B.now + 2u * 3600u;
        lp_civil_t c2;
        lp_civil_from_unix(real2, &c2);
        snprintf(F.ltime, sizeof(F.ltime), "%02uh%02um%02us on %02u/%02u/%04u", c2.hour, c2.min, c2.sec, c2.month,
                 c2.day, c2.year);
        A.time_synced = false;                      /* 하루가 지난 것처럼 다시 맞추게 */
        A.timereq_on = false;
        const uint32_t syncs0 = A.time_syncs, to0 = A.tx_timeouts;
        bool inj = false;
        const uint32_t stop2 = B.now + 300u;
        while (B.now < stop2 && A.time_syncs == syncs0) {
            if (A.tx_live && !A.tx_is_lte && !A.tx_is_cnt && A.timereq_on && !inj) {   /* 이 송신이 끝나면 시계를 맞춤 */
                A.lte_last.code = LTE_R_NO_SIM;     /* 링 기록을 보내는 동안 LTE 결과가 생김 */
                A.lte_report_pending = true;
                inj = true;
            }
            const uint32_t ms = app_step(&A);
            if (R.tx_pending && !A.tx_is_lte) {
                push(&F, "+EVT:TX_DONE\r\n");
            }
            B.now += ms / 1000u;
            F.clock += ms;
        }
        ok("시계를 2시간 앞으로 맞추고 같은 걸음에 LTE 결과 송신 시작",
           A.time_syncs == syncs0 + 1u && A.tx_live && A.tx_is_lte && B.now >= real2);
        const uint32_t ms = app_step(&A);
        B.now += ms / 1000u;
        F.clock += ms;
        ok("다음 걸음에 '송신 끝 소식 없음'으로 안 셈 (전엔 바로 셈)", A.tx_timeouts == to0 && A.tx_live);
        push(&F, "+EVT:TX_DONE\r\n");
        run_ack(60);
    }

    printf("셀이 낮아 쉬러 가면 마지막 보고만 보내고 밀린 기록은 안 보냄 (11/18 검수)\n");
    {
        run_for(3 * 60);                            /* 송신 끝 소식을 안 줌 → 링에 못 보낸 기록이 쌓임 */
        uint32_t unsent;
        ok("못 보낸 기록이 있음", t_find_unsent(60u, &unsent) == RING_OK);
        B.batt = 3240;
        bool seen = false;
        uint32_t s0 = 0, r0 = 0, t0 = 0;
        const uint32_t end = B.now + 3u * 60u + 240u;
        while (B.now < end) {
            const uint32_t ms = app_step(&A);
            if (R.tx_pending) {
                push(&F, "+EVT:TX_DONE\r\n");
            }
            B.now += ms / 1000u;
            F.clock += ms;
            if (A.batt_off && !seen) {
                seen = true;
                s0 = A.sent;
                r0 = A.resends;
                t0 = B.now;
            }
        }
        ok("쉬러 감", seen && A.batt_off && B.now - t0 >= 200u);
        ok("쉬는 동안 다시 보냄 0번 · 송신은 마지막 보고 하나", A.resends == r0 && A.sent - s0 <= 1u && !A.tx_live);
        B.batt = 3700;
    }

    printf("가입된 채 쉬기 (12/1 유섭님): 기록은 매분 쌓이고 송신 · 가입 · LTE 없음 → 셀이 오르면 밀린 기록을 다시 보내기로\n");
    {
        B.batt = 3700;
        idle_gas();
        run_ack(8 * 60);                            /* 앞 시험의 쉼에서 나와 밀린 것을 다 보냄 */
        uint32_t useq;
        ok("시작: 쉬지 않음 · 가입됨 · 못 보낸 기록 없음", !A.batt_off && R.joined && t_find_unsent(60u, &useq) == RING_E_MISSING);
        const uint32_t offs0 = A.batt_offs;
        B.batt = 3240;
        uint32_t s_in = 0, seq_last = 0;
        for (int g = 0; g < 400 && !A.batt_off; g++) {
            const uint32_t ms = app_step(&A);
            if (R.tx_pending) {
                push(&F, "+EVT:TX_DONE\r\n");
            }
            B.now += ms / 1000u;
            F.clock += ms;
            s_in = A.sent;
            seq_last = RING.next_seq - 1u;
        }
        ok("쉬러 감", A.batt_off && A.batt_offs == offs0 + 1u);
        run_ack(APP_OFF_TX_GRACE_S);
        ring_rec_t rl, rn;
        report_t rlr;
        ok("마지막 보고('저전압 멈춤' 비트)는 보냄", t_ring_read(seq_last, &rl) == RING_OK && rl.sent && report_decode(rl.report, rl.len, &rlr) &&
                                                    (rlr.flags & REPORT_F_BATT_OFF) && A.sent == s_in + 1u);
        ok("쉬는 동안 만든 기록(시간 여유 안에 생긴 것도)은 안 보냄", t_ring_read(seq_last + 1u, &rn) == RING_OK && !rn.sent);

        const uint32_t reps = A.reports, sent0 = A.sent, res0 = A.resends, joins0 = A.joins, lst0 = A.lte_link_starts;
        const double tot0 = A.meter.total_nm3;
        F.nlog = 0;
        B.s.dp_raw_pa = 40.8;                       /* 쉬는 동안 조리 */
        push(&F, "+EVT:JOINED\r\n");               /* 모듈 소식이 와도 */
        ok("쉬는 중엔 LTE 시험을 안 받음", !app_lte_test(&A));
        run_ack(10 * 60);
        ok("쉬는 10분: 1분 기록 10개 · 사용량 늘어남", A.reports - reps >= 10u && A.reports - reps <= 11u && A.meter.total_nm3 > tot0);
        ok("쉬는 동안 AT+SEND · AT+JOIN 없음 · 보냄 · 다시 보냄 0", count_writes("AT+SEND") == 0 && count_writes("AT+JOIN") == 0 &&
                                                                 A.sent == sent0 && A.resends == res0 && A.joins == joins0);
        ok("쉬는 동안 LTE 안 켬", !lte_busy(&LT) && !FL.on && A.lte_link_starts == lst0);
        ok("못 보낸 기록이 쌓여 있음 (가장 오래된 것 = 쉬러 간 다음 기록)", t_find_unsent(60u, &useq) == RING_OK && useq == seq_last + 1u);

        idle_gas();
        B.batt = 3600;
        run_ack(60);
        ok("셀이 오르면 다음 1분 기록에서 다시 보냄 · 가입은 그대로", !A.batt_off && A.joins == joins0);
        run_ack(6 * 60 + 5);                        /* + 5 s: 1 s 마다 깨면 딱 분 경계에서 끝나 방금 만든 기록의 송신 끝을 아직 못 봄 (12/17) */
        ok("밀린 기록을 다시 보내기로 다 보냄 (다시 보냄 비트)", t_find_unsent(60u, &useq) == RING_E_MISSING &&
                                                               A.resends - res0 >= 10u);
        int n_rest = 0, n_bad = 0;
        for (int i = 0; i < F.nlog; i++) {
            report_t rr;
            uint8_t rb[REPORT_LEN];
            if (strncmp(F.log[i], "AT+SEND=1:", 10) == 0 && rak_hex_decode(F.log[i] + 10, rb, sizeof(rb)) == (int)REPORT_LEN &&
                report_decode(rb, REPORT_LEN, &rr) && rr.batt_mv == 3240u) {
                n_rest++;                           /* 쉬는 동안 만든 기록 */
                n_bad += !(rr.flags & REPORT_F_RESENT);
            }
        }
        ok("쉬는 동안 만든 기록은 '다시 보냄' 비트로 나감 · 그때 잰 셀 전압(3.24 V)이 들어 있음", n_rest >= 10 && n_bad == 0);
    }

    printf("1분마다 로그에 값 한 줄 (보드 오면 2 · 4 · 7단계)\n");
    {
        B.batt = 3700;
        idle_gas();
        run_ack(11 * 60);                           /* 앞 시험의 쉼에서 다시 시작할 때까지 */
        const int n0 = B.minute_logs;
        run_ack(60);
        ok("1분에 한 줄", B.minute_logs == n0 + 1);
        {
            const uint16_t keep = A.counter.report_seq;
            const double keep_tot = A.meter.total_nm3;
            A.counter.report_seq = 54321u;
            A.meter.total_nm3 = 1234.5678;
            B.s.patm_pa = 115535.0;
            run_ack(60);
            const size_t L = strlen(B.minute_log);
            const char *bits = strstr(B.minute_log, "비트 ");
            ok("값이 다 커도 줄 끝(SDP810 · DS18B20 · 영점 칸)까지 안 잘림",
               L > 8u && strstr(B.minute_log, "#54321") != NULL && strstr(B.minute_log, "누적 1234.") != NULL &&
                   bits != NULL && strspn(bits + strlen("비트 "), "0123456789ABCDEF") == 4u &&
                   strstr(B.minute_log, " · SDP810 ") != NULL && strstr(B.minute_log, " · DS18B20 ") != NULL &&
                   strcmp(B.minute_log + L - 3, " Pa") == 0 && strstr(B.minute_log, " · 영점 ") != NULL);
            A.counter.report_seq = keep;
            A.meter.total_nm3 = keep_tot;
            idle_gas();
            run_ack(2 * 60);                        /* 바뀐 기압이 섞이지 않은 분까지 */
        }
        ok("값이 들어 있음 (정압 600 · 기압 101000 · 셀 3700)",
           strstr(B.minute_log, "정압 600 Pa") != NULL && strstr(B.minute_log, "기압 101000 Pa") != NULL &&
               strstr(B.minute_log, "셀 3700 mV") != NULL && strstr(B.minute_log, "누적") != NULL);
    }

    printf("1분 보고 v3 (12/1): 함체 안 온도(기압계 칩) · 실제 부피 누적\n");
    {
        B.s.t_box_ok = true;
        B.s.t_box_c = 31.25;
        run_ack(2 * 60);
        report_t rv;
        ok("함체 안 온도 = 그 분 평균 (31.25 °C) · 가스 온도는 그대로 (25 °C)", last_report(&rv) && rv.version == 3u &&
           fabs(rv.t_box_c - 31.25) < 0.006 && fabs(rv.t_c - 25.0) < 0.05);
        ok("실제 부피 누적 = 계산 모듈 값 (0.1 L 눈금)", fabs(rv.total_m3 - A.meter.total_m3) < 0.0001);
        B.s.t_box_ok = false;                       /* 기압계가 없는 판(PCB3_2) · 못 읽음 */
        run_ack(2 * 60);
        ok("기압계 값이 없으면 함체 안 온도 없음 (0x8000 → NAN)", last_report(&rv) && isnan(rv.t_box_c) && !isnan(rv.total_m3));
        ok("1분 로그에 실제 부피 · 함체 칸", strstr(B.minute_log, " m3 · 비트 ") != NULL && strstr(B.minute_log, " · 함체 ") != NULL);

        /* 옛 펌웨어가 링에 남긴 v2(28 B) 기록은 다시 보낼 때도 v2 그대로 (비트만 켬) */
        report_t o;
        memset(&o, 0, sizeof(o));
        o.seq = 4242u;
        o.unix_s = B.now;
        o.patm_pa = 101000.0;
        o.sdp_dp_pa = NAN;
        o.t_probe_c = NAN;
        uint8_t v3b[REPORT_LEN], v2b[REPORT_V2_LEN];
        report_encode(&o, v3b);
        memcpy(v2b, v3b, REPORT_V2_LEN);
        v2b[0] = 2u;
        uint32_t oseq;
        wake();
        ok("링에 옛 모양 v2 기록 하나", ring_append(&RING, v2b, &oseq) == RING_OK);
        F.nlog = 0;
        run_ack(70);
        bool v2sent = false;
        char want[2 * REPORT_V2_LEN + 1];
        v2b[22] = (uint8_t)(v2b[22] | (REPORT_F_RESENT >> 8));
        for (unsigned k = 0; k < REPORT_V2_LEN; k++) {
            snprintf(want + 2 * k, 3, "%02X", v2b[k]);
        }
        for (int i = 0; i < F.nlog; i++) {
            v2sent = v2sent || (strncmp(F.log[i], "AT+SEND=1:", 10) == 0 && strcmp(F.log[i] + 10, want) == 0);
        }
        ok("다시 보냄: 포트 1 · 28 B v2 그대로 + '다시 보냄' 비트", v2sent);
    }

    printf("셀 전압 1점 보정 (보드 오면 4단계)\n");
    {
        B.batt = 3600;                              /* 보드가 잰 값 */
        ok("멀티미터 3650 mV → 보정 +50 저장", app_batt_cal(&A, 3650) && A.settings.batt_cal_mv == 50 &&
                                                      b_batt(&B) == 3650u);
        boot();
        ok("다시 켜도 보정값 유지", A.settings.batt_cal_mv == 50);
        ok("다시 맞추면 보정값을 고쳐 씀 (3640 → +40)", app_batt_cal(&A, 3640) && A.settings.batt_cal_mv == 40);
        ok("차이가 300 mV 넘으면 안 받음", !app_batt_cal(&A, 4000) && A.settings.batt_cal_mv == 40);
        ok("실제 값이 말이 안 되면 안 받음", !app_batt_cal(&A, 1500) && A.settings.batt_cal_mv == 40);
        B.batt = 0;
        ok("셀을 못 재면 안 함", !app_batt_cal(&A, 3600) && A.settings.batt_cal_mv == 40);
        B.batt = 3600;
        ok("되돌리기 (3600 → 0)", app_batt_cal(&A, 3600) && A.settings.batt_cal_mv == 0);
        ok("빌드 옵션용: 이미 넣었으면 다시 안 맞춤", A.settings.batt_cal_set && !app_batt_cal_once(&A, 3650) &&
                                                     A.settings.batt_cal_mv == 0);
        B.batt = 3300;                              /* 셀이 실제로 낮아짐 */
        boot();
        ok("그 판을 그대로 다시 켜도 낮아진 셀을 덮지 않음", !app_batt_cal_once(&A, 3650) && b_batt(&B) == 3300u);
        A.settings.batt_cal_set = false;
        B.batt = 3600;
        ok("아직 안 넣었으면 한 번 맞춤", app_batt_cal_once(&A, 3610) && A.settings.batt_cal_mv == 10 &&
                                            A.settings.batt_cal_set);
        ok("되돌리기", app_batt_cal(&A, 3600) && A.settings.batt_cal_mv == 0);
    }

    printf("영점 따라가기 한도에 닿으면 로그 (검수 7번)\n");
    {
        idle_gas();
        meter_set_zero(&A.meter, 0.0);
        B.s.dp2_ok = true;
        B.s.dp2_pa = 0.0;                          /* SDP810 관이 빠져 0 */
        for (int k = 1; k <= 18; k++) {            /* 3시간에 걸쳐 HSC 0 → 2 Pa (매 순간은 조리 문턱 아래) */
            B.s.dp_raw_pa = 2.0 * k / 18.0;
            run_ack(10 * 60);
        }
        /* 알림은 1분마다 — 1 s 마다 읽으면(12/17) 마지막 분 경계 뒤에 닿은 횟수가 조금 더 있음 */
        ok("영점은 +1 Pa 에서 멈춤 · 앱이 알림 (알린 횟수 = 마지막 분 경계까지 닿은 횟수) · 차 1 Pa 는 '어긋남' 아님",
           fabs(A.meter.zero_pa - 1.0) < 1e-9 && A.meter.zero_limit_hits > 0u && A.zero_hits_said > 0u &&
               A.meter.zero_limit_hits - A.zero_hits_said < 60u && !A.meter.mm_on);
        B.s.dp2_ok = false;
        idle_gas();
        meter_set_zero(&A.meter, A.settings.zero_pa);
    }

    printf("DS18B20 있음 ↔ 없음 바뀌면 로그 한 줄 (설계서 PCB3_3 5번)\n");
    {
        idle_gas();
        B.s.t_probe_ok = false;
        A.probe_state = 0u;                        /* 막 켠 것처럼 */
        const uint32_t up = A.up_s;
        A.up_s = 0u;
        B.probe_logs = 0;
        run_ack(60);
        ok("켠 뒤 2분 안엔 값이 없어도 아직 모름 · 로그 없음", A.probe_state == 0u && B.probe_logs == 0);
        B.s.t_probe_ok = true;
        B.s.t_probe_c = 24.0;
        run_ack(20);
        ok("켠 뒤 처음 잡힌 건 조용히 (켤 때 main 이 찍음)", A.probe_state == 1u && B.probe_logs == 0);
        B.s.t_probe_ok = false;
        run_ack(20);
        ok("빠지면 한 줄 · 끊김", B.probe_logs == 1 && strstr(B.probe_log, "끊김") != NULL);
        run_ack(10 * 60);
        ok("계속 없어도 더 안 찍음", B.probe_logs == 1 && A.probe_state == 2u);
        B.s.t_probe_ok = true;
        run_ack(20);
        ok("다시 꽂으면 한 줄 · 다시 잡힘", B.probe_logs == 2 && strstr(B.probe_log, "다시 잡힘") != NULL);
        run_ack(5 * 60);
        ok("계속 있으면 더 안 찍음", B.probe_logs == 2);
        B.s.t_probe_ok = false;
        A.probe_state = 0u;
        A.up_s = 0u;
        run_ack(3 * 60);
        ok("처음부터 없으면 2분 뒤 조용히 없음 (PCB3_2 · 안 꽂음)", A.probe_state == 2u && B.probe_logs == 2);
        A.up_s += up;
        idle_gas();
    }

    printf("판 확인 PA9 (설계서 판 구분 4번)\n");
    {
        char m[160];
        ok("PCB3_3 빌드 · PA9 0 → 맞음", board_check(true, true, "PCB3_3", m, sizeof m) && strstr(m, "PCB3_3 맞음") != NULL);
        ok("PCB3_2 빌드 · PA9 1 → 맞음", board_check(false, false, "PCB3_2", m, sizeof m) && strstr(m, "PCB3_2 맞음") != NULL);
        ok("PCB3_2 빌드 · PA9 0 → 잘못 구움 · PCB3_3 판",
           !board_check(false, true, "PCB3_2", m, sizeof m) && strstr(m, "PCB3_3 판") != NULL && strstr(m, "잘못") != NULL);
        ok("PCB3_3 빌드 · PA9 1 → 잘못 구움 · PCB3_2 판",
           !board_check(true, false, "PCB3_3", m, sizeof m) && strstr(m, "PCB3_2 판") != NULL && strstr(m, "잘못") != NULL);
        ok("가장 긴 글도 잘리지 않음 (끝 '4번)' 까지)", strlen(m) < sizeof m - 1u && strstr(m, "4번)") != NULL);
        led_zero();
        A.board_bad = false;
        run_ack(30);
        const bool before = B.led_red4 == 0;
        app_set_board_bad(&A);
        led_zero();
        run_ack(35);
        ok("판이 안 맞으면 10 s 마다 빨강 4번 · 다른 표시 안 나옴",
           before && B.led_red4 >= 3 && B.led_green == 0 && B.led_red1 == 0 && B.led_red2 == 0 && B.led_red3 == 0);
        A.board_bad = false;
        led_zero();
        run_ack(20);
        ok("되돌리면 빨강 4번 안 나옴", B.led_red4 == 0);
    }

    printf("SDP810 끄기 · 켜기 (설정 04, 11/24)\n");
    {
        ok("처음 켤 때 앱이 켬으로 알려 줌", B.sdp_on && !A.settings.sdp_off);
        const uint8_t bad[2] = {APP_CFG_SDP, 0x02};
        const uint8_t bad_len[1] = {APP_CFG_SDP};
        ok("02 · 길이 틀림은 무시", !app_downlink(&A, APP_CFG_PORT, bad, 2) && !app_downlink(&A, APP_CFG_PORT, bad_len, 1) &&
                                     B.sdp_on);
        const uint8_t off[2] = {APP_CFG_SDP, 0x00};
        uint32_t saves = NS.next_seq;
        ok("04 00 → 끔 · 저장", app_downlink(&A, APP_CFG_PORT, off, 2) && !B.sdp_on && A.settings.sdp_off &&
                                  NS.next_seq == saves + 1u);
        saves = NS.next_seq;
        ok("같은 값을 또 받으면 다시 저장하지 않음", app_downlink(&A, APP_CFG_PORT, off, 2) && NS.next_seq == saves);
        B.sdp_on = true;
        boot();
        ok("다시 켜도 꺼진 그대로", !B.sdp_on && A.settings.sdp_off);
        const uint8_t on[2] = {APP_CFG_SDP, 0x01};
        ok("04 01 → 켬", app_downlink(&A, APP_CFG_PORT, on, 2) && B.sdp_on && !A.settings.sdp_off);
        boot();
        ok("다시 켜면 켜진 그대로 · 다른 설정(정압 만점) 그대로", B.sdp_on && B.pg_fs == (double)app_pg_fs_pa(&A));
    }

    printf("교정값 (설정 05, 결과는 포트 4 — 11/24 검수 2번)\n");
    {
        ok("처음엔 넣은 칸 없음 · 기본값(목 4 mm, a 0.97739)", A.cal.has == 0u && A.meter.cfg.throat_d_m == 4.0e-3 &&
                                                              app_cal_value(&A, CAL_C_RE_A) == 0.97739);
        dump_cal();
        uint8_t c6[6];
        cal_cmd(c6, 1, 2.0f);
        ok("a 2.0 은 범위 밖 → 무시", !app_downlink(&A, APP_CFG_PORT, c6, 6) && A.cal.has == 0u);
        cal_cmd(c6, 2, -1000.0f);
        ok("b −1000 은 Re 최소에서 C 0.40 → 무시", !app_downlink(&A, APP_CFG_PORT, c6, 6) && A.cal.has == 0u);
        cal_cmd(c6, 5, 4.5f);
        ok("입구 4.5 mm 는 β 0.89 → 무시", !app_downlink(&A, APP_CFG_PORT, c6, 6) && A.cal.has == 0u);
        cal_cmd(c6, 15, 1.0f);
        ok("없는 칸 0F → 무시 (12/17: 칸은 01–0E)", !app_downlink(&A, APP_CFG_PORT, c6, 6) && A.cal.has == 0u);
        const uint8_t bad_len[3] = {APP_CFG_CAL, 0x01, 0x3F};
        ok("길이 틀림 → 무시", !app_downlink(&A, APP_CFG_PORT, bad_len, 3));

        B.batt = 3700;
        app_lora_start(&A);                        /* 앞 시험이 다시 켜서(boot) LoRa 가 안 켜진 상태 — 켜고 가입 */
        push(&F, "+EVT:JOINED\r\n");
        F.joined = true;
        run_ack(2 * 60);                           /* 밀린 1분 보고부터 보냄 */
        F.nlog = 0;
        const uint32_t saves = NCAL.next_seq;
        cal_cmd(c6, 4, 4.1f);
        ok("05 04 4.1 → 목 4.1 mm 바로 적용 · 저장",
           app_downlink(&A, APP_CFG_PORT, c6, 6) && fabs(A.meter.cfg.throat_d_m - 4.1e-3) < 1e-9 && A.cal.has == 0x08u &&
               NCAL.next_seq == saves + 1u && A.cal_report_pending);
        ok("다른 칸은 기본값 그대로", A.meter.cfg.inlet_d_m == 16.0e-3 && A.meter.cfg.c_re_a == 0.97739);
        dump_cal();
        run_ack(60);
        const char *s4 = last_send("AT+SEND=4:");
        ok("포트 4 로 51 B 보고 한 번 · 형식 02 · 넣은 칸 0008 · 목 칸 = 4.1 (40833333) (12/17 형식 2)",
           count_writes("AT+SEND=4:") == 1 && !A.cal_report_pending && s4 != NULL && strlen(s4) == 10u + 102u && APP_CAL_LEN == 51u &&
               strncmp(s4 + 10, "020008", 6) == 0 && strncmp(s4 + 10 + 6 + 3 * 8, "40833333", 8) == 0);
        ok("교정값 보고는 링 기록이 아님 (다음 1분 보고 · 보냄 표시는 그대로)", !A.tx_is_cal);
        {
            /* 하루 한 번 교정값 보고 (12/1 유섭님) — 명령 05 로 보낸 때부터 다시 셈 */
            const uint32_t t0 = A.up_s;
            int n4 = 0;
            uint32_t at4 = 0;
            F.nlog = 0;
            while (A.up_s - t0 < 26u * 3600u) {
                const uint32_t ms = app_step(&A);
                if (R.tx_pending) {
                    push(&F, "+EVT:TX_DONE\r\n");
                }
                for (int i = 0; i < F.nlog; i++) {
                    if (strncmp(F.log[i], "AT+SEND=4:", 10) == 0) {
                        n4++;
                        at4 = A.up_s - t0;
                    }
                }
                F.nlog = 0;
                B.now += ms / 1000u;
                F.clock += ms;
            }
            ok("명령 05 뒤 24시간마다 교정값 보고 한 번 (26시간에 1번 · 24시간쯤)", n4 == 1 && at4 >= APP_CAL_DAY_S - 60u && at4 <= APP_CAL_DAY_S + 120u);
        }

        const uint32_t s1 = NCAL.next_seq;
        ok("같은 값 → 저장 안 함 · 보고는 다시", app_downlink(&A, APP_CFG_PORT, c6, 6) && NCAL.next_seq == s1 &&
                                                     A.cal_report_pending);
        run_ack(60);
        boot();
        ok("다시 켜도 목 4.1 mm", fabs(A.meter.cfg.throat_d_m - 4.1e-3) < 1e-9 && A.cal.has == 0x08u);
        cal_cmd(c6, 1, 0.0f);
        ok("a 0 → C(Re) 끔 (고정 C)", app_downlink(&A, APP_CFG_PORT, c6, 6) && A.meter.cfg.c_re_a == 0.0 &&
                                         meter_discharge_c(&A.meter.cfg, 50.0, 1.0, 298.15, NULL) == 0.97);
        const uint8_t ask[2] = {APP_CFG_CAL, 0xFF};
        A.cal_report_pending = false;
        const uint32_t s2 = NCAL.next_seq;
        ok("05 FF → 보고만 (저장 안 함)", app_downlink(&A, APP_CFG_PORT, ask, 2) && A.cal_report_pending &&
                                            NCAL.next_seq == s2);
        printf("교정값 여러 칸을 한 명령에 (검수 2차 중간)\n");
        {
            uint8_t mc[41];
            const uint8_t k1[1] = {2};
            const float v1[1] = {-1500.0f};
            cal_cmd(c6, 1, 0.97739f);
            (void)app_downlink(&A, APP_CFG_PORT, c6, 6);   /* a 다시 켬 */
            const uint16_t has0 = A.cal.has;
            ok("b −1500 혼자는 Re 최소 1725 에서 C 0.11 → 무시",
               !app_downlink(&A, APP_CFG_PORT, mc, cal_multi(mc, k1, v1, 1)) && A.cal.has == has0);
            const uint8_t k3[3] = {1, 2, 3};
            const float v3[3] = {0.97739f, -1500.0f, 5000.0f};
            ok("a · b · Re 최소 5000 을 한 명령에 → C 0.68–0.98 로 받음 · 한 번에 적용",
               app_downlink(&A, APP_CFG_PORT, mc, cal_multi(mc, k3, v3, 3)) && A.meter.cfg.c_re_b == -1500.0 &&
                   A.meter.cfg.c_re_min == 5000.0 && (A.cal.has & 0x07u) == 0x07u);
            dump_cal();
            const uint8_t kb[3] = {4, 15, 5};
            const float vb[3] = {4.2f, 1.0f, 18.0f};
            const double th = A.meter.cfg.throat_d_m;
            ok("중간에 없는 칸(0F)이 있으면 명령 전체 무시 (앞 칸도 안 바뀜)",
               !app_downlink(&A, APP_CFG_PORT, mc, cal_multi(mc, kb, vb, 3)) && A.meter.cfg.throat_d_m == th);
            const uint8_t k7[1] = {0x83};
            const float v7[1] = {0.0f};
            const uint8_t k8[2] = {0x82, 0x83};
            const float v8[2] = {0.0f, 0.0f};
            ok("83 → Re 최소만 기본값 … 그러면 b −1500 이 1725 에서 C 0.11 이라 무시",
               !app_downlink(&A, APP_CFG_PORT, mc, cal_multi(mc, k7, v7, 1)) && A.meter.cfg.c_re_min == 5000.0);
            ok("82 · 83 같이 → b · Re 최소 기본값, 목 4.1 mm 는 그대로",
               app_downlink(&A, APP_CFG_PORT, mc, cal_multi(mc, k8, v8, 2)) && A.meter.cfg.c_re_b == -158.91 &&
                   A.meter.cfg.c_re_min == 1725.0 && (A.cal.has & 0x06u) == 0u && fabs(A.meter.cfg.throat_d_m - 4.1e-3) < 1e-9);
            const uint8_t bad7[7] = {APP_CFG_CAL, 0x04, 0x40, 0x83, 0x33, 0x33, 0x01};
            ok("길이가 1 + 5n 이 아니면 무시", !app_downlink(&A, APP_CFG_PORT, bad7, 7));
            boot();
            ok("다시 켜도 그대로 (a · 목 넣음, b · Re 최소 기본값)", (A.cal.has & 0x0Fu) == 0x09u &&
                                                                     fabs(A.meter.cfg.throat_d_m - 4.1e-3) < 1e-9 &&
                                                                     A.meter.cfg.c_re_b == -158.91);
        }
        const uint8_t reset[2] = {APP_CFG_CAL, 0x00};
        ok("05 00 → 모두 기본값", app_downlink(&A, APP_CFG_PORT, reset, 2) && A.cal.has == 0u &&
                                     A.meter.cfg.throat_d_m == 4.0e-3 && A.meter.cfg.c_re_a == 0.97739);
        run_ack(60);
        boot();
        ok("다시 켜도 기본값", A.cal.has == 0u && A.meter.cfg.throat_d_m == 4.0e-3);
    }

    printf("셀 문턱 (설정 09, 12/3 유섭님 — 모니터 페이지에서 바꿈)\n");
    {
        B.batt = 3700;
        run_ack(3 * 60);
        ok("처음엔 기본값 3250 · 3450 · 3300", app_batt_off_mv(&A) == 3250u && app_batt_on_mv(&A) == 3450u && app_lte_min_mv(&A) == 3300u &&
                                               A.cal.thr_mv[0] == 0u && A.cal.thr_mv[1] == 0u && A.cal.thr_mv[2] == 0u);
        const uint32_t s0 = NCAL.next_seq;
        const uint8_t lo[7] = {APP_CFG_BATT, 0x0A, 0xF0, 0x0C, 0x80, 0x0B, 0xB8};       /* 멈춤 2800 */
        const uint8_t gap[7] = {APP_CFG_BATT, 0x0B, 0xB8, 0x0B, 0xEA, 0x0B, 0xB8};      /* 3000 · 3050 */
        const uint8_t mix[7] = {APP_CFG_BATT, 0x0D, 0x48, 0x00, 0x00, 0x00, 0x00};      /* 멈춤 3400 · 다시 기본 3450 */
        const uint8_t lte_hi[7] = {APP_CFG_BATT, 0x0B, 0xB8, 0x0C, 0x80, 0x0E, 0x74};   /* LTE 3700 */
        const uint8_t len3[3] = {APP_CFG_BATT, 0x0B, 0xB8};
        ok("범위 밖(멈춤 2.8 V · LTE 3.7 V) · 다시가 멈춤 + 0.1 V 아래(3.0 · 3.05 / 3.4 · 기본 3.45) · 길이 틀림 → 무시 · 저장 안 함",
           !app_downlink(&A, APP_CFG_PORT, lo, 7) && !app_downlink(&A, APP_CFG_PORT, gap, 7) && !app_downlink(&A, APP_CFG_PORT, mix, 7) &&
               !app_downlink(&A, APP_CFG_PORT, lte_hi, 7) && !app_downlink(&A, APP_CFG_PORT, len3, 3) && NCAL.next_seq == s0 &&
               app_batt_off_mv(&A) == 3250u);
        const uint8_t set[7] = {APP_CFG_BATT, 0x0B, 0xB8, 0x0C, 0x80, 0x0B, 0xB8};      /* 3000 · 3200 · 3000 */
        const uint32_t ev0 = A.evt_made;
        A.thr_report_pending = false;
        ok("09 3000 · 3200 · 3000 → 바로 적용 · 저장 한 번", app_downlink(&A, APP_CFG_PORT, set, 7) && NCAL.next_seq == s0 + 1u &&
                                                            app_batt_off_mv(&A) == 3000u && app_batt_on_mv(&A) == 3200u &&
                                                            app_lte_min_mv(&A) == 3000u && A.thr_report_pending);
        run_ack(70);
        bool rec_ok = false;
        if (A.evt_fresh_n > 0u) {
            ring_rec_t rec;
            wake();
            static const uint8_t want[12] = {0x0B, 0xB8, 0x0C, 0x80, 0x0B, 0xB8, 0x07, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
            rec_ok = ring_read(A.ring, A.evt_fresh[A.evt_fresh_n - 1u], &rec) == RING_OK && rec.port == APP_EVT_PORT &&
                     rec.len == REPORT_EVENT_LEN && rec.report[1] == REPORT_EV_BATT_THR && memcmp(&rec.report[8], want, 12) == 0;
        }
        ok("다음 1분에 이벤트 기록 종류 7 하나가 링에 (멈춤 0BB8 · 다시 0C80 · LTE 0BB8 · 넣은 칸 07)",
           A.evt_made == ev0 + 1u && !A.thr_report_pending && rec_ok);
        A.thr_report_pending = false;
        ok("같은 값 → 저장 안 함 · 알림은 다시", app_downlink(&A, APP_CFG_PORT, set, 7) && NCAL.next_seq == s0 + 1u && A.thr_report_pending);
        A.thr_report_pending = false;
        const uint8_t ask[1] = {APP_CFG_BATT};
        ok("09 만 → 알림만", app_downlink(&A, APP_CFG_PORT, ask, 1) && A.thr_report_pending && NCAL.next_seq == s0 + 1u);
        run_ack(70);
        boot();
        ok("다시 켜도 3000 · 3200 · 3000 · 켤 때 알릴 차례", app_batt_off_mv(&A) == 3000u && app_batt_on_mv(&A) == 3200u &&
                                                             app_lte_min_mv(&A) == 3000u && A.thr_report_pending);
        B.batt = 3700;
        const uint32_t ev1 = A.evt_made;
        run_ack(70);
        ok("  다음 1분에 알림 하나", A.evt_made == ev1 + 1u && !A.thr_report_pending);
        const uint8_t reset[2] = {APP_CFG_CAL, 0x00};
        ok("교정값 05 00 은 셀 문턱을 안 건드림", app_downlink(&A, APP_CFG_PORT, reset, 2) && app_batt_off_mv(&A) == 3000u);
        B.batt = 3100;
        run_ack(3 * 60);
        ok("셀 3.10 V: 옛 문턱(3.25)이면 쉬었겠지만 새 문턱 3.0 에선 계속 보냄", !A.batt_off);
        B.batt = 2950;
        run_ack(3 * 60);
        ok("셀 2.95 V 두 번 → 쉼", A.batt_off);
        B.batt = 3150;
        run_ack(3 * 60);
        ok("3.15 V 는 다시 문턱 3.2 아래 → 계속 쉼", A.batt_off);
        B.batt = 3250;
        run_ack(2 * 60);
        ok("3.25 V → 다시 보냄", !A.batt_off);
        ok("빌드 옵션 처음 값은 저장된 문턱이 있으면 안 넣음", !app_batt_thr_init(&A, 3100, 3300, 3100) && app_batt_off_mv(&A) == 3000u);
        const uint8_t def[7] = {APP_CFG_BATT, 0, 0, 0, 0, 0, 0};
        ok("09 0 0 0 → 모두 기본값", app_downlink(&A, APP_CFG_PORT, def, 7) && app_batt_off_mv(&A) == 3250u && app_batt_on_mv(&A) == 3450u &&
                                        app_lte_min_mv(&A) == 3300u);
        ok("기본값일 땐 빌드 옵션 처음 값을 넣음 · 범위 밖은 안 넣음", !app_batt_thr_init(&A, 2800, 3300, 3100) &&
                                                                   app_batt_thr_init(&A, 3000, 3200, 3000) && app_batt_off_mv(&A) == 3000u);
        (void)app_downlink(&A, APP_CFG_PORT, def, 7);
        B.batt = 3700;
        run_ack(3 * 60);
        boot();
        ok("다시 켜도 기본값", app_batt_off_mv(&A) == 3250u && A.cal.thr_mv[0] == 0u);
    }

    printf("방출 기준(물트랩 압력)을 설정 명령으로 넣기\n");
    {
        B.batt = 3700;
        B.s.dp_raw_pa = 0.0;
        B.s.pg_pa = 960.0;                          /* 트랩이 물 10 cm 쯤인 소화조: 정압이 여기서 멈춤 */
        ok("처음엔 기본값 물 20 cm (1962 Pa)", app_vent_p_pa(&A) == 98.1 * 20.0 && A.meter.cfg.vent_p_pa == 98.1 * 20.0);
        const uint32_t v0 = A.meter.vent_minutes;
        run_ack(15 * 60);
        ok("기본값으로는 960 Pa 에서 방출을 못 잡음", A.meter.vent_minutes == v0);

        const uint8_t low[3] = {APP_CFG_VENT_P, 0x00, 0x32};       /* 50 Pa */
        const uint8_t high[3] = {APP_CFG_VENT_P, 0x1B, 0x58};      /* 7000 Pa > 센서 만점 6000 */
        const uint8_t bad_len[2] = {APP_CFG_VENT_P, 0x03};
        ok("범위 밖(50 · 7000 Pa) · 길이 틀림은 무시", !app_downlink(&A, APP_CFG_PORT, low, 3) &&
                                                       !app_downlink(&A, APP_CFG_PORT, high, 3) &&
                                                       !app_downlink(&A, APP_CFG_PORT, bad_len, 2) &&
                                                       A.meter.cfg.vent_p_pa == 98.1 * 20.0);
        const uint8_t set[3] = {APP_CFG_VENT_P, 0x03, 0xD5};       /* 981 Pa = 물 10 cm */
        ok("03 03 D5 → 981 Pa 로 바로 적용", app_downlink(&A, APP_CFG_PORT, set, 3) && A.meter.cfg.vent_p_pa == 981.0 &&
                                               A.settings.vent_p_pa == 981.0);
        const uint32_t saves = NS.next_seq;
        ok("같은 값을 또 받으면 다시 저장하지 않음", app_downlink(&A, APP_CFG_PORT, set, 3) && NS.next_seq == saves);
        const uint32_t v1 = A.meter.vent_minutes;
        run_ack(15 * 60);
        ok("이제 960 Pa 에서 평평하면 방출로 셈 · 보고에 방출 비트", A.meter.vent_minutes > v1 && last_report(&r) &&
                                                                    (r.flags & REPORT_F_VENTING));
        boot();
        ok("다시 켜도 981 Pa 유지", A.meter.cfg.vent_p_pa == 981.0 && app_vent_p_pa(&A) == 981.0);
        const uint8_t back[3] = {APP_CFG_VENT_P, 0x00, 0x00};
        ok("0 을 보내면 기본값으로", app_downlink(&A, APP_CFG_PORT, back, 3) && A.meter.cfg.vent_p_pa == 98.1 * 20.0);
        idle_gas();
    }

    printf("횟수 보고 (포트 3, 11/18)\n");
    {
        idle_gas();
        B.batt = 3700;
        F.ltime[0] = '\0';                         /* 가짜 망 시각은 고정이라 이미 지난 시각 — 시계를 되돌리지 않게 비움 */
        app_lora_start(&A);
        push(&F, "+EVT:JOINED\r\n");
        F.joined = true;
        run_ack(3 * 60);
        ok("가입 뒤 한 번 보냄 · 지금 횟수와 같음",
           A.cnt_reports == 1u && A.cnt_sent.cooking == A.meter.events.count &&
               A.cnt_sent.depletions == A.meter.depletions && A.cnt_sent.vent_minutes == A.meter.vent_minutes &&
               A.cnt_sent.leaks == A.meter.leaks &&
               (uint16_t)(A.counter.report_seq - 1u - A.cnt_sent.seq) <= 3u);
        const uint32_t n1 = A.cnt_reports;
        run_ack(60 * 60);
        ok("횟수가 안 바뀌면 안 보냄 (1시간)", A.cnt_reports == n1);

        const uint32_t ev0 = A.meter.events.count;
        B.s.dp_raw_pa = 40.8;                       /* 조리 3분 */
        run_ack(3 * 60);
        B.s.dp_raw_pa = 0.0;
        run_ack(3 * 60);
        ok("조리 한 번 끝남", A.meter.events.count == ev0 + 1u);
        run_ack(11 * 60);
        ok("10분 안에 횟수 보고 · 조리 +1", A.cnt_reports == n1 + 1u && A.cnt_sent.cooking == ev0 + 1u);

        const uint32_t n2 = A.cnt_reports;
        run_ack(30 * 60);
        ok("그 뒤로 안 바뀌면 다시 안 보냄", A.cnt_reports == n2);
        A.cnt_last_s -= APP_CNT_DAY_S;              /* 마지막으로 보낸 게 하루 전인 것처럼 */
        run_ack(11 * 60);
        ok("안 바뀌어도 하루에 한 번", A.cnt_reports == n2 + 1u);

        A.meter.leaks = 3u;
        run_ack(70);
        boot();
        ok("누설 횟수도 저장 · 다시 켜도 유지", A.meter.leaks == 3u);

        printf("횟수 보고 고친 것 (11/18 6차 검수)\n");
        app_lora_start(&A);
        push(&F, "+EVT:JOINED\r\n");
        F.joined = true;
        run_ack(3 * 60);
        /* 방출 중: 방출 분이 매분 늘어도 그것만으로는 안 보냄 */
        const uint8_t vset[3] = {APP_CFG_VENT_P, 0x03, 0xD5};
        app_downlink(&A, APP_CFG_PORT, vset, 3);
        B.s.pg_pa = 960.0;
        const uint32_t nv = A.cnt_reports, v0 = A.meter.vent_minutes;
        run_ack(40 * 60);
        ok("방출 중 방출 분은 늘지만 횟수 보고는 안 나감", A.meter.vent_minutes > v0 + 20u && A.cnt_reports == nv);
        const uint8_t vback[3] = {APP_CFG_VENT_P, 0x00, 0x00};
        app_downlink(&A, APP_CFG_PORT, vback, 3);
        idle_gas();
        run_ack(2 * 60);

        /* 누설 판정 중에 다시 켜져도 같은 누설을 또 세지 않음 */
        B.s.dp_raw_pa = A.meter.zero_pa + 0.35;     /* 누설 문턱 0.3 Pa 위, 조리 문턱 아래 */
        const uint32_t l0 = A.meter.leaks;
        run_ack(2u * 3600u + 20u * 60u);
        ok("작은 차압 2시간 → 누설 한 번", A.meter.leak_active && A.meter.leaks == l0 + 1u);
        boot();
        ok("다시 켜도 누설 판정 중 그대로", A.meter.leak_active && A.meter.leaks == l0 + 1u);
        run_ack(2u * 3600u + 20u * 60u);
        ok("같은 누설을 또 세지 않음", A.meter.leak_active && A.meter.leaks == l0 + 1u);
        idle_gas();
        run_ack(40 * 60);

        /* 새 계량기: 1분 보고를 만들기 전엔 횟수 보고를 안 보냄 */
        app_lora_start(&A);                         /* 위에서 다시 켰으니 LoRa 도 다시 */
        push(&F, "+EVT:JOINED\r\n");
        F.joined = true;
        run_ack(3 * 60);
        A.reports = 0u;
        A.counter.report_seq = 0u;
        A.cnt_sent_valid = false;
        A.next_cnt_try_s = 0u;
        const uint32_t nn = A.cnt_reports;
        B.now += 60u - (B.now % 60u) + 5u;          /* 분 경계 5초 뒤로 */
        A.last_s = B.now;
        A.last_minute = B.now / 60u;
        run_ack(40);
        ok("첫 1분 보고 전엔 안 보냄", A.cnt_reports == nn);
        run_ack(2 * 60);
        ok("첫 1분 보고 뒤 보냄 · 보고 번호 칸 0 (65535 아님)", A.cnt_reports == nn + 1u && A.cnt_sent.seq == 0u);
    }

    printf("MCU 만 다시 켜짐 · 모듈은 앞 가입을 계속하는 중 (11/30 PCB3_2)\n");
    {
        boot();                                     /* MCU 만 다시 켜짐 — 가짜 모듈은 그대로 */
        F.join_busy = true;
        const int rs0 = F.resets;
        const uint32_t jb0 = A.joins;
        ok("켤 때 첫 시작은 모듈도 리셋 → 바쁨 없이 바로 가입 시작",
           app_lora_start(&A) == RAK_OK && F.resets == rs0 + 1 && A.lora_ready && R.joining && A.joins == jb0 + 1);
        push(&F, "+EVT:JOINED\r\n");
        run_ack(20);

        printf("가입 명령에 바쁨(AT_BUSY_ERROR) → 10분 말고 1분 뒤 다시\n");
        F.join_busy = true;
        A.lora_ready = false;
        rak_give_up(&R);
        R.joined = false;                           /* 가입 전 상태로 */
        const int rs1 = F.resets;
        const uint32_t jb1 = A.joins;
        ok("두 번째 시작은 모듈 리셋 안 함 · 바쁨이면 그대로 알림",
           app_lora_start(&A) == RAK_E_BUSY && F.resets == rs1 && A.lora_ready && !R.joining);
        F.join_busy = false;
        run_ack(30);
        ok("30 s 뒤엔 아직 안 함", !R.joining && A.joins == jb1 + 1);
        run_ack(40);
        ok("1분 지나면 다시 가입", R.joining && A.joins == jb1 + 2);
    }

    printf("누적 지우기 (벤치 빌드 옵션 RESET_TOTALS, 11/30)\n");
    {
        A.meter.total_nm3 = 1.25;
        A.meter.total_m3 = 1.4;
        A.meter.vent_minutes = 7u;
        A.meter.depletions = 2u;
        A.meter.events.count = 3u;
        A.meter.leaks = 1u;
        const double zero0 = A.settings.zero_pa;
        const bool zs0 = A.settings.zero_set, keys0 = A.settings.keys_set;
        const uint16_t seq0 = A.counter.report_seq;
        ok("지우고 저장", app_reset_totals(&A) && A.meter.total_nm3 == 0.0 && A.meter.total_m3 == 0.0 &&
                              A.meter.vent_minutes == 0u && A.meter.depletions == 0u && A.meter.events.count == 0u &&
                              A.meter.leaks == 0u && !A.meter.leak_active);
        ok("영점 · 키 · 보고 순번은 그대로", A.settings.zero_pa == zero0 && A.settings.zero_set == zs0 &&
                                               A.settings.keys_set == keys0 && A.counter.report_seq == seq0);
        boot();
        ok("다시 켜도 0 (링의 옛 기록으로 되살아나지 않음)", A.meter.total_nm3 == 0.0 && A.meter.depletions == 0u &&
                                                              A.meter.leaks == 0u && A.counter.report_seq == seq0);
    }

    printf("켤 때 영점 (11/30, 벤치 펌웨어와 같은 규칙 — 저장된 영점이 없을 때만)\n");
    {
        /* 새 보드: 차압 센서가 3.75 Pa 로 치우쳐 있음 (PCB3_2 0004 실물 값). 버튼을 안 눌러도 켜면 알아서 잡아야 함.
         * SDP810 이 없는 판(가짜 보드 기본)은 12/17 뒤에도 전과 같은 방식 — 읽는 수만 16번(160 s) → 30번(30 s) */
        chip_new();
        fresh();
        idle_gas();
        B.s.dp_raw_pa = 3.75;
        boot();
        ok("켠 직후엔 영점 없음", !A.settings.zero_set && !A.boot_zero_done);
        run_for(10);
        ok("30번 읽기 전엔 아직 안 잡음", !A.settings.zero_set);
        run_for(200);
        ok("30번 읽은 뒤 3.75 Pa 로 잡고 저장", A.settings.zero_set && fabs(A.settings.zero_pa - 3.75) < 1e-9 &&
                                                    fabs(A.meter.zero_pa - 3.75) < 1e-9);
        ok("로그로 알림", strstr(B.zero_log, "켤 때 영점: 저장된") != NULL);
        const double tot0 = A.meter.total_nm3;
        run_for(5 * 60);
        report_t rb;
        ok("그 뒤로는 유량 0 · 누적 안 늘어남 · 임시라 '영점 없음' 비트 켜 둠", last_report(&rb) && rb.flow_nm3h == 0.0 &&
                                                                         A.meter.total_nm3 == tot0 && (rb.flags & REPORT_F_ZERO_UNSET));
        ok("임시 영점은 그 값 그대로", fabs(A.settings.zero_pa - 3.75) < 1e-9 && A.settings.zero_auto);

        /* 조리 중(차압 30 Pa)에 다시 켜짐: 저장된 영점이 있으니 다시 안 잡음 — 흐름을 영점으로 삼으면 안 됨 */
        B.s.dp_raw_pa = 33.75;
        boot();
        run_for(200);
        ok("영점이 이미 있으면 다시 켜도 그대로 (조리 중 재시작 · SDP810 이 없으니 임시 영점도 다시 안 잡음)",
           fabs(A.settings.zero_pa - 3.75) < 1e-9 && fabs(A.meter.zero_pa - 3.75) < 1e-9 && A.settings.zero_auto && A.zero_events == 0u);
        ok("그래서 조리 유량은 그대로 잡힘", last_report(&rb) && rb.flow_nm3h > 0.0 && fabs(rb.dp_pa - 30.0) < 0.05);

        /* 새 보드인데 켤 때 압력이 걸려 있음(평균 60 Pa): 안 잡고, 이번 켜짐에서는 다시 해 보지도 않음 */
        chip_new();
        fresh();
        idle_gas();
        B.s.dp_raw_pa = 60.0;
        boot();
        run_for(200);
        ok("±50 Pa 넘으면 거절 · 영점 없음 그대로", !A.settings.zero_set && A.boot_zero_done && A.meter.zero_pa == 0.0);
        {
            /* 12/17: 거절도 영점 기록(종류 10)으로 한 번 — 방법 1 · 결과 7 · 앞 · 지금 영점 없음 */
            report_event_t ez;
            B.now += app_step(&A) / 1000u;
            ok("  거절 기록 하나: 방법 1(켤 때 HSC 만) · 결과 7(HSC 평균 ±50 Pa 넘음) · 영점 칸 둘 다 없음(8000)", A.zero_events == 1u &&
               m17_ev(REPORT_EV_ZERO, &ez) == 1 && ez.ext[4] == REPORT_ZERO_M_BOOT && ez.ext[5] == REPORT_ZERO_R_HSC_BIG && ez.ext[0] == 0x80 &&
                   ez.ext[2] == 0x80 && ez.ext[11] == REPORT_ZERO_BY_BOOT);
        }
        ok("거절을 로그로 알림 (평균값 포함)", strstr(B.zero_log, "거절") != NULL && strstr(B.zero_log, "60.00") != NULL);
        B.s.dp_raw_pa = 2.0;
        run_for(200);
        ok("한 번 거절하면 값이 내려와도 알아서 안 잡음 (버튼으로)", !A.settings.zero_set);
        ok("버튼은 그대로 됨", app_zero(&A) && fabs(A.settings.zero_pa - 2.0) < 1e-9);
        boot();
        ok("다시 켜면 버튼 영점 그대로", A.settings.zero_set && fabs(A.settings.zero_pa - 2.0) < 1e-9);
    }

    printf("켤 때 잡은 임시 영점은 알아서 안 고침 (12/17 — PCB3_2 와 같은 동작, 버튼으로만)\n");
    {
        /* 12/17 PCB3_3 실물: 켤 때 영점 0 근처 → 가스를 여는 순간 차압이 −10 Pa 로 고르게 읽힘 → (옛 코드) 영점을 −10 으로 내려
         * 흐름이 그친 뒤 +10 Pa 가짜 유량. 이제는 영점이 그대로라 흐름이 그치면 유량 0 */
        chip_new();
        fresh();
        idle_gas();
        B.s.dp_raw_pa = 0.2;
        boot();
        run_for(200);
        ok("켤 때 0.2 Pa 를 임시 영점으로 잡음", A.settings.zero_set && A.settings.zero_auto && fabs(A.settings.zero_pa - 0.2) < 1e-9);
        B.s.dp_raw_pa = -10.0;
        run_for(400);
        ok("음수로 고르게 읽혀도(−10 Pa) 영점 그대로", fabs(A.settings.zero_pa - 0.2) < 1e-9 && fabs(A.meter.zero_pa - 0.2) < 1e-9);
        B.s.dp_raw_pa = 42.0;
        run_for(300);
        report_t rz;
        ok("흐름(42 Pa)은 유량으로 잡힘", last_report(&rz) && rz.flow_nm3h > 0.0 && fabs(rz.dp_pa - 41.8) < 0.05);
        B.s.dp_raw_pa = 0.2;
        run_for(300);
        const double tot0 = A.meter.total_nm3;
        run_for(5 * 60);
        ok("흐름이 그치면 유량 0 · 누적 안 늘어남 (가짜 유량 없음)", last_report(&rz) && rz.flow_nm3h == 0.0 && A.meter.total_nm3 == tot0);
        ok("내렸다는 로그도 없음", strstr(B.zero_log, "임시 영점 내림") == NULL);

        /* 새 보드를 버너 한 구 조리 중(차압 30 Pa = 센서 치우침 3.75 + 흐름 26.25)에 켬: ±50 Pa 안이라 30 Pa 를 영점으로 잡음.
         * 알아서 안 내리므로 '영점 없음' 비트로 알리고 버튼으로 다시 잡아야 함 */
        chip_new();
        fresh();
        idle_gas();
        B.s.dp_raw_pa = 30.0;
        boot();
        run_for(200);
        ok("켤 때 30 Pa 를 임시 영점으로 잡음", A.settings.zero_set && A.settings.zero_auto && fabs(A.settings.zero_pa - 30.0) < 1e-9);
        run_for(60);
        ok("임시 영점이면 보고에 '영점 없음' 비트", last_report(&rz) && (rz.flags & REPORT_F_ZERO_UNSET));
        B.s.dp_raw_pa = 3.75;
        run_for(400);
        ok("조리가 끝나 낮게 고르게 읽혀도 그대로 (버튼으로)", fabs(A.settings.zero_pa - 30.0) < 1e-9 && A.settings.zero_auto);
        boot();
        ok("다시 켜도 그 값 · 임시 표시가 남음", fabs(A.settings.zero_pa - 30.0) < 1e-9 && A.settings.zero_auto);
        /* 버튼으로 잡으면 임시가 풀리고 비트도 꺼짐 */
        run_for(200);
        ok("버튼 영점 → 3.75 Pa · 임시 풀림", app_zero(&A) && !A.settings.zero_auto && fabs(A.settings.zero_pa - 3.75) < 1e-9);
        run_for(60);
        ok("버튼 영점이면 '영점 없음' 비트 꺼짐", last_report(&rz) && !(rz.flags & REPORT_F_ZERO_UNSET));
        B.s.dp_raw_pa = 30.0;
        run_for(300);
        ok("같은 조리(30 Pa)가 이제는 유량으로 잡힘", last_report(&rz) && rz.flow_nm3h > 0.0 && fabs(rz.dp_pa - 26.25) < 0.05);
        B.s.dp_raw_pa = 1.0;
        run_for(400);
        ok("버튼 영점은 낮게 읽혀도 안 건드림", fabs(A.settings.zero_pa - 3.75) < 1e-9);
    }

    printf("빠른 보고 (벤치 빌드 옵션 LIVE_REPORT_S, 11/30)\n");
    {
        chip_new();
        fresh();
        idle_gas();
        boot();
        ok("키 · 가입", app_set_keys(&A, DEV_EUI, APP_EUI, APP_KEY) && app_lora_start(&A) == RAK_OK);
        push(&F, "+EVT:JOINED\r\n");
        F.joined = true;
        run_ack(200);                                   /* 가입 · 켤 때 영점 · 첫 보고까지 */
        ok("꺼져 있으면 빠른 보고 없음 · 측정은 1 s (12/17 — 전엔 쉴 때 10 s)", A.live_sent == 0u && app_step(&A) == 1000u);

        app_set_live(&A, 3u);
        ok("5초보다 짧게 주면 5초로", A.live_s == 5u);
        ok("순번은 RTC 시각 ÷ 5 s 에서 시작 (다시 켜도 전에 쓴 번호와 안 겹침, 12/1 검수 고칠 것 2)",
           A.live_seq == (uint16_t)(A.hw.now_s(A.hw.ctx) / APP_LIVE_MIN_S));
        {
            A.live_seq = (uint16_t)(A.live_seq + 100u);    /* 시각 ÷ 5 와 다른 값 — 다시 잡으면 바로 보임 */
            const uint16_t q = A.live_seq;
            app_set_live(&A, 10u);
            ok("켜진 채 간격만 바꾸면 순번 그대로 (12/1 재검수 고칠 것 4)", A.live_seq == q && A.live_s == 10u);
            app_set_live(&A, 5u);
        }
        ok("켜면 늘 1 s 측정", app_step(&A) == 1000u);
        const uint32_t l0 = A.live_sent, rep0 = A.reports;
        run_ack(120);
        const uint32_t nl = A.live_sent - l0;
        ok("2분에 빠른 보고 약 24번 (5 s 마다, 1분 보고가 끼면 조금 덜)", nl >= 18u && nl <= 25u);
        uint32_t useq;
        ok("1분 보고는 그대로 나가고 링에 보냄 표시", A.reports >= rep0 + 2u && t_find_unsent(5, &useq) == RING_E_MISSING);

        /* 흐름: 차압 40 Pa → 빠른 보고의 차압 · 흐름 비트 */
        B.s.dp_raw_pa = 40.0;
        F.nlog = 0;
        run_ack(20);
        int found = 0;
        uint8_t lb[APP_LIVE_LEN];
        for (int i = F.nlog - 1; i >= 0 && !found; i--) {
            const char *pfx = "AT+SEND=5:";
            if (strncmp(F.log[i], pfx, strlen(pfx)) == 0 && strlen(F.log[i]) == strlen(pfx) + 2u * APP_LIVE_LEN) {
                for (unsigned k = 0; k < APP_LIVE_LEN; k++) {
                    unsigned v;
                    sscanf(F.log[i] + strlen(pfx) + 2u * k, "%2x", &v);
                    lb[k] = (uint8_t)v;
                }
                found = 1;
            }
        }
        const int dp20 = (int16_t)((lb[3] << 8) | lb[4]);
        ok("포트 5 · 23 바이트로 보냄 (형식 3)", found && lb[0] == 3u);
        ok("SDP810 이 없는 판이면 SDP 칸은 0x8000", found && lb[21] == 0x80u && lb[22] == 0x00u);
        {
            const uint32_t tm = ((uint32_t)lb[17] << 24) | ((uint32_t)lb[18] << 16) | ((uint32_t)lb[19] << 8) | lb[20];
            const uint32_t tn = ((uint32_t)lb[9] << 24) | ((uint32_t)lb[10] << 16) | ((uint32_t)lb[11] << 8) | lb[12];
            ok("실제 부피 누적이 실리고 표준 누적과 다름 (흐르는 중)", found && tm > 0u && tm != tn &&
                                                                     labs((long)tm - (long)(A.meter.total_m3 * 10000.0 + 0.5)) <= 20);
        }
        ok("빠른 보고: 차압 40 Pa · 흐름 비트 · 유량 > 0 · 읽은 수 4–6", found && abs(dp20 - 800) <= 1 && (lb[15] & 1u) &&
                                                                          ((lb[7] << 8) | lb[8]) > 0 && lb[16] >= 4u && lb[16] <= 6u);

        /* SDP810 이 읽히면 그 평균도 실림 (형식 3, 12/17 — 두 차압 센서를 빠른 보고 간격으로 맞대 봄) */
        B.s.dp_raw_pa = 0.0;                             /* 흐름은 위 20 s 로 끝 (30 s 를 넘기면 조리 이벤트가 서서 아래 시험이 달라짐) */
        B.s.dp2_ok = true;
        B.s.dp2_pa = 37.5;
        F.nlog = 0;
        run_ack(20);
        found = 0;
        for (int i = F.nlog - 1; i >= 0 && !found; i--) {
            const char *pfx = "AT+SEND=5:";
            if (strncmp(F.log[i], pfx, strlen(pfx)) == 0 && strlen(F.log[i]) == strlen(pfx) + 2u * APP_LIVE_LEN) {
                unsigned hi, lo;
                sscanf(F.log[i] + strlen(pfx) + 2u * 21u, "%2x%2x", &hi, &lo);
                lb[21] = (uint8_t)hi;
                lb[22] = (uint8_t)lo;
                found = 1;
            }
        }
        ok("SDP810 37.5 Pa → 빠른 보고 SDP 칸 1875 (0.02 Pa)", found && (int16_t)((lb[21] << 8) | lb[22]) == 1875);
        B.s.dp2_ok = false;

        /* 빠른 보고가 실패해도 빨강(송신 실패) 표시 · 다시 보내기 없음 */
        B.s.dp_raw_pa = 0.0;
        run_ack(30);
        const uint32_t sf0 = A.send_fail, r0 = A.resends, ls0 = A.live_sent;
        bool failed_one = false;
        const uint32_t until = B.now + 15u;
        while (B.now < until) {
            const uint32_t ms = app_step(&A);
            if (R.tx_pending) {
                push(&F, (!failed_one && A.tx_is_live) ? "+EVT:SEND_CONFIRMED_FAILED(4)\r\n" : "+EVT:TX_DONE\r\n");
                if (A.tx_is_live) {
                    failed_one = true;
                }
            }
            B.now += ms / 1000u;
            F.clock += ms;
        }
        ok("빠른 보고 실패는 송신 실패로 안 셈 · 다시 안 보냄", failed_one && A.send_fail == sf0 && !A.tx_failed &&
                                                                 A.resends == r0 && A.live_sent >= ls0 + 1u);

        uint8_t v[APP_LIVE_LEN];
        app_live_encode(v, 0x1234u, -1.25, 1279.0, 0.095, 0.0736, 26.9, 0x03u, 5u, 0.0812, -55.6);
        static const uint8_t want[APP_LIVE_LEN] = {3, 0x12, 0x34, 0xFF, 0xE7, 0x04, 0xFF, 0x00, 0x5F,
                                                   0x00, 0x00, 0x02, 0xE0, 0x01, 0x0D, 0x03, 0x05,
                                                   0x00, 0x00, 0x03, 0x2C, 0xF5, 0x24};
        ok("묶기: 정해진 바이트와 같음 (서버 풀기 대조용)", memcmp(v, want, APP_LIVE_LEN) == 0);
        app_live_encode(v, 0x1234u, -1.25, 1279.0, 0.095, 0.0736, 26.9, 0x03u, 5u, 0.0812, NAN);
        ok("묶기: SDP810 값이 없으면(NaN) 0x8000", v[21] == 0x80u && v[22] == 0x00u && memcmp(v + 1, want + 1, 20) == 0);

        const uint16_t seq_used = A.live_seq;
        app_set_live(&A, 0u);
        ok("끄면 빠른 보고만 꺼짐 · 측정은 그대로 1 s (12/17)", A.live_s == 0u && app_step(&A) == 1000u);
        (void)seq_used;
        run_ack(7);
        A.live_seq = 7u;                                 /* 꺼진 동안의 값과 상관없이 */
        app_set_live(&A, 5u);
        ok("껐다 다시 켜면 순번을 지금 시각 ÷ 5 s 로 다시 잡음", A.live_seq == (uint16_t)(A.hw.now_s(A.hw.ctx) / APP_LIVE_MIN_S) &&
           A.live_seq != 7u);
        app_set_live(&A, 0u);
    }

    printf("빠른 보고를 LTE 로도 (11/30): 같은 보고를 LoRa · LTE 두 길로\n");
    {
        fake_lte_new(&FL, &B.now);
        lte_io_t lio;
        fake_lte_io(&FL, &lio);
        lte_init(&LT, &lio);
        B.batt = 3800;
        idle_gas();
        const uint8_t c_lte[4] = {APP_CFG_PATHS, 2, 0, 0};
        ok("보낼 곳이 없는 빌드에서 명령 06(LTE) → 무시", !app_downlink(&A, APP_CFG_PORT, c_lte, 4) && A.live_s == 0u);
        ok("보낼 곳 넣기 · 기본은 두 길", app_set_lte_link(&A, "h.example.com", "/lte/tok") && A.live_paths == 3u);
        run_ack(30);
        ok("빠른 보고가 꺼져 있으면 LTE 도 안 켬", !lte_busy(&LT) && !FL.on && A.lte_link_starts == 0u);
        app_set_live(&A, 5u);
        ok("빠른 보고를 켜도 길은 그대로 둘 다", A.live_paths == 3u);
        run_ack(90);
        ok("LTE 를 켜서 연결을 열어 둠", A.lte_link_starts == 1u && lte_link_up(&LT) && FL.on && FL.tls_open);
        ok("열림을 결과로 남기고 LoRa 로 올림 (데이터 7)", A.lte_last.data == LTE_D_LINK_UP && !A.lte_report_pending);
        ok("켜 둔 동안 1 s 마다 깸", app_step(&A) == 1000u);

        const uint32_t l0 = A.live_sent, t0 = A.live_lte_sent, rep0 = A.reports;
        const int p0 = FL.posts;
        run_ack(120);
        const uint32_t nl = A.live_sent - l0, nt = A.live_lte_sent - t0;
        printf("       (2분: LoRa %lu · LTE %lu · POST %d · 200 대답 %lu)\n", (unsigned long)nl, (unsigned long)nt, FL.posts - p0,
               (unsigned long)LT.link_ok);
        ok("2분에 두 길 모두 약 24번", nl >= 18u && nl <= 25u && nt >= 18u && nt <= 25u && FL.posts - p0 >= 18);
        ok("서버 대답을 받아 셈 · 다시 엶 없음 · 버린 줄 없음", LT.link_ok + 2u >= LT.link_posts && LT.link_reopens == 0u && LT.link_dropped == 0u);
        ok("1분 보고 · 측정은 그대로", A.reports >= rep0 + 2u);
        ok("1분 보고도 LTE 로 2번 (본문 줄 포트 1)", A.minute_lte_sent >= 2u && FL.lines_p1 >= 2);
        printf("       (LTE 본문 줄: 포트 1 %d · 포트 5 %d)\n", FL.lines_p1, FL.lines_p5);

        /* 두 길에 같은 바이트가 가는지: LoRa 로 보낸 마지막 빠른 보고와 LTE 본문을 맞대 봄 */
        F.nlog = 0;
        run_ack(7);
        char lora_hex[2 * APP_LIVE_LEN + 1] = "";
        for (int i = F.nlog - 1; i >= 0; i--) {
            if (strncmp(F.log[i], "AT+SEND=5:", 10) == 0) {
                strncpy(lora_hex, F.log[i] + 10, sizeof(lora_hex) - 1u);
                break;
            }
        }
        char want_line[80];
        snprintf(want_line, sizeof(want_line), "AC1F09FFFE0A1B2C,5,%s\n", lora_hex);
        const char *body = strstr(FL.req, "\r\n\r\n");
        ok("LTE 본문 한 줄 = DevEUI,5,<LoRa 로 보낸 것과 같은 16진>", lora_hex[0] != '\0' && body != NULL &&
           strstr(body + 4, want_line) != NULL);
        if (body == NULL || strstr(body + 4, want_line) == NULL) {
            printf("       LoRa %s\n       LTE  %s\n", lora_hex, body != NULL ? body + 4 : "(없음)");
        }
        ok("LTE 요청 경로 · 서버 이름", strncmp(FL.req, "POST /lte/tok HTTP/1.1\r\n", 24) == 0 && strcmp(FL.tls_host, "h.example.com") == 0);

        printf("보고 연결 중엔 LTE 시험(명령 02)을 안 받음\n");
        ok("시험 거절 · 연결은 그대로", !app_lte_test(&A) && lte_link_up(&LT));

        printf("명령 06: 길 · 간격 바꾸기\n");
        const uint8_t c_bad1[4] = {APP_CFG_PATHS, 4, 0, 0}, c_bad2[4] = {APP_CFG_PATHS, 3, 0, 4}, c_bad3[3] = {APP_CFG_PATHS, 3, 0};
        ok("범위 밖(길 4 · 간격 4 s · 길이 틀림) → 무시", !app_downlink(&A, APP_CFG_PORT, c_bad1, 4) && !app_downlink(&A, APP_CFG_PORT, c_bad2, 4) &&
           !app_downlink(&A, APP_CFG_PORT, c_bad3, 3) && A.live_paths == 3u && A.live_s == 5u);
        ok("06 02 0000 → LTE 만 (간격은 그대로)", app_downlink(&A, APP_CFG_PORT, c_lte, 4) && A.live_paths == 2u && A.live_s == 5u);
        const uint32_t l1 = A.live_sent, t1 = A.live_lte_sent;
        run_ack(60);
        ok("1분 동안 LoRa 빠른 보고는 없고 LTE 로만 약 12번", A.live_sent <= l1 + 1u && A.live_lte_sent - t1 >= 9u && A.live_lte_sent - t1 <= 13u);
        const uint8_t c_lora[4] = {APP_CFG_PATHS, 1, 0, 0};
        ok("06 01 0000 → LoRa 만", app_downlink(&A, APP_CFG_PORT, c_lora, 4) && A.live_paths == 1u);
        run_ack(90);
        ok("LTE 연결을 닫고 모듈을 끔 · 결과 '보고 연결 닫음'", !lte_busy(&LT) && !FL.on && A.lte_last.data == LTE_D_LINK_STOP);
        const uint32_t l2 = A.live_sent, t2 = A.live_lte_sent;
        run_ack(60);
        ok("LoRa 로만 약 12번", A.live_sent - l2 >= 9u && A.live_lte_sent == t2 && !FL.on);
        const uint8_t c_both60[4] = {APP_CFG_PATHS, 3, 0x00, 0x3C};
        ok("06 03 003C → 둘 다 · 1분마다", app_downlink(&A, APP_CFG_PORT, c_both60, 4) && A.live_paths == 3u && A.live_s == 60u);
        const uint32_t l3 = A.live_sent, t3 = A.live_lte_sent, st3 = A.lte_link_starts;
        run_ack(5 * 60);
        ok("LTE 를 다시 켜서 5분에 두 길 모두 4–6번", A.lte_link_starts == st3 + 1u && lte_link_up(&LT) && A.live_sent - l3 >= 4u &&
           A.live_sent - l3 <= 6u && A.live_lte_sent - t3 >= 3u && A.live_lte_sent - t3 <= 6u);
        const uint8_t c_600[4] = {APP_CFG_PATHS, 3, 0x02, 0x58};
        ok("06 03 0258 → 10분마다", app_downlink(&A, APP_CFG_PORT, c_600, 4) && A.live_s == 600u);
        const uint8_t c_5[4] = {APP_CFG_PATHS, 3, 0x00, 0x05};
        ok("06 03 0005 → 다시 5초", app_downlink(&A, APP_CFG_PORT, c_5, 4) && A.live_s == 5u);

        printf("LoRa 가 끊겨도(가입 풀림) LTE 로는 계속 보냄\n");
        run_ack(30);
        R.joined = false;
        F.joined = false;
        const uint32_t t4 = A.live_lte_sent;
        run_for(40);
        ok("40 s 동안 LTE 로 6번 넘게", A.live_lte_sent - t4 >= 6u && lte_link_up(&LT));
        push(&F, "+EVT:JOINED\r\n");
        F.joined = true;
        run_ack(60);

        printf("TLS 를 못 여는 곳: 5번 해 보고 끔 → 5분 뒤 다시\n");
        const uint8_t c_off[4] = {APP_CFG_PATHS, 0, 0, 0};
        ok("06 00 → 빠른 보고 끔", app_downlink(&A, APP_CFG_PORT, c_off, 4) && A.live_s == 0u);
        run_ack(90);
        ok("LTE 도 닫고 끔", !lte_busy(&LT) && !FL.on);
        FL.tls_err = 579;
        const uint32_t st5 = A.lte_link_starts;
        ok("06 03 0005 → 다시 둘 다 5초", app_downlink(&A, APP_CFG_PORT, c_5, 4) && A.live_s == 5u && A.live_paths == 3u);
        run_ack(4 * 60);
        ok("TLS 못 엶(579) 으로 끝나 꺼짐 · 결과를 올림", A.lte_link_starts == st5 + 1u && !lte_busy(&LT) && !FL.on &&
           A.lte_last.data == LTE_D_TLS_FAIL && A.lte_last.link_err == 579u && !A.lte_report_pending);
        const uint32_t l6 = A.live_sent;
        run_ack(60);
        ok("그동안 LoRa 빠른 보고는 그대로 · 5분이 되기 전엔 다시 안 켬", A.live_sent - l6 >= 9u && A.lte_link_starts == st5 + 1u);
        FL.tls_err = 0;
        run_ack(4 * 60);
        ok("5분 뒤 다시 켜서 이번엔 열림", A.lte_link_starts == st5 + 2u && lte_link_up(&LT));

        printf("셀이 낮으면 LTE 연결을 안 켬 · 쉬러 가면 닫음\n");
        B.batt = 3240;
        run_ack(3 * 60);
        ok("쉬러 감 → LTE 닫고 끔", A.batt_off && !lte_busy(&LT) && !FL.on);
        const uint32_t st7 = A.lte_link_starts;
        B.batt = 3600;
        run_ack(17 * 60);
        ok("쉬기에서 나오면(3.45 V 위) 셀 3.60 V 에서 LTE 도 다시 켬 (3.30 V 부터)", !A.batt_off && A.lte_link_starts >= st7 + 1u && lte_link_up(&LT));
        app_set_live(&A, 0u);
        run_ack(90);
        ok("빠른 보고를 끄면 LTE 도 끔", !lte_busy(&LT) && !FL.on);

        printf("1분 보고를 LTE 로도 (12/1, LTE_MINUTE): 빠른 보고 없이 보고 연결을 열어 둠\n");
        app_set_lte_keep(&A, true);
        run_ack(90);
        ok("빠른 보고 꺼진 채 LTE 보고 연결 열림", A.live_s == 0u && lte_link_up(&LT) && FL.on);
        const uint32_t m0 = A.minute_lte_sent, q0 = (uint32_t)FL.lines_p1, r0 = A.reports, lv0 = A.live_sent;
        run_ack(3 * 60);
        printf("       (1분 보고 %lu · LTE 로 %lu · 서버 줄 %d)\n", (unsigned long)(A.reports - r0), (unsigned long)(A.minute_lte_sent - m0), FL.lines_p1 - (int)q0);
        ok("1분 보고가 LoRa 와 LTE 로 같이 나감 · 빠른 보고는 없음", A.reports - r0 >= 2u && A.minute_lte_sent - m0 >= 2u &&
           (uint32_t)FL.lines_p1 - q0 >= 2u && A.live_sent == lv0);
        B.batt = 3240;
        run_ack(3 * 60);
        ok("쉬러 가면 LTE 닫고 끔", A.batt_off && !lte_busy(&LT) && !FL.on);
        {
            const uint32_t st8 = A.lte_link_starts, ml8 = A.minute_lte_sent, rp8 = A.reports;
            run_ack(5 * 60);
            ok("쉬는 동안: 1분 기록은 쌓이되 LTE 는 안 켜고 1분 보고도 LTE 로 안 실음 (12/1 유섭님)",
               A.batt_off && A.reports - rp8 >= 5u && A.lte_link_starts == st8 && A.minute_lte_sent == ml8 && !lte_busy(&LT) && !FL.on);
        }
        B.batt = 3600;
        run_ack(17 * 60);
        ok("쉬기에서 나오면 다시 엶", !A.batt_off && lte_link_up(&LT));
        app_set_lte_keep(&A, false);
        run_ack(90);
        ok("끄면 LTE 닫고 끔", !lte_busy(&LT) && !FL.on);
    }

    printf("전원이 완전히 나갔다 켜져 RTC 가 2000년 → 망 시각으로 처음 맞출 때 빠른 보고 순번을 다시 잡음 (12/1 재검수 고칠 것 3)\n");
    {
        const uint32_t real = B.now;
        B.now = 946684800u + 100u;                 /* RTC 가 2000-01-01 부터 돎 */
        A.last_s = B.now;
        A.last_minute = B.now / 60u;
        app_set_live(&A, 5u);
        const uint16_t q0 = A.live_seq;
        ok("(2000년 시각으로 잡은 순번)", q0 == (uint16_t)((946684800u + 100u) / APP_LIVE_MIN_S));
        lp_civil_t c3;
        lp_civil_from_unix(real, &c3);
        snprintf(F.ltime, sizeof(F.ltime), "%02uh%02um%02us on %02u/%02u/%04u", c3.hour, c3.min, c3.sec, c3.month, c3.day, c3.year);
        A.time_synced = false;
        A.timereq_on = false;
        const uint32_t syncs0 = A.time_syncs;
        for (int i = 0; i < 600 && A.time_syncs == syncs0; i++) {
            const uint32_t ms = app_step(&A);
            if (R.tx_pending) {
                push(&F, "+EVT:TX_DONE\r\n");
            }
            B.now += ms / 1000u;
            F.clock += ms;
        }
        const uint16_t want = (uint16_t)(B.now / APP_LIVE_MIN_S);
        printf("       (맞춘 횟수 +%lu · 순번 %u → %u · 지금 ÷ 5 = %u)\n", (unsigned long)(A.time_syncs - syncs0), (unsigned)q0,
               (unsigned)A.live_seq, (unsigned)want);
        ok("망 시각으로 맞춤 · 순번이 맞춘 시각 ÷ 5 s 근처로 옮겨짐 (2000년 값이 아님)", A.time_syncs > syncs0 && B.now >= APP_TIME_SANE_S &&
           (uint16_t)(want - A.live_seq) <= 3u);
        app_set_live(&A, 0u);
    }

    printf("원격 갱신 (12/1): 명령 07 → LTE 로 받아 검사 → 누적 저장 → 은행 바꿈\n");
    {
        const uint32_t RUN = 0x6B0E5000u, NEW = 0x6B0E6000u;
        uint8_t cmd[9], c2[9];
        uint32_t u;
        srv_new(100, NEW, 2);
        memset(&OF, 0, sizeof(OF));
        OF.sig_ok = true;
        app_set_live(&A, 0u);
        app_set_lte_keep(&A, false);
        ota_lte_fresh();
        B.batt = 3800;
        idle_gas();
        ota_run(120);
        lora7_n = 0;
        ota_offer(cmd, NEW, SV.size, 2);
        ok("갱신을 안 붙인 빌드: 명령 07 을 모르는 명령으로 돌려줌 · 아무것도 안 시작", A.ota == NULL && !app_downlink(&A, APP_CFG_PORT, cmd, 9) &&
           !A.ota_lora_pending && !A.ota_lte_pending);
        ota_run(30);
        ok("LTE 안 켬 · 포트 7 안 올림 · 평소 간격(1 s) 그대로", !lte_busy(&LT) && !FL.on && lora7_n == 0 && ota_ms == 1000u);

        ota_fresh(100, NEW, RUN);
        ota_run(30);
        ok("붙이기만 해선 아무것도 안 함", !lte_busy(&LT) && !FL.on && OT.state == OTA_IDLE && ota_ms == 1000u && OF.erases == 0);

        printf("내려받기(LoRa 포트 10)로 명령 07 → LTE 를 켜고 줄을 받음 (서버가 처음엔 7줄에 하나 빼고 · 11줄에 하나 깨서 줌)\n");
        SV.lossy = true;
        B.s.dp_raw_pa = 40.8;                        /* 받는 동안 가스가 흐름 → 누적이 늘어남 */
        ota_run(60);
        const double total0 = A.meter.total_nm3;
        const uint32_t starts0 = A.lte_link_starts, rep0 = A.reports;
        push(&F, "+EVT:RX_1:-70:8:UNICAST:10:076B0E60000012C002\r\n");
        ota_tick(true);
        ok("받기 시작 · 받을 자리를 지움 · LTE 켜기 시작", ota_active(&OT) && OT.ver == NEW && OT.size == 4800u && OT.lines == 100u && OF.erases == 1 &&
           lte_busy(&LT) && A.lte_link_starts == starts0 + 1u);
        const uint32_t t_dl = B.now;
        uint32_t took = ota_until(OTA_READY, 1200);
        printf("       (%u s · 달라고 %lu번 · 깨진 줄 %lu · 겹친 줄 %lu · 서버가 뺀 줄 %d · 깬 줄 %d · POST %d · 다시 엶 %lu · 버린 줄 %lu)\n",
               (unsigned)(B.now - t_dl), (unsigned long)OT.reqs, (unsigned long)OT.bad_lines, (unsigned long)OT.dup_lines, SV.dropped, SV.garbled,
               FL.posts, (unsigned long)LT.link_reopens, (unsigned long)LT.link_dropped);
        ok("다 받아 서명 검사까지 끝 (READY)", OT.state == OTA_READY && took < 1200u);
        ok("받은 것이 서버 파일과 같음 (가짜 플래시 100줄 · 한 줄에 한 번씩만 씀)", memcmp(OF.mem, SV.file, SV.size) == 0 && OF.writes == 100);
        ok("첫 요청 줄: <DevEUI>,7,01 · 판 · 0번 줄부터 16줄", strcmp(SV.first_req, "AC1F09FFFE0A1B2C,7,016B0E6000000010") == 0);
        {
            bool again = true;
            for (unsigned i = 3; i < 100u; i += 7u) {
                again = again && SV.sent[i] >= 2u;
            }
            ok("서버가 뺀 줄 14 · 깬 줄 8 을 모두 다시 달라고 해서 채움", SV.dropped == 14 && SV.garbled == 8 && again && OT.bad_lines >= 8u && OT.reqs > 7u);
        }
        ok("LTE 칸에서 버린 줄 없음 · 연결을 다시 열지 않음", LT.link_dropped == 0u && LT.link_reopens == 0u);
        {
            counter_t k;
            wake();
            ok("READY 가 된 걸음에 누적을 저장 (은행 바꾸기 전) — 그때 계산 값 그대로", counter_load(&NC, &k) == NVLOG_OK && k.unix_s == B.now - 1u &&
               fabs(k.total_nm3 - A.meter.total_nm3) < 1e-12 && k.total_nm3 > total0 && k.ring_next_seq == RING.next_seq && OF.activates == 0);
        }
        for (int i = 0; i < 14; i++) {
            ota_tick(true);
        }
        ok("15 s 틈 동안은 아직 안 바꿈 · 연결은 열어 둠 · 1 s 마다 깸", OF.activates == 0 && OT.state == OTA_READY && lte_link_up(&LT) && ota_ms == 1000u);
        ota_tick(true);
        ok("15 s 뒤 은행 바꾸기를 한 번 부름", OF.activates == 1);
        printf("       (바꾸는 순간: 저장된 누적 %.6f · 계산 중 %.6f Nm³ · 저장한 지 %u s)\n", OF.saved_total, OF.meter_total,
               (unsigned)(OF.act_unix - OF.saved_unix));
        ok("바꾸는 순간 저장돼 있는 누적 = 그때 계산 값 (15 s 틈 동안 흐른 양까지, 12/1 검수)", OF.saved_ok && OF.saved_total > total0 &&
           fabs(OF.meter_total - OF.saved_total) < 1e-12 && OF.act_unix == OF.saved_unix);
        ok("상태를 LTE 로: 받는 중(2) · 다 받음(4 · 100 %) 한 번씩", srv_has(st_hex(NEW, 2, 0, 0, RUN)) == 1 && srv_has(st_hex(NEW, 4, 0, 100, RUN)) == 1 &&
           SV.st_n == 2);
        ok("같은 12 바이트를 LoRa 포트 7 로도 한 번씩", lora7_has(st_hex(NEW, 2, 0, 0, RUN)) == 1 && lora7_has(st_hex(NEW, 4, 0, 100, RUN)) == 1 &&
           lora7_n == 2);
        ota_run(60);
        ok("그 뒤 다시 안 부름 · 쓸 곳이 없어 LTE 닫고 끔", OF.activates == 1 && OT.state == OTA_IDLE && !lte_busy(&LT) && !FL.on &&
           A.lte_last.data == LTE_D_LINK_STOP);
        ok("받는 동안에도 1분 보고는 그대로 (LoRa · LTE)", A.reports >= rep0 + 2u && FL.lines_p1 >= 2 && SV.other_lines >= 2);
        idle_gas();
        ota_run(180);
        ok("끝나면 평소 간격(1 s)", ota_ms == 1000u && !ota_active(&OT));
        ok("못 보낸 1분 기록 없음 (갱신 상태 송신이 링 표시를 안 건드림)", t_find_unsent(10, &u) == RING_E_MISSING);

        printf("안 받는 경우: 상태 5(실패) + 까닭을 올림 · 아무것도 시작 안 함\n");
        ota_fresh(100, NEW, RUN);
        const uint32_t starts1 = A.lte_link_starts;
        ok("길이가 9 B 가 아니면 모르는 명령", !app_downlink(&A, APP_CFG_PORT, cmd, 8) && !A.ota_lora_pending);
        A.lte_link_set = false;
        ok("LTE 로 보낼 곳이 없는 빌드 → 받긴 함(true) · 시작 안 함", app_downlink(&A, APP_CFG_PORT, cmd, 9) && OT.state == OTA_IDLE && A.ota_lora_pending);
        ota_run(20);
        ok("  까닭 11 (LTE 주소 없음)", lora7_has(st_hex(NEW, 5, 11, 0, RUN)) == 1 && lora7_n == 1);
        A.lte_link_set = true;
        B.batt = (uint16_t)(APP_OTA_MIN_MV - 10u);
        ok("셀 3.49 V (3.50 V 부터) → 시작 안 함", app_downlink(&A, APP_CFG_PORT, cmd, 9) && OT.state == OTA_IDLE);
        ota_run(20);
        ok("  까닭 10 (셀이 낮음)", lora7_has(st_hex(NEW, 5, 10, 0, RUN)) == 1 && lora7_n == 2);
        B.batt = 3800;
        ota_offer(c2, NEW, SV.size, 3);
        ok("다른 보드용(3) → 시작 안 함", app_downlink(&A, APP_CFG_PORT, c2, 9) && OT.state == OTA_IDLE);
        ota_run(20);
        ok("  까닭 2 (다른 보드용)", lora7_has(st_hex(NEW, 5, 2, 0, RUN)) == 1 && lora7_n == 3);
        ota_offer(c2, RUN, SV.size, 2);
        ok("지금 도는 판과 같음 → 시작 안 함", app_downlink(&A, APP_CFG_PORT, c2, 9) && OT.state == OTA_IDLE);
        ota_run(20);
        ok("  까닭 3 (지금 판과 같음)", lora7_has(st_hex(RUN, 5, 3, 0, RUN)) == 1 && lora7_n == 4);
        ota_offer(c2, NEW, SV.size + 1u, 2);
        ok("길이가 48 의 배수가 아님 → 시작 안 함", app_downlink(&A, APP_CFG_PORT, c2, 9) && OT.state == OTA_IDLE);
        ota_run(20);
        ok("  까닭 1 (길이 틀림)", lora7_has(st_hex(NEW, 5, 1, 0, RUN)) == 1 && lora7_n == 5);
        ok("어느 것도 지우기 · LTE 를 시작하지 않음 · 평소 간격(1 s) 그대로", OF.erases == 0 && !lte_busy(&LT) && !FL.on && A.lte_link_starts == starts1 &&
           ota_ms == 1000u);

        printf("받는 중에 온 명령들\n");
        ota_fresh(200, NEW, RUN);
        ota_offer(cmd, NEW, SV.size, 2);
        ok("시작 (200줄)", app_downlink(&A, APP_CFG_PORT, cmd, 9) && ota_active(&OT));
        for (int g = 0; g < 300 && OT.got < 30u; g++) {
            ota_tick(true);
        }
        {
            const uint16_t got1 = OT.got;
            const int n7 = lora7_n, sn = SV.st_n;
            ota_offer(c2, NEW + 1u, SV.size, 2);
            ok("다른 판을 또 시키면 무시 (받는 중) · 상태도 안 올림", got1 >= 30u && app_downlink(&A, APP_CFG_PORT, c2, 9) && OT.ver == NEW &&
               OT.state == OTA_FETCH && !A.ota_lora_pending && !A.ota_lte_pending && OF.erases == 1);
            ok("같은 판을 또 시키면 그대로 이어감 (다시 지우지 않음 · 받은 줄 그대로)", app_downlink(&A, APP_CFG_PORT, cmd, 9) && OT.state == OTA_FETCH &&
               OT.got == got1 && OF.erases == 1 && !A.ota_lora_pending);
            B.batt = (uint16_t)(APP_OTA_MIN_MV - 20u);       /* LTE 짐으로 셀이 3.48 V 로 처진 때 서버가 같은 명령을 다시 보냄 */
            ok("받는 중 셀이 3.50 V 아래로 처졌을 때 같은 명령이 또 와도 '실패(셀 낮음)' 을 올리지 않고 이어감 (12/1 검수)",
               app_downlink(&A, APP_CFG_PORT, cmd, 9) && OT.state == OTA_FETCH && !A.ota_lora_pending && !A.ota_lte_pending);
            ok("  다른 판도 마찬가지로 조용히 무시", app_downlink(&A, APP_CFG_PORT, c2, 9) && OT.state == OTA_FETCH && OT.ver == NEW && !A.ota_lora_pending);
            B.batt = 3800;
            const uint8_t c02[1] = {APP_CFG_LTE_TEST};
            ok("받는 중 LTE 시험(명령 02)은 안 받음 · 연결 그대로", app_downlink(&A, APP_CFG_PORT, c02, 1) && !A.lte_want && lte_link_up(&LT));
            const uint8_t c_lora[4] = {APP_CFG_PATHS, 1, 0, 0}, c_off[4] = {APP_CFG_PATHS, 0, 0, 0};
            ok("명령 06 01 (빠른 보고를 LoRa 로만)", app_downlink(&A, APP_CFG_PORT, c_lora, 4) && A.live_paths == 1u && A.live_s == 5u);
            ota_run(12);
            ok("길에서 LTE 를 빼도 받는 동안은 연결을 안 닫고 계속 받음", lte_link_up(&LT) && OT.state == OTA_FETCH && OT.got > got1);
            ok("명령 06 00 (빠른 보고 끔)", app_downlink(&A, APP_CFG_PORT, c_off, 4) && A.live_s == 0u);
            ota_run(12);
            ok("빠른 보고를 꺼도 받는 동안은 연결을 안 닫음", lte_link_up(&LT) && OT.state == OTA_FETCH);
            ok("그동안 상태를 더 올리지 않음", lora7_n == n7 && SV.st_n == sn);
        }
        took = ota_until(OTA_READY, 1200);
        ok("끝까지 받음 · 파일 같음", OT.state == OTA_READY && memcmp(OF.mem, SV.file, SV.size) == 0 && OF.writes == 200);

        printf("은행 바꾸기가 실패하고 돌아옴 → 실패(5 · 까닭 5)로 남기고 다시 안 해 봄\n");
        OF.act_fail = true;
        ota_run(20);
        ok("한 번 해 보고 실패로", OF.activates == 1 && OT.state == OTA_FAILED && OT.err == OTA_E_FLASH);
        ota_run(90);
        ok("다시 안 부름 · 상태를 LoRa 로 · LTE 닫고 끔", OF.activates == 1 && lora7_has(st_hex(NEW, 5, 5, 100, RUN)) == 1 && !lte_busy(&LT) && !FL.on);

        printf("서명이 틀린 파일\n");
        ota_fresh(60, NEW, RUN);
        OF.sig_ok = false;
        ota_offer(cmd, NEW, SV.size, 2);
        ok("시작", app_downlink(&A, APP_CFG_PORT, cmd, 9) && ota_active(&OT));
        took = ota_until(OTA_FAILED, 900);
        ok("다 받았지만 서명 검사에서 실패 (까닭 7)", OT.state == OTA_FAILED && OT.err == OTA_E_SIG && OT.got == 60u && memcmp(OF.mem, SV.file, SV.size) == 0);
        ota_run(90);
        printf("       (LTE 로 간 상태 %d개 · 실패 상태가 LTE 로 감: %d)\n", SV.st_n, srv_has(st_hex(NEW, 5, 7, 100, RUN)));
        ok("은행 안 바꿈 · 실패 상태(5 · 7)를 LoRa 로 · LTE 닫고 끔 · 평소 간격(1 s)", OF.activates == 0 && lora7_has(st_hex(NEW, 5, 7, 100, RUN)) == 1 &&
           !lte_busy(&LT) && !FL.on && ota_ms == 1000u);
        ota_run(120);
        ok("그 뒤로도 안 바꿈", OF.activates == 0 && OT.state == OTA_FAILED);

        printf("명령의 길이가 파일과 다름 (꼬리가 그 자리에 없음)\n");
        ota_fresh(60, NEW, RUN);
        ota_offer(cmd, NEW, SV.size - 48u, 2);
        ok("시작", app_downlink(&A, APP_CFG_PORT, cmd, 9));
        took = ota_until(OTA_FAILED, 900);
        ok("다 받은 뒤 꼬리 검사에서 실패 (까닭 6) · 은행 안 바꿈", OT.state == OTA_FAILED && OT.err == OTA_E_META && OF.activates == 0);
        ota_run(90);
        ok("LTE 닫고 끔", !lte_busy(&LT) && !FL.on);

        printf("서명은 맞지만 꼬리에 적힌 보드 · 판이 명령과 다름 (다른 보드용 파일을 이 보드용이라고 시킴)\n");
        ota_fresh(60, NEW, RUN);
        srv_new(60, NEW, 3);                         /* 파일은 보드 3 용 */
        ota_offer(cmd, NEW, SV.size, 2);             /* 명령은 보드 2 용이라고 함 */
        ok("시작 (명령만 보면 받을 만함)", app_downlink(&A, APP_CFG_PORT, cmd, 9));
        took = ota_until(OTA_FAILED, 900);
        ok("꼬리의 보드가 달라 실패 (까닭 6) · 서명 검사까지 안 감 · 은행 안 바꿈", OT.state == OTA_FAILED && OT.err == OTA_E_META && OF.activates == 0);
        ota_run(90);
        ota_fresh(60, NEW, RUN);
        srv_new(60, NEW + 1u, 2);                    /* 파일의 판이 명령과 다름 */
        SV.ver = NEW;                                /* (서버는 달라는 판 번호만 보고 줌) */
        ok("시작", app_downlink(&A, APP_CFG_PORT, cmd, 9));
        took = ota_until(OTA_FAILED, 900);
        ok("꼬리의 판이 달라 실패 (까닭 6) · 은행 안 바꿈", OT.state == OTA_FAILED && OT.err == OTA_E_META && OF.activates == 0);
        ota_run(90);
        ok("LTE 닫고 끔", !lte_busy(&LT) && !FL.on);

        printf("받다가 서버가 줄을 안 줌 → 900 s 뒤 그만둠\n");
        ota_fresh(100, NEW, RUN);
        ota_offer(cmd, NEW, SV.size, 2);
        ok("시작", app_downlink(&A, APP_CFG_PORT, cmd, 9));
        for (int g = 0; g < 300 && OT.got < 40u; g++) {
            ota_tick(true);
        }
        SV.silent = true;
        {
            const uint32_t rq = OT.reqs;
            const uint16_t got1 = OT.got;
            bool every_s = true;
            const uint32_t t0 = B.now;
            while (OT.state == OTA_FETCH && B.now - t0 < 1200u) {
                ota_tick(true);
                every_s = every_s && ota_ms == 1000u;
            }
            printf("       (%u s · 그동안 달라고 %lu번 · 받은 줄 %u → %u · POST %d · 다시 엶 %lu · 버린 줄 %lu)\n", (unsigned)(B.now - t0),
                   (unsigned long)(OT.reqs - rq), (unsigned)got1, (unsigned)OT.got, FL.posts, (unsigned long)LT.link_reopens, (unsigned long)LT.link_dropped);
            ok("새 줄이 900 s 안 옴 → 실패 (까닭 8)", got1 >= 40u && OT.state == OTA_FAILED && OT.err == OTA_E_STALL && B.now - t0 >= OTA_STALL_S - 10u &&
               B.now - t0 <= OTA_STALL_S + 10u);
            ok("그동안 8 s 마다 빠진 줄부터 다시 달라고 함 · 1 s 마다 깸 · LTE 칸 안 넘침", OT.reqs - rq >= 100u && OT.reqs - rq <= 120u && every_s &&
               LT.link_dropped == 0u);
            const unsigned pct = (unsigned)OT.got;       /* 100줄이라 받은 줄 수 = % */
            ota_run(90);
            ok("실패 상태(5 · 8 · 받은 %)를 LoRa 로 · 은행 안 바꿈 · LTE 닫고 끔 · 평소 간격(1 s)", lora7_has(st_hex(NEW, 5, 8, pct, RUN)) == 1 &&
               OF.activates == 0 && !lte_busy(&LT) && !FL.on && ota_ms == 1000u);
        }

        printf("LTE 연결을 아예 못 엶 (TLS 579)\n");
        ota_fresh(100, NEW, RUN);
        FL.tls_err = 579;
        {
            const uint32_t st0 = A.lte_link_starts, t0 = B.now;
            ok("시작", app_downlink(&A, APP_CFG_PORT, cmd, 9));
            ota_tick(true);
            for (int g = 0; g < 200 && lte_busy(&LT); g++) {
                ota_tick(true);
            }
            ok("5번 해 보고 LTE 를 끔 · 받기는 아직 기다리는 중", !lte_busy(&LT) && !FL.on && A.lte_last.data == LTE_D_TLS_FAIL && OT.state == OTA_FETCH &&
               OT.got == 0u && SV.reqs == 0);
            ota_tick(true);
            ok("LTE 가 꺼져 있어도 받는 중이면 1 s 마다 깸", ota_ms == 1000u && !lte_busy(&LT));
            took = ota_until(OTA_FAILED, 1200);
            printf("       (시작부터 %u s 에 그만둠 · LTE 켠 횟수 %lu)\n", (unsigned)(B.now - t0), (unsigned long)(A.lte_link_starts - st0));
            ok("900 s 뒤 그만둠 (까닭 8) · 그동안 LTE 를 다시 켜 봄", OT.state == OTA_FAILED && OT.err == OTA_E_STALL && B.now - t0 <= OTA_STALL_S + 10u &&
               A.lte_link_starts - st0 >= 2u);
            ota_run(120);
            ok("실패 상태(5 · 8 · 0 %)를 LoRa 로 · LTE 꺼짐 · 평소 간격(1 s)", lora7_has(st_hex(NEW, 5, 8, 0, RUN)) == 1 && !lte_busy(&LT) && !FL.on && ota_ms == 1000u);
        }

        printf("받는 중에 셀이 낮아 쉬러 감 → 그만두고 LTE 를 끔\n");
        ota_fresh(600, NEW, RUN);
        ota_offer(cmd, NEW, SV.size, 2);
        ok("시작 (600줄)", app_downlink(&A, APP_CFG_PORT, cmd, 9));
        for (int g = 0; g < 300 && OT.got < 50u; g++) {
            ota_tick(true);
        }
        B.batt = 3240;
        for (int g = 0; g < 200 && !A.batt_off; g++) {
            ota_tick(true);
        }
        {
            const uint16_t got1 = OT.got;
            ok("쉬러 간 그 걸음에 그만둠 (까닭 9)", A.batt_off && got1 >= 50u && got1 < 600u && OT.state == OTA_FAILED && OT.err == OTA_E_ABORT);
            ota_run(60);
            ok("LTE 닫고 끔 · 은행 안 바꿈 · 쉬어도 평소 간격(1 s)", !lte_busy(&LT) && !FL.on && OF.activates == 0 && ota_ms == lp_tick_ms(false));
            ok("쉬는 동안엔 상태를 안 올림 (마지막 보고만)", lora7_has(st_hex(NEW, 5, 9, (unsigned)got1 * 100u / 600u, RUN)) == 0);
            B.batt = 3700;
            ota_run(12 * 60);
            ok("셀이 오르면 다시 측정 · 그만둔 상태(5 · 9)를 LoRa 로 · 갱신은 다시 안 받음 · LTE 안 켬", !A.batt_off && OT.state == OTA_FAILED && OT.got == got1 &&
               lora7_has(st_hex(NEW, 5, 9, (unsigned)got1 * 100u / 600u, RUN)) == 1 && !lte_busy(&LT) && !FL.on);
        }
        unsigned pct_rest;
        {
            const uint16_t got1 = OT.got;
            const int er = OF.erases;
            pct_rest = (unsigned)got1 * 100u / 600u;
            B.batt = 3240;
            for (int g = 0; g < 200 && !A.batt_off; g++) {
                ota_tick(true);
            }
            ota_offer(cmd, NEW, SV.size, 2);
            ok("쉬는 중엔 명령 07 을 안 받음 (시작 안 함)", A.batt_off && app_downlink(&A, APP_CFG_PORT, cmd, 9) && OT.state == OTA_FAILED && OT.got == got1 &&
               OF.erases == er);
            ota_run(60);
            ok("  LTE 안 켬", !lte_busy(&LT) && !FL.on);
            B.batt = 3700;
            ota_run(12 * 60);
            ok("  셀이 오른 뒤 까닭 10 (셀이 낮음)을 올림", !A.batt_off && lora7_has(st_hex(NEW, 5, 10, (unsigned)got1 * 100u / 600u, RUN)) == 1);
        }

        printf("1분 보고용으로 LTE 연결을 열어 둔 빌드 (lte_keep): 보드 쪽 알림 · LTE 대답 본문의 \"C,<hex>\" 줄\n");
        ota_fresh(100, NEW, RUN);
        app_set_lte_keep(&A, true);
        ota_run(90);
        ok("연결 열림 · 갱신은 쉼", lte_link_up(&LT) && OT.state == OTA_IDLE);
        ok("앞에서 LTE 로 못 올린 마지막 상태(쉬는 중 거절 5 · 10)가 연결이 열리자 한 번 올라감", SV.st_n == 1 &&
           srv_has(st_hex(NEW, 5, 10, pct_rest, RUN)) == 1 && !A.ota_lte_pending);
        for (uint8_t st = APP_OTA_ST_TRIAL; st <= APP_OTA_ST_ROLLED; st++) {
            app_ota_note(&A, st, NEW);
            const bool pend = A.ota_lora_pending && A.ota_lte_pending;
            ota_run(10);
            ok(st == APP_OTA_ST_TRIAL ? "알림 6 (새 판으로 켜져 지켜보는 중) → LoRa · LTE 로 한 번씩" :
               st == APP_OTA_ST_CONFIRMED ? "알림 7 (새 판 확정) → LoRa · LTE 로 한 번씩" : "알림 8 (옛 판으로 되돌림) → LoRa · LTE 로 한 번씩",
               pend && lora7_has(st_hex(NEW, st, 0, 0, RUN)) == 1 && srv_has(st_hex(NEW, st, 0, 0, RUN)) == 1 && !A.ota_lora_pending && !A.ota_lte_pending);
        }
        ok("알림만으로는 아무것도 시작 안 함", OT.state == OTA_IDLE && OF.erases == 0 && lora7_n == 3 && SV.st_n == 4);
        {
            /* 서버가 다음 대답(1분 보고의 대답)에 명령 줄을 실어 줌 */
            static const char *junk[] = {"C,", "C,0", "C,07", "C,ZZ00", "C,0102030405060708090A0B0C0D0E0F1011", "C,07 6B0E60000012C002"};
            for (unsigned i = 0; i < sizeof(junk) / sizeof(junk[0]); i++) {
                SV.offer = junk[i];
                for (int g = 0; g < 100 && SV.offer != NULL; g++) {
                    ota_tick(true);
                }
                ota_run(5);
            }
            ok("깨진 명령 줄(빈 것 · 홀수 글자 · 16진 아님 · 16 B 넘음 · 길이 틀림)은 무시", SV.offers == 6 && OT.state == OTA_IDLE && A.lte_cmd_len == 0u &&
               SV.st_n == 4 && lora7_n == 3 && lte_link_up(&LT));
            const int sdp0 = B.sdp_calls;
            SV.offer = cline("0400");
            for (int g = 0; g < 100 && SV.offer != NULL; g++) {
                ota_tick(true);
            }
            ota_run(5);
            ok("LTE 로 온 다른 설정 명령(04 SDP810 끔)은 CRC 가 맞아도 무시 — LoRa 로만 받음 (12/1 검수)", !A.settings.sdp_off && B.sdp_calls == sdp0 &&
               A.lte_cmd_len == 0u);
            SV.offer = cline("090BB80C800BB8");
            for (int g = 0; g < 100 && SV.offer != NULL; g++) {
                ota_tick(true);
            }
            ota_run(5);
            ok("LTE 로 온 셀 문턱 09 는 받음 (12/3 유섭님)", app_batt_off_mv(&A) == 3000u && app_batt_on_mv(&A) == 3200u && A.lte_cmd_len == 0u);
            SV.offer = cline("09000000000000");
            for (int g = 0; g < 100 && SV.offer != NULL; g++) {
                ota_tick(true);
            }
            ota_run(5);
            ok("  09 0 0 0 → 기본값으로", app_batt_off_mv(&A) == 3250u);
            {
                /* 교정 명령 05 (a 0.95 · b −150 · Re 최소 1800): HTTPS 본문으로 오면 버리고, 서명 확인된 UDP 대답 줄일 때만 받음 (12/17 유섭님) */
                const char *c05 = cline("05013F73333302C31600000344E10000");
                const int cal0 = SV.cal_lines;
                SV.offer = c05;
                for (int g = 0; g < 100 && SV.offer != NULL; g++) {
                    ota_tick(true);
                }
                ota_run(5);
                ok("HTTPS 본문으로 온 교정 명령 05 는 CRC 가 맞아도 무시 (12/1 검수 그대로)", app_cal_value(&A, CAL_C_RE_A) == 0.97739 && A.lte_cmd_len == 0u &&
                   !LT.line_signed);
                LT.line_signed = true;               /* lte.c 가 서명 확인된 UDP 대답 줄을 넘길 때 켬 */
                LT.on_line(LT.on_line_ctx, c05);
                LT.line_signed = false;
                ota_run(70);
                ok("서명 확인된 UDP 대답으로 온 교정 명령 05 는 받음 (12/17 유섭님) — a · b · Re 최소가 한 번에",
                   fabs(app_cal_value(&A, CAL_C_RE_A) - 0.95) < 1e-6 && app_cal_value(&A, CAL_C_RE_B) == -150.0 && app_cal_value(&A, CAL_C_RE_MIN) == 1800.0);
                uint8_t cb[APP_CAL_LEN];
                (void)app_cal_encode(&A, cb);
                char ch[2 * APP_CAL_LEN + 1];
                for (unsigned k = 0; k < APP_CAL_LEN; k++) {
                    snprintf(ch + 2u * k, 3, "%02X", cb[k]);
                }
                ok("  바꾼 교정값을 LTE 로도 보고 (포트 4 줄) — LTE 전용 판에서 서버가 확인", SV.cal_lines > cal0 && strcmp(SV.last_cal, ch) == 0 && !A.cal_lte_pending);
                const int cal1 = SV.cal_lines;
                LT.line_signed = true;
                LT.on_line(LT.on_line_ctx, cline("05FF"));
                LT.line_signed = false;
                ota_run(70);
                ok("  05 FF (지금 값 알려 줘) → 값은 그대로 · 보고 한 줄 더", fabs(app_cal_value(&A, CAL_C_RE_A) - 0.95) < 1e-6 && SV.cal_lines == cal1 + 1);
                LT.line_signed = true;
                LT.on_line(LT.on_line_ctx, cline("0500"));
                LT.line_signed = false;
                ota_run(70);
                ok("  05 00 → 기본값으로", app_cal_value(&A, CAL_C_RE_A) == 0.97739 && SV.cal_lines == cal1 + 2);
            }
            SV.offer = "C,076B0E60000012C002,0000";  /* CRC 틀림 */
            for (int g = 0; g < 100 && SV.offer != NULL; g++) {
                ota_tick(true);
            }
            ota_run(5);
            ok("CRC 가 틀린 명령 07 은 무시", OT.state == OTA_IDLE && A.lte_cmd_len == 0u && OF.erases == 0);
            SV.offer = "C,076B0E60000012C002";       /* 예전 꼴 (CRC 없음) */
            for (int g = 0; g < 100 && SV.offer != NULL; g++) {
                ota_tick(true);
            }
            ota_run(5);
            ok("CRC 없는 명령 줄도 무시 (끊긴 줄 토막이 명령으로 보이는 일 막음)", OT.state == OTA_IDLE && A.lte_cmd_len == 0u && OF.erases == 0);
            SV.offer = cline("076B0E60000012C003");  /* 보드 3 용이라고 시킴 */
            for (int g = 0; g < 100 && SV.offer != NULL; g++) {
                ota_tick(true);
            }
            ota_run(10);
            ok("LTE 로 온 명령 07 (다른 보드용) → 안 받고 상태(5 · 2)를 LoRa · LTE 로", OT.state == OTA_IDLE && srv_has(st_hex(NEW, 5, 2, 0, RUN)) == 1 &&
               lora7_has(st_hex(NEW, 5, 2, 0, RUN)) == 1);
            SV.lossy = true;
            SV.crlf = true;                          /* 줄 끝 CRLF · 본문 끝 줄엔 줄바꿈 없음 */
            SV.no_last_nl = true;
            SV.offer = cline("076b0e60000012c002");  /* 소문자 16진 */
            for (int g = 0; g < 100 && SV.offer != NULL; g++) {
                ota_tick(true);
            }
            ota_run(3);
            ok("LTE 로 온 명령 07 → 받기 시작 (연결은 이미 열려 있음)", ota_active(&OT) && OT.ver == NEW && OT.size == 4800u);
            const uint32_t starts = A.lte_link_starts;
            took = ota_until(OTA_READY, 1200);
            printf("       (%u s · 달라고 %lu번 · 깨진 줄 %lu · 다시 엶 %lu)\n", (unsigned)took, (unsigned long)OT.reqs, (unsigned long)OT.bad_lines,
                   (unsigned long)LT.link_reopens);
            ok("다 받음 (줄 끝 CRLF · 끝 줄 줄바꿈 없음) · 파일 같음 · 연결을 다시 열지 않음", OT.state == OTA_READY && memcmp(OF.mem, SV.file, SV.size) == 0 &&
               A.lte_link_starts == starts && LT.link_reopens == 0u);
            ota_run(20);
            ok("은행 바꾸기 한 번 · 상태 4 를 두 길로", OF.activates == 1 && srv_has(st_hex(NEW, 4, 0, 100, RUN)) == 1 && lora7_has(st_hex(NEW, 4, 0, 100, RUN)) == 1);
            ota_run(60);
            ok("끝난 뒤에도 연결은 그대로 (1분 보고용)", lte_link_up(&LT) && FL.on && OF.activates == 1);
        }

        printf("연결을 열어 둔 빌드에서 받다가 쉬러 감 → 그만둠 상태를 다시 열린 연결로 올림 (12/1 검수)\n");
        ota_fresh(600, NEW, RUN);
        ota_run(90);
        ota_offer(cmd, NEW, SV.size, 2);
        ok("시작 (600줄)", lte_link_up(&LT) && app_downlink(&A, APP_CFG_PORT, cmd, 9));
        for (int g = 0; g < 300 && OT.got < 50u; g++) {
            ota_tick(true);
        }
        B.batt = 3240;
        for (int g = 0; g < 200 && !A.batt_off; g++) {
            ota_tick(true);
        }
        {
            const unsigned pct = (unsigned)OT.got * 100u / 600u;
            ota_run(60);
            ok("그만둠(까닭 9) · LTE 닫고 끔", A.batt_off && OT.state == OTA_FAILED && OT.err == OTA_E_ABORT && !lte_busy(&LT) && !FL.on);
            ok("닫히는 연결엔 상태를 못 실음 → 올릴 것으로 남겨 둠 (버리지 않음)", A.ota_lte_pending && srv_has(st_hex(NEW, 5, 9, pct, RUN)) == 0);
            B.batt = 3700;
            ota_run(14 * 60);
            ok("셀이 올라 연결이 다시 열리면 그만둠 상태(5 · 9)를 LTE 로 · LoRa 로도 한 번씩", !A.batt_off && lte_link_up(&LT) &&
               srv_has(st_hex(NEW, 5, 9, pct, RUN)) == 1 && lora7_has(st_hex(NEW, 5, 9, pct, RUN)) == 1 && !A.ota_lte_pending && !A.ota_lora_pending);
            ok("갱신은 다시 안 받음", OT.state == OTA_FAILED && OF.activates == 0);
        }
        app_set_lte_keep(&A, false);
        ota_run(90);
        ok("열어 두기를 끄면 LTE 닫고 끔", !lte_busy(&LT) && !FL.on);

        printf("갱신 상태를 LoRa 로 보내는 것은 링 기록이 아님: '보냄' 표시 · 뒤에 기다리는 1분 보고를 안 건드림\n");
        ota_fresh(100, NEW, RUN);
        idle_gas();
        ota_run(120);
        {
            const uint32_t rep = A.reports;
            bool flying = false;
            for (int g = 0; g < 100 && !flying; g++) {       /* 다음 1분 기록 N 이 나가는 데까지 */
                ota_tick(false);
                flying = A.reports > rep && A.tx_live && !A.tx_is_ota && !A.tx_is_cnt && !A.tx_is_lte && !A.tx_is_cal && !A.tx_is_live &&
                         A.tx_seq == RING.next_seq - 1u;
                if (!flying && R.tx_pending) {
                    push(&F, "+EVT:TX_DONE\r\n");
                }
            }
            const uint32_t seq_n = A.tx_seq, fail0 = A.send_fail;
            push(&F, "+EVT:SEND_CONFIRMED_FAILED\r\n");        /* N 은 송신 실패 */
            app_ota_note(&A, APP_OTA_ST_CONFIRMED, NEW);       /* 올릴 상태가 생김 */
            ota_tick(false);
            ok("1분 기록 N 송신 실패 → 링에 '안 보냄' 으로 남음 · 다음 차례로 갱신 상태(포트 7)가 나감", flying && A.send_fail == fail0 + 1u &&
               A.tx_live && A.tx_is_ota && t_find_unsent(5, &u) == RING_OK && u == seq_n && lora7_has(st_hex(NEW, 7, 0, 0, RUN)) == 1);
            for (int g = 0; g < 100 && A.reports == rep + 1u; g++) {    /* 송신 끝 소식 없이 다음 분 경계를 넘김 (1 s 마다 깸 — 12/17) */
                ota_tick(false);
            }
            ok("갱신 상태가 나가는 중에 1분 기록 N+1 이 생겨 뒤에서 기다림", A.reports == rep + 2u && A.fresh_pending && A.fresh_seq == seq_n + 1u &&
               A.tx_live && A.tx_is_ota);
            const uint32_t sent0 = A.sent;
            push(&F, "+EVT:TX_DONE\r\n");                     /* 갱신 상태 송신 끝 */
            ota_tick(false);
            ok("갱신 상태 송신 끝 → N 을 '보냄' 으로 바꾸지 않음 (그대로 '안 보냄')", A.sent == sent0 + 1u && t_find_unsent(5, &u) == RING_OK && u == seq_n);
            ok("기다리던 N+1 을 바로 보냄 (링 기록으로)", A.tx_live && !A.tx_is_ota && !A.fresh_pending && A.tx_seq == seq_n + 1u);
            push(&F, "+EVT:TX_DONE\r\n");
            ota_tick(false);
            ok("N+1 송신 끝 → N+1 만 '보냄' · N 은 아직 '안 보냄'", t_find_unsent(5, &u) == RING_OK && u == seq_n);
            const uint32_t res0 = A.resends;
            ota_run(60);
            ok("N 은 다시 보내기로 나가 '보냄' — 못 보낸 기록 없음 · 갱신 상태는 한 번만 나감", A.resends >= res0 + 1u && t_find_unsent(10, &u) == RING_E_MISSING &&
               lora7_n == 1);
        }

        printf("빠른 보고(5 s · 두 길)를 켠 벤치 빌드에서 받기: 보고와 갱신 줄이 LTE 칸(640 B)을 같이 씀\n");
        ota_fresh(200, NEW, RUN);
        SV.lossy = true;
        app_set_live(&A, 5u);
        ota_run(90);
        {
            const uint32_t lv0 = A.live_lte_sent, t0 = B.now;
            ota_offer(cmd, NEW, SV.size, 2);
            ok("시작 (연결은 빠른 보고용으로 이미 열려 있음)", lte_link_up(&LT) && A.live_paths == 3u && app_downlink(&A, APP_CFG_PORT, cmd, 9));
            took = ota_until(OTA_READY, 1500);
            const uint32_t secs = B.now - t0;
            printf("       (%u s · 달라고 %lu번 · 그동안 빠른 보고 LTE %lu개 · POST %d · 다시 엶 %lu · 버린 줄 %lu)\n", (unsigned)secs, (unsigned long)OT.reqs,
                   (unsigned long)(A.live_lte_sent - lv0), FL.posts, (unsigned long)LT.link_reopens, (unsigned long)LT.link_dropped);
            ok("다 받음 · 파일 같음", OT.state == OTA_READY && memcmp(OF.mem, SV.file, SV.size) == 0);
            ok("그동안 빠른 보고도 5 s 마다 LTE 로 감 · 버린 줄 0 · 다시 엶 0", A.live_lte_sent - lv0 + 3u >= secs / 5u && LT.link_dropped == 0u &&
               LT.link_reopens == 0u);
            ota_run(20);
            ok("은행 바꾸기 한 번", OF.activates == 1);
            app_set_live(&A, 0u);
            ota_run(90);
            ok("빠른 보고를 끄면 LTE 닫고 끔", !lte_busy(&LT) && !FL.on);
        }

        printf("받는 중 서버가 연결을 끊음 · 데이터 연결이 끊김 → 다시 열어 이어 받음\n");
        ota_fresh(300, NEW, RUN);
        ota_offer(cmd, NEW, SV.size, 2);
        ok("시작 (300줄)", app_downlink(&A, APP_CFG_PORT, cmd, 9));
        for (int g = 0; g < 300 && OT.got < 40u; g++) {
            ota_tick(true);
        }
        {
            const int er = OF.erases;
            FL.close_after_posts = FL.posts + 1;         /* 다음 POST 의 대답을 준 뒤 끊음 */
            for (int g = 0; g < 300 && LT.link_reopens < 1u; g++) {
                ota_tick(true);
            }
            const uint16_t got1 = OT.got;
            ok("끊긴 것을 알고 다시 여는 중 · 받기는 그대로 (다시 지우지 않음)", LT.link_reopens == 1u && OT.state == OTA_FETCH && OF.erases == er);
            for (int g = 0; g < 300 && OT.got < got1 + 40u; g++) {
                ota_tick(true);
            }
            ok("다시 열려 이어 받음", lte_link_up(&LT) && OT.got >= got1 + 40u);
            FL.act_open = false;                         /* 데이터 연결(PDP)이 끊김 */
            FL.tls_open = false;
            fake_lte_urc(&FL, "\r\n+QIURC: \"pdpdeact\",1\r\n");
            const uint16_t got2 = OT.got;
            for (int g = 0; g < 300 && OT.got < got2 + 40u; g++) {
                ota_tick(true);
            }
            ok("데이터 연결부터 다시 열어 이어 받음", lte_link_up(&LT) && OT.got >= got2 + 40u && LT.link_reopens == 2u && A.lte_link_starts > 0u);
            took = ota_until(OTA_READY, 1500);
            printf("       (달라고 %lu번 · 깨진 줄 %lu · 겹친 줄 %lu · 다시 엶 %lu · 버린 줄 %lu)\n", (unsigned long)OT.reqs, (unsigned long)OT.bad_lines,
                   (unsigned long)OT.dup_lines, (unsigned long)LT.link_reopens, (unsigned long)LT.link_dropped);
            ok("끝까지 받음 · 파일 같음 · 한 줄에 한 번씩만 씀", OT.state == OTA_READY && memcmp(OF.mem, SV.file, SV.size) == 0 && OF.writes == 300);
            ota_run(20);
            ok("은행 바꾸기 한 번", OF.activates == 1);
            ota_run(90);
        }

        printf("받는 중 LTE 모듈이 스스로 꺼짐 (셀 처짐 등)\n");
        ota_fresh(600, NEW, RUN);
        ota_offer(cmd, NEW, SV.size, 2);
        {
            const uint32_t t0 = B.now, st0 = A.lte_link_starts;
            ok("시작 (600줄)", app_downlink(&A, APP_CFG_PORT, cmd, 9));
            for (int g = 0; g < 400 && OT.got < 100u; g++) {
                ota_tick(true);
            }
            const uint16_t got1 = OT.got;
            FL.off_at = B.now;
            ota_tick(true);
            ota_tick(true);
            ok("꺼진 것을 앎 (결과 '도중에 꺼짐') · 받기는 기다림 · 1 s 마다 깸", !lte_busy(&LT) && A.lte_last.code == LTE_R_DROPPED && OT.state == OTA_FETCH &&
               ota_ms == 1000u);
            const uint32_t t_off = B.now;
            for (int g = 0; g < 400 && A.lte_link_starts == st0 + 1u && OT.state == OTA_FETCH; g++) {
                ota_tick(true);
            }
            printf("       (꺼진 때 시작 +%u s · 받은 줄 %u · 다시 켠 때 시작 +%u s — 연결 켠 지 %u s 뒤에야 다시 켬)\n", (unsigned)(t_off - t0), (unsigned)got1,
                   (unsigned)(B.now - t0), (unsigned)APP_LTE_LINK_RETRY_S);
            ok("연결을 켠 지 5분이 되는 때 다시 켬 (그때까지 줄 없음 300 s 가 안 차면 이어감)", A.lte_link_starts == st0 + 2u && OT.state == OTA_FETCH);
            took = ota_until(OTA_READY, 3000);
            ok("이어 받아 끝까지 · 파일 같음", OT.state == OTA_READY && memcmp(OF.mem, SV.file, SV.size) == 0 && OF.erases == 2 && OF.writes == 600);
            ota_run(20);
            ota_run(90);
            ok("은행 바꾸기 한 번 · LTE 닫고 끔", OF.activates == 1 && !lte_busy(&LT) && !FL.on);
        }

        printf("받은 줄을 플래시에 못 씀 (LTE 줄 읽는 중에 실패)\n");
        ota_fresh(100, NEW, RUN);
        OF.fail_write_at = 40;
        ota_offer(cmd, NEW, SV.size, 2);
        ok("시작", app_downlink(&A, APP_CFG_PORT, cmd, 9));
        took = ota_until(OTA_FAILED, 600);
        ok("40번째 줄 쓰기 실패 → 실패 (까닭 5) · 거기서 멈춤", OT.state == OTA_FAILED && OT.err == OTA_E_FLASH && OF.writes == 39 && OT.got == 39u);
        ota_run(90);
        ok("실패 상태(5 · 5 · 39 %)를 LoRa 로 · 은행 안 바꿈 · LTE 닫고 끔", lora7_has(st_hex(NEW, 5, 5, 39, RUN)) == 1 && OF.activates == 0 && !lte_busy(&LT) &&
           !FL.on && OF.writes == 39);

        printf("서버가 계속 404 (주소 · 토큰이 틀림)\n");
        ota_fresh(100, NEW, RUN);
        FL.http_status = 404;
        SV.silent = true;                            /* 거절하는 서버는 줄도 안 줌 */
        ok("시작", app_downlink(&A, APP_CFG_PORT, cmd, 9));
        took = ota_until(OTA_FAILED, 1200);
        printf("       (%u s · LTE 결과 데이터 %d · 오류 %u)\n", (unsigned)took, (int)A.lte_last.data, (unsigned)A.lte_last.link_err);
        ok("LTE 는 8번 거절 뒤 닫고(오류 404), 받기는 900 s 뒤 그만둠 (까닭 8)", OT.state == OTA_FAILED && OT.err == OTA_E_STALL && OT.got == 0u &&
           A.lte_last.data == LTE_D_HTTP_FAIL && A.lte_last.link_err == 404u);
        ota_run(APP_OTA_STATUS_HOLD_S + 30u);         /* 실패 상태가 200 을 못 받아 연결을 2분(HOLD)까지 열어 둠 (12/1 검수 c-7) */
        ok("LTE 꺼짐 · 평소 간격(1 s)", !lte_busy(&LT) && !FL.on && ota_ms == 1000u);

        printf("한 대답에 명령 줄이 둘 (지금 규칙: 한 걸음에 하나만 받음 — 서버는 한 대답에 한 줄만 실을 것)\n");
        ota_fresh(100, NEW, RUN);
        app_set_lte_keep(&A, true);
        ota_run(90);
        {
            static char two[160];
            snprintf(two, sizeof(two), "%s\n%s", cline("076B0E60000012C003"), cline("076B0E60000012C002"));
            SV.offer = two;
            for (int g = 0; g < 100 && SV.offer != NULL; g++) {
                ota_tick(true);
            }
            ota_run(5);
            ok("첫 줄(다른 보드용 → 거절)만 받고 둘째 줄(맞는 명령 07)은 버림", OT.state == OTA_IDLE && OF.erases == 0 &&
               lora7_has(st_hex(NEW, 5, 2, 0, RUN)) == 1);
        }
        app_set_lte_keep(&A, false);
        ota_run(90);
        ok("(LTE 닫고 끔)", !lte_busy(&LT) && !FL.on);

        printf("빠른 보고(5 s)와 같이 받는 중 연결이 소리 없이 죽음 (보낸 것이 서버에 안 닿고 대답도 없음) → 30 s 뒤 다시 열어 이어 받음\n");
        ota_fresh(300, NEW, RUN);
        ota_offer(cmd, NEW, SV.size, 2);
        app_set_live(&A, 5u);
        ota_run(90);
        ok("시작 (300줄)", lte_link_up(&LT) && app_downlink(&A, APP_CFG_PORT, cmd, 9) && OT.lines == 300u);
        for (int g = 0; g < 300 && OT.got < 60u; g++) {
            ota_tick(true);
        }
        {
            const uint16_t got1 = OT.got;
            const uint32_t re0 = LT.link_reopens;
            FL.dead_conn = true;
            for (int g = 0; g < 100 && LT.link_reopens == re0; g++) {
                ota_tick(true);
            }
            FL.dead_conn = false;
            printf("       (죽은 동안: 받은 줄 %u → %u · LTE 칸 %u B · 버린 줄 %lu)\n", (unsigned)got1, (unsigned)OT.got, (unsigned)LT.tx_len,
                   (unsigned long)LT.link_dropped);
            ok("대답 없음 30 s → 다시 엶 · 받기는 그대로 기다림", LT.link_reopens == re0 + 1u && OT.state == OTA_FETCH);
            took = ota_until(OTA_READY, 1500);
            printf("       (끝: 달라고 %lu번 · 겹친 줄 %lu · 버린 줄 %lu)\n", (unsigned long)OT.reqs, (unsigned long)OT.dup_lines, (unsigned long)LT.link_dropped);
            ok("다시 열린 뒤 이어 받아 끝 · 파일 같음", OT.state == OTA_READY && memcmp(OF.mem, SV.file, SV.size) == 0 && OF.writes == 300);
            ota_run(20);
            ok("은행 바꾸기 한 번", OF.activates == 1);
            app_set_live(&A, 0u);
            ota_run(90);
        }

        printf("받는 속도 (깨끗한 서버 · 320줄 = 15 KB · 대답 머리글 약 560 B)\n");
        ota_fresh(320, NEW, RUN);
        ota_offer(cmd, NEW, SV.size, 2);
        ok("시작", app_downlink(&A, APP_CFG_PORT, cmd, 9));
        for (int g = 0; g < 200 && !lte_link_up(&LT); g++) {
            ota_tick(true);
        }
        {
            const uint32_t t0 = B.now;
            took = ota_until(OTA_VERIFY, 3000);
            printf("       (%u s · 16줄 묶음마다 %.1f s · 달라고 %lu번 · 깨진 줄 %lu — 1500 B 읽기 경계에 걸린 줄이 묶음마다 하나쯤 깨져 8 s 를 기다림)\n",
                   (unsigned)(B.now - t0), (double)(B.now - t0) / 20.0, (unsigned long)OT.reqs, (unsigned long)OT.bad_lines);
            ok("다 받음 · 16줄 묶음 하나에 12 s 안쪽", OT.state == OTA_VERIFY && B.now - t0 <= 20u * 12u);
            took = ota_until(OTA_READY, 60);
            ota_run(20);
            ok("검사 · 은행 바꾸기", OF.activates == 1 && memcmp(OF.mem, SV.file, SV.size) == 0);
            ota_run(90);
            ok("LTE 닫고 끔 · 평소 간격(1 s)", !lte_busy(&LT) && !FL.on && ota_ms == 1000u);
        }
        (void)took;

        printf("원격 갱신을 UDP 길로 (12/7): 같은 320줄 — 대답이 조각 2개(16줄)씩 암호화 · 서명한 패킷으로\n");
        ota_fresh(320, NEW, RUN);
        {
            uint8_t ukey[32];
            for (int i = 0; i < 32; i++) {
                ukey[i] = (uint8_t)(0xA7 ^ (i * 29));
            }
            gmudp_derive(ukey, &FL.udp_keys);
            ok("UDP 보낼 곳 넣기", app_set_lte_udp(&A, "udp.example.com", 8092, ukey) && LT.udp);
            ota_offer(cmd, NEW, SV.size, 2);
            ok("시작", app_downlink(&A, APP_CFG_PORT, cmd, 9));
            for (int g = 0; g < 200 && !lte_link_up(&LT); g++) {
                ota_tick(true);
            }
            const uint32_t t0 = B.now;
            took = ota_until(OTA_VERIFY, 3000);
            printf("       (%u s · 달라고 %lu번 · 깨진 줄 %lu · 패킷 올림 %d개 %ld B · 내림 %ld B · 버린 패킷 %lu)\n", (unsigned)(B.now - t0),
                   (unsigned long)OT.reqs, (unsigned long)OT.bad_lines, FL.udp_got, FL.udp_up_bytes, FL.udp_dn_bytes, (unsigned long)LT.udp_bad);
            ok("다 받음 · 깨진 줄 없음 (패킷째 오므로 줄이 안 끊김) · TLS 안 씀", OT.state == OTA_VERIFY && OT.bad_lines == 0u && FL.sslopen_cmds == 0 &&
               FL.udpopen_cmds >= 1 && LT.udp_bad == 0u);
            ok("HTTPS 보다 안 느림 (16줄 묶음 하나에 12 s 안쪽)", B.now - t0 <= 20u * 12u);
            took = ota_until(OTA_READY, 60);
            ota_run(20);
            ok("검사 · 은행 바꾸기 · 받은 파일이 같음", OF.activates == 1 && memcmp(OF.mem, SV.file, SV.size) == 0);
            ota_run(90);
            ok("LTE 닫고 끔", !lte_busy(&LT) && !FL.on);
            (void)took;
        }
    }

    printf("받은 순번 알림 없이 (받음 없음 동작, 12/1): 송신 끝 = 보냄 · 7일 안에서 다시 보냄 · 시간당 120개\n");
    {
        sq_boot();
        sq_run(10 * 60);
        ok("(가입 · 1분 보고 10개쯤 나감)", A.reports >= 9u && SQ.n >= 9);
        ok("다 송신 끝 → 다시 보냄 없음 · 받음 없음 동작", sq_resent_since(0) == 0 && !A.ack_ok && !A.rs_ackmode);

        /* 7일: 8일 된 기록 · 6일 된 기록을 못 보낸 채로 링에 넣음 */
        report_t o;
        memset(&o, 0, sizeof(o));
        o.patm_pa = 101000.0;
        o.sdp_dp_pa = o.t_probe_c = o.t_box_c = NAN;
        uint8_t b8[REPORT_LEN], b6[REPORT_LEN];
        o.seq = 30000u;
        o.unix_s = B.now - 8u * 86400u;
        report_encode(&o, b8);
        o.seq = 30001u;
        o.unix_s = B.now - 6u * 86400u;
        report_encode(&o, b6);
        uint32_t q8, q6;
        ok("(링에 8일 · 6일 된 못 보낸 기록)", t_ring_append(b8, &q8) == RING_OK && t_ring_append(b6, &q6) == RING_OK);
        const int i0 = SQ.n;
        sq_run(2 * 60);
        ok("6일 된 것은 다시 보냄 · 8일 된 것은 안 보냄", sq_count(i0, 30001u, true) == 1 && sq_count(i0, 30000u, true) == 0 &&
           sq_count(i0, 30000u, false) == 0);

        /* 송신 실패가 150분 이어짐 → 못 보낸 기록 150개. 다시 보내기는 20 s 간격 · 시간당 120개까지 */
        SQ.tx_fail = 1;
        const int i1 = SQ.n;
        const uint32_t t1 = B.now;
        sq_run(150 * 60);
        int att = 0;
        uint32_t gap_min = 0xFFFFFFFFu, last_t = 0;
        for (int i = i1; i < SQ.n; i++) {
            if (SQ.rs[i]) {
                if (att > 0 && SQ.t[i] - last_t < gap_min) {
                    gap_min = SQ.t[i] - last_t;
                }
                last_t = SQ.t[i];
                att++;
            }
        }
        printf("       (실패 150분: 다시 보내 본 수 %d · 가장 짧은 간격 %u s)\n", att, (unsigned)gap_min);
        ok("실패 중에도 다시 보내 보기는 20 s 넘는 간격 · 시간당 120개 안 (150분 ≤ 360)", att > 0 && att <= 360 && gap_min >= 20u &&
           B.now - t1 >= 150u * 60u);
        uint32_t u;
        ok("(못 보낸 기록이 쌓임)", t_find_unsent(200, &u) == RING_OK);
        SQ.tx_fail = 0;
        A.rs_hour_s = A.up_s;               /* 시간 창을 여기서부터 셈 (시험이 셈 맞추려고) */
        A.rs_hour_n = 0u;
        const int i2 = SQ.n;
        const uint32_t t2 = B.now;
        sq_run(3600 - 10);
        const int h1 = sq_resent_since(i2);
        uint32_t last_rs = 0;
        for (int i = i2; i < SQ.n; i++) {
            if (SQ.rs[i]) last_rs = SQ.t[i];
        }
        printf("       (나아진 뒤 첫 한 시간: 다시 보냄 %d · 마지막 %u s 째)\n", h1, (unsigned)(last_rs - t2));
        ok("한 시간에 120개 안 (1분 보고 사이 20 s 간격이라 120개 언저리)", h1 <= (int)APP_RESEND_HOUR_MAX && h1 >= 100);
        bool order = true;
        for (int i = i2, prev = -1; i < SQ.n; i++) {
            if (SQ.rs[i]) {
                order = order && (int)SQ.seq[i] > prev;
                prev = SQ.seq[i];
            }
        }
        ok("오래된 것부터 차례로", order);
        sq_run(3600);
        ok("다음 시간에 나머지 · 그 뒤 못 보낸 기록 없음", sq_resent_since(i2) >= 150 && sq_resent_since(i2) <= 160 &&
           t_find_unsent(250, &u) == RING_E_MISSING);
        const int i3 = SQ.n;
        sq_run(2 * 3600);
        ok("송신 끝 = 보냄이라 다시 안 보냄 (알림이 없어도 계속 보내지 않음)", sq_resent_since(i3) == 0);
    }

    printf("LoRa 받은 순번 알림 08 SS SS (12/1): S 이하는 안 보냄 · 안 받은 것은 90분 뒤 다시\n");
    {
        const uint16_t top = (uint16_t)(A.counter.report_seq - 1u);
        const uint16_t s1 = (uint16_t)(top - 5u);
        lora_ack(s1);
        const int i0 = SQ.n;
        sq_run(60);
        ok("알림을 받음 → 받음 있음", A.ack_ok && A.ack_seq == s1 && A.acks == 1u);
        ok("모르는 순번(아직 안 만든 것) → 무시", !app_downlink(&A, APP_CFG_PORT, (const uint8_t[]){APP_CFG_ACK, (uint8_t)((top + 9u) >> 8), (uint8_t)(top + 9u)}, 3) &&
           A.ack_seq == s1);
        ok("뒤로 간 알림 → 그대로 (큰 쪽)", app_downlink(&A, APP_CFG_PORT, (const uint8_t[]){APP_CFG_ACK, (uint8_t)((s1 - 3u) >> 8), (uint8_t)(s1 - 3u)}, 3) &&
           A.ack_seq == s1);
        ok("길이 틀림 → 모르는 명령", !app_downlink(&A, APP_CFG_PORT, (const uint8_t[]){APP_CFG_ACK, 0}, 2));
        sq_run(60 * 60);
        ok("송신은 끝났고 90분이 안 된 것은 기다림 → 1시간 동안 다시 보냄 없음", sq_resent_since(i0) == 0);
        /* 서버가 30분마다 지금까지 다 받았다고 알림 → 3시간 동안 다시 보냄 0 */
        const int i1 = SQ.n;
        for (int k = 0; k < 6; k++) {
            (void)app_downlink(&A, APP_CFG_PORT, (const uint8_t[]){APP_CFG_ACK, (uint8_t)((A.counter.report_seq - 1u) >> 8), (uint8_t)(A.counter.report_seq - 1u)}, 3);
            sq_run(30 * 60);
        }
        ok("다 받았다는 알림이 이어지면 다시 보냄 없음", sq_resent_since(i1) == 0 && A.rs_ackmode);
        /* 알림이 끊김: 마지막 S 뒤 기록이 90분 지나면 오래된 것부터 한 번씩, 한 바퀴 뒤 1시간 쉼 */
        const uint16_t s_last = A.ack_seq;
        const int i2 = SQ.n;
        sq_run(3 * 3600);
        bool above = true;
        int first = -1;
        for (int i = i2; i < SQ.n; i++) {
            if (SQ.rs[i]) {
                above = above && (uint16_t)(SQ.seq[i] - s_last) >= 1u && (uint16_t)(SQ.seq[i] - s_last) < 0x8000u;
                if (first < 0) first = SQ.seq[i];
            }
        }
        printf("       (알림 끊긴 3시간: 다시 보냄 %d · 첫 순번 %d · 마지막 알림 #%u)\n", sq_resent_since(i2), first, (unsigned)s_last);
        ok("받은 것(S 이하)은 한 번도 안 다시 보냄 · 안 받은 것을 S+1 부터", sq_resent_since(i2) > 0 && above && first == (int)(uint16_t)(s_last + 1u));
        ok("시간당 120개 안", sq_resent_since(i2) <= 3 * (int)APP_RESEND_HOUR_MAX);
        /* 24시간 알림 없음 → 받음 없음 동작(송신 끝 = 보냄)으로 */
        A.ack_up_s = A.up_s - APP_ACK_STALE_S;
        const int i3 = SQ.n;
        sq_run(3 * 3600);
        ok("24시간 알림이 없으면 받음 없음 동작 → 송신 끝난 것은 다시 안 보냄", !A.rs_ackmode && sq_resent_since(i3) == 0);
    }

    printf("순번 16비트 한 바퀴 (65535 → 0) 와 LTE 한 시간 묶음 (12/1)\n");
    {
        sq_boot();
        A.counter.report_seq = 65440u;      /* LoRa 가 끊기는 시간(켠 뒤 약 70–130분)에 한 바퀴 돎 */
        memset(&S2, 0, sizeof(S2));
        S2.base = S2.next = 65440u;
        S2.ack_on = true;
        S2.bad_crc = true;
        s2_active = true;
        ok("LTE 보낼 곳", app_set_lte_link(&A, "h.example.com", "/lte/tok"));
        app_set_lte_hourly(&A, true);
        FL.body_cb = s2_reply;
        FL.body_ctx = &S2;
        sq_run(4 * 60);
        ok("5분 전엔 LTE 안 켬", !SQ.lte_seen_on && A.hb_sessions == 0u);
        sq_run(4 * 60);
        printf("       (첫 묶음: 줄 %lu · POST %d · 서버 S #%u)\n", (unsigned long)A.hb_sent, S2.posts, (unsigned)(uint16_t)(S2.next - 1u));
        ok("켠 뒤 5분에 첫 묶음: 받음 없음 · 보낼 것 없음 → 가장 새 1분 보고 한 줄로 물어봄", A.hb_sessions == 1u && A.hb_sent == 1u &&
           S2.lte_n == 1 && (uint16_t)(A.counter.report_seq - 1u - S2.lte_seq[0]) <= 4u && S2.lte_seq[0] >= 65444u);
        ok("CRC 틀린 A 줄은 무시 → 여전히 받음 없음", !A.ack_ok && A.acks == 0u);
        ok("다 보내고 닫고 끔 · 정상 닫힘 · 열림은 LoRa 로 안 올림", A.hb_ok == 1u && !A.hb_on && !FL.on && !lte_busy(&LT) && SQ.port2 == 0);
        S2.bad_crc = false;
        sq_run(60 * 60);
        printf("       (둘째 묶음: 줄 %lu · 받음 #%u · 서버 S #%u)\n", (unsigned long)A.hb_sent, (unsigned)A.ack_seq, (unsigned)(uint16_t)(S2.next - 1u));
        ok("다음 시간: A 줄을 받아 받음 있음 · 다 받았으니 한 줄로 끝 · 끔", A.hb_sessions == 2u && A.ack_ok &&
           (uint16_t)(S2.next - 1u - A.ack_seq) <= 3u && A.hb_ok == 2u && A.hb_sent == 2u && !FL.on && SQ.port2 == 0);

        /* LoRa 는 송신 끝인데 서버엔 안 닿음 (확인 없는 송신이 사라짐) → 한 시간 쌓인 것을 다음 묶음이 LTE 로 */
        S2.lora_lost = true;
        const uint16_t s_before = A.ack_seq;
        const int l0 = S2.lte_n;
        const uint32_t res0 = A.resends;
        const int p0 = S2.posts;
        for (int g = 0; g < 20000 && A.hb_sessions == 2u; g++) {
            sq_tick();
        }
        for (int g = 0; g < 600 && A.hb_on; g++) {
            sq_tick();
        }
        const uint16_t top = (uint16_t)(A.counter.report_seq - 1u);   /* 묶음을 닫은 때의 가장 새 순번 */
        sq_run(60);
        /* 첫 줄은 계량기가 아는 S 다음 것 · 그 대답의 A 줄로 서버가 LoRa 로 이미 받은 것은 건너뜀 → 그 뒤는 하나씩 */
        bool inorder = S2.lte_n > l0 + 2 && S2.lte_seq[l0] == (uint16_t)(s_before + 1u);
        bool wrapped = false;
        for (int i = l0 + 1; i < S2.lte_n; i++) {
            const uint16_t d = (uint16_t)(S2.lte_seq[i] - S2.lte_seq[i - 1]);
            inorder = inorder && d >= 1u && d < 0x8000u && (i == l0 + 1 || d == 1u);
            wrapped = wrapped || S2.lte_seq[i] < S2.lte_seq[i - 1];
        }
        printf("       (셋째 묶음: 줄 %d (#%u → #%u) · POST %d · 한 POST 최대 %d 줄 · 버린 줄 %lu · 걸린 %lu s)\n", S2.lte_n - l0,
               (unsigned)S2.lte_seq[l0], (unsigned)S2.lte_seq[S2.lte_n - 1], S2.posts - p0, S2.max_lines, (unsigned long)LT.link_dropped,
               (unsigned long)(A.hb_end_s - A.hb_start_s));
        ok("안 받은 것을 오래된 것부터 빠짐없이 차례로 (65535 → 0 넘어감)", inorder && wrapped && S2.lte_seq[S2.lte_n - 1] == top);
        ok("640 B 칸: 한 POST 6줄까지 · 버린 줄 없음", S2.max_lines <= 6 && S2.max_lines >= 5 && LT.link_dropped == 0u);
        ok("서버가 다 받음 → A 줄로 받음 알림이 끝까지 (한 바퀴 넘어)", A.ack_seq == top && (uint16_t)(S2.next - 1u) == top);
        ok("다 보내고 닫고 끔 · LoRa 로 안 올림 · 그동안 LoRa 다시 보내기 없음", A.hb_ok == 3u && !FL.on && !lte_busy(&LT) && SQ.port2 == 0 &&
           A.resends == res0);
        ok("한 바퀴 넘은 LoRa 알림도 맞게: 지금 순번보다 앞선 S → 무시", !app_downlink(&A, APP_CFG_PORT, (const uint8_t[]){APP_CFG_ACK, (uint8_t)((top + 2u) >> 8), (uint8_t)(top + 2u)}, 3));

        /* 셀이 3.30 V 아래 (쉬기 문턱 3.25 V 위) → 그 시간 건너뜀 */
        B.batt = 3280;
        SQ.lte_seen_on = false;
        const uint32_t sk0 = A.hb_skips, se0 = A.hb_sessions;
        sq_run(60 * 60);
        ok("셀이 낮으면 그 시간 건너뜀 · LTE 안 켬", A.hb_skips == sk0 + 1u && A.hb_sessions == se0 && !SQ.lte_seen_on);
        /* 쉬는 중(batt_off) → 보내지 않음 */
        B.batt = 3200;
        sq_run(70 * 60);
        ok("쉬는 동안 LTE 안 켬", A.batt_off && A.hb_sessions == se0 && !SQ.lte_seen_on);
        B.batt = 3700;
        for (int g = 0; g < 4000 && A.hb_sessions == se0; g++) {
            sq_tick();
        }
        for (int g = 0; g < 600 && A.hb_on; g++) {
            sq_tick();
        }
        printf("       (쉬기 뒤: 묶음 %lu · 받음 #%u · 가장 새 #%u)\n", (unsigned long)A.hb_sessions, (unsigned)A.ack_seq,
               (unsigned)(uint16_t)(A.counter.report_seq - 1u));
        ok("쉬기에서 나오면 밀린 묶음을 보냄 → 서버가 다 받음 · 끔", !A.batt_off && A.hb_sessions == se0 + 1u && A.hb_ok == 4u &&
           (uint16_t)(S2.next - 1u) == (uint16_t)(A.counter.report_seq - 1u) && A.ack_seq == (uint16_t)(S2.next - 1u));
        sq_run(60);
        ok("(끔)", !FL.on);

        /* 빠른 보고 · LTE_MINUTE 동안은 쉼 */
        app_set_lte_keep(&A, true);
        const uint32_t se1 = A.hb_sessions;
        sq_run(70 * 60);
        ok("LTE_MINUTE(연결 열어 둠) 동안은 묶음 안 함", A.hb_sessions == se1 && lte_link_up(&LT));
        app_set_lte_keep(&A, false);
        sq_run(90);
        s2_active = false;
        FL.body_cb = NULL;
    }





    test_events();
    test_batt_gone();
    test_ack_fix();
    test_ota_c();
    test_rejoin_timesync();
    test_lte_timesync();
    test_lte_mode_fail();
    test_udp_hourly();
    test_udp_ctr();
    test_udp_boot_totals();
    test_udp_hourly_ctr_fail();
    test_1217();
    test_1217b();
    test_1217c();

    printf("\n%d / %d 통과\n", checks - fails, checks);
    if (g_vec != NULL) {
        fclose(g_vec);
    }
    return fails ? 1 : 0;
}
