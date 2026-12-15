/* TI ADS1118 (16비트 ADC + 칩 안 온도 센서) — 근거: ADS1118 데이터시트 SBAS457
 *   SPI 모드 1, 16비트 주고받기(설정을 보내며 앞 변환 결과를 받음)
 *   설정 레지스터: 15 SS · 14–12 MUX · 11–9 PGA · 8 MODE · 7–5 DR · 4 TS_MODE · 3 PULL_UP · 2–1 NOP(01 = 유효) · 0 예약(1)
 *   열전대: MUX 000 (AIN0 − AIN1, SUM 보드 U2 4 · 5번 핀), PGA 101 (±0.256 V, 1 LSB = 7.8125 µV)
 *   칩 안 온도: 14비트 왼쪽 정렬, 1 LSB = 0.03125 °C
 *   단발 변환: SS=1 로 쓰면 한 번 재고 잠 (8 SPS 면 125 ms, 128 SPS 면 7.8 ms)
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ADS1118_DR_8SPS    0u
#define ADS1118_DR_128SPS  4u
#define ADS1118_DR_860SPS  7u
#define ADS1118_PGA_0V256  5u
#define ADS1118_MUX_AIN0_AIN1 0u
#define ADS1118_UV_PER_LSB_0V256 7.8125
#define ADS1118_OPEN_CODE  0x7FF0      /* 이 값 이상(또는 −이 값 이하)이면 열전대 끊김으로 봄: 바이어스 저항이 끝까지 끌어올림 */

typedef struct {
    /* 전이중 SPI: CS 낮춤 → n 바이트 보내며 n 바이트 받음 → CS 올림 */
    int (*xfer)(void *ctx, const uint8_t *tx, uint8_t *rx, size_t n);
    void (*delay_ms)(void *ctx, uint32_t ms);
    void *ctx;
} ads1118_bus_t;

uint16_t ads1118_cfg_adc(uint8_t mux, uint8_t pga, uint8_t dr);   /* 단발 변환 시작, ADC */
uint16_t ads1118_cfg_temp(uint8_t dr);                             /* 단발 변환 시작, 칩 안 온도 */
uint32_t ads1118_conv_ms(uint8_t dr);                              /* 변환 기다릴 시간(여유 포함) */
double ads1118_temp_c(int16_t raw);
double ads1118_uv(int16_t raw, uint8_t pga);
bool ads1118_is_open(int16_t raw);

/* 한 번 재기: 설정 쓰기 → 기다림 → 결과 읽기. 실패면 음수 */
int ads1118_read(const ads1118_bus_t *b, uint16_t cfg, int16_t *raw);
