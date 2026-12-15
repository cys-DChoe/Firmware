#include <string.h>
#include "sumlog.h"

#define HDR_MAGIC0 'S'
#define HDR_MAGIC1 'L'
#define HDR_VER    1u

uint16_t sumlog_crc16(const uint8_t *p, uint32_t n)
{
    uint16_t c = 0xFFFFu;   /* CRC-16/CCITT-FALSE */
    for (uint32_t i = 0; i < n; i++) {
        c ^= (uint16_t)(p[i] << 8);
        for (int b = 0; b < 8; b++) {
            c = (c & 0x8000u) ? (uint16_t)((c << 1) ^ 0x1021u) : (uint16_t)(c << 1);
        }
    }
    return c;
}

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t sec_addr(const sumlog_t *l, uint32_t sec) { return l->base + (1u + sec) * SUMLOG_SECTOR; }

/* 페이지 경계를 넘으면 나눠 씀 */
static sumlog_err_t prog(const sumlog_t *l, uint32_t addr, const uint8_t *buf, uint32_t n)
{
    while (n > 0u) {
        uint32_t room = W25Q_PAGE - (addr % W25Q_PAGE);
        uint32_t k = n < room ? n : room;
        if (w25q_program(l->dev, addr, buf, k) != W25Q_OK) {
            return SUMLOG_E_FLASH;
        }
        addr += k;
        buf += k;
        n -= k;
    }
    return SUMLOG_OK;
}

static bool read_hdr(const sumlog_t *l, uint32_t sec, uint32_t *log_id, uint32_t *first)
{
    uint8_t h[SUMLOG_HDR];
    if (w25q_read(l->dev, sec_addr(l, sec), h, sizeof(h)) != W25Q_OK) {
        return false;
    }
    if (h[0] != HDR_MAGIC0 || h[1] != HDR_MAGIC1 || h[2] != HDR_VER) {
        return false;
    }
    if ((uint16_t)(h[12] | h[13] << 8) != sumlog_crc16(h, 12)) {
        return false;
    }
    *log_id = rd32(h + 4);
    *first = rd32(h + 8);
    return true;
}

/* 섹터를 지우고 머리를 씀 */
static sumlog_err_t start_sector(sumlog_t *l, uint32_t sec, uint32_t first)
{
    if (w25q_erase_sector(l->dev, sec_addr(l, sec)) != W25Q_OK) {
        return SUMLOG_E_FLASH;
    }
    uint8_t h[SUMLOG_HDR];
    memset(h, 0xFF, sizeof(h));
    h[0] = HDR_MAGIC0;
    h[1] = HDR_MAGIC1;
    h[2] = HDR_VER;
    wr32(h + 4, l->log_id);
    wr32(h + 8, first);
    const uint16_t c = sumlog_crc16(h, 12);
    h[12] = (uint8_t)c;
    h[13] = (uint8_t)(c >> 8);
    sumlog_err_t e = prog(l, sec_addr(l, sec), h, sizeof(h));
    if (e != SUMLOG_OK) {
        return e;
    }
    l->head_sec = sec;
    l->head_first = first;
    l->head_used = 0;
    l->next_seq = first;
    return SUMLOG_OK;
}

static void set_oldest(sumlog_t *l)
{
    /* 쓰는 섹터 다음 섹터부터가 가장 오래된 것. 그 섹터가 우리 기록이면 그 첫 번호, 아니면 아직 한 바퀴 안 돈 것 */
    uint32_t id, first;
    l->oldest_seq = l->head_first;
    for (uint32_t k = 1; k < l->sectors; k++) {
        const uint32_t s = (l->head_sec + k) % l->sectors;
        if (read_hdr(l, s, &id, &first) && id == l->log_id && first < l->head_first) {
            l->oldest_seq = first;
            return;
        }
    }
}

static sumlog_err_t load_meta(sumlog_t *l)
{
    l->ack_next = 0;
    l->meta_used = 0;
    uint8_t b[8];
    for (uint32_t i = 0; i < SUMLOG_META_SLOTS; i++) {
        if (w25q_read(l->dev, l->base + i * 8u, b, 8) != W25Q_OK) {
            return SUMLOG_E_FLASH;
        }
        const uint32_t v = rd32(b), inv = rd32(b + 4);
        if (v == 0xFFFFFFFFu && inv == 0xFFFFFFFFu) {
            break;
        }
        l->meta_used = i + 1u;
        if (v == (inv ^ 0xFFFFFFFFu)) {
            l->ack_next = v;   /* 쓰다 끊긴 칸은 건너뜀 */
        }
    }
    return SUMLOG_OK;
}

sumlog_err_t sumlog_check_id(const spi_dev_t *dev, uint32_t jedec)
{
    const w25q_err_t e = w25q_init(dev);   /* 깨우기 + ID 읽기 (W25Q ID 와 비교) */
    if (jedec == 0u || (jedec == W25Q_JEDEC && e == W25Q_OK)) {
        return e == W25Q_E_BUS ? SUMLOG_E_FLASH : SUMLOG_OK;
    }
    const uint8_t c = 0x9Fu;
    uint8_t id[3] = {0};
    if (dev->xfer(dev->ctx, &c, 1, id, 3) != 0) {
        return SUMLOG_E_FLASH;
    }
    return ((uint32_t)id[0] << 16 | (uint32_t)id[1] << 8 | id[2]) == jedec ? SUMLOG_OK : SUMLOG_E_ID;
}

sumlog_err_t sumlog_format(sumlog_t *l, uint32_t new_log_id)
{
    for (uint32_t s = 0; s < l->sectors; s++) {
        if (w25q_erase_sector(l->dev, sec_addr(l, s)) != W25Q_OK) {
            return SUMLOG_E_FLASH;
        }
    }
    if (w25q_erase_sector(l->dev, l->base) != W25Q_OK) {
        return SUMLOG_E_FLASH;
    }
    l->log_id = new_log_id;
    l->ack_next = 0;
    l->meta_used = 0;
    l->oldest_seq = 0;
    return start_sector(l, 0, 0);
}

sumlog_err_t sumlog_mount(sumlog_t *l, const spi_dev_t *dev, uint32_t base, uint32_t sectors, uint32_t new_log_id)
{
    if (base % SUMLOG_SECTOR != 0u || sectors < 2u) {
        return SUMLOG_E_ARG;
    }
    memset(l, 0, sizeof(*l));
    l->dev = dev;
    l->base = base;
    l->sectors = sectors;

    /* 1) 머리가 올바른 섹터 중 첫 번호가 가장 큰 것 = 쓰는 중인 섹터. log_id 는 그 섹터 것 */
    bool found = false;
    uint32_t best_first = 0, best_sec = 0, best_id = 0;
    for (uint32_t s = 0; s < sectors; s++) {
        uint32_t id, first;
        if (read_hdr(l, s, &id, &first) && (!found || first > best_first)) {
            found = true;
            best_first = first;
            best_sec = s;
            best_id = id;
        }
    }
    if (!found) {
        return sumlog_format(l, new_log_id);
    }
    l->log_id = best_id;
    l->head_sec = best_sec;
    l->head_first = best_first;

    /* 2) 그 섹터 안에서 다 FFh 인 첫 칸 = 다음 칸 (쓰다 끊긴 칸은 FFh 가 아니므로 건너뜀) */
    const uint32_t a0 = sec_addr(l, best_sec) + SUMLOG_HDR;
    uint8_t b[SUMREC_SIZE];
    uint32_t used = SUMLOG_PER_SECTOR;
    for (uint32_t i = 0; i < SUMLOG_PER_SECTOR; i++) {
        if (w25q_read(dev, a0 + i * SUMREC_SIZE, b, SUMREC_SIZE) != W25Q_OK) {
            return SUMLOG_E_FLASH;
        }
        if (sumrec_is_erased(b)) {
            used = i;
            break;
        }
    }
    l->head_used = used;
    l->next_seq = best_first + used;
    set_oldest(l);
    sumlog_err_t e = load_meta(l);
    if (e != SUMLOG_OK) {
        return e;
    }
    if (l->ack_next > l->next_seq) {
        l->ack_next = l->next_seq;   /* 이상한 값이면 지금까지로 */
    }
    return SUMLOG_OK;
}

sumlog_err_t sumlog_append(sumlog_t *l, const uint8_t *recs, uint32_t n, uint32_t *seq_out)
{
    if (n == 0u) {
        return SUMLOG_E_ARG;
    }
    if (seq_out != NULL) {
        *seq_out = l->next_seq;
    }
    while (n > 0u) {
        if (l->head_used >= SUMLOG_PER_SECTOR) {
            const uint32_t s = (l->head_sec + 1u) % l->sectors;
            sumlog_err_t e = start_sector(l, s, l->head_first + SUMLOG_PER_SECTOR);
            if (e != SUMLOG_OK) {
                return e;
            }
            set_oldest(l);
        }
        uint32_t room = SUMLOG_PER_SECTOR - l->head_used;
        uint32_t k = n < room ? n : room;
        const uint32_t addr = sec_addr(l, l->head_sec) + SUMLOG_HDR + l->head_used * SUMREC_SIZE;
        /* 쓰기가 실패해도 그 칸들은 버린 것으로 치고 번호는 넘어감(다음 쓰기가 같은 자리에 겹쳐 쓰지 않게) */
        l->head_used += k;
        l->next_seq += k;
        if (prog(l, addr, recs, k * SUMREC_SIZE) != SUMLOG_OK) {
            return SUMLOG_E_FLASH;
        }
        recs += k * SUMREC_SIZE;
        n -= k;
    }
    return SUMLOG_OK;
}

sumlog_err_t sumlog_read(const sumlog_t *l, uint32_t seq, uint32_t n, uint8_t *out)
{
    for (uint32_t i = 0; i < n; i++, seq++, out += SUMREC_SIZE) {
        sumrec_fill_invalid(out);
        if (seq < l->oldest_seq || seq >= l->next_seq) {
            continue;
        }
        /* seq 가 들어 있는 섹터: 쓰는 섹터에서 거꾸로 센 섹터 수 */
        uint32_t first = l->head_first;
        uint32_t sec = l->head_sec;
        if (seq < l->head_first) {
            const uint32_t back = (l->head_first - seq + SUMLOG_PER_SECTOR - 1u) / SUMLOG_PER_SECTOR;
            first = l->head_first - back * SUMLOG_PER_SECTOR;
            sec = (l->head_sec + l->sectors - (back % l->sectors)) % l->sectors;
        }
        uint32_t id, hfirst;
        if (!read_hdr(l, sec, &id, &hfirst) || id != l->log_id || hfirst != first) {
            continue;
        }
        const uint32_t addr = sec_addr(l, sec) + SUMLOG_HDR + (seq - first) * SUMREC_SIZE;
        uint8_t b[SUMREC_SIZE];
        if (w25q_read(l->dev, addr, b, SUMREC_SIZE) != W25Q_OK) {
            return SUMLOG_E_FLASH;
        }
        if (sumrec_is_valid(b)) {
            memcpy(out, b, SUMREC_SIZE);
        }
    }
    return SUMLOG_OK;
}

sumlog_err_t sumlog_last(const sumlog_t *l, sumrec_t *out, uint32_t *seq_out)
{
    uint8_t b[SUMREC_SIZE];
    for (uint32_t s = l->next_seq; s > l->oldest_seq; s--) {
        sumlog_err_t e = sumlog_read(l, s - 1u, 1, b);
        if (e != SUMLOG_OK) {
            return e;
        }
        if (sumrec_unpack(b, out)) {
            if (seq_out != NULL) {
                *seq_out = s - 1u;
            }
            return SUMLOG_OK;
        }
        if (l->next_seq - s > SUMLOG_PER_SECTOR) {
            break;   /* 한 섹터 넘게 없으면 그만 봄 */
        }
    }
    return SUMLOG_E_MISSING;
}

sumlog_err_t sumlog_set_ack(sumlog_t *l, uint32_t ack_next)
{
    if (ack_next > l->next_seq) {
        return SUMLOG_E_ARG;
    }
    if (l->meta_used >= SUMLOG_META_SLOTS) {
        if (w25q_erase_sector(l->dev, l->base) != W25Q_OK) {
            return SUMLOG_E_FLASH;
        }
        l->meta_used = 0;
    }
    uint8_t b[8];
    wr32(b, ack_next);
    wr32(b + 4, ack_next ^ 0xFFFFFFFFu);
    const uint32_t addr = l->base + l->meta_used * 8u;
    l->meta_used++;
    if (prog(l, addr, b, 8) != SUMLOG_OK) {
        return SUMLOG_E_FLASH;
    }
    l->ack_next = ack_next;
    return SUMLOG_OK;
}
