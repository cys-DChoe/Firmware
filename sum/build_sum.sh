#!/bin/zsh
# SUM v0.1 실제 보드 빌드 (· 굽기): ./sum/build_sum.sh [flash] [기록 간격 초, 기본 60]
#   굽기: nRF52 DK Debug out(P20) ↔ SUM J1 (설계 문서 'DK 연결' 탭). 로그: python3 sum/tools/rtt_dump.py
set -euo pipefail
FW="$(cd "$(dirname "$0")/.." && pwd)"
PERIOD="${2:-60}"
~/toolchains/nrf.sh -- bash -c "cd /opt/nordic/ncs/v3.4.3 && west build -b nrf52dk/nrf52832 '$FW/sum/app' -d '$FW/build.nosync/sum_v01' -- -DEXTRA_CONF_FILE=sum_v01.conf -DEXTRA_DTC_OVERLAY_FILE=sum_v01.overlay -DCONFIG_SUM_PERIOD_S=$PERIOD"
if [[ "${1:-}" == flash ]]; then
  ~/toolchains/nrf.sh -- bash -c "cd /opt/nordic/ncs/v3.4.3 && west flash -d '$FW/build.nosync/sum_v01'"
fi
