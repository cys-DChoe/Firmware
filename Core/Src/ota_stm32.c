/* 원격 갱신 — 보드 쪽 (설명은 ota_stm32.h)
 *
 * 근거 · 가정 [보드에서 확인할 것은 표시]:
 *   - 은행 바꾸기: 옵션 바이트 SWAP_BANK 를 적고(OPTSR_PRG → OPTSTRT) 리셋해야 적용됨. 실제 적용 값은 FLASH_OPTCR.SWAP_BANK
 *     (리셋 때만 OPTSR_CUR 에서 옮겨 옴). ST 예제 STM32CubeH5 FLASH_SwapBanks 도 OBProgram → OB_Launch → NVIC_SystemReset.
 *   - 지우기의 은행 번호(BKSEL)는 주소가 아니라 실제 은행: 바뀐 상태에서 0x0800_0000 쪽 = 은행 2 (ST 예제 FLASH_EraseProgram GetBank).
 *     [보드에서 확인] 틀려도 돌고 있는 판을 지우지 않게, 받기 전에 빈 섹터 하나로 먼저 확인함 (probe).
 *   - 쓰기: 16 B(128비트)씩, 주소는 16 의 배수, HAL 은 원본을 32비트 4개로 읽음 (stm32h5xx_hal_flash.c FLASH_Program_QuadWord).
 *   - 지운 프로그램 영역은 0xFF 로 읽히고 ECC 오류가 없음 [보드에서 확인]. 쓰다 끊긴 16 B 는 읽을 때 ECC 이중 오류(NMI)가 날 수 있음 →
 *     읽는 동안 nv_edata_guard 로 넘기고 횟수가 늘었으면 '플래시 오류' 로 끝냄 (재시작 안 함).
 *   - 받을 은행은 캐시 안 함(MPU 3번째 구역, main.c mpu_init) — 쓴 뒤 옛 값이 읽히지 않게.
 *   - 서명: PKA 의 ECDSA 검사 (ST 예제 PKA_ECDSA_Verify 와 같은 순서: RNG 를 HSI48 로 켠 뒤 PKA). P-256 은 a = p − 3 →
 *     HAL 에는 부호 1(음수) · 크기 3 으로 넘김. 수는 모두 큰 쪽 먼저 바이트 배열 (HAL 이 워드로 뒤집어 넣음).
 */
#include <stdio.h>
#include <string.h>
#include "ota_stm32.h"
#include "main.h"
#include "nv_edata.h"
#include "wdg.h"

/* ---------- 시험 중 표식 (TAMP BKP4 · BKP5) ---------- */
#define MK_MAGIC       0x4F540000u     /* 위 16비트 "OT": 우리가 적은 칸 */
#define MK_MAGIC_MASK  0xFFFF0000u
#define MK_SWAP        0x00001000u     /* 시험할 판이 켜질 때의 은행 바뀜 상태 (이와 다르면 은행이 안 바뀐 것 = 낡은 표식) */
#define MK_STATE_MASK  0x00000300u
#define MK_TRIAL       0x00000100u
#define MK_ROLLED      0x00000200u
#define MK_NOTED       0x00000400u     /* 되돌림을 이미 알림 — 그 판(BKP5R)은 계속 거절만 (12/1 검수 c-9) */
#define MK_EXPECT      0x00002000u     /* 되돌림 표식에 '되돌린 뒤 은행 상태'(MK_SWAP)가 실려 있음 (12/3 검수 6번) */
#define MK_BOOTS_MASK  0x000000FFu

#define RAM_BASE       0x20000000u
#define RAM_END        0x200A0000u     /* 640 KB */

static void bkp_access(void)
{
    RCC->APB3ENR |= RCC_APB3ENR_RTCAPBEN;     /* TAMP 백업 칸은 RTC APB 시계로 읽고 씀 */
    (void)RCC->APB3ENR;
    PWR->DBPCR |= PWR_DBPCR_DBP;              /* 백업 도메인 쓰기 허용 */
}

/* 받을(지금 안 도는) 은행이 보이는 주소 */
static uint32_t other_base(void)
{
    return FLASH_BASE + FLASH_BANK_SIZE;
}

/* 저쪽 은행에 켤 만한 판이 있나: 벡터 표의 스택 · 시작 주소만 봄 (지운 자리 0xFFFFFFFF · 쓰다 만 자리를 거름) */
static bool other_image_ok(void)
{
    const volatile uint32_t *v = (const volatile uint32_t *)other_base();
    const uint32_t ecc0 = nv_edata_ecc_count();
    nv_edata_guard(true);
    const uint32_t sp = v[0];
    const uint32_t pc = v[1];
    nv_edata_guard(false);
    if (nv_edata_ecc_count() != ecc0) {
        return false;
    }
    return sp > RAM_BASE && sp <= RAM_END && (sp & 3u) == 0u && (pc & 1u) != 0u && pc > FLASH_BASE && pc < FLASH_BASE + FLASH_BANK_SIZE;
}

/* 옵션 바이트 SWAP_BANK 를 swap 으로. 리셋해야 적용됨 (부른 쪽이 리셋). 0 = 적힘.
 * 결과는 적힌 값(OPTSR_CUR)으로 판단 — HAL 이 오류를 돌려줘도 값이 바뀌었으면 다음 리셋에 은행이 바뀌므로 '적힘' 으로 봄 */
static int swap_program(bool swap)
{
    FLASH_OBProgramInitTypeDef ob = {0};
    ob.OptionType = OPTIONBYTE_USER;
    ob.USERType = OB_USER_SWAP_BANK;
    ob.USERConfig = swap ? OB_SWAP_BANK_ENABLE : OB_SWAP_BANK_DISABLE;
    HAL_FLASH_Unlock();
    HAL_FLASH_OB_Unlock();
    /* 저장 자리(EDATA) 설정은 지금 값 그대로 다시 적어 둠 — 적용할 때 '쓸 값' 칸 전부가 같이 들어가므로 */
    FLASH->EDATA1R_PRG = FLASH->EDATA1R_CUR;
    FLASH->EDATA2R_PRG = FLASH->EDATA2R_CUR;
    for (int t = 0; t < 2; t++) {               /* 앞선 일의 오류 표시가 남아 있으면 HAL 이 첫 번을 그냥 실패로 돌려줌 → 지우고, 한 번 더 */
        __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_SR_ERRORS);
        if (HAL_FLASHEx_OBProgram(&ob) == HAL_OK) {
            (void)HAL_FLASH_OB_Launch();
        }
        if (((FLASH->OPTSR_CUR & FLASH_OPTSR_SWAP_BANK) != 0u) == swap) {
            break;
        }
    }
    HAL_FLASH_OB_Lock();
    HAL_FLASH_Lock();
    const bool now = (FLASH->OPTSR_CUR & FLASH_OPTSR_SWAP_BANK) != 0u;
    return now == swap ? 0 : -1;
}

ota_boot_t ota_stm32_boot(void)
{
    ota_boot_t r = {0};
    r.kind = OTA_BOOT_NORMAL;
    bkp_access();
    const uint32_t m = TAMP->BKP4R;
    const uint32_t ver = TAMP->BKP5R;
    const bool swapped = nv_edata_swapped();
    if ((m & MK_MAGIC_MASK) != MK_MAGIC) {
        if (m != 0u) {
            TAMP->BKP4R = 0u;                   /* 깨진 값 → 버림 · 한 번만 알림 (12/1 검수 c 진단) */
            r.drop = OTA_DROP_MAGIC;
            r.drop_mk = m;
            r.drop_ver = ver;
            r.drop_swapped = swapped;
        }
        return r;                               /* 표식 없음 — 보통 켜짐 */
    }
    if ((m & MK_STATE_MASK) == MK_ROLLED) {
        r.refuse_ver = ver;                     /* 되돌린 판은 계속 거절 (12/1 검수 c-9) */
        if ((m & MK_EXPECT) != 0u && ((m & MK_SWAP) != 0u) != swapped) {
            /* 되돌림 표식을 적은 뒤 옵션 바이트를 적기 전에 리셋됨 → 은행이 안 바뀐 채 새 판이 돌고 있음.
             * 전엔 여기서 '되돌림'으로 알리고 새 판이 보호 없이 굳었음 (12/3 검수 6번) → 되돌리기를 다시 함 */
            if (other_image_ok() && swap_program(!swapped) == 0) {
                NVIC_SystemReset();
            }
            r.stuck = true;                     /* 못 함 — 표식을 그대로 두고 다음에 켤 때 다시 해 봄 */
            return r;
        }
        if ((m & MK_NOTED) != 0u) {
            return r;                           /* 이미 알림 — 보통 켜짐 */
        }
        TAMP->BKP4R = MK_MAGIC | MK_ROLLED | MK_NOTED;   /* 한 번만 알림 */
        r.kind = OTA_BOOT_ROLLED;
        r.ver = ver;
        return r;
    }
    if ((m & MK_STATE_MASK) != MK_TRIAL || ((m & MK_SWAP) != 0u) != swapped) {
        TAMP->BKP4R = 0u;                       /* 은행이 안 바뀐 채 남은 표식 (바꾸다 리셋됨) · 모르는 값 → 버림 */
        r.drop = (m & MK_STATE_MASK) != MK_TRIAL ? OTA_DROP_STATE : OTA_DROP_SWAP;   /* 버린 값을 남겨 main 이 로그 · 서버로 (12/1 검수 c 진단) */
        r.drop_mk = m;
        r.drop_ver = ver;
        r.drop_swapped = swapped;
        return r;
    }
    uint32_t boots = (m & MK_BOOTS_MASK) + 1u;
    if (boots > MK_BOOTS_MASK) {
        boots = MK_BOOTS_MASK;
    }
    r.kind = OTA_BOOT_TRIAL;
    r.ver = ver;
    r.boots = (uint8_t)boots;
    if (boots > OTA_TRIAL_BOOTS) {
        /* 확정 없이 너무 여러 번 켜짐 → 옛 판으로. 저쪽에 판이 없으면(지워짐) 갈 곳이 없으므로 이 판으로 굳힘 */
        if (!other_image_ok()) {
            TAMP->BKP4R = 0u;
            r.stuck = true;
            return r;
        }
        /* 되돌린 뒤 은행 상태(!swapped)를 같이 적음 — 옵션 바이트를 적기 전에 리셋되면 다음 켤 때 알아보고 다시 함 (12/3 검수 6번) */
        TAMP->BKP4R = MK_MAGIC | MK_ROLLED | MK_EXPECT | (!swapped ? MK_SWAP : 0u);
        if (swap_program(!swapped) == 0) {
            NVIC_SystemReset();
        }
        r.stuck = true;                         /* 옵션 바이트를 못 적음 → 표식을 그대로 두고 다음에 켤 때 다시 해 봄 */
    }
    TAMP->BKP4R = MK_MAGIC | MK_TRIAL | (swapped ? MK_SWAP : 0u) | boots;
    return r;
}

bool ota_stm32_trial(void)
{
    bkp_access();
    return (TAMP->BKP4R & (MK_MAGIC_MASK | MK_STATE_MASK)) == (MK_MAGIC | MK_TRIAL);
}

void ota_stm32_confirm(void)
{
    if (ota_stm32_trial()) {
        TAMP->BKP4R = 0u;
    }
}

#ifdef OTA_ENABLE
#include "ota_pubkey.h"

#define QW                 16u                                   /* 한 번에 쓰는 크기 (128비트) */
#define PROBE_SECTOR       (OTA_MAX_SIZE / FLASH_SECTOR_SIZE)    /* 받을 자리 바로 뒤 섹터 (56) — 두 은행 모두 비어 있음 */
#define BANK_OTHER(b)      ((b) == FLASH_BANK_1 ? FLASH_BANK_2 : FLASH_BANK_1)

_Static_assert(OTA_MAX_SIZE % FLASH_SECTOR_SIZE == 0u, "받을 자리는 섹터 단위");
_Static_assert(OTA_MAX_SIZE + FLASH_SECTOR_SIZE <= 512u * 1024u, "받을 자리 + 확인 섹터가 1 MB 칩의 은행(512 KB) 안");
_Static_assert(OTA_MAX_SIZE / FLASH_SECTOR_SIZE < 120u, "EDATA 섹터(120–127)와 안 겹침");
_Static_assert(OTA_LINE_BYTES % QW == 0u, "한 줄은 16 B 의 배수");

static bool s_probed;          /* 이번 켜짐에서 받을 은행의 실제 번호를 확인함 */
static uint32_t s_wbank;       /* 그 번호 (FLASH_BANK_1 · 2) */

/* 돌고 있는 판이 차지한 끝 (링커 스크립트: 프로그램 + .data 초기값) */
static uint32_t image_end(void)
{
    extern uint32_t _sidata, _sdata, _edata;
    return (uint32_t)&_sidata + ((uint32_t)&_edata - (uint32_t)&_sdata);
}

/* 받을 은행 읽기 — ECC 이중 오류가 나면 -1 */
static int frd(uint32_t off, uint8_t *b, size_t n)
{
    const uint32_t ecc0 = nv_edata_ecc_count();
    nv_edata_guard(true);
    memcpy(b, (const void *)(other_base() + off), n);
    nv_edata_guard(false);
    return nv_edata_ecc_count() == ecc0 ? 0 : -1;
}

static bool all_ff(const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (b[i] != 0xFFu) {
            return false;
        }
    }
    return true;
}

static bool blank_qw(uint32_t off)
{
    uint8_t b[QW];
    return frd(off, b, sizeof(b)) == 0 && all_ff(b, sizeof(b));
}

/* 16 B 하나 쓰기 (지운 자리에 한 번만). 전부 0xFF 면 안 씀 — 지운 그대로가 같은 값 */
static int qw_program(uint32_t off, const uint8_t *b)
{
    if (all_ff(b, QW)) {
        return 0;
    }
    uint32_t q[4];                              /* HAL 이 32비트 4개로 읽으므로 정렬된 곳에 옮겨서 넘김 */
    memcpy(q, b, sizeof(q));
    return HAL_FLASH_Program(FLASH_TYPEPROGRAM_QUADWORD, other_base() + off, (uint32_t)q) == HAL_OK ? 0 : -1;
}

/* 실제 은행 bank 의 프로그램 섹터 [first, first+n) 지우기. 받을 자리 + 확인 섹터 밖은 절대 안 지움 */
static int sectors_erase(uint32_t bank, uint32_t first, uint32_t n)
{
    if (n == 0u || first > PROBE_SECTOR || n > PROBE_SECTOR + 1u - first) {
        return -1;
    }
    FLASH_EraseInitTypeDef ei = {0};
    uint32_t bad = 0;
    ei.TypeErase = FLASH_TYPEERASE_SECTORS;
    ei.Banks = bank;
    ei.Sector = first;
    ei.NbSectors = n;
    HAL_FLASH_Unlock();
    const HAL_StatusTypeDef st = HAL_FLASHEx_Erase(&ei, &bad);
    HAL_FLASH_Lock();
    return st == HAL_OK ? 0 : -1;
}

/* 받을 은행의 실제 번호 확인 (켠 뒤 한 번): 받을 은행의 빈 섹터(56)에 표를 쓰고, 은행 번호로 그 섹터를 지워 표가 사라지는지 봄.
 * 번호가 가정과 반대면 돌고 있는 은행의 같은 섹터가 지워지는데, 거기도 비어 있음을 먼저 확인하므로(image_end) 해가 없음 →
 * 반대 번호로 다시 해 보고 맞는 쪽을 씀. 둘 다 아니면 받지 않음 */
static int probe(void)
{
    if (s_probed) {
        return 0;
    }
    if (FLASH_BANK_SIZE < OTA_MAX_SIZE + FLASH_SECTOR_SIZE || image_end() > FLASH_BASE + OTA_MAX_SIZE) {
        return -1;
    }
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_SR_ERRORS);   /* 앞선 일의 오류 표시가 남아 있으면 HAL 이 첫 일을 그냥 실패로 돌려줌 */
    const uint32_t off = OTA_MAX_SIZE;
    if (blank_qw(off)) {
        static const uint8_t mark[QW] = {'G', 'M', 'O', 'T', 'p', 'r', 'o', 'b', 'e', 0, 0, 0, 0, 0, 0, 0};
        HAL_FLASH_Unlock();
        const int e = qw_program(off, mark);
        HAL_FLASH_Lock();
        if (e != 0 || blank_qw(off)) {
            return -1;
        }
    }
    uint32_t bank = nv_edata_swapped() ? FLASH_BANK_1 : FLASH_BANK_2;
    for (int t = 0; t < 2; t++) {
        if (sectors_erase(bank, PROBE_SECTOR, 1u) != 0) {
            return -1;
        }
        if (blank_qw(off)) {
            s_wbank = bank;
            s_probed = true;
            if (t != 0) {
                printf("갱신: 받을 은행의 번호가 가정과 반대 — 은행 %u 로 지움\n", bank == FLASH_BANK_1 ? 1u : 2u);
            }
            return 0;
        }
        bank = BANK_OTHER(bank);
    }
    return -1;
}

static int op_erase(void *ctx, uint32_t off, uint32_t len)
{
    (void)ctx;
    if (len == 0u || off >= OTA_MAX_SIZE || len > OTA_MAX_SIZE - off) {
        return -1;
    }
    if (ota_stm32_trial()) {
        return -1;                              /* 시험 중인 판이 확정되기 전엔 되돌아갈 판을 지우지 않음 */
    }
    wdg_kick();
    if (probe() != 0) {
        printf("갱신: 받을 은행을 확인 못 함 — 안 받음\n");
        return -1;
    }
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_SR_ERRORS);
    /* 새 판이 쓸 저장 자리(저쪽 은행 EDATA)는 받기 전에 켜 둠 — 다 받은 뒤에 옵션 바이트에서 막히지 않게 */
    if (off == 0u && !nv_edata_other_enable()) {
        printf("갱신: 저쪽 은행 저장 자리(EDATA)를 못 켬 — 안 받음\n");
        return -1;
    }
    const uint32_t first = off / FLASH_SECTOR_SIZE;
    const uint32_t last = (off + len - 1u) / FLASH_SECTOR_SIZE;
    if (sectors_erase(s_wbank, first, last - first + 1u) != 0) {
        return -1;
    }
    for (uint32_t s = first; s <= last; s++) {
        if (!blank_qw(s * FLASH_SECTOR_SIZE)) {
            return -1;
        }
    }
    return 0;
}

static int op_write(void *ctx, uint32_t off, const uint8_t *b, size_t n)
{
    (void)ctx;
    /* s_probed: 이번 켜짐에서 지운 적이 있어야 씀 */
    if (!s_probed || n == 0u || off % QW != 0u || n % QW != 0u || off >= OTA_MAX_SIZE || n > OTA_MAX_SIZE - off) {
        return -1;
    }
    int e = 0;
    HAL_FLASH_Unlock();
    for (size_t i = 0; i < n && e == 0; i += QW) {
        e = qw_program(off + (uint32_t)i, b + i);
    }
    HAL_FLASH_Lock();
    /* 바로 다시 읽어 대조 (끝에서 해시로 한 번 더 봄) */
    for (size_t i = 0; i < n && e == 0; i += QW) {
        uint8_t chk[QW];
        if (frd(off + (uint32_t)i, chk, sizeof(chk)) != 0 || memcmp(chk, b + i, QW) != 0) {
            e = -1;
        }
    }
    return e;
}

static int op_read(void *ctx, uint32_t off, uint8_t *b, size_t n)
{
    (void)ctx;
    if (off >= OTA_MAX_SIZE || n > OTA_MAX_SIZE - off) {
        return -1;
    }
    return frd(off, b, n);
}

/* ── 서명 검사: ECDSA P-256 (secp256r1), 수는 큰 쪽 먼저 32 B ── */
static const uint8_t P256_P[32] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
};
static const uint8_t P256_A_ABS[32] = {         /* a = −3 (mod p) → 크기 3 · 부호는 따로 */
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03,
};
#define P256_A_SIGN 1u                          /* 1 = 음수 */
static const uint8_t P256_N[32] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xBC, 0xE6, 0xFA, 0xAD, 0xA7, 0x17, 0x9E, 0x84, 0xF3, 0xB9, 0xCA, 0xC2, 0xFC, 0x63, 0x25, 0x51,
};
static const uint8_t P256_GX[32] = {
    0x6B, 0x17, 0xD1, 0xF2, 0xE1, 0x2C, 0x42, 0x47, 0xF8, 0xBC, 0xE6, 0xE5, 0x63, 0xA4, 0x40, 0xF2,
    0x77, 0x03, 0x7D, 0x81, 0x2D, 0xEB, 0x33, 0xA0, 0xF4, 0xA1, 0x39, 0x45, 0xD8, 0x98, 0xC2, 0x96,
};
static const uint8_t P256_GY[32] = {
    0x4F, 0xE3, 0x42, 0xE2, 0xFE, 0x1A, 0x7F, 0x9B, 0x8E, 0xE7, 0xEB, 0x4A, 0x7C, 0x0F, 0x9E, 0x16,
    0x2B, 0xCE, 0x33, 0x57, 0x6B, 0x31, 0x5E, 0xCE, 0xCB, 0xB6, 0x40, 0x68, 0x37, 0xBF, 0x51, 0xF5,
};

/* 1 ≤ v < n 인가 (서명의 r · s 는 이 범위여야 함) */
static bool scalar_ok(const uint8_t v[32])
{
    if (memcmp(v, P256_N, 32) >= 0) {
        return false;
    }
    uint8_t any = 0;
    for (int i = 0; i < 32; i++) {
        any |= v[i];
    }
    return any != 0u;
}

/* PKA 로 한 번 검사. 0 = 맞음 · 1 = 틀림 · -1 = 못 돌림 (RNG · PKA 가 안 켜짐 등).
 * RNG → PKA 순서로 켜고(시계는 stm32h5xx_hal_msp.c), 끝나면 둘 다 끄고 시계 · HSI48 도 끔 */
static int pka_verify(const uint8_t qx[32], const uint8_t qy[32], const uint8_t hash[32], const uint8_t sig[OTA_SIG_LEN])
{
    RNG_HandleTypeDef hrng = {0};
    PKA_HandleTypeDef hpka = {0};
    hrng.Instance = RNG;
    hrng.Init.ClockErrorDetection = RNG_CED_ENABLE;
    hpka.Instance = PKA;
    int res = -1;
    if (HAL_RNG_Init(&hrng) != HAL_OK) {
        (void)HAL_RNG_DeInit(&hrng);
        return -1;
    }
    if (HAL_PKA_Init(&hpka) == HAL_OK) {
        PKA_ECDSAVerifInTypeDef in = {0};
        in.primeOrderSize = 32u;
        in.modulusSize = 32u;
        in.coefSign = P256_A_SIGN;
        in.coef = P256_A_ABS;
        in.modulus = P256_P;
        in.basePointX = P256_GX;
        in.basePointY = P256_GY;
        in.pPubKeyCurvePtX = qx;
        in.pPubKeyCurvePtY = qy;
        in.RSign = sig;
        in.SSign = sig + 32;
        in.hash = hash;
        in.primeOrder = P256_N;
        if (HAL_PKA_ECDSAVerif(&hpka, &in, 5000u) == HAL_OK) {
            res = HAL_PKA_ECDSAVerif_IsValidSignature(&hpka) != 0u ? 0 : 1;
        }
    }
    (void)HAL_PKA_DeInit(&hpka);
    (void)HAL_RNG_DeInit(&hrng);
    return res;
}

static bool pubkey_set(void)
{
    uint8_t any = 0;
    for (int i = 0; i < 32; i++) {
        any |= (uint8_t)(OTA_PUBKEY_X[i] | OTA_PUBKEY_Y[i]);
    }
    return any != 0u;
}

static int op_verify(void *ctx, const uint8_t hash[32], const uint8_t sig[OTA_SIG_LEN])
{
    (void)ctx;
    if (!pubkey_set()) {
        printf("갱신: 공개 키가 없음 (ota_pubkey.h 가 전부 0) — 안 받음\n");
        return -1;                              /* 아무것도 안 받아들임 */
    }
    if (!scalar_ok(sig) || !scalar_ok(sig + 32)) {
        printf("갱신: 서명 값이 범위 밖\n");
        return -1;
    }
    int res = -1;
    for (int t = 0; t < 2 && res < 0; t++) {    /* 못 돌렸을 때만 한 번 더 (틀림은 다시 안 봄) */
        wdg_kick();
        res = pka_verify(OTA_PUBKEY_X, OTA_PUBKEY_Y, hash, sig);
    }
    if (res != 0) {
        printf("갱신: 서명 검사 %s\n", res < 0 ? "못 돌림 (RNG · PKA 가 안 켜짐)" : "틀림");
    }
    return res == 0 ? 0 : -1;
}

/* 은행 바꾸고 다시 켬 — 잘 되면 안 돌아옴. ver = 저쪽에 받아 둔 판 (표식에 적음) */
static int activate(uint32_t ver)
{
    if (ota_stm32_trial() || !other_image_ok()) {
        printf("갱신: 은행 안 바꿈 — %s\n", ota_stm32_trial() ? "시험 중인 판이 아직 확정 전" : "저쪽 은행에 켤 판이 없음");
        return -1;
    }
    /* 새 판이 켜지자마자 쓸 저장 자리: 저쪽 은행의 EDATA 도 켜 둠 (새 판은 켜질 때 우리 기록을 가져감 — nv_edata_import) */
    if (!nv_edata_other_enable()) {
        printf("갱신: 은행 안 바꿈 — 저쪽 은행 저장 자리(EDATA)를 못 켬\n");
        return -1;
    }
    wdg_kick();
    const bool to = !nv_edata_swapped();
    bkp_access();
    TAMP->BKP5R = ver;
    TAMP->BKP4R = MK_MAGIC | MK_TRIAL | (to ? MK_SWAP : 0u);    /* 켠 횟수 0 */
    if (swap_program(to) != 0) {
        TAMP->BKP4R = 0u;
        printf("갱신: 은행 안 바꿈 — 옵션 바이트를 못 적음\n");
        return -1;
    }
    NVIC_SystemReset();
    return -1;                                  /* 안 옴 */
}

static int op_activate(void *ctx)
{
    const ota_t *o = ctx;
    return o != NULL ? activate(o->ver) : -1;
}

void ota_stm32_ops(ota_ops_t *ops, const ota_t *o)
{
    ops->erase = op_erase;
    ops->write = op_write;
    ops->read = op_read;
    ops->verify = op_verify;
    ops->activate = op_activate;
    ops->ctx = (void *)(uintptr_t)o;
}

#if defined(OTA_SELFTEST) && (OTA_SELFTEST > 0)
/* 벤치용 자체 점검 (설명은 ota_stm32.h). 시험 벡터: 누구나 아는 시험용 키로 만든 P-256 서명 — 맥에서 두 가지 방법으로 대조해 둠 */
void ota_stm32_selftest(const ota_boot_t *boot, uint32_t run_ver)
{
    static const uint8_t KAT_QX[32] = {
        0x79, 0x93, 0x2A, 0xCB, 0x9C, 0x4E, 0x3A, 0x17, 0xEA, 0xE4, 0x20, 0x70, 0xC1, 0x94, 0x0C, 0x20,
        0xA9, 0x0D, 0xCA, 0xA7, 0xDB, 0x5D, 0x4D, 0x57, 0x88, 0x11, 0x39, 0x7E, 0x48, 0x65, 0x5A, 0xAC,
    };
    static const uint8_t KAT_QY[32] = {
        0x77, 0x33, 0xFE, 0x95, 0xE7, 0xE0, 0xB9, 0x0E, 0x15, 0xD9, 0x83, 0x4E, 0x99, 0xD2, 0x44, 0x95,
        0xFD, 0xDF, 0xD7, 0xD4, 0xB0, 0xF8, 0x3C, 0xA0, 0xEF, 0x36, 0x9E, 0x3B, 0x71, 0xA3, 0x6A, 0x82,
    };
    static const uint8_t KAT_HASH[32] = {
        0x3A, 0x21, 0x9E, 0xCC, 0x2D, 0xD8, 0x19, 0xE1, 0x67, 0x73, 0x40, 0x0E, 0x5F, 0x0E, 0xA4, 0x3F,
        0xF0, 0x4B, 0x6C, 0xE7, 0x45, 0x23, 0x4F, 0x2E, 0x7D, 0xCA, 0x0E, 0x99, 0xD2, 0x68, 0x89, 0x84,
    };
    static const uint8_t KAT_SIG[OTA_SIG_LEN] = {
        0x95, 0xAF, 0xD0, 0x9D, 0x15, 0x9F, 0x9C, 0x62, 0x31, 0xBE, 0x34, 0xDE, 0x2E, 0x4E, 0xD4, 0x38,
        0x01, 0x72, 0x06, 0xAC, 0xCA, 0x70, 0xD7, 0x20, 0xEC, 0x68, 0x73, 0xA9, 0x71, 0xC6, 0x68, 0xD6,
        0x83, 0x2B, 0xEE, 0x93, 0xC7, 0x31, 0x56, 0xD9, 0x61, 0xA1, 0x1E, 0x21, 0x23, 0xF8, 0xBD, 0x4E,
        0x78, 0x57, 0xF3, 0x0F, 0x74, 0x47, 0x8A, 0x11, 0x2E, 0xBF, 0x7A, 0xD3, 0x9D, 0xF0, 0xDD, 0xE2,
    };
    static const char *const PKA_R[3] = {"못 돌림", "맞음", "틀림"};
    const bool swapped = nv_edata_swapped();
    bkp_access();
    printf("갱신 자체 점검 (OTA_SELFTEST=%d)\n", (int)(OTA_SELFTEST));
    printf("  플래시 %lu KB · 은행 %lu KB · 받을 자리 0x%08lX · 이 판 끝 0x%08lX\n", (unsigned long)(FLASH_SIZE >> 10),
           (unsigned long)(FLASH_BANK_SIZE >> 10), (unsigned long)other_base(), (unsigned long)image_end());
    printf("  은행 바뀜: 적용된 값 %u · 옵션 바이트 %u · EDATA1R 0x%08lX · EDATA2R 0x%08lX · 표식 0x%08lX 0x%08lX\n", (unsigned)swapped,
           (unsigned)((FLASH->OPTSR_CUR & FLASH_OPTSR_SWAP_BANK) != 0u), (unsigned long)FLASH->EDATA1R_CUR,
           (unsigned long)FLASH->EDATA2R_CUR, (unsigned long)TAMP->BKP4R, (unsigned long)TAMP->BKP5R);

    /* 1) 받을 은행의 실제 번호 (가정: 안 바뀜 = 은행 2 · 바뀜 = 은행 1) */
    wdg_kick();
    const unsigned guess = swapped ? 1u : 2u;
    const int pr = probe();
    if (pr == 0) {
        const unsigned got = s_wbank == FLASH_BANK_1 ? 1u : 2u;
        printf("  1) 받을 은행 번호: 은행 %u — 가정(은행 %u)과 %s\n", got, guess, got == guess ? "같음" : "다름 (확인한 번호로 씀)");
        /* 2) 지운 자리는 0xFF 로 읽히고 ECC 오류가 없어야 함  3) 16 B 쓰고 다시 읽기  4) 다시 지우기 */
        const uint32_t e0 = nv_edata_ecc_count();
        const bool blank = blank_qw(OTA_MAX_SIZE + QW);
        printf("  2) 지운 자리 읽기: %s · ECC 오류 %lu 번\n", blank ? "0xFF" : "0xFF 아님", (unsigned long)(nv_edata_ecc_count() - e0));
        static const uint8_t pat[QW] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x0F};
        uint8_t chk[QW];
        HAL_FLASH_Unlock();
        const int pe = qw_program(OTA_MAX_SIZE + QW, pat);
        HAL_FLASH_Lock();
        const int re = frd(OTA_MAX_SIZE + QW, chk, sizeof(chk));
        printf("  3) 16 B 쓰고 다시 읽기: %s\n", pe == 0 && re == 0 && memcmp(chk, pat, QW) == 0 ? "같음" : "다름");
        const int ee = sectors_erase(s_wbank, PROBE_SECTOR, 1u);
        printf("  4) 다시 지우기: %s\n", ee == 0 && blank_qw(OTA_MAX_SIZE + QW) ? "됨" : "안 됨");
    } else {
        printf("  1) 받을 은행 번호: 확인 실패 — 이 상태로는 받지 않음 (은행 크기 · 이 판 크기 · 지우기 확인)\n");
    }

    /* 5) 서명 검사: 맞는 서명은 맞음, 해시 한 비트를 바꾸면 틀림이 나와야 함. 끝난 뒤 시계는 모두 꺼져 있어야 함 */
    wdg_kick();
    uint8_t bad[32];
    memcpy(bad, KAT_HASH, sizeof(bad));
    bad[0] ^= 1u;
    const uint32_t t0 = HAL_GetTick();
    const int v1 = pka_verify(KAT_QX, KAT_QY, KAT_HASH, KAT_SIG);
    const uint32_t t1 = HAL_GetTick();
    const int v2 = pka_verify(KAT_QX, KAT_QY, bad, KAT_SIG);
    printf("  5) 서명 검사(PKA · 시험 벡터): 맞는 서명 → %s · 해시 한 비트 바꿈 → %s · 한 번 %lu ms\n", PKA_R[v1 + 1], PKA_R[v2 + 1],
           (unsigned long)(t1 - t0));
    printf("     끝난 뒤: HSI48 %s · RNG 시계 %s · PKA 시계 %s (모두 꺼짐이어야 함)\n", (RCC->CR & RCC_CR_HSI48ON) != 0u ? "켜짐" : "꺼짐",
           (RCC->AHB2ENR & RCC_AHB2ENR_RNGEN) != 0u ? "켜짐" : "꺼짐", (RCC->AHB2ENR & RCC_AHB2ENR_PKAEN) != 0u ? "켜짐" : "꺼짐");
    printf("  6) 공개 키(ota_pubkey.h): %s\n", pubkey_set() ? "들어 있음" : "아직 없음(전부 0) — 어떤 파일도 안 받음");

#if OTA_SELFTEST >= 2
    /* 7) 돌고 있는 판을 저쪽 은행에 그대로 베껴 쓰고 은행을 바꿈 — 이 번호의 판으로는 한 번만 (BKP6 에 적어 둠: 되풀이하면 옵션 바이트가 닳음) */
    if (boot->kind == OTA_BOOT_NORMAL && !swapped && pr == 0 && TAMP->BKP6R != run_ver) {
        const uint32_t len = (image_end() - FLASH_BASE + QW - 1u) / QW * QW;
        printf("  7) 이 판 %lu B 를 저쪽 은행에 베껴 쓰고 은행을 바꿔 다시 켬 (시험 중으로 켜짐 → 10분 + 보고 = 확정, 4번째 켜짐 = 되돌림)\n",
               (unsigned long)len);
        TAMP->BKP6R = run_ver;
        int e = 0;
        for (uint32_t off = 0; off < len && e == 0; off += FLASH_SECTOR_SIZE) {
            e = op_erase(NULL, off, len - off < FLASH_SECTOR_SIZE ? len - off : FLASH_SECTOR_SIZE);
        }
        for (uint32_t off = 0; off < len && e == 0; off += QW) {
            uint8_t q[QW];
            memcpy(q, (const void *)(FLASH_BASE + off), sizeof(q));
            e = op_write(NULL, off, q, sizeof(q));
            if ((off & 0xFFFu) == 0u) {
                wdg_kick();
            }
        }
        if (e == 0) {
            e = activate(run_ver);              /* 잘 되면 안 돌아옴 */
        }
        printf("     실패 (지우기 · 쓰기 · 바꾸기 중 하나) — 은행은 그대로\n");
    } else {
        printf("  7) 베껴 쓰고 바꾸기: 안 함 (%s)\n", boot->kind != OTA_BOOT_NORMAL ? "시험 중이거나 방금 되돌림" : swapped ? "이미 바뀐 상태" :
               pr != 0 ? "1번 실패" : "이 판으로 이미 한 번 함 — 다시 하려면 cmake 를 다시 돌려 번호를 바꿈");
    }
#else
    (void)boot;
    (void)run_ver;
#endif
}
#endif /* OTA_SELFTEST */
#endif /* OTA_ENABLE */
