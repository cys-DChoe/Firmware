/* 가스 계량기 펌웨어 — 보드 전체를 잇는 곳 (설계서 "동작 흐름")
 *   켜기: 시계(LSE · RTC) → 센서(I2C2 · I2C3) → 외부 플래시(링) · 내장 EDATA(누적 · 설정 · 키) → 저장값 되살리기 → LoRa(9600 · 설정 · 가입)
 *   반복: app_step(재기 → 계산 → 1분마다 저장 · 보고) → 버튼 3초면 영점 → Stop 잠(12/17 부터 늘 1 s — 초 경계에 맞춤)
 * 실제 흐름은 app.c 에 있고 맥에서 가짜 부품으로 통째로 시험함(tests/host/test_app.c). 여기는 부품 연결만.
 * 원격 갱신(12/1): 켤 때 맨 앞에서 시험 중 표식 확인 · 되돌리기(ota_stm32_boot), 주 루프에서 확정. 받기는 -DOTA_ENABLE=ON 빌드만.
 */
#include <stdio.h>
#include <string.h>
#include "main.h"
#include "app.h"
#include "board_check.h"
#include "batt_stm32.h"
#include "flash_spi_stm32.h"
#include "i2c_stm32.h"
#include "log.h"
#include "lora_uart_stm32.h"
#include "lte_uart_stm32.h"
#include "lowpower.h"
#include "lowpower_stm32.h"
#include "nv_edata.h"
#include "nv_w25q.h"
#include "ota_stm32.h"
#include "ds18b20.h"
#include "onewire_stm32.h"
#include "sensors.h"
#include "wdg.h"
#if __has_include("secrets.h")
#include "secrets.h"
#endif
#if defined(BOARD_NEEDS_OWN_SECRETS) && BOARD_NEEDS_OWN_SECRETS && !defined(BOARD_OWN_SECRETS)
#error "이 판은 boards/<판>/secrets.h 가 있어야 함 — 없으면 다른 판(PCB3_2)의 DevEUI · UDP 키로 구워져 서버에서 두 판이 섞임 (12/15)"
#endif

#define FW_NAME "0.4.0"              /* 11/24: 보고 v2(28 B) · 링 칸 64 B · SDP810 · DS18B20 */
/* 판 번호 FW_VERSION (32비트) — CMakeLists.txt 가 넘김: 기본은 cmake 를 돌린 때의 UTC Unix 초, -DFW_VERSION=0x… 로 정할 수 있음.
 * 원격 갱신이 "지금 판과 같은가" 를 이 번호로 봄. 같은 번호가 글자 "GMFWVER:XXXXXXXX" 로도 판 안에 들어감 (묶는 도구가 .bin 에서 찾음) —
 * 링커가 빼지 못하게 따로 구역(.fwver, 링커 스크립트 KEEP)에 두고, 켤 때 로그도 이 글자에서 찍음 */
#ifndef FW_VERSION
#define FW_VERSION      0u
#define FW_VERSION_TAG  "GMFWVER:00000000"
#endif
_Static_assert(sizeof(FW_VERSION_TAG) == 17u, "GMFWVER: + 16진 8자");
_Static_assert((unsigned)WDG_CAUSE_POWER == APP_BOOT_POWER && (unsigned)WDG_CAUSE_PIN == APP_BOOT_PIN && (unsigned)WDG_CAUSE_IWDG == APP_BOOT_IWDG &&
               (unsigned)WDG_CAUSE_FAULT == APP_BOOT_FAULT && (unsigned)WDG_CAUSE_SOFT == APP_BOOT_SOFT &&
               (unsigned)WDG_CAUSE_OTHER == APP_BOOT_OTHER, "켠 까닭 번호 (wdg.h) = 이벤트 기록 종류 13 의 까닭 (app.h)");
static const char s_fw_tag[] __attribute__((used, section(".fwver"))) = FW_VERSION_TAG;
#ifndef OTA_BOARD_ID
#define OTA_BOARD_ID    0u           /* CMakeLists.txt add_gasmeter 가 넘김: 2 = PCB3_2 · 3 = PCB3_3 */
#endif
#define BTN_HOLD_ZERO_MS  3000u      /* 버튼 3초 이상 → 영점 */
#define BTN_STUCK_MS      10000u     /* 이보다 오래 눌려 있으면 고장으로 보고 그만 봄 (떨어지는 순간에만 깨우므로 다시 안 걸림) */

static void mpu_init(void);
static void gpio_init(void);
static HAL_StatusTypeDef lse_start(void);

/* ---------- 부품 ---------- */
static i2c_stm32_t s_i2c_dp, s_i2c_pg;
static onewire_t s_ow;               /* DS18B20 (PB13) */
static sensors_t s_sens;
static flash_spi_t s_flash;
static ring_t s_ring;
static flash_ops_t s_nv_ops;
static nvlog_t s_nv_set, s_nv_ctr;
static flash_ops_t s_cal_ops;          /* 교정값 — 외부 플래시 */
static nvlog_t s_nv_cal;
static rak_t s_rak;
#ifdef LORA_DIAG
static void lora_diag(void);
#endif
static lte_t s_lte;
#ifdef OTA_ENABLE
static ota_ops_t s_ota_ops;            /* 원격 갱신 (빌드 옵션 OTA_ENABLE) — 플래시 · 서명 · 은행 바꾸기는 ota_stm32.c */
static ota_t s_ota;
#endif
static app_t s_app;
static volatile bool s_btn_irq;

/* ---------- app 이 쓰는 보드 기능 ---------- */
static void sens_power(bool on)
{
    HAL_GPIO_WritePin(SENS_EN_PORT, SENS_EN_PIN, on ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

static bool hw_read(void *ctx, meter_sample_t *s)
{
    (void)ctx;
    sensors_result_t r;
    sensors_read(&s_sens, &r);
    *s = r.sample;
    return r.usable;
}

static uint32_t hw_now(void *ctx)
{
    (void)ctx;
    return lp_time_unix();
}

static bool hw_time_valid(void *ctx)
{
    (void)ctx;
    /* RTC 는 처음 켤 때 2000-01-01 부터 돎. 2026 년 이후면 망 시각으로 맞춘 것 (리셋해도 RTC 는 이어 감) */
    return lp_time_unix() >= 1767225600u;
}

static uint16_t hw_batt(void *ctx)
{
    (void)ctx;
    /* 1분 보고 직전 = LoRa 송신 전 쉬는 상태에서 잼 (펌웨어 주의 7번) */
    return batt_measure_mv(s_app.settings.batt_cal_mv);
}

static void hw_flash(void *ctx, bool on)
{
    (void)ctx;
    if (on) {
        (void)w25q_init(&s_flash.dev);     /* 깨우기(ABh) + ID 확인 */
    } else {
        (void)w25q_sleep(&s_flash.dev);    /* 깊은 잠 약 1 µA */
    }
}

static void hw_log(void *ctx, const char *m)
{
    (void)ctx;
    printf("%s\n", m);
}

static bool hw_set_time(void *ctx, uint32_t t)
{
    (void)ctx;
    return lp_set_time_unix(t) == HAL_OK;
}

/* 정압 센서 만점 (설정 · 내려받기로 바꿈 — 센서를 다른 범위 품번으로 갈았을 때) */
static void hw_set_pg_fs(void *ctx, double pa)
{
    (void)ctx;
    s_sens.abp2.p_max_pa = pa;
    printf("정압 센서 만점: %.0f Pa\n", pa);
}

/* 셀이 낮아 쉴 때: 센서 전원 · LED 끔. 다시 켤 때 센서 전원 · BMP280 설정 다시
 * 센서 전원(SENS_EN)은 차압 센서(HSC) 레일만 끔 — 정압(ABP2) · 기압(BMP280)은 3V3 상시라 대기 전류(수십 nA · µA)로 남음
 * (LTE 를 넣으면 여기서 먼저 꺼야 함 — 펌웨어 주의 2절, 지금은 켜지 않으므로 없음) */
static void hw_power_save(void *ctx, bool off)
{
    (void)ctx;
    if (off) {
        sensors_power_off(&s_sens);
        HAL_GPIO_WritePin(LED1_PORT, LED1_PIN, GPIO_PIN_RESET);
        HAL_GPIO_WritePin(LED2_PORT, LED2_PIN, GPIO_PIN_RESET);
    } else {
        /* 차압 센서 레일(풀업도 같은 레일)이 올라온 뒤 I2C2 를 다시 엶 — 선이 내려갔다 오면서 굳은 BUSY 를 풂 */
        HAL_GPIO_WritePin(SENS_EN_PORT, SENS_EN_PIN, GPIO_PIN_SET);
        HAL_Delay(SENSORS_POWER_ON_MS);
        i2c_stm32_reopen(&s_i2c_dp);
        (void)sensors_power_on(&s_sens);
    }
}

/* SDP810 켜기 · 끄기 (설정 04) — 판에 J_SDP 가 없으면(board.h) 늘 끔. 끄면 다음 읽기부터 0x25 를 안 건드림(센서는 마지막 읽기 뒤 잠 1 µA) */
static void hw_set_sdp(void *ctx, bool on)
{
    (void)ctx;
    s_sens.sdp_off = !(on && BOARD_HAS_SDP810);
}

/* LED 짧게 깜빡: 30 ms 켬 · 150 ms 쉼 (깨어 있을 때라 HAL_Delay 가 됨). 빨강 = 문제, 초록 = 정상 */
static void hw_led(void *ctx, bool red, uint8_t blinks)
{
    (void)ctx;
    GPIO_TypeDef *port = red ? LED_RED_PORT : LED_GREEN_PORT;
    const uint16_t pin = red ? LED_RED_PIN : LED_GREEN_PIN;
    for (uint8_t i = 0; i < blinks; i++) {
        if (i > 0u) {
            HAL_Delay(150);
        }
        HAL_GPIO_WritePin(port, pin, GPIO_PIN_SET);
        HAL_Delay(30);
        HAL_GPIO_WritePin(port, pin, GPIO_PIN_RESET);
    }
}

static const app_hw_t HW = {hw_read,   hw_now, hw_time_valid, hw_batt,     hw_flash, hw_log, NULL,
                            hw_set_time, hw_set_pg_fs, hw_power_save, hw_led, hw_set_sdp};

/* 다시 켜도 남는 한 칸 (RTC 백업 칸 BKP7R, wdg.h) — LTE 표식 · 이어진 LTE 실패 수 (12/17) */
static uint32_t hw_keep_get(void *ctx)
{
    (void)ctx;
    return wdg_keep_get();
}

static void hw_keep_set(void *ctx, uint32_t v)
{
    (void)ctx;
    wdg_keep_set(v);
}

static const app_keep_t KEEP = {hw_keep_get, hw_keep_set, NULL};

/* 버튼을 누르고 있는 동안 기다려 3초 넘으면 영점 */
static void button_check(void)
{
    if (HAL_GPIO_ReadPin(BTN_PORT, BTN_PIN) != GPIO_PIN_RESET) {
        return;
    }
    const uint32_t t0 = HAL_GetTick();
    bool zeroed = false;
    while (HAL_GPIO_ReadPin(BTN_PORT, BTN_PIN) == GPIO_PIN_RESET) {
        wdg_kick();
        const uint32_t held = HAL_GetTick() - t0;
        if (held >= BTN_STUCK_MS) {
            printf("버튼: %lu s 넘게 눌린 채 — 고장으로 보고 무시\n", (unsigned long)(BTN_STUCK_MS / 1000u));
            break;
        }
        if (zeroed) {
            continue;                   /* 손 뗄 때까지 (최대 BTN_STUCK_MS) */
        }
        HAL_GPIO_WritePin(LED_GREEN_PORT, LED_GREEN_PIN, GPIO_PIN_SET);   /* 누르는 동안 초록 켬 */
        if (held >= BTN_HOLD_ZERO_MS) {
            HAL_GPIO_WritePin(LED_GREEN_PORT, LED_GREEN_PIN, GPIO_PIN_RESET);
            const bool ok = app_zero(&s_app);
            /* 영점 잡힘: 초록 세 번, 실패: 빨강 세 번 */
            for (int i = 0; i < 6; i++) {
                HAL_GPIO_TogglePin(ok ? LED_GREEN_PORT : LED_RED_PORT, ok ? LED_GREEN_PIN : LED_RED_PIN);
                HAL_Delay(150);
            }
            HAL_GPIO_WritePin(LED1_PORT, LED1_PIN, GPIO_PIN_RESET);
            HAL_GPIO_WritePin(LED2_PORT, LED2_PIN, GPIO_PIN_RESET);
            zeroed = true;
        }
    }
    HAL_GPIO_WritePin(LED1_PORT, LED1_PIN, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(LED2_PORT, LED2_PIN, GPIO_PIN_RESET);
}

/* 판 확인용 PA9 읽기: 풀업 입력으로 잠깐 읽고 바로 아날로그로 되돌림
 * (PCB3_3 은 GND 라 풀업 30–50 kΩ 으로 66–110 µA 가 1–2 ms 만 흐름, DS14258 표 58).
 * HAL_PWREx_DisableUCPDDeadBattery() 뒤에 불러야 함: PA9 는 UCPD1_DB1 — 죽은 배터리 동작이 켜진 채 PA9 를 높이면
 * 짝 CC1 핀인 PB13(TEMP_DQ)에 5.1 kΩ 풀다운이 걸림(풀다운은 PA9 가 아니라 PB13 쪽). 출력으로는 절대 안 씀 */
static bool board_pa9_low(void)
{
    __HAL_RCC_GPIOA_CLK_ENABLE();
    GPIO_InitTypeDef g = {0};
    g.Pin = GPIO_PIN_9;
    g.Mode = GPIO_MODE_INPUT;
    g.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(GPIOA, &g);
    HAL_Delay(1);                                   /* 풀업이 핀을 채울 시간 (수 µs 면 되지만 넉넉히) */
    const bool low = HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_9) == GPIO_PIN_RESET;
    g.Mode = GPIO_MODE_ANALOG;
    g.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOA, &g);
    return low;
}

int main(void)
{
    /* 워치독 30 s 를 맨 먼저 — 원격 갱신으로 받은 새 판이 켜는 도중 어디서 멈추든 재시작되어, 아래 '켠 횟수' 에 잡히게 */
    wdg_start();
    SystemCoreClockUpdate();
    HAL_Init();
    /* USB-C '죽은 배터리' 풀다운 끄기 — PB13(TEMP_DQ) · PB14(ABP2_EOC)는 UCPD1_CC1 · CC2 겸용(FT_c)이라
     * 리셋 뒤엔 짝 핀 PA9(DB1, 빈 핀) · PC9(DB2 = I2C3_SDA, 평소 높음)에 따라 5.1 kΩ 풀다운이 걸릴 수 있음
     * (DS14258 핀 표 · HAL 주석 "모든 경우에 끌 것" · ST 사례: PC9 높이자 PB14 3.3 → 1.5 V). UCPD 는 안 씀 (11/24 검수 점1)
     * PCB3_3 부터 PA9 는 판에서 GND 에 묶임(board.h BOARD_PA9_GND) — PA9 를 출력으로 쓰지 말 것(높이면 단락) */
    HAL_PWREx_DisableUCPDDeadBattery();
    mpu_init();                /* 캐시를 켜기 전에: 공장 보정값 · EDATA 는 캐시 안 함 */
    HAL_ICACHE_Enable();
    /* 원격 갱신 뒤 시험 중이면 켠 횟수를 세고, 확정 없이 OTA_TRIAL_BOOTS 번을 넘겼으면 여기서 옛 판으로 되돌림(리셋, 안 돌아옴).
     * 표식이 없으면(평소) 백업 칸 하나를 읽고 끝 */
    const ota_boot_t ota_boot = ota_stm32_boot();
    const wdg_boot_t boot = wdg_boot_cause();   /* 왜 켜졌나 (워치독 · 오류면 다음 보고에 표시) */

    gpio_init();
    if (log_init() != HAL_OK) {
        Error_Handler();
    }
    printf("\n== gasmeter %s · %s ==\n", FW_NAME, BOARD_NAME);
#ifdef OTA_ENABLE
    printf("판 번호 %s · 원격 갱신 켬 (보드 %u) · 은행 %s\n", s_fw_tag + 8, (unsigned)OTA_BOARD_ID, nv_edata_swapped() ? "바뀜" : "그대로");
#else
    printf("판 번호 %s%s\n", s_fw_tag + 8, nv_edata_swapped() ? " · 은행 바뀜" : "");
#endif
    if (ota_boot.kind == OTA_BOOT_TRIAL) {
        printf("갱신: 새 판 %08lX 시험 중 — 켠 횟수 %u (%u 번까지)%s\n", (unsigned long)ota_boot.ver, (unsigned)ota_boot.boots,
               (unsigned)OTA_TRIAL_BOOTS, ota_boot.stuck ? " · 되돌리려 했으나 못 함 — 이 판으로 계속" : "");
    } else if (ota_boot.kind == OTA_BOOT_ROLLED) {
        printf("갱신: 판 %08lX 을 되돌리고 옛 판으로 켜짐\n", (unsigned long)ota_boot.ver);
    }
    if (ota_boot.refuse_ver != 0u) {
        printf("갱신: 되돌린 판 %08lX 은 알려도 안 받음\n", (unsigned long)ota_boot.refuse_ver);
    }
    if (ota_boot.drop != OTA_DROP_NONE) {
        /* 시험 중 표식을 버림 = 되돌리기 보호가 꺼진 채 켜짐. 버린 값을 남겨 까닭을 가림 (12/1 검수 c — 실물 상태 6 · 7 누락) */
        static const char *const W[4] = {"", "은행 바뀜이 표식과 다름", "모르는 상태 칸", "'OT' 표식 아님"};
        printf("갱신: 켤 때 표식을 버림 (%s) · BKP4R 0x%08lX · BKP5R 0x%08lX · 적용된 은행 바뀜 %u · 옵션 바이트 %u\n", W[ota_boot.drop],
               (unsigned long)ota_boot.drop_mk, (unsigned long)ota_boot.drop_ver, (unsigned)ota_boot.drop_swapped,
               (unsigned)((FLASH->OPTSR_CUR & FLASH_OPTSR_SWAP_BANK) != 0u));
    }
    printf("SYSCLK %lu Hz\n", (unsigned long)HAL_RCC_GetSysClockFreq());
    printf("켠 까닭: %s", wdg_cause_name(boot.cause));
    if (boot.cause == WDG_CAUSE_FAULT) {
        printf(" (코드 %u · 주소 0x%08lx · CFSR 0x%08lx)", boot.code, (unsigned long)boot.info, (unsigned long)boot.cfsr);
    }
    printf(wdg_abnormal(&boot) ? " · 이어서 %lu번째\n" : "\n", (unsigned long)boot.streak);
    {
        /* 되살아나는 데 걸린 옵션 바이트 (12/17, 읽기만): IWDG_SW 1 = 펌웨어가 켜는 워치독 · IWDG_STOP/STDBY 1 = Stop · Standby 중에도 셈(wdg.h 가정)
         * · BOR 단계(높을수록 높은 전압에서 리셋) · SWAP_BANK(원격 갱신으로 은행 바뀜) · 제품 상태(0xED = 열림) */
        const uint32_t ob = FLASH->OPTSR_CUR;
        printf("옵션 바이트 0x%08lX: IWDG_SW %u · IWDG_STOP %u · IWDG_STDBY %u · BOR 단계 %u%s · SWAP_BANK %u · 제품 상태 0x%02X\n", (unsigned long)ob,
               (unsigned)((ob & FLASH_OPTSR_IWDG_SW) != 0u), (unsigned)((ob & FLASH_OPTSR_IWDG_STOP) != 0u),
               (unsigned)((ob & FLASH_OPTSR_IWDG_STDBY) != 0u), (unsigned)((ob & FLASH_OPTSR_BOR_LEV) >> FLASH_OPTSR_BOR_LEV_Pos),
               (ob & FLASH_OPTSR_BORH_EN) != 0u ? " (BORH 켬)" : "", (unsigned)((ob & FLASH_OPTSR_SWAP_BANK) != 0u),
               (unsigned)((ob & FLASH_OPTSR_PRODUCT_STATE) >> FLASH_OPTSR_PRODUCT_STATE_Pos));
    }
#if defined(OTA_ENABLE) && defined(OTA_SELFTEST)
    /* 벤치: -DOTA_SELFTEST=1 · 2 — 원격 갱신 보드 쪽 가정을 확인해 로그로 (ota_stm32.h). 센서 · 외부 플래시보다 먼저라 Nucleo 에서도 여기까진 옴 */
    ota_stm32_selftest(&ota_boot, FW_VERSION);
#endif
    /* 판 확인 (설계서 판 구분 4번): 잘못 구웠어도 하던 일은 계속 — 어느 쪽이든 없는 센서는 '응답 없음'으로 끝나 판은 안 상함.
     * 로그 먼저, 그다음 빨강 4번. 켠 뒤로도 app 이 10 s 마다 빨강 4번을 계속 보임(app_set_board_bad) */
    bool board_ok;
    {
        char m[160];                    /* 가장 긴 글 97 B */
        board_ok = board_check(BOARD_PA9_GND, board_pa9_low(), BOARD_NAME, m, sizeof(m));
        printf("%s\n", m);
        if (!board_ok) {
            hw_led(NULL, true, 4u);
        }
    }

    /* 1) 시계: LSE → RTC · 잠 설정 */
    const HAL_StatusTypeDef lse = lse_start();
    printf("LSE 32.768 kHz: %s\n", lse == HAL_OK ? "OK" : "FAIL");
    if (lse != HAL_OK || lp_init() != HAL_OK) {
        Error_Handler();                       /* LSE 없으면 잠 · LoRa 9600 이 안 됨 */
    }

    wdg_kick();

    /* 2) 센서: I2C2(HSC) · I2C3(ABP2 · BMP280), 전원 켜고 BMP280 설정 */
    if (i2c_stm32_init(&s_i2c_dp, I2C2) != HAL_OK || i2c_stm32_init(&s_i2c_pg, I2C3) != HAL_OK) {
        Error_Handler();
    }
    if (s_i2c_dp.clears != 0u || s_i2c_pg.clears != 0u) {
        printf("I2C 버스 풀기: SDA 가 물려 있었음 (I2C2 %lu · I2C3 %lu)\n", (unsigned long)s_i2c_dp.clears, (unsigned long)s_i2c_pg.clears);
    }
    sensors_init(&s_sens, &s_i2c_dp.bus, &s_i2c_pg.bus, sens_power);
    {
        const sens_err_t e = sensors_power_on(&s_sens);
        if (e == SENS_OK) {
            printf("기압계: %s (칩 0x%02X) 주소 0x%02X OK\n", s_sens.bmp.chip_id == BME280_CHIP_ID ? "BME280" : "BMP280",
                   s_sens.bmp.chip_id, s_sens.bmp.addr);
        } else {
#if BOARD_HAS_BARO
            printf("기압계: BMP280 %s — J_BME 모듈 확인 (1분마다 다시 찾음)\n", e == SENS_E_ID ? "다른 칩이 답함" : "응답 없음");
#else
            (void)e;
            printf("기압계: 이 판엔 없음 — 기압은 해수면 값(101325 Pa)으로 계산\n");
#endif
        }
    }
    /* PCB3_3 센서: SDP810(I2C3 0x25) · DS18B20(PB13) — 판에 자리가 없으면(board.h) 안 건드림, 보고 24 · 26 번은 0x8000 */
    s_sens.sdp_off = !BOARD_HAS_SDP810;
#if BOARD_HAS_DS18B20
    onewire_stm32_init(&s_ow);
    sensors_set_extra(&s_sens, &s_ow, HAL_GetTick, lp_time_ms);
    if (!onewire_stm32_timer_ok()) {
        printf("DS18B20: 안 씀 — µs 사이클 카운터(DWT)가 안 돎\n");
    } else {
        printf("DS18B20: %s\n", ds18b20_convert(&s_ow) == SENS_OK ? "있음" : "없음 (PB13 존재 펄스 없음)");
    }
#else
    (void)s_ow;
    sensors_set_extra(&s_sens, NULL, HAL_GetTick, lp_time_ms);
#endif
    /* 판에 자리가 있는지만 — SDP810 을 설정(04 00)으로 꺼 두었으면 app_init 이 따로 로그 */
    printf("판 %s: SDP810 %s · DS18B20 %s\n", BOARD_NAME, BOARD_HAS_SDP810 ? "자리 있음" : "자리 없음",
           BOARD_HAS_DS18B20 ? "자리 있음" : "자리 없음");

    wdg_kick();

    /* 3) 외부 플래시: 1분 기록 링 + 누적 · 설정 저장 */
    if (flash_spi_init(&s_flash) != HAL_OK) {
        Error_Handler();
    }
    const w25q_err_t fe = w25q_init(&s_flash.dev);
    printf("W25Q128: %s\n", fe == W25Q_OK ? "OK" : "ID 다름 · 응답 없음");
    if (fe != W25Q_OK || ring_mount(&s_ring, &s_flash.dev, RING_DEFAULT_BASE, RING_DEFAULT_SECTORS) != RING_OK) {
        /* 전엔 Error_Handler → 재시작 · Standby 를 끝없이 되풀이해 계량 · 보고가 다 멈췄음 (12/3 검수 10번).
         * 누적 · 설정은 내장 EDATA 라 계량은 됨 → 링만 '못 씀'으로 두고 계속 켬: 1분 보고는 RAM 에서 한 번씩 LoRa 로,
         * 다시 보내기 · LTE 묶음은 없음, LED 는 저장 실패(빨강 3번). 다음에 켤 때 다시 열어 봄 */
        ring_set_dead(&s_ring);
        printf("링: 외부 플래시를 못 엶 — 링 없이 계속 (1분 보고는 RAM 에서 한 번씩, LED 빨강 3번)\n");
    }
    /* 누적 · 설정 · 키: MCU 내장 고내구 데이터 플래시(EDATA, 은행 1 섹터 124–127). 처음 켤 땐 옵션 바이트로 EDATA 를 켬.
     * 안 되면 외부 플래시 위 4 MB 로 대신함 (로그로 알림) */
    uint32_t set_base = NV_EDATA_SETTINGS_BASE, ctr_base = NV_EDATA_COUNTER_BASE;
    const bool edata = nv_edata_init() == NV_EDATA_READY;
    if (edata) {
        nv_edata_ops(&s_nv_ops);
        printf("저장: 내장 EDATA\n");
    } else {
        nv_w25q_ops(&s_nv_ops, &s_flash.dev);
        set_base = PERSIST_SETTINGS_BASE;
        ctr_base = PERSIST_COUNTER_BASE;
        printf("저장: EDATA 실패 → 외부 플래시\n");
    }
    if (nvlog_mount(&s_nv_set, &s_nv_ops, set_base) != NVLOG_OK || nvlog_mount(&s_nv_ctr, &s_nv_ops, ctr_base) != NVLOG_OK) {
        Error_Handler();
    }
    if (edata) {
        /* 원격 갱신으로 은행이 바뀌었으면 설정 · 누적은 저쪽 은행에 남아 있음 → 더 새것이면 우리 쪽으로 옮김 (되돌렸을 때도 같음).
         * 저쪽 EDATA 가 꺼져 있으면(은행을 바꾼 적 없는 보드) 아무것도 안 함 */
        const int is = nv_edata_import(&s_nv_set, set_base);
        const int ic = nv_edata_import(&s_nv_ctr, ctr_base);
        if (is != 0 || ic != 0) {
            static const char *const R[3] = {"실패", "그대로", "가져옴"};
            printf("저장: 다른 은행 기록 — 설정 %s · 누적 %s\n", R[is + 1], R[ic + 1]);
        }
        if ((is < 0 || ic < 0) && ota_boot.kind == OTA_BOOT_TRIAL) {
            Error_Handler();        /* 시험 중인 새 판이 설정 · 누적을 못 이어받음 → 확정하지 않음 (재시작이 이어져 옛 판으로 되돌아감) */
        }
    } else if (ota_boot.kind == OTA_BOOT_TRIAL) {
        Error_Handler();            /* 시험 중인 새 판이 내장 저장 자리를 못 엶 → 위와 같음 (외부 플래시엔 옛 설정뿐) */
    }
    printf("링: 다음 순번 %lu\n", (unsigned long)s_ring.next_seq);
    /* 교정값: 늘 외부 플래시 (persist.h PERSIST_CAL_BASE). 플래시가 깨어 있는 지금 엶 —
     * app_init 은 끝에서 플래시를 깊은 잠으로 보내서, 그 뒤에 열면 잠든 칩을 읽어 빈 자리로 보임 (11/24 검수 2차 높음) */
    nv_w25q_ops(&s_cal_ops, &s_flash.dev);
    const bool cal_ok = nvlog_mount(&s_nv_cal, &s_cal_ops, PERSIST_CAL_BASE) == NVLOG_OK;

    wdg_kick();

    /* 4) 계산 · 저장값 되살리기 */
    app_init(&s_app, &HW, &s_ring, &s_nv_set, &s_nv_ctr, &s_rak);
    app_set_keep(&s_app, &KEEP);
    {
        /* 켠 까닭 → 첫 1분 보고 비트(BOOT · FAULT_RESET, 전과 같음) + 이벤트 기록 종류 13(켜짐) + LTE 표식 확인 (12/17) */
        const app_boot_t bi = {(uint8_t)boot.cause, boot.code, boot.streak, boot.cause == WDG_CAUSE_FAULT ? boot.info : 0u};
        app_set_boot_info(&s_app, &bi);
    }
    if (!board_ok) {
        app_set_board_bad(&s_app);
    }
    if (cal_ok) {
        app_set_cal(&s_app, &s_nv_cal);     /* 읽을 땐 app 이 플래시를 깨움 */
    } else {
        app_set_cal(&s_app, NULL);
        printf("교정값 자리 못 엶 — 기본값으로 (설정 05 안 됨)\n");
    }
#ifdef SECRETS_HAVE_LORA_KEYS
    app_set_keys(&s_app, SECRET_DEV_EUI, SECRET_APP_EUI, SECRET_APP_KEY);
#endif
    printf("누적 %.4f Nm3 · 영점 %s · 셀 보정 %+d mV · 방출 기준 %.0f Pa\n", s_app.meter.total_nm3,
           s_app.settings.zero_set ? "있음" : "없음", (int)s_app.settings.batt_cal_mv, app_vent_p_pa(&s_app));
#ifdef RESET_TOTALS
    /* 벤치: -DRESET_TOTALS=ON 으로 한 번 구워 켜면 누적 · 횟수를 0 으로. 끝나면 OFF 로 다시 구울 것 (켤 때마다 지움) */
    (void)app_reset_totals(&s_app);
#endif
#if defined(LIVE_REPORT_S) && (LIVE_REPORT_S > 0)
    /* 벤치: -DLIVE_REPORT_S=5 로 빌드하면 5초마다 빠른 보고(포트 5) + 늘 1 s 측정. 배터리를 많이 써서 끝나면 0 으로 다시 빌드 */
    app_set_live(&s_app, LIVE_REPORT_S);
#endif
#ifdef BATT_THR_INIT
    /* 셀 문턱 처음 값 (12/3): -DBATT_THR_INIT=3000,3200,3000 — 저장된 문턱이 없을 때만. 그 뒤엔 모니터 페이지 · 명령 09 로 바꿈 */
    {
        static const uint16_t thr[3] = {BATT_THR_INIT};
        (void)app_batt_thr_init(&s_app, thr[0], thr[1], thr[2]);
    }
#endif
#if defined(BATT_CAL_ACTUAL_MV) && (BATT_CAL_ACTUAL_MV > 0)
    /* 셀 보정 (보드 오면 4단계): -DBATT_CAL_ACTUAL_MV=멀티미터 값(mV) 로 빌드해 한 번 켜면 저장됨. 끝나면 0 으로 다시 빌드 */
    (void)app_batt_cal_once(&s_app, (uint16_t)BATT_CAL_ACTUAL_MV);
#endif

    /* 5) LoRa: LPUART1 9600(LSE) → 속도 맞추기 → 설정 · 가입 */
    if (lora_uart_init(&g_lora_uart, APP_LORA_BAUD) != HAL_OK) {
        Error_Handler();
    }
    rak_init(&s_rak, &g_lora_uart.io);
    wdg_kick();
#ifdef LORA_DIAG
    lora_diag();
#endif
#ifdef LTE_ONLY
    /* 시험 빌드 (12/2, -DCMAKE_C_FLAGS=-DLTE_ONLY · LTE_MINUTE · LIVE_PATHS=2): LoRa 를 시작하지 않음 — 1분 보고는 LTE 로만 */
    printf("LoRa: 안 씀 (LTE_ONLY)\n");
#else
    printf("LoRa: %d\n", (int)app_lora_start(&s_app));
#endif

    /* LTE (1차: 켜고 · 망 확인 · 끄기만). 평소엔 꺼 둠 — LoRa 명령 02 로 한 번 시험.
     * 벤치에서 서버 없이 볼 때는 -DLTE_TEST_AT_BOOT=ON 으로 빌드하면 켤 때 한 번 함 (셀 3.30 V 이상일 때) */
    lte_board_init(&g_lte_uart);
    lte_init(&s_lte, &g_lte_uart.io);
    app_set_lte(&s_app, &s_lte);
    app_set_fw_version(&s_app, FW_VERSION);     /* 상태의 '지금 판' 칸 — OTA 를 끈 빌드도 (12/1 검수 c-6) */
#ifdef OTA_ENABLE
    /* 원격 갱신 (-DOTA_ENABLE=ON 빌드만): 설정 명령 07 로 시작, LTE 보고 연결로 받음 */
    ota_stm32_ops(&s_ota_ops, &s_ota);
    ota_init(&s_ota, &s_ota_ops, (uint8_t)OTA_BOARD_ID, FW_VERSION);
    ota_refuse(&s_ota, ota_boot.refuse_ver);    /* 되돌린 판은 또 알려도 안 받음 (12/1 검수 c-9) */
    app_set_ota(&s_app, &s_ota);
#endif
    /* 시험 중 · 되돌림 · 버린 표식을 서버에 알림 (LoRa · LTE, 닿을 때까지). 확정은 아래 주 루프에서 */
    if (ota_boot.kind == OTA_BOOT_TRIAL) {
        app_ota_note(&s_app, APP_OTA_ST_TRIAL, FW_VERSION);
    } else if (ota_boot.kind == OTA_BOOT_ROLLED) {
        app_ota_note(&s_app, APP_OTA_ST_ROLLED, ota_boot.ver);
    } else if (ota_boot.drop != OTA_DROP_NONE) {
        app_ota_mark_dropped(&s_app, (uint8_t)(APP_OTA_E_MK_SWAP - 1u + (unsigned)ota_boot.drop), ota_boot.drop_mk, ota_boot.drop_ver,
                             ota_boot.drop_swapped);
    }
#if defined(LTE_UDP_HOST) && !defined(SECRETS_HAVE_UDP_KEY)
#error "LTE_UDP_HOST 를 쓰려면 secrets.h 에 SECRET_UDP_KEY 가 있어야 함 — python3 bench/server/gm_udp.py newkey <DevEUI>"
#endif
#if (defined(LTE_POST_HOST) && defined(LTE_POST_PATH)) || defined(LTE_UDP_HOST)
#if defined(LTE_UDP_HOST)
    /* -DLTE_UDP_HOST=… -DLTE_UDP_PORT=… (12/7): LTE 보고를 HTTPS 대신 암호화 · 서명한 UDP 패킷으로 (gmudp.h).
     * HTTPS 주소(LTE_POST_*)가 같이 있어도 UDP 로 보냄 — HTTPS 는 코드에 그대로 남아 있음(되돌리려면 LTE_UDP_HOST 없이 다시 구움).
     * HTTPS 보다 먼저 불러 둘 다 있을 때 로그가 실제 길(UDP)을 말하게 (12/7 검수 작은 것 8). 아래 1분 · 한 시간 묶음 옵션은 두 길 공통 */
    (void)app_set_lte_udp(&s_app, LTE_UDP_HOST, (uint16_t)(LTE_UDP_PORT), SECRET_UDP_KEY);
#endif
#if defined(LTE_POST_HOST) && defined(LTE_POST_PATH)
    /* 벤치: -DLTE_POST_HOST=… -DLTE_POST_PATH=/lte/<토큰> 으로 빌드하면 빠른 보고를 LTE 로도 보냄 (LoRa 와 맞대 보기).
     * LTE 모듈을 켜 둔 채라 배터리를 많이 씀 — 끝나면 두 값을 비워 다시 빌드. 길은 -DLIVE_PATHS=1(LoRa) · 2(LTE) · 3(둘 다, 기본)
     * 평소 빌드로 돌아갈 땐 CMake 캐시에 남은 값을 다 비움 (12/7 검수 2차 A4): -DLTE_POST_HOST= -DLTE_POST_PATH= 에 UDP 를 썼으면
     * -DLTE_UDP_HOST= -DLTE_UDP_PORT=0 도 (또는 cmake -U LTE_POST_HOST -U LTE_POST_PATH -U LTE_UDP_HOST -U LTE_UDP_PORT).
     * 캐시 값은 다음 cmake 에도 남아 있어서, 안 비우면 LTE 길이 그대로 구워짐. 포트만 남기면 CMake 가 멈춤 (호스트 없는 포트) */
    (void)app_set_lte_link(&s_app, LTE_POST_HOST, LTE_POST_PATH);
#endif
#if defined(LTE_MINUTE)
    /* -DLTE_MINUTE=ON: 빠른 보고 없이도 LTE 보고 연결을 열어 두고 1분 보고를 LoRa · LTE 두 길로 (12/1 장시간 시험) */
    app_set_lte_keep(&s_app, true);
#elif !(defined(LIVE_REPORT_S) && (LIVE_REPORT_S > 0))
    /* 평소 빌드 (12/1 유섭님): 한 시간마다 LTE 를 켜 안 받은 1분 보고를 묶어 보내고 끔 (app.h APP_LTE_HOUR_S) */
    app_set_lte_hourly(&s_app, true);
#ifdef LTE_ONLY
    /* LTE 전용 판 (12/17 유섭님): 서버 대답 없이 끝난 묶음이 이어지면 간격을 1 · 2 · 4 · 6시간으로 늘림 · LTE 를 켜다 재시작되면 첫 묶음도 그 간격 뒤.
     * LoRa 도 쓰는 판(PCB3_2)은 전과 같이 늘 1시간 (이벤트 기록 종류 13 · 14 로 보이기만 함) */
    app_set_lte_backoff(&s_app, true);
#endif
#endif
#if defined(LIVE_PATHS)
    app_set_live_paths(&s_app, (uint8_t)(LIVE_PATHS));
#endif
#endif
    s_app.no_baro = !BOARD_HAS_BARO;
#ifdef LTE_TEST_AT_BOOT
    printf("LTE 시험: %s\n", app_lte_test(&s_app) ? "시작" : "안 함");
#endif
    hw_flash(NULL, false);

    /* 6) 깨고 · 재고 · 저장하고 · 보내고 · 자기 — 깰 때마다(1 s) 워치독을 밀어 줌 */
    uint32_t slept_ms = 0;          /* 제때 깬 잠의 합 — 시계(RTC)는 망 시각으로 맞출 때 뛰므로 안 씀 */
    bool healthy = false;
    bool trial = ota_boot.kind == OTA_BOOT_TRIAL;   /* 원격 갱신으로 받은 새 판을 지켜보는 중 */
    bool trial_sent = false;
    while (1) {
        wdg_kick();
        if (!healthy && slept_ms >= 600000u) {
            wdg_healthy();          /* 10분 정상 → 이어진 이상 재시작 횟수 지움 */
            healthy = true;
        }
        if (trial) {
            /* 새 판 확정: 켠 뒤 10분(OTA_CONFIRM_S) 돌았고 보고가 한 번이라도 나감 (LoRa 1분 보고 송신 끝 또는 LTE 서버의 200 대답).
             * 그 전에 재시작이 이어지면 ota_stm32_boot 가 옛 판으로 되돌림.
             * 30분(OTA_TRIAL_MAX_S)까지 못 하면 스스로 다시 켬 → 켠 횟수가 세어져 3번 뒤 되돌림 — 워치독은 밀지만 보고를 못 내는 판이
             * '시험 중' 에 갇히지 않게 (12/1 검수 c-8). 표식이 이미 없으면(되돌릴 판이 없어 굳힘) 다시 켜지 않음 */
            if (s_app.sent > 0u || s_lte.link_ok > 0u) {
                trial_sent = true;
            }
            const ota_trial_t tc = ota_trial_check(s_app.up_s, trial_sent);
            if (tc == OTA_TRIAL_CONFIRM) {
                trial = false;
                ota_stm32_confirm();
                app_ota_note(&s_app, APP_OTA_ST_CONFIRMED, FW_VERSION);
            } else if (tc == OTA_TRIAL_RESET) {
                trial = false;
                if (ota_stm32_trial()) {
                    printf("갱신: %u 분 안에 보고를 못 냄 — 다시 켬 (켠 횟수 %u → 되돌리기로)\n", (unsigned)(OTA_TRIAL_MAX_S / 60u),
                           (unsigned)ota_boot.boots);
                    NVIC_SystemReset();     /* 누적은 1분 기록 링에서 이어받음 (켤 때 순번 잇기) — 잃는 것은 1분 안쪽 */
                }
            }
        }
        uint32_t ms = app_step(&s_app);
        if (s_btn_irq) {
            s_btn_irq = false;
            button_check();
        }
        if (ms == LP_TICK_ACTIVE_MS) {
            /* 1 s 주기는 RTC 초 경계 바로 뒤에 깨도록 (12/17 유섭님: 1 s 마다 읽어 1분 기록 = 60개 평균) —
             * 그냥 1 s 를 자면 일한 시간(센서 50 ms 쯤)만큼 늘어져 한 분에 56번쯤 읽고 가끔 한 초를 건너뜀 */
            ms = lp_align_1s(lp_subsec_ms());
        }
        /* LTE UART 가 켜져 있으면 Stop 대신 얕은 잠 — Stop 중엔 USART6 가 글자를 못 받음 (모듈 알림 · 서버 대답을 놓침) */
        if ((g_lte_uart.up ? lp_nap_ms(ms) : lp_sleep_ms(ms)) == LP_WAKE_TIMER && !healthy) {
            slept_ms += ms;
        }
    }
}

void HAL_GPIO_EXTI_Falling_Callback(uint16_t pin)
{
    if (pin == BTN_PIN) {
        s_btn_irq = true;          /* 잠에서 깨움 → 주 루프에서 길게 눌렀는지 봄 */
    }
}

/* 캐시(ICACHE)를 거치면 안 되는 곳 두 군데를 MPU 로 "캐시 안 함"으로 묶음 (ST 예제 FLASH_EDATA_EraseProgram 과 같은 방식)
 *   0: 0x08FFF000–0x08FFFFFF  OTP · 읽기 전용 영역 — VREFINT_CAL(배터리) · 플래시 크기(HAL 지우기가 읽음) · UID.
 *      캐시를 켠 채 읽으면 HardFault (ST 안내). 첫 배터리 측정에서 멈추던 원인.
 *   1: 0x09000000–0x0901FFFF  EDATA — 쓴 뒤 옛 값 · 줄 단위로 읽다 안 쓴 칸 ECC 오류를 막음 */
static void mpu_init(void)
{
    HAL_MPU_Disable();
    MPU_Attributes_InitTypeDef at = {0};
    at.Number = MPU_ATTRIBUTES_NUMBER0;
    at.Attributes = MPU_NOT_CACHEABLE;
    HAL_MPU_ConfigMemoryAttributes(&at);

    MPU_Region_InitTypeDef rg = {0};
    rg.Enable = MPU_REGION_ENABLE;
    rg.AttributesIndex = MPU_ATTRIBUTES_NUMBER0;
    rg.DisableExec = MPU_INSTRUCTION_ACCESS_DISABLE;
    rg.IsShareable = MPU_ACCESS_NOT_SHAREABLE;

    rg.Number = MPU_REGION_NUMBER0;
    rg.BaseAddress = 0x08FFF000u;
    rg.LimitAddress = 0x08FFFFFFu;
    rg.AccessPermission = MPU_REGION_ALL_RO;
    HAL_MPU_ConfigRegion(&rg);

    rg.Number = MPU_REGION_NUMBER1;
    rg.BaseAddress = 0x09000000u;
    rg.LimitAddress = 0x0901FFFFu;
    rg.AccessPermission = MPU_REGION_ALL_RW;
    HAL_MPU_ConfigRegion(&rg);

#ifdef OTA_ENABLE
    /* 2: 받을 은행 (0x0800_0000 + 은행 크기 ~ 끝) — 원격 갱신이 쓰고 바로 다시 읽으므로 캐시 안 함. 쓰기 = 그 주소에 적는 것이라 RW.
     * 은행 크기는 위 0번 구역(플래시 크기 칸)을 읽어 구함 — 캐시(ICACHE)를 켜기 전이라 그냥 읽힘 */
    rg.Number = MPU_REGION_NUMBER2;
    rg.BaseAddress = FLASH_BASE + FLASH_BANK_SIZE;
    rg.LimitAddress = FLASH_BASE + 2u * FLASH_BANK_SIZE - 1u;
    rg.AccessPermission = MPU_REGION_ALL_RW;
    HAL_MPU_ConfigRegion(&rg);
#endif

    HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT);       /* 나머지 주소는 기본 지도 그대로 */
}

static void gpio_init(void)
{
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOE_CLK_ENABLE();
    __HAL_RCC_GPIOF_CLK_ENABLE();
    __HAL_RCC_GPIOG_CLK_ENABLE();

    GPIO_InitTypeDef gpio = {0};

    /* 켜지자마자 안전한 쪽으로 먼저 정해 둠:
     *   LED 끔 · 센서 전원 끔 · LTE PWRKEY/RST 를 누르지 않음(NPN 꺼짐 = 낮음) */
    HAL_GPIO_WritePin(LED1_PORT, LED1_PIN, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(LED2_PORT, LED2_PIN, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(SENS_EN_PORT, SENS_EN_PIN, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(LTE_PWRKEY_PORT, LTE_PWRKEY_PIN, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(LTE_RST_PORT, LTE_RST_PIN, GPIO_PIN_RESET);

    gpio.Mode = GPIO_MODE_OUTPUT_PP;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;

    gpio.Pin = LED1_PIN | LED2_PIN;          /* PF3 · PF4 */
    HAL_GPIO_Init(LED1_PORT, &gpio);
    gpio.Pin = SENS_EN_PIN;                  /* PE3 */
    HAL_GPIO_Init(SENS_EN_PORT, &gpio);
    gpio.Pin = LTE_PWRKEY_PIN;               /* PB5 */
    HAL_GPIO_Init(LTE_PWRKEY_PORT, &gpio);
    gpio.Pin = LTE_RST_PIN;                  /* PG15 */
    HAL_GPIO_Init(LTE_RST_PORT, &gpio);

    /* 버튼 PC13: SW1 이 GND 로 당김, 보드에 풀업 저항 없음 → 내부 풀업, 누르면 낮음 (PCB3_2 넷 확인) */
    gpio.Pin = BTN_PIN;
    gpio.Mode = GPIO_MODE_IT_FALLING;        /* 누르면 Stop 에서 깨움 */
    gpio.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(BTN_PORT, &gpio);
    HAL_NVIC_SetPriority(EXTI13_IRQn, 6, 0);
    HAL_NVIC_EnableIRQ(EXTI13_IRQn);
}


#ifdef LORA_DIAG
/* 벤치용: 모듈과 주고받은 날 글자를 그대로 찍음 (-DLORA_DIAG=ON). 리셋 뒤 시작 문구 · "AT" · "AT+VER=?" 를 두 속도로 */
static void lora_diag_dump(const char *what, uint32_t ms)
{
    const uint32_t t0 = HAL_GetTick();
    char hex[3 * 64 + 1];
    char asc[64 + 1];
    size_t n = 0;
    uint32_t total = 0, first = 0, last = 0;
    while ((HAL_GetTick() - t0) < ms) {
        const int c = g_lora_uart.io.getc(&g_lora_uart);
        if (c < 0) {
            continue;
        }
        if (total == 0) {
            first = HAL_GetTick() - t0;
        }
        last = HAL_GetTick() - t0;
        total++;
        if (n < 64u) {
            snprintf(&hex[3 * n], 4, "%02X ", (unsigned)c);
            asc[n] = (c >= 0x20 && c < 0x7F) ? (char)c : '.';
            n++;
        }
    }
    hex[3 * n] = '\0';
    asc[n] = '\0';
    printf("LoRa 진단 %s: %lu 바이트 (%lu–%lu ms) · 넘침 %lu\n  %s\n  [%s]\n", what, (unsigned long)total, (unsigned long)first, (unsigned long)last,
           (unsigned long)g_lora_uart.overruns, hex, asc);
}

static void lora_diag(void)
{
    static const uint32_t bauds[2] = {115200u, 9600u};
    for (int i = 0; i < 2; i++) {
        g_lora_uart.io.set_baud(&g_lora_uart, bauds[i]);
        printf("LoRa 진단: %lu bps · RST 핀 %d · RX 핀 %d\n", (unsigned long)bauds[i],
               (int)HAL_GPIO_ReadPin(MODEM_RST_PORT, MODEM_RST_PIN), (int)HAL_GPIO_ReadPin(MODEM_TX_PORT, MODEM_TX_PIN));
        g_lora_uart.io.rst(&g_lora_uart, false);
        HAL_Delay(5);
        g_lora_uart.io.rst(&g_lora_uart, true);
        lora_diag_dump("리셋 뒤 2 s", 2000u);
        wdg_kick();
        g_lora_uart.io.write(&g_lora_uart, "AT\r\n", 4);
        lora_diag_dump("AT", 600u);
        g_lora_uart.io.write(&g_lora_uart, "AT+VER=?\r\n", 10);
        lora_diag_dump("AT+VER=?", 600u);
        g_lora_uart.io.write(&g_lora_uart, "AT+NWM=?\r\n", 10);
        lora_diag_dump("AT+NWM=?", 2000u);
        g_lora_uart.io.write(&g_lora_uart, "AT+BAND=?\r\n", 11);
        lora_diag_dump("AT+BAND=?", 1000u);
        g_lora_uart.io.write(&g_lora_uart, "AT+LPM=?\r\n", 10);
        lora_diag_dump("AT+LPM=?", 1000u);
        /* 드라이버처럼: AT → 바로 다음 명령(명령 · 줄바꿈 따로 보냄) */
        g_lora_uart.io.write(&g_lora_uart, "AT\r\n", 4);
        lora_diag_dump("AT (연달아 1)", 150u);
        g_lora_uart.io.write(&g_lora_uart, "AT+NWM=?", 8);
        g_lora_uart.io.write(&g_lora_uart, "\r\n", 2);
        lora_diag_dump("AT+NWM=? (연달아 2)", 2500u);
        wdg_kick();
    }
    g_lora_uart.io.set_baud(&g_lora_uart, APP_LORA_BAUD);
}
#endif

/* LSE(32.768 kHz 크리스털, PC14/PC15) 켜기 — RTC · 잠에서 깨우기 · LoRa UART 9600 의 시계 */
static HAL_StatusTypeDef lse_start(void)
{
    HAL_PWR_EnableBkUpAccess();
    RCC_OscInitTypeDef osc = {0};
    osc.OscillatorType = RCC_OSCILLATORTYPE_LSE;
    osc.LSEState = RCC_LSE_ON;
    osc.PLL.PLLState = RCC_PLL_NONE;
    return HAL_RCC_OscConfig(&osc);
}

void Error_Handler(void)
{
    /* 원인(부른 곳)을 백업 칸에 적고 재시작 — 디버거가 붙어 있으면 빨강 LED 켜고 멈춤 (wdg.h) */
    wdg_fault(WDG_FAULT_ERROR, (uint32_t)__builtin_return_address(0), 0u);
}
