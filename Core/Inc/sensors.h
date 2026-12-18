/* 센서를 한 번에 읽어 계산 모듈(meter)에 넣을 값으로 만듦
 *   차압: HSC (I2C2 단독) · 정압: ABP2 (I2C3) · 기압 · 온도: BMP280 모듈 (I2C3, PCB3_3 J_BME — 11/26 BMP390 대신)
 *   다음 판(PCB3_3) 추가: 차압 비교 SDP810 (I2C3, 선으로) · 가스 온도 DS18B20 (1-Wire PB13)
 *     — 없는 판에서도 같은 펌웨어로 돎(없으면 1분 보고 24 · 26 번이 0x8000)
 * 센서 전원은 SENS_EN(PE3) — 설계서 1번: 평소엔 끄는 것이 목표라 켜고 끄기를 따로 둠.
 */
#pragma once

#include <stdbool.h>
#include "abp2.h"
#include "bmp280.h"
#include "hsc.h"
#include "meter.h"
#include "onewire.h"
#include "sdp810.h"

/* DS18B20: 이 간격마다 변환 시작(750 ms · 1.5 mA → 평균 약 0.02 mA), 결과는 750 ms 넘게 지난 다음 읽기에서.
 * 11/24 검수 점4: 10 s(평균 0.11 mA) → 60 s. 가스 온도는 1분 보고 단위라 1분에 한 번이면 충분 */
#define SENSORS_PROBE_PERIOD_MS  60000u
/* 마지막 정상값이 이보다 오래되면 가스 온도를 BMP280 으로 되돌림 (변환 간격의 2.5배 — 한 번 빠져도 버팀) */
#define SENSORS_PROBE_MAX_AGE_MS 150000u

/* 전원을 켠 뒤 기다리는 시간: 센서 시작 시간(HSC 3 · ABP2 2.5 · BMP280 2 ms)에
 * 센서 전원(U9 승압) 안정 여유를 더함 — 보드에서 재고 줄일 수 있음 */
#define SENSORS_POWER_ON_MS  15u
/* 기압 센서(BMP280)가 설정 안 된 채면 이만큼 읽을 때마다 다시 설정해 봄.
 * 12/17: 측정이 늘 1 s 가 되어 6 → 60 (1분에 한 번 — 전엔 평소 10 s × 6 = 1분. 기압계 자리가 없는 PCB3_2 가 6 s 마다 헛 설정하지 않게) */
#define SENSORS_BMP_RETRY    60u

typedef struct {
    const i2c_bus_t *bus_dp;        /* I2C2: HSC */
    const i2c_bus_t *bus_pg;        /* I2C3: ABP2 · BMP280 · SDP810 */
    void (*power)(bool on);         /* SENS_EN */
    hsc_cfg_t hsc;
    abp2_cfg_t abp2;
    bmp280_t bmp;
    bool powered;
    bool bmp_ready;
    uint8_t bmp_retry_n;            /* 설정 안 된 채 읽은 횟수 (다시 설정해 볼 때까지) */
    uint32_t bmp_reinits;           /* 다시 설정해서 살아난 횟수 (로그용) */
    double patm_fallback_pa;        /* 기압 센서 실패 때 쓸 값 (마지막 정상값, 처음엔 해수면 101,325 Pa) */
    bool patm_seen;                 /* 켠 뒤 기압을 한 번이라도 잼 — 아직이면 SDP810 대기압 보정을 못 해서 그 값은 안 씀 */
    /* 다음 판 센서 */
    sdp810_t sdp;
    bool sdp_off;                   /* true = SDP810 헤더 없는 판(board.h BOARD_HAS_SDP810 0) → 0x25 를 아예 안 건드림 */
    const onewire_t *ow;            /* NULL 이면 DS18B20 안 씀 */
    uint32_t (*tick_ms)(void);      /* 깨어 있을 때 ms (SDP810 50 ms 채우기). NULL 이면 50 ms 를 다 기다림 */
    uint32_t (*wall_ms)(void);      /* 잠 동안에도 흐르는 ms (DS18B20 간격 · 나이). NULL 이면 DS18B20 안 씀 */
    bool probe_pending;             /* 변환 중 */
    bool probe_started_once;
    bool probe_have;                /* 정상값을 한 번이라도 읽음 */
    uint32_t probe_start_ms, probe_at_ms;
    double probe_t_c;
} sensors_t;

typedef struct {
    meter_sample_t sample;          /* 계산 모듈 입력 */
    sens_err_t e_dp, e_pg, e_baro;
    double t_hsc_c, t_abp2_c;       /* 센서 자체 온도 (참고) */
    double t_board_c;               /* BMP280 칩 온도 = 함체 안 (참고, 기압 실패면 0) */
    sens_err_t e_sdp, e_probe;      /* 다음 판 센서 (없으면 SENS_E_BUS) */
    double t_sdp_c;                 /* SDP810 칩 온도 (참고) */
    bool usable;                    /* 정압과 차압(HSC 또는 SDP810 — sample.dp_bad · dp2_ok)을 믿을 수 있어 meter_step 에 넣어도 됨 */
    bool clipped;                   /* 차압 · 정압이 센서 범위를 벗어나 끝값으로 자름 */
} sensors_result_t;

void sensors_init(sensors_t *s, const i2c_bus_t *bus_dp, const i2c_bus_t *bus_pg, void (*power)(bool on));
/* 다음 판 센서 연결: ow = DS18B20 1-Wire(NULL 이면 안 씀),
 * tick_ms = 깨어 있을 때 정확한 ms(보드 HAL_GetTick), wall_ms = 잠 동안에도 흐르는 ms(보드 RTC) */
void sensors_set_extra(sensors_t *s, const onewire_t *ow, uint32_t (*tick_ms)(void), uint32_t (*wall_ms)(void));
sens_err_t sensors_power_on(sensors_t *s);
void sensors_power_off(sensors_t *s);   /* SENS_EN 만 내림 = HSC 레일. ABP2 · BMP280 은 3V3 상시 */

/* 한 번 읽기 (약 20 ms: ABP2 5 ms + BMP280 최대 14 ms. SDP810 이 있으면 그 측정 50 ms 까지 늘어남).
 * 가스 온도: DS18B20 이 있으면 그 값, 없으면 BMP280 온도(함체 안 온도라 근사값 — 계산식 문서 "우리 부품" 메모).
 * SDP810 은 매번 깨워 재고 다시 재움(잠 1 µA). 값은 sample.dp2_pa 에 — 12/17 부터 사용량 계산에도 씀(HSC 와 평균 · 서로 대신, meter.h).
 * 기압이 실패하면 마지막 정상 기압으로 대신하고 e_baro 와 sample.patm_held 에 남김.
 * 켤 때 기압 센서가 답이 없었으면 SENSORS_BMP_RETRY 번 읽을 때마다 다시 설정해 봄 (11/18 검수:
 * 전엔 한 번 실패하면 계속 해수면 값으로 계산 — 나이로비 높이면 사용량 +11 %). */
void sensors_read(sensors_t *s, sensors_result_t *r);
