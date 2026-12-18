#!/bin/zsh
# 맥에서 순수 계산 모듈 시험: ./tests/host/run.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=build.nosync/host
mkdir -p "$OUT"
CFLAGS=(-std=c11 -O1 -Wall -Wextra -Werror -ICore/Inc)

echo "== 계산 모듈 (meter)"
cc $CFLAGS -o "$OUT/test_meter" Core/Src/meter.c tests/host/test_meter.c -lm
"$OUT/test_meter"
# 12/17 검수: SDP810 이 없는 판(PCB3_2)은 12/17 앞 계산 모듈과 누적 · 조리 · '흐름 있음' · 고갈 · 누설까지 글자째 같아야 함
# — 그때의 meter.c · meter.h 를 git 에서 꺼내 같은 흐름(meter_stream.c)을 돌려 맞대 봄. (방출 규칙은 일부러 바꾼 것이라 이 흐름에 없음)
METER_OLD=324ef834c9e83289e59b97b58d2efec36cc1af37
if git cat-file -e "$METER_OLD:Core/Src/meter.c" 2>/dev/null; then
  mkdir -p "$OUT/meter_old"
  git show "$METER_OLD:Core/Src/meter.c" > "$OUT/meter_old/meter.c"
  git show "$METER_OLD:Core/Inc/meter.h" > "$OUT/meter_old/meter.h"
  cc -std=c11 -O1 -Wall -Wextra -Werror -I"$OUT/meter_old" -o "$OUT/stream_old" "$OUT/meter_old/meter.c" tests/host/meter_stream.c -lm
  cc $CFLAGS -DNEWM -o "$OUT/stream_new" Core/Src/meter.c tests/host/meter_stream.c -lm
  "$OUT/stream_old" > "$OUT/stream_old.txt"
  "$OUT/stream_new" > "$OUT/stream_new.txt"
  if cmp -s "$OUT/stream_old.txt" "$OUT/stream_new.txt" && [ "$(wc -l < "$OUT/stream_new.txt")" -gt 3000 ]; then
    echo "  ok   HSC 만 읽히는 판: 옛 계산 모듈(${METER_OLD[1,7]})과 같음 — $(tail -1 "$OUT/stream_new.txt")"
  else
    echo "  FAIL HSC 만 읽히는 판이 옛 계산 모듈(${METER_OLD[1,7]})과 다름: diff $OUT/stream_old.txt $OUT/stream_new.txt"
    diff "$OUT/stream_old.txt" "$OUT/stream_new.txt" | head -6 || true
    exit 1
  fi
else
  echo "  (git 에 커밋 ${METER_OLD[1,7]} 없음 — 옛 계산 모듈 대조 건너뜀)"
fi

echo "\n== 1분 보고 묶기 (report)"
cc $CFLAGS -o "$OUT/test_report" Core/Src/report.c tests/host/test_report.c -lm
"$OUT/test_report" "$OUT/report_vectors.txt"
python3 tools/report_decode.py --selftest "$OUT/report_vectors.txt"
python3 tools/report_decode.py --event-selftest   # 포트 9 이벤트 기록 (12/1)
python3 tools/report_decode.py --cal-selftest     # 포트 4 교정값 보고 형식 1 · 2 (12/17)

echo "\n== 센서 드라이버 (HSC · ABP2 · BMP280)"
cc $CFLAGS -o "$OUT/test_sensors" Core/Src/hsc.c Core/Src/abp2.c Core/Src/bmp280.c Core/Src/sdp810.c Core/Src/ds18b20.c Core/Src/sensors.c \
   Core/Src/i2c_timing.c tests/host/test_sensors.c -lm
"$OUT/test_sensors"

echo "\n== LoRa 모듈 AT (RAK3172 · RUI3)"
cc $CFLAGS -o "$OUT/test_rak3172" Core/Src/rak3172.c Core/Src/lowpower.c tests/host/fake_rak.c tests/host/test_rak3172.c
"$OUT/test_rak3172"

echo "\n== 외부 플래시 · 1분 기록 링 (W25Q128)"
cc $CFLAGS -o "$OUT/test_ring" Core/Src/w25q.c Core/Src/ring.c tests/host/fake_w25q.c tests/host/test_ring.c
"$OUT/test_ring"

echo "\n== 잠 모드 계산 (깨우기 타이머 · UART 속도 · 달력)"
cc $CFLAGS -o "$OUT/test_lowpower" Core/Src/lowpower.c tests/host/test_lowpower.c
"$OUT/test_lowpower"

echo "\n== 누적 · 설정 · 키 저장 (nvlog · persist)"
cc $CFLAGS -o "$OUT/test_nvlog" Core/Src/w25q.c Core/Src/ring.c Core/Src/nvlog.c Core/Src/persist.c Core/Src/nv_w25q.c \
   tests/host/fake_w25q.c tests/host/test_nvlog.c -lm
"$OUT/test_nvlog"

echo "\n== LTE UDP 보고 패킷 (암호화 · 서명, 12/7)"
cc $CFLAGS -o "$OUT/test_gmudp" Core/Src/gmudp.c Core/Src/sha256.c tests/host/test_gmudp.c
"$OUT/test_gmudp" "$OUT/udp_vectors.txt"
# 서버 쪽 gm_udp.py 가 같은 평문 · 키로 바이트까지 같은 패킷을 만드는지, C 가 만든 것을 푸는지 대조
PYTHONDONTWRITEBYTECODE=1 python3 - "$OUT/udp_vectors.txt" <<'PY'
import sys
sys.path.insert(0, "bench/server")
import gm_udp as g
n = 0
for ln in open(sys.argv[1]):
    d, km, b, part, ctr, p, k = ln.split()
    keys, bind = g.derive(bytes.fromhex(km)), (b"" if b == "-" else bytes.fromhex(b))
    plain, pkt = (b"" if p == "-" else bytes.fromhex(p)), bytes.fromhex(k)
    assert g.seal(keys, d == "D", int(part), pkt[4:12], int(ctr), plain, bind) == pkt, "만든 패킷이 다름"
    assert g.open_(keys, d == "D", pkt, bind) == plain, "풀기가 다름"
    assert g.open_(keys, d == "D", pkt[:-1] + bytes([pkt[-1] ^ 1]), bind) is None, "변조를 못 거름"
    # 머리 서명 (12/7 3차): C 가 만든 머리를 파이썬 head_ok 가 받음 · 머리 24 B 중 어느 바이트를 바꿔도 거름 · 몸만 바꾸면 머리는 지남
    assert g.HDR == 24 and g.PLAIN_MAX == 1164 and g.head_ok(keys, d == "D", pkt, bind), "머리 확인이 다름"
    assert not any(g.head_ok(keys, d == "D", pkt[:i] + bytes([pkt[i] ^ 0x10]) + pkt[i + 1:], bind) for i in range(g.HDR)), "머리 변조를 못 거름"
    assert g.head_ok(keys, d == "D", pkt[:-1] + bytes([pkt[-1] ^ 1]), bind), "몸 변조를 머리에서 거름"
    assert not g.head_ok(keys, d != "D", pkt, bind) and not g.head_ok(keys, d == "D", pkt[:-1], bind), "종류 · 길이"
    if d == "D":
        assert not g.head_ok(keys, True, pkt) and not g.head_ok(keys, True, pkt, bytes(12)), "내림 묶음"
    n += 1
print(f"  파이썬 대조: {n}개 — 만든 패킷 · 풀기 · 머리 확인 같음")
PY
python3 bench/server/test_udp.py

echo "\n== LTE 켜기 · 망 확인 · 끄기 (EG915U)"
cc $CFLAGS -Itests/host -o "$OUT/test_lte" Core/Src/lte.c Core/Src/gmudp.c Core/Src/sha256.c tests/host/fake_lte.c tests/host/test_lte.c
"$OUT/test_lte"

echo "\n== 원격 갱신 받기 · 검사 (OTA)"
cc $CFLAGS -o "$OUT/test_ota" Core/Src/ota.c Core/Src/sha256.c tests/host/test_ota.c
"$OUT/test_ota"
# 파이썬(서버 쪽 ota_srv.py)이 묶은 파일을 C 가 받아 해시가 같은지 대조
PYTHONDONTWRITEBYTECODE=1 python3 - "$OUT" <<'PY'
import sys
sys.path.insert(0, "bench/server")
import ota_srv as o
f = o.build(bytes((i * 31 + 7) & 0xFF for i in range(30001)), 0x6B0E5000, 2, lambda h: bytes(range(64)))
open(sys.argv[1] + "/t.ota", "wb").write(f)
open(sys.argv[1] + "/t.sha", "w").write(o.info(f)["sha256"])
PY
"$OUT/test_ota" "$OUT/t.ota" "$(cat "$OUT/t.sha")"

echo "\n== 전체 흐름 (센서 → 계산 → 저장 → LoRa)"
cc $CFLAGS -Itests/host -o "$OUT/test_app" Core/Src/app.c Core/Src/meter.c Core/Src/report.c Core/Src/ring.c Core/Src/w25q.c \
   Core/Src/nvlog.c Core/Src/persist.c Core/Src/nv_w25q.c Core/Src/rak3172.c Core/Src/lowpower.c Core/Src/lte.c \
   Core/Src/ota.c Core/Src/sha256.c Core/Src/batt.c Core/Src/gmudp.c \
   tests/host/fake_w25q.c tests/host/fake_rak.c tests/host/fake_lte.c tests/host/test_app.c -lm
"$OUT/test_app" "$OUT/cal_vectors.txt"
python3 tools/report_decode.py --selftest "$OUT/cal_vectors.txt"
python3 - <<'PY'
import sys
sys.path.insert(0, "tools")
import report_decode as d
# test_app.c '묶기: 정해진 바이트' 와 같은 값 — C 로 묶은 바이트를 파이썬으로 풀어 맞대 봄
LB = [0x12, 0x34, 0xFF, 0xE7, 0x04, 0xFF, 0x00, 0x5F, 0x00, 0x00, 0x02, 0xE0, 0x01, 0x0D, 0x03, 0x05, 0x00, 0x00, 0x03, 0x2C]
v = d.decode_live(bytes([3] + LB + [0xF5, 0x24]))
want = {"live_seq": 0x1234, "dp_pa": -1.25, "pg_pa": 1279.0, "flow_nm3h": 0.095, "total_nm3": 0.0736, "t_c": 26.9,
        "flowing": True, "zero_unset": True, "read_miss": False, "n": 5, "total_m3": 0.0812, "sdp810_pa": -55.6}
bad = [k for k, w in want.items() if abs(v[k] - w) > 1e-9]
if d.decode_live(bytes([3] + LB + [0x80, 0x00]))["sdp810_pa"] is not None:
    bad.append("형식 3 SDP 없음")
v2 = d.decode_live(bytes([2] + LB))            # 옛 판(형식 2, 21 B)도 그대로 풀림
if v2["sdp810_pa"] is not None or abs(v2["total_m3"] - 0.0812) > 1e-9:
    bad.append("형식 2")
v1 = d.decode_live(bytes([1, 0x12, 0x34, 0xFF, 0xE7, 0x04, 0xFF, 0x00, 0x5F, 0x00, 0x00, 0x02, 0xE0, 0x01, 0x0D, 0x03, 0x05]))
if v1["total_m3"] is not None or abs(v1["total_nm3"] - 0.0736) > 1e-9:
    bad.append("형식 1")
print("  빠른 보고 파이썬 풀기 대조:", "통과" if not bad else f"다름 {bad}")
l = d.decode_lte(bytes([1, 0, 1, 1, 20, 0x00, 0x2D]))   # 망 등록됨 · QPOWD · 집 망 · CSQ 20 · 45 초
lbad = [k for k, w in {"ok": True, "code_name": "망 등록됨", "off_name": "AT+QPOWD 로 꺼짐", "reg_name": "집 망", "dbm": -73, "secs": 45}.items() if l[k] != w]
l2 = d.decode_lte(bytes([2, 0, 1, 5, 15, 0x00, 0x2D, 1, 4, 4, 5]))   # test_lte.c 형식 2: 데이터 ping 받음 4/4 · 45 ms → 5
l3 = d.decode_lte(bytes([2, 0, 1, 5, 15, 0x00, 0x2D, 8, 0x02, 0x43, 4]))   # test_lte.c 보고 연결: TLS 못 엶 · 579 · 다시 4
assert l3["link"] and l3["data_name"] == "TLS 못 엶" and l3["link_err"] == 579 and l3["link_reopens"] == 4 and not l3["data_ok"] and l3["ping_ms"] is None, l3
l4 = d.decode_lte(bytes([2, 0, 1, 5, 15, 0x00, 0x2D, 7, 0, 0, 0]))
assert l4["link"] and l4["data_ok"] and l4["data_name"] == "보고 연결 열림", l4
l5 = d.decode_lte(bytes([2, 5, 1, 2, 12, 0x00, 0xC0, 0, 0x00, 0x0F, 1]))   # test_lte.c 망 등록 실패 · 사유 15 · APN 비움
assert l5["rej"] == 15 and l5["apn_reset"] and l5["ping_ms"] is None and not l5["data_ok"], l5
assert l5["mode_set"] is False, l5
l6 = d.decode_lte(bytes([2, 10, 1, 0, 99, 0x00, 0x0C, 0, 0, 0, 3]))   # 12/3: LTE 만 설정 못 함(10) · 표시 비트 0 · 1
assert l6["code_name"] == "LTE 만 설정 못 함" and not l6["ok"] and l6["apn_reset"] and l6["mode_set"], l6
lbad += [k for k, w in {"reg_name": "로밍", "dbm": -83, "data_name": "ping 받음", "data_ok": True, "ping_sent": 4, "ping_rcvd": 4, "ping_ms": 50}.items() if l2[k] != w]
print("  LTE 결과 파이썬 풀기:", "통과" if not lbad else f"다름 {lbad}")
sys.exit(1 if bad or lbad else 0)
PY
if command -v node >/dev/null; then
  node tools/codec_selftest.js bench/nucleo_lora/chirpstack_codec.js "$OUT/cal_vectors.txt" "$OUT/report_vectors.txt"
else
  echo "  (node 없음 — ChirpStack 코덱 대조 건너뜀)"
fi

echo "\n== 셀 전압 계산 · 배터리 없음 의심 판정"
cc $CFLAGS -o "$OUT/test_batt" Core/Src/batt.c tests/host/test_batt.c
"$OUT/test_batt"

echo "\n== SUM (화덕 온도 기록계, sum/)"
./sum/tests/host/run.sh
