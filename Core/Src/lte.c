/* LTE 모듈 EG915U — 설명은 lte.h */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lte.h"

void lte_init(lte_t *l, const lte_io_t *io)
{
    memset(l, 0, sizeof(*l));
    l->io = *io;
}

bool lte_busy(const lte_t *l)
{
    return l->state != LTE_S_IDLE;
}

static void go(lte_t *l, lte_state_t s, uint32_t now)
{
    l->state = s;
    l->t_state = now;
}

static uint32_t since(const lte_t *l, uint32_t now)
{
    return now - l->t_state;
}

/* ---------- 줄 받기 · 명령 ---------- */

static bool read_line(lte_t *l)
{
    int c;
    while ((c = l->io.getc(l->io.ctx)) >= 0) {
        if (c == '\r') {
            continue;
        }
        if (c == '\n') {
            if (l->line_len == 0u) {
                continue;
            }
            l->line[l->line_len] = '\0';
            l->line_len = 0;
            return true;
        }
        if (l->line_len < LTE_LINE_MAX - 1u) {
            l->line[l->line_len++] = (char)c;
        }
    }
    return false;
}

/* 명령 하나: OK 면 0, ERROR 면 −2, 시간 넘으면 −1. want 로 시작하는 줄이 오면 그 뒤를 val 에 담음 */
int lte_cmd(lte_t *l, const char *cmd, const char *want, char *val, size_t val_len, uint32_t timeout_ms)
{
    if (val != NULL && val_len > 0u) {
        val[0] = '\0';
    }
    while (read_line(l)) {
        /* 앞서 쌓인 줄(시작 알림 RDY 등)은 버림 */
    }
    l->line_len = 0;
    if (l->io.write(l->io.ctx, cmd, strlen(cmd)) != 0 || l->io.write(l->io.ctx, "\r\n", 2) != 0) {
        return -2;
    }
    const uint32_t t0 = l->io.ms(l->io.ctx);
    for (;;) {
        if (!read_line(l)) {
            if ((uint32_t)(l->io.ms(l->io.ctx) - t0) >= timeout_ms) {
                return -1;
            }
            continue;
        }
        if (strcmp(l->line, cmd) == 0) {
            continue;                           /* 메아리 (ATE0 전) */
        }
        if (strcmp(l->line, "OK") == 0) {
            return 0;
        }
        if (strcmp(l->line, "ERROR") == 0 || strncmp(l->line, "+CME ERROR", 10) == 0) {
            return -2;
        }
        if (want != NULL && val != NULL && strncmp(l->line, want, strlen(want)) == 0) {
            const char *v = l->line + strlen(want);
            while (*v == ' ') {
                v++;
            }
            strncpy(val, v, val_len - 1u);
            val[val_len - 1u] = '\0';
        }
    }
}

/* ---------- 단계 ---------- */

static void begin(lte_t *l, uint32_t now)
{
    memset(&l->res, 0, sizeof(l->res));
    l->res.csq = 99;
    l->res.code = LTE_R_OK;
    l->abort = l->reset_done = l->done = false;
    l->off_way = LTE_OFF_NONE;
    l->t_start = now;
}

bool lte_is_on(const lte_t *l)
{
    return l->io.status != NULL && l->io.status(l->io.ctx);   /* lte_init 전이면 꺼진 것으로 */
}

bool lte_start(lte_t *l, uint32_t now)
{
    if (lte_busy(l)) {
        return false;
    }
    begin(l, now);
    l->tests++;
    if (lte_is_on(l)) {
        l->off_way = LTE_OFF_FAILED;            /* 이미 켜져 있음 — 누르면 꺼지므로 누르지 않음 */
        go(l, LTE_S_IO, now);
        return true;
    }
    l->io.pwrkey(l->io.ctx, true);
    go(l, LTE_S_PRESS, now);
    return true;
}

void lte_stop(lte_t *l)
{
    if (lte_busy(l)) {
        l->abort = true;
    }
}

static void fail(lte_t *l, lte_code_t c)
{
    if (l->res.code == LTE_R_OK) {
        l->res.code = c;
    }
}

static void key_off(lte_t *l, uint32_t now)
{
    l->io.io_on(l->io.ctx, false);              /* 1.8 V 핀을 아날로그로 — 꺼지는 모듈 쪽으로 전압을 안 냄 */
    l->io.pwrkey(l->io.ctx, true);
    go(l, LTE_S_KEY_OFF, now);
}

bool lte_off_start(lte_t *l, uint32_t now)
{
    if (lte_busy(l) || !lte_is_on(l)) {
        return false;
    }
    begin(l, now);
    l->res.code = LTE_R_LEFT_ON;
    l->off_way = LTE_OFF_FAILED;
    key_off(l, now);
    return true;
}

static void finish(lte_t *l, uint32_t now)
{
    l->io.io_on(l->io.ctx, false);
    l->res.off = l->io.status(l->io.ctx) ? LTE_OFF_FAILED : l->off_way;
    l->res.secs = (uint16_t)((now - l->t_start) > 65535u ? 65535u : (now - l->t_start));
    l->done = true;
    go(l, LTE_S_IDLE, now);
}

/* 망에 이미 말이 통하는 단계에서 멈추라면 AT 로 끔 */
static bool talking(lte_state_t s)
{
    return s == LTE_S_AT || s == LTE_S_SIM || s == LTE_S_REG || s == LTE_S_INFO ||
           s == LTE_S_APN || s == LTE_S_ACT_WAIT || s == LTE_S_PING_WAIT || s == LTE_S_DEACT_WAIT;
}

/* 대답을 기다리지 않고 명령만 보냄 (오래 걸리는 명령 · 결과가 나중 URC 로 오는 명령) */
static void send_only(lte_t *l, const char *cmd)
{
    while (read_line(l)) {
        /* 앞서 쌓인 줄은 버림 */
    }
    l->line_len = 0;
    (void)l->io.write(l->io.ctx, cmd, strlen(cmd));
    (void)l->io.write(l->io.ctx, "\r\n", 2);
}

static bool is_err(const char *s) { return strcmp(s, "ERROR") == 0 || strncmp(s, "+CME ERROR", 10) == 0; }

/* 데이터 시험을 끝내고 연결이 열렸으면 닫음 */
static void data_end(lte_t *l, lte_data_t d, bool opened, uint32_t now)
{
    if (l->res.data == LTE_D_NONE) {
        l->res.data = d;
    }
    if (opened) {
        send_only(l, "AT+QIDEACT=1");
        go(l, LTE_S_DEACT_WAIT, now);
    } else {
        go(l, LTE_S_QPOWD, now);
    }
}

bool lte_step(lte_t *l, uint32_t now)
{
    if (talking(l->state) && !l->io.status(l->io.ctx)) {
        /* 말이 통하던 모듈이 스스로 꺼짐 (셀 처짐 · 내부 리셋 등) — 끌 것 없이 결과만 남김 */
        fail(l, LTE_R_DROPPED);
        l->off_way = LTE_OFF_NONE;
        finish(l, now);
        return false;
    }
    if (l->abort && talking(l->state)) {
        fail(l, LTE_R_ABORTED);
        if (l->state == LTE_S_APN || l->state == LTE_S_ACT_WAIT || l->state == LTE_S_PING_WAIT) {
            l->res.data = LTE_D_ABORTED;
        }
        go(l, LTE_S_QPOWD, now);                /* AT+QPOWD 는 열린 데이터 연결도 같이 닫음 */
    }
    char v[48];
    switch (l->state) {
    case LTE_S_IDLE:
        return false;

    case LTE_S_PRESS:
        if (since(l, now) >= LTE_KEY_ON_S) {
            l->io.pwrkey(l->io.ctx, false);
            go(l, LTE_S_WAIT_STATUS, now);
        }
        break;

    case LTE_S_WAIT_STATUS:
        if (l->io.status(l->io.ctx)) {
            l->off_way = LTE_OFF_FAILED;        /* 켜졌음 — 끌 때까지는 '못 끔' */
            if (l->abort) {
                fail(l, LTE_R_ABORTED);
                key_off(l, now);
            } else {
                go(l, LTE_S_IO, now);
            }
        } else if (since(l, now) >= LTE_STATUS_ON_S) {
            fail(l, l->abort ? LTE_R_ABORTED : LTE_R_NO_POWER);
            finish(l, now);
        }
        break;

    case LTE_S_IO:
        if (l->abort) {
            fail(l, LTE_R_ABORTED);
            key_off(l, now);
        } else if (l->io.io_on(l->io.ctx, true)) {
            go(l, LTE_S_AT, now);
        } else if (since(l, now) >= LTE_IO_S) {
            fail(l, LTE_R_NO_IO);
            key_off(l, now);
        }
        break;

    case LTE_S_AT:
        if (lte_cmd(l, "AT", NULL, NULL, 0, 500u) == 0) {
            (void)lte_cmd(l, "ATE0", NULL, NULL, 0, LTE_CMD_MS);
            (void)lte_cmd(l, "AT+CMEE=1", NULL, NULL, 0, LTE_CMD_MS);
            go(l, LTE_S_SIM, now);
        } else if (since(l, now) >= LTE_AT_S) {
            fail(l, LTE_R_NO_AT);
            key_off(l, now);
        }
        break;

    case LTE_S_SIM:
        if (lte_cmd(l, "AT+CPIN?", "+CPIN:", v, sizeof(v), LTE_CMD_MS) == 0 && strstr(v, "READY") != NULL) {
            go(l, LTE_S_REG, now);
        } else if (since(l, now) >= LTE_SIM_S) {
            fail(l, LTE_R_NO_SIM);
            go(l, LTE_S_QPOWD, now);
        }
        break;

    case LTE_S_REG:
        if (lte_cmd(l, "AT+CEREG?", "+CEREG:", v, sizeof(v), LTE_CMD_MS) == 0) {
            const char *comma = strchr(v, ',');   /* "+CEREG: n,stat[,...]" */
            if (comma != NULL) {
                l->res.reg = (uint8_t)atoi(comma + 1);
            }
        }
        if (l->res.reg != 1u && l->res.reg != 5u &&
            lte_cmd(l, "AT+CREG?", "+CREG:", v, sizeof(v), LTE_CMD_MS) == 0) {
            /* EU 판은 2G(GSM)도 됨 — LTE 가 없는 곳에서는 +CREG 로 등록됨이 옴 */
            const char *comma = strchr(v, ',');
            const uint8_t st = comma != NULL ? (uint8_t)atoi(comma + 1) : 0u;
            if (st == 1u || st == 5u) {
                l->res.reg = st;
            }
        }
        if (l->res.reg == 1u || l->res.reg == 5u) {
            go(l, LTE_S_INFO, now);
        } else if (since(l, now) >= LTE_REG_S) {
            fail(l, LTE_R_NO_NET);
            go(l, LTE_S_INFO, now);             /* 그래도 신호 세기는 읽어 둠 */
        }
        break;

    case LTE_S_INFO:
        if (lte_cmd(l, "AT+CSQ", "+CSQ:", v, sizeof(v), LTE_CMD_MS) == 0) {
            l->res.csq = (uint8_t)atoi(v);      /* "rssi,ber" */
        }
        if (lte_cmd(l, "AT+COPS?", "+COPS:", v, sizeof(v), LTE_CMD_MS) == 0) {
            const char *q1 = strchr(v, '"');    /* 0,0,"이름",7 */
            const char *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
            if (q1 != NULL && q2 != NULL) {
                size_t n = (size_t)(q2 - q1 - 1);
                if (n >= sizeof(l->res.oper)) {
                    n = sizeof(l->res.oper) - 1u;
                }
                memcpy(l->res.oper, q1 + 1, n);
                l->res.oper[n] = '\0';
            }
        }
        go(l, (l->data_on && (l->res.reg == 1u || l->res.reg == 5u)) ? LTE_S_APN : LTE_S_QPOWD, now);
        break;

    case LTE_S_APN:
        if (lte_cmd(l, "AT+QICSGP=1,1,\"" LTE_APN "\",\"\",\"\",0", NULL, NULL, 0, LTE_CMD_MS) == 0) {
            send_only(l, "AT+QIACT=1");
            go(l, LTE_S_ACT_WAIT, now);
        } else {
            data_end(l, LTE_D_APN_FAIL, false, now);
        }
        break;

    case LTE_S_ACT_WAIT:
        while (l->state == LTE_S_ACT_WAIT && read_line(l)) {
            if (strcmp(l->line, "OK") == 0) {
                if (lte_cmd(l, "AT+QIACT?", "+QIACT:", v, sizeof(v), LTE_CMD_MS) == 0) {
                    const char *q1 = strchr(v, '"');   /* 1,1,1,"10.1.2.3" */
                    const char *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
                    if (q1 != NULL && q2 != NULL && (size_t)(q2 - q1 - 1) < sizeof(l->res.ip)) {
                        memcpy(l->res.ip, q1 + 1, (size_t)(q2 - q1 - 1));
                        l->res.ip[q2 - q1 - 1] = '\0';
                    }
                }
                l->res.ping_sent = 0;
                send_only(l, "AT+QPING=1,\"" LTE_PING_HOST "\",4,4");
                go(l, LTE_S_PING_WAIT, now);
            } else if (is_err(l->line)) {
                data_end(l, LTE_D_ACT_FAIL, false, now);
            }
        }
        if (l->state == LTE_S_ACT_WAIT && since(l, now) >= LTE_ACT_S) {
            data_end(l, LTE_D_ACT_FAIL, false, now);
        }
        break;

    case LTE_S_PING_WAIT:
        /* OK 뒤에 URC: 한 번마다 +QPING: 0,"8.8.8.8",32,45,255 · 마지막에 +QPING: 0,4,4,0,40,55,45 (보냄 · 받음 · 잃음 · 최소 · 최대 · 평균) */
        while (l->state == LTE_S_PING_WAIT && read_line(l)) {
            if (is_err(l->line)) {
                data_end(l, LTE_D_PING_ERR, true, now);
            } else if (strncmp(l->line, "+QPING:", 7) == 0) {
                if (strchr(l->line, '"') != NULL) {
                    l->res.ping_sent++;             /* 한 번 결과 (값은 마지막 요약에서) */
                    continue;
                }
                unsigned fin = 0, sent = 0, rcvd = 0, lost = 0, mn = 0, mx = 0, avg = 0;
                const int n = sscanf(l->line + 7, " %u,%u,%u,%u,%u,%u,%u", &fin, &sent, &rcvd, &lost, &mn, &mx, &avg);
                if (n >= 3) {
                    l->res.ping_sent = (uint8_t)(sent > 255u ? 255u : sent);
                    l->res.ping_rcvd = (uint8_t)(rcvd > 255u ? 255u : rcvd);
                    l->res.ping_ms = (uint16_t)(n >= 7 ? (avg > 65535u ? 65535u : avg) : 0u);
                    data_end(l, (fin == 0u && rcvd > 0u) ? LTE_D_OK : LTE_D_NO_REPLY, true, now);
                } else {
                    data_end(l, LTE_D_NO_REPLY, true, now);   /* 요약 없이 오류 번호만 (예: +QPING: 565) */
                }
            }
        }
        if (l->state == LTE_S_PING_WAIT && since(l, now) >= LTE_PING_S) {
            data_end(l, LTE_D_NO_REPLY, true, now);
        }
        break;

    case LTE_S_DEACT_WAIT:
        while (l->state == LTE_S_DEACT_WAIT && read_line(l)) {
            if (strcmp(l->line, "OK") == 0 || is_err(l->line)) {
                go(l, LTE_S_QPOWD, now);
            }
        }
        if (l->state == LTE_S_DEACT_WAIT && since(l, now) >= LTE_DEACT_S) {
            go(l, LTE_S_QPOWD, now);            /* 못 닫아도 AT+QPOWD 가 닫음 */
        }
        break;

    case LTE_S_QPOWD:
        (void)lte_cmd(l, "AT+QPOWD=1", NULL, NULL, 0, LTE_CMD_MS);
        l->io.io_on(l->io.ctx, false);
        l->off_way = LTE_OFF_QPOWD;
        go(l, LTE_S_WAIT_OFF, now);
        break;

    case LTE_S_WAIT_OFF:
        if (!l->io.status(l->io.ctx)) {
            finish(l, now);
        } else if (since(l, now) >= LTE_OFF_S) {
            if (l->off_way == LTE_OFF_QPOWD) {
                key_off(l, now);
            } else if (!l->reset_done) {
                l->io.rst(l->io.ctx, true);     /* 100 ms 이상 — 다음 단계(1 s 뒤)에 놓음 */
                go(l, LTE_S_RESET, now);
            } else {
                finish(l, now);                 /* 못 끔 — 결과에 남김 */
            }
        }
        break;

    case LTE_S_KEY_OFF:
        if (!l->io.status(l->io.ctx)) {
            /* 누르는 동안 이미 꺼짐(앞선 AT+QPOWD 가 늦게 먹음 등) → 바로 놓음.
             * 꺼진 모듈에 2 s 넘게 눌려 있으면 다시 켜지기 때문 */
            l->io.pwrkey(l->io.ctx, false);
            if (l->off_way == LTE_OFF_FAILED) {
                l->off_way = LTE_OFF_KEY;
            }
            finish(l, now);
        } else if (since(l, now) >= LTE_KEY_OFF_S) {
            l->io.pwrkey(l->io.ctx, false);
            if (l->off_way != LTE_OFF_RESET) {
                l->off_way = LTE_OFF_KEY;
            }
            go(l, LTE_S_WAIT_OFF, now);
        }
        break;

    case LTE_S_RESET:
        if (since(l, now) >= 1u) {
            l->io.rst(l->io.ctx, false);
            l->reset_done = true;
            l->off_way = LTE_OFF_RESET;
            /* 리셋하면 모듈이 다시 켜짐 → 켜질 시간을 두고 PWRKEY 로 한 번 더 끔 */
            if (since(l, now) >= 1u + LTE_STATUS_ON_S || l->io.status(l->io.ctx)) {
                key_off(l, now);
            }
        }
        break;
    }
    return lte_busy(l);
}

size_t lte_result_encode(const lte_result_t *r, uint8_t out[LTE_RESULT_LEN])
{
    out[0] = 2u;
    out[1] = (uint8_t)r->code;
    out[2] = (uint8_t)r->off;
    out[3] = r->reg;
    out[4] = r->csq;
    out[5] = (uint8_t)(r->secs >> 8);
    out[6] = (uint8_t)r->secs;
    out[7] = (uint8_t)r->data;
    out[8] = r->ping_sent;
    out[9] = r->ping_rcvd;
    out[10] = (uint8_t)((r->ping_ms + 5u) / 10u > 255u ? 255u : (r->ping_ms + 5u) / 10u);   /* 10 ms 단위 */
    return LTE_RESULT_LEN;
}

const char *lte_data_name(lte_data_t d)
{
    switch (d) {
    case LTE_D_NONE:     return "안 함";
    case LTE_D_OK:       return "ping 받음";
    case LTE_D_APN_FAIL: return "APN 거절";
    case LTE_D_ACT_FAIL: return "데이터 연결 못 엶";
    case LTE_D_NO_REPLY: return "ping 대답 없음";
    case LTE_D_PING_ERR: return "ping 명령 안 됨";
    case LTE_D_ABORTED:  return "중간에 멈춤";
    default:             return "모름";
    }
}

const char *lte_code_name(lte_code_t c)
{
    switch (c) {
    case LTE_R_OK:       return "망 등록됨";
    case LTE_R_NO_POWER: return "안 켜짐";
    case LTE_R_NO_IO:    return "1.8 V 안 올라옴";
    case LTE_R_NO_AT:    return "AT 대답 없음";
    case LTE_R_NO_SIM:   return "유심 없음";
    case LTE_R_NO_NET:   return "망 등록 안 됨";
    case LTE_R_ABORTED:  return "중간에 멈춤";
    case LTE_R_LEFT_ON:  return "켜져 있어서 끔";
    case LTE_R_LOW_BATT: return "셀 낮아 안 함";
    case LTE_R_DROPPED:  return "도중에 꺼짐";
    default:             return "모름";
    }
}
