#!/usr/bin/env python3
"""서버 시각 줄 "T,…"(12/15) 시험 — LoRa 없이 LTE 로 계량기 시계를 맞추는 대답 줄.
12/17: 시계가 맞은 기기에도 한 시간에 한 번(견주는 간격 50분) · 실을 때마다 lora/timesync-YYYY-MM-DD.csv 에 한 줄 (_timesync_note).
12/17 셋째 묶음: 칸 3개(unsynced_before · set_via · event_seq)가 늘었음 — 옛 칸 이름으로 시작된 그날 파일은 두고 -c13.csv 에 (종류 12 의 stepped 줄은 test_ev12.py).

    python3 bench/server/test_time.py         # pytest 없이, assert 만

test_ack.py 처럼 lora_rx.py 등을 임시 폴더로 복사해 거기서 불러옴.
"""
import binascii
import csv
import importlib.util
import os
import re
import shutil
import struct
import sys
import tempfile
import time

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
lora_rx._lte_known = lambda eui: True   # HTTPS 길 '아는 기기만'(12/17)은 test_admit.py 에서 — 여기 시험 기기는 다 아는 것으로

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


def test_synced_once_an_hour():
    """시계가 맞은 기기: 한 시간에 한 번 (12/17 유섭님 — 전엔 하루에 한 번). 견주는 간격은 50분"""
    assert lora_rx.TIME_LINE_HOUR_MS == 50 * MIN and not hasattr(lora_rx, "TIME_LINE_DAY_MS")
    eui = "70b3d57ed0070002"
    _, r = lora_rx.handle_lte(f"{eui},1,{rep(1, T0 // 1000)}\n", now_ms=T0)
    assert len(t_lines(r)) == 1                               # 처음 본 기기엔 한 번 (시계 밀림 맞춤)
    _, r = lora_rx.handle_lte(f"{eui},1,{rep(2, T0 // 1000 + 60)}\n", now_ms=T0 + MIN)
    assert t_lines(r) == []                                   # 같은 묶음의 다음 줄엔 안 실음
    _, r = lora_rx.handle_lte(f"{eui},1,{rep(3, T0 // 1000 + 2940)}\n", now_ms=T0 + 50 * MIN - 1)
    assert t_lines(r) == []                                   # 50분 안엔 안 실음
    _, r = lora_rx.handle_lte(f"{eui},1,{rep(4, T0 // 1000 + 3000)}\n", now_ms=T0 + 50 * MIN)
    assert [parse_t(x) for x in t_lines(r)] == [T0 // 1000 + 3000]


def test_every_hourly_batch():
    """계량기 묶음은 3599–3609초마다 옴 → 묶음마다 꼭 한 번 (60분으로 견주면 3599초 묶음에서 걸렀음). 묶음 안의 뒤 패킷엔 안 실음"""
    eui = "70b3d57ed0070005"
    t, seq, got = T0 + 100 * 3600 * 1000, 0, []
    for gap_s in (0, 3599, 3609, 3599, 3599, 3605, 3609, 3600):
        t += gap_s * 1000
        n = 0
        for k in range(3):                                    # 한 묶음 = 패킷 3개가 몇 초 사이에
            seq += 1
            _, r = lora_rx.handle_lte(f"{eui},1,{rep(seq, (t + k * 2000) // 1000)}\n", now_ms=t + k * 2000, signed=True)
            n += len(t_lines(r))
            if t_lines(r):
                assert k == 0 and parse_t(t_lines(r)[0]) == t // 1000
        got.append(n)
    assert got == [1] * 8, got


def test_order_and_two_devices():
    a, b = "70b3d57ed0070003", "70b3d57ed0070004"
    _, r = lora_rx.handle_lte(f"{a},1,{rep(1, 946684800, UNSYNC)}\n", now_ms=T0)
    assert r[0].startswith("A,") and r[1].startswith("T,")    # A 다음 T (둘 다 조각 0 앞쪽)
    _, r = lora_rx.handle_lte(f"{a},1,{rep(2, 946684860, UNSYNC)}\n{b},1,{rep(1, 946684860, UNSYNC)}\n", now_ms=T0 + 30 * MIN)
    assert t_lines(r) == []                                   # 기기 둘이면 줄에 기기 표시가 없어 안 실음


def sync_rows(day_ms):
    """그날 시각 맞춤 기록 파일 → (칸 이름, 줄들)"""
    path = os.path.join(lora_rx.LOG_DIR, "timesync-" + time.strftime("%Y-%m-%d", time.localtime(day_ms / 1000)) + ".csv")
    with open(path, encoding="utf-8-sig", newline="") as f:
        rows = list(csv.reader(f))
    return rows[0], [dict(zip(rows[0], r)) for r in rows[1:]]


def test_log_file():
    """T 줄을 실을 때마다 lora/timesync-YYYY-MM-DD.csv 에 한 줄 (12/17): 맥 시각 · DevEUI · 이름 · 보낸 Unix 초 · 까닭 · 길"""
    eui = "70b3d57ed0070006"
    t = T0 + 400 * 3600 * 1000                                # 앞 시험들과 다른 날
    day = time.strftime("%Y-%m-%d", time.localtime(t / 1000))
    assert not os.path.exists(os.path.join(lora_rx.LOG_DIR, f"timesync-{day}.csv"))
    _, r = lora_rx.handle_lte(f"{eui},1,{rep(1, 946684800, UNSYNC)}\n", now_ms=t + 123)            # HTTPS 길 · 시계 안 맞음
    sent1 = parse_t(t_lines(r)[0])
    lora_rx._devices[eui]["name"] = "gasmeter-test-06"
    _, r = lora_rx.handle_lte(f"{eui},1,{rep(2, 946684860, UNSYNC)}\n", now_ms=t + MIN)            # 10분 안 — 안 실음 → 줄도 없음
    assert t_lines(r) == []
    _, r = lora_rx.handle_lte(f"{eui},1,{rep(3, 946685400, UNSYNC)}\n", now_ms=t + 11 * MIN, signed=True)   # UDP 길 · 아직 안 맞음
    sent2 = parse_t(t_lines(r)[0])
    _, r = lora_rx.handle_lte(f"{eui},1,{rep(4, (t + 70 * MIN) // 1000)}\n", now_ms=t + 70 * MIN, signed=True)   # 맞은 뒤 주기
    sent3 = parse_t(t_lines(r)[0])
    head, rows = sync_rows(t)
    assert head == ["time", "dev_eui", "name", "kind", "reason", "path", "sent_unix", "old_unix", "new_unix", "diff_s",
                    "unsynced_before", "set_via", "event_seq"] == lora_rx.TIMESYNC_HEAD   # 끝 3칸은 12/17 셋째 묶음 (종류 12 — test_ev12.py)
    assert all(x["unsynced_before"] == x["set_via"] == x["event_seq"] == "" for x in rows)   # sent 줄은 새 칸이 빔
    mine = [x for x in rows if x["dev_eui"] == eui]
    assert len(mine) == 3 and all(x["kind"] == "sent" and x["old_unix"] == x["new_unix"] == x["diff_s"] == "" for x in mine), mine
    assert [(x["reason"], x["path"], int(x["sent_unix"])) for x in mine] == \
           [("unsynced", "https", sent1), ("unsynced", "udp", sent2), ("periodic", "udp", sent3)]
    assert (sent1, sent2, sent3) == (t // 1000, (t + 11 * MIN) // 1000, (t + 70 * MIN) // 1000)
    assert [x["name"] for x in mine] == [eui, "gasmeter-test-06", "gasmeter-test-06"]              # 이름 = 그때의 기기 이름
    assert mine[0]["time"] == time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(t / 1000)) + ".123"   # 맥 시각 (다른 CSV 와 같은 모양)
    raw = open(os.path.join(lora_rx.LOG_DIR, f"timesync-{day}.csv"), "rb").read()
    assert raw.startswith(b"\xef\xbb\xbf" + b"time,dev_eui,") and raw.count(b"time,dev_eui,") == 1     # 칸 이름은 처음 한 번
    # 날이 바뀌면 새 파일 (칸 이름부터)
    t2 = t + 24 * 3600 * 1000
    _, r = lora_rx.handle_lte(f"{eui},1,{rep(5, t2 // 1000)}\n", now_ms=t2, signed=True)
    head2, rows2 = sync_rows(t2)
    assert head2 == head and [x["reason"] for x in rows2 if x["dev_eui"] == eui] == ["periodic"]
    assert len([x for x in sync_rows(t)[1] if x["dev_eui"] == eui]) == 3
    # 기기 둘이 한 POST 에 — T 줄이 없으니 기록도 없음
    other = "70b3d57ed0070007"
    n0 = len(sync_rows(t2)[1])
    _, r = lora_rx.handle_lte(f"{eui},1,{rep(6, t2 // 1000 + 4000)}\n{other},1,{rep(1, t2 // 1000 + 4000)}\n", now_ms=t2 + 4000 * 1000)
    assert t_lines(r) == [] and len(sync_rows(t2)[1]) == n0


def test_note_hook():
    """_timesync_note: 나중에 계량기가 '시계를 고쳤다'고 알리면 같은 파일에 stepped 줄로 (옛 · 새 시각 · 차이)"""
    eui, t = "70b3d57ed0070008", T0 + 900 * 3600 * 1000
    assert lora_rx._timesync_note(eui, "gm", "stepped", t, path="udp", old_unix=946684805, new_unix=1_800_000_000) is True
    assert lora_rx._timesync_note(eui, "gm", "stepped", t + 1000, old_unix=1_800_003_605, new_unix=1_800_003_600, diff_s=-5) is True
    assert lora_rx._timesync_note(eui, "gm", "sent", t + 2000, reason="periodic", path="https", sent_unix=1_800_003_602, bogus=1) is True
    head, rows = sync_rows(t)
    assert [(x["kind"], x["reason"], x["path"], x["sent_unix"], x["old_unix"], x["new_unix"], x["diff_s"]) for x in rows] == [
        ("stepped", "", "udp", "", "946684805", "1800000000", str(1_800_000_000 - 946684805)),   # 차이는 안 주면 새 − 옛
        ("stepped", "", "", "", "1800003605", "1800003600", "-5"),
        ("sent", "periodic", "https", "1800003602", "", "", "")]                                # 모르는 칸(bogus)은 안 씀
    assert all(len(r) == len(head) for r in csv.reader(open(os.path.join(lora_rx.LOG_DIR, "timesync-" + time.strftime(
        "%Y-%m-%d", time.localtime(t / 1000)) + ".csv"), encoding="utf-8-sig", newline="")))
    # 틀린 kind · 못 쓰는 폴더여도 예외 없이 False (보고 받기를 안 막음)
    assert lora_rx._timesync_note(eui, "gm", "moved", t + 3000) is False and len(sync_rows(t)[1]) == 3
    real = lora_rx.LOG_DIR
    lora_rx.LOG_DIR = os.path.join(real, "latest.json", "x")  # 파일 밑이라 못 만듦
    try:
        assert lora_rx._timesync_note(eui, "gm", "sent", t + 4000, reason="periodic", path="udp", sent_unix=1) is False
    finally:
        lora_rx.LOG_DIR = real


def test_old_head_rolls():
    """칸을 늘린 날 (12/17 셋째 묶음): 그날 파일이 옛 칸 이름(10칸)으로 이미 시작됐으면 그 파일은 그대로 두고 timesync-날짜-c13.csv 에 씀"""
    eui, t = "70b3d57ed0070009", T0 + 1300 * 3600 * 1000
    day = time.strftime("%Y-%m-%d", time.localtime(t / 1000))
    old_path = os.path.join(lora_rx.LOG_DIR, f"timesync-{day}.csv")
    new_path = os.path.join(lora_rx.LOG_DIR, f"timesync-{day}-c13.csv")
    old_body = "\ufefftime,dev_eui,name,kind,reason,path,sent_unix,old_unix,new_unix,diff_s\r\n2026-01-01T00:00:00.000,aa,gm,sent,periodic,udp,1,,,\r\n"
    with open(old_path, "w", encoding="utf-8", newline="") as f:
        f.write(old_body)
    assert lora_rx._timesync_note(eui, "gm", "sent", t, reason="periodic", path="udp", sent_unix=5) is True
    assert lora_rx._timesync_note(eui, "gm", "stepped", t + 1000, reason="drift", path="lte", old_unix=10, new_unix=22, unsynced_before=0,
                                  set_via="lte", event_seq=7) is True
    assert open(old_path, encoding="utf-8", newline="").read() == old_body                   # 옛 파일은 한 글자도 안 바뀜
    rows = list(csv.reader(open(new_path, encoding="utf-8-sig", newline="")))
    assert rows[0] == lora_rx.TIMESYNC_HEAD and [len(r) for r in rows] == [13, 13, 13]
    assert rows[2][3:] == ["stepped", "drift", "lte", "", "10", "22", "12", "0", "lte", "7"]
    # 다음 날은 다시 보통 이름 (새 칸 이름으로 시작)
    t2 = t + 24 * 3600 * 1000
    assert lora_rx._timesync_note(eui, "gm", "sent", t2, reason="periodic", path="udp", sent_unix=6) is True
    day2 = time.strftime("%Y-%m-%d", time.localtime(t2 / 1000))
    assert os.path.exists(os.path.join(lora_rx.LOG_DIR, f"timesync-{day2}.csv")) and not os.path.exists(os.path.join(lora_rx.LOG_DIR, f"timesync-{day2}-c13.csv"))
    assert lora_rx._timesync_note(eui, "gm", "sent", t2 + 1, reason="periodic", path="udp", sent_unix=7) is True
    assert len(sync_rows(t2)[1]) == 2


if __name__ == "__main__":
    try:
        for name, fn in list(globals().items()):
            if name.startswith("test_") and callable(fn):
                fn()
                print("ok", name)
    finally:
        shutil.rmtree(TMP, ignore_errors=True)
