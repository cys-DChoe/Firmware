/* 원격 갱신 — 보드 쪽 (STM32H563, 12/1). 받기 · 검사 흐름은 ota.c, 여기는 플래시 · 서명 · 은행 바꾸기.
 *
 * 자리: 내장 플래시는 은행 둘. 돌고 있는 판은 늘 0x0800_0000 에서 보이고, 새 판은 그 뒤 은행(0x0800_0000 + 은행 크기)에 받음.
 *   다 받아 서명이 맞으면 옵션 바이트 SWAP_BANK 를 뒤집고 리셋 → 두 은행의 주소가 서로 바뀌어 새 판이 0x0800_0000 에서 켜짐.
 *   두 판 모두 0x0800_0000 용으로 링크한 같은 꼴 (따로 빌드할 것 없음).
 *
 * 시험 켜기 → 확정 · 되돌리기 (표식은 RTC 백업 칸 TAMP BKP4 · BKP5 — wdg_stm32.c 가 BKP0–3 을 씀, BKP6 은 자체 점검 2 가 씀):
 *   은행을 바꾸기 직전 "시험 중 · 판 번호 · 켠 횟수 0" 을 적음.
 *   켤 때마다(main 맨 앞, ota_stm32_boot) 횟수 +1. 확정 없이 OTA_TRIAL_BOOTS 번을 넘겨 또 켜지면 은행을 되돌리고 리셋.
 *   10분 돌고 보고가 한 번이라도 나가면 main 이 ota_stm32_confirm 으로 표식을 지움.
 *   새 판이 멈추면 워치독(30 s)이 다시 켜므로 횟수에 잡힘 — 그래서 main 은 워치독을 맨 먼저 켬.
 *   표식은 백업 영역이라 리셋에는 남고, 셀을 빼면 지워짐(= 그때 돌던 판으로 굳음).
 * 이 켤 때 확인 · 확정 · 되돌리기는 OTA_ENABLE 을 끈 빌드에도 들어감: 은행 바꿈과 표식은 칩에 남아서,
 *   원격 갱신으로 도착한 판이 어떤 빌드든 되돌릴 길이 있어야 하기 때문. 표식이 없으면 백업 칸 하나를 읽고 끝 (하는 일 없음).
 * 받기 · 쓰기 · 서명 검사 · 은행 바꾸기(ota_stm32_ops)는 OTA_ENABLE 빌드에만.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "ota.h"

#define OTA_TRIAL_BOOTS  3u      /* 확정 없이 이만큼까지 켜 봄 — 그다음 켜질 때 되돌림 */
#define OTA_CONFIRM_S    600u    /* 켠 뒤 이만큼 돌고 보고가 나가야 확정 */

typedef enum {
    OTA_BOOT_NORMAL = 0,     /* 표식 없음 */
    OTA_BOOT_TRIAL,          /* 새 판으로 켜져 지켜보는 중 (ver = 받을 때 알린 판, boots = 이번 포함 켠 횟수) */
    OTA_BOOT_ROLLED,         /* 지난번에 되돌려서 옛 판으로 켜짐 (ver = 되돌린 판) */
} ota_boot_kind_t;

typedef struct {
    ota_boot_kind_t kind;
    uint32_t ver;
    uint8_t boots;
    bool stuck;              /* 되돌려야 하는데 못 함 (저쪽 은행에 판이 없음 · 옵션 바이트 실패) — 이 판으로 계속 */
} ota_boot_t;

/* 켠 직후 한 번 (HAL_Init · mpu_init 뒤, 다른 것보다 먼저). 되돌릴 때는 안 돌아옴 (리셋) */
ota_boot_t ota_stm32_boot(void);
bool ota_stm32_trial(void);          /* 시험 중 표식이 있나 */
void ota_stm32_confirm(void);        /* 시험 중 표식 지움 = 이 판으로 확정 */

#ifdef OTA_ENABLE
/* ota_init 에 넘길 보드 기능. o = 그 ota_t (은행을 바꿀 때 받은 판 번호를 표식에 적으려고 읽음) */
void ota_stm32_ops(ota_ops_t *ops, const ota_t *o);
#if defined(OTA_SELFTEST) && (OTA_SELFTEST > 0)
/* 벤치용 (-DOTA_ENABLE=ON -DOTA_SELFTEST=1 또는 2, 끝나면 0 으로 다시 빌드) — 켤 때 로그 뒤에 한 번 부름:
 *   1: 보드 쪽 가정을 하나씩 확인해 로그로 — 받을 은행 번호 · 지운 자리 읽기 · 쓰고 읽기 · 서명 검사(시험 벡터) · 시계 끄기.
 *      받을 은행의 빈 섹터 하나(받을 자리 바로 뒤)만 쓰고 지움. 은행은 안 바꿈. LTE · 센서 · 외부 플래시 없이도 됨 (Nucleo 에서도).
 *   2: 1 에 더해, 돌고 있는 판을 저쪽 은행에 그대로 베껴 쓰고 은행을 바꿔 다시 켬 — 서버 · 서명 없이
 *      바꾸기 · 켠 횟수 · 확정 · 되돌리기 · 저장 자리 가져오기를 시험. 같은 번호의 판으로는 한 번만 함 (BKP6) */
void ota_stm32_selftest(const ota_boot_t *boot, uint32_t run_ver);
#endif
#endif
