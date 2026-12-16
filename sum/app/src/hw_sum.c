/* SUM v0.1 실제 보드: ADS1118(열전대 + 칩 안 온도) · P25Q64SH(기록) · 압전 부저 · 전원 전압
 * 핀은 sum_v01.overlay. CS 는 GPIO 로 직접 올리고 내림(두 칩의 SPI 모드가 다름: 플래시 0, ADS1118 1).
 * ADS1118 전원(V_SW)은 잴 때만 켬. 꺼 둘 때 ADC_CS 는 Low 로 둠 — High 로 두면 꺼진 칩 핀으로 전류가 샘.
 */
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include "ads1118.h"
#include "sum_hw.h"
#include "sumlog.h"
#include "summeas.h"

LOG_MODULE_REGISTER(sum_hw, LOG_LEVEL_INF);

#define USER DT_PATH(zephyr_user)
#define TC_SETTLE_MS 20u          /* V_SW 켠 뒤 입력 필터가 자리 잡을 시간 (실측으로 줄일 것) */
#define BUZZ_PERIOD PWM_USEC(250) /* 4 kHz */

static const struct device *const spi = DEVICE_DT_GET(DT_NODELABEL(spi1));
static const struct gpio_dt_spec cs_flash = GPIO_DT_SPEC_GET(USER, flash_cs_gpios);
static const struct gpio_dt_spec cs_adc = GPIO_DT_SPEC_GET(USER, adc_cs_gpios);
static const struct gpio_dt_spec tc_pwr = GPIO_DT_SPEC_GET(USER, tc_pwr_gpios);
static const struct pwm_dt_spec buzz = PWM_DT_SPEC_GET(USER);
static const struct adc_dt_spec vdd = ADC_DT_SPEC_GET(USER);

static const struct spi_config cfg_flash = {.frequency = 4000000u, .operation = SPI_WORD_SET(8) | SPI_TRANSFER_MSB};
static const struct spi_config cfg_adc = {.frequency = 1000000u,
                                          .operation = SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_MODE_CPHA};
static K_MUTEX_DEFINE(bus_lock);   /* 블루투스 쪽 읽기와 재기가 같은 SPI 를 씀 */
static bool flash_needs_vsw;       /* 켤 때 확인: 꺼진 ADS1118 이 MISO 를 끌어내리면 플래시 쓸 때도 V_SW 켬 */
static bool vsw_on;

/* ---- 플래시 ---- */
static int fl_io(const struct spi_buf_set *tx, const struct spi_buf_set *rx)
{
    k_mutex_lock(&bus_lock, K_FOREVER);
    const bool tmp_vsw = flash_needs_vsw && !vsw_on;
    if (tmp_vsw) {
        gpio_pin_set_dt(&cs_adc, 0);
        gpio_pin_set_dt(&tc_pwr, 1);
        k_busy_wait(200);
    }
    gpio_pin_set_dt(&cs_flash, 1);
    const int e = spi_transceive(spi, &cfg_flash, tx, rx);
    gpio_pin_set_dt(&cs_flash, 0);
    if (tmp_vsw) {
        gpio_pin_set_dt(&tc_pwr, 0);
        gpio_pin_set_dt(&cs_adc, 1);
    }
    k_mutex_unlock(&bus_lock);
    return e;
}

static int fl_xfer(void *ctx, const uint8_t *t, size_t ntx, uint8_t *r, size_t nrx)
{
    ARG_UNUSED(ctx);
    const struct spi_buf txb[2] = {{.buf = (void *)t, .len = ntx}, {.buf = NULL, .len = nrx}};
    const struct spi_buf rxb[2] = {{.buf = NULL, .len = ntx}, {.buf = r, .len = nrx}};
    const struct spi_buf_set tx = {.buffers = txb, .count = nrx ? 2u : 1u};
    const struct spi_buf_set rx = {.buffers = rxb, .count = 2u};
    return fl_io(&tx, nrx ? &rx : NULL);
}

static int fl_xfer2(void *ctx, const uint8_t *a, size_t na, const uint8_t *b, size_t nb)
{
    ARG_UNUSED(ctx);
    const struct spi_buf txb[2] = {{.buf = (void *)a, .len = na}, {.buf = (void *)b, .len = nb}};
    const struct spi_buf_set tx = {.buffers = txb, .count = nb ? 2u : 1u};
    return fl_io(&tx, NULL);
}

static uint32_t hw_ms(void *ctx)
{
    ARG_UNUSED(ctx);
    return k_uptime_get_32();
}

static void hw_delay(void *ctx, uint32_t ms)
{
    ARG_UNUSED(ctx);
    k_msleep(ms);
}

static const spi_dev_t flash_dev = {fl_xfer, fl_xfer2, hw_ms, hw_delay, NULL};

const spi_dev_t *sum_hw_flash(uint32_t *rec_sectors)
{
    *rec_sectors = SUMLOG_P25Q64_SIZE / SUMLOG_SECTOR - 1u;   /* 2,047 섹터 = 1,043,970건 */
    return &flash_dev;
}

/* ---- ADS1118 ---- */
static int adc_xfer(void *ctx, const uint8_t *t, uint8_t *r, size_t n)
{
    ARG_UNUSED(ctx);
    const struct spi_buf txb = {.buf = (void *)t, .len = n};
    const struct spi_buf rxb = {.buf = r, .len = n};
    const struct spi_buf_set tx = {.buffers = &txb, .count = 1u}, rx = {.buffers = &rxb, .count = 1u};
    k_mutex_lock(&bus_lock, K_FOREVER);
    gpio_pin_set_dt(&cs_adc, 1);
    const int e = spi_transceive(spi, &cfg_adc, &tx, &rx);
    gpio_pin_set_dt(&cs_adc, 0);
    k_mutex_unlock(&bus_lock);
    return e;
}

static const ads1118_bus_t adc_bus = {adc_xfer, hw_delay, NULL};

/* V_SW 켬 · 끔은 bus_lock 안에서만 바꿈. 12/16: 블루투스로 기록을 내려받는 동안(fl_io 가 V_SW 를 잠깐 켰다 끔)
 * 재기가 겹치면, 재는 중에 fl_io 가 V_SW 를 꺼 버려 엉뚱한 값(953 °C · 보드 38 °C)이 기록됐음 */
static void tc_power(bool on)
{
    k_mutex_lock(&bus_lock, K_FOREVER);
    vsw_on = on;
    if (on) {
        gpio_pin_set_dt(&cs_adc, 0);   /* CS High(쉬는 상태) 먼저 */
        gpio_pin_set_dt(&tc_pwr, 1);
    } else {
        gpio_pin_set_dt(&tc_pwr, 0);
        gpio_pin_set_dt(&cs_adc, 1);   /* 꺼진 칩 쪽 핀은 Low */
    }
    k_mutex_unlock(&bus_lock);
    if (on) {
        k_msleep(TC_SETTLE_MS);
    }
}

static void measure(summeas_raw_t *m)
{
    m->batt_mv = sum_hw_batt_mv();
    tc_power(true);
    m->tc_ok = ads1118_read(&adc_bus, ads1118_cfg_adc(ADS1118_MUX_AIN0_AIN1, ADS1118_PGA_0V256, ADS1118_DR_8SPS),
                            &m->tc_raw) == 0;
    m->cj_ok = ads1118_read(&adc_bus, ads1118_cfg_temp(ADS1118_DR_8SPS), &m->cj_raw) == 0;
    tc_power(false);
}

void sum_hw_sample(uint32_t i, uint32_t time_s, bool time_unset, sumrec_t *r)
{
    summeas_raw_t m = {0};
    measure(&m);
    summeas_to_rec(&m, time_s, time_unset, r);
    if (i < 20u || i % 60u == 0u) {   /* 처음 20번과 그 뒤 60번마다 원값을 로그로 */
        LOG_INF("#%u TC raw %d = %d uV%s | CJ raw %d = %d.%02d C | VDD %u mV | rec tc %d", i, m.tc_raw,
                (int)ads1118_uv(m.tc_raw, ADS1118_PGA_0V256), r->tc_open ? " (open)" : "", m.cj_raw,
                (int)ads1118_temp_c(m.cj_raw), (int)(ads1118_temp_c(m.cj_raw) * 100.0) % 100, m.batt_mv, r->tc_dc);
    }
}

/* ---- 전원 전압 · 부저 ---- */
uint16_t sum_hw_batt_mv(void)
{
    int16_t raw = 0;
    struct adc_sequence seq = {.buffer = &raw, .buffer_size = sizeof(raw)};
    adc_sequence_init_dt(&vdd, &seq);
    if (adc_read_dt(&vdd, &seq) != 0) {
        return 0;
    }
    int32_t mv = raw;
    adc_raw_to_millivolts_dt(&vdd, &mv);
    return (uint16_t)(mv > 0 ? mv : 0);
}

void sum_hw_beep(void)
{
    pwm_set_dt(&buzz, BUZZ_PERIOD, BUZZ_PERIOD / 2u);
    k_msleep(150);
    pwm_set_dt(&buzz, BUZZ_PERIOD, 0);
}

/* ---- 켤 때: 칩이 대답하는지 로그로 남김 ---- */
int sum_hw_init(void)
{
    if (!device_is_ready(spi) || !gpio_is_ready_dt(&cs_flash) || !pwm_is_ready_dt(&buzz) || !adc_is_ready_dt(&vdd)) {
        LOG_ERR("드라이버 준비 안 됨");
        return -1;
    }
    gpio_pin_configure_dt(&cs_flash, GPIO_OUTPUT_INACTIVE);
    gpio_pin_configure_dt(&tc_pwr, GPIO_OUTPUT_INACTIVE);
    gpio_pin_configure_dt(&cs_adc, GPIO_OUTPUT_ACTIVE);   /* V_SW 꺼짐 → Low */
    adc_channel_setup_dt(&vdd);
    LOG_INF("전원 %u mV", sum_hw_batt_mv());

    int bad = 0;
    /* 플래시: 깨우기(ABh) → JEDEC ID(9Fh). P25Q64SH = 85 60 17.
     * MISO 를 ADS1118 과 같이 쓰므로 V_SW 꺼짐 · 켜짐 두 경우를 다 읽어 비교함(꺼진 칩이 MISO 를 끌어내리는지) */
    const uint8_t wake = 0xAB, rdid = 0x9F;
    uint32_t jedec[2] = {0};
    for (int pw = 0; pw < 2; pw++) {
        if (pw) {
            tc_power(true);
        }
        uint8_t id[3] = {0};
        fl_xfer(NULL, &wake, 1, NULL, 0);
        k_msleep(1);
        fl_xfer(NULL, &rdid, 1, id, 3);
        jedec[pw] = (uint32_t)id[0] << 16 | (uint32_t)id[1] << 8 | id[2];
        LOG_INF("플래시 JEDEC (V_SW %s) %06X — %s", pw ? "켬" : "끔", jedec[pw],
                jedec[pw] == SUMLOG_P25Q64_JEDEC ? "P25Q64SH 맞음" : "다름!");
        if (pw) {
            tc_power(false);
        }
    }
    flash_needs_vsw = jedec[0] != SUMLOG_P25Q64_JEDEC && jedec[1] == SUMLOG_P25Q64_JEDEC;
    if (flash_needs_vsw) {
        LOG_WRN("V_SW 꺼지면 플래시 못 읽음 → 플래시 쓸 때 V_SW 켬");
    }
    bad += jedec[0] != SUMLOG_P25Q64_JEDEC && jedec[1] != SUMLOG_P25Q64_JEDEC;

    /* ADS1118: 설정을 32비트로 두 번 보내면 뒤 16비트로 설정값이 되돌아옴(데이터시트 32비트 전송 방식) */
    tc_power(true);
    const uint16_t cfg = ads1118_cfg_temp(ADS1118_DR_128SPS);
    const uint8_t t[4] = {(uint8_t)(cfg >> 8), (uint8_t)cfg, (uint8_t)(cfg >> 8), (uint8_t)cfg};
    uint8_t r[4] = {0};
    adc_xfer(NULL, t, r, 4);
    const uint16_t back = (uint16_t)((uint16_t)r[2] << 8 | r[3]);
    const bool adc_ok = (back & 0x7FF8u) == (cfg & 0x7FF8u);   /* SS(15) · NOP · 예약 비트는 빼고 비교 */
    LOG_INF("ADS1118 설정 보냄 %04X · 되돌아옴 %04X — %s", cfg, back, adc_ok ? "응답함" : "응답 없음!");
    bad += !adc_ok;
    k_msleep(ads1118_conv_ms(ADS1118_DR_128SPS));
    tc_power(false);

    sum_hw_beep();   /* 켜질 때 한 번: 부저 확인 */
    return bad ? -2 : 0;
}
