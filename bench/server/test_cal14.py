#!/usr/bin/env python3
"""교정 명령 새 칸 (12/17, 설정 명령 05 의 칸 09–0E · 교정값 보고 형식 2) 수신기 쪽 시험 — test_cal.py(옛 8칸 · 형식 1)의 뒤를 이음.

    python3 bench/server/test_cal14.py          # 그냥 돌리면 됨 (pytest 없이, assert 만)

보는 것 (약속은 proto_A §1 · §2 — 펌웨어 Core/Src/app.c cal_command · cal_ok):
  · 명령 바이트 · C 줄: proto_A 의 예 그대로 (흐름 시작 문턱 · 센서 고르기 · 영점 방식 · SDP810 식 a·b·Re · 칸만 기본값으로 · 보고만)
  · 범위 검사: 새 칸의 범위 · 정수만 받는 칸 · 깎기 전 값으로 보기 · SDP810 식의 C 범위 — 페이지 쪽(meter_server._cal_check)과 같은 답
  · 칸이 6개를 넘으면 명령 둘(옛 칸 · 새 칸)로 나눠, 앞 것이 계량기 보고로 확인된 뒤 다음 것 — 이력에 나뉜 것이 보임
  · null = 그 칸만 기본값으로 (칸 번호 | 0x80) · 깎이는 칸(Re 최소 정수 · 문턱 0.0001)은 깎은 값으로 '들어감'을 봄
  · 옛 펌웨어(형식 1 보고)에는 새 칸이 든 명령을 안 보냄 — cal_want.blocked · 로그 한 줄 · 이력 blocked, 형식 2 보고가 오면 풀림
  · 형식 2 보고의 영점 칸: 기기 칸 cal 에 그대로 · 영점만 달라진 보고는 이력에 안 적음
  · 페이지 도구 set_cal 의 새 칸 · reset_fields · get_meter 의 cal_file_blocked

test_cal.py 처럼 lora_rx.py · ota_srv.py · report_decode.py · meter_server.py 를 임시 폴더로 복사해 거기서 불러옴. 기록도 임시 폴더에만 씀.
"""
import contextlib
import importlib.util
import io
import json
import os
import random
import shutil
import struct
import sys
import tempfile
import time
import types

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", ".."))
TMP = tempfile.mkdtemp(prefix="cal14_test_")
SRV = os.path.join(TMP, "srv")
LOGS = os.path.join(TMP, "logs")
REPO_TOKEN = os.path.join(HERE, "lte_token.txt")
REPO_TOKEN_WAS = os.path.exists(REPO_TOKEN)

os.makedirs(SRV)
for src in (os.path.join(HERE, "lora_rx.py"), os.path.join(HERE, "ota_srv.py"), os.path.join(HERE, "gm_udp.py"),
            os.path.join(REPO, "tools", "report_decode.py"), os.path.join(HERE, "..", "claude-page", "meter_server.py")):
    shutil.copy(src, SRV)
os.environ["BENCH_LOG_DIR"] = LOGS
os.environ["METER_LOG_DIR"] = LOGS
os.environ["BENCH_OTA_DIR"] = os.path.join(SRV, "ota")
sys.path[:] = [p for p in sys.path if os.path.abspath(p or ".") != HERE]
sys.path.insert(0, SRV)


def _load(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(SRV, name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


def _fake_mcp():
    """meter_server.py 가 부르는 mcp 패키지 자리 (이 시험은 도구 함수를 바로 부름)"""
    class FastMCP:
        def __init__(self, name):
            self.name = name

        def tool(self, **_kw):
            return lambda fn: fn

        def run(self):
            pass

    fm = types.ModuleType("mcp.server.fastmcp")
    fm.FastMCP = FastMCP
    ty = types.ModuleType("mcp.types")
    ty.ToolAnnotations = lambda **kw: kw
    sys.modules.update({"mcp": types.ModuleType("mcp"), "mcp.server": types.ModuleType("mcp.server"),
                        "mcp.server.fastmcp": fm, "mcp.types": ty})


report_decode = _load("report_decode")
ota_srv = _load("ota_srv")
lora_rx = _load("lora_rx")
_fake_mcp()
meter_server = _load("meter_server")

T0 = int(time.mktime((2026, 12, 17, 20, 0, 0, 0, 0, -1)) * 1000)
S = 1000
START = T0 // 1000
ALL = tuple(report_decode.CAL_NAMES_ALL)
NEW = tuple(report_decode.CAL_NAMES_NEW)
DEF = lora_rx.CAL_DEF
F32 = lambda x: struct.unpack(">f", struct.pack(">f", x))[0]
E1, E2, E3, E4, E5, E6 = ("70b3d57ed00e000%d" % i for i in range(1, 7))
SDP = {"sdp_c_re_a": 0.93671, "sdp_c_re_b": -134.55, "sdp_c_re_min": 1774.0}
SDP_HEX = "05093F6FCC3A0AC3068CCD0B44DDC000"        # proto_A §2 예: SDP810 식 a·b·Re 한번에
HSC = {"c_re_a": 0.95, "c_re_b": -150.0, "c_re_min": 1800.0}
HSC_HEX = "05013F73333302C31600000344E10000"


def bit(*names):
    return sum(1 << ALL.index(n) for n in names)


def cook(eseq):
    return (9, struct.pack(">BBHIIII", 1, 1, eseq, START - 600, 300, 1000, 1000).hex())


def cal1(has=0, **over):
    """교정값 보고 형식 1 (34 B, 12/17 앞 펌웨어)"""
    return (4, struct.pack(">BB8f", 1, has, *[over.get(n, d) for n, d in zip(ALL[:8], DEF)]).hex())


def cal2(has=0, zero_pa=None, zero_src=0, **over):
    """교정값 보고 형식 2 (51 B): 넣은 칸 표시 has(16비트) + 지금 쓰는 값 14칸 (안 준 칸은 펌웨어 기본값) + 영점 출처 · 영점"""
    v = [over.get(n, d) for n, d in zip(ALL, DEF)]
    zero = 0x8000 if zero_pa is None else int(round(zero_pa * 100)) & 0xFFFF
    return (4, (struct.pack(">BH10f", 2, has, *v[:10])
                + struct.pack(">HHBBH", int(round(v[10])), int(round(v[11] * 10000)), int(v[12]) | (zero_src << 4), int(v[13]), zero)).hex())


def lte(eui, now_ms, *lines, signed=True):
    return lora_rx.handle_lte("\n".join(f"{eui},{p},{h}" for p, h in lines) + "\n", now_ms=now_ms, signed=signed)


def want(eui, set_ms, **w):
    os.makedirs(lora_rx.THR_DIR, exist_ok=True)
    with open(lora_rx._cal_path(eui), "w", encoding="utf-8") as f:
        json.dump(dict(w, set_ms=set_ms), f, ensure_ascii=False)


def has_file(eui):
    return os.path.exists(lora_rx._cal_path(eui))


def dev(eui):
    return lora_rx._devices[eui]


def c_lines(replies):
    return [r for r in replies if r.startswith("C,")]


def c_line(hx):
    return "C,%s,%04X" % (hx, ota_srv.crc16(bytes.fromhex(hx)))


def hist(eui):
    try:
        raw = open(lora_rx.CAL_HIST, "rb").read()
    except FileNotFoundError:
        return []

    def no(c):
        raise ValueError("엄격한 JSON 이 아님: " + c)
    out = [json.loads(x, parse_constant=no) for x in raw.decode("utf-8").split("\n")[:-1]]
    return [d for d in out if d["eui"] == eui]


def kinds(eui, n0=0):
    return [d["kind"] for d in hist(eui)[n0:]]


def test_cmd_bytes():
    """명령 바이트 · C 줄 — proto_A §2 의 예 그대로 (CRC 는 글자로 적힌 값과 대조)"""
    c = lora_rx.cal_cmd
    for fields, hx, line in (({"q_start_m3h": 0.2}, "050C3E4CCCCD", "C,050C3E4CCCCD,7B9D"),
                             ({"flow_src": 2}, "050D40000000", "C,050D40000000,02F7"),
                             ({"zero_mode": 13}, "050E41500000", "C,050E41500000,C45F"),
                             (SDP, SDP_HEX, "C,05093F6FCC3A0AC3068CCD0B44DDC000,88DA"),
                             ({"q_start_m3h": None}, "058C00000000", "C,058C00000000,E4EA")):
        assert c(fields).hex().upper() == hx, (fields, c(fields).hex())
        assert c_line(hx) == line, (c_line(hx), line)
    assert c(report=True).hex().upper() == "05FF" and c_line("05FF") == "C,05FF,FC0A"
    assert c_line("0A") == "C,0A,40BA" and lora_rx.zero_cmd() == b"\x0a"
    # 칸 차례는 늘 칸 번호순 · 값과 '기본값으로'를 섞어도 됨 · 새 여섯 칸은 한 줄에 딱(31 B)
    mix = {"zero_mode": 13, "c_re_a": None, "flow_src": 2}
    assert c(mix).hex().upper() == "058100000000" + "0D40000000" + "0E41500000"
    six = dict(SDP, q_start_m3h=0.2, flow_src=2, zero_mode=13)
    assert c(six).hex().upper() == SDP_HEX + "0C3E4CCCCD" + "0D40000000" + "0E41500000" and len(c(six)) == 31
    assert len(c_line(c(six).hex().upper())) <= lora_rx.OTA_LINE_MAX
    # 나누기: 6칸까지 한 명령 · 넘으면 옛 칸 / 새 칸 (a · b · Re 최소는 늘 같이)
    p = lora_rx.cal_parts
    assert p(dict(HSC, **SDP)) == [dict(HSC, **SDP)] and list(p(dict(SDP, **HSC))[0]) == list(HSC) + list(SDP)
    seven = dict(HSC, **SDP, flow_src=1)
    assert p(seven) == [HSC, dict(SDP, flow_src=1)]
    full = dict(HSC, visc_upas=18.0, visc_s_k=110.0, molar_gmol=28.0, **six)
    assert [list(x) for x in p(full)] == [list(lora_rx.CAL_SET[:6]), list(NEW)] and all(len(lora_rx.cal_cmd(x)) == 31 for x in p(full))
    assert p({"molar_gmol": 28.0, "visc_upas": 18.0, **six}) == [{"visc_upas": 18.0, "molar_gmol": 28.0}, six]


def test_valid_new():
    """펌웨어 cal_command · cal_ok 와 같은 검사 — 새 칸"""
    v = lora_rx.cal_valid
    assert lora_rx.CAL_SET[6:] == NEW and len(lora_rx.CAL_DEF) == len(lora_rx.CAL_LO) == len(lora_rx.CAL_HI) == 14
    ok = (SDP, {"q_start_m3h": 0.2}, {"q_start_m3h": 0}, {"q_start_m3h": 1.0}, {"flow_src": 0}, {"flow_src": 2}, {"flow_src": 2.0},
          {"zero_mode": 0}, {"zero_mode": 15}, {"zero_mode": 13.0}, {"sdp_c_re_a": 0}, {"sdp_c_re_a": 0.0, "sdp_c_re_b": 4000},
          {"sdp_c_re_a": 0, "sdp_c_re_min": 100}, {"sdp_c_re_min": 60000}, {"sdp_c_re_min": 1774.4}, {"q_start_m3h": None}, {"sdp_c_re_a": None, "flow_src": None},
          dict(HSC, **SDP, q_start_m3h=0.2, flow_src=2, zero_mode=13, visc_upas=18.0, visc_s_k=110.0, molar_gmol=28.0))
    bad = ({"q_start_m3h": -0.1}, {"q_start_m3h": 1.0001}, {"q_start_m3h": -0.00001},          # 끝값으로 깎지 않음
           {"flow_src": 3}, {"flow_src": 1.5}, {"flow_src": -1}, {"flow_src": 0.4},              # 정수만 · 0–2
           {"zero_mode": 16}, {"zero_mode": 7.5}, {"zero_mode": -1}, {"zero_mode": True},
           {"sdp_c_re_min": 99.6}, {"sdp_c_re_min": 60000.4}, {"sdp_c_re_min": 99}, {"sdp_c_re_min": 100000},   # 깎기 전 값으로 봄 (HSC 는 100000 까지)
           {"sdp_c_re_a": 1.3}, {"sdp_c_re_a": 0.4}, {"sdp_c_re_b": 5001}, {"sdp_c_re_b": -5001},
           dict(SDP, sdp_c_re_b=-1000.0),                                                        # Re 최소 1774 에서 C = 0.373
           {"sdp_c_re_a": 1.1, "sdp_c_re_b": 0.0},                                               # 큰 Re 에서 C = 1.1
           {"sdp_c_re_a": 1.0, "sdp_c_re_b": 200.0, "sdp_c_re_min": 1800.0},                     # Re 최소에서 C = 1.111
           {"sdp_c_re_b": 300.0},                                                                # 기본 a 0.93671 + 300/1774 = 1.106
           {"q_start_m3h": float("nan")}, {"flow_src": float("inf")}, {"zero_mode": "15"}, {"sdp_c_re_min": 1e39},
           {"throat_mm": 4.0}, {"zero_pa": 0.0}, {"zero_src": 3}, dict(SDP, inlet_mm=None), {"throat_mm": None})
    for f in ok:
        assert v(f), f
    for f in bad:
        assert not v(f), f
    # 지금 값 위에 얹어 봄: SDP810 b 만 −1000 → 기본 Re 최소 1774 에선 0.37, 계량기가 Re 최소 10000 을 쓰면 0.84
    cur2 = dict(zip(ALL, DEF), sdp_c_re_min=10000.0, format=2)
    assert not v({"sdp_c_re_b": -1000.0}) and v({"sdp_c_re_b": -1000.0}, cur2)
    assert not v({"sdp_c_re_min": 300.0}, cur2 | {"sdp_c_re_b": -200.0}) and v({"sdp_c_re_min": 300.0}, cur2 | {"sdp_c_re_b": -200.0, "sdp_c_re_a": 0.0})
    # 형식 1 보고(새 칸이 None)는 새 칸을 기본값으로 봄 · HSC 식과 SDP810 식은 서로 안 걸림
    cur1 = dict(zip(ALL[:8], DEF), **{n: None for n in NEW}, format=1)
    assert v(SDP, cur1) and not v({"sdp_c_re_b": 300.0}, cur1) and v({"c_re_b": -150.0, "sdp_c_re_b": -100.0}, cur1)
    # '기본값으로'(None)도 넣고 난 뒤 전체를 봄: 계량기가 b −1000 · Re 최소 10000 일 때 Re 최소만 기본값(1774)으로 돌리면 C 0.37
    assert not v({"sdp_c_re_min": None}, cur2 | {"sdp_c_re_b": -1000.0}) and v({"sdp_c_re_min": None, "sdp_c_re_b": None}, cur2 | {"sdp_c_re_b": -1000.0})
    # 깎이는 눈금 (펌웨어 persist.c cal_quant)
    q = lora_rx.cal_quant
    k = ALL.index
    assert q(k("sdp_c_re_min"), F32(1774.4)) == 1774.0 and q(k("sdp_c_re_min"), F32(1774.5)) == 1775.0
    assert q(k("q_start_m3h"), F32(0.2)) == F32(0.2) and q(k("q_start_m3h"), F32(0.20004)) == F32(0.2) and q(k("q_start_m3h"), F32(0.20006)) == F32(0.2001)
    assert q(k("flow_src"), 2.0) == 2.0 and q(k("zero_mode"), 13.0) == 13.0 and q(k("c_re_a"), F32(0.95)) == F32(0.95)
    # 페이지 쪽 검사(meter_server._cal_check)도 같은 답 — 손으로 고른 것 + 마구잡이
    ms = meter_server
    assert (ms.CAL_SET, ms.CAL_DEF, ms.CAL_LO, ms.CAL_HI, ms.CAL_INT) == (lora_rx.CAL_SET, lora_rx.CAL_DEF, lora_rx.CAL_LO, lora_rx.CAL_HI, lora_rx.CAL_INT)
    assert (ms.CAL_NAMES, ms.CAL_NAMES_NEW, ms.CAL_NAMES_ALL) == (tuple(report_decode.CAL_NAMES), NEW, ALL) and ms.CAL_MAX_FIELDS == lora_rx.CAL_MAX_FIELDS
    for f in ok + bad:
        for c in (None, cur1, cur2):
            assert (ms._cal_check(f, c) is None) == v(f, c), (f, c, ms._cal_check(f, c))
    rnd = random.Random(1217)
    edge = {n: (lora_rx.CAL_LO[i], lora_rx.CAL_HI[i], DEF[i], 0, 1, 2, 15, 16, -0.1, 1.5, None, 0.5, 100, 60000, 60001, 99.5) for i, n in enumerate(ALL)}
    n_ok = 0
    for _ in range(4000):
        names = rnd.sample(list(ALL), rnd.randint(1, 5))
        f = {}
        for n in names:
            i = ALL.index(n)
            f[n] = rnd.choice(edge[n]) if rnd.random() < 0.5 else rnd.uniform(lora_rx.CAL_LO[i] * (1.1 if lora_rx.CAL_LO[i] < 0 else 0.9) - 0.05,
                                                                             lora_rx.CAL_HI[i] * 1.05 + 0.05)
        c = rnd.choice((None, cur1, cur2))
        assert (ms._cal_check(f, c) is None) == v(f, c), (f, c, ms._cal_check(f, c))
        n_ok += v(f, c)
    assert 100 < n_ok < 3900, n_ok                                           # 받는 것 · 거절이 둘 다 충분히 나옴
    for i, f in enumerate(ok):                                               # 나눈 명령마다 따로 넣어도 맞음 (중간 상태도 말이 됨)
        cur = dict(zip(ALL, DEF))
        for p in lora_rx.cal_parts(f):
            assert v(p, cur), (f, p)
            cur.update({n: DEF[ALL.index(n)] if x is None else lora_rx.cal_quant(ALL.index(n), F32(x)) for n, x in p.items()})


def test_want_file():
    """바꿀 것 파일: 새 칸 · null · 정수로 다듬기 · 12칸까지"""
    w = lambda cur=None: lora_rx._cal_want(E1, cur)
    want(E1, T0, fields={"zero_mode": 13.0, "flow_src": 2, "q_start_m3h": 0.2, "c_re_a": None})
    got = w()
    assert got == {"fields": {"c_re_a": None, "q_start_m3h": 0.2, "flow_src": 2, "zero_mode": 13}, "set_ms": T0}
    assert list(got["fields"]) == ["c_re_a", "q_start_m3h", "flow_src", "zero_mode"] and type(got["fields"]["flow_src"]) is int
    full = dict(HSC, visc_upas=18.0, visc_s_k=110.0, molar_gmol=28.0, **SDP, q_start_m3h=0.2, flow_src=2, zero_mode=13)
    want(E1, T0, fields=full)
    assert w()["fields"] == full and len(w()["fields"]) == 12
    for bad in ({"fields": {"flow_src": 1.5}}, {"fields": {"zero_mode": 16}}, {"fields": {"q_start_m3h": -0.1}}, {"fields": {"sdp_c_re_min": 99.6}},
                {"fields": dict(full, throat_mm=4.0)}, {"fields": {"zero_pa": 1.0}}, {"fields": {"flow_src": "2"}}, {"fields": {"flow_src": None}, "report": True}):
        want(E1, T0, **bad)
        assert w() is None, bad
    os.remove(lora_rx._cal_path(E1))


def test_single_new():
    """새 칸 하나짜리 명령: 형식 2 기기에 보냄 → 깎인 값으로 알려도 '들어감' · null 은 '넣은 칸'에서 빠지면 끝"""
    t = T0 + 1000 * S
    lte(E1, t, cal2(0, zero_pa=3.55, zero_src=3))
    d = dev(E1)
    assert d["cal"]["format"] == 2 and d["cal"]["zero_pa"] == 3.55 and d["cal"]["zero_src"] == 3 and d["cal"]["zero_src_name"] == "SDP810 기준"
    assert d["cal"]["flow_src"] == 0 and d["cal"]["zero_mode"] == 15 and d["cal"]["sdp_c_re_min"] == 1774.0 and d["cal"]["q_start_m3h"] == 0.0
    h = hist(E1)
    assert [x["kind"] for x in h] == ["first_report"] and list(h[0]["values"]) == list(ALL) and h[0]["zero_pa"] == 3.55 and h[0]["zero_src_name"] == "SDP810 기준"
    want(E1, t + 10 * S, fields={"q_start_m3h": 0.20004, "sdp_c_re_min": 1774.4}, who="유섭", why="문턱 켬")
    _, rep = lte(E1, t + 60 * S, cook(1))
    cmd = "050B" + struct.pack(">f", 1774.4).hex().upper() + "0C" + struct.pack(">f", 0.20004).hex().upper()
    assert c_lines(rep) == [c_line(cmd)] and rep[0] == c_line(cmd), rep
    st = d["cal_want"]
    assert st == {"fields": {"sdp_c_re_min": 1774.4, "q_start_m3h": 0.20004}, "set_ms": t + 10 * S, "who": "유섭", "why": "문턱 켬",
                  "sent_n": 1, "sent_ms": t + 60 * S}, st                    # 나뉘지 않는 명령은 전과 같은 모양 (parts 없음)
    # 계량기는 저장 눈금으로 깎아 알림: Re 최소 1774 · 문턱 0.2000 → 들어감
    lte(E1, t + 70 * S, cal2(bit("q_start_m3h"), q_start_m3h=0.2, zero_pa=3.55, zero_src=3))     # Re 최소가 아직 '넣은 칸'이 아님
    assert has_file(E1)
    lte(E1, t + 80 * S, cal2(bit("sdp_c_re_min", "q_start_m3h"), q_start_m3h=0.2001, zero_pa=3.55, zero_src=3))   # 문턱이 한 눈금 다름
    assert has_file(E1)
    _, rep = lte(E1, t + 90 * S, cal2(bit("sdp_c_re_min", "q_start_m3h"), q_start_m3h=0.2, zero_pa=3.55, zero_src=3))
    assert not has_file(E1) and not c_lines(rep) and d["cal_want"] is None
    assert d["cal_done"]["fields"] == {"sdp_c_re_min": 1774.4, "q_start_m3h": 0.20004} and d["cal_done"]["sent_n"] == 1 and "parts" not in d["cal_done"]
    h = hist(E1)
    assert [x["kind"] for x in h[1:]] == ["command_set", "command_sent", "changed", "changed", "applied"], [x["kind"] for x in h]
    assert "parts" not in h[1] and "part" not in h[2] and h[2]["cmd"] == cmd
    assert h[5]["changes"] == {"sdp_c_re_min": {"old": 1774.0, "new": 1774.0}, "q_start_m3h": {"old": 0.2001, "new": 0.2}} and h[5]["who"] == "유섭"
    # 정수 칸 · null: flow_src 2 로, 문턱은 기본값으로
    want(E1, t + 200 * S, fields={"flow_src": 2, "q_start_m3h": None})
    _, rep = lte(E1, t + 210 * S, cook(2))
    assert c_lines(rep) == [c_line("058C00000000" + "0D40000000")], rep
    lte(E1, t + 220 * S, cal2(bit("sdp_c_re_min", "q_start_m3h", "flow_src"), q_start_m3h=0.2, flow_src=2, zero_pa=3.5, zero_src=3))   # 문턱이 아직 '넣은 칸'
    assert has_file(E1)
    lte(E1, t + 230 * S, cal2(bit("sdp_c_re_min", "flow_src"), flow_src=1, zero_pa=3.5, zero_src=3))    # 센서 번호가 다름
    assert has_file(E1)
    lte(E1, t + 240 * S, cal2(bit("sdp_c_re_min", "flow_src"), flow_src=2, zero_pa=3.5, zero_src=3))
    assert not has_file(E1) and d["cal_done"]["fields"] == {"q_start_m3h": None, "flow_src": 2}
    h = hist(E1)
    assert h[-1]["kind"] == "applied" and h[-1]["fields"] == {"q_start_m3h": None, "flow_src": 2}
    assert h[-1]["changes"] == {"q_start_m3h": {"old": 0.0, "new": 0.0}, "flow_src": {"old": 1, "new": 2}}
    assert "set_fields" not in h[-1]                                         # 바로 앞 보고와 '넣은 칸'이 같음


def test_zero_drift_not_logged():
    """형식 2 보고의 영점 칸은 기기 칸 cal 에 그대로 두되, 영점만 달라진 보고는 교정 이력에 안 적음 (따라가며 조금씩 움직임 — 영점은 종류 10 기록으로)"""
    t = T0 + 3000 * S
    n0 = len(hist(E1))
    for i, z in enumerate((3.41, 3.38, -0.02, None)):
        lte(E1, t + i * 60 * S, cal2(bit("sdp_c_re_min", "flow_src"), flow_src=2, zero_pa=z, zero_src=3 if z is not None else 0))
        assert dev(E1)["cal"]["zero_pa"] == z and dev(E1)["cal"]["zero_src"] == (3 if z is not None else 0)
    assert len(hist(E1)) == n0, kinds(E1, n0)
    # 값이 바뀌면(명령 없이) 새 칸도 changed 로 적힘 — 영점 칸은 그 줄에도 없음
    lte(E1, t + 600 * S, cal2(bit("sdp_c_re_min", "flow_src", "zero_mode"), flow_src=2, zero_mode=13, zero_pa=1.0, zero_src=4))
    h = hist(E1)[n0:]
    assert len(h) == 1 and h[0]["kind"] == "changed" and h[0]["changes"] == {"zero_mode": {"old": 15, "new": 13}}
    assert h[0]["set_fields"]["new"] == ["sdp_c_re_min", "flow_src", "zero_mode"] and "format" not in h[0]


def test_split():
    """칸이 6개를 넘는 명령: 명령 둘(옛 칸 → 새 칸)로 — 대답 하나에 하나, 앞 것이 계량기 보고로 확인된 뒤 다음 것. 이력에 나뉜 것이 보임"""
    t = T0 + 10000 * S
    f = dict(HSC, visc_upas=18.0, **SDP, q_start_m3h=0.2, flow_src=2)       # 9칸: 옛 4 + 새 5
    p1, p2 = dict(HSC, visc_upas=18.0), dict(SDP, q_start_m3h=0.2, flow_src=2)
    c1, c2 = lora_rx.cal_cmd(p1).hex().upper(), lora_rx.cal_cmd(p2).hex().upper()
    assert c1 == HSC_HEX + "06" + struct.pack(">f", 18.0).hex().upper() and c2 == SDP_HEX + "0C3E4CCCCD" + "0D40000000"
    lte(E2, t, cal2(0))
    want(E2, t + 5 * S, fields=f, who="유섭", why="두 식 다시 맞춤")
    _, rep = lte(E2, t + 10 * S, cook(1))
    assert c_lines(rep) == [c_line(c1)], rep                                 # 첫 명령만
    st = dev(E2)["cal_want"]
    assert st["part"] == 1 and st["sent_n"] == 1 and st["sent_ms"] == t + 10 * S and st["fields"] == f
    assert st["parts"] == [{"fields": p1, "sent_n": 1, "sent_ms": t + 10 * S, "done_ms": None}, {"fields": p2, "sent_n": 0, "sent_ms": None, "done_ms": None}]
    _, rep = lte(E2, t + 60 * S, cook(2))
    assert not c_lines(rep), "확인 전엔 둘째 명령을 안 보냄 · 첫 명령도 2분 안엔 다시 안 실음"
    _, rep = lte(E2, t + 140 * S, cal2(0))                                   # 계량기가 아직 옛 값 → 첫 명령을 다시
    assert c_lines(rep) == [c_line(c1)] and dev(E2)["cal_want"]["parts"][0]["sent_n"] == 2 and dev(E2)["cal_want"]["parts"][1]["sent_n"] == 0
    # 첫 명령이 들어간 보고 → 그 대답에 바로 둘째 명령 (간격은 명령마다 따로)
    b1 = bit("c_re_a", "c_re_b", "c_re_min", "visc_upas")
    _, rep = lte(E2, t + 150 * S, cal2(b1, **p1))
    assert c_lines(rep) == [c_line(c2)] and has_file(E2), rep
    st = dev(E2)["cal_want"]
    assert st["part"] == 2 and st["sent_n"] == 3 and st["parts"][0]["done_ms"] == t + 150 * S and st["parts"][1] == {
        "fields": p2, "sent_n": 1, "sent_ms": t + 150 * S, "done_ms": None}
    _, rep = lte(E2, t + 200 * S, cal2(b1, **p1))                            # 같은 보고가 또 옴 — 둘째는 2분 안이라 안 실음 · 줄도 안 씀
    assert not c_lines(rep)
    n_mid = len(hist(E2))
    # 둘째도 들어감 → 끝 (파일 지움)
    b2 = b1 | bit(*p2)
    _, rep = lte(E2, t + 260 * S, cal2(b2, **p1, **p2))
    d = dev(E2)
    assert not has_file(E2) and not c_lines(rep) and d["cal_want"] is None
    assert d["cal_done"]["fields"] == f and d["cal_done"]["sent_n"] == 3 and d["cal_done"]["done_ms"] == t + 260 * S
    assert [x["done_ms"] for x in d["cal_done"]["parts"]] == [t + 150 * S, t + 260 * S] and [x["sent_n"] for x in d["cal_done"]["parts"]] == [2, 1]
    # 이력: 적음(parts) → 보냄(part 1) ×2 → 첫 명령 들어감 → 보냄(part 2) → 들어감
    h = hist(E2)
    assert [x["kind"] for x in h] == ["first_report", "command_set", "command_sent", "command_sent", "part_applied", "command_sent", "applied"], kinds(E2)
    assert n_mid == 6
    names = [list(p1), list(p2)]
    assert all(x["parts"] == names and x["fields"] == f and x["who"] == "유섭" for x in h[1:])
    assert (h[2]["part"], h[2]["part_sent_n"], h[2]["sent_n"], h[2]["cmd"], h[2]["part_fields"]) == (1, 1, 1, c1, p1)
    assert (h[3]["part"], h[3]["part_sent_n"], h[3]["sent_n"], h[3]["cmd"]) == (1, 2, 2, c1)
    assert (h[5]["part"], h[5]["part_sent_n"], h[5]["sent_n"], h[5]["cmd"], h[5]["part_fields"]) == (2, 1, 3, c2, p2)
    assert h[4]["part"] == 1 and h[4]["part_fields"] == p1 and h[4]["ms"] == t + 150 * S and h[4]["ms"] <= h[5]["ms"]
    assert h[4]["changes"] == {"c_re_a": {"old": F32(DEF[0]), "new": F32(0.95)}, "c_re_b": {"old": F32(DEF[1]), "new": -150.0},
                               "c_re_min": {"old": 1725.0, "new": 1800.0}, "visc_upas": {"old": F32(13.18), "new": 18.0}}
    assert h[6]["sent_n"] == 3 and list(h[6]["changes"]) == [n for n in ALL if n in f]
    assert h[6]["changes"]["c_re_a"] == {"old": F32(0.95), "new": F32(0.95)} and h[6]["changes"]["flow_src"] == {"old": 0, "new": 2}
    assert h[6]["changes"]["q_start_m3h"] == {"old": 0.0, "new": 0.2}
    assert all(x["ms"] <= y["ms"] for x, y in zip(h, h[1:]))


def test_split_edge():
    """나눈 명령: 다시 켜도 이어 감 · 확인된 명령이 다시 어긋나면 그것부터 · 이미 그 값이면 안 보내고 끝 · 취소"""
    t = T0 + 20000 * S
    f = dict(HSC, visc_upas=18.0, visc_s_k=110.0, **SDP, flow_src=1)        # 9칸: 옛 5 + 새 4
    p1, p2 = dict(HSC, visc_upas=18.0, visc_s_k=110.0), dict(SDP, flow_src=1)
    b1 = bit(*p1)
    lte(E3, t, cal2(0))
    want(E3, t, fields=f)
    _, rep = lte(E3, t + 10 * S, cook(1))
    assert c_lines(rep) == [c_line(lora_rx.cal_cmd(p1).hex().upper())]
    _, rep = lte(E3, t + 20 * S, cal2(b1, **p1))
    assert c_lines(rep) == [c_line(lora_rx.cal_cmd(p2).hex().upper())] and dev(E3)["cal_want"]["part"] == 2
    lora_rx._devices.clear()                                                 # 수신기를 다시 켬 — 어디까지 갔는지 latest.json 에서 이어 감
    lora_rx._load()
    st = dev(E3)["cal_want"]
    assert st["part"] == 2 and st["parts"][0]["done_ms"] == t + 20 * S and st["parts"][1]["sent_n"] == 1
    _, rep = lte(E3, t + 60 * S, cook(2))
    assert not c_lines(rep) and len(hist(E3)) == 5                           # 간격 안 — 다시 켠 뒤에도 같은 줄을 또 안 씀
    # 확인됐던 첫 명령의 칸이 다른 값으로 돌아감(다른 길로 넣음 · 옛 보고가 늦게 옴) → 첫 명령부터 다시
    _, rep = lte(E3, t + 150 * S, cal2(b1, **dict(p1, c_re_a=0.96)))
    st = dev(E3)["cal_want"]
    assert st["part"] == 1 and st["parts"][0]["done_ms"] is None and c_lines(rep) == [c_line(lora_rx.cal_cmd(p1).hex().upper())]
    assert kinds(E3)[5:] == ["changed", "command_sent"] and hist(E3)[-1]["part"] == 1 and hist(E3)[-1]["part_sent_n"] == 2
    # 둘 다 들어간 보고 하나로 끝 (part_applied 없이 applied)
    lte(E3, t + 160 * S, cal2(b1 | bit(*p2), **p1, **p2))
    assert not has_file(E3) and dev(E3)["cal_done"]["fields"] == f and kinds(E3)[-1] == "applied"
    assert [bool(x["done_ms"]) for x in dev(E3)["cal_done"]["parts"]] == [True, True]
    # 이미 다 그 값이면(보내기 전에 온 보고) 안 보내고 끝 · 둘째만 이미 들어가 있으면 첫 명령만 보냄
    want(E3, t + 300 * S, fields=f)
    _, rep = lte(E3, t + 310 * S, cal2(b1 | bit(*p2), **p1, **p2))
    assert not has_file(E3) and not c_lines(rep) and dev(E3)["cal_done"]["done_ms"] == t + 310 * S and not dev(E3)["cal_done"]["sent_n"]
    assert kinds(E3)[-2:] == ["command_set", "applied"]
    f2 = dict(f, c_re_a=0.96)
    want(E3, t + 400 * S, fields=f2)
    _, rep = lte(E3, t + 410 * S, cal2(b1 | bit(*p2), **p1, **p2))
    st = dev(E3)["cal_want"]
    assert c_lines(rep) == [c_line(lora_rx.cal_cmd(dict(p1, c_re_a=0.96)).hex().upper())] and st["part"] == 1
    assert st["parts"][1]["done_ms"] == t + 410 * S and st["parts"][1]["sent_n"] == 0 and st["parts"][0]["done_ms"] is None
    n0 = len(hist(E3))
    # 취소: 파일을 지우면 보내던 것 정리 + 이력 cancelled (parts 가 붙어 있음)
    os.remove(lora_rx._cal_path(E3))
    _, rep = lte(E3, t + 600 * S, cook(3))
    assert not c_lines(rep) and dev(E3)["cal_want"] is None
    h = hist(E3)[n0:]
    assert [x["kind"] for x in h] == ["cancelled"] and h[0]["reason"] == "removed" and h[0]["sent_n"] == 1 and len(h[0]["parts"]) == 2
    # 차례: 갱신 → 셀 문턱 → 교정 (나눈 명령도 한 대답에 하나)
    want(E3, t + 700 * S, fields=f2)
    os.makedirs(lora_rx.THR_DIR, exist_ok=True)
    with open(lora_rx._thr_path(E3), "w", encoding="utf-8") as fh:
        json.dump({"off_mv": 3000, "on_mv": 3200, "lte_mv": 3000, "set_ms": t}, fh)
    _, rep = lte(E3, t + 710 * S, cook(4))
    assert c_lines(rep) == [c_line("090BB80C800BB8")] and len(c_lines(rep)) == 1
    _, rep = lte(E3, t + 720 * S, cook(5))
    assert len(c_lines(rep)) == 1 and c_lines(rep)[0].startswith("C,0501")
    os.remove(lora_rx._thr_path(E3))
    os.remove(lora_rx._cal_path(E3))
    lte(E3, t + 900 * S, cook(6))


def test_blocked():
    """옛 펌웨어(마지막 교정값 보고가 형식 1): 새 칸이 든 명령은 안 보냄 — cal_want.blocked · 로그 한 줄 · 이력 한 줄. 형식 2 보고가 오면 풀려 나감"""
    t = T0 + 30000 * S
    lte(E4, t, cal1(0))
    assert dev(E4)["cal"]["format"] == 1 and dev(E4)["cal"]["flow_src"] is None
    want(E4, t + 5 * S, fields={"c_re_a": 0.95, "flow_src": 2, "q_start_m3h": None}, who="유섭")
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        for i in range(4):
            _, rep = lte(E4, t + (10 + 150 * i) * S, cook(1 + i))
            assert not c_lines(rep), rep
        _, rep = lte(E4, t + 700 * S, cal1(0))                               # 형식 1 보고가 또 와도 그대로
        _, rep2 = lte(E4, t + 710 * S, cook(9), signed=False)                # HTTPS 길
    assert not c_lines(rep) and not c_lines(rep2) and has_file(E4)
    st = dev(E4)["cal_want"]
    why = st["blocked"]
    assert isinstance(why, str) and "형식 1" in why and "flow_src" in why and "q_start_m3h" in why and "c_re_a" not in why
    assert st["sent_n"] == 0 and st["sent_ms"] is None and st["fields"] == {"c_re_a": 0.95, "q_start_m3h": None, "flow_src": 2}
    said = [x for x in buf.getvalue().splitlines() if "안 보냄" in x]
    assert len(said) == 1 and why in said[0], buf.getvalue()                 # 로그는 한 줄만
    h = hist(E4)
    assert [x["kind"] for x in h] == ["first_report", "command_set", "blocked"] and h[2]["reason"] == why and h[2]["who"] == "유섭"
    assert json.load(open(lora_rx.LATEST, encoding="utf-8"))["devices"][E4]["cal_want"]["blocked"] == why   # 페이지가 읽는 파일에도
    # 페이지 쪽: get_meter 의 cal_want.blocked · cal_file_blocked (수신기와 같은 글)
    g = meter_server.get_meter()["devices"][E4]
    assert g["cal_want"]["blocked"] == why and g["cal_file_blocked"] == why and g["cal"]["format"] == 1
    lora_rx._devices.clear()                                                 # 다시 켜도 로그 · 이력을 또 안 씀
    lora_rx._load()
    with contextlib.redirect_stdout(buf):
        lte(E4, t + 800 * S, cook(10))
    assert len(hist(E4)) == 3 and len([x for x in buf.getvalue().splitlines() if "안 보냄" in x]) == 1
    # 옛 칸만 든 명령 · 보고만 · 기본값으로 는 옛 펌웨어에도 보냄
    want(E5, t, fields=HSC)
    _, rep = lte(E5, t, cal1(0))                                             # 그 보고의 대답에 바로 실림
    assert c_lines(rep) == [c_line(HSC_HEX)] and "blocked" not in dev(E5)["cal_want"]
    for kw, hx in (({"report": True}, "05FF"), ({"reset": True}, "0500")):
        want(E5, t + 1000 * S + len(hx), **kw)
        _, rep = lte(E5, t + 1000 * S, cook(2))
        assert c_lines(rep) == [c_line(hx)] and "blocked" not in dev(E5)["cal_want"]
        lora_rx._devices[E5]["cal_want"] = None
        t += 1000 * S
    os.remove(lora_rx._cal_path(E5))
    # 교정값 보고를 한 번도 못 본 기기는 막지 않음 (보내 봄)
    want(E6, t, fields={"flow_src": 1})
    _, rep = lte(E6, t, cook(1))
    assert c_lines(rep) == [c_line("050D3F800000")] and "blocked" not in dev(E6)["cal_want"]
    os.remove(lora_rx._cal_path(E6))
    # 펌웨어를 올림 → 형식 2 보고 → 풀려서 나감 (그 보고의 대답에 바로)
    t4 = T0 + 32000 * S
    _, rep = lte(E4, t4, cal2(0, zero_pa=0.5, zero_src=3))
    cmd = "05013F733333" + "8C00000000" + "0D40000000"
    assert c_lines(rep) == [c_line(cmd)], rep
    st = dev(E4)["cal_want"]
    assert "blocked" not in st and st["sent_n"] == 1
    g = meter_server.get_meter()["devices"][E4]
    assert g["cal_file_blocked"] is None and "blocked" not in g["cal_want"] and g["cal"]["format"] == 2
    h = hist(E4)
    assert [x["kind"] for x in h[3:]] == ["changed", "command_sent"], kinds(E4)
    assert h[3]["format"] == {"old": 1, "new": 2} and set(h[3]["changes"]) == set(NEW) and h[3]["changes"]["zero_mode"] == {"old": None, "new": 15}
    assert h[3]["pending_set_ms"] == T0 + 30005 * S                          # 그때 걸려 있던 명령
    lte(E4, t4 + 60 * S, cal2(bit("c_re_a", "flow_src"), c_re_a=0.95, flow_src=2, zero_pa=0.5, zero_src=3))
    assert not has_file(E4) and hist(E4)[-1]["kind"] == "applied" and hist(E4)[-1]["sent_n"] == 1
    # 12/17 앞 디코더가 남긴 cal(format 칸 없음)도 형식 1 로 봄
    assert lora_rx._cal_blocked({"fields": {"flow_src": 1}}, {"c_re_a": 0.97, "has": 0}) and not lora_rx._cal_blocked({"fields": {"flow_src": 1}}, None)
    assert not lora_rx._cal_blocked({"fields": HSC}, {"format": 1}) and not lora_rx._cal_blocked({"report": True}, {"format": 1, "has": 0})


def test_page_tool():
    """페이지 도구 set_cal: 새 칸 · reset_fields · 나뉨 알림 · 막힘 알림 — 수신기가 그대로 읽음"""
    ms = meter_server
    t = T0 + 40000 * S
    import inspect
    assert list(inspect.signature(ms.set_cal).parameters) == [
        "dev_eui", "c_re_a", "c_re_b", "c_re_min", "visc_upas", "visc_s_k", "molar_gmol", "sdp_c_re_a", "sdp_c_re_b", "sdp_c_re_min",
        "q_start_m3h", "flow_src", "zero_mode", "reset_fields", "report", "reset", "cancel", "who", "why"]
    r = ms.set_cal(E1.upper(), q_start_m3h=0.2, flow_src=2.0, zero_mode=13, who="유섭", why="문턱")
    assert r["ok"] and r["want"]["fields"] == {"q_start_m3h": 0.2, "flow_src": 2, "zero_mode": 13} and "blocked" not in r and "parts" not in r
    assert type(r["want"]["fields"]["flow_src"]) is int and lora_rx._cal_want(E1, dev(E1)["cal"]) == r["want"]
    assert lora_rx.cal_cmd(lora_rx._cal_want(E1, dev(E1)["cal"])["fields"]).hex().upper() == "050C3E4CCCCD" + "0D40000000" + "0E41500000"
    g = ms.get_meter()["devices"][E1]
    assert g["cal_file"] == r["want"] and g["cal_file_blocked"] is None and g["cal"]["zero_pa"] == 1.0 and g["cal"]["zero_src"] == 4
    # 칸만 기본값으로
    r = ms.set_cal(E1, reset_fields=["q_start_m3h", "sdp_c_re_min"])
    assert r["ok"] and r["want"]["fields"] == {"sdp_c_re_min": None, "q_start_m3h": None}
    assert lora_rx.cal_cmd(lora_rx._cal_want(E1, dev(E1)["cal"])["fields"]).hex().upper() == "058B00000000" + "8C00000000"
    r = ms.set_cal(E1, c_re_a=0.95, reset_fields=["flow_src"])
    assert r["ok"] and r["want"]["fields"] == {"c_re_a": 0.95, "flow_src": None}
    # 6칸 넘으면 나뉜다고 알려 줌 (명령마다 칸 이름)
    r = ms.set_cal(E1, **HSC, visc_upas=18.0, **SDP, flow_src=1)
    assert r["ok"] and r["parts"] == [list(HSC) + ["visc_upas"], list(SDP) + ["flow_src"]]
    assert [list(p) for p in lora_rx.cal_parts(lora_rx._cal_want(E1, dev(E1)["cal"])["fields"])] == r["parts"]
    keep = ms._cal_file(E1)
    # 틀린 것은 안 적음 (앞서 적은 파일 그대로)
    for kw in ({"flow_src": 3}, {"flow_src": 1.5}, {"zero_mode": 16}, {"zero_mode": -1}, {"q_start_m3h": 1.5}, {"q_start_m3h": -0.1}, {"sdp_c_re_min": 70000},
               {"sdp_c_re_a": 1.3}, {"sdp_c_re_b": 300.0}, {"reset_fields": ["throat_mm"]}, {"reset_fields": ["nope"]}, {"reset_fields": "flow_src"},
               {"reset_fields": [5]}, {"flow_src": 1, "reset_fields": ["flow_src"]}, {"reset_fields": ["flow_src"], "report": True},
               {"reset_fields": ["q_start_m3h"], "reset": True}, {"reset_fields": []}, {"zero_mode": True}):
        e = ms.set_cal(E1, **kw)
        assert e["ok"] is False and e["error"] and "want" not in e, (kw, e)
        assert ms._cal_file(E1) == keep
    assert "SDP810" in ms.set_cal(E1, sdp_c_re_b=300.0)["error"] and "정수" in ms.set_cal(E1, flow_src=1.5)["error"]
    assert ms.set_cal(E1, cancel=True) == {"ok": True, "want": None}
    # 옛 펌웨어 기기: 적어는 두되 막힌다고 알려 줌 (수신기와 같은 글) · 옛 칸만이면 안 막힘
    lte(E5, t, cal1(0))
    r = ms.set_cal(E5, flow_src=2, c_re_a=0.95)
    assert r["ok"] and r["blocked"] == lora_rx._cal_blocked(lora_rx._cal_want(E5, dev(E5)["cal"]), dev(E5)["cal"]) and "flow_src" in r["blocked"]
    g = ms.get_meter()["devices"][E5]
    assert g["cal_file_blocked"] == r["blocked"] and g["cal_file"] == r["want"]       # 수신기가 아직 안 본 파일
    _, rep = lte(E5, t + 10 * S, cook(50))
    assert not c_lines(rep) and ms.get_meter()["devices"][E5]["cal_want"]["blocked"] == r["blocked"]
    r = ms.set_cal(E5, c_re_a=0.95)
    assert r["ok"] and "blocked" not in r and ms.get_meter()["devices"][E5]["cal_file_blocked"] is None
    assert ms.set_cal(E5, cancel=True)["ok"] and ms.get_meter()["devices"][E5]["cal_file_blocked"] is None
    _, rep = lte(E5, t + 400 * S, cook(51), signed=False)                    # 취소 → 서명 없는 길의 보고에서도 막힌 표시를 걷음
    assert dev(E5)["cal_want"] is None


def main():
    steps = []
    try:
        for label, fn in (("명령 바이트 · C 줄 — proto_A 의 예 · 명령 나누기", test_cmd_bytes),
                          ("범위 검사 — 새 칸 · 정수만 · 깎기 전 값 · SDP810 식 · 페이지 쪽과 같은 답(마구잡이 4000번)", test_valid_new),
                          ("바꿀 것 파일 — 새 칸 · null · 12칸", test_want_file),
                          ("새 칸 명령 → 깎인 값으로 '들어감' · null 은 '넣은 칸'에서 빠지면 끝", test_single_new),
                          ("영점만 달라진 보고는 이력에 안 적음", test_zero_drift_not_logged),
                          ("6칸 넘는 명령: 둘로 나눠 앞 것이 확인된 뒤 다음 것 · 이력", test_split),
                          ("나눈 명령: 다시 켬 · 다시 어긋남 · 이미 그 값 · 취소 · 차례", test_split_edge),
                          ("옛 펌웨어(형식 1)엔 새 칸을 안 보냄 — blocked · 로그 한 줄 · 풀림", test_blocked),
                          ("페이지 도구 set_cal — 새 칸 · reset_fields · parts · blocked", test_page_tool)):
            fn()
            steps.append(label)
            print("통과:", label, flush=True)
        assert REPO_TOKEN_WAS or not os.path.exists(REPO_TOKEN), "저장소에 lte_token.txt 가 생김"
    finally:
        shutil.rmtree(TMP, ignore_errors=True)
    print(f"모두 통과 ({len(steps)}묶음)")


if __name__ == "__main__":
    main()
