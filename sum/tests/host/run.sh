#!/bin/zsh
# SUM 맥 시험: ./sum/tests/host/run.sh  (저장소 맨 위 tests/host/run.sh 끝에서도 부름)
set -euo pipefail
cd "$(dirname "$0")/../../.."
OUT=build.nosync/sum
mkdir -p "$OUT"
echo "== SUM 계산 · 기록 · 저장 · 규약"
cc -std=c11 -O1 -Wall -Wextra -Werror -Isum/core -ICore/Inc -Itests/host -o "$OUT/test_sum" \
   sum/core/*.c Core/Src/w25q.c tests/host/fake_w25q.c sum/tests/host/test_sum.c -lm
"$OUT/test_sum" "$OUT/vectors.txt"
python3 sum/tools/sum_decode.py --selftest "$OUT/vectors.txt"
if command -v node >/dev/null; then
  node sum/tools/sumcodec_selftest.mjs "$OUT/vectors.txt"
else
  echo "  (node 없음 — JS 풀기 대조 건너뜀)"
fi
