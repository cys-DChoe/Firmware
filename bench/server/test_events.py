#!/usr/bin/env python3
"""이벤트 기록(포트 9, 12/1) 수신기 쪽 시험 — lora_rx.py 의 events-날짜.csv · latest.json events 칸 · 두 길 합치기.
12/2: 배터리 없음 의심 (종류 5 · 6) → 기기 칸 batt_missing · batt_missing_ms · batt_gone.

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
for src in (os.path.join(HERE, "lora_rx.py"), os.path.join(HERE, "ota_srv.py"), os.path.join(HERE, "gm_udp.py"),
            os.path.join(REPO, "tools", "report_decode.py")):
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


# ── 배터리 없음 의심 (12/2, 포트 9 종류 5 = 의심 중 · 6 = 돌아옴) ──
NONE = 0xFFFFFFFF
BSTART = START + 100000            # 의심이 선 때 (계량기 시각) — 앞 시험의 기록들보다 뒤
T1 = T0 + 1000 * S                 # 맥이 받은 시각


def latest_dev():
    with open(lora_rx.LATEST, encoding="utf-8") as f:
        return json.load(f)["devices"][EUI]


def batt_rows():
    return [x for x in latest_events() if x["kind"] in (5, 6)]


def report_v3(seq, unix_s, batt_mv=3700):
    """1분 보고 v3 34 B (값은 아무거나 — 순번 · 시각 · 셀만 씀)"""
    return (struct.pack(">BHIIHhhhHBH", 3, seq, unix_s, 0, 0, 600, 0, 250, 51325, (batt_mv - 2500) // 10, 0)
            + struct.pack(">hhhI", -32768, -32768, -32768, 0)).hex()


def test_batt_missing():
    """종류 5 가 오면 기기 칸 batt_missing = True · 마지막으로 본 때. 되풀이는 같은 줄을 고침. 종류 6 이 오면 False"""
    d = lora_rx.report_decode.decode_event(bytes.fromhex(ev(5, 2000, BSTART, 0, NONE, NONE)))
    assert d["kind_name"] == "배터리 없음 의심" and d["batt_missing"] is True and d["std_l"] is None and d["act_l"] is None, d
    assert lora_rx.report_decode.decode_event(bytes.fromhex(ev(6, 2001, BSTART, 60, NONE, NONE)))["batt_missing"] is False
    assert lora_rx.report_decode.decode_event(bytes.fromhex(ev(1, 1, START, 60, 1, 1)))["batt_missing"] is None
    assert "batt_missing" not in latest_dev()            # 아직 이 기록을 받은 적 없음 → 칸이 없음
    n_csv = len(csv_rows())
    # ① 의심이 섬 (LoRa)
    hx0 = ev(5, 2000, BSTART, 0, NONE, NONE)
    what = lora(T1, 9, hx0)
    assert what and "배터리 없음 의심" in what and "#2000" in what, what
    dev = latest_dev()
    assert dev["batt_missing"] is True and dev["batt_missing_ms"] == T1, (dev.get("batt_missing"), dev.get("batt_missing_ms"))
    bg = dev["batt_gone"]
    assert (bg["since_unix"], bg["seen_unix"], bg["dur_s"], bg["n"], bg["via"]) == (BSTART, BSTART, 0, 1, "lora"), bg
    rows = batt_rows()
    assert len(rows) == 1 and rows[0]["kind_name"] == "배터리 없음 의심" and rows[0]["batt_missing"] is True and rows[0]["dur_s"] == 0, rows
    # 같은 기록이 LTE 로 또 옴 → 도착 시각만 보탬 · 상태 · 마지막으로 본 때 그대로
    lte(T1 + 5 * S, f"{EUI},9,{hx0}")
    dev = latest_dev()
    assert len(batt_rows()) == 1 and batt_rows()[0]["lte_ms"] == T1 + 5 * S and dev["batt_missing_ms"] == T1 and dev["batt_gone"]["n"] == 1
    assert len(csv_rows()) == n_csv + 1
    # ② 10분 뒤 되풀이 (LTE 로 먼저): 같은 줄의 길이 · 끝 · 순번만 고침 — 줄이 안 늘어남
    hx1 = ev(5, 2001, BSTART, 600, NONE, NONE)
    n, _ = lte(T1 + 600 * S, f"{EUI},1,{report_v3(500, BSTART + 600)}", f"{EUI},9,{hx1}")
    assert n == 2
    dev = latest_dev()
    rows = batt_rows()
    assert len(rows) == 1 and (rows[0]["event_seq"], rows[0]["dur_s"], rows[0]["end_unix"]) == (2001, 600, BSTART + 600), rows
    assert rows[0]["rx_ms"] == T1 and rows[0]["seen_ms"] == T1 + 600 * S and rows[0]["repeats"] == 1, rows
    assert dev["batt_missing"] is True and dev["batt_missing_ms"] == T1 + 600 * S, dev["batt_missing_ms"]
    assert (dev["batt_gone"]["n"], dev["batt_gone"]["dur_s"], dev["batt_gone"]["via"], dev["batt_gone"]["since_unix"]) == (2, 600, "lte", BSTART)
    lora(T1 + 601 * S, 9, hx1)                           # 그 되풀이가 LoRa 로도 → 그대로
    lora(T1 + 602 * S, 9, hx0)                           # 늦게 다시 온 앞 것(길이 0) → 버림
    dev = latest_dev()
    assert len(batt_rows()) == 1 and batt_rows()[0]["dur_s"] == 600 and dev["batt_missing_ms"] == T1 + 600 * S and dev["batt_gone"]["n"] == 2
    assert len(csv_rows()) == n_csv + 2
    assert dev["last"]["seq"] == 500 and dev["last"]["batt_mv"] == 3700     # 같은 본문의 1분 보고도 그대로 받음
    # ③ 배터리 돌아옴 (종류 6)
    hx6 = ev(6, 2003, BSTART, 1500, NONE, NONE)
    what = lora(T1 + 1500 * S, 9, hx6)
    assert what and "배터리 돌아옴" in what, what
    dev = latest_dev()
    assert dev["batt_missing"] is False and dev["batt_missing_ms"] == T1 + 600 * S, dev        # 마지막으로 '의심'을 본 때는 그대로
    bg = dev["batt_gone"]
    assert (bg["cleared_by"], bg["cleared_ms"], bg["cleared_unix"], bg["dur_s"]) == ("event", T1 + 1500 * S, BSTART + 1500, 1500), bg
    rows = batt_rows()
    assert [r["kind_name"] for r in rows] == ["배터리 없음 의심", "배터리 돌아옴"] and rows[1]["batt_missing"] is False, rows
    # 늦게 온 되풀이(계량기 시각으론 돌아옴보다 앞, 20분째 것): 줄의 길이는 고치되 상태는 풀린 그대로
    lte(T1 + 1600 * S, f"{EUI},9,{ev(5, 2002, BSTART, 1200, NONE, NONE)}")
    dev = latest_dev()
    assert dev["batt_missing"] is False and dev["batt_missing_ms"] == T1 + 600 * S and batt_rows()[0]["dur_s"] == 1200, dev["batt_gone"]
    # 모르는 종류(200 — 9 는 12/17 부터 '차압 센서 둘 다 나쁨')는 전처럼 '모름' 으로 받고 배터리 상태는 안 건드림 · 추적 사건에 섬 · 풀림이 한 번씩
    lora(T1 + 1700 * S, 9, ev(200, 2004, BSTART + 1700, 1, 1, 1))
    dev = latest_dev()
    assert dev["events"][-1]["kind_name"] == "모름" and dev["batt_missing"] is False
    kinds = [e["kind"] for e in dev["track"]["events"]]
    assert kinds.count("batt_missing") == 1 and kinds.count("batt_back") == 1, kinds


def test_batt_missing_stale():
    """'돌아옴' 기록을 놓침: 의심 기록 없이 새 1분 보고가 180개 이어지면 풀린 것으로 봄. 다시 켜도 상태는 latest.json 에서 이어 감"""
    start2 = BSTART + 7200
    t = T1 + 7200 * S
    lora(t, 9, ev(5, 2010, start2, 0, NONE, NONE))
    dev = latest_dev()
    assert dev["batt_missing"] is True and dev["batt_missing_ms"] == t and dev["batt_gone"]["n"] == 1 and "cleared_by" not in dev["batt_gone"]
    assert len(batt_rows()) == 3                         # 새 의심(시작이 다름)은 새 줄
    lora_rx._devices.clear()
    lora_rx._load()                                      # 수신기를 다시 켬
    for i in range(lora_rx.BATT_STALE_REPORTS - 1):
        lora(t + (i + 1) * 60 * S, 1, report_v3(600 + i, start2 + (i + 1) * 60))
    dev = latest_dev()
    assert dev["batt_missing"] is True and dev["batt_gone"]["quiet_n"] == lora_rx.BATT_STALE_REPORTS - 1, dev["batt_gone"]
    # 같은 보고가 다른 길로 또 와도(새 보고 아님) 안 셈
    lte(t + 179 * 60 * S + S, f"{EUI},1,{report_v3(600 + 178, start2 + 179 * 60)}")
    assert latest_dev()["batt_missing"] is True
    lora(t + 180 * 60 * S, 1, report_v3(600 + 179, start2 + 180 * 60))
    dev = latest_dev()
    assert dev["batt_missing"] is False and dev["batt_gone"]["cleared_by"] == "stale" and dev["batt_missing_ms"] == t, dev["batt_gone"]
    # 그 뒤 의심 기록이 다시 오면(아직 의심 중이었음) 다시 True · 보고 셈은 0 부터
    lora(t + 181 * 60 * S, 9, ev(5, 2011, start2, 181 * 60, NONE, NONE))
    dev = latest_dev()
    assert dev["batt_missing"] is True and dev["batt_missing_ms"] == t + 181 * 60 * S and dev["batt_gone"]["quiet_n"] == 0
    assert "cleared_by" not in dev["batt_gone"] and len(batt_rows()) == 3
    # RTC 가 안 맞는 계량기(전원이 완전히 나갔다 들어와 2000년부터 돎)의 돌아옴 기록도 온 차례대로 받음
    lora(t + 190 * 60 * S, 9, ev(6, 2012, 946684800 + 300, 900, NONE, NONE))
    assert latest_dev()["batt_missing"] is False and latest_dev()["batt_gone"]["cleared_by"] == "event"


def test_batt_unsynced_order():
    """12/3 검수 15번: 배터리가 없어 RTC 가 2000년부터 돌 때 — 차례는 이벤트 순번으로"""
    y2k = 946684800
    t = T1 + 400 * 60 * S
    lora(t, 9, ev(5, 3000, y2k + 100, 0, NONE, NONE))
    assert latest_dev()["batt_missing"] is True
    lora(t + 30 * 60 * S, 9, ev(6, 3002, y2k + 100, 1800, NONE, NONE))
    assert latest_dev()["batt_missing"] is False
    # (가) 늦게 온 되풀이(순번 3001 — 돌아옴 3002 보다 앞): 상태는 풀린 그대로 (전엔 시각을 못 견줘 3시간 다시 '의심')
    n_rows = len(batt_rows())
    lte(t + 31 * 60 * S, f"{EUI},9,{ev(5, 3001, y2k + 100, 600, NONE, NONE)}")
    dev = latest_dev()
    assert dev["batt_missing"] is False and dev["batt_gone"]["cleared_by"] == "event", dev["batt_gone"]
    assert len(batt_rows()) == n_rows                    # 그 의심 줄의 길이만 고침
    # (나) 다시 켜진 뒤 같은 초(2000-01-01 00:01:40)에 선 새 의심: 버리지 않고 새 줄 · 다시 의심 (전엔 시작 초가 같아 버림)
    lora(t + 60 * 60 * S, 9, ev(5, 3003, y2k + 100, 0, NONE, NONE))
    dev = latest_dev()
    assert dev["batt_missing"] is True and len(batt_rows()) == n_rows + 1, (dev["batt_gone"], len(batt_rows()))
    # (다) 의심 중에 시각을 맞춰 계량기가 시작을 2026년으로 옮김: 같은 의심으로 이음 (전엔 2000년 · 2026년 두 줄)
    shifted = START + 200000
    lora(t + 70 * 60 * S, 9, ev(5, 3004, shifted, 600, NONE, NONE))
    dev = latest_dev()
    assert dev["batt_missing"] is True and len(batt_rows()) == n_rows + 1 and dev["batt_gone"]["n"] == 2, (dev["batt_gone"], len(batt_rows()))


def main():
    steps = []
    try:
        for label, fn in (("LoRa 먼저 · LTE 로 또 옴 → 한 번", test_lora_then_lte),
                          ("LTE 먼저 · 부피 넘침 · 1분 보고와 한 본문", test_lte_first_and_overflow),
                          ("순번 같고 시작 다름 → 다른 기록", test_same_seq_other_start),
                          ("틀린 형식 버림 · 다른 줄은 받음", test_bad_format),
                          ("최근 100개 · 다시 켜도 이어 감", test_keep_last_100),
                          ("배터리 없음 의심: 종류 5 → True · 되풀이는 한 줄 · 종류 6 → False", test_batt_missing),
                          ("배터리 없음 의심: 돌아옴을 놓치면 1분 보고 180개 뒤 풀림 · 다시 켜도 이어 감", test_batt_missing_stale),
                          ("배터리 없음 의심: 시계 미동기 때 차례는 순번으로 (12/3 검수 15번)", test_batt_unsynced_order)):
            fn()
            steps.append(label)
            print("통과:", label, flush=True)
        assert REPO_TOKEN_WAS or not os.path.exists(REPO_TOKEN), "저장소에 lte_token.txt 가 생김"
    finally:
        shutil.rmtree(TMP, ignore_errors=True)
    print(f"모두 통과 ({len(steps)}묶음)")


if __name__ == "__main__":
    main()
