#include <string.h>
#include <zephyr/kernel.h>
#include "ram_flash.h"
#include "sumlog.h"

#define SIZE (RAM_FLASH_SECTORS * W25Q_SECTOR)

static uint8_t mem[SIZE];
static bool wel, init_done;

static void ensure(void)
{
    if (!init_done) {
        memset(mem, 0xFF, sizeof(mem));
        init_done = true;
    }
}

static uint32_t a24(const uint8_t *t) { return (uint32_t)t[1] << 16 | (uint32_t)t[2] << 8 | t[3]; }

static int rf_xfer2(void *ctx, const uint8_t *a, size_t na, const uint8_t *b, size_t nb)
{
    ARG_UNUSED(ctx);
    ensure();
    switch (a[0]) {
    case 0x06:
        wel = true;
        break;
    case 0x02:
        if (wel && na >= 4u) {
            const uint32_t addr = a24(a), page = addr & ~0xFFu;
            for (size_t i = 0; i < nb; i++) {
                const uint32_t at = page | ((addr + i) & 0xFFu);
                if (at < SIZE) {
                    mem[at] &= b[i];
                }
            }
        }
        wel = false;
        break;
    case 0x20:
        if (wel && na >= 4u) {
            const uint32_t addr = a24(a) & ~0xFFFu;
            if (addr < SIZE) {
                memset(mem + addr, 0xFF, W25Q_SECTOR);
            }
        }
        wel = false;
        break;
    default:
        break;
    }
    return 0;
}

static int rf_xfer(void *ctx, const uint8_t *tx, size_t ntx, uint8_t *rx, size_t nrx)
{
    ensure();
    if (tx[0] == 0x9F && nrx >= 3u) {
        rx[0] = (uint8_t)(SUMLOG_P25Q64_JEDEC >> 16);
        rx[1] = (uint8_t)(SUMLOG_P25Q64_JEDEC >> 8);
        rx[2] = (uint8_t)SUMLOG_P25Q64_JEDEC;
    } else if (tx[0] == 0x05 && nrx >= 1u) {
        rx[0] = wel ? 0x02 : 0x00;
    } else if (tx[0] == 0x03 && ntx >= 4u) {
        const uint32_t addr = a24(tx);
        for (size_t i = 0; i < nrx; i++) {
            rx[i] = (addr + i < SIZE) ? mem[addr + i] : 0xFF;
        }
    } else {
        return rf_xfer2(ctx, tx, ntx, NULL, 0);
    }
    return 0;
}

static uint32_t rf_ms(void *ctx)
{
    ARG_UNUSED(ctx);
    return k_uptime_get_32();
}

static void rf_delay(void *ctx, uint32_t ms)
{
    ARG_UNUSED(ctx);
    k_msleep(ms);
}

const spi_dev_t ram_flash_dev = {rf_xfer, rf_xfer2, rf_ms, rf_delay, NULL};
