#!/bin/zsh
# 잠든 SUM 보드에 SWD 붙이기 — nrfutil 을 쓰기 직전에 돌림: ./sum/tools/swd_wake.sh [reset]
# 12/15 실측: SUM 전용 판(UART 없음 → 깊이 잠)은 nrfutil 이 "debug port SELECT register failed" 로 실패함. 선 문제 아님.
#   SWD 선택 + 디버그 전원 요청(DP CTRL/STAT = 0x50000000)을 여러 번 두드리면 대답하기 시작하고, 그 직후엔 nrfutil 이 붙음.
#   세션을 닫고 수십 초 지나면 다시 잠들어 안 붙으므로 읽기 · 굽기 직전마다 돌림. reset 을 주면 리셋 핀도 한 번 당김.
# VTG 에 전압이 없으면 DK 가 자기 칩(기기 번호 …DEE0)에 붙음 → 그때는 멈춤(DK 칩에 SUM 판을 굽지 않게).
DK_ID=4FD4DEE0
# USB · 접촉이 불안해서 한 번 실패로 판정하지 않음: 최대 SWD_TRIES 번(기본 5) 다시 시도
TRIES=${SWD_TRIES:-5}
for TRY in $(seq 1 $TRIES); do
T=$(mktemp -t swdwake)
{ printf "usb ${SUM_JLINK:-1050317088}\nsi SWD\nspeed 1000\n"; [[ "${1:-}" == reset ]] && printf "r0\nsleep 100\nr1\nsleep 20\n"
  for i in {1..25}; do printf "SWDSelect\nSWDWriteDP 1 0x50000000\nsleep 30\n"; done
  printf "device NRF52832_XXAA\nconnect\nmem32 0x10000060 1\nexit\n"; } > $T
O=$(/Applications/SEGGER/JLink/JLinkExe -NoGui 1 -CommandFile $T < /dev/null 2>&1); rm -f $T
if echo "$O" | grep -q "Connecting to J-Link ...FAILED"; then R=3; M="DK 가 맥에 안 잡힘 (USB · 전원 스위치 확인)"
elif ! echo "$O" | grep -q "Found SWD-DP"; then R=1; M="SWD 응답 없음 (SUM 전원 · DIO · CLK 선 확인)"
elif echo "$O" | grep -q "10000060 = $DK_ID"; then R=2; M="DK 자기 칩에 붙음 — VTG 에 전압 없음(SUM 전원 · VTG 선 확인)"
else echo "SWD 깨움 (SUM, 응답 $(echo "$O" | grep -c 'Found SWD-DP')/25, ${TRY}번째)"; exit 0; fi
sleep 1
done
echo "$M (${TRIES}번 시도)"; exit $R
