#!/bin/zsh
# STLINK 로 펌웨어 넣기: ./tools/flash.sh [elf 경로]  (기본 = PCB3_2 판)
# 원격 갱신(OTA)으로 은행이 바뀌어 있으면(SWAP_BANK = 1) 굽지 않음 — 그 상태로 구우면 도구가 다른 은행을 지워 플래시가 깨질 수 있음 (12/1)
#   되돌리기: "$STM32_PRG_CLI" -c port=SWD mode=UR -ob SWAP_BANK=0  (다시 켜지면 은행 1 판이 돌고 저장값을 가져옴) → 그 뒤 다시 굽기
set -euo pipefail
source ~/toolchains/env.sh
ELF="${1:-build.nosync/gasmeter_pcb3_2.elf}"   # 다음 판: build.nosync/gasmeter_pcb3_3.elf
[[ -f "$ELF" ]] || { echo "빌드 결과가 없음: $ELF (먼저 cmake --build build.nosync)"; exit 1; }
OB=$("$STM32_PRG_CLI" -c port=SWD mode=UR -ob displ 2>&1) || { echo "$OB" | tail -5; echo "옵션 바이트를 못 읽음 — 안 구움"; exit 1; }
# 출력에 색 글자(ESC[..m)가 섞여 나옴 → 지우고 "     SWAP_BANK    : 0x0  (0x0)" 줄을 찾음 (12/1 PCB3_2 에서 확인)
SWAP=$(printf '%s\n' "$OB" | sed $'s/\x1b\\[[0-9;]*m//g' | grep -E '^[[:space:]]*SWAP_BANK[[:space:]]*:' | head -1 | grep -oE '0x[0-9A-Fa-f]+' | head -1 || true)
if [[ -z "$SWAP" ]]; then
  echo "SWAP_BANK 값을 옵션 바이트에서 못 찾음 — 안 구움"; exit 1
fi
if [[ "$SWAP" != "0x0" ]]; then
  echo "은행이 바뀌어 있음 (SWAP_BANK = $SWAP) — 안 구움. 위 주석의 되돌리기를 먼저 할 것"; exit 1
fi
"$STM32_PRG_CLI" -c port=SWD mode=UR reset=HWrst -w "$ELF" -v -rst
