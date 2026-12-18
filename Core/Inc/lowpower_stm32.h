/* 보드 쪽 잠 모드 — RTC(LSE) 시각 · 깨우기 타이머 · Stop 들어가기
 * Stop 중 살아 있는 것: LSE · RTC · LPUART1(LSE, 9600) · 버튼 EXTI. SRAM 내용은 그대로.
 * 깨면 시스템 클럭은 HSI(리셋 기본과 같음, STOPWUCK = 0)라 다시 맞출 것이 없음. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "stm32h5xx_hal.h"

typedef enum {
    LP_WAKE_TIMER = 1,     /* 정한 시간이 지남 */
    LP_WAKE_OTHER = 2,     /* LoRa 글자 · 버튼 등 다른 인터럽트 */
} lp_wake_t;

HAL_StatusTypeDef lp_init(void);                  /* LSE 켜진 뒤 부름: RTC · Stop 설정 */
lp_wake_t lp_sleep_ms(uint32_t ms);               /* ms 동안 Stop (최대 32 s), 일찍 깨면 LP_WAKE_OTHER */
/* ms 동안 얕은 잠(Sleep — 클럭은 그대로라 주변 장치가 계속 돎). LTE UART(USART6, 115200)는 Stop 중엔 클럭이 없어
 * 글자를 못 받으므로, LTE 가 켜져 있는 동안은 이것으로 쉼 (11/30). 전류는 Stop 보다 훨씬 큼 — LTE 가 켜진 동안만 */
lp_wake_t lp_nap_ms(uint32_t ms);
uint32_t lp_time_unix(void);
uint32_t lp_time_ms(void);                        /* RTC 시각을 ms 로 (32비트라 49일마다 돌아감 — 차이로만 씀, 눈금 약 4 ms) */
uint32_t lp_subsec_ms(void);                      /* RTC 의 초 아래 ms (0–999, 눈금 약 4 ms) — 1 s 주기를 초 경계에 맞출 때 (lowpower.h lp_align_1s) */
HAL_StatusTypeDef lp_set_time_unix(uint32_t t);   /* LoRa 망 시각 등으로 맞출 때 */
extern RTC_HandleTypeDef g_rtc;
