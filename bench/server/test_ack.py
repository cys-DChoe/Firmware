#!/usr/bin/env python3
"""받은 순번 알림(ack, 12/1 유섭님) 시험 — 수신기(lora_rx.py)가 1분 보고 순번을 세어 S 를 정하고 LTE 대답 "A,…" · LoRa 08 SS SS 로 알리는 것.

    python3 bench/server/test_ack.py          # 그냥 돌리면 됨 (pytest 없이, assert 만)

주의: test_ota_srv.py 처럼 lora_rx.py · ota_srv.py · report_decode.py 를 임시 폴더로 복사해 거기서 불러옴 (저장소에 lte_token.txt 가 안 생기게).
임시 폴더: 환경변수 ACK_TEST_DIR (없으면 새로 만들고 끝나면 지움).
"""
import base64
import binascii
import http.client
import importlib.util
import json
import os
import re
import shutil
import struct
import sys
import tempfile
import threading
import time

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", ".."))
OWN_TMP = not os.environ.get("ACK_TEST_DIR")
TMP = os.path.abspath(os.environ.get("ACK_TEST_DIR") or tempfile.mkdtemp(prefix="ack_test_"))
SRV = os.path.join(TMP, "srv")
OTA_DIR = os.path.join(SRV, "ota")
REPO_TOKEN = os.path.join(HERE, "lte_token.txt")
REPO_TOKEN_WAS = os.path.exists(REPO_TOKEN)

for d in (SRV, os.path.join(TMP, "logs")):
    shutil.rmtree(d, ignore_errors=True)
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
lora_rx.TIME_LINE_HOUR_MS = 10 ** 15   # 시각 줄 "T,…"(12/15)은 test_time.py 에서 — 여기 대답 비교엔 안 끼게
lora_rx._lte_known = lambda eui: True   # HTTPS 길 '아는 기기만'(12/17)은 test_admit.py 에서 — 여기 시험 기기는 다 아는 것으로
assert os.path.dirname(os.path.abspath(lora_rx.__file__)) == SRV and lora_rx.OTA_DIR == OTA_DIR
HOLD_MS = getattr(lora_rx, "ACK_HOLD_MS", 3 * 3600 * 1000)
lora_rx.ACK_HOLD_MS = 0   # 아래 옛 시험은 처음 보는 기기에도 A 를 바로 — 3시간 기다림(12/1 검수 c-1)은 test_hold_* 에서 되살려 봄

T0 = 1_800_000_000_000
S = 1000
MIN = 60 * S
DAY = 24 * 60 * MIN
BOOT = 1 << report_decode.FLAGS.index("BOOT")


def rep(seq, unix_s, flags=0):
    """1분 보고 (옛 24 B — 순번 · 시각만 다르면 됨)"""
    return struct.pack(">BHIIHhhhHBH", 1, seq & 0xFFFF, unix_s, 12345, 250, 2800, 100, 215, 51325, 140, flags).hex()


def lte(now_ms, *lines):
    return lora_rx.handle_lte("\n".join(lines) + "\n", now_ms=now_ms)


def lora(now_ms, eui, port, hx):
    return lora_rx.handle_event("up", {"deviceInfo": {"devEui": eui, "deviceName": "m" + eui[-4:]}, "fPort": port, "fCnt": 1,
                                       "data": base64.b64encode(bytes.fromhex(hx)).decode()}, now_ms=now_ms, via="lora")


def up_lte(now_ms, eui, seq, made_ms=None, flags=0):
    """LTE 로 1분 보고 하나 (만든 시각 = made_ms, 없으면 받은 시각) → 대답 줄"""
    return lte(now_ms, f"{eui},1,{rep(seq, (now_ms if made_ms is None else made_ms) // 1000, flags)}")[1]


def up_lora(now_ms, eui, seq, made_ms=None, flags=0):
    return lora(now_ms, eui, 1, rep(seq, (now_ms if made_ms is None else made_ms) // 1000, flags))


def ack(eui):
    return lora_rx._devices[eui]["ack"]


def A(s):
    return lora_rx.ack_line(s)


def parse_a(line):
    """계량기처럼 A 줄을 풂 → 순번 (CRC 가 틀리면 None)"""
    m = re.fullmatch(r"A,([0-9A-F]{4}),([0-9A-F]{4})", line)
    if not m:
        return None
    s = int(m.group(1), 16)
    return s if binascii.crc_hqx(struct.pack(">H", s), 0xFFFF) == int(m.group(2), 16) else None


def test_format():
    assert lora_rx.ack_line(0x1234) == "A,1234,%04X" % binascii.crc_hqx(b"\x12\x34", 0xFFFF)
    for s in (0, 1, 0x00FF, 0x8000, 0xFFFF):
        ln = lora_rx.ack_line(s)
        assert len(ln) == 11 and parse_a(ln) == s
    assert lora_rx.ack_line(0x10005) == lora_rx.ack_line(5)
    assert parse_a("A,1234,0000") is None
    assert lora_rx.ack_cmd(0x1234) == bytes.fromhex("081234") and lora_rx.ack_cmd(0) == bytes.fromhex("080000")
    assert lora_rx.lte_reply_body([A(7)]) == (A(7) + "\n").encode()


def test_contiguous_gap():
    eui = "70b3d57ed0060001"
    t = T0
    for i, seq in enumerate(range(10, 15)):
        assert up_lte(t + i * MIN, eui, seq) == [A(seq)]          # S 가 바뀔 때마다 알림
        assert ack(eui)["s"] == seq
    t += 5 * MIN
    assert up_lte(t, eui, 16) == []                               # 15 가 빠짐 → S 그대로 14 · 10분 안이라 안 알림
    assert up_lte(t + 1 * MIN, eui, 17) == []
    assert ack(eui)["s"] == 14 and len(ack(eui)["runs"]) == 2
    assert up_lte(t + 2 * MIN, eui, 17) == []                     # 같은 보고가 또 옴
    assert up_lte(t + 8 * MIN, eui, 18) == []
    assert up_lte(t + 9 * MIN, eui, 19) == [A(14)]                # 마지막 알림(14) 뒤 10분 → 같은 S 라도 한 번
    assert up_lte(t + 10 * MIN, eui, 19) == []
    # 빠졌던 15 가 늦게 옴 (LoRa · 만든 시각은 옛것) → 이어짐
    assert up_lora(t + 11 * MIN, eui, 15, made_ms=t - 1 * MIN) is not None
    assert ack(eui)["s"] == 19 and len(ack(eui)["runs"]) == 1 and ack(eui)["runs"][0][:2] == [10, 19]
    assert up_lte(t + 12 * MIN, eui, 20) == [A(20)]
    # 빈 칸이 여럿
    for k, seq in enumerate((21, 23, 24, 26)):
        up_lte(t + (13 + k) * MIN, eui, seq)
    assert ack(eui)["s"] == 21 and len(ack(eui)["runs"]) == 3
    up_lte(t + 18 * MIN, eui, 25, made_ms=t + 15 * MIN)
    assert ack(eui)["s"] == 21 and len(ack(eui)["runs"]) == 2
    up_lte(t + 19 * MIN, eui, 22, made_ms=t + 13 * MIN)
    assert ack(eui)["s"] == 26 and len(ack(eui)["runs"]) == 1


def test_gap_expiry():
    eui = "70b3d57ed0060002"
    t = T0
    up_lte(t, eui, 100)
    up_lte(t + 1 * MIN, eui, 101)
    for k in range(3):
        up_lte(t + (3 + k) * MIN, eui, 103 + k)                  # 102 빠짐 · 103 은 t+3분에 만들어짐
    assert ack(eui)["s"] == 101
    # 101 이 창을 벗어나도 102 는 103 의 시각까지 만들어졌을 수 있음 → 아직 안 건너뜀
    up_lte(t + 7 * DAY + 2 * MIN, eui, 106)
    assert ack(eui)["s"] == 101
    # 103 의 시각이 창을 벗어나면 건너뜀
    assert up_lte(t + 7 * DAY + 3 * MIN, eui, 107) == [A(107)]
    assert ack(eui)["s"] == 107 and ack(eui)["runs"][0][0] == 103 and len(ack(eui)["runs"]) == 1
    # 건너뛴 102 가 이제야 와도 S 는 그대로 (뒤로 안 감)
    up_lora(t + 7 * DAY + 4 * MIN, eui, 102, made_ms=t + 2 * MIN)
    assert ack(eui)["s"] == 107
    # 앞쪽 덩어리만 창 밖이고 빈 칸 뒤가 창 안이면 그대로 둠 — 새 보고가 없을 때도 다음 보고 때 다시 따짐
    up_lte(t + 7 * DAY + 5 * MIN, eui, 110)
    assert ack(eui)["s"] == 107
    up_lte(t + 14 * DAY + 6 * MIN, eui, 111)                       # 110 은 창 안 (111 과 이어짐) · 108–109 는 110 시각 기준으로 창 밖
    assert ack(eui)["s"] == 111


def test_wrap():
    eui = "70b3d57ed0060003"
    t = T0
    for i, seq in enumerate((65533, 65534, 65535, 0, 1)):
        up_lte(t + i * MIN, eui, seq)
    assert ack(eui)["s"] == 1 and ack(eui)["s_hex"] == "0001" and len(ack(eui)["runs"]) == 1
    assert ack(eui)["runs"][0][:2] == [65533, 65537]
    up_lte(t + 6 * MIN, eui, 3)                                    # 2 빠짐
    assert ack(eui)["s"] == 1
    assert up_lte(t + 7 * MIN, eui, 2, made_ms=t + 5 * MIN) == [A(3)]
    assert ack(eui)["runs"] == [[65533, 65539, ack(eui)["runs"][0][2], (t + 6 * MIN) // 1000]]
    # 빈 칸이 한 바퀴 경계에 걸침
    eui = "70b3d57ed0060033"
    for i, seq in enumerate((65534, 1, 2)):
        up_lte(t + i * MIN, eui, seq)
    assert ack(eui)["s"] == 65534
    up_lora(t + 3 * MIN, eui, 0, made_ms=t + 1 * MIN)
    up_lora(t + 3 * MIN, eui, 65535, made_ms=t + 1 * MIN)
    assert ack(eui)["s"] == 2


def test_both_paths():
    eui = "70b3d57ed0060004"
    t = T0
    hx = rep(0, t // 1000)
    lora(t, eui, 1, hx)
    assert ack(eui)["s"] == 0
    assert lte(t + 20 * S, f"{eui},1,{hx}")[1] == [A(0)]           # 같은 보고가 LTE 로 또 옴 → 셈은 그대로, 알림은 LTE 로 처음
    assert lora_rx._devices[eui]["recent"][-1]["lora_ms"] == t and lora_rx._devices[eui]["recent"][-1]["lte_ms"] == t + 20 * S
    assert up_lte(t + 1 * MIN, eui, 1) == [A(1)]
    up_lora(t + 2 * MIN, eui, 2)
    assert ack(eui)["s"] == 2
    assert up_lte(t + 3 * MIN, eui, 3) == [A(3)]
    up_lora(t + 3 * MIN + 5 * S, eui, 3, made_ms=t + 3 * MIN)      # LTE 로 받은 것이 LoRa 로도 옴
    assert ack(eui)["s"] == 3 and ack(eui)["runs"][0][:2] == [0, 3]
    up_lora(t + 5 * MIN, eui, 5)                                   # 4 는 아무 길로도 안 옴
    assert ack(eui)["s"] == 3
    assert up_lte(t + 6 * MIN, eui, 4, made_ms=t + 4 * MIN) == [A(5)]   # 다시 보낸 것이 LTE 로


def test_reboot_fresh():
    t = T0
    eui = "70b3d57ed0060005"
    assert up_lte(t, eui, 500) == [A(500)]                        # 처음 보는 기기: 처음 받은 순번부터
    up_lte(t + 1 * MIN, eui, 501)
    up_lte(t + 3 * MIN, eui, 502, flags=BOOT)                     # 다시 켜짐 — 순번은 이어짐
    assert ack(eui)["s"] == 502 and ack(eui)["resets"] == 0
    up_lora(t + 4 * MIN, eui, 499, made_ms=t - 1 * MIN)           # 처음 받기 전 것이 늦게 옴 → 무시
    assert ack(eui)["s"] == 502 and ack(eui)["runs"][0][0] == 500
    up_lte(t + 5 * MIN, eui, 504)
    # 순번을 다시 셈 (플래시 지움 · 새 기기): 순번은 뒤로, 시각은 새것
    assert up_lte(t + 10 * MIN, eui, 0, flags=BOOT) == [A(0)]
    a = ack(eui)
    assert a["s"] == 0 and a["resets"] == 1 and a["reset_ms"] == t + 10 * MIN and a["runs"] == [[0, 0, (t + 10 * MIN) // 1000, (t + 10 * MIN) // 1000]]
    assert "lora" not in a and a["lte"]["s"] == 0
    assert any(e["kind"] == "ack_reset" for e in lora_rx._devices[eui]["track"]["events"])
    up_lte(t + 11 * MIN, eui, 1)
    assert ack(eui)["s"] == 1
    # 옛 순번을 다시 보낸 것(시각이 옛것)은 다시 셈이 아님
    up_lora(t + 12 * MIN, eui, 503, made_ms=t + 4 * MIN)
    assert ack(eui)["s"] == 1 and ack(eui)["resets"] == 1
    # RTC 가 안 맞으면(시각 0) 다시 셈으로 안 봄
    lora(t + 13 * MIN, eui, 1, rep(0, 0))
    assert ack(eui)["s"] == 1 and ack(eui)["resets"] == 1
    # 앞으로 크게 뛴 것: 40000 → 0 은 한 바퀴 넘어 25536 앞 — 1분 사이엔 못 감 → 다시 셈
    eui = "70b3d57ed0060055"
    up_lte(t, eui, 40000)
    up_lte(t + 1 * MIN, eui, 40001)
    up_lte(t + 2 * MIN, eui, 0)
    assert ack(eui)["s"] == 0 and ack(eui)["resets"] == 1
    # 오래 꺼져 있다 와도(시간이 넉넉) 빈 칸일 뿐
    up_lte(t + 3 * DAY, eui, 2000)
    assert ack(eui)["s"] == 0 and ack(eui)["resets"] == 1 and len(ack(eui)["runs"]) == 2
    # 이 기능 전부터 받던 기기: recent 의 1분 보고로 채우고 시작
    eui = "70b3d57ed0060056"
    for i, seq in enumerate((70, 71, 73)):
        up_lte(t + i * MIN, eui, seq)
    del lora_rx._devices[eui]["ack"]
    up_lte(t + 4 * MIN, eui, 74)
    assert ack(eui)["s"] == 71 and [r[:2] for r in ack(eui)["runs"]] == [[70, 71], [73, 74]]


def test_restart():
    eui = "70b3d57ed0060006"
    t = T0
    for i, seq in enumerate((1, 2, 4)):
        up_lte(t + i * MIN, eui, seq)
    before = json.loads(json.dumps(ack(eui)))
    assert before["s"] == 2 and before["lte"] == {"s": 2, "ms": t + 1 * MIN}
    saved = json.load(open(lora_rx.LATEST, encoding="utf-8"))["devices"][eui]["ack"]
    assert saved == before
    lora_rx._devices.clear()
    lora_rx._load()                                                # 수신기를 다시 켬
    assert ack(eui) == before
    assert lte(t + 3 * MIN, f"{eui},1,{rep(4, (t + 2 * MIN) // 1000)}")[1] == []   # 같은 S · 10분 안 → 안 알림
    assert up_lte(t + 4 * MIN, eui, 3, made_ms=t + 1 * MIN + 30 * S) == [A(4)]
    lora_rx._devices.clear()
    lora_rx._load()
    assert ack(eui)["s"] == 4 and ack(eui)["sent_s"] == 4 and ack(eui)["sent_via"] == "lte" and ack(eui)["sent_ms"] == t + 4 * MIN


def test_lte_rate():
    eui, eui2 = "70b3d57ed0060007", "70b3d57ed0060077"
    t = T0
    assert lte(t, f"{eui},9,00") == (1, [])                       # 1분 보고가 없는 POST 엔 안 실음
    assert lte(t, *[f"{eui},1,{rep(s, t // 1000 - 60 + s)}" for s in range(3)]) == (3, [A(2)])   # 여러 줄이어도 한 줄
    assert lte(t + 1 * MIN, f"{eui},9,00") == (1, [])
    assert lte(t + 11 * MIN, f"{eui},9,00") == (1, [])             # 10분 지나도 1분 보고가 없으면 안 실음
    assert up_lte(t + 12 * MIN, eui, 2, made_ms=t - 58 * S) == [A(2)]   # 다시 보낸 1분 보고 → 10분 지나 같은 S 라도 한 번
    # 한 POST 에 기기가 둘이면 줄에 기기 표시가 없어 안 실음 (셈은 함)
    n, rep2 = lte(t + 13 * MIN, f"{eui},1,{rep(3, (t + 13 * MIN) // 1000)}", f"{eui2},1,{rep(9, (t + 13 * MIN) // 1000)}")
    assert (n, rep2) == (2, []) and ack(eui)["s"] == 3 and ack(eui2)["s"] == 9
    assert up_lte(t + 14 * MIN, eui, 4) == [A(4)]
    # 틀린 1분 보고(길이)는 POST 전체가 전처럼 400 — 셈도 안 바뀜
    try:
        lte(t + 15 * MIN, f"{eui},1,0102")
        raise AssertionError("틀린 1분 보고를 받아들임")
    except ValueError:
        pass
    assert ack(eui)["s"] == 4


def test_coexist_ota():
    """원격 갱신 명령 C · 줄 F 와 한 대답에 같이"""
    eui = "70b3d57ed0060008"
    ver, board = 0x00ABCDEF, 2
    ota = ota_srv.build(bytes(range(256)) * 20 + bytes.fromhex(eui), ver, board, lambda h: b"\x11" * 64)   # 그 기기 DevEUI 가 든 파일만 알림 (12/17)
    os.makedirs(OTA_DIR, exist_ok=True)
    with open(os.path.join(OTA_DIR, "t.ota"), "wb") as f:
        f.write(ota)
    with open(os.path.join(OTA_DIR, "offer.json"), "w", encoding="utf-8") as f:
        json.dump({eui: "t.ota"}, f)
    t = T0
    cmd = ota_srv.offer_line(ver, len(ota), board)
    assert up_lte(t, eui, 1) == [cmd, A(1)]                        # 명령 줄 맨 앞, 그 다음 A
    req = (b"\x01" + struct.pack(">IHB", ver, 0, 16)).hex()
    n, rep2 = lte(t + 1 * MIN, f"{eui},1,{rep(2, (t + 1 * MIN) // 1000)}", f"{eui},7,{req}")
    assert n == 2 and rep2[0] == A(2) and len(rep2) == 17 and all(x.startswith("F,") for x in rep2[1:])
    body = lora_rx.lte_reply_body(rep2).decode("ascii")
    ls = body.split("\n")
    assert body.endswith("\n") and ls[-1] == "" and all(len(x) <= 127 for x in ls)
    assert [parse_a(x) for x in ls if x.startswith("A,")] == [2]
    assert not any(re.fullmatch(r"A,[0-9A-F]{4},[0-9A-F]{4}", x) for x in ls[1:-1])
    n, rep2 = lte(t + 1 * MIN + 5 * S, f"{eui},7,{req}")          # 줄만 달라 → A 없음
    assert len(rep2) == 16 and all(x.startswith("F,") for x in rep2)
    assert up_lte(t + 3 * MIN, eui, 3) == [cmd, A(3)]              # 받는 중이 끝나(1분 넘음) 명령 줄도 다시
    os.remove(os.path.join(OTA_DIR, "offer.json"))
    assert up_lte(t + 4 * MIN, eui, 4) == [A(4)]


def test_lora():
    eui = "70b3d57ed0060009"
    t = T0
    up_lora(t, eui, 10)
    a = ack(eui)
    assert a["s"] == 10 and a["lora"] == {"want": "08000A", "want_ms": t}     # 꺼져 있어 안 보냄 · 넣을 값만
    assert "sent_via" not in a
    sent = []
    old_send, old_fn = lora_rx.ACK_LORA_SEND, lora_rx._ack_chirpstack_enqueue
    lora_rx.ACK_LORA_SEND = True
    lora_rx._ack_chirpstack_enqueue = lambda e, p: sent.append((e, p.hex()))
    try:
        up_lora(t + 1 * MIN, eui, 11)
        assert sent == [(eui, "08000b")] and a["lora"]["s"] == 11 and a["sent_via"] == "lora" and a["sent_ms"] == t + 1 * MIN
        for k in range(2, 31):
            up_lora(t + k * MIN, eui, 10 + k)                      # 30분 안엔 안 보냄
        assert len(sent) == 1
        up_lora(t + 31 * MIN, eui, 41)
        assert sent[-1] == (eui, "080029") and len(sent) == 2
        up_lora(t + 33 * MIN, eui, 43)                             # 42 빠짐 → S 41 그대로
        up_lora(t + 70 * MIN, eui, 44)
        assert len(sent) == 2 and a["s"] == 41                     # S 가 안 바뀌면 30분 지나도 안 보냄
        up_lora(t + 71 * MIN, eui, 42, made_ms=t + 32 * MIN)
        assert sent[-1] == (eui, "08002c") and len(sent) == 3
        # LTE 로 알렸으면 LoRa 로는 30분 쉼
        up_lte(t + 102 * MIN, eui, 45)
        up_lora(t + 110 * MIN, eui, 46)
        assert len(sent) == 3
        up_lora(t + 133 * MIN, eui, 47)
        assert sent[-1] == (eui, "08002f")
        # 넣기가 실패하면 보낸 것으로 안 침 (다음 보고 때 다시)
        def boom(e, p):
            raise OSError("no route")
        lora_rx._ack_chirpstack_enqueue = boom
        up_lora(t + 170 * MIN, eui, 48)
        assert a["lora"]["s"] == 47 and a["lora"]["want"] == "080030"
        lora_rx._ack_chirpstack_enqueue = lambda e, p: sent.append((e, p.hex()))
        up_lora(t + 171 * MIN, eui, 49)
        assert sent[-1] == (eui, "080031") and a["lora"]["s"] == 49
    finally:
        lora_rx.ACK_LORA_SEND, lora_rx._ack_chirpstack_enqueue = old_send, old_fn
    try:
        lora_rx._ack_chirpstack_enqueue(eui, b"\x08\x00\x00")       # 꺼 둔 자리는 아직 비어 있음
        raise AssertionError("ChirpStack 넣기가 채워져 있음 — ACK_LORA_SEND 기본값을 다시 볼 것")
    except NotImplementedError:
        pass
    assert lora_rx.ACK_LORA_SEND is False


def test_hold_fresh():
    """12/1 검수 c-1: 새로 세기 시작한 기기엔 바로 A 를 안 냄 — 밀린 기록이 앞에 있을 수 있음.
    LoRa · LTE 가 100분 죽었다 살아남 → 방금 만든 #200 이 먼저 닿음 → 밀린 #101–#199 가 오래된 것부터 옴 (#150 은 길에서 빠짐)"""
    lora_rx.ACK_HOLD_MS = HOLD_MS
    try:
        eui = "70b3d57ed006000b"
        t = T0
        assert up_lte(t, eui, 200) == []                           # 옛 코드: A(200) → 계량기가 #101–#199 를 '받음'으로 침
        assert ack(eui)["hold"] is True and ack(eui)["s"] == 200
        k = 0
        for seq in range(101, 200):
            if seq != 150:
                up_lora(t + (k + 1) * 20 * S, eui, seq, made_ms=t - (200 - seq) * MIN)
            k += 1
        back0 = t + 20 * S        # 처음 순번(#200)보다 앞의 기록이 마지막으로 온 때 = #101 (그 뒤 것은 빈 칸을 채움)
        a = ack(eui)
        assert [r[:2] for r in a["runs"]] == [[101, 149], [151, 200]] and a["s"] == 149 and a["hold"]
        # 다시 켜도 hold 는 이어 감
        lora_rx._devices.clear()
        lora_rx._load()
        assert ack(eui)["hold"] is True
        seq = 201
        for m in range(30, 211, 30):                               # 30분마다 LTE (연락은 이어짐)
            now = back0 + m * MIN
            got = up_lte(now, eui, seq)
            seq += 1
            if now - back0 < 3 * 60 * MIN:
                assert got == [] and ack(eui)["hold"], (m, got)
            else:
                assert got == [A(149)] and "hold" not in ack(eui), (m, got)    # 3시간 조용 → S = 빈 칸 앞 (#150 부터 다시 보내게)
                break
        assert up_lora(now + 1 * MIN, eui, 150, made_ms=t - 50 * MIN) is not None
        assert ack(eui)["s"] == seq - 1
        # 순번 다시 셈(플래시 지움) → 다시 hold
        assert up_lte(now + 2 * MIN, eui, 0, flags=BOOT) == []
        assert ack(eui)["hold"] is True and ack(eui)["resets"] == 1
    finally:
        lora_rx.ACK_HOLD_MS = 0


def test_hold_contact():
    """c-1: hold 동안 연락이 75분 넘게 끊겼다 오면 3시간을 새로 셈 (그동안 계량기가 밀린 것을 보낼 틈이 없었음)"""
    lora_rx.ACK_HOLD_MS = HOLD_MS
    try:
        eui = "70b3d57ed006000c"
        t = T0
        assert up_lte(t, eui, 500) == []
        for i, m in enumerate((30, 60, 90, 120)):
            assert up_lte(t + m * MIN, eui, 501 + i) == []
        assert up_lte(t + 200 * MIN, eui, 505) == []               # 80분 끊김 뒤 — 옛 코드 시계대로면 여기서 풀렸을 것
        for i, m in enumerate(range(230, 380, 30)):
            assert up_lte(t + m * MIN, eui, 506 + i) == [], m
        assert up_lte(t + 380 * MIN, eui, 511) == [A(511)]
        # 처음 받은 순번의 보고 시각이 7일 창보다 오래됨 → 바로 풀림 (그 앞은 계량기도 안 보냄)
        eui = "70b3d57ed006000d"
        up_lora(t, eui, 10, made_ms=t - 7 * DAY - 5 * MIN)
        assert "hold" not in ack(eui)
        assert up_lte(t + 1 * MIN, eui, 11) == [A(11)]
    finally:
        lora_rx.ACK_HOLD_MS = 0


def test_skip_gap():
    """c-3: 순번 하나가 영영 빔 (링 저장 실패) — 연락이 이어진 채 6시간 그대로면 건너뜀 (옛 코드는 7일 동안 S 가 멈춰 다시 보냄 폭주)"""
    eui = "70b3d57ed006000e"
    t = T0
    for k in range(10):
        up_lora(t + k * MIN, eui, k)
    jumped = None
    for k in range(11, 11 + 6 * 60 + 5):                           # #10 은 안 옴
        up_lora(t + k * MIN, eui, k)
        if ack(eui)["s"] != 9:
            jumped = k
            break
    assert jumped == 11 + 6 * 60, jumped                           # 빈 칸이 생긴 뒤(#11 도착) 6시간째
    assert ack(eui)["s"] == jumped and ack(eui)["skips"] == 1 and len(ack(eui)["runs"]) == 1
    assert up_lte(t + (jumped + 1) * MIN, eui, jumped + 1) == [A(jumped + 1)]


def test_skip_drain():
    """c-3: 긴 끊김 뒤 밀린 것을 오래된 것부터 보내는 동안(6시간 넘게)은 맨 앞 칸이 계속 줄어 안 건너뜀"""
    eui = "70b3d57ed006000f"
    t = T0
    for k in range(10):
        up_lora(t + k * MIN, eui, k)
    t1 = t + 401 * MIN                                             # #10–#400 은 끊긴 동안 만든 것
    for k in range(420):
        now = t1 + k * MIN
        up_lora(now, eui, 401 + k)                                 # 새 보고
        if k < 391:
            up_lora(now + 30 * S, eui, 10 + k, made_ms=t + (10 + k) * MIN)   # 밀린 것 (다시 보냄, 1분에 하나)
            assert ack(eui)["s"] == (10 + k if k < 390 else 401 + k), (k, ack(eui)["s"])   # 늘 빈 칸 바로 앞 — 아직 안 온 것을 '받음'으로 안 침
    assert ack(eui)["s"] == 401 + 419 and not ack(eui).get("skips")


def test_skip_contact():
    """c-3: 빈 칸이 생긴 뒤 연락이 끊겼던 시간은 안 셈 — 다시 들어온 뒤 6시간 기회를 줌"""
    eui = "70b3d57ed0060010"
    t = T0
    for k in range(10):
        up_lora(t + k * MIN, eui, k)
    for k in range(11, 311):                                       # 5시간
        up_lora(t + k * MIN, eui, k)
    assert ack(eui)["s"] == 9
    for k in range(311, 311 + 361):                                # 2시간 끊긴 뒤 다시 6시간 (끊긴 시간까지 셌다면 돌아오자마자 건너뜀)
        up_lora(t + (k + 120) * MIN, eui, k)
        if k < 311 + 360:
            assert ack(eui)["s"] == 9, k
    assert ack(eui)["s"] == 311 + 360                              # 돌아온 #311 뒤 6시간째


def post(port, path, body):
    c = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    c.request("POST", path, body=body.encode("ascii"), headers={"User-Agent": "gm"})
    r = c.getresponse()
    out = (r.status, r.getheader("Content-Type"), r.read())
    c.close()
    return out


def test_http():
    srv = lora_rx.ThreadingHTTPServer(("127.0.0.1", 0), lora_rx.Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    port = srv.server_address[1]
    path = "/lte/" + lora_rx.TOKEN
    eui = "70b3d57ed006000a"
    try:
        now = int(time.time())
        st, ct, body = post(port, path, f"{eui},1,{rep(321, now)}\n")
        assert (st, ct) == (200, "text/plain") and body == (A(321) + "\n").encode()
        assert parse_a(body.decode().strip()) == 321
        st, ct, body = post(port, path, f"{eui},1,{rep(321, now)}\n")    # 같은 S · 10분 안 → 전처럼 JSON
        assert st == 200 and ct.startswith("application/json") and json.loads(body) == {"ok": True, "n": 1}
        st, ct, body = post(port, path, f"{eui},9,00\n")
        assert ct.startswith("application/json")
        d = json.load(open(lora_rx.LATEST, encoding="utf-8"))["devices"][eui]["ack"]
        assert d["s"] == 321 and d["s_hex"] == "0141" and d["sent_s"] == 321 and d["sent_via"] == "lte" and isinstance(d["sent_ms"], int)
        # 12/3 검수 13번: 토큰이 틀리면 본문을 안 기다리고 바로 404 · 본문을 안 보내는 연결은 읽기 한도에서 끊김
        import socket
        c = socket.create_connection(("127.0.0.1", port), timeout=5)
        c.sendall(b"POST /lte/wrong HTTP/1.1\r\nHost: x\r\nContent-Length: 100\r\n\r\n")
        t0 = time.time()
        got = c.recv(4096)
        assert got.startswith(b"HTTP/1.0 404") or got.startswith(b"HTTP/1.1 404"), got[:40]
        assert time.time() - t0 < 2
        c.close()
        lora_rx.Handler.timeout = 1
        try:
            c = socket.create_connection(("127.0.0.1", port), timeout=5)
            c.sendall(("POST " + path + " HTTP/1.1\r\nHost: x\r\nContent-Length: 100\r\n\r\nabc").encode())
            t0 = time.time()
            got = c.recv(4096)                                       # 서버가 끊으면 b""
            assert time.time() - t0 < 4, "본문을 안 보낸 연결을 한도 안에 안 끊음"
            c.close()
        finally:
            lora_rx.Handler.timeout = 20
        st, ct, body = post(port, path, f"{eui},9,00\n")              # 그 뒤에도 정상으로 받음
        assert st == 200
    finally:
        srv.shutdown()
        srv.server_close()


def main():
    steps = []

    def step(label, fn, *a):
        r = fn(*a)
        steps.append(label)
        print("통과:", label, flush=True)
        return r

    try:
        step("A 줄 · 08 명령 모양 · CRC", test_format)
        step("이어 받기 · 빈 칸 · 늦게 온 것", test_contiguous_gap)
        step("빈 칸이 7일 창을 벗어나면 건너뜀", test_gap_expiry)
        step("16비트 한 바퀴", test_wrap)
        step("두 길(LoRa · LTE) 합쳐 셈", test_both_paths)
        step("다시 켜짐 · 순번 다시 셈 · 처음 보는 기기", test_reboot_fresh)
        step("수신기를 다시 켜도 이어 감", test_restart)
        step("LTE 알림 간격 · 1분 보고 있는 POST 만", test_lte_rate)
        step("원격 갱신 C · F 줄과 같이", test_coexist_ota)
        step("LoRa 08 SS SS (꺼 둠 · 간격)", test_lora)
        step("HTTP 대답 · latest.json", test_http)
        step("새로 세기 시작한 기기 · 밀린 기록 → 3시간 뒤 알림 (c-1)", test_hold_fresh)
        step("hold 중 연락 끊김 · 7일 창 (c-1)", test_hold_contact)
        step("영영 빈 순번 6시간 뒤 건너뜀 (c-3)", test_skip_gap)
        step("밀린 것 보내는 동안은 안 건너뜀 (c-3)", test_skip_drain)
        step("끊긴 시간은 빈 칸 시계에 안 셈 (c-3)", test_skip_contact)
        assert REPO_TOKEN_WAS or not os.path.exists(REPO_TOKEN), "저장소에 lte_token.txt 가 생김"
    finally:
        if OWN_TMP:
            shutil.rmtree(TMP, ignore_errors=True)
    print(f"모두 통과 ({len(steps)}묶음)")


if __name__ == "__main__":
    main()
