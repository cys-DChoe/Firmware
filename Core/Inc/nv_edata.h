/* nvlog 를 MCU 내장 고내구 데이터 플래시(EDATA)에 올리는 연결 — BOM 메모 "적산 · 설정 · 키는 MCU 안 고내구 데이터 플래시"
 *
 * 근거 (RM0481 7장 · ST 예제 STM32CubeH5 FLASH_EDATA_EraseProgram · ST 커뮤니티 답):
 *   - 1 MB 판(H563ZG)도 EDATA 는 은행마다 섹터 120–127 이고 코드 섹터 0–63 과 겹치지 않음 (RM0481 그림 26)
 *   - 은행 1 EDATA = 0x0900_0000–0x0900_BFFF, 섹터 하나 6 KB(0x1800): 섹터 120 = 0x0900_0000 … 127 = 0x0900_A800
 *   - 옵션 바이트 EDATA1R: 마지막 N 섹터를 EDATA 로 (N = 4 → 섹터 124–127 = 0x0900_6000–0x0900_BFFF)
 *   - 지우기 = 보통 섹터 지우기에 120+k, 쓰기 = 16비트(FLASH_TYPEPROGRAM_HALFWORD_EDATA), 읽기 16 · 32비트만
 *   - 한 번도 안 쓴 16비트를 읽으면 ECC 이중 오류 → NMI, 읽힌 값은 0xFFFF, ECCDR = 0xFFFF (NMI 에서 지우고 돌아감)
 *   - 16비트마다 6비트 ECC → 지운 뒤 한 번만 씀
 *
 * 원격 갱신(12/1, ota_stm32.c)으로 은행이 바뀌면(SWAP_BANK) EDATA 주소도 같이 바뀜 (RM0481 7.3.10):
 *   돌고 있는 판이 보는 낮은 주소 0x0900_0000–0x0900_BFFF = 지금 0x0800_0000 에 올라온 은행의 EDATA ("우리 쪽")
 *   높은 주소 0x0900_C000–0x0901_7FFF = 다른 은행의 EDATA ("저쪽")
 *   지우기 · 옵션 바이트의 은행 번호(FLASH_BANK_1 · 2)는 주소가 아니라 실제 은행 (ST 예제 FLASH_EraseProgram 의 GetBank) [보드에서 확인]
 * → 우리 쪽은 늘 0x0900_6000 으로 읽고 쓰고, 지울 때만 실제 은행 번호를 고름. 은행을 한 번도 안 바꾼 보드는 예전과 똑같이 은행 1.
 * 설정 · 누적은 은행마다 따로 남으므로, 켤 때 저쪽 기록이 더 새것이면 우리 쪽으로 옮김 (nv_edata_import).
 */
#pragma once

#include <stdbool.h>
#include "nvlog.h"

#define NV_EDATA_SECTORS       4u          /* 은행 1 마지막 4섹터 = 124–127 */
#define NV_EDATA_SECTOR_SIZE   0x1800u     /* 6 KB */
#define NV_EDATA_BASE_ADDR     (0x09000000u + (8u - NV_EDATA_SECTORS) * NV_EDATA_SECTOR_SIZE)   /* 0x0900_6000 */
#define NV_EDATA_FIRST_SECTOR  (128u - NV_EDATA_SECTORS)                                          /* 124 */
#define NV_EDATA_OTHER_SHIFT   0xC000u     /* 저쪽 은행의 같은 자리 = + 48 KB (0x0901_2000) */

/* nvlog 안의 자리 (위 4섹터 안에서의 오프셋) */
#define NV_EDATA_SETTINGS_BASE 0u
#define NV_EDATA_COUNTER_BASE  (2u * NV_EDATA_SECTOR_SIZE)

typedef enum {
    NV_EDATA_READY = 0,
    NV_EDATA_FAILED,
} nv_edata_state_t;

/* EDATA 가 켜져 있는지 보고 아니면 옵션 바이트로 켬(처음 한 번). 캐시 안 하기(MPU)는 main.c mpu_init() 가 먼저 해 둠. */
nv_edata_state_t nv_edata_init(void);
void nv_edata_ops(flash_ops_t *ops);
/* NMI 에서 부름: EDATA 의 안 쓴 칸 · 깨진 칸 읽기로 난 ECC 이중 오류면 지우고 true. 다른 곳 오류면 false */
bool nv_edata_nmi(void);

/* ── 은행 바꾸기(원격 갱신)와 같이 쓰는 것 ── */
/* 지금 은행이 바뀌어 있나 (실제로 적용된 값 FLASH_OPTCR.SWAP_BANK — 옵션 바이트는 리셋 뒤에 적용됨) */
bool nv_edata_swapped(void);
/* 저쪽 은행의 같은 자리 (읽기만 — 쓰기 · 지우기는 -1). 저쪽 EDATA 가 꺼져 있으면 읽지 말 것 (nv_edata_other_ready) */
void nv_edata_other_ops(flash_ops_t *ops);
bool nv_edata_other_ready(void);
/* 저쪽 은행 마지막 4섹터도 EDATA 로 켬 (은행을 바꾸기 전에 — 새 판이 켜지자마자 저장 자리를 쓸 수 있게). 우리 쪽 설정 · 내용은 안 건드림 */
bool nv_edata_other_enable(void);
/* 켤 때: 저쪽 은행의 base 자리 기록이 own 보다 새것(순번 큼)이면 own 에 옮겨 적음. own 은 nvlog_mount 를 마친 것.
 * 순번을 저쪽 뒤로 이어 가므로 은행을 오가도 '순번 큰 것이 새것' 이 유지됨. 1 = 옮김 · 0 = 그대로 · -1 = 실패 */
int nv_edata_import(nvlog_t *own, uint32_t base);
/* 내장 플래시 프로그램 영역(받아 둔 새 판)을 읽는 동안: ECC 이중 오류가 나도 재시작하지 않고 세기만 함 → 읽은 쪽이 횟수로 판단 */
void nv_edata_guard(bool on);
uint32_t nv_edata_ecc_count(void);
