#!/usr/bin/env python3
"""같은 1분 보고가 또 올 때 (12/1 검수 c-2) — 수신기(lora_rx.py)가 (순번, 보고 시각)으로 같은 기록을 가려내는지.

    python3 bench/server/test_dedupe.py          # 그냥 돌리면 됨 (pytest 없이, assert 만)

상황: 매시간 LTE 묶음이 1시간 전 보고를 또 실음 · LoRa 다시 보냄은 RESENT 비트로 바이트가 다름 · 두 길이 15분 넘게 벌어짐 ·
recent(240개) 밖의 옛 기록이 또 옴 · 밀린 옛 보고가 처음 옴. 같은 기록이면 도착 시각만 보태고 last · recent · CSV · 추적 사건은 그대로.
덧붙여 LTE 도착 묶음 간격(track.paths.lte.hourly — 페이지 '다음 묶음 기다림' 판정)도 봄.

test_events.py 처럼 lora_rx.py · ota_srv.py · report_decode.py 를 임시 폴더로 복사해 거기서 불러옴 (저장소에 lte_token.txt 가 안 생기게).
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
TMP = tempfile.mkdtemp(prefix="dedupe_test_")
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


report_decode = _load("report_decode")
_load("ota_srv")
lora_rx = _load("lora_rx")
lora_rx._lte_known = lambda eui: True   # HTTPS 길 '아는 기기만'(12/17)은 test_admit.py 에서 — 여기 시험 기기는 다 아는 것으로
assert os.path.dirname(os.path.abspath(lora_rx.__file__)) == SRV

T0 = int(time.mktime((2026, 12, 1, 9, 0, 0, 0, 0, -1)) * 1000)   # 맥 시간대 12/1 09:00 (하루 안에서 끝나게)
S = 1000
MIN = 60 * S
FLAG = {n: 1 << i for i, n in enumerate(report_decode.FLAGS)}


def rep(seq, made_ms, flags=0, batt=140):
    """1분 보고 (옛 24 B) — batt 140 = 3.90 V"""
    return struct.pack(">BHIIHhhhHBH", 1, seq & 0xFFFF, made_ms // 1000, 12345 + seq, 250, 2800, 100, 215, 51325, batt, flags).hex()


def lora(now_ms, eui, hx):
    return lora_rx.handle_event("up", {"deviceInfo": {"devEui": eui, "deviceName": "pcb3-2"}, "fPort": 1, "fCnt": 7, "dr": 2,
                                       "rxInfo": [{"rssi": -80, "snr": 9.5}],
                                       "data": base64.b64encode(bytes.fromhex(hx)).decode()}, now_ms=now_ms, via="lora")


def lte(now_ms, eui, *hxs):
    return lora_rx.handle_lte("".join(f"{eui},1,{h}\n" for h in hxs), now_ms=now_ms)


def dev(eui):
    return lora_rx._devices[eui]


def csv_seqs(eui, kind):
    """kind = "" (LoRa 파일) · "lte-" → 그 기기 줄의 순번 목록"""
    out = []
    for p in sorted(glob.glob(os.path.join(LOGS, "lora", kind + "2026-*.csv"))):
        with open(p, encoding="utf-8-sig", newline="") as f:
            out += [int(r["seq"]) for r in csv.DictReader(f) if r["dev_eui"] == eui]
    return out


def boots(eui):
    return [e for e in dev(eui)["track"]["events"] if e["kind"] == "boot"]


def test_hourly_batch():
    """LoRa 로 매분 받은 보고를 매시간 LTE 묶음이 또 실음 (첫 줄 = 60분 전) → 같은 줄에 lte_ms 만"""
    eui = "70b3d57ed00d0001"
    t = T0
    for k in range(70):
        lora(t + k * MIN + 3 * S, eui, rep(k, t + k * MIN))
    assert dev(eui)["last"]["seq"] == 69 and len(dev(eui)["recent"]) == 70
    now = t + 70 * MIN
    lte(now, eui, rep(10, t + 10 * MIN))                       # 60분 전 보고 (바이트 그대로) — 15분 창 밖
    d = dev(eui)
    assert d["last"]["seq"] == 69, d["last"]["seq"]            # last 가 뒤로 안 감
    assert len(d["recent"]) == 70
    r10 = [r for r in d["recent"] if r["seq"] == 10]
    assert len(r10) == 1 and r10[0]["lte_ms"] == now and r10[0]["lora_ms"] == t + 10 * MIN + 3 * S and r10[0]["rssi"] == -80
    assert csv_seqs(eui, "").count(10) == 1 and csv_seqs(eui, "lte-") == [10]   # LTE 파일엔 그 길로 처음 온 한 번
    # 한 POST 여러 줄 (묶음) — 다 이미 받은 것
    lte(now + 2 * S, eui, rep(10, t + 10 * MIN), rep(11, t + 11 * MIN), rep(12, t + 12 * MIN))
    assert len(d["recent"]) == 70 and d["last"]["seq"] == 69
    assert csv_seqs(eui, "lte-") == [10, 11, 12] and csv_seqs(eui, "").count(11) == 1
    # 다시 켠 수신기: last 와 recent 의 줄이 다른 객체여도 last 에 도착 시각이 붙음
    lora_rx._devices.clear()
    lora_rx._load()
    lte(now + 4 * S, eui, rep(69, t + 69 * MIN))
    d = dev(eui)
    assert d["last"]["seq"] == 69 and d["last"]["lte_ms"] == now + 4 * S and len(d["recent"]) == 70
    assert csv_seqs(eui, "lte-") == [10, 11, 12, 69]


def test_lora_resent():
    """LoRa 다시 보냄은 RESENT 비트로 바이트가 다름 → 같은 기록 (순번 + 시각)"""
    eui = "70b3d57ed00d0002"
    t = T0
    for k in range(5):
        lora(t + k * MIN, eui, rep(100 + k, t + k * MIN))
    total = dev(eui)["rx_total"]
    lora(t + 5 * MIN + 20 * S, eui, rep(101, t + 1 * MIN, flags=FLAG["RESENT"]))
    lora(t + 5 * MIN + 40 * S, eui, rep(101, t + 1 * MIN))       # 같은 바이트로 또
    d = dev(eui)
    assert len(d["recent"]) == 5 and d["last"]["seq"] == 104
    assert csv_seqs(eui, "").count(101) == 1 and d["rx_total"] == total and d["dup_total"] == 2
    # LTE 로 먼저 온 기록이 20분 뒤 LoRa 다시 보냄으로 → 한 줄, 전파 칸 채움, LoRa 파일에 한 줄
    lte(t + 6 * MIN, eui, rep(105, t + 6 * MIN))
    lora(t + 26 * MIN, eui, rep(105, t + 6 * MIN, flags=FLAG["RESENT"]))
    r = [x for x in d["recent"] if x["seq"] == 105]
    assert len(r) == 1 and r[0]["lte_ms"] == t + 6 * MIN and r[0]["lora_ms"] == t + 26 * MIN and r[0]["rssi"] == -80
    assert csv_seqs(eui, "").count(105) == 1 and csv_seqs(eui, "lte-") == [105]


def test_track_events():
    """같은 기록이 또 와도 BOOT 사건을 다시 안 냄 · 늦게 온 옛 보고로 셀 · 표시를 안 되돌림"""
    eui = "70b3d57ed00d0003"
    t = T0
    lora(t, eui, rep(200, t, flags=FLAG["BOOT"]))
    for k in range(1, 5):
        lora(t + k * MIN, eui, rep(200 + k, t + k * MIN, batt=150))   # 4.00 V
    assert len(boots(eui)) == 1
    lte(t + 65 * MIN, eui, rep(200, t, flags=FLAG["BOOT"]))            # 한 시간 뒤 LTE 묶음이 또 실음 (120 s 안 아님)
    lora(t + 66 * MIN, eui, rep(200, t, flags=FLAG["BOOT"] | FLAG["RESENT"]))
    assert len(boots(eui)) == 1, boots(eui)
    tr = dev(eui)["track"]
    assert tr["paths"]["lte"]["n"] == 1 and tr["paths"]["lte"]["mv"] is None   # 도착은 셈 · 옛 보고 셀은 안 씀
    mv = tr["paths"]["mcu"]["mv"]
    # 밀린 옛 보고가 처음 옴 (셀 낮음 표시 · 낮은 셀) → recent · CSV 엔 들어가지만 last · 셀 · 표시는 그대로
    lte(t + 67 * MIN, eui, rep(199, t - 1 * MIN, flags=FLAG["BATT_WARN"], batt=50))
    d = dev(eui)
    assert d["last"]["seq"] == 204 and any(r["seq"] == 199 for r in d["recent"]) and csv_seqs(eui, "lte-").count(199) == 1
    assert tr["paths"]["mcu"]["mv"] == mv and "BATT_WARN" not in tr["flags"]
    assert not any(e["kind"] == "batt_warn" for e in tr["events"])


def test_beyond_recent():
    """recent(240개) 밖의 옛 기록이 또 옴 → 순번 셈이 '이미 받음' → 새 줄 · CSV 없음"""
    eui = "70b3d57ed00d0004"
    t = T0
    n = lora_rx.RECENT_MAX + 20
    for k in range(n):
        lora(t + k * MIN, eui, rep(k, t + k * MIN))
    d = dev(eui)
    assert len(d["recent"]) == lora_rx.RECENT_MAX and d["recent"][0]["seq"] == 20
    lora(t + n * MIN, eui, rep(3, t + 3 * MIN, flags=FLAG["RESENT"]))
    lte(t + n * MIN + 5 * S, eui, rep(4, t + 4 * MIN))
    assert d["last"]["seq"] == n - 1 and d["recent"][-1]["seq"] == n - 1 and len(d["recent"]) == lora_rx.RECENT_MAX
    assert csv_seqs(eui, "").count(3) == 1 and 4 not in csv_seqs(eui, "lte-")


def test_lte_hourly_field():
    """LTE 도착 묶음 간격: 시간당 1줄뿐이어도 hourly · 켜 둔 채(매분)는 아님 — 페이지 enBatch 가 씀"""
    eui = "70b3d57ed00d0005"
    t = T0
    for h in range(4):
        lte(t + h * 60 * MIN + 2 * S, eui, rep(h * 60, t + h * 60 * MIN))
        p = dev(eui)["track"]["paths"]["lte"]
        assert p["hourly"] == (h >= 2), (h, p)
    assert p["burst_gap_ms"] == 60 * MIN
    eui = "70b3d57ed00d0006"
    for k in range(200):                                          # LTE_MINUTE: 매분
        lte(t + k * MIN, eui, rep(k, t + k * MIN))
    for k in range(200, 210):                                     # 끊김 두 번 (40분) 뒤 다시 매분
        lte(t + (k + 40) * MIN, eui, rep(k, t + (k + 40) * MIN))
    for k in range(210, 220):
        lte(t + (k + 80) * MIN, eui, rep(k, t + (k + 80) * MIN))
    assert dev(eui)["track"]["paths"]["lte"]["hourly"] is False
    saved = json.load(open(lora_rx.LATEST, encoding="utf-8"))["devices"]["70b3d57ed00d0005"]["track"]["paths"]["lte"]
    assert saved["hourly"] is True


def test_rewind_unsynced():
    """12/3 검수 14번: 0–299 를 받은 기기가 플래시를 지우고 시계도 안 맞은 채(2000년) 0 부터 다시 보냄 →
    버리지 않고 CSV 에 남기고, 1분 간격으로 3개 이어지면 순번을 다시 셈 · last 도 새것으로"""
    eui = "70b3d57ed00d0007"
    t = T0
    for k in range(300):
        lte(t + k * MIN, eui, rep(k, t + k * MIN))
    d = dev(eui)
    assert d["ack"]["s"] == 299 and d["ack"]["resets"] == 0
    # 지우고 다시 켬: 순번 0 부터 · 보고 시각은 2000-01-01 부터 1분씩 (시계 미동기). 매분 LTE 로
    t2 = t + 400 * MIN
    y2k = 946684800 * 1000
    for k in range(30):
        lte(t2 + k * MIN, eui, rep(k, y2k + k * MIN, flags=FLAG["TIME_UNSYNCED"] | (FLAG["BOOT"] if k == 0 else 0)))
        if k == 1:
            assert d["ack"]["resets"] == 0                        # 2개까지는 아직 다시 셈 아님 (그래도 버리지는 않음)
    assert csv_seqs(eui, "lte-").count(0) == 2 and csv_seqs(eui, "lte-").count(29) == 2, "되감긴 30개가 CSV 에 다 남아야 함"
    assert d["ack"]["resets"] == 1 and d["ack"]["s"] == 29, d["ack"]
    assert d["last"]["seq"] == 29
    # 같은 시계 미동기 상태에서 한 시간 묶음이 지난 보고를 한 POST 로 또 실음 → 다시 셈이 또 생기면 안 됨
    lte(t2 + 31 * MIN, eui, *[rep(k, y2k + k * MIN, flags=FLAG["TIME_UNSYNCED"]) for k in range(10, 20)])
    assert d["ack"]["resets"] == 1 and d["ack"]["s"] == 29
    # LoRa 다시 보냄(20 s 간격)으로 옛 순번이 이어 와도 다시 셈 아님
    for i, k in enumerate(range(5, 10)):
        lora(t2 + 32 * MIN + i * 20 * S, eui, rep(k, y2k + k * MIN, flags=FLAG["TIME_UNSYNCED"] | FLAG["RESENT"]))
    assert d["ack"]["resets"] == 1


def main():
    steps = []
    try:
        for label, fn in (("매시간 LTE 묶음이 1시간 전 보고를 또 실음", test_hourly_batch),
                          ("LoRa 다시 보냄(RESENT) · 두 길이 20분 벌어짐", test_lora_resent),
                          ("추적 사건 · 셀 · 표시를 되풀이 · 되돌리지 않음", test_track_events),
                          ("recent 밖 옛 기록이 또 옴", test_beyond_recent),
                          ("LTE 묶음 간격 hourly", test_lte_hourly_field),
                          ("시계 미동기 + 순번 되감김 (12/3 검수 14번)", test_rewind_unsynced)):
            fn()
            steps.append(label)
            print("통과:", label, flush=True)
        assert REPO_TOKEN_WAS or not os.path.exists(REPO_TOKEN), "저장소에 lte_token.txt 가 생김"
    finally:
        shutil.rmtree(TMP, ignore_errors=True)
    print(f"모두 통과 ({len(steps)}묶음)")


if __name__ == "__main__":
    main()
