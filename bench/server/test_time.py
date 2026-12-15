#!/usr/bin/env python3
"""서버 시각 줄 "T,…"(12/15) 시험 — LoRa 없이 LTE 로 계량기 시계를 맞추는 대답 줄.

    python3 bench/server/test_time.py         # pytest 없이, assert 만

test_ack.py 처럼 lora_rx.py 등을 임시 폴더로 복사해 거기서 불러옴.
"""
import binascii
import importlib.util
import os
import re
import shutil
import struct
import sys
import tempfile

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", ".."))
TMP = tempfile.mkdtemp(prefix="time_test_")
SRV = os.path.join(TMP, "srv")
for d in (SRV, os.path.join(TMP, "logs")):
    os.makedirs(d)
for src in (os.path.join(HERE, "lora_rx.py"), os.path.join(HERE, "ota_srv.py"), os.path.join(HERE, "gm_udp.py"),
            os.path.join(REPO, "tools", "report_decode.py")):
    shutil.copy(src, SRV)
os.environ["BENCH_LOG_DIR"] = os.path.join(TMP, "logs")
os.environ.pop("BENCH_OTA_DIR", None)
sys.path[:] = [p for p in sys.path if os.path.abspath(p or ".") != HERE]
sys.path.insert(0, SRV)


def _load(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(SRV, name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


ota_srv = _load("ota_srv")
report_decode = _load("report_decode")
lora_rx = _load("lora_rx")
lora_rx.ACK_HOLD_MS = 0

T0 = 1_800_000_000_000
MIN = 60 * 1000
UNSYNC = 1 << report_decode.FLAGS.index("TIME_UNSYNCED")


def rep(seq, unix_s, flags=0):
    return struct.pack(">BHIIHhhhHBH", 1, seq & 0xFFFF, unix_s, 12345, 250, 2800, 100, 215, 51325, 140, flags).hex()


def parse_t(line):
    """계량기처럼 T 줄을 풂 → Unix 초 (모양 · CRC 가 틀리면 None)"""
    m = re.fullmatch(r"T,([0-9A-F]{8}),([0-9A-F]{4})", line)
    if not m:
        return None
    v = int(m.group(1), 16)
    return v if binascii.crc_hqx(struct.pack(">I", v), 0xFFFF) == int(m.group(2), 16) else None


def t_lines(lines):
    return [x for x in lines if x.startswith("T,")]


def test_format():
    ln = lora_rx.time_line(T0 + 999)
    assert len(ln) == 15 and ln[10] == "," and parse_t(ln) == T0 // 1000
    assert parse_t(ln[:-1] + ("0" if ln[-1] != "0" else "1")) is None


def test_unsynced_gets_time_then_gap():
    eui = "70b3d57ed0070001"
    _, r = lora_rx.handle_lte(f"{eui},1,{rep(1, 946684800, UNSYNC)}\n", now_ms=T0)
    assert [parse_t(x) for x in t_lines(r)] == [T0 // 1000]
    _, r = lora_rx.handle_lte(f"{eui},1,{rep(2, 946684860, UNSYNC)}\n", now_ms=T0 + MIN)
    assert t_lines(r) == []                                   # 10분 안엔 또 안 실음
    _, r = lora_rx.handle_lte(f"{eui},1,{rep(3, 946685400, UNSYNC)}\n", now_ms=T0 + 11 * MIN)
    assert len(t_lines(r)) == 1                               # 아직 안 맞았으면 10분 뒤 다시


def test_synced_once_a_day():
    eui = "70b3d57ed0070002"
    _, r = lora_rx.handle_lte(f"{eui},1,{rep(1, T0 // 1000)}\n", now_ms=T0)
    assert len(t_lines(r)) == 1                               # 처음 본 기기엔 한 번 (시계 밀림 맞춤)
    _, r = lora_rx.handle_lte(f"{eui},1,{rep(2, T0 // 1000 + 3600)}\n", now_ms=T0 + 60 * MIN)
    assert t_lines(r) == []
    _, r = lora_rx.handle_lte(f"{eui},1,{rep(3, T0 // 1000 + 86400)}\n", now_ms=T0 + 24 * 60 * MIN)
    assert len(t_lines(r)) == 1                               # 하루 뒤 다시


def test_order_and_two_devices():
    a, b = "70b3d57ed0070003", "70b3d57ed0070004"
    _, r = lora_rx.handle_lte(f"{a},1,{rep(1, 946684800, UNSYNC)}\n", now_ms=T0)
    assert r[0].startswith("A,") and r[1].startswith("T,")    # A 다음 T (둘 다 조각 0 앞쪽)
    _, r = lora_rx.handle_lte(f"{a},1,{rep(2, 946684860, UNSYNC)}\n{b},1,{rep(1, 946684860, UNSYNC)}\n", now_ms=T0 + 30 * MIN)
    assert t_lines(r) == []                                   # 기기 둘이면 줄에 기기 표시가 없어 안 실음


if __name__ == "__main__":
    try:
        for name, fn in list(globals().items()):
            if name.startswith("test_") and callable(fn):
                fn()
                print("ok", name)
    finally:
        shutil.rmtree(TMP, ignore_errors=True)
