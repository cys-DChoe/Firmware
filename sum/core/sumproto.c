#include <string.h>
#include "sumproto.h"
#include "sumrec.h"

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

void sumproto_status(const sumstatus_t *s, uint8_t out[SUMPROTO_STATUS_LEN])
{
    memset(out, 0, SUMPROTO_STATUS_LEN);
    out[0] = SUMPROTO_VERSION;
    out[1] = SUMREC_FORMAT;
    out[2] = (uint8_t)s->fw_version;
    out[3] = (uint8_t)(s->fw_version >> 8);
    memcpy(out + 4, s->device_id, 8);
    wr32(out + 12, s->log_id);
    wr32(out + 16, s->device_time);
    wr32(out + 20, s->oldest_seq);
    wr32(out + 24, s->next_seq);
    wr32(out + 28, s->ack_next);
    out[32] = (uint8_t)s->batt_mv;
    out[33] = (uint8_t)(s->batt_mv >> 8);
    out[34] = (uint8_t)((s->time_unset ? 1u : 0u) | (s->sending ? 2u : 0u));
}

bool sumproto_parse(const uint8_t *in, uint32_t len, sumcmd_t *out)
{
    if (len == 0u) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->op = (sumcmd_op_t)in[0];
    switch (in[0]) {
    case SUMCMD_SET_TIME:
    case SUMCMD_ACK:
        if (len != 5u) {
            return false;
        }
        out->a = rd32(in + 1);
        return true;
    case SUMCMD_RANGE:
        if (len != 9u) {
            return false;
        }
        out->a = rd32(in + 1);
        out->b = rd32(in + 5);
        return out->b > 0u && out->b <= SUMPROTO_RANGE_MAX;
    case SUMCMD_BEEP:
        if (len != 2u) {
            return false;
        }
        out->a = in[1];
        return out->a >= 1u && out->a <= 10u;
    case SUMCMD_STOP:
        return len == 1u;
    default:
        return false;
    }
}

uint32_t sumproto_recs_per_chunk(uint32_t mtu)
{
    if (mtu < 23u) {
        mtu = 23u;
    }
    return (mtu - 3u - SUMPROTO_CHUNK_HDR) / SUMREC_SIZE;   /* MTU 23 → 2건, 247 → 30건 */
}

bool sumproto_clip_range(uint32_t oldest, uint32_t next, uint32_t *first, uint32_t *count)
{
    uint32_t f = *first, end = *first + *count;
    if (end < f) {
        end = UINT32_MAX;   /* 넘침 */
    }
    if (f < oldest) {
        f = oldest;
    }
    if (end > next) {
        end = next;
    }
    if (f >= end) {
        return false;
    }
    *first = f;
    *count = end - f;
    return true;
}

void sumproto_chunk_hdr(uint32_t first_seq, uint8_t out[SUMPROTO_CHUNK_HDR]) { wr32(out, first_seq); }
