/* SUM 블루투스 규약 (버전 1) — 설계 문서 4절. 계산만 하고 블루투스 자체는 모름(앱이 이어 붙임)
 *
 * 서비스 1개, 특성 3개 (UUID 는 sum/app/src/ble.c):
 *   상태(읽기) 36 B, 작은 쪽 먼저:
 *     0 규약 버전(1) · 1 기록 형식(1) · 2–3 펌웨어 버전(상위 = 큰 번호, 하위 = 작은 번호) · 4–11 device_id ·
 *     12–15 log_id · 16–19 기기 시각 · 20–23 가장 오래된 번호 · 24–27 다음 번호(가장 새 것 + 1) ·
 *     28–31 확인받은 다음 번호 · 32–33 전지 mV · 34 표시(비트0 시각 미확정 · 비트1 지금 받는 중) · 35 예비 0
 *   명령(쓰기), 첫 바이트가 명령:
 *     01 시각 맞춤      + 유닉스 시각 4 B
 *     02 범위 요청      + 첫 번호 4 B + 건수 4 B   → 데이터 특성으로 묶음을 연달아 알림
 *     03 확인           + 받은 다음 번호 4 B       (그 앞 번호는 폰에 저장됨)
 *     04 부저           + 횟수 1 B
 *     05 멈춤                                       (보내던 범위 요청 그만)
 *   데이터(알림): 묶음 = 첫 번호 4 B + 기록 n건 × 8 B. n 은 연결의 MTU 로 정함, 끝 묶음은 더 짧을 수 있음
 *     없는 번호 자리는 FFh × 8 (상태 바이트 비트 7 = 1 → 웹은 없는 것으로 봄)
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define SUMPROTO_VERSION     1u
#define SUMPROTO_STATUS_LEN  36u
#define SUMPROTO_CHUNK_HDR   4u
#define SUMPROTO_RANGE_MAX   (60u * 24u * 400u)   /* 한 번 요청 최대 400일치 */

typedef enum {
    SUMCMD_SET_TIME = 0x01,
    SUMCMD_RANGE = 0x02,
    SUMCMD_ACK = 0x03,
    SUMCMD_BEEP = 0x04,
    SUMCMD_STOP = 0x05,
} sumcmd_op_t;

typedef struct {
    sumcmd_op_t op;
    uint32_t a;       /* 시각 · 첫 번호 · 확인 번호 · 부저 횟수 */
    uint32_t b;       /* 건수 */
} sumcmd_t;

typedef struct {
    uint16_t fw_version;
    uint8_t device_id[8];
    uint32_t log_id;
    uint32_t device_time;
    uint32_t oldest_seq;
    uint32_t next_seq;
    uint32_t ack_next;
    uint16_t batt_mv;
    bool time_unset;
    bool sending;
} sumstatus_t;

void sumproto_status(const sumstatus_t *s, uint8_t out[SUMPROTO_STATUS_LEN]);
/* 명령 풀기. 길이 · 값이 틀리면 false */
bool sumproto_parse(const uint8_t *in, uint32_t len, sumcmd_t *out);
/* 알림 한 번(ATT 값 최대 mtu − 3 B)에 들어가는 기록 수 */
uint32_t sumproto_recs_per_chunk(uint32_t mtu);
/* 범위 요청을 오래된 ~ 다음 번호 안으로 자름. 남는 게 없으면 false */
bool sumproto_clip_range(uint32_t oldest, uint32_t next, uint32_t *first, uint32_t *count);
/* 묶음 머리 쓰기 (뒤 기록은 부르는 쪽이 sumlog_read 로 채움) */
void sumproto_chunk_hdr(uint32_t first_seq, uint8_t out[SUMPROTO_CHUNK_HDR]);
