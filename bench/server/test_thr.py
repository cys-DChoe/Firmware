#!/usr/bin/env python3
"""셀 문턱 (12/3, 설정 명령 09 · 이벤트 종류 7) 수신기 쪽 시험 — lora_rx.py 의 lora/cmd/<DevEUI>.json → LTE 대답 "C,09…" 줄,
계량기가 종류 7 로 같은 값을 알리면 파일을 지우고 끝.

    python3 bench/server/test_thr.py          # 그냥 돌리면 됨 (pytest 없이, assert 만)

test_events.py 처럼 lora_rx.py · ota_srv.py · report_decode.py 를 임시 폴더로 복사해 거기서 불러옴. 기록도 임시 폴더에만 씀.
"""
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
TMP = tempfile.mkdtemp(prefix="thr_test_")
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
ota_srv = _load("ota_srv")
lora_rx = _load("lora_rx")
lora_rx._lte_known = lambda eui: True   # HTTPS 길 '아는 기기만'(12/17)은 test_admit.py 에서 — 여기 시험 기기는 다 아는 것으로

EUI = "8992a03278a79d8b"
T0 = int(time.mktime((2026, 12, 3, 18, 0, 0, 0, 0, -1)) * 1000)
S = 1000
START = T0 // 1000


def cook(eseq):
    return struct.pack(">BBHIIII", 1, 1, eseq, START - 600, 300, 1000, 1000).hex()


def thr_ev(eseq, off, on, lte, bits):
    return (struct.pack(">BBHIHHHB", 1, 7, eseq, START, off, on, lte, bits) + b"\xff" * 5).hex()


def lte(now_ms, *lines):
    return lora_rx.handle_lte("\n".join(f"{EUI},9,{h}" for h in lines) + "\n", now_ms=now_ms)


def want_file(off, on, lte_mv, set_ms=T0):
    os.makedirs(lora_rx.THR_DIR, exist_ok=True)
    with open(lora_rx._thr_path(EUI), "w", encoding="utf-8") as f:
        json.dump({"off_mv": off, "on_mv": on, "lte_mv": lte_mv, "set_ms": set_ms}, f)


def dev():
    return lora_rx._devices[EUI]


def c_lines(replies):
    return [r for r in replies if r.startswith("C,")]


def test_range():
    v = lora_rx.thr_valid
    assert v(3000, 3200, 3000) and v(0, 0, 0) and v(3300, 0, 0)            # 3300 · 기본 3450
    assert not v(2800, 3200, 3000) and not v(3000, 3050, 3000)              # 멈춤 2.8 · 다시 < 멈춤 + 0.1
    assert not v(3400, 0, 0) and not v(3000, 3200, 3700) and not v(3000, 4200, 3000)
    assert not v("3000", 3200, 3000) and not v(None, 3200, 3000)
    assert lora_rx.thr_cmd(3000, 3200, 3000).hex() == "090bb80c800bb8"


def test_send_and_confirm():
    n, rep = lte(T0, cook(1))
    assert n == 1 and not c_lines(rep), rep                                 # 보낼 것 없음
    want_file(3000, 3200, 3000)
    _, rep = lte(T0 + 60 * S, cook(2))
    cl = c_lines(rep)
    c = bytes.fromhex("090BB80C800BB8")
    assert cl == ["C,090BB80C800BB8,%04X" % ota_srv.crc16(c)] and rep[0] == cl[0], rep
    assert dev()["batt_thr_want"]["sent_n"] == 1
    _, rep = lte(T0 + 120 * S, cook(3))
    assert not c_lines(rep), "2분 안엔 다시 안 실음"
    # 계량기가 기본값(옛 값)을 알림 → 아직 안 들어감, 다시 보냄
    _, rep = lte(T0 + 190 * S, thr_ev(4, 3250, 3450, 3300, 0))
    assert dev()["batt_thr"]["off_mv"] == 3250 and os.path.exists(lora_rx._thr_path(EUI))
    assert c_lines(rep) and dev()["batt_thr_want"]["sent_n"] == 2, rep
    # 같은 값을 알림 → 파일 지움 · 끝
    _, rep = lte(T0 + 250 * S, thr_ev(5, 3000, 3200, 3000, 7))
    assert not os.path.exists(lora_rx._thr_path(EUI))
    d = dev()
    assert d["batt_thr"] == dict(d["batt_thr"], off_mv=3000, on_mv=3200, lte_mv=3000, set=[True, True, True], event_seq=5)
    assert d["batt_thr_want"] is None and d["batt_thr_done"]["off_mv"] == 3000 and d["batt_thr_done"]["sent_n"] == 2
    _, rep = lte(T0 + 600 * S, cook(6))
    assert not c_lines(rep)
    # 늦게 온 옛 알림(순번 4)은 batt_thr 를 안 되돌림
    lte(T0 + 610 * S, thr_ev(4, 3250, 3450, 3300, 0))
    assert dev()["batt_thr"]["off_mv"] == 3000


def test_default_and_bad_file():
    want_file(0, 0, 0, set_ms=T0 + 700 * S)                                  # 모두 기본값으로
    _, rep = lte(T0 + 700 * S, cook(7))
    assert c_lines(rep) and c_lines(rep)[0].startswith("C,09000000000000,"), rep
    _, rep = lte(T0 + 760 * S, thr_ev(8, 3250, 3450, 3300, 0))
    assert not os.path.exists(lora_rx._thr_path(EUI)) and dev()["batt_thr"]["set"] == [False, False, False]
    want_file(2800, 3200, 3000)                                              # 범위 밖 파일 → 안 보냄
    _, rep = lte(T0 + 1000 * S, cook(9))
    assert not c_lines(rep), rep
    os.remove(lora_rx._thr_path(EUI))


def test_saved():
    with open(lora_rx.LATEST, encoding="utf-8") as f:
        d = json.load(f)["devices"][EUI]
    assert d["batt_thr"]["off_mv"] == 3250 and d["batt_thr_done"]["lte_mv"] == 0


def main():
    steps = []
    try:
        for label, fn in (("범위 검사 · 명령 바이트", test_range),
                          ("파일 → C 줄 · 2분 간격 · 같은 값 알림이면 끝 · 늦은 옛 알림 무시", test_send_and_confirm),
                          ("기본값으로 되돌리기 · 범위 밖 파일은 안 보냄", test_default_and_bad_file),
                          ("latest.json 에 남음", test_saved)):
            fn()
            steps.append(label)
            print("통과:", label, flush=True)
        assert REPO_TOKEN_WAS or not os.path.exists(REPO_TOKEN), "저장소에 lte_token.txt 가 생김"
    finally:
        shutil.rmtree(TMP, ignore_errors=True)
    print(f"모두 통과 ({len(steps)}묶음)")


if __name__ == "__main__":
    main()
