#!/bin/zsh
# SUM v0.1 실제 보드 빌드 (· 굽기): ./sum/build_sum.sh [flash] [기록 간격 초, 기본 60] [nolog]
#   nolog = 전류 재기용(로그 · RTT 끔, build.nosync/sum_v01_nolog)
#   굽기: nRF52 DK Debug out(P20) ↔ SUM J1 (설계 문서 'DK 연결' 탭). 로그: python3 sum/tools/rtt_dump.py
set -euo pipefail
FW="$(cd "$(dirname "$0")/.." && pwd)"
PERIOD="${2:-60}"
CONF="sum_v01.conf"; OUT="$FW/build.nosync/sum_v01"
if [[ "${3:-}" == nolog ]]; then CONF="sum_v01.conf;sum_v01_nolog.conf"; OUT="$FW/build.nosync/sum_v01_nolog"; fi
~/toolchains/nrf.sh -- bash -c "cd /opt/nordic/ncs/v3.4.3 && west build -b nrf52dk/nrf52832 '$FW/sum/app' -d '$OUT' -- -DEXTRA_CONF_FILE='$CONF' -DEXTRA_DTC_OVERLAY_FILE=sum_v01.overlay -DCONFIG_SUM_PERIOD_S=$PERIOD"
if [[ "${1:-}" == flash ]]; then
  "$FW/sum/tools/swd_wake.sh" reset || exit 1   # 잠든 보드는 리셋 직후에만 SWD 가 붙음 · DK 자기 칩이면 멈춤
  ~/toolchains/nrf.sh -- bash -c "cd /opt/nordic/ncs/v3.4.3 && west flash -d '$OUT'"
fi
