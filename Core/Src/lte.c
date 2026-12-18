/* LTE 모듈 EG915U — 설명은 lte.h */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lte.h"

void lte_init(lte_t *l, const lte_io_t *io)
{
    memset(l, 0, sizeof(*l));
    l->io = *io;
    l->tx_cap = LTE_LINK_BUF;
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

/* 서버 대답 하나: 상태 셈 · 그 POST 본문을 칸에서 뺌 */
static void link_status(lte_t *l, unsigned st)
{
    l->link_last_http = (uint16_t)st;
    if (st == 200u) {
        l->link_ok++;
        l->http_bad_run = 0;
        l->open_fails = 0;                      /* 실패 셈은 TLS 가 열릴 때가 아니라 서버가 200 으로 답할 때 지움 (12/3 검수 5번) */
    } else {
        l->link_http_err++;
        if (l->http_bad_run < 255u) {
            l->http_bad_run++;
        }
    }
    if (l->awaiting > 0u) {
        /* 이 대답의 POST 는 끝남 (200 이든 아니든 — 거절된 것은 다시 보내도 같음) → 그 본문을 칸에서 뺌 */
        size_t n = l->post_len[0];
        if (n > l->tx_sent) {
            n = l->tx_sent;
        }
        memmove(l->tx, l->tx + n, l->tx_len - n);
        l->tx_len -= n;
        l->tx_sent -= n;
        l->post_len[0] = l->post_len[1];
        l->post_len[1] = 0;
        l->awaiting--;
    }
    l->t_sent = l->t_now;
}

/* 보고 연결 중: 줄이 완성될 때마다 봄 — 누가 읽든(명령 대답을 기다리는 중이든 · 버리는 중이든) 알림과 서버 대답을 놓치지 않게 */
static void link_note(lte_t *l)
{
    const char *s = l->line;
    if (l->udp) {
        /* UDP 길: 알림만 봄 — 서버 대답은 암호문이라 AT 줄로 안 읽고 udp_recv 가 바이트째 읽어 풂 */
        if (strncmp(s, "+QIURC: \"recv\"", 14) == 0) {
            l->rx_pending = true;
        } else if (strncmp(s, "+QIURC: \"closed\"", 16) == 0) {
            l->closed = true;
        } else if (strncmp(s, "+QIURC: \"pdpdeact\"", 18) == 0) {
            l->pdp_lost = true;
        }
        return;
    }
    if (strncmp(s, "+QSSLURC: \"recv\"", 16) == 0) {
        l->rx_pending = true;
    } else if (strncmp(s, "+QSSLURC: \"closed\"", 18) == 0) {
        l->closed = true;
    } else if (strncmp(s, "+QIURC: \"pdpdeact\"", 18) == 0) {
        l->pdp_lost = true;
    } else {
        char *h = strstr(l->line, "HTTP/1.");
        if ((s[0] == 'F' || s[0] == 'C' || s[0] == 'A' || s[0] == 'T') && s[1] == ',' && l->on_line != NULL) {
            /* 서버가 본문에 실어 준 줄 (원격 갱신 줄 · 명령 · 받은 순번 알림 12/1). 본문 끝 줄에 줄바꿈이 없으면 다음 대답의 상태 줄이 그 줄 끝에
             * 붙어 옴 → 상태 줄은 떼고 넘김 (떼지 않으면 줄이 길이 틀림으로 버려지고, 아래에서 상태도 못 세어 30 s 뒤 다시 엶 — 12/1 검수) */
            const char keep = h != NULL ? *h : '\0';
            if (h != NULL) {
                *h = '\0';
            }
            l->line_signed = false;             /* HTTPS 본문: 인증서를 확인하지 않는 길 */
            l->on_line(l->on_line_ctx, s);
            if (h != NULL) {
                *h = keep;
            }
        }
        /* 서버 대답 상태 줄 "HTTP/1.1 200 OK". 대답 두 개가 한 번에 오면 둘째 상태 줄이 첫째 본문 끝에 줄바꿈 없이 붙어
         * 한 줄 안에 들어옴 (11/30 검수 중 발견) → 줄 머리만 보지 말고 줄 안을 다 찾음 */
        for (const char *p = h; p != NULL; p = strstr(p + 7, "HTTP/1.")) {
            if (strlen(p) < 12u || p[8] != ' ') {
                continue;
            }
            link_status(l, (unsigned)atoi(p + 9));
        }
    }
}

/* 대답을 기다리던 POST 를 모두 '안 보냄'으로 되돌림 — 연결을 다시 연 뒤 칸에 남은 줄을 처음부터 다시 보냄 */
static void inflight_reset(lte_t *l)
{
    l->awaiting = 0;
    l->tx_sent = 0;
    l->post_len[0] = l->post_len[1] = 0;
    l->udp_tag_ok = false;                      /* UDP: 앞 패킷의 늦은 대답은 안 받음 (다시 보내면 서버가 걸러 내고 새로 대답함) */
    l->udp_replied = false;
    l->udp_parts = l->udp_parts_n = 0u;
    l->udp_rx_len = 0;
}

static bool is_err(const char *s) { return strcmp(s, "ERROR") == 0 || strncmp(s, "+CME ERROR", 10) == 0; }

/* 명령 하나의 끝 줄 (보내기 명령은 SEND OK · SEND FAIL) */
static bool is_fin(const char *s) { return strcmp(s, "OK") == 0 || is_err(s) || strcmp(s, "SEND OK") == 0 || strcmp(s, "SEND FAIL") == 0; }

/* 보내기 명령이 기다리는 본문 n 바이트를 CR 로 채움 (12/7 8차): 모듈이 '>' 뒤면 본문으로 먹고 보내기를 끝냄(SEND OK · FAIL) → 명령 모드로 돌아옴.
 * 본문을 기다리는 중이 아니면 명령 모드의 빈 CR 이라 버림 [가정 — 실물 확인: AT 없는 CR 에 대답 없음]. 더 채우는 쪽은 괜찮고 덜 채우면 뒤 명령이 먹힘 */
static void fill_body(lte_t *l, size_t n)
{
    char cr[32];
    memset(cr, '\r', sizeof(cr));
    while (n > 0u) {
        const size_t k = n < sizeof(cr) ? n : sizeof(cr);
        (void)l->io.write(l->io.ctx, cr, k);
        n -= k;
    }
    l->pr_fills++;
}

/* 보내기 본문 최대 (HTTPS 머리 + 줄 칸 · UDP 패킷) — MCU 만 다시 켜졌을 때 모르는 몫을 채움 (9차) */
#define LTE_FILL_MAX ((LTE_LINK_HOST_MAX + LTE_LINK_PATH_MAX + 80u + LTE_LINK_BUF) > GMUDP_MAX ? (LTE_LINK_HOST_MAX + LTE_LINK_PATH_MAX + 80u + LTE_LINK_BUF) : GMUDP_MAX)

/* 명령을 쓰기 전: 채움 몫이 남았으면 먼저 채움 (12/7 9차 COMBO). 보내기 명령이 늦는 중에 쓴 첫 채움은 명령 모드에서 버려질 수 있고 '>' 까지 잃으면
 * 둘째 채움(늦은 '>')도 없음 → 모듈이 '>' 없이 본문을 기다리며 뒤 명령을 본문으로 먹었음. 이젠 어느 상태든 이 명령은 안 먹힘 — 본문을 기다리면
 * 이 CR 로 끝나고(SEND OK · FAIL) 아니면 명령 모드의 빈 CR [가정]. 몫은 그 명령이 끝났음을 알 때까지 둠 (feed · sync_eat) */
static void pay(lte_t *l)
{
    if (l->pr_n > 0u) {
        fill_body(l, l->pr_n);
    }
}

/* 길이를 알린 데이터의 바이트 하나 (12/7 10차, 검수 EARLY_CLEAR): 누가 읽든(늦게 와도) 줄 대답 · 끝 줄 셈 · '>' 로 안 봄.
 * HTTPS 는 서버 대답이라 줄로 모아 link_note 만 봄 (본문 줄 "OK" · "ERROR" · "SEND OK" 를 끝 줄로 세어 채움 몫을 일찍 지우던 것).
 * UDP 는 암호문 — 늦게 온 것도 모은 칸에 붙여 둠 (udp_recv 가 훑어 서명 맞는 것만 씀) */
static void feed_dat(lte_t *l, int c)
{
    l->dat_n--;
    l->dat_mov = true;
    if (l->udp) {
        if (l->udp_rx_len < sizeof(l->udp_rx)) {
            l->udp_rx[l->udp_rx_len++] = (uint8_t)c;
        }
        if (l->dat_n == 0u) {
            l->rx_pending = true;               /* 다음 걸음에 훑음 */
        }
        return;
    }
    if (c != '\r' && c != '\n' && l->line_len < LTE_LINE_MAX - 1u) {
        l->line[l->line_len++] = (char)c;
    }
    if ((c == '\n' || l->dat_n == 0u) && l->line_len > 0u) {
        l->line[l->line_len] = '\0';            /* 데이터 끝 줄은 줄바꿈이 없어도 여기서 끝 (뒤 모듈 줄과 안 붙게) */
        l->line_len = 0;
        if (l->link_on) {
            link_note(l);
        }
    }
}

/* 받은 글자 하나를 줄에 보탬. 줄이 완성되면 true */
static bool feed(lte_t *l, int c)
{
    if (l->dat_n > 0u) {
        feed_dat(l, c);
        return false;
    }
    if (c == '>' && l->line_len == 0u && l->pr_n > 0u) {
        const size_t n = l->pr_n;               /* 시간을 넘긴 보내기 명령의 늦은 '>' — 모듈은 본문을 기다림: 바로 채움 (누가 읽든, 12/7 8차) */
        l->pr_n = 0u;                           /* 이 채움으로 그 명령은 끝남 ('>' 는 보내기 하나에 하나 — 9차) */
        fill_body(l, n);
        return false;
    }
    if (c == '\r') {
        return false;
    }
    if (c == '\n') {
        if (l->line_len == 0u) {
            return false;
        }
        l->line[l->line_len] = '\0';
        l->line_len = 0;
        if (l->link_on) {
            link_note(l);
            if (strncmp(l->line, l->udp ? "+QIRD:" : "+QSSLRECV:", l->udp ? 6u : 10u) == 0) {
                const int n = atoi(l->line + (l->udp ? 6 : 10));   /* 뒤 n 바이트는 데이터 (10차) — udp_recv 는 이어 바로 가져감 */
                l->dat_n = (uint16_t)(n <= 0 ? 0 : n > 65535 ? 65535 : n);
                l->dat_mov = true;
                if (!l->udp && n >= (int)LTE_RECV_CHUNK) {
                    l->rx_pending = true;       /* 꽉 찬 읽기 — 더 남았을 수 있음 (누가 읽든 · 끝 OK 를 잃어도, 12/7 11차) */
                }
            }
        }
        if (l->pr_n > 0u && !l->bar_ok && is_fin(l->line)) {
            /* 표시 줄을 본 구분 명령의 OK 는 안 셈 — 그 표시 줄이 보내기 전에 와 꼬리에서 이미 빠졌을 수 있음 (세면 몫을 일찍 지움) */
            if (l->pr_ahead > 0u) {
                l->pr_ahead--;                  /* 그 보내기 앞 명령의 끝 줄 (직렬 — 먼저 옴) */
            } else {
                l->pr_n = 0u;                   /* 그 보내기의 끝 줄(SEND OK · FAIL · ERROR) — 줄을 잃었으면 뒤 명령 것이라 늦게만 지움 (9차) */
            }
        }
        if (!l->sync_on && !l->bar_ok && l->out_n > 0u && is_fin(l->line)) {
            l->out_n--;                         /* 셈 밖 끝 줄 하나 = 쓴 명령 하나 끝남 (누가 읽든 — 12/7 6차 2) */
            if (l->bar_pre > 0u) {
                l->bar_pre--;
            }
        }
        return true;
    }
    if (l->line_len < LTE_LINE_MAX - 1u) {
        l->line[l->line_len++] = (char)c;
    }
    return false;
}

/* ---------- 대답 셈 · 구분 명령 (12/7 6차) ----------
 * 모듈은 명령을 받은 차례로 하나씩 하고 대답(끝 줄 OK · ERROR)도 그 차례로 줌 — 앞 명령을 하는 동안 쓴 명령은 앞 것이 끝난 뒤에야 대답함 (직렬)
 * [가정 — 실물에서 확인]. 줄은 잃을 수 있고(UART 잡음) 알림(URC)은 아무 데나 끼지만, 없는 줄이 생기거나 차례가 뒤바뀌지는 않음.
 * → 엉뚱한 OK · ERROR 는 드라이버가 기다리다 그만둔 명령(시간 넘김 · 대답을 안 읽는 send_only)의 늦은 대답뿐.
 * 1) 셈(owed_n): 셈이 켜진 동안(다시 여는 중 · 데이터 연결 열기) 끝 줄을 아직 못 받은 명령 수. 그동안 온 끝 줄은 가장 오래된 것의 대답 —
 *    여기서 먹어 버려 지금 기다리는 명령 대답으로 안 감. AT+QIDEACT=1 · AT+QIACT=1 은 자리를 적어 두어 그 대답(OK · ERROR)을 앎.
 *    셈이 꺼진 동안에도 쓴 명령 수 − 받은 끝 줄 수(out_n)를 늘 셈 — 시간을 넘긴 명령 · 대답을 안 읽은 send_only(열기 · 읽기 · 보내기)까지
 *    셈에 들어감 (6차 2, 검수 S3 · S4). 줄을 잃으면 많게만 어긋나고(그 대답은 '잃음'이 됨) 구분 명령이 바로잡음.
 * 2) 구분 명령(LTE_BAR_CMD): 대답이 다른 명령에 없는 줄(LTE_BAR_MARK) 다음 OK. 표시 줄을 보면 그 앞에 보낸 명령은 다 끝남 —
 *    그때까지 대답을 못 본 것은 잃은 것(LOST)으로 보고 셈을 0 으로 (잃은 줄로 어긋난 셈을 바로잡음). 나가 있는 동안 다른 명령은 안 씀.
 *    표시 줄을 잃을 수 있어 LTE_BAR_S 마다 하나 더(LTE_BAR_MAX 까지) — 같은 묶음이면 어느 표시 줄이든 뜻이 같음(그 사이 다른 명령이 없음),
 *    하나를 보면 나머지는 바로 오므로 그 뒤 LTE_CMD_MS 안에 안 오면 잃은 것.
 * 3) 묶음이 끝날 때 맞춰 봄 (12/7 6차 2, 검수 F1 · F2): 표시 줄을 잃은 구분 명령의 OK 는 셈으로는 앞 명령 대답과 같아 보임.
 *    지난 묶음 끝 뒤 쓴 명령 수 + 구분 명령 수보다 받은 끝 줄이 적고(끝 줄을 잃음) 표시 줄도 모자라면(표시 줄을 잃음) 셈이 한 칸 밀렸을 수
 *    있음 → 그동안 셈으로 붙인 대답을 '잃음'으로 내림 (판단은 AT+QIACT? 가 함). 둘 중 하나만 모자라면 셈은 맞음.
 *    표시 줄을 못 본 구분 명령은 잃었거나 아직 하는 중(구분 명령이 늦음) — 하는 중일 수 있는 것은 꼬리(bar_tail)로 넘겨 그 줄이 뒤 묶음을
 *    끝내지 않게 함(그 줄은 먹기만 · 꼬리가 남은 동안 온 OK 는 그 OK 일 수 있어 '잃음'). 첫 표시 줄 뒤 셈 밖 OK 는 그 뒤 구분 명령 것, 앞 OK 는
 *    그 앞 구분 명령 것 — 그만큼은 끝난 것.
 * 4) 꼬리 (12/7 6차 3, 검수 3차 1 · 2): 꼬리 수는 앞 묶음에서 아직 안 끝난 구분 명령 수보다 적지 않게만 셈 — 꼬리가 남은 동안 온 표시 줄은
 *    늘 꼬리 것으로 먹고(실은 지금 묶음 것이어도) 지금 묶음은 꼬리가 0 이 된 뒤 온 표시 줄로만 끝남 → 앞 묶음 줄이 지금 묶음을 끝내는 일 없음.
 *    꼬리가 남은 동안(셈이 켜짐) 온 셈 밖 OK 는 먹고 꼬리를 하나 줄임 — 어느 구분 명령 것이든(꼬리 것이면 그것이 끝남 · 지금 묶음 것이면
 *    꼬리는 다 끝남) 꼬리는 적어지지 않음. 그래서 꼬리 구분 명령의 OK(표시 줄을 잃음)가 물음(AT+QIACT?) 대답으로 안 감 (검수 3차 1).
 *    구분 명령은 OK 로만 대답 → ERROR 는 '잃음'으로 내리지 않음 (그 명령 것이 맞음).
 *    7차 R2: 단 꼬리 동안 OK 를 셈 자리로 먹으면(그것이 꼬리 구분 명령 OK 면 셈이 한 칸 밀림) 그 묶음이 끝날 때까지(표시 줄) 셈 대답은 ERROR 도 '잃음'
 *    (bar_shift). 꼬리보다 먼저 쓴 명령 자리(bar_pre)의 대답은 꼬리보다 먼저 오므로(직렬) 이 셈에서 뺌 — 꼬리가 있어도 그 대답은 믿음.
 * 5) 소켓 열기 (7차 P1): 대답을 못 받은 명령(시간을 넘긴 설정 · 닫기)이 있으면 열기 명령 앞에 구분 명령 — 그 늦은 ERROR 를 열기 실패로 안 봄.
 *    꼬리가 남아도 구분 명령 (8차 TAIL_OUTN).
 * 6) 보내기 '>' (8차 PROMPT): '>' 뒤 모듈은 본문 n 바이트를 기다리며 무엇이든 본문으로 먹음 — 구분 명령도. '>' 가 LTE_CMD_MS 안에 안 오면
 *    n 바이트를 CR 로 채우고 늦은 '>' 를 보면 또 채움 (wait_prompt · feed) → 구분 명령이 먹히지 않음.
 *    9차 COMBO: 보내기 명령이 늦는 중에 쓴 채움은 버려질 수 있고 '>' 까지 잃으면 둘째 채움이 없음 → 몫(pr_n)을 그 명령이 끝났음을 알 때까지
 *    (끝 줄 셈 자리 · 늦은 '>' · 뒤 묶음 표시 줄) 두고 어느 명령이든 쓰기 전에 채움 (pay). 몫이 남으면 새 보내기는 안 함 (TLS_CFG 묶음이 지움).
 * 다시 여는 길의 판단(닫혔나 · 열렸나)은 모두 앞 명령이 다 끝난 뒤(구분 명령), 누구 대답인지 아는 줄로만 함.
 * 다시 여는 길은 소켓 닫기 · QIDEACT 를 잇달아 쓰고 구분 명령 (6차 3, 검수 3차 3 — MCU 만 다시 켜져도 모듈엔 QIDEACT 가 들어가 있게).
 * QIDEACT 대답은 셈 자리로 앎 — 앞 줄(닫기 끝 줄 등)을 잃으면 자리가 밀려 '잃음'이 됨 (틀린 대답은 안 됨). */

/* 셈에 든 명령 하나 · 쓴 명령 하나 (셈이 켜져 있을 때 — 묶음 끝 맞춰 보기용) */
static void owe(lte_t *l)
{
    if (l->owed_n < 255u) {
        l->owed_n++;
    }
}

static void wrote(lte_t *l)
{
    if (!l->sync_on) {
        if (l->out_n < 255u) {
            l->out_n++;                         /* 셈 밖: 끝 줄을 받을 때 뺌 (feed) */
        }
    } else if (l->syn_cmds < 255u) {
        l->syn_cmds++;
    }
}

/* 셈에 든 명령 하나의 끝 줄이 옴 (가장 오래된 것) */
static void owed_pop(lte_t *l, uint8_t res)
{
    if (l->bar_pre > 0u) {
        l->bar_pre--;                           /* 꼬리 구분 명령보다 먼저 쓴 명령 자리 — 그 대답은 꼬리 OK 보다 먼저 옴 (직렬) */
    } else if (l->bar_tail > 0u && res == LTE_ANS_OK) {
        l->bar_shift = true;                    /* 앞 묶음 구분 명령이 아직일 수 있음 — 이 OK 가 그 OK(표시 줄을 잃음)일 수 있어 못 믿음 (6차 3) */
    }
    if (l->bar_shift) {
        res = LTE_ANS_LOST;                     /* 그 OK 를 셈 자리로 먹었으면 뒤 대답은 한 칸씩 밀림 — 이 묶음이 끝날 때까지 ERROR 도 못 믿음 (12/7 7차 R2) */
    }
    l->owed_n--;
    if (l->deact_at > 0u && --l->deact_at == 0u) {
        l->deact_res = res;
        l->res_new |= 1u;
        l->pdp_lost = false;                    /* 그 앞에 온 끊김 알림은 이 QIDEACT 가 닫은 연결 것 (12/7 6차 2) */
    }
    if (l->act_at > 0u && --l->act_at == 0u) {
        l->act_res = res;
        l->res_new |= 2u;
    }
}

/* 줄 하나가 앞서 보낸 명령 · 구분 명령 것이면 먹음 (true) — 셈이 꺼져 있으면 남은 구분 명령 줄만 */
static bool sync_eat(lte_t *l)
{
    if ((l->sync_on || l->bar_tail > 0u) && strcmp(l->line, LTE_BAR_MARK) == 0) {   /* 셈 밖에선 남은 구분 명령 것만 (서버 본문 줄과 안 섞이게) */
        l->bar_ok = true;
        l->bar_ok_t = l->bar_tail > 0u;
        if (l->bar_tail > 0u) {
            l->bar_tail--;                      /* 앞 묶음 것으로 먹음 (먼저 옴 — 직렬). 실은 지금 묶음 것이어도 지금 묶음엔 안 셈 (위 4) */
            l->bar_pre = 0u;                    /* 그 앞에 쓴 명령은 다 끝남 */
            if (l->bar_n > 0u && l->bar_tk < 255u) {
                l->bar_tk++;                    /* 그만큼 구분 명령을 더 보낼 수 있게 (bar_more) */
            }
            return true;
        }
        if (l->bar_n == 0u) {
            return true;                        /* 끝낸 묶음의 늦은 줄 (직렬이면 안 생김) — 셈은 안 건드림 */
        }
        if (l->deact_at > 0u) {
            l->deact_res = LTE_ANS_LOST;
        }
        if (l->act_at > 0u) {
            l->act_res = LTE_ANS_LOST;
        }
        l->owed_n = l->deact_at = l->act_at = 0u;
        l->bar_shift = false;                   /* 앞 명령이 다 끝남 — 셈이 다시 맞음 */
        l->pr_n = 0u;                           /* 채움 몫의 보내기도 끝남 (묶음은 늘 그 보내기 · 다시 켜짐 뒤에 시작 — LINK 에선 묶음 없음, 9차) */
        if (l->bar_mk < 255u) {
            l->bar_mk++;
        }
        return true;
    }
    const bool ok = strcmp(l->line, "OK") == 0;
    if (!ok && !is_err(l->line)) {
        return false;
    }
    if (l->sync_on && !(l->bar_ok && l->bar_ok_t) && l->syn_fins < 255u) {
        l->syn_fins++;
    }
    if (l->bar_ok) {
        l->bar_ok = false;                      /* 구분 명령의 OK */
        return true;
    }
    if (l->owed_n > 0u) {
        owed_pop(l, ok ? LTE_ANS_OK : LTE_ANS_ERR);
        return true;
    }
    if (l->sync_on && l->bar_tail > 0u) {
        l->bar_tail--;                          /* 셈 밖 끝 줄 = 표시 줄을 잃은 구분 명령의 OK → 꼬리 하나 줄임 (위 4, 검수 3차 1) */
        return true;
    }
    if (l->sync_on && l->bar_n > 0u) {
        if (l->bar_mk > 0u) {
            if (l->bar_fa < 255u) {
                l->bar_fa++;                    /* 첫 표시 줄 뒤 셈 밖 OK = 그 뒤 구분 명령(표시 줄을 잃음) 것 */
            }
        } else if (l->bar_fb < 255u) {
            l->bar_fb++;
        }
    }
    return false;                               /* 셈 밖 — 구분 명령이 나가 있는 동안엔 줄을 비우기만 하니(sync_poll) 버려짐 */
}

/* 데이터 몫을 버림: 남은 바이트는 안 옴 (잃음) — HTTPS 는 덜 모인 줄도 버림, UDP 는 모은 것을 다음 걸음에 훑음 (서명 맞는 것만 씀) */
static void dat_drop(lte_t *l)
{
    l->dat_n = 0u;
    l->dat_drops++;
    if (l->udp) {
        l->rx_pending = true;
    } else {
        l->line_len = 0;
    }
}

/* 받은 글자 하나 (없으면 −1). 데이터를 기다리는 중(dat_n)인데 LTE_DAT_GAP_MS 동안 한 바이트도 안 오면 남은 바이트는 잃은 것 → 버림 (12/7 11차, 검수 DATN).
 * 데이터 속 바이트를 UART 에서 잃으면 dat_n 이 남아 뒤 모듈 줄(끝 OK · '>' · SEND OK · 구분 명령)을 데이터로 먹었고, 다시 열어도 안 지워져(begin 만)
 * 열기를 3–5 번 되풀이 · 줄이 2 분 넘게 늦었음. 이제 먹는 것은 끊기기 전까지 데이터에 바로 붙어 온 바이트뿐 (= 줄 잃음 — 셈 · 구분 명령이 바로잡음).
 * 데이터가 다 오면(어긋남 없음) 끊김 전에 dat_n 이 0 이 되니 본문 줄 "OK" · '>' 를 끝 줄로 안 보는 것(10차)은 그대로 */
static int rx_c(lte_t *l)
{
    const int c = l->io.getc(l->io.ctx);
    if (c >= 0 || l->dat_n == 0u) {
        return c;
    }
    const uint32_t t = l->io.ms(l->io.ctx);
    if (l->dat_mov) {
        l->dat_mov = false;                     /* 바이트가 왔음 — 이 빈 읽기부터 잼 */
        l->t_dat = t;
    } else if ((uint32_t)(t - l->t_dat) >= LTE_DAT_GAP_MS) {
        dat_drop(l);
    }
    return -1;
}

static bool read_line(lte_t *l)
{
    int c;
    while ((c = rx_c(l)) >= 0) {
        if (feed(l, c) && !sync_eat(l)) {
            return true;
        }
    }
    return false;
}

/* 명령을 쓰기 전: 데이터가 아직 오는 중이면 끝날(끊기면 버림 — rx_c) 때까지 읽음 (12/7 11차). 실물은 CPU 가 UART 보다 빨라 비우기가 데이터 가운데서
 * 끝날 수 있음 — 그때 쓴 명령의 대답은 데이터 뒤에 바로 붙어 와서 바이트를 잃었으면 데이터로 먹혔음. 읽은 줄은 비우기처럼 버림. 최악 LTE_CMD_MS */
static void dat_settle(lte_t *l)
{
    if (l->dat_n == 0u) {
        return;
    }
    const uint32_t t0 = l->io.ms(l->io.ctx);
    while (l->dat_n > 0u && (uint32_t)(l->io.ms(l->io.ctx) - t0) < LTE_CMD_MS) {
        (void)read_line(l);
    }
}

/* 시간을 넘긴 명령 하나 — 셈이 켜져 있으면 셈에 (꺼져 있으면 쓸 때 이미 out_n 에 들어감) */
static void owe_late(lte_t *l)
{
    if (l->sync_on && l->owed_n < 255u) {
        l->owed_n++;
    }
}

/* 셈 켜기: 셈 밖에서 쓰고 끝 줄을 아직 못 받은 명령(out_n)을 셈에 넣고 시작 */
static void sync_start(lte_t *l)
{
    l->sync_on = true;
    l->owed_n = l->out_n;
    l->out_n = 0u;
    l->syn_cmds = l->owed_n;
    if (l->bar_pre > l->owed_n) {
        l->bar_pre = l->owed_n;
    }
    l->syn_fins = l->res_new = 0u;
    l->deact_at = l->act_at = 0u;
    /* 대답(deact_res · act_res)은 그 명령을 보낼 때 WAIT 로 — 여기선 안 지움 (TLS_CFG 셈이 지우지 않게, 7차 P1) */
}

/* 셈 끄기: 아직 대답을 못 받은 것은 out_n 으로. 나가 있는 구분 명령 줄은 와도 sync_eat 가 먹음 (표시 줄 · 그 OK — out_n 에는 안 넣음) */
static void sync_stop(lte_t *l)
{
    if (l->sync_on) {
        l->out_n = l->owed_n;
    }
    l->sync_on = false;                         /* bar_shift 는 그대로 — 셈이 밀렸으면 다음 묶음 끝(표시 줄)까지 못 믿음 */
    l->owed_n = l->deact_at = l->act_at = 0u;
    if (l->bar_n > l->bar_mk) {
        if (l->bar_tail == 0u) {
            l->bar_pre = l->out_n;              /* 셈에 남은 명령은 다 이 구분 명령들보다 먼저 씀 (나가 있는 동안 다른 명령은 안 씀, 7차 R2) */
        }
        l->bar_tail = (uint8_t)(l->bar_tail + l->bar_n - l->bar_mk);   /* 아직 안 온 구분 명령 줄은 셈 밖에서도 먹음 */
    }
    l->bar_n = l->bar_mk = l->bar_fa = l->bar_fb = l->bar_tk = 0u;
}

/* 명령 하나: OK 면 0, ERROR 면 −2, 시간 넘으면 −1. want 로 시작하는 줄이 오면 그 뒤를 val 에 담음.
 * pick 이 있으면 그 뒤가 pick 으로 시작하는 줄만 담음 (여러 줄 대답에서 한 줄을 고름 — 없으면 마지막 줄) */
static int cmd_pick(lte_t *l, const char *cmd, const char *want, const char *pick, char *val, size_t val_len, uint32_t timeout_ms)
{
    if (val != NULL && val_len > 0u) {
        val[0] = '\0';
    }
    while (read_line(l)) {
        /* 앞서 쌓인 줄(시작 알림 RDY 등)은 버림 */
    }
    dat_settle(l);
    if (l->dat_n == 0u) {
        l->line_len = 0;                        /* 데이터 줄 가운데면 안 지움 (10차) */
    }
    pay(l);
    wrote(l);
    if (l->io.write(l->io.ctx, cmd, strlen(cmd)) != 0 || l->io.write(l->io.ctx, "\r\n", 2) != 0) {
        return -2;
    }
    const uint32_t t0 = l->io.ms(l->io.ctx);
    for (;;) {
        if (!read_line(l)) {
            if ((uint32_t)(l->io.ms(l->io.ctx) - t0) >= timeout_ms) {
                owe_late(l);                    /* 대답이 늦게 올 수 있음 (12/7 6차) */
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
            if (pick != NULL && strncmp(v, pick, strlen(pick)) != 0) {
                continue;
            }
            strncpy(val, v, val_len - 1u);
            val[val_len - 1u] = '\0';
        }
    }
}

int lte_cmd(lte_t *l, const char *cmd, const char *want, char *val, size_t val_len, uint32_t timeout_ms)
{
    return cmd_pick(l, cmd, want, NULL, val, val_len, timeout_ms);
}

/* AT+QIACT? 로 연결 1 을 봄: 1 = 열림(v 에 "1,1,1,\"IP\""), 0 = OK 인데 연결 1 열림 줄 없음, −1 = 대답 없음, −2 = ERROR.
 * 연결이 여럿이면 줄도 여럿 — 연결 1 줄만 고름. 다시 여는 길에선 앞 명령이 다 대답한 뒤에만 물음 (12/7 6차 — 그래서 OK 가 이 물음 것) */
static int ctx1(lte_t *l, char *v, size_t n)
{
    const int r = cmd_pick(l, "AT+QIACT?", "+QIACT:", "1,", v, n, LTE_CMD_MS);
    if (r != 0) {
        return r == -2 ? -2 : -1;
    }
    return strncmp(v, "1,1,", 4) == 0 ? 1 : 0;
}

/* 망 검색을 LTE 만으로 (12/3): 2G(GSM) 송신은 순간 전류가 커서(GSM850 최대 출력 1.88 A, 봉우리 최대 2.5 A — EG915U Hardware
 * Design V1.4) 셀 · 전선 저항이 크면 모듈 전원 강하 기준(400 mV)을 어길 수 있음. LTE 만이면 송신 최대 약 0.82 A.
 * EC200U&EG915U AT 명령 매뉴얼 V1.0 4.4.1: AT+QCFG="nwscanmode",<0 자동 · 1 GSM 만 · 3 LTE 만>,<effect 1 = 바로>,
 * 설정은 모듈이 스스로 저장 — 이미 3 이면 다시 쓰지 않음. */

/* "+QCFG: " 뒤 글 → scan_mode (못 읽으면 −1). 예: "\"nwscanmode\",3" */
int lte_scan_mode_of(const char *v)
{
    static const char key[] = "\"nwscanmode\",";
    const char *p = strstr(v, key);
    if (p == NULL) {
        return -1;
    }
    p += sizeof(key) - 1u;
    if (*p < '0' || *p > '9') {
        return -1;
    }
    int m = 0;
    while (*p >= '0' && *p <= '9' && m < 100) {
        m = m * 10 + (*p++ - '0');
    }
    return m;
}

/* 한 번 해 봄: 3 이면 true. 아니면 3 으로 쓰고 다시 읽어 봄 (12/3 검수 b-3: 실패해도 LTE_S_MODE 가 LTE_MODE_S 동안 다시 부름) */
static bool lte_only(lte_t *l, char *v, size_t n)
{
    if (lte_cmd(l, "AT+QCFG=\"nwscanmode\"", "+QCFG:", v, n, LTE_CMD_MS) == 0 && lte_scan_mode_of(v) == 3) {
        return true;
    }
    if (lte_cmd(l, "AT+QCFG=\"nwscanmode\",3,1", NULL, NULL, 0, LTE_CMD_MS) != 0) {
        return false;
    }
    l->res.mode_set = true;
    return lte_cmd(l, "AT+QCFG=\"nwscanmode\"", "+QCFG:", v, n, LTE_CMD_MS) == 0 && lte_scan_mode_of(v) == 3;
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
    l->link_on = l->link_evt = false;
    l->deact_reopen = false;
    l->sync_on = l->bar_ok = l->bar_shift = false;
    l->bar_pre = 0u;
    l->pr_n = 0u;
    l->pr_ahead = 0u;
    l->dat_n = 0u;
    l->dat_mov = false;
    l->cfun_due = l->cfun_chk = l->sim_ok = false;
    l->out_n = l->owed_n = l->bar_n = l->bar_mk = l->bar_tail = l->deact_at = l->act_at = 0u;
    l->syn_cmds = l->syn_fins = l->res_new = l->bar_fa = l->bar_fb = l->bar_tk = 0u;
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
        /* MCU 만 다시 켜졌으면 모듈이 하던 보내기 명령의 '>' 뒤(본문 기다림)일 수 있음 — 몫을 모르니 최대 본문만큼 채움 몫을 둠 (12/7 9차, 검수 s7).
         * 그 명령이 아직 하는 중이면 첫 채움은 버려지고 다음 명령 앞에 또 채움 → "AT" · 켠 뒤 명령이 본문으로 먹히지 않음 ('AT 대답 없음'으로 끄던 것).
         * "AT" 의 OK 로는 못 지움 — 앞 명령의 늦은 OK 일 수 있음. 늦은 '>' · 첫 묶음 표시 줄(TLS_CFG · 데이터 연결 열기)이 지움.
         * 값: 명령마다 1200 B 더 (115200 bps 에서 약 0.1 s) — 이미 켜진 모듈로 시작할 때만 */
        l->pr_n = LTE_FILL_MAX;
        l->pr_ahead = 255u;
        l->cfun_chk = true;                     /* 앞 세션이 AT+CFUN=4 뒤 CFUN=1 전에 끊겼을 수 있음 — SIM 걸음이 봄 (11차) */
        go(l, LTE_S_IO, now);
        return true;
    }
    l->io.pwrkey(l->io.ctx, true);
    go(l, LTE_S_PRESS, now);
    return true;
}

bool lte_link_cfg(lte_t *l, const char *host, const char *path)
{
    if (host == NULL || path == NULL || host[0] == '\0' || path[0] != '/' || strlen(host) >= LTE_LINK_HOST_MAX ||
        strlen(path) >= LTE_LINK_PATH_MAX || strchr(host, '"') != NULL) {
        return false;
    }
    strcpy(l->host, host);
    strcpy(l->path, path);
    return true;
}

bool lte_link_cfg_udp(lte_t *l, const char *host, uint16_t port, const uint8_t eui[8], const uint8_t key[32], uint32_t ctr_seed)
{
    if (host == NULL || eui == NULL || key == NULL || host[0] == '\0' || port == 0u || strlen(host) >= LTE_LINK_HOST_MAX ||
        strchr(host, '"') != NULL || (l->link_on && lte_busy(l))) {
        return false;
    }
    strcpy(l->udp_host, host);
    l->udp_port = port;
    memcpy(l->udp_eui, eui, 8);
    gmudp_derive(key, &l->udp_keys);
    l->udp_ctr = l->udp_ctr_max = ctr_seed;     /* 부르는 쪽이 lte_udp_ctr_allow 하기 전엔 못 보냄 */
    l->udp_set = l->udp = true;
    return true;
}

void lte_udp_ctr_allow(lte_t *l, uint32_t max)
{
    if (max > l->udp_ctr_max) {
        l->udp_ctr_max = max;                   /* 한도는 늘기만 함 */
    }
}

uint32_t lte_udp_ctr_last(const lte_t *l)
{
    return l->udp_ctr;
}

bool lte_link_use_udp(lte_t *l, bool on)
{
    if ((l->link_on && lte_busy(l)) || (on ? !l->udp_set : l->host[0] == '\0')) {
        return false;
    }
    l->udp = on;
    return true;
}

bool lte_link_start(lte_t *l, uint32_t now)
{
    if ((l->udp ? l->udp_host[0] : l->host[0]) == '\0' || !lte_start(l, now)) {
        return false;
    }
    l->link_on = true;
    l->tx_cap = l->udp ? LTE_LINK_BUF_UDP : LTE_LINK_BUF;
    l->udp_bad = l->udp_opens = 0;
    l->rx_pending = l->closed = l->pdp_lost = l->was_up = false;
    l->open_fails = l->http_bad_run = 0;
    l->udp_heard = false;
    inflight_reset(l);
    l->link_last_http = 0;
    l->link_posts = l->link_ok = l->link_http_err = l->link_reopens = l->link_dropped = 0;
    l->tx_len = 0;
    return true;
}

bool lte_link_up(const lte_t *l)
{
    return l->link_on && l->state == LTE_S_LINK;
}

void lte_set_line_cb(lte_t *l, void (*fn)(void *ctx, const char *line), void *ctx)
{
    l->on_line = fn;
    l->on_line_ctx = ctx;
}

bool lte_link_put(lte_t *l, const char *line, size_t n)
{
    if (!l->link_on || !lte_busy(l) || l->abort || n == 0u || n + 1u > l->tx_cap) {
        return false;
    }
    while (l->tx_len + n + 1u > l->tx_cap) {         /* 꽉 참 → 가장 오래된 줄을 버림 */
        const char *nl = memchr(l->tx, '\n', l->tx_len);
        const size_t cut = nl != NULL ? (size_t)(nl - l->tx) + 1u : l->tx_len;
        memmove(l->tx, l->tx + cut, l->tx_len - cut);
        l->tx_len -= cut;
        size_t d = cut < l->tx_sent ? cut : l->tx_sent;   /* 대답을 기다리던 줄을 버렸으면 그 셈도 줄임 */
        l->tx_sent -= d;
        for (int i = 0; i < 2 && d > 0u; i++) {
            const size_t e = d < l->post_len[i] ? d : l->post_len[i];
            l->post_len[i] -= e;
            d -= e;
        }
        l->link_dropped++;
    }
    memcpy(l->tx + l->tx_len, line, n);
    l->tx_len += n;
    l->tx[l->tx_len++] = '\n';
    return true;
}

size_t lte_link_room(const lte_t *l)
{
    return (l->link_on && lte_busy(l) && !l->abort) ? l->tx_cap - l->tx_len : 0u;
}

size_t lte_link_cap(const lte_t *l)
{
    return l->tx_cap;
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
    l->res.link_reopens = (uint8_t)(l->link_on ? (l->link_reopens > 255u ? 255u : l->link_reopens) : 0u);
    l->res.secs = (uint16_t)((now - l->t_start) > 65535u ? 65535u : (now - l->t_start));
    l->done = true;
    go(l, LTE_S_IDLE, now);
}

/* 망에 이미 말이 통하는 단계에서 멈추라면 AT 로 끔 */
static bool talking(lte_state_t s)
{
    return s == LTE_S_AT || s == LTE_S_MODE || s == LTE_S_SIM || s == LTE_S_REG || s == LTE_S_INFO ||
           s == LTE_S_APN || s == LTE_S_ACT_WAIT || s == LTE_S_PING_WAIT || s == LTE_S_DEACT_WAIT ||
           s == LTE_S_TLS_CFG || s == LTE_S_TLS_WAIT || s == LTE_S_LINK;
}

static bool linking(lte_state_t s)
{
    return s == LTE_S_TLS_CFG || s == LTE_S_TLS_WAIT || s == LTE_S_LINK;
}

/* 보고 연결이 살아 있는 중: 여는 중 · 열림, 또는 데이터 연결을 다시 여는 중(pdpdeact 뒤 DEACT_WAIT · APN · ACT_WAIT — 처음 열기 전에 끊겨도).
 * 실패로 끝나 닫는 중(DEACT_WAIT, deact_reopen 아님)은 아님 — 거기서 꺼지거나 멈춰도 link_end 가 남긴 결과(8 · 9 · 10)를 덮지 않게 (12/1 재검수 고칠 것 2).
 * 처음 열기 전 pdpdeact 로 다시 여는 중 멈춤 · 꺼짐도 여는 중과 같게 11 · 8 (전엔 was_up 일 때만 — 멈춤은 '중간에 멈춤', 꺼짐은 데이터 '안 함'으로 남음, 12/7 2차 검수 L2) */
static bool link_live(const lte_t *l)
{
    return l->link_on && (linking(l->state) ||
                          (l->deact_reopen && (l->state == LTE_S_DEACT_WAIT || l->state == LTE_S_APN || l->state == LTE_S_ACT_WAIT)));
}

/* 대답을 기다리지 않고 명령만 보냄 (오래 걸리는 명령 · 결과가 나중 URC 로 오는 명령) */
static void send_only(lte_t *l, const char *cmd)
{
    while (read_line(l)) {
        /* 앞서 쌓인 줄은 버림 */
    }
    dat_settle(l);
    if (l->dat_n == 0u) {
        l->line_len = 0;                        /* 데이터 줄 가운데면 안 지움 (10차) */
    }
    pay(l);
    wrote(l);
    (void)l->io.write(l->io.ctx, cmd, strlen(cmd));
    (void)l->io.write(l->io.ctx, "\r\n", 2);
}

/* 구분 명령을 보냄 (대답은 sync_eat 가 셈) */
static void bar_send(lte_t *l, uint32_t now)
{
    dat_settle(l);                              /* 데이터 뒤에 붙은 표시 줄이 먹히지 않게 (11차) */
    if (l->pr_n > 0u) {
        while (read_line(l)) {
            /* 늦은 '>' 가 와 있으면 먼저 채움 (feed) — 구분 명령이 본문으로 먹히지 않게 (12/7 8차). 읽은 줄은 sync_poll 처럼 버림 */
        }
        pay(l);                                 /* 몫이 남았으면 채움 ('>' 를 잃음 · 아직 하는 중 — 9차) */
    }
    (void)l->io.write(l->io.ctx, LTE_BAR_CMD "\r\n", sizeof(LTE_BAR_CMD "\r\n") - 1u);
    l->bar_n++;
    l->t_bar = now;
    l->bars++;
}

/* 나가 있는 구분 명령이 없으면 보냄 · 있으면 마지막 것 뒤 LTE_BAR_S 가 지났을 때 하나 더 (LTE_BAR_MAX 까지) */
static void bar_more(lte_t *l, uint32_t now)
{
    if (l->bar_n == 0u || (now - l->t_bar >= LTE_BAR_S && l->bar_n < LTE_BAR_MAX + l->bar_tail + l->bar_tk + l->bar_fa + l->bar_fb) ||
        (l->bar_tail == 0u && l->bar_mk == 0u && l->bar_n <= l->bar_tk)) {
        /* 꼬리로 먹힐 수 · 표시 줄을 잃고 OK 로만 끝난 수만큼 더 (6차 3 · 검수 9 — 표시 줄 3개를 잃으면 멈췄음. LTE_ACT_S · LTE_DEACT_S 가 끝을 막음).
         * 보낸 것만큼 표시 줄을 꼬리로 먹었고 꼬리가 다 끝났으면 LTE_BAR_S 를 안 기다리고 바로 하나 더 — 가짜 꼬리(두 줄을 다 잃은 구분 명령)가
         * 다시 열 때마다 5 s 씩 늘리던 것 (12/7 9차, 검수 s9). 꼬리로 먹은 표시 줄 수(bar_tk)까지만이라 끝없이 안 보냄 */
        bar_send(l, now);
    }
}

/* 구분 명령 묶음 끝: 표시 줄도 끝 줄도 모자라면(둘 다 잃음) 그동안 셈으로 붙인 대답을 못 믿음 → '잃음' (위 3) */
static void bar_fin(lte_t *l)
{
    /* 아직 하는 중일 수 있는 구분 명령 = 지금 묶음 표시 줄 · 셈 밖 OK 로 끝났음을 못 본 것 (꼬리로 먹은 표시 줄은 안 뺌 — 6차 3, 검수 3차 2) */
    const int pend = (int)l->bar_n - l->bar_mk - l->bar_fa - l->bar_fb;
    if (pend > 0) {
        if (l->bar_tail == 0u) {
            l->bar_pre = 0u;                    /* 표시 줄을 봄 — 셈은 0 (앞 명령은 다 끝남) */
        }
        l->bar_tail = (uint8_t)(l->bar_tail + pend > 255 ? 255 : l->bar_tail + pend);
    }
    if (l->bar_mk < l->bar_n && (unsigned)l->syn_fins < (unsigned)l->syn_cmds + l->bar_n) {
        if ((l->res_new & 1u) != 0u && l->deact_res == LTE_ANS_OK) {
            l->deact_res = LTE_ANS_LOST;        /* 밀려 온 구분 명령 OK 일 수 있음 — ERROR 는 그 명령 것 (6차 3, 검수 3차 1) */
        }
        if ((l->res_new & 2u) != 0u && l->act_res == LTE_ANS_OK) {
            l->act_res = LTE_ANS_LOST;
        }
    }
    l->bar_n = l->bar_mk = l->bar_fa = l->bar_fb = l->bar_tk = 0u;
    l->bar_ok = false;
    l->syn_cmds = l->syn_fins = l->res_new = 0u;
}

/* 받은 줄을 다 읽어 셈에 넣음 (sync_eat). 구분 명령 묶음이 끝날 때까지 wait_ms 기다림 — 표시 줄을 하나 봤으면 나머지(다른 표시 줄 · 끝 OK)는
 * 바로 오므로 다 오면 바로, 아니면 처음 본 뒤 LTE_CMD_MS 에 끝냄(나머지는 잃은 것 — 늦게 올 줄을 다음 명령 대답으로 안 셈). 최악 wait_ms + LTE_CMD_MS */
static void sync_poll(lte_t *l, uint32_t wait_ms)
{
    const uint32_t t0 = l->io.ms(l->io.ctx);
    uint32_t ts = 0;
    bool seen = false;
    for (;;) {
        while (read_line(l)) {
            /* 셈 밖 줄 (알림은 link_note 가 봄 · 표시 줄을 잃은 구분 명령의 OK) */
        }
        if (l->bar_n == 0u) {
            return;
        }
        const uint32_t t = l->io.ms(l->io.ctx);
        if (l->bar_mk > 0u) {
            if (!seen) {
                seen = true;
                ts = t;
            }
            if ((l->bar_mk >= l->bar_n && !l->bar_ok) || (uint32_t)(t - ts) >= LTE_CMD_MS) {
                bar_fin(l);
                return;
            }
            continue;
        }
        if ((uint32_t)(t - t0) >= wait_ms) {
            return;
        }
    }
}

/* 앞서 보낸 명령이 다 대답했나 (셈 0 · 나가 있는 구분 명령 없음). 아니면 구분 명령을 보내 LTE_CMD_MS 기다림 — 안 끝나면 다음 걸음에 (최악 2 s).
 * 꼬리는 안 기다림 — 꼬리가 남은 동안 온 셈 밖 OK 는 sync_eat 가 먹으므로 물음 대답으로 안 감 (꼬리가 실은 없으면 물음 OK 를 먹어 한 번 시간을 넘김) */
static bool sync_clear(lte_t *l, uint32_t now)
{
    if (l->owed_n == 0u && l->bar_n == 0u) {
        return true;
    }
    bar_more(l, now);
    sync_poll(l, LTE_CMD_MS);
    return l->bar_n == 0u;
}

/* 데이터 연결 열기 한도 (t_act 부터): AT+QIACT=1 대답이 OK · 잃음이면(연결이 열렸을 수 있음) 구분 명령 · IP 물음 몫으로 더 (12/7 6차 검수 9 · 7차 R1 B —
 * 늦은 구분 명령이 OK 를 '잃음'으로 내려도 똑같이) */
static uint32_t act_limit(const lte_t *l)
{
    /* +3 s: t_act 는 걸음 시작 정수 초라 실제로 쓴 때보다 최대 2 s 앞섬 — 문서 최대 150 s 에 딱 온 OK 를 버리지 않게 (12/7 7차 검수 6 · 10) */
    return LTE_ACT_S + 3u + ((l->act_res == LTE_ANS_OK || l->act_res == LTE_ANS_LOST) ? LTE_ACT_OK_MORE_S : 0u);
}

/* 데이터 시험을 끝내고 연결이 열렸으면 닫음 */
static void data_end(lte_t *l, lte_data_t d, bool opened, uint32_t now)
{
    if (l->res.data == LTE_D_NONE || l->link_on) {
        l->res.data = d;
    }
    l->deact_reopen = false;                    /* 닫은 뒤 끔 */
    sync_stop(l);
    if (opened) {
        send_only(l, "AT+QIDEACT=1");
        go(l, LTE_S_DEACT_WAIT, now);
    } else {
        go(l, LTE_S_QPOWD, now);
    }
}

/* ---------- 보고 연결 ---------- */

/* 보고 소켓을 닫음 (TLS · UDP). AT+QICLOSE 는 대답이 10 s 까지 걸릴 수 있음 (TCP/IP Application Note) — HTTPS 는 예전 그대로 1 s.
 * lte_cmd 값 그대로 (−1 = 시간 넘김 — 늦은 대답이 뒤 명령 대답 자리에 올 수 있음) */
static int sock_close(lte_t *l)
{
    return lte_cmd(l, l->udp ? "AT+QICLOSE=0" : "AT+QSSLCLOSE=0", NULL, NULL, 0, l->udp ? LTE_UDP_CLOSE_MS : LTE_CMD_MS);
}

/* 다시 여는 중 AT+QIDEACT=1 을 보내고 바로 구분 명령 → DEACT_WAIT (구분 명령이 끝나면 QIDEACT 도 끝난 것 — 직렬).
 * 대답은 셈 자리(deact_at)로 앎 — 다시 연 처음엔 소켓 닫기 뒤 자리, 두 번째부터는 앞 명령이 다 끝난 뒤(셈 0)라 첫 끝 줄 */
static void deact_send(lte_t *l, uint32_t now)
{
    l->pdp_lost = false;                        /* 지금까지 온 끊김 알림은 이 QIDEACT 가 닫을 연결 것 */
    send_only(l, "AT+QIDEACT=1");
    owe(l);
    l->deact_at = l->owed_n;
    l->deact_res = LTE_ANS_WAIT;
    l->deact_sends++;
    l->t_deact = now;
    l->act_sent = false;                        /* 닫은 뒤 여는 시간(LTE_ACT_S)은 새로 셈 (12/7 6차 2) */
    bar_send(l, now);
    go(l, LTE_S_DEACT_WAIT, now);
}

/* 데이터 연결이 끊김(+QIURC: "pdpdeact"): 소켓을 닫고 AT+QIDEACT=1 로 연결도 닫은 뒤 APN 단계부터 다시 엶.
 * TCP/IP Application Note §2.5.5 — pdpdeact 면 호스트가 AT+QIDEACT 를 해야 함. 안 하면 남은 소켓 · 연결 때문에 다시 열기가 실패할 수 있음 (12/7 검수 고3).
 * 소켓 닫기 · QIDEACT 는 대답을 안 보고(셈에만 넣음) 잇달아 쓰고 구분 명령 — 그것이 끝나면 앞서 쓴 명령(셈 밖에서 시간을 넘긴 것 · 대답을 안
 * 읽은 send_only — 검수 S3 · S4, out_n 으로 셈에 듦)까지 다 끝난 것. 6차 3 (검수 3차 3): 6차 2 는 닫기 뒤 구분 명령이 끝나야 QIDEACT 를 써서
 * 닫기가 오래 걸리는 사이 MCU 만 다시 켜지면 QIDEACT 없이 끊긴 연결이 남았음 → 이제 같은 걸음에 씀. 이 걸음에선 기다리지 않음 (DEACT_WAIT 가 봄).
 * 다시 여는 중 또 끊겨 부르면 나가 있던 구분 명령은 꼬리로 (sync_stop) */
static void pdp_reopen(lte_t *l, uint32_t now)
{
    l->pdp_lost = l->closed = false;
    l->link_reopens++;
    inflight_reset(l);
    sync_stop(l);
    sync_start(l);
    send_only(l, l->udp ? "AT+QICLOSE=0" : "AT+QSSLCLOSE=0");
    owe(l);
    l->deact_sends = l->act_tries = 0u;
    l->act_retry = false;
    l->deact_reopen = true;
    deact_send(l, now);
}

/* 보고 연결을 끝냄: TLS · 데이터 연결을 닫고 끄는 쪽으로 */
static void link_end(lte_t *l, lte_data_t d, uint32_t now)
{
    sock_close(l);
    data_end(l, d, true, now);
}

/* 데이터 연결이 끊김(pdp_lost)을 봄 → 소켓 · 연결을 닫고 연결부터 다시 엶 (소켓만 다시 열면 연결이 없어 또 실패 — 2차 L1).
 * 열기 전 · 여는 중(LINK 아님)이면 못 연 것 하나로 셈: 열 때마다 끊겨도 잇달아 LTE_LINK_RETRY_MAX 번이면 끔 (link_err 4, 2차 L2).
 * 열린 뒤(LINK) 끊긴 것은 안 셈 — 망이 가끔 연결을 끊는 것은 보통 일 */
static void pdp_again(lte_t *l, uint32_t now)
{
    if (l->state != LTE_S_LINK && ++l->open_fails >= LTE_LINK_RETRY_MAX) {
        l->link_reopens++;
        l->pdp_lost = false;
        l->res.link_err = 4u;
        link_end(l, l->was_up ? LTE_D_LINK_LOST : LTE_D_TLS_FAIL, now);
        return;
    }
    pdp_reopen(l, now);
}

/* TLS 를 못 열었음 → 조금 쉬고 다시, 잇달아 못 열면 끔.
 * 데이터 연결 끊김 알림이 같이 왔으면(앞 · 뒤 어느 쪽이든 — 남은 줄을 마저 읽어 봄) 연결부터 다시 엶 (2차 L1) */
static void link_retry(lte_t *l, uint32_t now)
{
    while (read_line(l)) {
        /* 알림은 link_note 가 표시해 둠 */
    }
    if (l->pdp_lost) {
        pdp_again(l, now);
        return;
    }
    l->link_reopens++;
    if (++l->open_fails >= LTE_LINK_RETRY_MAX) {
        link_end(l, l->was_up ? LTE_D_LINK_LOST : LTE_D_TLS_FAIL, now);
        return;
    }
    sock_close(l);
    go(l, LTE_S_TLS_CFG, now);
}

/* 모듈에 쌓인 서버 대답을 읽어 냄 — HTTP 상태 줄은 link_note 가 셈. 안 읽으면 모듈 버퍼가 차서 연결이 막힘 */
static void udp_recv(lte_t *l);
static int udp_send(lte_t *l);

static void link_recv(lte_t *l)
{
    char v[16];
    if (l->udp) {
        udp_recv(l);
        return;
    }
    l->rx_pending = false;
    const int r = lte_cmd(l, "AT+QSSLRECV=0,1500", "+QSSLRECV:", v, sizeof(v), LTE_CMD_MS);
    if (r == -2) {
        l->closed = true;                       /* 소켓이 없음 */
    } else if (r == 0 && (unsigned)atoi(v) >= LTE_RECV_CHUNK) {
        l->rx_pending = true;                   /* 더 남았을 수 있음 */
    }
}

/* 보내기 명령 뒤 '>' 를 기다림 (줄바꿈 없이 옴). 0 = 옴. n = 그 명령의 본문 길이.
 * LTE_CMD_MS 안에 안 오면 모듈 상태를 모름 — '>' 를 잃고 본문을 기다리는 중 · 아직 하는 중('>' 가 늦게 옴) · 늦게 ERROR (12/7 8차).
 * 본문을 기다리는 모듈은 뒤에 쓴 명령 · 구분 명령을 본문으로 먹음 (7차 P1 구분 명령 9 B 로는 못 채워 열 때마다 60 s 를 넘겨 끔 — 8차 검수 PROMPT).
 * → 바로 n 바이트를 CR 로 채우고('>' 를 잃었으면 이걸로 끝남), 늦은 '>' 가 오면 그때 또 채움(pr_n — feed). 하는 중에 쓴 CR 은 명령 모드의 빈 CR 로
 *   버려지거나 [가정] 받은 차례대로 본문이 됨 — 어느 쪽이든 '>' 뒤 n 바이트가 차고 남는 CR 은 버려짐 */
static int wait_prompt(lte_t *l, size_t n)
{
    /* 몫은 지금 엶 (보내기 명령을 씀 — 9차): 앞 몫은 없음 (몫이 있으면 안 보냄 · LINK). 앞에 끝 줄을 못 받은 명령 수 = out_n(이 명령 빼고) + 꼬리 —
     * 꼬리 OK(표시 줄 잃음)가 셈 밖에서 out_n 을 줄였어도 그 꼬리는 bar_tail 에 남아 있어 합은 적어지지 않음 */
    const unsigned ahead = (l->out_n > 0u ? l->out_n - 1u : 0u) + l->bar_tail;
    l->pr_ahead = (uint8_t)(ahead > 255u ? 255u : ahead);
    l->pr_n = (uint16_t)(n > 65535u ? 65535u : n);
    const uint32_t t0 = l->io.ms(l->io.ctx);
    for (;;) {
        const int c = rx_c(l);                  /* 늦은 데이터가 끊기면 버림 — 그 뒤 '>' 를 데이터로 안 먹게 (11차) */
        if (c < 0) {
            if ((uint32_t)(l->io.ms(l->io.ctx) - t0) >= LTE_CMD_MS) {
                fill_body(l, n);                /* '>' 를 잃었으면 이걸로 끝남. 몫은 남김 — 명령이 아직 하는 중이면 이 CR 은 버려짐 (9차) */
                return -1;
            }
            continue;
        }
        if (c == '>' && l->line_len == 0u && l->dat_n == 0u) {   /* 늦게 온 데이터 속 '>' 는 아님 (10차) */
            l->pr_n = 0u;                       /* 본문은 부르는 쪽이 씀 */
            return 0;
        }
        if (feed(l, c) && is_err(l->line)) {
            /* 이 명령의 ERROR 면 feed 가 몫을 지움(셈 자리). 앞 명령의 늦은 ERROR 면 몫은 남음 — 곧 '>' 가 오면 채움 (12/7 8차 검수 3 · 9차) */
            return -1;
        }
    }
}

/* 본문을 넘긴 뒤 SEND OK 를 기다림. 0 = 모듈이 받음 */
static int wait_send_ok(lte_t *l)
{
    const uint32_t t0 = l->io.ms(l->io.ctx);
    for (;;) {
        if (!read_line(l)) {
            if ((uint32_t)(l->io.ms(l->io.ctx) - t0) >= LTE_CMD_MS) {
                return -1;
            }
            continue;
        }
        if (strstr(l->line, "SEND OK") != NULL) {
            return 0;
        }
        if (strstr(l->line, "SEND FAIL") != NULL || is_err(l->line)) {
            return -1;
        }
    }
}

/* 쌓인 줄을 POST 하나로 보냄. 0 = 모듈이 받음(SEND OK) */
static int link_send(lte_t *l)
{
    if (l->udp) {
        return udp_send(l);
    }
    char h[LTE_LINK_HOST_MAX + LTE_LINK_PATH_MAX + 80u];
    const size_t body = l->tx_len - l->tx_sent;      /* 아직 안 보낸 줄만 (앞쪽은 대답을 기다리는 중) */
    const int hn = snprintf(h, sizeof(h), "POST %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: gm\r\nContent-Length: %u\r\n\r\n",
                            l->path, l->host, (unsigned)body);
    if (hn <= 0 || (size_t)hn >= sizeof(h)) {
        return -1;
    }
    char cmd[32];
    snprintf(cmd, sizeof(cmd), "AT+QSSLSEND=0,%u", (unsigned)((size_t)hn + body));
    send_only(l, cmd);
    if (wait_prompt(l, (size_t)hn + body) != 0) {
        return -1;
    }
    /* 기다리는 동안 앞 POST 의 대답이 와서 칸이 앞으로 당겨졌을 수 있어 지금 자리에서 씀 (길이는 그대로) */
    if (l->io.write(l->io.ctx, h, (size_t)hn) != 0 || l->io.write(l->io.ctx, l->tx + l->tx_sent, body) != 0) {
        return -1;
    }
    if (wait_send_ok(l) != 0) {
        return -1;
    }
    if (l->awaiting == 0u) {
        l->t_sent = l->t_now;
    }
    l->post_len[l->awaiting++] = body;     /* 대답이 올 때까지 칸에 남겨 둠 */
    l->tx_sent += body;
    l->link_posts++;
    return 0;
}

/* ---------- 보고 연결: UDP 길 (12/7, lte.h · gmudp.h) ---------- */

static int hexval(char c)
{
    return (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
}

/* 16진 글자 2n 개 → n 바이트. 16진이 아닌 글자가 있으면 false */
static bool unhex(const char *s, uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        const int hi = hexval(s[2u * i]), lo = hexval(s[2u * i + 1u]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

/* 쌓인 줄을 패킷 하나에 들어가는 만큼 줄여 담아 보냄. 0 = 모듈이 받음(SEND OK) · 보낼 것이 없었음.
 * 줄 "<DevEUI 16자>,<포트 1자>,<16진>" → [포트][바이트 수][바이트]. 모양이 다른 줄 · 남의 DevEUI 는 버림(link_dropped) */
static int udp_send(lte_t *l)
{
    if (l->udp_ctr >= l->udp_ctr_max) {
        l->udp_ctr_blocked++;                   /* 순번 한도를 다 씀 — 부르는 쪽이 플래시에 적고 늘려 줄 때까지 줄은 칸에 둠 */
        return 0;
    }
    uint8_t *plain = l->udp_pkt + GMUDP_HDR;
    size_t pn = 0, pos = l->tx_sent;
    while (pos < l->tx_len) {
        const char *s = l->tx + pos;
        const char *nl = memchr(s, '\n', l->tx_len - pos);
        const size_t ll = nl != NULL ? (size_t)(nl - s) : l->tx_len - pos;
        const size_t step = ll + (nl != NULL ? 1u : 0u);
        const size_t dn = ll >= 19u ? (ll - 19u) / 2u : 0u;
        uint8_t e[8], d[255];
        if (ll < 21u || (ll - 19u) % 2u != 0u || dn > sizeof(d) || s[16] != ',' || s[18] != ',' || s[17] < '0' || s[17] > '9' ||
            !unhex(s, e, 8) || memcmp(e, l->udp_eui, 8) != 0 || !unhex(s + 19, d, dn)) {
            memmove(l->tx + pos, l->tx + pos + step, l->tx_len - pos - step);
            l->tx_len -= step;
            l->link_dropped++;
            continue;
        }
        if (pn + 2u + dn > GMUDP_PLAIN_MAX) {
            break;                              /* 나머지는 이 패킷의 대답을 받은 뒤 다음 패킷으로 */
        }
        plain[pn++] = (uint8_t)(s[17] - '0');
        plain[pn++] = (uint8_t)dn;
        memcpy(plain + pn, d, dn);
        pn += dn;
        pos += step;
    }
    if (pn == 0u) {
        return 0;
    }
    const uint32_t ctr = ++l->udp_ctr;
    const size_t len = gmudp_seal(&l->udp_keys, false, 0u, l->udp_eui, ctr, NULL, plain, pn, l->udp_pkt);
    if (len == 0u) {
        return -1;                              /* 못 만듦 (일어날 수 없음 — 위에서 GMUDP_PLAIN_MAX 안으로 담음) — 모듈엔 아무것도 안 보냄 */
    }
    char cmd[32];
    snprintf(cmd, sizeof(cmd), "AT+QISEND=0,%u", (unsigned)len);
    send_only(l, cmd);
    if (wait_prompt(l, len) != 0 || l->io.write(l->io.ctx, (const char *)l->udp_pkt, len) != 0 || wait_send_ok(l) != 0) {
        return -1;
    }
    memcpy(l->udp_tag, l->udp_pkt + len - GMUDP_TAG, GMUDP_TAG);
    l->udp_ctr_sent = ctr;
    l->udp_tag_ok = true;
    l->udp_replied = false;
    l->udp_parts = l->udp_parts_n = 0u;
    l->udp_rx_len = 0;                          /* 앞 패킷 때 덜 온 바이트가 남아 있으면 새 대답 머리와 섞임 */
    if (l->awaiting == 0u) {
        l->t_sent = l->t_now;
    }
    l->post_len[l->awaiting++] = pos - l->tx_sent;     /* 줄 칸에서 이 패킷이 차지하는 글자 수 — 대답이 오면 그만큼 뺌 (link_status) */
    l->tx_sent = pos;
    l->link_posts++;
    return 0;
}

/* 기다리던 대답을 하나로 셈 (조각을 다 받음 · 첫 조각 뒤 LTE_UDP_PART_WAIT_S) — HTTPS 의 상태 줄과 같은 셈, 줄 칸에서 그 패킷의 줄을 뺌 */
static void udp_reply_done(lte_t *l)
{
    l->udp_replied = true;
    link_status(l, l->udp_st == 0u ? 200u : 400u);
}

/* 대답 패킷 하나: 방금 보낸 패킷에 대한 것이고 서명이 맞을 때만 받음. 받으면(같은 조각이 또 온 것 포함) true.
 * 평문 = [상태][전체 조각 수][글 줄들] (gmudp.h). 줄은 조각마다 바로 넘기고, 셈은 조각을 다 받았을 때 (나머지는 lte_step 이 2 s 뒤) */
static bool udp_packet(lte_t *l, const uint8_t *p, size_t len)
{
    size_t n = 0;
    const uint8_t part = gmudp_part(p);
    if (!l->udp_tag_ok || part >= LTE_UDP_PARTS || memcmp(gmudp_eui(p), l->udp_eui, 8) != 0 || gmudp_ctr(p) != l->udp_ctr_sent) {
        l->udp_bad++;
        return false;
    }
    l->udp_opens++;
    if (gmudp_open(&l->udp_keys, true, p, len, l->udp_tag, l->udp_pkt, &n) != 0 || n < 2u) {
        l->udp_bad++;
        return false;
    }
    const uint8_t parts = l->udp_pkt[1];
    if (parts == 0u || parts > LTE_UDP_PARTS || part >= parts || (l->udp_parts_n != 0u && parts != l->udp_parts_n)) {
        l->udp_bad++;                           /* 서명은 맞는데 조각 수가 말이 안 됨 — 그 조각은 안 받음 */
        return false;
    }
    if ((l->udp_parts & (1u << part)) != 0u) {
        return true;                            /* 같은 조각이 또 옴 (길에서 겹침 · 누가 다시 보냄) */
    }
    l->udp_parts |= (uint8_t)(1u << part);
    l->udp_heard = true;
    if (l->udp_parts_n == 0u) {
        l->udp_parts_n = parts;                 /* 이 대답의 첫 조각 (번호는 아무것이나) */
        l->udp_st = l->udp_pkt[0];
        l->udp_t_part = l->t_now;
    }
    if (l->udp_pkt[0] == 0u && l->on_line != NULL) {
        char ln[LTE_LINE_MAX];
        size_t k = 0;
        for (size_t i = 2; i <= n; i++) {       /* 글 줄 (A · C · F) — HTTPS 길과 같이 넘김, 긴 줄은 칸만큼 잘림 */
            const char c = i < n ? (char)l->udp_pkt[i] : '\n';
            if (c == '\n') {
                if (k >= 2u && (ln[0] == 'F' || ln[0] == 'C' || ln[0] == 'A' || ln[0] == 'T') && ln[1] == ',') {
                    ln[k] = '\0';
                    l->line_signed = true;      /* gmudp_open 이 서명 · ctr 을 확인한 대답 */
                    l->on_line(l->on_line_ctx, ln);
                    l->line_signed = false;
                }
                k = 0;
            } else if (c != '\r' && k < sizeof(ln) - 1u) {
                ln[k++] = c;
            }
        }
    }
    if (!l->udp_replied && l->udp_parts == (uint8_t)((1u << l->udp_parts_n) - 1u)) {
        udp_reply_done(l);                      /* 조각을 다 받음 → 바로 다음 패킷을 보낼 수 있음 */
    }
    return true;
}

/* 모듈에 쌓인 대답을 읽음: "+QIRD: <n>" 다음부터 n 바이트는 줄로 안 읽고 그대로 모음 (암호문).
 * 모듈을 다 못 비우고 돌아가면 rx_pending 을 다시 켬 — 버퍼 방식은 남은 것이 있으면 알림이 다시 안 와서, 안 켜면 대답 없음(8 s)까지 묵음 (2차 L3) */
static void udp_recv(lte_t *l)
{
    l->rx_pending = false;
    if (l->udp_rx_len + LTE_RECV_CHUNK <= sizeof(l->udp_rx)) {
        send_only(l, "AT+QIRD=0,1500");
        int n = -1;
        bool ok_only = false;
        uint32_t t0 = l->io.ms(l->io.ctx);
        while (n < 0) {
            if (!read_line(l)) {
                if ((uint32_t)(l->io.ms(l->io.ctx) - t0) >= LTE_CMD_MS) {
                    if (!ok_only) {
                        l->rx_pending = true;   /* 대답이 없음 — 못 읽음, 다음에 다시 */
                    }
                    return;                     /* OK 만 옴 — 읽을 것 없음으로 봄 (다시 켜면 끝없이 되풀이할 수 있음) */
                }
                continue;
            }
            if (strncmp(l->line, "+QIRD:", 6) == 0) {
                n = atoi(l->line + 6);
                l->dat_n = 0u;                  /* 데이터는 아래에서 바로 가져감 (feed 가 잡아 둔 것을 풂, 10차) */
            } else if (is_err(l->line)) {
                l->closed = true;               /* 소켓이 없음 */
                return;
            } else if (strcmp(l->line, "OK") == 0) {
                /* QIRD 대답은 늘 "+QIRD: <n>" 이 먼저 (없으면 0) — 앞 명령의 늦은 OK 일 수 있어 남은 시간 동안 +QIRD 를 더 기다림.
                 * 여기서 돌아가면 뒤에 오는 +QIRD · 암호문을 다음 걸음이 줄로 읽어 버림 */
                ok_only = true;
            }
        }
        t0 = l->io.ms(l->io.ctx);
        bool mov = false;
        for (int got = 0; got < n;) {
            const int c = l->io.getc(l->io.ctx);
            if (c < 0) {
                const uint32_t t = l->io.ms(l->io.ctx);
                if (mov) {
                    mov = false;                /* 끊김은 바이트가 온 뒤 첫 빈 읽기부터 잼 (11차) */
                    t0 = t;
                } else if ((uint32_t)(t - t0) >= (got > 0 ? LTE_DAT_GAP_MS : LTE_CMD_MS)) {
                    /* 하나도 안 옴: 뒤에 올 나머지도 데이터 — 줄로 안 읽음 (10차). 오다 끊김: 나머지는 잃은 것 — 뒤 줄을 데이터로 안 먹음 (11차) */
                    l->dat_n = (uint16_t)(got > 0 ? 0 : n);
                    l->dat_mov = true;
                    l->udp_rx_len = 0;          /* 덜 옴 — 버림 (대답 없음으로 다시 보냄) */
                    l->rx_pending = true;       /* 모듈에 뒤가 남았을 수 있음 — 다음에 다시 읽어 봄 */
                    return;
                }
                continue;
            }
            if (l->udp_rx_len >= sizeof(l->udp_rx)) {
                l->udp_bad++;                   /* 칸이 찼는데 쓸 패킷이 없음 — 막히지 않게 모은 것을 버림 (위에서 자리를 봐서 보통은 안 옴) */
                l->udp_rx_len = 0;
            }
            l->udp_rx[l->udp_rx_len++] = (uint8_t)c;
            got++;
            mov = true;
        }
        if (n > 0) {
            l->rx_pending = true;               /* 버퍼 방식은 남은 것이 있어도 알림이 다시 안 옴 → 0 이 나올 때까지 읽음 */
        }
        t0 = l->io.ms(l->io.ctx);
        for (;;) {                              /* 끝의 OK */
            if (!read_line(l)) {
                if ((uint32_t)(l->io.ms(l->io.ctx) - t0) >= LTE_CMD_MS) {
                    break;
                }
                continue;
            }
            if (strcmp(l->line, "OK") == 0 || is_err(l->line)) {
                break;
            }
        }
    } else {
        l->rx_pending = true;                   /* 칸에 자리가 모자람 — 이번엔 읽지 않고 모은 것만 풀어 자리를 냄, 다음 걸음에 다시 읽음 */
    }
    /* 모은 바이트에서 패킷을 찾음 (12/7 검수 고2): 머리 길이만 믿으면 남의 데이터그램 하나(0xA2 · 길이 1200 인 30 B 등)가 뒤 대답까지 '덜 옴'으로 묶음.
     * → 0xA2 이고 길이가 말이 되고 머리(DevEUI · 순번 · 조각 번호)가 기다리는 패킷의 대답 꼴인 자리마다: 머리 서명(머리 24 B 만 봄 — HMAC 한 번,
     *   풀지 않음)부터 맞춰 보고 틀리면 한 바이트 밀어 다음 자리 (3차 — 키 없이 꼴만 맞춘 쓰레기는 여기서 다 걸러짐).
     *   머리가 맞고 다 왔으면 서명을 맞춰 보고(풀기 + HMAC) 맞으면 떼어 냄. 머리가 맞는데 덜 온 자리는 표시만 하고 더 뒤에 다 온 · 맞는 패킷이 있는지
     *   먼저 찾음 — 없을 때만 그 자리부터 남겨 다음 읽기를 기다림.
     *   머리 확인은 한 번에 LTE_UDP_HEADS 번 · 서명 확인은 LTE_UDP_TRIES 번까지 — 넘으면 훑은 바이트는 버리고 나머지는 다음 읽기에. 꼴 비교는 싸서 셈 안 함 */
    size_t off = 0, keep = SIZE_MAX, used = 0;
    const uint32_t bad0 = l->udp_bad;
    unsigned heads = 0, tries = 0;
    bool capped = false;
    while (l->udp_rx_len - off >= GMUDP_HDR + GMUDP_TAG) {
        const uint8_t *p = l->udp_rx + off;
        const size_t len = gmudp_len(p);
        if (p[0] != GMUDP_T_DOWN || len < GMUDP_HDR + GMUDP_TAG || len > GMUDP_MAX || !l->udp_tag_ok || gmudp_part(p) >= LTE_UDP_PARTS ||
            gmudp_ctr(p) != l->udp_ctr_sent || memcmp(gmudp_eui(p), l->udp_eui, 8) != 0) {
            off++;                              /* 우리 대답 꼴이 아님 */
            continue;
        }
        if (heads >= LTE_UDP_HEADS) {
            capped = true;
            break;
        }
        heads++;
        if (!gmudp_head_ok(&l->udp_keys, true, p, len, l->udp_tag)) {
            l->udp_bad++;                       /* 머리 서명 틀림 — 풀지 않고 버림 */
            off++;
            continue;
        }
        if (l->udp_rx_len - off < len) {
            if (keep == SIZE_MAX) {
                keep = off;                     /* 머리가 맞는데 덜 옴 — 이어 붙일 자리 */
            }
            off++;
            continue;
        }
        if (tries >= LTE_UDP_TRIES) {
            capped = true;
            break;
        }
        tries++;
        if (udp_packet(l, p, len)) {
            off += len;
            used += len;
            keep = SIZE_MAX;                    /* 그 앞의 덜 온 자리는 가짜였음 */
        } else {
            off++;
        }
    }
    if (capped) {
        l->rx_pending = true;                   /* 남은 것은 다음 걸음에 이어 훑음 (읽을 것이 없어도 한 번 더 옴) */
    } else if (keep != SIZE_MAX) {
        off = keep;
    }
    if (off > used && l->udp_bad == bad0) {
        l->udp_bad++;                           /* 서명 확인까지 안 간 쓰레기를 버림 — 읽기 한 번에 한 번만 셈 */
    }
    memmove(l->udp_rx, l->udp_rx + off, l->udp_rx_len - off);
    l->udp_rx_len -= off;
}

/* 데이터 연결이 열렸음: IP 를 읽고 다음 단계로 (보고 연결이면 TLS, 아니면 ping) */
static void act_done(lte_t *l, const char *qiact, uint32_t now)
{
    const char *q1 = strchr(qiact, '"');   /* 1,1,1,"10.1.2.3" */
    const char *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
    if (q1 != NULL && q2 != NULL && (size_t)(q2 - q1 - 1) < sizeof(l->res.ip)) {
        memcpy(l->res.ip, q1 + 1, (size_t)(q2 - q1 - 1));
        l->res.ip[q2 - q1 - 1] = '\0';
    }
    sync_stop(l);
    if (l->link_on) {
        l->pdp_lost = false;                    /* 새 연결이 열림 — 그 전에 온 끊김 알림은 지난 것 */
        l->deact_reopen = false;                /* 다시 열기 끝 */
        go(l, LTE_S_TLS_CFG, now);              /* 보고 연결: ping 대신 TLS 를 엶 */
        return;
    }
    l->res.ping_sent = 0;
    send_only(l, "AT+QPING=1,\"" LTE_PING_HOST "\",4,4");
    go(l, LTE_S_PING_WAIT, now);
}

bool lte_step(lte_t *l, uint32_t now)
{
    l->t_now = now;
    if (talking(l->state) && !l->io.status(l->io.ctx)) {
        /* 말이 통하던 모듈이 스스로 꺼짐 (셀 처짐 · 내부 리셋 등) — 끌 것 없이 결과만 남김 */
        fail(l, LTE_R_DROPPED);
        if (link_live(l)) {
            /* 보고 연결 중이었으면 데이터 칸도 바로잡음 — '열림'(7) 그대로면 꺼졌는데 켜진 것처럼 보임 (11/30 검수 고칠 것 3)
             * 데이터 연결이 끊겨 APN · ACT_WAIT 로 돌아간 사이에 꺼져도 마찬가지 (12/1 검수 고칠 것 3) */
            l->res.data = l->was_up ? LTE_D_LINK_LOST : LTE_D_TLS_FAIL;
        }
        l->off_way = LTE_OFF_NONE;
        finish(l, now);
        return false;
    }
    if (l->abort && talking(l->state)) {
        if (link_live(l)) {
            l->res.data = LTE_D_LINK_STOP;      /* 열려 있던 보고 연결을 시켜서 닫음 — 실패가 아님 (데이터 연결을 다시 여는 중이어도) */
        } else {
            fail(l, LTE_R_ABORTED);
            if (l->state == LTE_S_APN || l->state == LTE_S_ACT_WAIT || l->state == LTE_S_PING_WAIT) {
                l->res.data = LTE_D_ABORTED;
            }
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
            l->out_n = 0u;                      /* 앞서 대답 없던 "AT" 는 모듈이 못 들은 것 (켜지는 중) */
            (void)lte_cmd(l, "ATE0", NULL, NULL, 0, LTE_CMD_MS);
            (void)lte_cmd(l, "AT+CMEE=1", NULL, NULL, 0, LTE_CMD_MS);
            go(l, LTE_S_MODE, now);
            l->mode_tries = 0u;
        } else if (since(l, now) >= LTE_AT_S) {
            fail(l, LTE_R_NO_AT);
            key_off(l, now);
        }
        break;

    case LTE_S_MODE:
        /* 켠 직후라 대답이 늦거나 ERROR 일 수 있음 → 걸음마다(1 s) 다시, LTE_MODE_S 까지 (12/3 검수 b-3) */
        l->mode_tries++;
        if (l->abort) {
            fail(l, LTE_R_ABORTED);
            go(l, LTE_S_QPOWD, now);
        } else if (lte_only(l, v, sizeof(v))) {
            l->res.mode_ok = true;
            go(l, LTE_S_SIM, now);
        } else if (since(l, now) >= LTE_MODE_S) {
            fail(l, LTE_R_NO_LTE_ONLY);         /* 2G 를 못 막았으면 더 진행하지 않고 끔 (모듈은 그 전에 스스로 망을 찾기 시작했을 수 있음) */
            go(l, LTE_S_QPOWD, now);
        }
        break;

    case LTE_S_SIM:
        if (l->cfun_due) {
            l->cfun_due = false;                /* 앞 걸음에 비행 모드 → 이 걸음에 다시 켬 (10차) */
            (void)lte_cmd(l, "AT+CFUN=1", NULL, NULL, 0, LTE_CFUN_MS);
            go(l, LTE_S_REG, now);
        } else if (l->cfun_chk) {
            /* 이미 켜진 모듈로 시작 (12/7 11차, 검수 CFUN): 앞 세션이 AT+CFUN=4 뒤 · CFUN=1 걸음 전에 MCU 만 다시 켜졌으면 모듈은 비행 모드 그대로인데
             * APN 은 이미 비어 있어 아래가 CFUN=1 을 안 씀 → 등록 못 함(180 s 뒤 NO_NET). 물어서 1 이 아니면(대답을 못 믿어도) 켬 — CFUN=1 은 이미 켬이면 그대로.
             * 이 걸음 최악 = 물음 1 s + 15 s + 채움. 켠 뒤 유심 · APN 은 다음 걸음부터 처음처럼 (SIM 시간도 새로) */
            l->cfun_chk = false;
            if (!(lte_cmd(l, "AT+CFUN?", "+CFUN:", v, sizeof(v), LTE_CMD_MS) == 0 && atoi(v) == 1)) {
                (void)lte_cmd(l, "AT+CFUN=1", NULL, NULL, 0, LTE_CFUN_MS);
            }
            go(l, LTE_S_SIM, now);              /* 1 이어도 SIM 시간을 새로 — 물음 1 s 가 LTE_SIM_S 를 깎지 않게 (11차 검수 10) */
        } else if (l->sim_ok || (lte_cmd(l, "AT+CPIN?", "+CPIN:", v, sizeof(v), LTE_CMD_MS) == 0 && strstr(v, "READY") != NULL)) {
            if (!l->sim_ok) {
                l->sim_ok = true;
                (void)lte_cmd(l, "AT+CEREG=3", NULL, NULL, 0, LTE_CMD_MS);   /* +CEREG? 에 거절 사유까지 */
            }
            /* 1번 연결 설정: +QICSGP: <형식>,"<APN>","<이름>","<암호>",<인증> — APN 이 있으면 비우고 다시 붙게 함 (lte.h 11/30).
             * 물음 대답(+QICSGP 줄)을 못 받으면(늦음 · 줄 잃음 · 앞 명령의 늦은 OK · ERROR 를 받음) 다음 걸음에 물음만 다시 — LTE_SIM_S 까지 (12/7 11차,
             * 검수 qicsgp: 1.1 s 늦은 대답 하나로 옛 APN 을 못 비워 NO_NET 이었음). 비우기 대답을 못 받으면 한 것으로 봄 (직렬 — 받은 명령은 함),
             * ERROR 면 앞 명령의 늦은 ERROR 일 수 있어 다음 걸음에 다시 (정말 거절이면 LTE_SIM_S 뒤 예전처럼 REG) */
            (void)lte_cmd(l, "AT+QICSGP=1", "+QICSGP:", v, sizeof(v), LTE_CMD_MS);
            if (v[0] == '\0' && since(l, now) < LTE_SIM_S) {
                break;
            }
            const char *q1 = strchr(v, '"');
            if (q1 != NULL && q1[1] != '"' && q1[1] != '\0') {
                const int r = lte_cmd(l, "AT+QICSGP=1,3,\"\",\"\",\"\",0", NULL, NULL, 0, LTE_CMD_MS);
                if (r == -2 && since(l, now) < LTE_SIM_S) {
                    break;
                }
                if (r != -2) {
                    l->res.apn_reset = true;
                    (void)lte_cmd(l, "AT+CFUN=4", NULL, NULL, 0, LTE_CFUN_MS);   /* 비행 모드 → 다시 켜서 새 설정으로 붙기 */
                    /* AT+CFUN=1 은 다음 걸음에 (12/7 10차, 검수 WATCHDOG): 두 OK 를 다 잃으면 한 걸음이 15 + 15 s + 앞 명령 · 채움으로 IWDG 30 s 를 넘었음.
                     * 이 걸음 최악 = 명령 4 × 1 s + 15 s + 채움, 다음 걸음 15 s + 채움 */
                    l->cfun_due = true;
                    break;
                }
            }
            go(l, LTE_S_REG, now);
        } else if (since(l, now) >= LTE_SIM_S) {
            fail(l, LTE_R_NO_SIM);
            go(l, LTE_S_QPOWD, now);
        }
        break;

    case LTE_S_REG:
        if (lte_cmd(l, "AT+CEREG?", "+CEREG:", v, sizeof(v), LTE_CMD_MS) == 0) {
            const char *comma = strchr(v, ',');   /* "+CEREG: n,stat[,tac,ci,AcT[,cause_type,reject_cause]]" */
            if (comma != NULL) {
                l->res.reg = (uint8_t)atoi(comma + 1);
            }
            const char *f = v;
            for (int k = 0; k < 6 && f != NULL; k++) {
                f = strchr(f, ',');
                if (f != NULL) {
                    f++;
                }
            }
            if (f != NULL && atoi(f) > 0) {
                l->res.rej = (uint16_t)atoi(f);   /* 마지막 거절 사유를 남김 (등록되면 그대로 두어 지난 거절을 봄) */
            }
        }
        /* 2G(+CREG) 등록은 받지 않음 — LTE 만 씀 (12/3, lte_only) */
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
        if ((l->data_on || l->link_on) && (l->res.reg == 1u || l->res.reg == 5u)) {
            sync_start(l);                 /* 데이터 연결 열기는 대답 셈을 켜고 (12/7 6차) */
            l->act_tries = 0u;
            l->act_retry = l->act_sent = false;
            go(l, LTE_S_APN, now);
        } else {
            go(l, LTE_S_QPOWD, now);
        }
        break;

    case LTE_S_APN:
        /* 데이터 연결 열기 (12/7 6차): 앞서 보낸 명령이 다 대답한 뒤에만(셈 0 · 구분 명령 끝) 묻고 보냄 — 그래야 AT+QIACT? 의 OK 가
         * 이 물음 것이고 AT+QIACT=1 뒤 첫 끝 줄이 그 대답. 처음 열기는 보통 셈이 0 이라 예전과 같은 명령 차례 */
        l->act_reused = false;
        if (l->pdp_lost) {
            pdp_again(l, now);                  /* 여는 중 끊김 알림이 새로 옴 — 닫기부터 다시 (12/7 6차 2, 검수 둘째 pdpdeact) */
            break;
        }
        if (l->act_retry) {
            if (now - l->t_retry < LTE_ACT_PAUSE_S) {
                break;                          /* AT+QIACT=1 ERROR 뒤 쉬는 중 */
            }
            l->act_retry = false;
        }
        if ((l->act_sent && now - l->t_act >= act_limit(l)) || since(l, now) >= LTE_ACT_S) {
            data_end(l, LTE_D_ACT_FAIL, false, now);   /* 모듈이 대답을 안 함 · 끝내 못 엶 */
            break;
        }
        if (!sync_clear(l, now)) {
            break;                              /* 앞 명령이 아직 (오래 걸리는 명령 · 구분 명령 표시 줄을 잃음 · 꼬리) — 다음 걸음에 */
        }
        {
            const int a = ctx1(l, v, sizeof(v));
            if (l->pdp_lost) {
                pdp_again(l, now);
                break;
            }
            if (a == -1) {
                break;                          /* 대답 없음 — 셈에 들어감, 다음 걸음에 구분 명령 뒤 다시 물음 */
            }
            if (a == 1) {
                if (!l->deact_reopen) {
                    /* 이미 열려 있음 — MCU 만 다시 켜져 모듈은 켜진 채 (열린 연결에 AT+QIACT=1 을 보내면 ERROR, 11/30 17:37 실물) */
                    l->act_reused = true;
                    act_done(l, v, now);
                    break;
                }
                if (l->act_sent && l->deact_res == LTE_ANS_OK) {
                    act_done(l, v, now);        /* 옛 연결은 닫힘(OK 로 앎) — 보이는 것은 앞서 보낸 AT+QIACT=1 이 연 것 (그 대답 · 물음 줄을 잃음, 검수 F3) */
                    break;
                }
                if (l->deact_sends < 2u) {
                    deact_send(l, now);         /* 닫은 뒤에도 보임 (QIDEACT 가 못 닫음 · 닫았는지 모름) — 한 번 더 닫음 */
                    break;
                }
                /* 두 번 닫아도 보이면 예전처럼 그대로 씀 (못 쓰면 소켓 열기 실패 → 정해진 한도) */
                l->act_reused = true;
                act_done(l, v, now);
                break;
            }
            if (l->deact_reopen && l->deact_res == LTE_ANS_ERR && l->deact_sends < 2u) {
                deact_send(l, now);             /* QIDEACT 가 ERROR — 안 보여도(끊긴 연결을 안 보이는 모듈) 한 번 더 닫음 */
                break;
            }
        }
        /* 1번 설정을 그대로 엶 — 망 붙기 때 생긴 기본 연결을 씀 (APN 을 다시 쓰지 않음, lte.h 11/30) */
        send_only(l, "AT+QIACT=1");
        owe(l);
        l->act_at = l->owed_n;
        l->act_res = LTE_ANS_WAIT;
        l->act_ipq = false;
        if (!l->act_sent) {
            l->act_sent = true;
            l->t_act = now;
        }
        go(l, LTE_S_ACT_WAIT, now);
        break;

    case LTE_S_ACT_WAIT:
        /* AT+QIACT=1 은 셈이 0 일 때만 보냄 → 그 뒤 첫 끝 줄이 그 대답 (sync_eat 가 act_res 에, 12/7 6차).
         * 대답이 LTE_BAR_S 동안 없으면 구분 명령: 오래 걸리면 그 뒤에 대답이 오고, 대답 줄을 잃었으면 구분 명령이 끝날 때 LOST.
         * 대답은 구분 명령 묶음이 끝난 뒤에 믿음 — 끝날 때 표시 줄 · 끝 줄을 둘 다 잃었으면 '잃음'으로 내려감 (6차 2, 검수 F1).
         * OK 면 엶(AT+QIACT? 는 IP 를 읽으려고만). ERROR · 잃음이면 AT+QIACT? 가 판단 — 열려 있으면: 처음 열기는 이미 열린 연결(검수 S1),
         * 다시 열기는 잃음이면 이 명령이 연 것(바로 앞 물음엔 없었음) · ERROR 면 옛 연결일 수 있어 닫기부터. 안 열렸으면 처음 열기는 '연결 못 엶'(3) ·
         * 다시 여는 중은 쉬고 다시 */
        sync_poll(l, 0u);
        if (l->pdp_lost) {
            pdp_again(l, now);                  /* 여는 중 끊김 알림 — 이 AT+QIACT=1 은 못 믿음, 닫기부터 다시 (검수 둘째 pdpdeact) */
            break;
        }
        if (now - l->t_act >= act_limit(l)) {
            data_end(l, LTE_D_ACT_FAIL, false, now);
            break;
        }
        if (l->act_res == LTE_ANS_WAIT) {
            if (since(l, now) >= LTE_BAR_S) {
                bar_more(l, now);
            }
            break;
        }
        if (!sync_clear(l, now)) {
            break;                              /* 구분 명령이 아직 — 끝나야 대답을 믿음 */
        }
        if (l->pdp_lost) {
            pdp_again(l, now);                  /* 구분 명령을 기다리는 동안 읽은 끊김 알림 — act_done 이 지우기 전에 봄 (12/7 6차 검수 4 · 7) */
            break;
        }
        if (l->act_res == LTE_ANS_OK && l->act_ipq) {
            act_done(l, "", now);               /* IP 물음이 시간을 넘겼고 그 늦은 대답도 끝남 — IP 없이 엶 (다시 안 물음) */
            break;
        }
        {
            const int a = ctx1(l, v, sizeof(v));
            if (l->pdp_lost) {
                pdp_again(l, now);
                break;
            }
            if (a == -1) {
                /* 다음 걸음에 구분 명령 뒤 다시 물음. OK 였으면 늦은 물음 대답이 끝나길(셈) 기다렸다 엶 — 바로 열면 그 대답이 셈 밖에서
                 * 소켓 열기 대답으로 감 (ERROR 면 못 연 것으로 셈 · 6차 3, 검수 3차 모형 메모) */
                l->act_ipq = l->act_res == LTE_ANS_OK;
                break;
            }
            if (l->act_res == LTE_ANS_OK) {
                act_done(l, a == 1 ? v : "", now);
                break;
            }
            if (a == 1) {
                if (!l->deact_reopen) {
                    l->act_reused = true;       /* 처음 열기 — 이미 열려 있던 연결 (MCU 만 다시 켜짐 · 첫 물음 줄을 잃음) */
                    act_done(l, v, now);
                    break;
                }
                if (l->act_res == LTE_ANS_LOST && (l->deact_res == LTE_ANS_OK || l->deact_res == LTE_ANS_LOST)) {
                    /* 대답을 잃음 — QIDEACT 가 끝났고(ERROR 아님) 바로 앞 APN 물음엔 없던 연결이 보임 = 이 AT+QIACT=1 이 연 것 */
                    act_done(l, v, now);
                    break;
                }
                if (l->deact_sends < 2u) {
                    deact_send(l, now);         /* ERROR 였는데 보임 — 이 명령이 연 것이 아님, 닫혔는지 모르는 옛 연결 → 닫기부터 */
                    break;
                }
                l->act_reused = true;           /* 두 번 닫아도 — 예전처럼 그대로 씀 */
                act_done(l, v, now);
                break;
            }
        }
        /* 안 열림: 처음 열기는 ERROR 면 '연결 못 엶'(3) — 예전과 같음. 대답을 잃었으면(늦은 구분 명령이 내림 · 끝 줄을 잃음) 물음 정보 줄을 잃은 것과
         * '없음'이 같아 보여 한 번 물은 것으로는 못 정함 → 다시 여는 길처럼 쉬고 APN 에서 다시 물음 (보이면 이미 열린 것 · 안 보이면 AT+QIACT=1 다시 —
         * 열려 있으면 ERROR 뒤 물음이 봄, 12/7 7차 R1 A — 전엔 열린 연결을 두고 3 으로 끝남).
         * 다시 여는 중이면 망 쪽이 아직 정리 중일 수 있어 LTE_ACT_PAUSE_S 쉬고 APN 에서 다시 (LTE_ACT_RETRY_MAX · LTE_ACT_S 까지).
         * 닫기(QIDEACT)가 OK 로 확인 안 됐으면(ERROR · 잃음) 먼저 한 번 더 닫음 — 끊긴 연결이 AT+QIACT? 에 안 보이는 모듈에서 남은 연결 때문일 수 있음 */
        if ((!l->deact_reopen && l->act_res != LTE_ANS_LOST) || l->act_tries >= LTE_ACT_RETRY_MAX) {
            data_end(l, LTE_D_ACT_FAIL, false, now);
            break;
        }
        l->act_tries++;
        if (l->deact_reopen && l->deact_res != LTE_ANS_OK && l->deact_sends < 2u) {
            deact_send(l, now);
            break;
        }
        l->act_retry = true;
        l->t_retry = now;
        go(l, LTE_S_APN, now);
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
        if (l->deact_reopen) {
            /* pdpdeact 뒤 닫는 중 (12/7 6차): QIDEACT 뒤 구분 명령이 끝나면 QIDEACT 가 끝난 것
             * (그 대답은 deact_res: OK · ERROR · 잃음). 그 전엔 연결에 대해 아무것도 묻거나 믿지 않음. 닫혔는지는 APN 이 AT+QIACT? 로 봄.
             * deact_reopen 은 APN · ACT_WAIT 동안 켜 둠 (act_done · data_end 가 지움 — link_live) */
            sync_poll(l, 0u);
            if (l->bar_n == 0u) {
                if (l->pdp_lost) {
                    pdp_again(l, now);          /* QIDEACT 대답 뒤(· 그 대답을 잃음) 끊김 알림이 또 옴 — 닫기부터 다시 */
                } else {
                    go(l, LTE_S_APN, now);
                }
            } else if (now - l->t_deact >= LTE_DEACT_WAIT_S) {
                go(l, LTE_S_APN, now);          /* 모듈이 대답을 안 함 — APN 이 구분 명령을 이어 기다림 (LTE_ACT_S 뒤 '연결 못 엶') */
            } else {
                bar_more(l, now);               /* 표시 줄을 잃었을 수 있음 — LTE_BAR_S 마다 하나 더 */
            }
            break;
        }
        /* 데이터 시험 · 보고 연결을 끝내며 닫는 중: 대답(OK · ERROR)이 오거나 LTE_DEACT_S 뒤 끔 (못 닫아도 AT+QPOWD 가 닫음) */
        while (l->state == LTE_S_DEACT_WAIT && read_line(l)) {
            if (strcmp(l->line, "OK") == 0 || is_err(l->line)) {
                go(l, LTE_S_QPOWD, now);
            }
        }
        if (l->state == LTE_S_DEACT_WAIT && since(l, now) >= LTE_DEACT_S) {
            go(l, LTE_S_QPOWD, now);
        }
        break;

    case LTE_S_TLS_CFG: {
        while (read_line(l)) {
            /* 쉬는 동안 온 알림 — link_note 가 표시해 둠 */
        }
        if (l->pdp_lost) {
            pdp_again(l, now);                  /* 쉬는 중 · 닫는 중에 데이터 연결이 끊김 — 소켓만 다시 열면 또 실패 (2차 L1) */
            break;
        }
        if (since(l, now) < (uint32_t)l->open_fails * LTE_TLS_BACKOFF_S) {
            break;                              /* 못 열 때마다 조금씩 더 쉼 */
        }
        if (!l->sync_on) {                      /* 셈이 켜져 있으면 앞 걸음에 설정 · 닫기를 다 씀 — 구분 명령만 기다림 */
            if (!l->udp) {
                (void)lte_cmd(l, "AT+QSSLCFG=\"sslversion\",1,4", NULL, NULL, 0, LTE_CMD_MS);
                (void)lte_cmd(l, "AT+QSSLCFG=\"ciphersuite\",1,0XFFFF", NULL, NULL, 0, LTE_CMD_MS);
                /* 서버 인증서를 확인하지 않음 [시험용 — 실제 서버를 정하면 인증서를 넣고 1 로] */
                (void)lte_cmd(l, "AT+QSSLCFG=\"seclevel\",1,0", NULL, NULL, 0, LTE_CMD_MS);
                /* 호스트 이름을 실어 보냄(SNI) — 터널 · 가상 호스트는 이게 있어야 맞는 서버로 감 */
                (void)lte_cmd(l, "AT+QSSLCFG=\"sni\",1,1", NULL, NULL, 0, LTE_CMD_MS);
            }
            if (l->act_reused) {
                l->act_reused = false;            /* 지난번 소켓이 남아 있으면 열기가 ERROR — 한 번 닫고 엶 */
                sock_close(l);
            }
            if (l->udp) {
                /* 보낸 바이너리를 SEND OK 앞에 되돌려 주는 메아리를 끔 — 기본값이 문서에 없음 (12/7 검수 확인 못 한 것 2). 결과는 안 봄 */
                (void)lte_cmd(l, "AT+QISDE=0", NULL, NULL, 0, LTE_CMD_MS);
            }
            if (l->out_n > 0u || l->bar_tail > 0u || l->pr_n > 0u) {
                /* 대답을 못 받은 명령이 있음 (설정 · 닫기가 시간을 넘김) — 그 늦은 ERROR 를 열기 실패로 안 보게 구분 명령 뒤에 엶 (12/7 7차 P1).
                 * 꼬리(아직일 수 있는 구분 명령)가 남아도: 셈 밖에선 표시 줄을 잃은 꼬리 OK 가 설정 명령 대답으로 가고 out_n 을 줄여(0) 늦은 대답을
                 * 못 셈 → 그 늦은 ERROR 가 열기 실패로 셈 (8차 검수 TAIL_OUTN). 셈 안에선 꼬리 동안 온 셈 밖 끝 줄은 꼬리 것으로 먹음.
                 * 셈이 0 이어도 구분 명령을 꼭 보냄 (sync_clear 는 셈 0 이면 안 보냄 — 꼬리는 안 기다리므로).
                 * 채움 몫이 남아도 (9차): 그 표시 줄이 보내기가 끝났음을 알려 줌 — 몫을 둔 채 새 보내기를 하면 새 본문이 앞 보내기로 갈 수 있음 */
                sync_start(l);
                bar_more(l, now);
            }
        }
        if (l->sync_on) {
            if (!sync_clear(l, now)) {
                if (since(l, now) >= (uint32_t)l->open_fails * LTE_TLS_BACKOFF_S + LTE_TLS_S) {
                    sync_stop(l);               /* 모듈이 대답을 안 함 — 못 연 것 하나로 */
                    l->res.link_err = 2u;
                    link_retry(l, now);
                }
                break;
            }
            sync_stop(l);
        }
        char cmd[LTE_LINK_HOST_MAX + 48u];
        if (l->udp) {
            /* UDP 소켓: 연결 1 · 소켓 0 · 내 포트는 모듈이 고름(0) · 버퍼 방식(0). 맺는 과정이 없어 망으로 나가는 것은 이름 풀이(DNS)뿐 */
            snprintf(cmd, sizeof(cmd), "AT+QIOPEN=1,0,\"UDP\",\"%s\",%u,0,0", l->udp_host, (unsigned)l->udp_port);
        } else {
            snprintf(cmd, sizeof(cmd), "AT+QSSLOPEN=1,1,0,\"%s\",443,0", l->host);
        }
        if (l->pdp_lost) {
            pdp_again(l, now);                  /* 설정 명령(QSSLCFG · QISDE)을 기다리는 사이 끊김 알림이 옴 (2차 L1) */
            break;
        }
        l->rx_pending = l->closed = false;
        inflight_reset(l);
        send_only(l, cmd);
        go(l, LTE_S_TLS_WAIT, now);
        break;
    }

    case LTE_S_TLS_WAIT:
        /* OK 뒤에 URC: +QSSLOPEN: 0,<err> (0 = 열림) — UDP 길은 +QIOPEN: 0,<err> */
        while (l->state == LTE_S_TLS_WAIT && read_line(l)) {
            if (strncmp(l->line, l->udp ? "+QIOPEN:" : "+QSSLOPEN:", l->udp ? 8u : 10u) == 0) {
                const char *comma = strchr(l->line, ',');
                const unsigned err = comma != NULL ? (unsigned)atoi(comma + 1) : 1u;
                if (err == 0u && l->pdp_lost) {
                    break;                      /* 열림 결과보다 끊김 알림이 먼저 옴 — 연 것으로 안 치고 아래에서 못 연 것 하나로 셈 (3차 L2) */
                } else if (err == 0u) {
                    /* 여기서 open_fails 를 안 지움: TLS 는 열리는데 서버가 대답을 안 하면(멈춘 수신기 · 터널 앞단만 삶)
                     * 쉼 · 한도 없이 끝없이 다시 열던 것 (12/3 검수 5번) — 200 대답(link_status)에서 지움 */
                    l->was_up = true;
                    l->res.data = LTE_D_LINK_UP;
                    l->res.link_err = 0;
                    l->res.link_reopens = (uint8_t)(l->link_reopens > 255u ? 255u : l->link_reopens);
                    l->res.secs = (uint16_t)((now - l->t_start) > 65535u ? 65535u : (now - l->t_start));
                    l->link_evt = true;
                    go(l, LTE_S_LINK, now);
                } else {
                    l->res.link_err = (uint16_t)(err > 65535u ? 65535u : err);
                    link_retry(l, now);
                }
            } else if (is_err(l->line)) {
                l->res.link_err = 1u;
                link_retry(l, now);
            }
        }
        if (l->state == LTE_S_TLS_WAIT && l->pdp_lost) {
            /* 여는 중에 데이터 연결이 끊김 (열기 명령의 OK 뒤 · 결과 알림 전 — Quectel 에서 흔한 차례). 못 연 것 하나로 셈:
             * 전엔 pdp_reopen 을 바로 불러 안 셌음 → 열 때마다 끊기면 끝없이 되풀이 (12/7 3차 L2) */
            pdp_again(l, now);
            break;
        }
        if (l->state == LTE_S_TLS_WAIT && since(l, now) >= (l->udp ? LTE_UDP_OPEN_S : LTE_TLS_S)) {
            l->res.link_err = 2u;
            link_retry(l, now);
        }
        break;

    case LTE_S_LINK:
        while (read_line(l)) {
            /* 알림 · 대답은 link_note 가 표시해 둠 */
        }
        if (l->pdp_lost) {
            pdp_reopen(l, now);                 /* 데이터 연결이 끊김 → 소켓 · 연결을 닫고 연결부터 다시 */
            break;
        }
        /* 끊김 알림이 같이 왔어도 이미 받아 둔 대답은 먼저 읽음. HTTPS 는 3번, UDP 는 조각 8개 + 1번까지 (3차 L3) —
         * 단 이 걸음에서 읽기에 LTE_UDP_RD_MS 를 썼으면 새 읽기는 다음 걸음에 (모듈이 늦게 대답해도 워치독 안에) */
        {
            const uint32_t t0 = l->io.ms(l->io.ctx);
            const unsigned rd_max = l->udp ? LTE_UDP_RD_MAX : 3u;
            for (unsigned i = 0; i < rd_max && l->rx_pending && (!l->udp || (uint32_t)(l->io.ms(l->io.ctx) - t0) < LTE_UDP_RD_MS); i++) {
                link_recv(l);
            }
        }
        /* 조각 일부가 끝내 안 옴 — 받은 것만으로 셈하고 다음 패킷 (빠진 줄은 원격 갱신이 다시 달라고 함).
         * 모듈에 안 읽은 것이 남았으면(rx_pending) 2 s 뒤에도 더 기다림 — 다만 LTE_UDP_PART_MORE_S 까지: 모듈이 QIRD 에 대답을 안 해
         * rx_pending 이 계속 켜져도 끝나게 (조각이 오면 8 s 대답 없음 판정은 안 함). 전엔 한 걸음만 더 기다려 조각이 모듈에 남은 채 셈했음 (3차 L3) */
        if (l->udp && l->udp_tag_ok && !l->udp_replied && l->udp_parts != 0u) {
            const uint32_t w = now - l->udp_t_part;
            if (w >= LTE_UDP_PART_WAIT_S + LTE_UDP_PART_MORE_S || (w >= LTE_UDP_PART_WAIT_S && !l->rx_pending)) {
                udp_reply_done(l);
            }
        }
        if (!l->closed && l->http_bad_run >= LTE_LINK_HTTP_BAD_MAX) {
            l->res.link_err = l->link_last_http;
            link_end(l, LTE_D_HTTP_FAIL, now);
            break;
        }
        if (!l->closed && l->tx_len > l->tx_sent && l->awaiting < (l->udp ? 1u : 2u) && l->pr_n == 0u) {   /* UDP 는 대답을 받고 다음 패킷.
                                                                                                          * 채움 몫이 있으면 안 보냄 (TLS_CFG 가 지움 — 9차) */
            if (link_send(l) != 0) {
                l->closed = true;               /* 보낼 줄은 그대로 — 다시 연 뒤 보냄 (두 번 가면 서버가 걸러 냄) */
            }
        }
        if (!l->closed && l->awaiting > 0u && !(l->udp && l->udp_parts != 0u) &&
            now - l->t_sent >= (l->udp ? LTE_UDP_REPLY_S : LTE_LINK_REPLY_S)) {
            l->closed = true;                   /* 대답이 없음 — 죽은 연결로 봄 (UDP 는 조각이 하나라도 왔으면 위 2 s 기다림이 셈) */
        }
        if (l->pdp_lost) {
            pdp_again(l, now);                  /* 보내는 중(QISEND · QSSLSEND 대답 기다림)에 끊김 알림 — 보내기 실패로 안 셈 (2차 L1) */
            break;
        }
        if (l->closed) {
            l->closed = false;
            /* 보낼 줄 · 대답 기다리는 줄이 남은 채 끊김 = 실패로 셈 → 쉬었다 다시, 잇달아 LTE_LINK_RETRY_MAX 번이면 끔.
             * 다 답한 뒤 서버가 닫은 것은 안 셈 (12/3 검수 5번) */
            const bool unfinished = l->awaiting > 0u || l->tx_len > l->tx_sent;
            inflight_reset(l);                  /* 대답 못 받은 줄도 다시 연 뒤 다시 보냄 (두 번 가면 수신기가 걸러 냄) */
            if (unfinished) {
                l->res.link_err = (l->udp && !l->udp_heard) ? 3u : 2u;   /* 3 = UDP 대답을 이번 연결에서 한 번도 못 받음 (키 · 주소 의심) */
                link_retry(l, now);             /* 한도면 '연결 끊김'(9)으로 끔 */
                break;
            }
            l->link_reopens++;
            sock_close(l);
            go(l, LTE_S_TLS_CFG, now);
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
    if (r->data == LTE_D_NONE) {                /* 데이터 안 함: 망 거절 사유 2 · 표시(비트 0 APN 비움 · 비트 1 LTE 만으로 바꿈) */
        out[8] = (uint8_t)(r->rej >> 8);
        out[9] = (uint8_t)r->rej;
        out[10] = (uint8_t)((r->apn_reset ? 1u : 0u) | (r->mode_set ? 2u : 0u));   /* 비트 1 = 망 검색을 LTE 만으로 바꿔 씀 (12/3) */
        return LTE_RESULT_LEN;
    }
    if (r->data >= LTE_D_LINK_UP) {             /* 보고 연결: 오류 번호 2 · 다시 연 횟수 */
        out[8] = (uint8_t)(r->link_err >> 8);
        out[9] = (uint8_t)r->link_err;
        out[10] = r->link_reopens;
        return LTE_RESULT_LEN;
    }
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
    case LTE_D_LINK_UP:  return "보고 연결 열림";
    case LTE_D_TLS_FAIL: return "TLS 못 엶";
    case LTE_D_LINK_LOST: return "연결 끊김";
    case LTE_D_HTTP_FAIL: return "서버가 거절";
    case LTE_D_LINK_STOP: return "보고 연결 닫음";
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
    case LTE_R_NO_LTE_ONLY: return "LTE 만 설정 못 함";
    default:             return "모름";
    }
}
