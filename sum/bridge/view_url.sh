#!/bin/zsh
# 밖에서 보는 SUM 모니터 주소(읽기 전용). 터널 주소는 cloudflared 가 다시 뜰 때마다 바뀜. 토큰은 ~/bench/sum/view_token.txt
D="$HOME/bench/sum"
H=$(grep -o 'https://[a-z0-9-]*\.trycloudflare\.com' "$D/tunnel.log" 2>/dev/null | tail -1)
T=$(cat "$D/view_token.txt" 2>/dev/null)
if [[ -z "$H" || -z "$T" ]]; then echo "주소를 아직 못 얻음 (터널 로그: $D/tunnel.log)"; exit 1; fi
echo "$H/v/$T/"
