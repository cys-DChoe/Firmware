#!/bin/zsh
# SUM 블루투스 수집기를 맥에 올림: sum_bridge.py → ~/bench/sum 복사 + launchd 등록(로그인하면 자동 시작, 죽으면 다시 켬)
#   launchd 가 띄운 프로그램은 ~/Documents 를 못 읽어서 실행본을 ~/bench/sum 에 둠. 고치면 이 스크립트를 다시 돌림.
#   끄기: launchctl bootout gui/$(id -u)/com.samton.sum.bridge   ·   로그: ~/bench/sum/bridge.out · bridge.err
#   파이썬은 bleak 이 깔린 /usr/local/bin/python3 (pip install --user bleak). 블루투스 권한은 12/16 이 파이썬으로 확인함.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
DST="$HOME/bench/sum"; LABEL=com.samton.sum.bridge; PLIST="$HOME/Library/LaunchAgents/$LABEL.plist"
mkdir -p "$DST/logs"
cp "$HERE/sum_bridge.py" "$DST/"
cp "$HERE/../web/sum_view.html" "$DST/"      # 밖에서 보는 읽기 전용 판 (수집기 8094 창구가 내줌)
cat > "$PLIST" <<PL
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>Label</key><string>$LABEL</string>
  <key>ProgramArguments</key><array>
    <string>/usr/local/bin/python3</string><string>-u</string><string>$DST/sum_bridge.py</string>
  </array>
  <key>WorkingDirectory</key><string>$DST</string>
  <key>EnvironmentVariables</key><dict><key>TZ</key><string>Asia/Seoul</string></dict>
  <key>RunAtLoad</key><true/>
  <key>KeepAlive</key><true/>
  <key>ThrottleInterval</key><integer>5</integer>
  <key>StandardOutPath</key><string>$DST/bridge.out</string>
  <key>StandardErrorPath</key><string>$DST/bridge.err</string>
</dict></plist>
PL
launchctl remove com.samton.sum.bridge.test 2>/dev/null || true     # 12/16 시험용으로 띄운 것
launchctl bootout "gui/$(id -u)/$LABEL" 2>/dev/null || true
sleep 1
launchctl bootstrap "gui/$(id -u)" "$PLIST"
sleep 3
curl -s "http://127.0.0.1:8093/state?limit=1" | head -c 200; echo

# 밖에서 보기: cloudflared 빠른 터널 → 읽기 전용 창구(8094). 주소는 터널이 다시 뜰 때마다 바뀜 → ./sum/bridge/view_url.sh 로 확인
TL=com.samton.sum.tunnel; TP="$HOME/Library/LaunchAgents/$TL.plist"
cat > "$TP" <<PL
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>Label</key><string>$TL</string>
  <key>ProgramArguments</key><array>
    <string>/usr/local/bin/cloudflared</string><string>tunnel</string><string>--no-autoupdate</string>
    <string>--protocol</string><string>http2</string><string>--url</string><string>http://127.0.0.1:8094</string>
  </array>
  <key>RunAtLoad</key><true/>
  <key>KeepAlive</key><true/>
  <key>ThrottleInterval</key><integer>10</integer>
  <key>StandardOutPath</key><string>$DST/tunnel.log</string>
  <key>StandardErrorPath</key><string>$DST/tunnel.log</string>
</dict></plist>
PL
if ! launchctl print "gui/$(id -u)/$TL" >/dev/null 2>&1; then    # 이미 떠 있으면 그대로 둠 (다시 띄우면 주소가 바뀜)
  : > "$DST/tunnel.log"
  launchctl bootstrap "gui/$(id -u)" "$TP"
  sleep 8
fi
"$HERE/view_url.sh"
