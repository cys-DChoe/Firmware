#include "ads1118.h"

#define CFG_SS      0x8000u
#define CFG_MODE_SS 0x0100u
#define CFG_TS      0x0010u
#define CFG_PULLUP  0x0008u     /* DOUT 풀업 켬(기본값) */
#define CFG_NOP_OK  0x0002u     /* NOP = 01: 설정을 씀 */
#define CFG_RSV     0x0001u
#define CFG_NOP_RD  0x0000u     /* NOP = 00: 설정을 안 바꾸고 결과만 읽음 */

uint16_t ads1118_cfg_adc(uint8_t mux, uint8_t pga, uint8_t dr)
{
    return (uint16_t)(CFG_SS | (uint16_t)(mux & 7u) << 12 | (uint16_t)(pga & 7u) << 9 | CFG_MODE_SS
                      | (uint16_t)(dr & 7u) << 5 | CFG_PULLUP | CFG_NOP_OK | CFG_RSV);
}

uint16_t ads1118_cfg_temp(uint8_t dr)
{
    return (uint16_t)(CFG_SS | CFG_MODE_SS | (uint16_t)(dr & 7u) << 5 | CFG_TS | CFG_PULLUP | CFG_NOP_OK | CFG_RSV);
}

uint32_t ads1118_conv_ms(uint8_t dr)
{
    static const uint16_t sps[8] = {8, 16, 32, 64, 128, 250, 475, 860};
    /* 한 번 변환 = 1/SPS, 칩 안 발진기 오차(±10 %) 여유로 1.2배 + 1 ms */
    return (uint32_t)(1200u / sps[dr & 7u]) + 1u + ((1200u % sps[dr & 7u]) ? 1u : 0u);
}

double ads1118_temp_c(int16_t raw) { return (double)(raw >> 2) * 0.03125; }   /* 14비트 왼쪽 정렬, 부호 유지 */

double ads1118_uv(int16_t raw, uint8_t pga)
{
    static const double fsr_mv[8] = {6144.0, 4096.0, 2048.0, 1024.0, 512.0, 256.0, 256.0, 256.0};
    return (double)raw * fsr_mv[pga & 7u] * 1000.0 / 32768.0;
}

bool ads1118_is_open(int16_t raw) { return raw >= ADS1118_OPEN_CODE || raw <= -ADS1118_OPEN_CODE; }

int ads1118_read(const ads1118_bus_t *b, uint16_t cfg, int16_t *raw)
{
    uint8_t tx[2] = {(uint8_t)(cfg >> 8), (uint8_t)cfg};
    uint8_t rx[2];
    if (b->xfer(b->ctx, tx, rx, 2) != 0) {
        return -1;
    }
    const uint8_t dr = (uint8_t)((cfg >> 5) & 7u);
    b->delay_ms(b->ctx, ads1118_conv_ms(dr));
    /* 결과 읽기: 같은 설정에서 SS · NOP 만 빼서 보냄(새 변환 시작 안 함, 설정도 안 바꿈) */
    const uint16_t rd = (uint16_t)((cfg & ~(0x8000u | 0x0006u)) | CFG_NOP_RD);
    tx[0] = (uint8_t)(rd >> 8);
    tx[1] = (uint8_t)rd;
    if (b->xfer(b->ctx, tx, rx, 2) != 0) {
        return -1;
    }
    *raw = (int16_t)(uint16_t)((uint16_t)rx[0] << 8 | rx[1]);
    return 0;
}
