#!/usr/bin/env python3
"""이벤트 기록(포트 9, 12/1) 수신기 쪽 시험 — lora_rx.py 의 events-날짜.csv · latest.json events 칸 · 두 길 합치기.

    python3 bench/server/test_events.py          # 그냥 돌리면 됨 (pytest 없이, assert 만)

test_ota_srv.py 처럼 lora_rx.py · ota_srv.py · report_decode.py 를 임시 폴더로 복사해 거기서 불러옴
(저장소 폴더의 lora_rx 를 불러오면 옆에 lte_token.txt 가 생김). 기록도 임시 폴더에만 씀.
"""
import base64
import csv
import glob
import importlib.util
import json
import os
import shutil
import struct
import sys
import tempfile
import time

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", ".."))
TMP = tempfile.mkdtemp(prefix="events_test_")
SRV = os.path.join(TMP, "srv")
LOGS = os.path.join(TMP, "logs")
REPO_TOKEN = os.path.join(HERE, "lte_token.txt")
REPO_TOKEN_WAS = os.path.exists(REPO_TOKEN)

os.makedirs(SRV)
for src in (os.path.join(HERE, "lora_rx.py"), os.path.join(HERE, "ota_srv.py"), os.path.join(REPO, "tools", "report_decode.py")):
    shutil.copy(src, SRV)
os.environ["BENCH_LOG_DIR"] = LOGS
os.environ["BENCH_OTA_DIR"] = os.path.join(SRV, "ota")
sys.path[:] = [p for p in sys.path if os.path.abspath(p or ".") != HERE]
sys.path.insert(0, SRV)


def _load(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(SRV, name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


_load("report_decode")
_load("ota_srv")
lora_rx = _load("lora_rx")
assert os.path.dirname(os.path.abspath(lora_rx.__file__)) == SRV

EUI = "70b3d57ed0061234"
T0 = int(time.mktime((2026, 12, 1, 14, 0, 0, 0, 0, -1)) * 1000)   # 맥 시간대 12/1 14:00
S = 1000
START = T0 // 1000 - 3600                                         # 이벤트 시작 = 13:00


def ev(kind, eseq, start, dur, std, act):
    return struct.pack(">BBHIIII", 1, kind, eseq, start, dur, std, act).hex()


def lora(now_ms, port, hx):
    return lora_rx.handle_event("up", {"deviceInfo": {"devEui": EUI, "deviceName": "pcb3-2"}, "fPort": port, "fCnt": 7,
                                       "data": base64.b64encode(bytes.fromhex(hx)).decode()}, now_ms=now_ms, via="lora")


def lte(now_ms, *lines):
    return lora_rx.handle_lte("\n".join(lines) + "\n", now_ms=now_ms)


def latest_events():
    with open(lora_rx.LATEST, encoding="utf-8") as f:
        return json.load(f)["devices"][EUI].get("events") or []


def csv_rows():
    rows = []
    for p in sorted(glob.glob(os.path.join(LOGS, "lora", "events-*.csv"))):
        with open(p, encoding="utf-8-sig", newline="") as f:
            rows += list(csv.DictReader(f))
    return rows


def test_lora_then_lte():
    """LoRa 로 온 조리 기록 → CSV 한 줄 · latest.json 한 개. 같은 기록이 LTE 로 또 오면 도착 시각만 보탬"""
    hx = ev(1, 258, START, 300, 3000, 3100)
    what = lora(T0, 9, hx)
    assert what and "조리" in what and "#258" in what, what
    e = latest_events()
    assert len(e) == 1 and e[0]["kind_name"] == "조리" and e[0]["event_seq"] == 258 and e[0]["via"] == "lora", e
    assert (e[0]["dur_s"], e[0]["std_l"], e[0]["act_l"], e[0]["end_unix"]) == (300, 300.0, 310.0, START + 300), e
    assert e[0]["lora_ms"] == T0 and e[0].get("lte_ms") is None
    n, replies = lte(T0 + 40 * S, f"{EUI},9,{hx}")
    assert n == 1
    e = latest_events()
    assert len(e) == 1 and e[0]["lte_ms"] == T0 + 40 * S and e[0]["lora_ms"] == T0, e
    rows = csv_rows()
    assert len(rows) == 1, rows
    r = rows[0]
    assert r["dev_eui"] == EUI and r["name"] == "pcb3-2" and r["kind"] == "조리" and r["event_seq"] == "258" and r["via"] == "lora", r
    assert r["start"] == "2026-12-01T13:00:00" and r["end"] == "2026-12-01T13:05:00" and r["dur_s"] == "300", r
    assert float(r["std_l"]) == 300.0 and float(r["act_l"]) == 310.0 and r["rx_time"].startswith("2026-12-01T14:00:00"), r
    # 같은 길로 다시 보냄 → 그대로 한 개 · 처음 도착 시각 유지
    lora(T0 + 90 * S, 9, hx)
    e = latest_events()
    assert len(e) == 1 and e[0]["lora_ms"] == T0 and len(csv_rows()) == 1


def test_lte_first_and_overflow():
    """LTE 로 먼저 온 누설 기록(부피 넘침) — 1분 보고와 한 본문에 같이 옴. 빈 칸으로 남고 via = lte"""
    hx = ev(4, 259, START + 600, 86400, 0xFFFFFFFF, 0xFFFFFFFF)
    rep = bytes([1]) + bytes(23)          # v1 1분 보고 (24 B) — 같이 온 다른 줄도 받는지
    n, _ = lte(T0 + 60 * S, f"{EUI},1,{rep.hex()}", f"{EUI},9,{hx}")
    assert n == 2
    e = latest_events()
    assert [x["event_seq"] for x in e] == [258, 259], e
    assert e[1]["via"] == "lte" and e[1]["std_l"] is None and e[1]["act_l"] is None and e[1]["kind_name"] == "계량기 뒤 누설"
    r = csv_rows()[-1]
    assert r["event_seq"] == "259" and r["via"] == "lte" and r["std_l"] == "" and r["act_l"] == "", r
    lora(T0 + 61 * S, 9, hx)
    e = latest_events()
    assert len(e) == 2 and e[1]["lora_ms"] == T0 + 61 * S and len(csv_rows()) == 2


def test_same_seq_other_start():
    """순번이 같아도 시작 시각이 다르면 (다시 켜 순번이 처음부터) 다른 기록"""
    lora(T0 + 120 * S, 9, ev(2, 258, START + 1800, 0, 0, 0))
    e = latest_events()
    assert len(e) == 3 and e[-1]["kind_name"] == "고갈" and e[-1]["start_unix"] == START + 1800, e
    assert len(csv_rows()) == 3


def test_bad_format():
    """틀린 길이 · 형식은 버림 — 예외 없이, 같은 본문의 다른 줄은 받음"""
    bad19 = ev(1, 300, START, 1, 1, 1)[:-2]
    lora(T0 + 130 * S, 9, bad19)
    n, _ = lte(T0 + 131 * S, f"{EUI},9,02" + ev(1, 301, START, 1, 1, 1)[2:], f"{EUI},9,{ev(3, 302, START + 2000, 60, 1, 2)}")
    assert n == 2
    e = latest_events()
    assert [x["event_seq"] for x in e] == [258, 259, 258, 302], e
    assert e[-1]["kind_name"] == "방출" and e[-1]["std_l"] == 0.1 and e[-1]["act_l"] == 0.2


def test_keep_last_100():
    """기기마다 최근 100개 (시작 시각 순) — 늦게 온 옛 기록은 시작 순 자리에 들어감"""
    for i in range(110):
        lora(T0 + (200 + i) * S, 9, ev(1, 1000 + i, START + 10000 + i * 600, 120, 10, 11))
    e = latest_events()
    assert len(e) == 100 and e[0]["event_seq"] == 1010 and e[-1]["event_seq"] == 1109, (len(e), e[0], e[-1])
    starts = [x["start_unix"] for x in e]
    assert starts == sorted(starts)
    assert len(csv_rows()) == 4 + 110
    # 다시 켜도 latest.json 에서 이어 감
    lora_rx._devices.clear()
    lora_rx._load()
    lora(T0 + 400 * S, 9, ev(1, 1109, START + 10000 + 109 * 600, 120, 10, 11))   # 같은 기록 → 그대로
    assert len(latest_events()) == 100 and len(csv_rows()) == 114


def main():
    steps = []
    try:
        for label, fn in (("LoRa 먼저 · LTE 로 또 옴 → 한 번", test_lora_then_lte),
                          ("LTE 먼저 · 부피 넘침 · 1분 보고와 한 본문", test_lte_first_and_overflow),
                          ("순번 같고 시작 다름 → 다른 기록", test_same_seq_other_start),
                          ("틀린 형식 버림 · 다른 줄은 받음", test_bad_format),
                          ("최근 100개 · 다시 켜도 이어 감", test_keep_last_100)):
            fn()
            steps.append(label)
            print("통과:", label, flush=True)
        assert REPO_TOKEN_WAS or not os.path.exists(REPO_TOKEN), "저장소에 lte_token.txt 가 생김"
    finally:
        shutil.rmtree(TMP, ignore_errors=True)
    print(f"모두 통과 ({len(steps)}묶음)")


if __name__ == "__main__":
    main()
