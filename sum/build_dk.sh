#!/bin/zsh
# nRF52 DK 시제품 빌드 (· 굽기): ./sum/build_dk.sh [flash]
set -euo pipefail
FW="$(cd "$(dirname "$0")/.." && pwd)"
~/toolchains/nrf.sh -- bash -c "cd /opt/nordic/ncs/v3.4.3 && west build -b nrf52dk/nrf52832 '$FW/sum/app' -d '$FW/build.nosync/sum_dk'"
if [[ "${1:-}" == flash ]]; then
  ~/toolchains/nrf.sh -- bash -c "cd /opt/nordic/ncs/v3.4.3 && west flash -d '$FW/build.nosync/sum_dk'"
fi
