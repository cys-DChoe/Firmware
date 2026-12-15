/* SUM 펌웨어 — 보드마다 다른 부분은 sum_hw.h 뒤에 둠
 *   nRF52 DK 시제품(hw_dk.c): 온도는 가짜(사인파), 저장은 RAM 플래시(2,040건, 끄면 사라짐), 부저 대신 LED1, 1초마다 기록.
 *   SUM v0.1(hw_sum.c, CONFIG_SUM_HW_V01): ADS1118 · P25Q64SH · 부저 · 전원 전압, 60초마다 기록.
 * 같은 점: 기록 형식 · 저장 규칙(sumlog) · 블루투스 규약(sumproto).
 */
#include <string.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include "sum_hw.h"
#include "sum_app.h"
#include "sumrec.h"

LOG_MODULE_REGISTER(sum, LOG_LEVEL_INF);

#define PERIOD_MS ((uint32_t)CONFIG_SUM_PERIOD_S * 1000u)

sumlog_t sum_log;
K_MUTEX_DEFINE(sum_lock);

static int64_t time_offset;     /* 기기 시각 = 켠 뒤 초 + time_offset */
static bool time_unset = true;
static atomic_t beep_left;
static uint16_t last_batt_mv = 3000;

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
    s->batt_mv = last_batt_mv;
    s->time_unset = time_unset;
}

int main(void)
{
    if (sum_hw_init() != 0) {
        LOG_ERR("하드웨어 확인 실패 (위 로그)");
    }
    uint8_t id[8] = {0};
    hwinfo_get_device_id(id, sizeof(id));
    const uint32_t new_id = (uint32_t)id[0] << 24 ^ (uint32_t)id[3] << 16 ^ k_cycle_get_32();
    uint32_t sectors = 0;
    const spi_dev_t *flash = sum_hw_flash(&sectors);
    const uint32_t t0 = k_uptime_get_32();
    const sumlog_err_t me = sumlog_mount(&sum_log, flash, 0, sectors, new_id);
    if (me != SUMLOG_OK) {
        LOG_ERR("저장 영역을 못 엶 (%d)", (int)me);
    } else {
        LOG_INF("저장 영역 엶 %u ms: log_id %08X · 기록 %u..%u · 확인 %u", k_uptime_get_32() - t0, sum_log.log_id,
                sum_log.oldest_seq, sum_log.next_seq, sum_log.ack_next);
    }
    if (sum_ble_start() != 0) {
        LOG_ERR("블루투스 시작 실패");
    }
    uint32_t i = 0;
    for (;;) {
        k_msleep(PERIOD_MS);
        sumrec_t r;
        sum_hw_sample(i, now_s(), time_unset, &r);
        last_batt_mv = r.batt_mv;
        uint8_t b[SUMREC_SIZE];
        sumrec_pack(&r, b);
        k_mutex_lock(&sum_lock, K_FOREVER);
        const sumlog_err_t e = sumlog_append(&sum_log, b, 1, NULL);
        k_mutex_unlock(&sum_lock);
        if (e != SUMLOG_OK) {
            LOG_ERR("기록 쓰기 실패 (%d)", (int)e);
        }
        i++;
        while (atomic_get(&beep_left) > 0) {
            atomic_dec(&beep_left);
            sum_hw_beep();
            k_msleep(150);
        }
    }
}
