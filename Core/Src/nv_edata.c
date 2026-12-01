#include <stdio.h>
#include "main.h"
#include "nv_edata.h"

#define AREA_BYTES (NV_EDATA_SECTORS * NV_EDATA_SECTOR_SIZE)
#define BANK_OTHER(b) ((b) == FLASH_BANK_1 ? FLASH_BANK_2 : FLASH_BANK_1)

static volatile uint32_t s_ecc_reads;     /* 안 쓴 칸 · 깨진 칸을 읽어 난 ECC 오류 수 (로그용) */
static volatile bool s_reading;           /* rd() 가 EDATA 를 읽는 중 */
static volatile bool s_guard;             /* 받아 둔 새 판(프로그램 영역)을 읽는 중 — nv_edata_guard */
static bool s_bank_flip;                  /* 지우기의 은행 번호가 가정과 반대로 드러남 (er 참고) */

static int rd(void *ctx, uint32_t off, uint8_t *b, size_t n);

bool nv_edata_swapped(void)
{
    return (FLASH->OPTCR & FLASH_OPTCR_SWAP_BANK) != 0u;
}

/* 우리 쪽(낮은 주소)에 올라와 있는 실제 은행 */
static uint32_t own_bank(void)
{
    return nv_edata_swapped() ? FLASH_BANK_2 : FLASH_BANK_1;
}

/* 그 은행의 마지막 4섹터(124–127)가 EDATA 로 켜져 있나 */
static bool edata_on(uint32_t bank)
{
    const uint32_t r = bank == FLASH_BANK_1 ? FLASH->EDATA1R_CUR : FLASH->EDATA2R_CUR;
    return (r & FLASH_EDATAR_EDATA_EN) != 0u && (r & FLASH_EDATAR_EDATA_STRT) + 1u >= NV_EDATA_SECTORS;
}

/* ctx: NULL = 우리 쪽 · 그 밖 = 저쪽 은행 (읽기만) */
static uint32_t abs_addr(const void *ctx, uint32_t off)
{
    return NV_EDATA_BASE_ADDR + (ctx != NULL ? NV_EDATA_OTHER_SHIFT : 0u) + off;
}

/* 16비트씩만 읽음 (8 · 64비트 읽기는 버스 오류) */
static int rd(void *ctx, uint32_t off, uint8_t *b, size_t n)
{
    if ((off & 1u) != 0u || (n & 1u) != 0u || off + n > AREA_BYTES) {
        return -1;
    }
    s_reading = true;
    for (size_t i = 0; i < n; i += 2u) {
        const uint16_t v = *(volatile const uint16_t *)abs_addr(ctx, off + (uint32_t)i);
        b[i] = (uint8_t)v;
        b[i + 1u] = (uint8_t)(v >> 8);
    }
    s_reading = false;
    return 0;
}

static int pg(void *ctx, uint32_t off, const uint8_t *b, size_t n)
{
    if (ctx != NULL || (off & 1u) != 0u || (n & 1u) != 0u || off + n > AREA_BYTES) {
        return -1;
    }
    int e = 0;
    HAL_FLASH_Unlock();
    for (size_t i = 0; i < n && e == 0; i += 2u) {
        const uint16_t hw = (uint16_t)(b[i] | b[i + 1u] << 8);
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD_EDATA, abs_addr(NULL, off + (uint32_t)i), (uint32_t)&hw) != HAL_OK) {
            e = -1;
        }
    }
    HAL_FLASH_Lock();
    return e;
}

/* 실제 은행 bank 의 EDATA 섹터 하나를 지움. 그 은행의 EDATA 가 꺼져 있으면 안 지움 —
 * 2 MB 칩에선 같은 번호(124–127)가 프로그램 섹터라 엉뚱한 곳이 지워짐 */
static int erase_one(uint32_t bank, uint32_t sector)
{
    if (!edata_on(bank)) {
        return -1;
    }
    FLASH_EraseInitTypeDef ei = {0};
    uint32_t bad = 0;
    ei.TypeErase = FLASH_TYPEERASE_SECTORS;
    ei.Banks = bank;
    ei.Sector = sector;                     /* 보통 섹터 번호 120–127 로 지움 */
    ei.NbSectors = 1;
    HAL_FLASH_Unlock();
    const HAL_StatusTypeDef st = HAL_FLASHEx_Erase(&ei, &bad);
    HAL_FLASH_Lock();
    return st == HAL_OK ? 0 : -1;
}

/* 우리 쪽 섹터가 비었나: 칸마다 머리 8 B 만 봄 (nvlog 가 빈 칸을 가리는 방식과 같음) */
static bool sector_blank(uint32_t off)
{
    for (uint32_t k = 0; k < NV_EDATA_SECTOR_SIZE; k += NVLOG_REC_SIZE) {
        uint8_t h[NVLOG_HDR];
        if (rd(NULL, off + k, h, sizeof(h)) != 0) {
            return false;
        }
        for (size_t i = 0; i < sizeof(h); i++) {
            if (h[i] != 0xFFu) {
                return false;
            }
        }
    }
    return true;
}

static int er(void *ctx, uint32_t off)
{
    if (ctx != NULL || off % NV_EDATA_SECTOR_SIZE != 0u || off >= AREA_BYTES) {
        return -1;
    }
    const uint32_t sector = NV_EDATA_FIRST_SECTOR + off / NV_EDATA_SECTOR_SIZE;
    uint32_t bank = own_bank();
    if (s_bank_flip) {
        bank = BANK_OTHER(bank);
    }
    if (erase_one(bank, sector) != 0) {
        return -1;
    }
    if (sector_blank(off)) {
        return 0;
    }
    /* 지웠다는데 우리 쪽이 그대로 = 다른 은행의 같은 섹터가 지워진 것 (은행 번호가 가정과 반대 — 은행을 바꾼 뒤에만 생길 수 있음).
     * 반대쪽으로 한 번 더 지우고, 그 뒤로는 그쪽 번호를 씀. 저쪽 기록은 우리 것보다 낡은 사본이라 잃어도 됨 */
    bank = BANK_OTHER(bank);
    if (erase_one(bank, sector) != 0 || !sector_blank(off)) {
        return -1;
    }
    s_bank_flip = !s_bank_flip;
    printf("저장: EDATA 지우기의 은행 번호가 가정과 반대 — 은행 %u 로 지움\n", bank == FLASH_BANK_1 ? 1u : 2u);
    return 0;
}

void nv_edata_ops(flash_ops_t *ops)
{
    ops->read = rd;
    ops->program = pg;
    ops->erase = er;
    ops->sector_size = NV_EDATA_SECTOR_SIZE;
    ops->ctx = NULL;
}

void nv_edata_other_ops(flash_ops_t *ops)
{
    nv_edata_ops(ops);
    ops->ctx = ops;                         /* NULL 이 아니면 저쪽 — pg · er 는 거절 */
}

bool nv_edata_other_ready(void)
{
    return edata_on(BANK_OTHER(own_bank()));
}

/* 실제 은행 bank 의 마지막 4섹터를 EDATA 로 (옵션 바이트). 적용돼도 MCU 는 다시 켜지지 않음 — 바로 읽어 확인 */
static bool ob_edata(uint32_t bank, bool keep_other)
{
    FLASH_OBProgramInitTypeDef w = {0};
    w.OptionType = OPTIONBYTE_EDATA;
    w.Banks = bank;
    w.EDATASize = NV_EDATA_SECTORS;
    HAL_FLASH_Unlock();
    HAL_FLASH_OB_Unlock();
    if (keep_other) {
        /* 다른 은행 칸은 지금 값 그대로 다시 적어 둠 — 적용할 때 '쓸 값' 칸 전부가 같이 들어가므로 */
        if (bank == FLASH_BANK_1) {
            FLASH->EDATA2R_PRG = FLASH->EDATA2R_CUR;
        } else {
            FLASH->EDATA1R_PRG = FLASH->EDATA1R_CUR;
        }
    }
    const HAL_StatusTypeDef st = HAL_FLASHEx_OBProgram(&w);
    if (st == HAL_OK) {
        HAL_FLASH_OB_Launch();              /* 옵션 바이트 적용 */
    }
    HAL_FLASH_OB_Lock();
    HAL_FLASH_Lock();
    FLASH_OBProgramInitTypeDef chk = {0};
    chk.Banks = bank;
    HAL_FLASHEx_OBGetConfig(&chk);
    return st == HAL_OK && chk.EDATASize == NV_EDATA_SECTORS;
}

bool nv_edata_other_enable(void)
{
    const uint32_t other = BANK_OTHER(own_bank());
    if (edata_on(other)) {
        return true;
    }
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_SR_ERRORS);   /* 앞선 일의 오류 표시가 남아 있으면 HAL 이 그냥 실패로 돌려줌 */
    return ob_edata(other, true) && edata_on(other);
}

nv_edata_state_t nv_edata_init(void)
{
    /* 우리 쪽에 올라온 은행 — 은행을 안 바꾼 보드는 은행 1 (예전과 같음) */
    const uint32_t bank = own_bank();
    FLASH_OBProgramInitTypeDef ob = {0};
    ob.Banks = bank;
    HAL_FLASHEx_OBGetConfig(&ob);
    if ((ob.OptionType & OPTIONBYTE_EDATA) == 0u || ob.EDATASize != NV_EDATA_SECTORS) {
        /* 처음 한 번: 마지막 4섹터를 EDATA 로 */
        if (!ob_edata(bank, false)) {
            return NV_EDATA_FAILED;
        }
    }
    /* 캐시 안 하기(MPU)는 main.c mpu_init() 에서 켜자마자 함 */
    return NV_EDATA_READY;
}

int nv_edata_import(nvlog_t *own, uint32_t base)
{
    if (!nv_edata_other_ready()) {
        return 0;                           /* 저쪽 EDATA 가 꺼져 있음 = 은행을 바꾼 적 없는 보드 */
    }
    flash_ops_t oo;
    nvlog_t other;
    nv_edata_other_ops(&oo);
    if (nvlog_mount(&other, &oo, base) != NVLOG_OK || !other.has_last) {
        return 0;
    }
    if (own->has_last && own->next_seq >= other.next_seq) {
        return 0;                           /* 우리 것이 새것이거나 같음 */
    }
    uint8_t d[NVLOG_MAX_DATA];
    size_t got = 0;
    if (nvlog_load(&other, d, sizeof(d), &got) != NVLOG_OK || got > sizeof(d)) {
        return -1;
    }
    own->next_seq = other.next_seq;         /* 저쪽 마지막 순번 다음부터 */
    return nvlog_save(own, d, got) == NVLOG_OK ? 1 : -1;
}

void nv_edata_guard(bool on)
{
    s_guard = on;
}

uint32_t nv_edata_ecc_count(void)
{
    return s_ecc_reads;
}

bool nv_edata_nmi(void)
{
    if (__HAL_FLASH_GET_FLAG(FLASH_FLAG_ECCD) == 0u) {
        return false;
    }
    if (READ_BIT(FLASH->ECCDETR, FLASH_ECCR_DATA_ECC) == 0u && !s_reading && !s_guard) {
        /* EDATA 가 아닌 곳(프로그램 · OTP 등)의 이중 오류 — 넘기지 않고 오류 재시작 (11/18 검수).
         * rd() 가 읽는 중이면 칩이 '데이터 영역' 표시를 안 세워도 넘김 — 빈 칸 읽기로 켜자마자 재시작이 되풀이되지 않게 (11/18 6차 검수).
         * 받아 둔 새 판을 읽는 중(s_guard)에도 넘김 — 쓰다 끊긴 줄이면 읽은 쪽이 횟수를 보고 '플래시 오류' 로 끝냄 */
        return false;
    }
    /* RM0481: ECCD 면 ICACHE 를 무효화. 안 쓴 칸이면 ECCDR = 0xFFFF, 아니면 쓰다 끊긴 칸 —
     * 둘 다 읽힌 값으로 CRC 가 틀려 nvlog 가 버리므로 여기선 지우고 돌아감 */
    HAL_ICACHE_Invalidate();
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ECCD);
    s_ecc_reads++;
    return true;
}
