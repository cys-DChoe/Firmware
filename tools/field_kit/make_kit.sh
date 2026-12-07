#!/bin/zsh
# 굽기 키트 만들기 (개발 맥): ./tools/field_kit/make_kit.sh <elf> [<elf> ...]   (12/7)
#   예: ./tools/field_kit/make_kit.sh build.nosync/gasmeter_pcb3_2.elf
# 결과: build.nosync/field_kit/field_kit_<날짜>_<커밋>.zip  (스크립트 2개 · 순서표 · firmware/*.elf · SHA256SUMS)
# 주의: 펌웨어에 그 계량기의 키(SECRET_* — LoRa · UDP · LTE 토큰)가 구워 들어감 → 계량기마다 따로 빌드하고, zip 은 공개하지 말 것
set -euo pipefail
cd "$(dirname "$0")/../.."
(( $# >= 1 )) || { sed -n 2,5p "$0"; exit 1; }
rev=$(git rev-parse --short HEAD)$( [[ -n "$(git status --porcelain -- Core boards CMakeLists.txt)" ]] && echo "-dirty" )
stamp=$(date +%Y%m%d_%H%M)
out=build.nosync/field_kit/field_kit_${stamp}_${rev}
rm -rf "$out"; mkdir -p "$out/firmware"
cp tools/field_kit/field_flash.sh tools/field_kit/field_flash.ps1 tools/field_kit/README.md "$out/"
chmod +x "$out/field_flash.sh"
for e in "$@"; do
  [[ -f "$e" ]] || { echo "없음: $e"; exit 1; }
  cp "$e" "$out/firmware/${e:t:r}_${rev}.elf"
done
(cd "$out" && shasum -a 256 firmware/*.elf | sed 's#  firmware/# #' > SHA256SUMS)
(cd "${out:h}" && rm -f "${out:t}.zip" && zip -qr "${out:t}.zip" "${out:t}")
echo "만듦: ${out}.zip"
[[ "$rev" == *-dirty ]] && echo "※ 커밋 안 된 코드로 빌드한 판임 — 현장용은 커밋 뒤 다시 만들 것"
echo "※ 펌웨어에 기기 키가 들어 있음 — 공개 링크로 올리지 말 것"
