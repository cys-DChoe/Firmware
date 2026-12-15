/* 보드마다 다른 부분 — hw_dk.c (nRF52 DK 시제품) · hw_sum.c (SUM v0.1 실제 보드) 중 하나가 빌드됨 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "sumrec.h"
#include "w25q.h"

int sum_hw_init(void);                                  /* 핀 · 버스 준비 + 칩 응답 확인(로그). 0 = 정상 */
const spi_dev_t *sum_hw_flash(uint32_t *rec_sectors);   /* 저장 칩과 기록 섹터 수(메타 섹터 빼고) */
/* 한 번 재서 기록 한 건을 채움 (i = 켠 뒤 몇 번째) */
void sum_hw_sample(uint32_t i, uint32_t time_s, bool time_unset, sumrec_t *r);
uint16_t sum_hw_batt_mv(void);
void sum_hw_beep(void);                                 /* 짧게 한 번 (약 150 ms) */
