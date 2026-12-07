/* LoRa 가입 키 — 이 파일을 secrets.h 로 복사해 값을 넣음. secrets.h 는 저장소에 안 올라감(.gitignore).
 * 계량기마다 키가 다름: 망 서버(ChirpStack 등)에 기기를 등록할 때 받은 값.
 * 한 번 넣고 켜면 외부 플래시 설정에 저장되므로, 그 뒤엔 secrets.h 가 없어도 됨. */
#pragma once

#include <stdint.h>

/* LTE UDP 보고 키 (12/7) 는 손으로 안 넣음: python3 bench/server/gm_udp.py newkey <DevEUI 16진>
 * → 32 B 를 새로 만들어 수신기 쪽 udp_keys.json 과 secrets.h 끝(SECRETS_HAVE_UDP_KEY · SECRET_UDP_KEY)에 같이 넣음. 기기마다 다른 키 */
#define SECRETS_HAVE_LORA_KEYS 1
static const uint8_t SECRET_DEV_EUI[8] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t SECRET_APP_EUI[8] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t SECRET_APP_KEY[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                           0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
