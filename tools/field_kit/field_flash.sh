#!/bin/zsh
# 현장 굽기 (맥): ./field_flash.sh [펌웨어 .elf]   — 키트 폴더 안에서 실행 (12/7)
# 하는 일: STLINK 연결 확인 → 은행 바꿈(SWAP_BANK) 확인 · 필요하면 되돌림(물어봄) → 굽고 확인 → 다시 켬
# 지우지 않는 것: 설정 · 누적값 · 교정값은 외부 플래시에 있어 굽기로 안 지워짐 (persist.h)
set -euo pipefail
cd "$(dirname "$0")"
CLI="${STM32_PRG_CLI:-/Applications/STMicroelectronics/STM32Cube/STM32CubeProgrammer/STM32CubeProgrammer.app/Contents/Resources/bin/STM32_Programmer_CLI}"
[[ -x "$CLI" ]] || { echo "STM32CubeProgrammer 가 없음 — 설치 뒤 다시 (순서표 0번)"; exit 1; }

FW="${1:-}"
if [[ -z "$FW" ]]; then
  fws=(firmware/*.elf(N))
  (( ${#fws} == 1 )) || { echo "firmware 폴더에 .elf 가 ${#fws} 개 — 구울 파일을 적어 주셈: ./field_flash.sh firmware/<파일>.elf"; exit 1; }
  FW="${fws[1]}"
fi
[[ -f "$FW" ]] || { echo "파일이 없음: $FW"; exit 1; }
if [[ -f SHA256SUMS ]]; then
  want=$(grep " ${FW:t}\$" SHA256SUMS | cut -d' ' -f1 || true)
  have=$(shasum -a 256 "$FW" | cut -d' ' -f1)
  [[ -z "$want" || "$want" == "$have" ]] || { echo "파일이 깨졌음 (해시 다름) — 다시 받을 것"; exit 1; }
fi
echo "구울 파일: ${FW:t}"

ob() { "$CLI" -c port=SWD mode=UR -ob displ 2>&1 | sed $'s/\x1b\\[[0-9;]*m//g'; }
OB=$(ob) || true
if ! printf '%s\n' "$OB" | grep -q "SWAP_BANK"; then
  printf '%s\n' "$OB" | tail -5
  echo "보드를 못 읽음 — STLINK USB · 10핀 방향(빨간 줄 = 1번 네모 패드) · 보드 전원(배터리)을 확인"; exit 1
fi
swap() { printf '%s\n' "$1" | grep -E '^[[:space:]]*SWAP_BANK[[:space:]]*:' | head -1 | grep -oE '0x[0-9A-Fa-f]+' | head -1; }
S=$(swap "$OB")
if [[ "$S" != "0x0" ]]; then
  echo "은행이 바뀌어 있음 (SWAP_BANK = $S, 원격 갱신을 받은 보드). 이대로 구우면 플래시가 깨질 수 있음."
  read "ans?되돌리고 구울까? (y 입력): "
  [[ "$ans" == "y" ]] || { echo "안 구움"; exit 1; }
  "$CLI" -c port=SWD mode=UR -ob SWAP_BANK=0 >/dev/null
  sleep 3
  S=$(swap "$(ob)")
  [[ "$S" == "0x0" ]] || { echo "되돌리기 실패 (SWAP_BANK = $S) — 안 구움. 유섭님께 연락"; exit 1; }
  echo "되돌림 완료"
fi

"$CLI" -c port=SWD mode=UR reset=HWrst -w "$FW" -v -rst
echo
echo "완료. 순서표 6번대로 LED 를 확인하셈 (빨강 4번 반복 = 다른 판 펌웨어)."
