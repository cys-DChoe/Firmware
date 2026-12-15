/* main.c ↔ ble.c 사이 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "sumlog.h"
#include "sumproto.h"

#define SUM_FW_VERSION 0x0001u   /* 0.1 */

extern sumlog_t sum_log;
extern struct k_mutex sum_lock;   /* sum_log 을 만질 때 */

void sum_fill_status(sumstatus_t *s);
void sum_set_time(uint32_t unix_s);
void sum_beep(uint32_t times);
int sum_ble_start(void);
