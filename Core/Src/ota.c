#include "ota.h"

#include <string.h>

uint16_t ota_crc16(const uint8_t *d, size_t n)
{
    uint16_t c = 0xFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint16_t)((uint16_t)d[i] << 8);
        for (int b = 0; b < 8; b++) {
            c = (c & 0x8000u) != 0u ? (uint16_t)((c << 1) ^ 0x1021u) : (uint16_t)(c << 1);
        }
    }
    return c;
}

static int hexv(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* hex 글자 2n 개 → n 바이트. 글자가 모자라거나 hex 가 아니면 false */
static bool unhex(const char *s, uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        const int a = hexv(s[2u * i]);
        if (a < 0) return false;
        const int b = hexv(s[2u * i + 1u]);
        if (b < 0) return false;
        out[i] = (uint8_t)(a << 4 | b);
    }
    return true;
}

static bool has(const ota_t *o, uint16_t i) { return (o->map[i >> 3] & (1u << (i & 7u))) != 0u; }
static void mark(ota_t *o, uint16_t i) { o->map[i >> 3] |= (uint8_t)(1u << (i & 7u)); }

static void fail(ota_t *o, ota_err_t e)
{
    o->state = OTA_FAILED;
    o->err = e;
    o->req_out = false;
}

void ota_init(ota_t *o, const ota_ops_t *ops, uint8_t board, uint32_t run_ver)
{
    memset(o, 0, sizeof(*o));
    o->ops = ops;
    o->board = board;
    o->run_ver = run_ver;
}

bool ota_active(const ota_t *o)
{
    return o->state == OTA_ERASE || o->state == OTA_FETCH || o->state == OTA_VERIFY;
}

ota_err_t ota_begin(ota_t *o, uint32_t ver, uint32_t size, uint8_t board, uint32_t now_s)
{
    if (ota_active(o) || o->state == OTA_READY) {
        return o->ver == ver && o->size == size ? OTA_E_NONE : OTA_E_BUSY;   /* 같은 것을 또 알림 → 그대로 이어감 */
    }
    if (o->ops == NULL) {
        return OTA_E_FLASH;
    }
    if (board != o->board) {
        return OTA_E_BOARD;
    }
    if (ver <= o->run_ver) {
        return OTA_E_VERSION;           /* 판 번호 = 빌드 시각이라 새 판일수록 큼. 서명된 옛 판으로 되돌리기도 막음 (12/1 검수) */
    }
    if (o->refuse_ver != 0u && ver == o->refuse_ver) {
        return OTA_E_ROLLED;            /* 방금 되돌린 판: 또 받으면 0.4 MB 받고 바꾸고 또 되돌림 (12/1 검수 c-9) */
    }
    if (size <= OTA_TRAILER_LEN || size > OTA_MAX_SIZE || size % OTA_LINE_BYTES != 0u) {
        return OTA_E_SIZE;
    }
    const ota_ops_t *ops = o->ops;
    const uint8_t bd = o->board;
    const uint32_t rv = o->run_ver;
    const uint32_t refuse = o->refuse_ver;
    ota_init(o, ops, bd, rv);
    o->refuse_ver = refuse;
    o->ver = ver;
    o->size = size;
    o->lines = (uint16_t)(size / OTA_LINE_BYTES);
    o->state = OTA_ERASE;
    o->t_prog = now_s;
    o->t_begin = now_s;
    return OTA_E_NONE;
}

void ota_refuse(ota_t *o, uint32_t ver)
{
    o->refuse_ver = ver;
}

ota_trial_t ota_trial_check(uint32_t up_s, bool sent)
{
    if (sent && up_s >= OTA_CONFIRM_S) {
        return OTA_TRIAL_CONFIRM;
    }
    return up_s >= OTA_TRIAL_MAX_S ? OTA_TRIAL_RESET : OTA_TRIAL_WAIT;
}

void ota_abort(ota_t *o, ota_err_t why)
{
    if (ota_active(o) || o->state == OTA_READY) {
        fail(o, why);
    }
}

/* 다 받은 뒤: 꼬리가 알린 것과 맞나 */
static bool meta_ok(ota_t *o, uint8_t meta[OTA_META_LEN])
{
    if (o->ops->read(o->ops->ctx, o->size - OTA_TRAILER_LEN, meta, OTA_META_LEN) != 0) {
        fail(o, OTA_E_FLASH);
        return false;
    }
    const uint32_t ver = (uint32_t)meta[4] << 24 | (uint32_t)meta[5] << 16 | (uint32_t)meta[6] << 8 | meta[7];
    const uint32_t bin = (uint32_t)meta[8] << 24 | (uint32_t)meta[9] << 16 | (uint32_t)meta[10] << 8 | meta[11];
    if (memcmp(meta, "GMOT", 4) != 0 || ver != o->ver || bin != o->size - OTA_TRAILER_LEN || meta[12] != o->board ||
        meta[13] != OTA_FMT) {
        fail(o, OTA_E_META);
        return false;
    }
    return true;
}

void ota_step(ota_t *o, uint32_t now_s)
{
    if (ota_active(o) && now_s - o->t_begin >= OTA_TOTAL_S) {
        fail(o, OTA_E_STALL);
        return;
    }
    if (o->state == OTA_ERASE) {
        const uint32_t n = o->size - o->pos < OTA_ERASE_STEP ? o->size - o->pos : OTA_ERASE_STEP;
        if (o->ops->erase(o->ops->ctx, o->pos, n) != 0) {
            fail(o, OTA_E_FLASH);
            return;
        }
        o->pos += n;
        o->t_prog = now_s;
        if (o->pos >= o->size) {
            o->pos = 0;
            o->state = OTA_FETCH;
        }
    } else if (o->state == OTA_FETCH) {
        if (o->got >= o->lines) {
            uint8_t meta[OTA_META_LEN];
            if (!meta_ok(o, meta)) {
                return;
            }
            sha256_init(&o->sha);
            o->pos = 0;
            o->state = OTA_VERIFY;
            o->req_out = false;
        } else if (now_s - o->t_prog >= OTA_STALL_S) {
            fail(o, OTA_E_STALL);
        }
    } else if (o->state == OTA_VERIFY) {
        /* 플래시에 쓰인 것을 다시 읽어 해시 (받은 줄이 아니라 실제로 돌 것을 검사) — bin 다음에 설명 16 B 까지 */
        const uint32_t end = o->size - OTA_SIG_LEN;
        uint8_t b[256];
        uint32_t left = OTA_HASH_STEP;
        while (left > 0u && o->pos < end) {
            const uint32_t n = end - o->pos < sizeof(b) ? end - o->pos : (uint32_t)sizeof(b);
            if (o->ops->read(o->ops->ctx, o->pos, b, n) != 0) {
                fail(o, OTA_E_FLASH);
                return;
            }
            sha256_update(&o->sha, b, n);
            o->pos += n;
            left -= n < left ? n : left;
        }
        if (o->pos >= end) {
            uint8_t hash[32], sig[OTA_SIG_LEN];
            sha256_final(&o->sha, hash);
            if (o->ops->read(o->ops->ctx, end, sig, OTA_SIG_LEN) != 0) {
                fail(o, OTA_E_FLASH);
            } else if (o->ops->verify == NULL || o->ops->verify(o->ops->ctx, hash, sig) != 0) {
                fail(o, OTA_E_SIG);
            } else {
                o->state = OTA_READY;
            }
        }
    }
}

bool ota_want(ota_t *o, uint16_t *idx, uint8_t *n, uint32_t now_s)
{
    if (o->state != OTA_FETCH || o->got >= o->lines) {
        return false;
    }
    if (o->req_out) {
        bool all = true;
        for (uint16_t i = 0; i < o->req_n && all; i++) {
            all = has(o, (uint16_t)(o->req_idx + i));
        }
        /* 달라고 한 마지막 줄이 왔으면 대답은 끝남 → 중간에 빠진 줄이 있어도 바로 다시 달라고 함
         * (대답이 1500 B 씩 끊겨 읽히며 줄 하나가 깨지는 일이 잦아 8 s 를 묶음마다 헛기다렸음 — 12/1 검수) */
        const bool last = has(o, (uint16_t)(o->req_idx + o->req_n - 1u));
        if (!all && !last && now_s - o->t_req < OTA_REQ_S) {
            return false;                   /* 아직 오는 중 */
        }
        o->req_out = false;
    }
    while (o->scan < o->lines && has(o, o->scan)) {
        o->scan++;
    }
    if (o->scan >= o->lines) {
        return false;
    }
    uint8_t k = 1;
    while (k < OTA_REQ_LINES && o->scan + k < o->lines && !has(o, (uint16_t)(o->scan + k))) {
        k++;
    }
    o->req_idx = o->scan;
    o->req_n = k;
    o->req_out = true;
    o->t_req = now_s;
    o->reqs++;
    *idx = o->scan;
    *n = k;
    return true;
}

bool ota_line(ota_t *o, const char *line, uint32_t now_s)
{
    /* F,iiii,<96 hex>,cccc = 108 글자 */
    if (o->state != OTA_FETCH || line[0] != 'F' || line[1] != ',') {
        return false;
    }
    if (strlen(line) != 2u + 4u + 1u + 2u * OTA_LINE_BYTES + 1u + 4u || line[6] != ',' || line[7u + 2u * OTA_LINE_BYTES] != ',') {
        o->bad_lines++;
        return false;
    }
    uint8_t b[2u + OTA_LINE_BYTES], c[2];
    if (!unhex(line + 2, b, 2) || !unhex(line + 7, b + 2, OTA_LINE_BYTES) || !unhex(line + 8u + 2u * OTA_LINE_BYTES, c, 2) ||
        ota_crc16(b, sizeof(b)) != (uint16_t)(c[0] << 8 | c[1])) {
        o->bad_lines++;
        return false;
    }
    const uint16_t idx = (uint16_t)(b[0] << 8 | b[1]);
    if (idx >= o->lines) {
        o->bad_lines++;
        return false;
    }
    if (has(o, idx)) {
        o->dup_lines++;
        return false;
    }
    if (o->ops->write(o->ops->ctx, (uint32_t)idx * OTA_LINE_BYTES, b + 2, OTA_LINE_BYTES) != 0) {
        fail(o, OTA_E_FLASH);
        return false;
    }
    mark(o, idx);
    o->got++;
    o->t_prog = now_s;
    return true;
}

uint8_t ota_progress(const ota_t *o)
{
    if (o->state == OTA_READY) {
        return 100u;
    }
    if (o->lines == 0u) {
        return 0u;
    }
    return (uint8_t)((uint32_t)o->got * 100u / o->lines);
}

bool ota_activate(ota_t *o)
{
    if (o->state != OTA_READY || o->ops->activate == NULL) {
        return false;
    }
    if (o->ops->activate(o->ops->ctx) != 0) {
        return false;
    }
    o->state = OTA_IDLE;                    /* 보드에선 여기 안 옴 (다시 켜짐) — 맥 시험에선 넘겨줬다고 보고 쉼 */
    return true;
}

const char *ota_err_name(ota_err_t e)
{
    switch (e) {
    case OTA_E_NONE: return "없음";
    case OTA_E_SIZE: return "길이 틀림";
    case OTA_E_BOARD: return "다른 보드용";
    case OTA_E_VERSION: return "지금 판과 같거나 옛 판";
    case OTA_E_BUSY: return "받는 중";
    case OTA_E_FLASH: return "플래시 오류";
    case OTA_E_META: return "꼬리가 다름";
    case OTA_E_SIG: return "서명 틀림";
    case OTA_E_STALL: return "줄이 안 옴 · 시간 넘김";
    case OTA_E_ABORT: return "그만둠";
    case OTA_E_ROLLED: return "방금 되돌린 판";
    default: return "?";
    }
}
