/* nRF52 DK 시제품: 가짜 온도(사인파) · RAM 플래시 2,040건 · 부저 대신 LED1 */
#include <math.h>
#include <dk_buttons_and_leds.h>
#include <zephyr/kernel.h>
#include "ram_flash.h"
#include "sum_hw.h"

int sum_hw_init(void) { return dk_leds_init(); }

const spi_dev_t *sum_hw_flash(uint32_t *rec_sectors)
{
    *rec_sectors = RAM_FLASH_SECTORS - 1u;
    return &ram_flash_dev;
}

uint16_t sum_hw_batt_mv(void) { return 3000; }

void sum_hw_sample(uint32_t i, uint32_t time_s, bool time_unset, sumrec_t *r)
{
    /* 가짜 조리: 10분 주기로 25 °C ↔ 최고 325 °C */
    const double phase = sin((double)i * 2.0 * 3.14159265 / 600.0);
    *r = (sumrec_t){.time_s = time_s, .tc_dc = sumrec_tc_from_c(25.0 + 300.0 * (phase > 0 ? phase : 0)),
                    .board_c = 24, .batt_mv = 3000, .time_unset = time_unset};
}

void sum_hw_beep(void)
{
    dk_set_led(DK_LED1, 1);
    k_msleep(150);
    dk_set_led(DK_LED1, 0);
}
