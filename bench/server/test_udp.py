#!/usr/bin/env python3
"""LTE UDP 길 (12/7) 수신기 쪽 시험 — gm_udp.py 패킷(암호화 · 서명)과 lora_rx.py 의 handle_udp · UDP 포트.

    python3 bench/server/test_udp.py          # 그냥 돌리면 됨 (pytest 없이, assert 만)

다른 시험처럼 lora_rx.py · ota_srv.py · gm_udp.py · report_decode.py 를 임시 폴더로 복사해 거기서 불러옴. 기록도 임시 폴더에만 씀.
계량기 쪽 C 코드와 바이트가 같은지는 tests/host/run.sh 가 따로 맞대 봄 (test_gmudp 벡터).
"""
import contextlib
import importlib.util
import io
import json
import os
import shutil
import socket
import sys
import tempfile
import threading

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", ".."))
TMP = tempfile.mkdtemp(prefix="udp_test_")
SRV = os.path.join(TMP, "srv")
LOGS = os.path.join(TMP, "logs")
REPO_KEYS = os.path.join(HERE, "udp_keys.json")
REPO_KEYS_WAS = os.path.exists(REPO_KEYS)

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
g = _load("gm_udp")
lora_rx = _load("lora_rx")

EUI = bytes.fromhex("8992a03278a79d8b")
MASTER = bytes((0x21 + 9 * i) & 0xFF for i in range(32))
KEYS = {EUI: g.derive(MASTER)}
K = KEYS[EUI]
# 12/7 실제 1분 보고(형식 3 · 34 B): 순번 2 B · 보고 시각 4 B 만 바꿔 씀
BASE = bytes.fromhex("03260a6b1606000000178900000011ffec00f1c87d898000800080008000000019b6")
UNIX0 = 0x6B160600
ctr = [0x6B160000]


def rec(seq):
    return BASE[:1] + seq.to_bytes(2, "big") + (UNIX0 + 60 * (seq - 9738)).to_bytes(4, "big") + BASE[7:]


def up(items):
    ctr[0] += 1
    return g.seal(K, False, 0, EUI, ctr[0], g.pack_items(items))


def now_ms(seq):
    return (UNIX0 + 60 * (seq - 9738) + 20) * 1000


def opened(pkt, replies):
    """대답 패킷들을 계량기처럼 풂 → (상태, 줄들). 조각마다 [상태][조각 수] 가 같고 조각 수 = 받은 조각 수인지 봄"""
    tag, status, lines = pkt[-g.TAG:], None, []
    for i, r in enumerate(replies):
        h = g.head(r)
        assert h and h[0] == g.T_DOWN and h[1] == i and h[3] == EUI and h[4] == g.head(pkt)[4], "대답 머리"
        p = g.open_(K, True, r, tag)
        assert p is not None and len(p) >= 2, "대답 서명"
        assert p[1] == len(replies) and (status is None or status == p[0]), ("조각 수 · 상태", p[:2], len(replies))
        status = p[0]
        lines += p[2:].decode("ascii").splitlines()
    return status, lines


def reset_udp(clock=None):
    """수신기를 다시 켠 것처럼 메모리 상태만 지움 (ctr 는 파일에 남음)"""
    lora_rx._udp_ctr = lora_rx._udp_ctr_key = lora_rx._udp_ctr_err = None
    lora_rx._udp_last_tag.clear()
    lora_rx._udp_bad_ctr.clear()
    lora_rx._udp_stale_said.clear()
    lora_rx._udp_bucket[:] = [lora_rx.UDP_BURST, None]
    lora_rx._mono = (lambda: clock[0]) if clock else REAL_MONO


REAL_MONO = lora_rx._mono
CTR_FILE = os.path.join(SRV, "udp_ctr.json")


def dev():
    return lora_rx._devices[EUI.hex()]


@contextlib.contextmanager
def said():
    """lora_rx 로그(_say · print)를 모아 봄"""
    out = []
    lora_rx.print = lambda *a, **k: out.append(" ".join(str(x) for x in a))
    try:
        yield out
    finally:
        del lora_rx.print


def quiet(fn, *a, **k):
    """gm_udp 도구를 부르고 (찍은 글, 멈췄나) — 멈춤 = SystemExit"""
    buf = io.StringIO()
    try:
        with contextlib.redirect_stdout(buf):
            fn(*a, **k)
    except SystemExit as e:
        return buf.getvalue() + str(e), True
    return buf.getvalue(), False


class Meter:
    """시험용 계량기 하나 — 자기 키 · 자기 ctr"""
    def __init__(self, eui_hex, seed):
        self.eui, self.k, self.c = bytes.fromhex(eui_hex), g.derive(bytes([seed]) * 32), 1000

    def pkt(self, plain=b"", key=None):
        self.c += 1
        p = g.seal(key or self.k, False, 0, self.eui, self.c, plain)
        self.last_tag = p[-g.TAG:]
        return p


def test_packet():
    plain = g.pack_items([(1, rec(9738)), (9, b"\x01\x07" + bytes(18))])
    p = g.seal(K, False, 0, EUI, 7, plain)
    assert len(p) == 24 + 36 + 22 + 12 and g.head(p) == (g.T_UP, 0, len(p), EUI, 7) and g.HDR == 24 and g.PLAIN_MAX == 1164
    assert g.PLAIN_MAX >= 31 * (2 + len(rec(9738)))                              # 1분 줄 31개가 한 패킷에
    # 머리 서명 (3차): 머리 24 B 중 어느 바이트든 바꾸면 head_ok 에서 거름 · 몸(암호문 · 서명)만 바꾸면 head_ok 는 지나고 open_ 에서 거름
    assert g.head_ok(K, False, p) and not g.head_ok(K, True, p) and not g.head_ok(g.derive(bytes(32)), False, p)
    assert not any(g.head_ok(K, False, p[:i] + bytes([p[i] ^ 0x01]) + p[i + 1:]) for i in range(g.HDR))
    assert all(g.head_ok(K, False, p[:i] + bytes([p[i] ^ 0x01]) + p[i + 1:]) for i in range(g.HDR, len(p)))
    assert not g.head_ok(K, False, p[:-1]) and not g.head_ok(K, False, p + b"\0") and not g.head_ok(K, False, b"")
    assert g.open_(K, False, p) == plain and plain not in p                       # 풀리고 · 평문이 안 보임
    assert g.unpack_items(plain) == [(1, rec(9738)), (9, b"\x01\x07" + bytes(18))]
    assert all(g.open_(K, False, p[:i] + bytes([p[i] ^ 0x10]) + p[i + 1:]) is None for i in range(len(p)))   # 어느 바이트든
    assert g.open_(g.derive(bytes(32)), False, p) is None and g.open_(K, True, p) is None and g.open_(K, False, p[:-1]) is None
    d = g.seal(K, True, 2, EUI, 7, b"\x00A,1\n", p[-12:])
    assert g.open_(K, True, d, p[-12:]) == b"\x00A,1\n" and g.open_(K, True, d) is None and g.open_(K, True, d, bytes(12)) is None
    assert g.head_ok(K, True, d, p[-12:]) and not g.head_ok(K, True, d) and not g.head_ok(K, True, d, bytes(12))
    for bad in (b"\x01", b"\x01\x05abc", b"\x0a\x01a", b"\x01\x00"):                # 덜 온 기록 · 포트 10 · 길이 0
        try:
            g.unpack_items(bad)
            raise AssertionError("이상한 기록을 받아 줌")
        except ValueError:
            pass
    try:
        g.seal(K, False, 0, EUI, 1, bytes(g.PLAIN_MAX + 1))
        raise AssertionError("너무 큰 평문")
    except ValueError:
        pass
    # 대답 나누기: 갱신 줄 16개(108자) = 조각 2개 · 긴 줄은 뺌 · 조각 8개 넘으면 자름
    # 대답 평문 = [상태][조각 수] + 줄들 — 조각 수는 모든 조각에 같은 값
    fl = ["F,%04X," % i + "AB" * 48 + ",1234" for i in range(16)]
    parts = g.reply_parts(fl)
    assert len(parts) == 2 and all(len(x) <= g.PLAIN_MAX and x[:2] == b"\x00\x02" for x in parts)
    assert b"".join(x[2:] for x in parts).decode().splitlines() == fl
    assert g.reply_parts(["A,1", "C" * 200, "A,2"]) == [b"\x00\x01A,1\nA,2\n"] and g.reply_parts([], 1) == [b"\x01\x01"]
    for n in range(1, g.PARTS_MAX + 1):                         # 조각 1..8 개 — 줄 수를 늘려 가며
        lines = ["F,%04X," % i + "CD" * 58 + ",123" for i in range(9 * n - 1)]    # 127자 줄 · 조각 하나에 9줄
        assert all(len(x) == 127 for x in lines)
        ps = g.reply_parts(lines, 0)
        assert len(ps) == n and all(x[0] == 0 and x[1] == n and len(x) <= g.PLAIN_MAX for x in ps), (n, len(ps))
        assert b"".join(x[2:] for x in ps).decode().splitlines() == lines
    big = g.reply_parts(["C,1", "A,2"] + fl * 8)
    assert len(big) == g.PARTS_MAX and all(x[1] == g.PARTS_MAX for x in big) and big[0][2:].startswith(b"C,1\nA,2\n")


def test_handle():
    stat = lora_rx._udp_stat
    p = up([(1, rec(9738)), (1, rec(9739)), (1, rec(9740))])
    out = lora_rx.handle_udp(p, now_ms(9740), KEYS)
    st, _ = opened(p, out)
    assert st == 0 and len(out) == 1 and stat["ok"] == 1
    d = dev()
    assert d["last"]["seq"] == 9740 and d["last"]["via"] == "lte" and d["last"]["batt_mv"] == 3870, d["last"]
    assert d["rx_total"] == 3
    # 같은 패킷을 또 보냄 (길에서 겹침 · 누가 다시 보냄) → 아무 대답 없음 · 기록도 안 늘어남
    assert lora_rx.handle_udp(p, now_ms(9740), KEYS) == [] and stat["dup"] == 1 and dev()["rx_total"] == 3
    # 변조 · 모르는 기기 · 다른 키 · 내림 종류 · 쓰레기 → 아무 대답 없음
    # 머리(머리 서명 포함)를 바꾸거나 다른 키면 bad_head (풀지 않음) · 몸만 바꾸면 머리는 지나 풀어 봄 → bad
    c = ctr[0] + 2
    p2 = g.seal(K, False, 0, EUI, c, b"")
    assert lora_rx.handle_udp(p2[:20] + bytes([p2[20] ^ 1]) + p2[21:], now_ms(9740), KEYS) == [] and stat["bad_head"] == 1
    assert lora_rx.handle_udp(g.seal(K, False, 0, bytes(8), 1, b""), None, KEYS) == [] and stat["unknown"] == 1
    assert lora_rx.handle_udp(g.seal(g.derive(bytes(32)), False, 0, EUI, c, b""), None, KEYS) == [] and stat["bad_head"] == 2
    assert lora_rx.handle_udp(g.seal(K, True, 0, EUI, c, b"\x00"), None, KEYS) == []
    assert lora_rx.handle_udp(b"hello", None, KEYS) == [] and lora_rx.handle_udp(b"", None, KEYS) == []
    assert stat["bad"] == 0
    assert lora_rx.handle_udp(p2[:-1] + bytes([p2[-1] ^ 1]), now_ms(9740), KEYS) == [] and stat["bad"] == 1
    # 머리는 맞고 서명이 틀린 ctr 는 다시 안 풂 (bad_again) — 그 ctr 이하는 계량기가 새 ctr 로 다시 보냄
    assert lora_rx.handle_udp(p2[:-2] + bytes([p2[-2] ^ 1]) + p2[-1:], now_ms(9740), KEYS) == [] and stat["bad"] == 1
    assert stat["bad_again"] == 1 and lora_rx.handle_udp(p2, now_ms(9740), KEYS) == [] and stat["bad_again"] == 2
    ctr[0] = c
    assert dev()["rx_total"] == 3
    # 서명은 맞는데 기록 모양 자체가 틀림 → 거절 대답(상태 1) · 줄 없음
    ctr[0] += 1
    q = g.seal(K, False, 0, EUI, ctr[0], b"\x01\x30abc")
    st, lines = opened(q, lora_rx.handle_udp(q, now_ms(9740), KEYS))
    assert st == 1 and lines == []
    # 기록 모양은 맞는데 하나가 틀림(포트 2 에 1 B) → 그것만 건너뜀 · 상태 0 · 앞뒤 기록은 저장 (검수 고7)
    b0 = stat["bad_rec"]
    q = up([(1, rec(9743)), (2, b"\x01"), (1, rec(9744))])
    st, _ = opened(q, lora_rx.handle_udp(q, now_ms(9744), KEYS))
    assert st == 0 and stat["bad_rec"] == b0 + 1 and dev()["rx_total"] == 5 and dev()["last"]["seq"] == 9744
    assert [r["seq"] for r in dev()["recent"][-2:]] == [9743, 9744]
    # 빈 패킷(기록 없음)도 받음으로 답함
    q = up([])
    assert opened(q, lora_rx.handle_udp(q, now_ms(9740), KEYS)) == (0, [])


def test_command():
    """셀 문턱 명령(09)이 UDP 대답에 실림 — HTTPS 길과 같은 줄"""
    os.makedirs(lora_rx.THR_DIR, exist_ok=True)
    with open(lora_rx._thr_path(EUI.hex()), "w", encoding="utf-8") as f:
        json.dump({"off_mv": 3000, "on_mv": 3200, "lte_mv": 3000, "set_ms": now_ms(9741)}, f)
    p = up([(1, rec(9741))])
    out = lora_rx.handle_udp(p, now_ms(9741), KEYS)
    st, lines = opened(p, out)
    c = bytes.fromhex("090BB80C800BB8")
    assert st == 0 and lines[0] == "C,090BB80C800BB8,%04X" % ota_srv.crc16(c), lines
    assert dev()["batt_thr_want"]["sent_n"] == 1
    # 그 대답을 다른 패킷의 대답인 척 다시 보내면 계량기는 못 풂 (서명이 올림 서명에 묶여 있음)
    p2 = up([(1, rec(9742))])
    assert g.open_(K, True, out[0], p2[-12:]) is None
    os.remove(lora_rx._thr_path(EUI.hex()))


def test_replay():
    """막1: 기기별 마지막 ctr 를 파일에 남겨 그 이하를 버림 — 다시 켜도 (메모리를 지워도) 옛 패킷은 못 씀"""
    stat = lora_rx._udp_stat
    old = up([(1, rec(9745))])
    assert opened(old, lora_rx.handle_udp(old, now_ms(9745), KEYS))[0] == 0
    newer = up([(1, rec(9746))])
    assert lora_rx.handle_udp(newer, now_ms(9746), KEYS)
    assert json.load(open(CTR_FILE))[EUI.hex()] == ctr[0] and oct(os.stat(CTR_FILE).st_mode & 0o777) == "0o600"
    # 낡은 ctr 는 풀지도 않음 (open_ 이 안 불림)
    calls = [0]
    real_open = lora_rx.gm_udp.open_
    lora_rx.gm_udp.open_ = lambda *a: (calls.__setitem__(0, calls[0] + 1), real_open(*a))[1]
    try:
        s0, n0 = stat["stale"], dev()["rx_total"]
        assert lora_rx.handle_udp(old, now_ms(9746), KEYS) == [] and stat["stale"] == s0 + 1 and calls[0] == 0
        reset_udp()                                                    # 수신기 다시 켬
        assert lora_rx.handle_udp(old, now_ms(9746), KEYS) == [] and lora_rx.handle_udp(newer, now_ms(9746), KEYS) == []
        assert stat["stale"] == s0 + 3 and calls[0] == 0 and dev()["rx_total"] == n0
        # 다시 켠 뒤 처음 보는 큰 ctr 가 머리 서명 틀림이면 풀지도 않고 저장 ctr 그대로
        bad = g.seal(g.derive(bytes(32)), False, 0, EUI, ctr[0] + 50, b"")
        h0 = stat["bad_head"]
        assert lora_rx.handle_udp(bad, None, KEYS) == [] and calls[0] == 0 and stat["bad_head"] == h0 + 1
        assert json.load(open(CTR_FILE))[EUI.hex()] == ctr[0]
        # 머리는 맞고 몸만 바뀐 것(길에서 가로채 바꿈)은 한 번 풀어 보고 저장 ctr 그대로 · 다시 보내면 안 풂
        ctr[0] += 1
        body = g.seal(K, False, 0, EUI, ctr[0], b"abc")
        body = body[:-1] + bytes([body[-1] ^ 4])
        assert lora_rx.handle_udp(body, None, KEYS) == [] and calls[0] == 1
        assert lora_rx.handle_udp(body, None, KEYS) == [] and calls[0] == 1
        assert json.load(open(CTR_FILE))[EUI.hex()] == ctr[0] - 1
    finally:
        lora_rx.gm_udp.open_ = real_open
    # 다음 ctr 는 그대로 받음
    p = up([(1, rec(9747))])
    assert opened(p, lora_rx.handle_udp(p, now_ms(9747), KEYS))[0] == 0 and json.load(open(CTR_FILE))[EUI.hex()] == ctr[0]
    # 파일은 기기 하나에 한 줄 (2차 검수 S3 — 손으로 봐도 기기가 줄로 나뉨)
    assert open(CTR_FILE).read() == json.dumps({EUI.hex(): ctr[0]}, indent=1) + "\n"
    # 계량기 플래시를 지움 → 작은 ctr 로 다시 시작: 낡은 ctr 로 버림 → setctr 로 (계량기 ctr − 1) 을 넣으면 (다시 안 켜도) 받음
    small = g.seal(K, False, 0, EUI, 5, g.pack_items([(1, rec(9748))]))
    assert lora_rx.handle_udp(small, now_ms(9748), KEYS) == []
    before = open(CTR_FILE, "rb").read()
    out, stopped = quiet(g._setctr, EUI.hex(), "4", CTR_FILE)                 # 낮추는 것은 --force 없이 안 됨
    assert stopped and "--force" in out and open(CTR_FILE, "rb").read() == before
    out, stopped = quiet(g._setctr, EUI.hex(), "4", CTR_FILE, force=True)
    assert not stopped and "경고" in out and json.load(open(CTR_FILE))[EUI.hex()] == 4
    assert oct(os.stat(CTR_FILE).st_mode & 0o777) == "0o600"
    assert opened(small, lora_rx.handle_udp(small, now_ms(9748), KEYS))[0] == 0 and json.load(open(CTR_FILE))[EUI.hex()] == 5
    ctr[0] = 5
    # 올리는 것은 --force 없이 됨 · 틀린 값 · 틀린 DevEUI 는 멈춤
    out, stopped = quiet(g._setctr, EUI.hex(), "0x10", CTR_FILE)
    assert not stopped and "경고" not in out and json.load(open(CTR_FILE))[EUI.hex()] == 16
    ctr[0] = 16
    for v in ("-1", "4294967296", "abc"):
        assert quiet(g._setctr, EUI.hex(), v, CTR_FILE)[1]
    assert quiet(g._setctr, "1234", "5", CTR_FILE)[1] and json.load(open(CTR_FILE))[EUI.hex()] == 16
    # 줄이 없는 기기(키만 새로 넣음)는 아무 ctr 나 받음
    e2 = bytes.fromhex("0102030405060708")
    k2 = {EUI: K, e2: g.derive(bytes(range(32)))}
    assert lora_rx.handle_udp(g.seal(k2[e2], False, 0, e2, 3, b""), None, k2)
    assert json.load(open(CTR_FILE))[e2.hex()] == 3
    # 켜져 있는 동안 ctr 파일이 깨짐 → 마지막으로 잘 읽은 메모리 표를 그대로 씀 (2차 검수 S3c): 옛 ctr 는 여전히 버리고 새 ctr 는 받음
    good = json.load(open(CTR_FILE))
    with open(CTR_FILE, "w") as f:
        f.write("{broken")
    e0, s0 = stat["ctr_err"], stat["stale"]
    with said() as log:
        assert lora_rx.handle_udp(small, None, KEYS) == [] and stat["stale"] == s0 + 1 and stat["ctr_err"] == e0
    assert lora_rx._udp_ctr_err and any("마지막으로 잘 읽은 표" in x for x in log)
    ctr[0] += 1
    p = g.seal(K, False, 0, EUI, ctr[0], b"")
    assert lora_rx.handle_udp(p, None, KEYS) and lora_rx._udp_ctr_err is None       # 받고 · 메모리 표로 파일을 다시 씀
    good[EUI.hex()] = ctr[0]
    assert json.load(open(CTR_FILE)) == good
    # 켜져 있는 동안 파일이 없어져도 메모리 표 그대로 (빈 표로 가면 옛 패킷을 다 받게 됨)
    os.remove(CTR_FILE)
    with said():
        assert lora_rx.handle_udp(small, None, KEYS) == [] and lora_rx.handle_udp(p, None, KEYS) == []
    ctr[0] += 1
    p = g.seal(K, False, 0, EUI, ctr[0], b"")
    assert lora_rx.handle_udp(p, None, KEYS) and json.load(open(CTR_FILE))[EUI.hex()] == ctr[0]
    # 켤 때부터 깨져 있으면(메모리 표 없음) 고칠 때까지 모두 버림 (옛 패킷을 받아 버리는 쪽으로 안 감)
    good = json.load(open(CTR_FILE))
    with open(CTR_FILE, "w") as f:
        f.write("{broken")
    reset_udp()
    ctr[0] += 1
    p = g.seal(K, False, 0, EUI, ctr[0], b"")
    with said():
        assert lora_rx.handle_udp(p, None, KEYS) == [] and stat["ctr_err"] == e0 + 1 and lora_rx._udp_ctr_err
    assert quiet(g._setctr, EUI.hex(), "1", CTR_FILE, force=True)[1] and open(CTR_FILE).read() == "{broken"   # setctr 도 안 덮어씀
    with open(CTR_FILE, "w") as f:
        json.dump(good, f)
    os.utime(CTR_FILE, (3, 3))
    assert lora_rx.handle_udp(p, None, KEYS) and lora_rx._udp_ctr_err is None


def test_stale_log():
    """2차 S3a: 낡은 ctr 는 기기마다 1분에 한 번 로그 (계량기 ctr · 마지막 값 · setctr 명령) · udp_stat last 에 ctr · last"""
    clock = [5000.0]
    reset_udp(clock)
    try:
        last = ctr[0]
        old = [g.seal(K, False, 0, EUI, c, b"") for c in (3, 4, 5)]
        with said() as log:
            for o in old:
                assert lora_rx.handle_udp(o, None, KEYS, src="9.9.9.9") == []
        st = [x for x in log if "낡은 ctr" in x]
        assert len(st) == 1 and "낡은 ctr 3 ≤" in st[0] and f"마지막 {last}" in st[0] and f"setctr {EUI.hex()} 2 --force" in st[0], log
        assert lora_rx._udp_stat_last["stale"]["ctr"] == 5 and lora_rx._udp_stat_last["stale"]["last"] == last
        clock[0] += 61
        with said() as log:
            assert lora_rx.handle_udp(old[0], None, KEYS, src="9.9.9.9") == []
        assert len([x for x in log if "낡은 ctr" in x]) == 1
        with lora_rx._udp_lock:
            lora_rx._udp_stat_flush(force=True)
        d = json.load(open(os.path.join(LOGS, "lora", "udp_stat.json"), encoding="utf-8"))
        assert d["last"]["stale"]["ctr"] == 3 and d["last"]["stale"]["last"] == last and d["ctr_blocked"] is False
    finally:
        reset_udp()


def test_dos():
    """3차: 머리 서명 — 위조(진짜 DevEUI · 새 ctr · 아무 머리 서명)는 풀지 않음(ChaCha20 0번) · 한도도 안 깎음 ·
    진짜 계량기는 하나도 안 밀림 (수신기를 막 다시 켠 뒤 · 한 시간에 한 번 보내는 계량기도). 풀기 일 한도는 머리 맞는 패킷만 (가짜 시계)"""
    stat = lora_rx._udp_stat
    clock = [1000.0]
    reset_udp(clock)
    chacha = [0]
    real_chacha = g.chacha20

    def counting(*a):
        chacha[0] += 1
        return real_chacha(*a)
    g.chacha20 = counting                                   # open_ · seal 이 부르는 ChaCha20 을 셈
    rnd = [0x9E3779B9]

    def junk8():
        rnd[0] = (rnd[0] * 1103515245 + 12345) & 0xFFFFFFFF
        return rnd[0].to_bytes(4, "big") * 2

    def forged(eui, c, size=g.PLAIN_MAX, src="203.0.113.9"):
        """키 없는 위조: 진짜 DevEUI · 새 ctr · 아무 머리 서명 · 아무 몸 (가장 큰 패킷)"""
        n = g.HDR + size + g.TAG
        h16 = bytes([g.T_UP, 0]) + n.to_bytes(2, "big") + eui + (c & 0xFFFFFFFF).to_bytes(4, "big")
        return lora_rx.handle_udp(h16 + junk8() + bytes(size) + bytes(g.TAG), None, keys, src=src)

    try:
        # 일 단위 = 1 + 암호문 64 B 블록 수
        assert lora_rx._udp_cost(g.seal(K, False, 0, EUI, 1, b"")) == 1
        assert lora_rx._udp_cost(g.seal(K, False, 0, EUI, 1, bytes(64))) == 2 and lora_rx._udp_cost(g.seal(K, False, 0, EUI, 1, bytes(65))) == 3
        assert lora_rx._udp_cost(g.seal(K, False, 0, EUI, 1, bytes(g.PLAIN_MAX))) == 20
        assert lora_rx.UDP_RATE >= 2000 and lora_rx.UDP_BURST >= 2000

        mm = Meter("1111111111111111", 7)                    # 1분마다 보내는 계량기
        mh = Meter("2222222222222222", 8)                    # 한 시간에 한 번 보내는 계량기
        keys = dict(KEYS)
        keys[mm.eui], keys[mh.eui] = mm.k, mh.k
        big = bytes([0x30]) * 700                            # 서명 맞고 기록 모양만 틀림 → 상태 1 대답 (일 = 12 단위)
        assert lora_rx.handle_udp(mm.pkt(big), None, keys, src="10.8.8.8") and lora_rx.handle_udp(mh.pkt(big), None, keys, src="10.7.7.7")
        file_ctr = json.load(open(CTR_FILE))
        assert file_ctr[mm.eui.hex()] == mm.c and file_ctr[mh.eui.hex()] == mh.c

        reset_udp(clock)                                     # 수신기를 막 다시 켬 (메모리 상태 없음 · ctr 파일만)
        clock[0] += 1.0
        # 같은 순간 위조 6000개 — 세 기기 DevEUI · 바로 다음 ctr (진짜 계량기가 쓸 값) · 아주 큰 ctr · 1200 B
        h0, c0, b0 = stat["bad_head"], chacha[0], lora_rx._udp_bucket[:]
        for i in range(6000):
            eui, last = ((mm.eui, mm.c), (mh.eui, mh.c), (EUI, ctr[0]))[i % 3]
            assert forged(eui, (last + 1) if i % 2 else (0xFFFFFFFF - i)) == []
        assert stat["bad_head"] == h0 + 6000 and chacha[0] == c0, "위조를 풀어 봄"
        assert lora_rx._udp_bucket == b0 and not lora_rx._udp_bad_ctr, "위조가 한도 · 막힌 ctr 를 건드림"
        assert json.load(open(CTR_FILE)) == file_ctr, "위조가 ctr 를 올림"
        # 같은 순간 진짜 계량기들: 바로 받음 (위조가 같은 ctr 를 먼저 썼어도)
        assert opened_by(mm, lora_rx.handle_udp(mm.pkt(big), None, keys, src="10.8.8.8"))
        assert opened_by(mh, lora_rx.handle_udp(mh.pkt(big), None, keys, src="10.7.7.7"))

        # 한 시간 동안: 초마다 큰 위조 40개(같은 기기 · 다음 ctr) — 1분 계량기는 매분, 한 시간 계량기는 끝에 한 번, 하나도 안 밀림
        t0, got, c0 = clock[0], 0, chacha[0]
        for sec in range(1, 3601):
            clock[0] = t0 + sec
            for i in range(40):
                m = (mm, mh)[i % 2]
                forged(m.eui, m.c + 1 + (i // 2), src="198.51.100.%d" % (i % 250))
            if sec % 60 == 0:
                assert opened_by(mm, lora_rx.handle_udp(mm.pkt(big), None, keys, src="10.8.8.8")), sec
                got += 1
        assert opened_by(mh, lora_rx.handle_udp(mh.pkt(big), None, keys, src="10.7.7.7"))
        assert got == 60 and stat["bad_head"] == h0 + 6000 + 3600 * 40
        assert chacha[0] == c0 + 61 * 4, chacha[0] - c0           # 진짜 패킷 61개 몫만 — 계량기 만들기 · 수신기 풀기 · 대답 만들기 · 계량기 풀기
        assert lora_rx._udp_bucket[0] >= lora_rx.UDP_BURST - 2 * 12, lora_rx._udp_bucket   # 한도는 진짜 패킷 몫만 줄었음

        # 풀기 일 한도는 머리가 맞는 패킷(키를 가진 쪽)만 깎음: 키를 가진 기기가 몸이 틀린 큰 패킷을 쏟아부으면 2000 단위(100개)까지만 풂
        mk = Meter("4444444444444444", 10)
        keys[mk.eui] = mk.k
        clock[0] += 10.0
        bodies = []
        for _ in range(150):
            q = mk.pkt(bytes(g.PLAIN_MAX))
            bodies.append(q[:-1] + bytes([q[-1] ^ 1]))
        bb, r0, c0 = stat["bad"], stat["rate"], chacha[0]
        for q in bodies:
            assert lora_rx.handle_udp(q, None, keys) == []
        assert stat["bad"] == bb + 100 and stat["rate"] == r0 + 50 and chacha[0] == c0 + 100
        # 풀어 본 몸 바뀐 패킷(가로채 바꾼 것)을 되풀어 보내도 다시 안 풂 (bad_again) · ctr 저장도 안 함
        a0 = stat["bad_again"]
        for i in range(500):
            assert lora_rx.handle_udp(bodies[i % 100], None, keys) == []
        assert stat["bad_again"] == a0 + 500 and chacha[0] == c0 + 100 and mk.eui.hex() not in json.load(open(CTR_FILE))
        clock[0] += 1.0                                       # 1초면 다시 참
        assert opened_by(mk, lora_rx.handle_udp(mk.pkt(), None, keys))
        assert opened_by(mm, lora_rx.handle_udp(mm.pkt(), None, keys))
    finally:
        g.chacha20 = real_chacha
        reset_udp()


def opened_by(m, replies):
    """그 계량기 키로 대답을 풀 수 있으면 True (빈 목록이면 False)"""
    return bool(replies) and all(g.open_(m.k, True, r, m.last_tag) is not None for r in replies)


def test_stat():
    """작6: udp_stat.json · lte_src 는 최근 200개"""
    with lora_rx._udp_lock:
        lora_rx._udp_stat_flush(force=True)
    d = json.load(open(os.path.join(LOGS, "lora", "udp_stat.json"), encoding="utf-8"))
    assert d["stat"]["ok"] == lora_rx._udp_stat["ok"] > 0 and d["stat"]["bad"] > 0 and d["last"]["unknown"]["eui"] == "00" * 8
    for k in ("unknown", "bad_head", "bad", "bad_again", "dup", "stale", "rate", "bad_rec"):
        assert k in d["stat"], k
    lora_rx.print = lambda *a, **k: None                              # '새 출발지' 250줄은 안 찍음
    try:
        with lora_rx._lock:
            for i in range(250):
                lora_rx._lte_src_note("UDP 10.1.%d.%d" % (i // 200, i % 200), None, 1000 + i)
            lora_rx._lte_src_note("UDP 10.1.0.60", None, 5000)        # 다시 보면 맨 뒤로
    finally:
        del lora_rx.print
    assert len(lora_rx._lte_src) == 200 and list(lora_rx._lte_src)[-1] == "UDP 10.1.0.60" and "UDP 10.1.0.49" not in lora_rx._lte_src
    assert "UDP 10.1.0.50" in lora_rx._lte_src and "UDP 10.1.1.49" in lora_rx._lte_src


def test_keys_file():
    path = os.path.join(SRV, "udp_keys.json")
    assert lora_rx.UDP_KEYS_FILE == path and lora_rx._udp_load_keys() == {}       # 파일 없음
    with open(path, "w", encoding="utf-8") as f:
        json.dump({EUI.hex(): MASTER.hex(), "zz": "00", "0011": "aa"}, f)          # 이상한 줄은 건너뜀
    assert lora_rx._udp_load_keys() == KEYS
    # 새 키 만들기: 키 파일 · secrets.h 에 같은 값 · 다시 만들면 바뀜 · 다른 줄은 그대로
    sec = os.path.join(TMP, "secrets.h")
    with open(sec, "w", encoding="utf-8") as f:
        f.write("#pragma once\n#define SECRETS_HAVE_LORA_KEYS 1\n")
    g._newkey("AABBCCDDEEFF0011", path, sec)
    raw = json.load(open(path, encoding="utf-8"))
    src = open(sec, encoding="utf-8").read()
    k1 = bytes.fromhex(raw["aabbccddeeff0011"])
    assert len(k1) == 32 and raw[EUI.hex()] == MASTER.hex() and oct(os.stat(path).st_mode & 0o777) == "0o600"
    assert src.count("SECRET_UDP_KEY[32]") == 1 and "#define SECRETS_HAVE_LORA_KEYS 1" in src and "#define SECRETS_HAVE_UDP_KEY 1" in src
    in_h = bytes(int(x, 16) for x in src.split("SECRET_UDP_KEY[32] = {")[1].split("}")[0].replace("\n", " ").split(",") if x.strip())
    assert in_h == k1
    # 2차 S4: 이미 키가 있는 기기면 멈춤 (구운 계량기의 유일한 키를 안 지움) — 키 파일 · secrets.h 그대로
    kb, sb = open(path, "rb").read(), open(sec, "rb").read()
    out, stopped = quiet(g._newkey, "AABBCCDDEEFF0011", path, sec)
    assert stopped and "export" in out and "--rotate" in out and open(path, "rb").read() == kb and open(sec, "rb").read() == sb
    out, stopped = quiet(g._newkey, "aabbccddeeff0011", path, sec, rotate=True)          # --rotate 면 바꿈
    src2 = open(sec, encoding="utf-8").read()
    k2 = bytes.fromhex(json.load(open(path, encoding="utf-8"))["aabbccddeeff0011"])
    assert not stopped and src2.count("SECRET_UDP_KEY[32]") == 1 and k2 != k1 and "주의" in out and k2.hex() not in out.lower()
    # export: 키 파일에 있는 그 기기 키를 secrets.h 에 다시 넣음 (키 파일 그대로 · 값은 안 찍음)
    def key_in(path_h):
        t = open(path_h, encoding="utf-8").read()
        return bytes(int(x, 16) for x in t.split("SECRET_UDP_KEY[32] = {")[1].split("}")[0].replace("\n", " ").split(",") if x.strip())
    with open(sec, "w", encoding="utf-8") as f:
        f.write("#pragma once\n#define SECRETS_HAVE_LORA_KEYS 1\n")
    kb = open(path, "rb").read()
    out, stopped = quiet(g._export, "AABBCCDDEEFF0011", path, sec)
    assert not stopped and key_in(sec) == k2 and open(path, "rb").read() == kb and k2.hex() not in out.lower()
    assert oct(os.stat(sec).st_mode & 0o777) == "0o600"
    out, stopped = quiet(g._export, EUI.hex(), path, sec)                                # 다른 기기로 다시 넣으면 그 키로 바뀜 (칸은 하나)
    assert not stopped and key_in(sec) == MASTER and open(sec).read().count("SECRET_UDP_KEY[32]") == 1
    sb = open(sec, "rb").read()
    assert quiet(g._export, "1122334455667788", path, sec)[1] and open(sec, "rb").read() == sb   # 키 파일에 없는 기기
    # SECRET_DEV_EUI 가 다르면 newkey · export 둘 다 멈춤 (다른 계량기 secrets.h) · 같거나 0 이면 됨 · 주석 안은 안 봄
    dev_line = "static const uint8_t SECRET_DEV_EUI[8] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11};\n"
    with open(sec, "w", encoding="utf-8") as f:
        f.write("#pragma once\n#define SECRETS_HAVE_LORA_KEYS 1\n" + dev_line)
    kb, sb = open(path, "rb").read(), open(sec, "rb").read()
    out, stopped = quiet(g._export, EUI.hex(), path, sec)
    assert stopped and "SECRET_DEV_EUI" in out and "aabbccddeeff0011" not in out and open(sec, "rb").read() == sb
    assert quiet(g._newkey, "1122334455667788", path, sec)[1] and open(path, "rb").read() == kb and open(sec, "rb").read() == sb
    assert not quiet(g._export, "aabbccddeeff0011", path, sec)[1] and key_in(sec) == k2 and dev_line in open(sec).read()
    for other in ("static const uint8_t SECRET_DEV_EUI[8] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};\n",
                  "/* static const uint8_t SECRET_DEV_EUI[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08}; */\n"):
        with open(sec, "w", encoding="utf-8") as f:
            f.write("#pragma once\n" + other)
        assert not quiet(g._export, EUI.hex(), path, sec)[1] and key_in(sec) == MASTER
    with open(sec, "w", encoding="utf-8") as f:
        f.write("#pragma once\n#define DEV_X {1}\nstatic const uint8_t SECRET_DEV_EUI[8] = DEV_X;\n")       # 못 읽음 → 멈춤
    sb = open(sec, "rb").read()
    assert quiet(g._export, EUI.hex(), path, sec)[1] and open(sec, "rb").read() == sb
    with open(sec, "w", encoding="utf-8") as f:
        f.write("#pragma once\n#define SECRETS_HAVE_LORA_KEYS 1\n")
    g._newkey("aabbccddeeff0011", path, sec, rotate=True)
    assert oct(os.stat(sec).st_mode & 0o777) == "0o600" and oct(os.stat(path).st_mode & 0o777) == "0o600"
    assert not [f for f in os.listdir(SRV) + os.listdir(TMP) if f.startswith(".")]      # 임시 파일이 안 남음

    def refuses(*a):
        try:
            g._newkey(*a)
        except SystemExit:
            return True
        return False
    # 고6: 키 파일이 깨졌으면 멈춤 · 키 파일 · secrets.h 그대로
    good_keys, good_sec = open(path, "rb").read(), open(sec, "rb").read()
    for broken in (b'{"8992a03278a79d8b": "ab', b"[1, 2]"):
        with open(path, "wb") as f:
            f.write(broken)
        assert refuses("1122334455667788", path, sec) and open(path, "rb").read() == broken and open(sec, "rb").read() == good_sec
    with open(path, "wb") as f:
        f.write(good_keys)
    # secrets.h 가 없으면 멈춤 · 키 파일 그대로
    assert refuses("1122334455667788", path, os.path.join(TMP, "nope", "secrets.h")) and open(path, "rb").read() == good_keys
    os.chmod(sec, 0o400)                                                      # 못 쓰는 secrets.h
    assert refuses("1122334455667788", path, sec) and open(path, "rb").read() == good_keys
    os.chmod(sec, 0o600)
    assert refuses("xyz", path, sec) and refuses("1122", path, sec)
    # 키 파일을 이름만 줘도 (지금 폴더) 됨 — 작10
    here = os.getcwd()
    os.chdir(TMP)
    try:
        g._newkey("1122334455667788", "bare_keys.json", sec)
    finally:
        os.chdir(here)
    assert oct(os.stat(os.path.join(TMP, "bare_keys.json")).st_mode & 0o777) == "0o600"
    # 틀린 줄(값이 숫자 · null · 목록)은 하나씩 건너뜀
    with open(path, "w", encoding="utf-8") as f:
        json.dump({EUI.hex(): MASTER.hex(), "aabbccddeeff0011": 5, "1122334455667788": None, "0102030405060708": [1]}, f)
    assert g.load_keys(path) == KEYS and g.load_keys(path, strict=True) == KEYS
    # 수신기: 키 파일이 깨지면 옛 키를 그대로 쓰고 파일 시각을 안 적음 → 고친 뒤 다시 읽음
    os.utime(path, (5, 5))
    assert lora_rx._udp_load_keys() == KEYS
    m = lora_rx._udp_keys_mtime
    with open(path, "w", encoding="utf-8") as f:
        f.write("{half")
    assert lora_rx._udp_load_keys() == KEYS and lora_rx._udp_keys_mtime == m
    lora_rx._udp_keys_retry = 0
    with open(path, "w", encoding="utf-8") as f:
        json.dump({}, f)
    assert lora_rx._udp_load_keys() == {} and lora_rx._udp_keys_mtime != m


def test_socket():
    """진짜 UDP 소켓으로 한 바퀴 (이 맥 안에서만)"""
    with open(os.path.join(SRV, "udp_keys.json"), "w", encoding="utf-8") as f:
        json.dump({EUI.hex(): MASTER.hex()}, f)
    os.utime(os.path.join(SRV, "udp_keys.json"), (1, 1))         # 바뀐 것을 알아채게
    srv = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    srv.bind(("127.0.0.1", 0))
    threading.Thread(target=lora_rx._udp_serve, args=(srv,), daemon=True).start()
    c = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    c.settimeout(3)
    p = up([(1, rec(9750)), (1, rec(9751))])
    c.sendto(p, srv.getsockname())
    r, _ = c.recvfrom(2048)
    assert opened(p, [r])[0] == 0 and dev()["last"]["seq"] == 9751
    assert any(k.startswith("UDP 127.0.0.1") for k in lora_rx._lte_src)
    c.sendto(b"\xa1 garbage that is not ours ........", srv.getsockname())   # 쓰레기엔 대답 없음 · 안 죽음
    c.sendto(p, srv.getsockname())                                           # 같은 패킷 다시 → 대답 없음
    c.settimeout(0.5)
    try:
        c.recvfrom(2048)
        raise AssertionError("대답하면 안 되는 패킷에 대답함")
    except socket.timeout:
        pass
    p = up([(1, rec(9752))])
    c.settimeout(3)
    c.sendto(p, srv.getsockname())
    r, _ = c.recvfrom(2048)
    assert opened(p, [r])[0] == 0 and dev()["last"]["seq"] == 9752


def test_start_warn():
    """2차 S3d: 키는 있는데 ctr 파일이 없으면 켤 때 경고 (빈 표로 시작 — 아무 ctr 나 받음)"""
    real = lora_rx.UDP_CTR_FILE
    try:
        lora_rx.UDP_CTR_FILE = os.path.join(TMP, "no_ctr.json")
        with said() as log:
            assert lora_rx._udp_ctr_start_check() is True
        assert any("ctr 파일이 없음" in x for x in log)
        lora_rx.UDP_CTR_FILE = real
        with said() as log:
            assert lora_rx._udp_ctr_start_check() is False and not log
    finally:
        lora_rx.UDP_CTR_FILE = real


def test_thread_survives():
    """고4: print 가 예외를 내도 · 처리 중 예외가 나도 UDP 스레드가 안 죽음"""
    srv = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    srv.bind(("127.0.0.1", 0))
    th = threading.Thread(target=lora_rx._udp_serve, args=(srv,), daemon=True)
    th.start()
    c = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    real_handle = lora_rx.handle_udp
    boom = [2]

    def bad_print(*a, **k):
        raise OSError(28, "No space left on device")

    def flaky(pkt, *a, **k):
        if boom[0]:
            boom[0] -= 1
            raise RuntimeError("처리 중 예외")
        return real_handle(pkt, *a, **k)
    lora_rx.print = bad_print                      # _say · handle_event 안 print 모두
    lora_rx.handle_udp = flaky
    lora_rx._lte_src.clear()                       # '새 출발지' 로그를 다시 찍게
    try:
        c.settimeout(0.5)
        for _ in range(2):
            c.sendto(up([]), srv.getsockname())
            try:
                c.recvfrom(2048)
                raise AssertionError("예외 난 패킷에 대답함")
            except socket.timeout:
                pass
        c.sendto(b"\xa1 garbage ......................................", srv.getsockname())
        c.settimeout(3)
        p = up([(1, rec(9760))])
        c.sendto(p, srv.getsockname())
        r, _ = c.recvfrom(2048)
        assert opened(p, [r])[0] == 0 and dev()["last"]["seq"] == 9760 and th.is_alive()
    finally:
        del lora_rx.print
        lora_rx.handle_udp = real_handle


def main():
    steps = []
    try:
        for label, fn in (("패킷: 암호화 · 서명 · 변조 거름 · 기록 묶기 · 대답 나누기", test_packet),
                          ("받기: 기록 → 같은 처리 · 다시 보낸 패킷 · 변조 · 모르는 기기는 대답 없음 · 이상한 내용은 거절", test_handle),
                          ("명령 줄이 대답 패킷에 실림 · 다른 패킷의 대답으로는 못 씀", test_command),
                          ("다시 보내기: ctr 파일 · 다시 켜도 옛 패킷 버림 · 낡은 ctr 는 안 풂 · setctr · 파일이 깨져도 메모리 표", test_replay),
                          ("낡은 ctr 로그: 기기마다 1분에 한 번 · ctr · 마지막 값", test_stale_log),
                          ("막기: 머리 서명 위조는 안 풂 · 진짜 계량기 안 밀림(다시 켠 뒤 · 한 시간 계량기) · 한도는 머리 맞는 것만", test_dos),
                          ("udp_stat.json · 출발지 최근 200개", test_stat),
                          ("키 파일 읽기 · 새 키 만들기 · 있는 키는 --rotate · export · SECRET_DEV_EUI 대조 · 깨진 파일 · 0600", test_keys_file),
                          ("진짜 UDP 소켓으로 한 바퀴", test_socket),
                          ("키는 있는데 ctr 파일이 없으면 켤 때 경고", test_start_warn),
                          ("print · 처리 예외에도 UDP 스레드가 안 죽음", test_thread_survives)):
            fn()
            steps.append(label)
            print("통과:", label, flush=True)
        assert REPO_KEYS_WAS or not os.path.exists(REPO_KEYS), "저장소에 udp_keys.json 이 생김"
    finally:
        shutil.rmtree(TMP, ignore_errors=True)
    print(f"모두 통과 ({len(steps)}묶음)")


if __name__ == "__main__":
    main()
