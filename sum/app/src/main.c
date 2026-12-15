/* SUM 펌웨어 — nRF52 DK 시제품
 * 실제 보드와 다른 점: 온도는 가짜(사인파), 저장은 RAM 플래시(2,040건, 끄면 사라짐), 부저 대신 LED1, 1초마다 기록.
 * 같은 점: 기록 형식 · 저장 규칙(sumlog) · 블루투스 규약(sumproto) — 웹 페이지 개발 · 내려받기 속도 실측용.
 */
#include <math.h>
#include <string.h>
#include <dk_buttons_and_leds.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include "ram_flash.h"
#include "sum_app.h"
#include "sumrec.h"

LOG_MODULE_REGISTER(sum, LOG_LEVEL_INF);

#define DEMO_PERIOD_MS 1000u   /* 실제 보드는 60 s */

sumlog_t sum_log;
K_MUTEX_DEFINE(sum_lock);

static int64_t time_offset;     /* 기기 시각 = 켠 뒤 초 + time_offset */
static bool time_unset = true;
static atomic_t beep_left;

static uint32_t now_s(void) { return (uint32_t)(k_uptime_get() / 1000 + time_offset); }

void sum_set_time(uint32_t unix_s)
{
    time_offset = (int64_t)unix_s - k_uptime_get() / 1000;
    time_unset = false;
    LOG_INF("시각 맞춤 %u", unix_s);
}

void sum_beep(uint32_t times) { atomic_set(&beep_left, (atomic_val_t)times); }

void sum_fill_status(sumstatus_t *s)
{
    memset(s, 0, sizeof(*s));
    s->fw_version = SUM_FW_VERSION;
    hwinfo_get_device_id(s->device_id, sizeof(s->device_id));
    k_mutex_lock(&sum_lock, K_FOREVER);
    s->log_id = sum_log.log_id;
    s->oldest_seq = sum_log.oldest_seq;
    s->next_seq = sum_log.next_seq;
    s->ack_next = sum_log.ack_next;
    k_mutex_unlock(&sum_lock);
    s->device_time = now_s();
    s->batt_mv = 3000;            /* DK: 전원 전압 재기는 실제 보드에서 */
    s->time_unset = time_unset;
}

int main(void)
{
    dk_leds_init();
    uint8_t id[8] = {0};
    hwinfo_get_device_id(id, sizeof(id));
    const uint32_t new_id = (uint32_t)id[0] << 24 ^ (uint32_t)id[3] << 16 ^ k_cycle_get_32();
    if (sumlog_mount(&sum_log, &ram_flash_dev, 0, RAM_FLASH_SECTORS - 1u, new_id) != SUMLOG_OK) {
        LOG_ERR("저장 영역을 못 엶");
    }
    if (sum_ble_start() != 0) {
        LOG_ERR("블루투스 시작 실패");
    }
    uint32_t i = 0;
    for (;;) {
        k_msleep(DEMO_PERIOD_MS);
        /* 가짜 조리: 10분 주기로 25 °C ↔ 최고 325 °C */
        const double phase = sin((double)i * 2.0 * 3.14159265 / 600.0);
        const sumrec_t r = {.time_s = now_s(), .tc_dc = sumrec_tc_from_c(25.0 + 300.0 * (phase > 0 ? phase : 0)),
                            .board_c = 24, .batt_mv = 3000, .time_unset = time_unset};
        uint8_t b[SUMREC_SIZE];
        sumrec_pack(&r, b);
        k_mutex_lock(&sum_lock, K_FOREVER);
        sumlog_append(&sum_log, b, 1, NULL);
        k_mutex_unlock(&sum_lock);
        i++;
        if (atomic_get(&beep_left) > 0) {
            atomic_dec(&beep_left);
            dk_set_led(DK_LED1, 1);
            k_msleep(150);
            dk_set_led(DK_LED1, 0);
        }
    }
}
