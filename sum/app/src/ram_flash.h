/* DK 시제품용 RAM 플래시 — P25Q64 처럼 SPI 명령(03 · 02 · 20 · 05 · 06 · 9F · B9 · AB)을 받음. 전원이 꺼지면 사라짐 */
#pragma once
#include "w25q.h"

#define RAM_FLASH_SECTORS 5u   /* 메타 1 + 기록 4 = 2,040건 */
extern const spi_dev_t ram_flash_dev;
