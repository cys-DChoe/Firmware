#!/usr/bin/env python3
"""교정 명령 (12/17, 설정 명령 05 · 포트 4 교정값 보고) 수신기 쪽 시험 — lora_rx.py 의 lora/cmd/<DevEUI>.cal.json → 서명된 LTE(UDP) 대답
"C,05…" 줄, 계량기가 포트 4 로 같은 값을 알리면 파일을 지우고 끝. 페이지 쪽 claude-page/meter_server.py set_cal 도 같이 봄
(mcp 패키지는 가짜로 대신함 — 도구 함수만 부름).

    python3 bench/server/test_cal.py          # 그냥 돌리면 됨 (pytest 없이, assert 만)

교정 이력 (12/17, lora/cal-history.jsonl — test_history_*): 명령 적음 · 보냄 · 들어감 · 취소 · 값 바뀜 · 처음 본 값이 한 줄씩 보태지는지,
같은 값을 다시 알리면 아무 줄도 안 쓰는지, who · why 가 없는 옛 파일도 받는지, 페이지 도구 get_cal_history · get_meter 의 cal_history.

test_thr.py 처럼 lora_rx.py · ota_srv.py · report_decode.py 를 임시 폴더로 복사해 거기서 불러옴. 기록도 임시 폴더에만 씀.
"""
import importlib.util
import json
import os
import shutil
import struct
import sys
import tempfile
import time
import types

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", ".."))
TMP = tempfile.mkdtemp(prefix="cal_test_")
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
    """meter_server.py 가 부르는 mcp 패키지 자리 (이 시험은 도구 함수를 바로 부름 — 진짜 패키지가 깔려 있어도 안 씀)"""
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

EUI = "8992a03278a79d8b"
T0 = int(time.mktime((2026, 12, 17, 18, 0, 0, 0, 0, -1)) * 1000)
S = 1000
START = T0 // 1000
DEF = lora_rx.CAL_DEF[:8]                # 옛 8칸 (형식 1 보고) — 12/17 새 6칸은 test_cal14.py
ABR = {"c_re_a": 0.95, "c_re_b": -150.0, "c_re_min": 1800.0}
ABR_HEX = "05013F73333302C31600000344E10000"
SIX = dict(ABR, visc_upas=18.133, visc_s_k=110.4, molar_gmol=28.965)


def cook(eseq):
    return (9, struct.pack(">BBHIIII", 1, 1, eseq, START - 600, 300, 1000, 1000).hex())


def cal_up(has=0, **over):
    """포트 4 교정값 보고 (34 B): 넣은 칸 표시 has + 값 8개 (안 준 칸은 펌웨어 기본값)"""
    v = [over.get(n, d) for n, d in zip(report_decode.CAL_NAMES, DEF)]
    return (4, struct.pack(">BB8f", 1, has, *v).hex())


def lte(now_ms, *lines, signed=True):
    return lora_rx.handle_lte("\n".join(f"{EUI},{p},{h}" for p, h in lines) + "\n", now_ms=now_ms, signed=signed)


def want_file(set_ms=T0, **w):
    os.makedirs(lora_rx.THR_DIR, exist_ok=True)
    with open(lora_rx._cal_path(EUI), "w", encoding="utf-8") as f:
        json.dump(dict(w, set_ms=set_ms), f)


def has_file():
    return os.path.exists(lora_rx._cal_path(EUI))


def dev():
    return lora_rx._devices[EUI]


def c_lines(replies):
    return [r for r in replies if r.startswith("C,")]


def c_line(hx):
    return "C,%s,%04X" % (hx, ota_srv.crc16(bytes.fromhex(hx)))


def test_cmd():
    c = lora_rx.cal_cmd
    assert c(ABR).hex().upper() == ABR_HEX
    assert c(dict(reversed(list(ABR.items())))).hex().upper() == ABR_HEX          # 칸 차례는 늘 CAL_NAMES
    six = c(SIX)
    assert len(six) == 31 and six.hex().upper() == ABR_HEX + "".join(
        "%02X" % k + struct.pack(">f", SIX[n]).hex().upper() for k, n in ((6, "visc_upas"), (7, "visc_s_k"), (8, "molar_gmol")))
    assert c(report=True).hex() == "05ff" and c(reset=True).hex() == "0500"


def test_valid():
    v = lora_rx.cal_valid
    assert v(ABR) and v(SIX) and v({"visc_upas": 18.133}) and v({"c_re_a": 0}) and v({"c_re_a": 0.0, "c_re_b": 4000})   # a 0 = C(Re) 끔
    assert not v({"c_re_a": 1.3}) and not v({"c_re_a": 0.4}) and not v({"visc_upas": 50}) and not v({"molar_gmol": 1.0})
    assert not v({"c_re_b": 6000}) and not v({"c_re_min": 50}) and not v({"visc_s_k": 700})
    assert not v(dict(ABR, c_re_b=-1000.0))                                  # Re 최소에서 C = 0.394
    assert not v({"c_re_a": 1.1, "c_re_b": 0.0})                             # 큰 Re 에서 C = 1.1
    assert not v({"c_re_a": 1.0, "c_re_b": 200.0, "c_re_min": 1800.0})       # Re 최소에서 C = 1.111
    assert not v({"throat_mm": 5.0}) and not v({"foo": 1.0}) and not v(dict(ABR, inlet_mm=16.0))   # 못 바꾸는 칸 · 모르는 칸
    assert not v({}) and not v(None) and not v([1, 2]) and not v(dict(SIX, throat_mm=4.0))        # 빈 것 · 7칸
    for bad in ("0.95", True, float("nan"), float("inf"), 1e39):
        assert not v({"c_re_a": bad}), bad
    assert v({"c_re_a": None})                                               # 12/17: None = 그 칸만 기본값으로 (자세한 것은 test_cal14.py)
    # 지금 값 위에 얹어 봄: b 만 −1000 → 기본 Re 최소 1725 에선 C 0.40, 계량기가 Re 최소 10000 을 쓰면 0.88
    assert not v({"c_re_b": -1000.0}) and not v({"c_re_b": -1000.0}, {"c_re_min": "x"})
    assert v({"c_re_b": -1000.0}, dict(zip(report_decode.CAL_NAMES, DEF), c_re_min=10000.0))
    assert not v({"c_re_min": 300.0}) and v({"c_re_min": 300.0}, dict(zip(report_decode.CAL_NAMES, DEF), c_re_a=0.0))
    # 페이지 쪽 검사(meter_server._cal_check)도 같은 답
    cur = dict(zip(report_decode.CAL_NAMES, DEF), c_re_min=10000.0)
    for f in (ABR, SIX, {"c_re_a": 0}, {"c_re_a": 1.3}, {"visc_upas": 50}, dict(ABR, c_re_b=-1000.0), {"c_re_a": 1.1, "c_re_b": 0.0},
              {"throat_mm": 5.0}, {"foo": 1.0}, {}, {"c_re_a": float("nan")}, {"c_re_a": True}, {"c_re_a": 1e39}, {"c_re_b": -1000.0},
              {"c_re_a": 0.5}, {"c_re_a": 1.2, "c_re_b": -5000.0, "c_re_min": 100000.0}, {"c_re_min": 100}, {"molar_gmol": 100}):
        for c in (None, cur):
            assert (meter_server._cal_check(f, c) is None) == v(f, c), (f, c, meter_server._cal_check(f, c))


def test_bad_file():
    w = lambda: lora_rx._cal_want(EUI)
    assert w() is None                                                       # 파일 없음
    want_file(fields=ABR)
    assert w() == {"fields": ABR, "set_ms": T0}
    want_file(fields={"c_re_min": 1800, "c_re_a": 0.95, "c_re_b": -150})
    assert w() == {"fields": ABR, "set_ms": T0} and list(w()["fields"]) == list(ABR)   # 줄 세움 · 정수도 받음
    want_file(report=True)
    assert w() == {"report": True, "set_ms": T0}
    want_file(reset=True, report=False)
    assert w() == {"reset": True, "set_ms": T0}
    for bad in ({"fields": {"c_re_a": 1.3}}, {"fields": {}}, {"fields": {"throat_mm": 4.0}}, {"fields": dict(SIX, inlet_mm=16.0)},
                {"fields": [0.95]}, {"fields": ABR, "report": True}, {"report": True, "reset": True}, {"report": 1}, {"reset": "yes"}, {}):
        want_file(**bad)
        assert w() is None, bad
    with open(lora_rx._cal_path(EUI), "w", encoding="utf-8") as f:
        f.write('{"fields": {"c_re_a": NaN}, "set_ms": 1}')
    assert w() is None
    with open(lora_rx._cal_path(EUI), "w", encoding="utf-8") as f:
        f.write("[1, 2")
    assert w() is None
    os.remove(lora_rx._cal_path(EUI))


def test_send_and_confirm():
    n, rep = lte(T0, cook(1))
    assert n == 1 and not c_lines(rep), rep                                 # 보낼 것 없음
    want_file(fields=ABR)
    _, rep = lte(T0 + 30 * S, cook(2), signed=False)
    assert not c_lines(rep) and not dev().get("cal_want"), "HTTPS 길(서명 없음)엔 안 실음"
    _, rep = lte(T0 + 60 * S, cook(3))
    cl = c_lines(rep)
    assert cl == [c_line(ABR_HEX)] and rep[0] == cl[0], rep
    assert dev()["cal_want"] == {"fields": ABR, "set_ms": T0, "sent_n": 1, "sent_ms": T0 + 60 * S}
    _, rep = lte(T0 + 120 * S, cook(4))
    assert not c_lines(rep), "2분 안엔 다시 안 실음"
    # 계량기가 기본값(옛 값)을 알림 → 아직 안 들어감, 다시 보냄
    n, rep = lte(T0 + 190 * S, cal_up(0))
    assert n == 1 and dev()["cal"]["has"] == 0 and has_file()
    assert c_lines(rep) == cl and dev()["cal_want"]["sent_n"] == 2, rep
    # 값은 같은데 '넣은 칸' 표시가 빠짐 · 값이 float32 한 칸 다름 → 아직
    lte(T0 + 200 * S, cal_up(0b011, **ABR))
    assert has_file() and dev()["cal_want"]["sent_n"] == 2
    lte(T0 + 210 * S, cal_up(0b111, **dict(ABR, c_re_a=0.9500001)))
    assert has_file() and not dev().get("cal_done")
    # 같은 값을 알림 (0.95 는 float32 로 0.949999988… — 4 바이트로 견줌) → 파일 지움 · 끝
    _, rep = lte(T0 + 250 * S, cal_up(0b111, **ABR))
    d = dev()
    assert not has_file() and not c_lines(rep)
    assert d["cal"]["c_re_a"] != 0.95 and d["cal"]["set_fields"] == ["c_re_a", "c_re_b", "c_re_min"]
    assert d["cal_want"] is None and d["cal_done"] == {"fields": ABR, "set_ms": T0, "done_ms": T0 + 250 * S, "sent_n": 2}
    _, rep = lte(T0 + 600 * S, cook(5))
    assert not c_lines(rep)
    # 이미 그 값이면 보내기 전에 온 보고로도 끝 · 새로 적은 것(set_ms 다름)은 다시 1번째부터
    want_file(set_ms=T0 + 700 * S, fields={"visc_upas": 18.133})
    _, rep = lte(T0 + 700 * S, cook(6))
    assert c_lines(rep) == [c_line("0506" + struct.pack(">f", 18.133).hex().upper())] and dev()["cal_want"]["sent_n"] == 1
    want_file(set_ms=T0 + 710 * S, fields={"visc_upas": 18.133})
    _, rep = lte(T0 + 720 * S, cook(7))
    assert c_lines(rep) and dev()["cal_want"] == {"fields": {"visc_upas": 18.133}, "set_ms": T0 + 710 * S, "sent_n": 1, "sent_ms": T0 + 720 * S}
    lte(T0 + 780 * S, cal_up(0b100111, visc_upas=18.133, **ABR))
    assert not has_file() and dev()["cal_done"]["fields"] == {"visc_upas": 18.133} and dev()["cal_done"]["sent_n"] == 1


def test_priority():
    t = T0 + 2000 * S
    want_file(set_ms=t, fields=SIX)
    os.makedirs(lora_rx.THR_DIR, exist_ok=True)
    with open(lora_rx._thr_path(EUI), "w", encoding="utf-8") as f:
        json.dump({"off_mv": 3000, "on_mv": 3200, "lte_mv": 3000, "set_ms": t}, f)
    real = lora_rx._ota_offer_line
    lora_rx._ota_offer_line = lambda eui, now_ms: "C,OTA"                    # 갱신 알림이 있는 척
    try:
        _, rep = lte(t, cook(10))
    finally:
        lora_rx._ota_offer_line = real
    assert c_lines(rep) == ["C,OTA"] and not dev().get("batt_thr_want") and not dev().get("cal_want"), rep   # 갱신이 먼저 — 한 번에 하나
    _, rep = lte(t + 60 * S, cook(11))
    assert c_lines(rep) == [c_line("090BB80C800BB8")] and not dev().get("cal_want"), rep                     # 다음은 셀 문턱
    _, rep = lte(t + 120 * S, cook(12))                                      # 문턱은 2분 쉼 → 교정 차례
    assert c_lines(rep) == [c_line(lora_rx.cal_cmd(SIX).hex().upper())] and dev()["cal_want"]["sent_n"] == 1, rep
    _, rep = lte(t + 180 * S, cook(13))
    assert c_lines(rep) == [c_line("090BB80C800BB8")] and dev()["batt_thr_want"]["sent_n"] == 2, rep
    os.remove(lora_rx._thr_path(EUI))
    lte(t + 240 * S, cal_up(0b11100111, **SIX))
    assert not has_file() and dev()["cal_done"]["fields"] == SIX and dev()["cal_done"]["sent_n"] == 1
    assert dev()["batt_thr_want"] is None                                    # 문턱 파일을 지웠으니 그쪽도 정리됨


def test_report_and_reset():
    t = T0 + 4000 * S
    want_file(set_ms=t, report=True)
    _, rep = lte(t, cal_up(0b11100111, **SIX))                               # 아직 안 보냄 → 하루 한 번 보고로는 안 끝남
    assert has_file() and c_lines(rep) == [c_line("05FF")] and dev()["cal_want"]["sent_n"] == 1, rep
    _, rep = lte(t + 60 * S, cook(20))
    assert has_file() and not c_lines(rep)
    _, rep = lte(t + 70 * S, cal_up(0b11100111, **SIX))
    assert not has_file() and dev()["cal_want"] is None and not c_lines(rep)
    assert dev()["cal_done"] == {"report": True, "set_ms": t, "done_ms": t + 70 * S, "sent_n": 1}
    # 모두 기본값으로
    t += 1000 * S
    want_file(set_ms=t, reset=True)
    _, rep = lte(t, cook(21))
    assert c_lines(rep) == [c_line("0500")], rep
    lte(t + 60 * S, cal_up(0b11100111, **SIX))
    assert has_file() and dev()["cal_want"]["sent_n"] == 1
    _, rep = lte(t + 130 * S, cal_up(0b100000, visc_upas=18.133))
    assert has_file() and c_lines(rep) == [c_line("0500")] and dev()["cal_want"]["sent_n"] == 2
    lte(t + 190 * S, cal_up(0))
    assert not has_file() and dev()["cal_done"] == {"reset": True, "set_ms": t, "done_ms": t + 190 * S, "sent_n": 2}
    assert dev()["cal"]["set_fields"] == [] and dev()["cal_want"] is None


def test_cancel():
    t = T0 + 8000 * S
    done = dict(dev()["cal_done"])
    want_file(set_ms=t, fields=ABR)
    _, rep = lte(t, cook(30))
    assert c_lines(rep) and dev()["cal_want"]["sent_n"] == 1
    os.remove(lora_rx._cal_path(EUI))                                        # 페이지에서 취소 → 다음 보고 때 보내던 것 지움
    _, rep = lte(t + 200 * S, cook(31))
    assert not c_lines(rep) and dev()["cal_want"] is None and dev()["cal_done"] == done
    want_file(set_ms=t + 300 * S, fields=ABR)
    lte(t + 300 * S, cook(32))
    assert dev()["cal_want"]["sent_n"] == 1
    os.remove(lora_rx._cal_path(EUI))                                        # 취소한 뒤 계량기가 그 값을 알려도 '끝'으로 안 적음
    _, rep = lte(t + 360 * S, cal_up(0b111, **ABR))
    assert dev()["cal_want"] is None and dev()["cal_done"] == done and not c_lines(rep)
    assert dev()["cal"]["set_fields"] == ["c_re_a", "c_re_b", "c_re_min"]
    # 지금 값(a 0.95 · b −150 · Re 최소 1800) 위에선 말이 안 되는 파일 → 안 보냄
    want_file(set_ms=t + 400 * S, fields={"c_re_b": 300.0})                  # C = 0.95 + 300/1800 = 1.117
    _, rep = lte(t + 600 * S, cook(33))
    assert not c_lines(rep) and not dev().get("cal_want")
    os.remove(lora_rx._cal_path(EUI))


def test_saved():
    with open(lora_rx.LATEST, encoding="utf-8") as f:
        d = json.load(f)["devices"][EUI]
    assert d["cal"]["has"] == 7 and d["cal_done"]["reset"] is True and d["cal_want"] is None


def test_page_tool():
    ms = meter_server
    assert "sdp810_pa" in ms.LIVE_KEYS and ms.CAL_NAMES == tuple(report_decode.CAL_NAMES)
    assert (ms.CAL_SET, ms.CAL_DEF, ms.CAL_LO, ms.CAL_HI) == (lora_rx.CAL_SET, lora_rx.CAL_DEF, lora_rx.CAL_LO, lora_rx.CAL_HI)
    assert ms.CMD_DIR == lora_rx.THR_DIR
    r = ms.set_cal(EUI.upper(), c_re_a=0.96, c_re_b=-150, c_re_min=1800)
    assert r["ok"] and r["want"]["fields"] == {"c_re_a": 0.96, "c_re_b": -150.0, "c_re_min": 1800.0} and isinstance(r["want"]["set_ms"], int)
    assert lora_rx._cal_want(EUI, dev()["cal"]) == r["want"]                 # 수신기가 그대로 읽음
    g = ms.get_meter()["devices"][EUI]
    assert g["cal_file"] == r["want"] and g["cal"]["has"] == 7 and g["cal_done"]["reset"] is True and g["cal_want"] is None
    assert not [x for x in os.listdir(ms.CMD_DIR) if x.endswith(".tmp")]
    # 틀린 것은 안 적음 (앞서 적은 파일 그대로)
    for kw in ({"c_re_a": 1.3}, {"c_re_b": 300.0}, {"visc_upas": 50.0}, {}, {"c_re_a": 0.96, "report": True}, {"report": True, "reset": True},
               {"c_re_a": float("nan")}, {"c_re_a": True}):
        e = ms.set_cal(EUI, **kw)
        assert e["ok"] is False and e["error"] and "want" not in e, (kw, e)
        assert ms._cal_file(EUI) == r["want"]
    assert "1.1" in ms.set_cal(EUI, c_re_b=300.0)["error"]                   # 계량기의 지금 값(a 0.95 · Re 최소 1800) 위에 얹어 봄
    assert ms.set_cal("xyz", c_re_a=0.96)["ok"] is False
    r = ms.set_cal(EUI, report=True)
    assert r["ok"] and set(r["want"]) == {"report", "set_ms"} and lora_rx._cal_want(EUI)["report"] is True
    r = ms.set_cal(EUI, reset=True)
    assert r["ok"] and set(r["want"]) == {"reset", "set_ms"} and lora_rx._cal_want(EUI)["reset"] is True
    assert ms.set_cal(EUI, cancel=True) == {"ok": True, "want": None} and not has_file()
    assert ms.set_cal(EUI, cancel=True)["ok"] and ms.get_meter()["devices"][EUI]["cal_file"] is None
    # 셀 문턱 파일(<DevEUI>.json)과 안 섞임
    assert ms.set_batt_thr(EUI, 3000, 3200, 3000)["ok"] and ms.set_cal(EUI, visc_upas=18.133)["ok"]
    assert ms._thr_file(EUI)["off_mv"] == 3000 and ms._cal_file(EUI)["fields"] == {"visc_upas": 18.133}
    assert ms.set_cal(EUI, cancel=True)["ok"] and ms._thr_file(EUI)["off_mv"] == 3000
    assert ms.set_batt_thr(EUI, cancel=True)["ok"]


EH = "70b3d57ed00c0001"     # 교정 이력 시험 기기
EH2 = "70b3d57ed00c0002"
EH3 = "70b3d57ed00c0003"
F32 = lambda x: struct.unpack(">f", struct.pack(">f", x))[0]


def lte_e(eui, now_ms, *lines, signed=True):
    return lora_rx.handle_lte("\n".join(f"{eui},{p},{h}" for p, h in lines) + "\n", now_ms=now_ms, signed=signed)


def want_e(eui, set_ms, **w):
    os.makedirs(lora_rx.THR_DIR, exist_ok=True)
    with open(lora_rx._cal_path(eui), "w", encoding="utf-8") as f:
        json.dump(dict(w, set_ms=set_ms), f, ensure_ascii=False)


def strict_json(line):
    def no(c):
        raise ValueError("엄격한 JSON 이 아님: " + c)
    return json.loads(line, parse_constant=no)


def hist(eui=None):
    """이력 파일의 줄들 (엄격한 JSON 으로 읽음 · 줄 모양도 봄)"""
    try:
        raw = open(lora_rx.CAL_HIST, "rb").read()
    except FileNotFoundError:
        return []
    assert raw.endswith(b"\n") and b"\n\n" not in raw and b"\r" not in raw
    out = [strict_json(x) for x in raw.decode("utf-8").split("\n")[:-1]]
    for d in out:
        assert list(d)[:5] == ["ms", "time", "eui", "name", "kind"], d
        assert d["time"] == time.strftime("%Y-%m-%d %H:%M:%S %z", time.localtime(d["ms"] / 1000)) and isinstance(d["ms"], int)
    return [d for d in out if eui is None or d["eui"] == eui]


def body(d):
    """줄에서 머리 칸(시각 · 기기)을 뺀 것"""
    return {k: v for k, v in d.items() if k not in ("ms", "time", "eui", "name")}


def test_history_flow():
    """명령 하나의 한살이: 처음 본 값 → 적음 → 보냄(2번) → 들어감. 같은 값을 다시 알리면 아무 줄도 안 씀"""
    t = T0 + 100000 * S
    assert hist(EH) == []
    lte_e(EH, t, cal_up(0))                                                  # 이 기기 교정값을 처음 봄 (기본값)
    h = hist(EH)
    assert len(h) == 1 and h[0]["ms"] == t and h[0]["name"] == EH
    assert body(h[0]) == {"kind": "first_report", "values": {n: F32(d) for n, d in zip(report_decode.CAL_NAMES, DEF)}, "set_fields": [], "via": "lte"}
    lte_e(EH, t + 10 * S, cal_up(0))                                         # 같은 값을 또 알림 (UDP)
    lte_e(EH, t + 20 * S, cal_up(0), signed=False)                           # 같은 보고가 HTTPS 길로도
    lora_rx.handle_event("up", {"deviceInfo": {"devEui": EH, "deviceName": EH}, "fPort": 4, "fCnt": 1,
                                "data": __import__("base64").b64encode(bytes.fromhex(cal_up(0)[1])).decode()}, now_ms=t + 30 * S)   # LoRa 로도
    assert len(hist(EH)) == 1, "같은 값이면 아무 줄도 안 씀"
    # 명령을 적음 (누가 · 왜) → 다음 UDP 대답에 실림
    cmd = dict(fields=ABR, set_ms=t + 60 * S, who="최유섭", why="벤투리 재교정 — 12/17 비교 시험")
    want_e(EH, cmd.pop("set_ms"), **cmd)
    cmd["set_ms"] = t + 60 * S
    _, rep = lte_e(EH, t + 70 * S, cook(1))
    assert c_lines(rep) == [c_line(ABR_HEX)]
    h = hist(EH)
    assert [d["kind"] for d in h] == ["first_report", "command_set", "command_sent"]
    assert body(h[1]) == dict(cmd, kind="command_set") and h[1]["ms"] == t + 70 * S
    assert body(h[2]) == dict(cmd, kind="command_sent", sent_n=1, path="udp", cmd=ABR_HEX)
    assert list(h[1])[5:] == ["fields", "set_ms", "who", "why"]
    assert lora_rx._devices[EH]["cal_want"]["who"] == "최유섭"               # 기기 칸에도 (페이지가 봄)
    lte_e(EH, t + 100 * S, cook(2))                                          # 2분 안 — 안 실음 → 줄도 없음
    lte_e(EH, t + 110 * S, cook(3), signed=False)                            # HTTPS 길 — 안 실음
    assert len(hist(EH)) == 3
    lte_e(EH, t + 200 * S, cook(4))
    h = hist(EH)
    assert len(h) == 4 and body(h[3]) == dict(cmd, kind="command_sent", sent_n=2, path="udp", cmd=ABR_HEX)
    # 계량기가 같은 값을 알림 → 들어감 (칸마다 옛 값 → 새 값)
    lte_e(EH, t + 260 * S, cal_up(0b111, **ABR))
    h = hist(EH)
    assert len(h) == 5 and h[4]["ms"] == t + 260 * S
    assert body(h[4]) == dict(cmd, kind="applied", via="lte", sent_n=2,
                              changes={n: {"old": F32(DEF[k]), "new": F32(ABR[n])} for k, n in enumerate(("c_re_a", "c_re_b", "c_re_min"))},
                              set_fields={"old": [], "new": ["c_re_a", "c_re_b", "c_re_min"]})
    assert lora_rx._devices[EH]["cal_done"]["who"] == "최유섭" and lora_rx._devices[EH]["cal_done"]["why"].startswith("벤투리")
    assert not os.path.exists(lora_rx._cal_path(EH))
    for k in range(3):                                                       # 들어간 뒤: 다시 알려도 · 보고가 이어져도 조용함 (취소 줄도 없음)
        lte_e(EH, t + (300 + 10 * k) * S, cal_up(0b111, **ABR), cook(10 + k))
    assert len(hist(EH)) == 5


def test_history_changed():
    """명령 없이 계량기 값이 바뀜(다른 길로 넣음 · 플래시 지움) → changed. float32 로 같은 값이면 안 씀"""
    t = T0 + 110000 * S
    n0 = len(hist(EH))
    lte_e(EH, t, cal_up(0b100111, visc_upas=18.133, **ABR))
    h = hist(EH)
    assert len(h) == n0 + 1 and body(h[-1]) == {
        "kind": "changed", "changes": {"visc_upas": {"old": F32(13.18), "new": F32(18.133)}},
        "set_fields": {"old": ["c_re_a", "c_re_b", "c_re_min"], "new": ["c_re_a", "c_re_b", "c_re_min", "visc_upas"]}, "via": "lte"}
    lte_e(EH, t + 60 * S, cal_up(0b100111, visc_upas=18.133000001, **ABR))   # float32 로는 같은 값
    assert len(hist(EH)) == n0 + 1
    lte_e(EH, t + 120 * S, cal_up(0b111, visc_upas=18.133, **ABR))           # 값은 그대로 · '넣은 칸' 표시만 바뀜 → 그것만 적음
    h = hist(EH)
    assert len(h) == n0 + 2 and body(h[-1]) == {"kind": "changed", "changes": {}, "via": "lte", "set_fields": {
        "old": ["c_re_a", "c_re_b", "c_re_min", "visc_upas"], "new": ["c_re_a", "c_re_b", "c_re_min"]}}
    # 명령이 걸려 있는데 다른 값이 옴 → changed + 걸려 있던 명령의 set_ms
    want_e(EH, t + 200 * S, fields={"molar_gmol": 28.0})
    lte_e(EH, t + 210 * S, cook(20), signed=False)                           # HTTPS 길 — 줄은 안 실어도 '적음'은 남김
    assert [d["kind"] for d in hist(EH)[n0 + 2:]] == ["command_set"] and hist(EH)[-1]["who"] == "" and hist(EH)[-1]["why"] == ""
    lte_e(EH, t + 220 * S, cal_up(0b111, **dict(ABR, visc_upas=13.18)))
    h = hist(EH)
    assert [d["kind"] for d in h[n0 + 2:]] == ["command_set", "changed", "command_sent"]   # 그 보고의 대답에 명령이 처음 실림
    assert body(h[-2]) == {"kind": "changed", "changes": {"visc_upas": {"old": F32(18.133), "new": F32(13.18)}}, "via": "lte",
                           "pending_set_ms": t + 200 * S}
    lte_e(EH, t + 400 * S, cal_up(0b10000111, molar_gmol=28.0, **ABR))
    h = hist(EH)
    assert h[-1]["kind"] == "applied" and h[-1]["changes"] == {"molar_gmol": {"old": F32(27.228), "new": 28.0}} and h[-1]["sent_n"] == 1
    assert h[-1]["who"] == "" and h[-1]["why"] == "" and "fields" in h[-1]   # who · why 없는 옛 파일도 그대로 (빈 글)
    # 명령에 넣은 칸이 이미 그 값이었으면: 값이 같아도 그 칸은 적음 (old = new)
    want_e(EH, t + 500 * S, fields={"molar_gmol": 28.0}, who=5, why=["x"])   # 글이 아닌 who · why 는 없는 것으로
    lte_e(EH, t + 510 * S, cal_up(0b10000111, molar_gmol=28.0, **ABR))
    h = hist(EH)
    assert [d["kind"] for d in h[-2:]] == ["command_set", "applied"] and h[-1]["changes"] == {"molar_gmol": {"old": 28.0, "new": 28.0}}
    assert h[-1]["sent_n"] is None and h[-2]["who"] == "" and "set_fields" not in h[-1]


def test_history_cancel():
    """들어가기 전에 없어짐: 지움(removed) · 다른 명령으로 바뀜(replaced) · 틀린 파일이 됨(invalid)"""
    t = T0 + 120000 * S
    n0 = len(hist(EH))
    want_e(EH, t, reset=True, who="a", why="b")
    _, rep = lte_e(EH, t, cook(30))
    assert c_lines(rep) == [c_line("0500")]
    os.remove(lora_rx._cal_path(EH))
    lte_e(EH, t + 60 * S, cook(31), signed=False)                            # HTTPS 길로 온 보고에서도 취소를 알아챔
    h = hist(EH)[n0:]
    assert [d["kind"] for d in h] == ["command_set", "command_sent", "cancelled"]
    assert body(h[0]) == {"kind": "command_set", "reset": True, "set_ms": t, "who": "a", "why": "b"}
    assert body(h[2]) == {"kind": "cancelled", "reason": "removed", "sent_n": 1, "reset": True, "set_ms": t, "who": "a", "why": "b"}
    lte_e(EH, t + 120 * S, cook(32))
    assert len(hist(EH)) == n0 + 3                                           # 한 번만 적음
    # 바뀜: A 를 적고(안 보냄 — HTTPS) B 로 다시 적음
    want_e(EH, t + 200 * S, fields={"visc_upas": 15.0}, who="a")
    lte_e(EH, t + 200 * S, cook(33), signed=False)
    want_e(EH, t + 300 * S, report=True, who="c")
    lte_e(EH, t + 300 * S, cook(34))
    h = hist(EH)[n0 + 3:]
    assert [(d["kind"], d.get("reason"), d["set_ms"], d["who"]) for d in h] == [
        ("command_set", None, t + 200 * S, "a"), ("cancelled", "replaced", t + 200 * S, "a"),
        ("command_set", None, t + 300 * S, "c"), ("command_sent", None, t + 300 * S, "c")]
    assert h[1]["sent_n"] == 0 and h[1]["fields"] == {"visc_upas": 15.0} and h[3]["report"] is True and h[3]["cmd"] == "05FF"
    # 틀린 파일이 됨 (손으로 고치다 깨짐) — 파일은 있지만 안 보냄
    with open(lora_rx._cal_path(EH), "w", encoding="utf-8") as f:
        f.write('{"fields": {"c_re_a": 9.9}, "set_ms": 1}')
    _, rep = lte_e(EH, t + 500 * S, cook(35))
    h = hist(EH)
    assert not c_lines(rep) and body(h[-1]) == {"kind": "cancelled", "reason": "invalid", "sent_n": 1, "report": True, "set_ms": t + 300 * S,
                                                "who": "c", "why": ""}
    lte_e(EH, t + 700 * S, cook(36))
    assert len(hist(EH)) == n0 + 8                                           # 틀린 파일은 적지도 보내지도 않음
    os.remove(lora_rx._cal_path(EH))
    # 보고만(05FF)이 들어감: 바뀐 값 없이 applied
    want_e(EH, t + 800 * S, report=True)
    lte_e(EH, t + 800 * S, cook(37))
    lte_e(EH, t + 860 * S, cal_up(0b10000111, molar_gmol=28.0, **ABR))
    h = hist(EH)
    assert [d["kind"] for d in h[-3:]] == ["command_set", "command_sent", "applied"]
    assert body(h[-1]) == {"kind": "applied", "changes": {}, "via": "lte", "sent_n": 1, "report": True, "set_ms": t + 800 * S, "who": "", "why": ""}


def test_history_restart_and_first():
    """다시 켜도 같은 줄을 또 안 씀 (기기 칸 cal_hist 가 latest.json 에 남음) · 처음 보는 기기의 첫 보고가 곧 '들어감'일 때"""
    t = T0 + 130000 * S
    want_e(EH, t, fields={"visc_s_k": 111.0}, who="유섭")
    lte_e(EH, t, cook(40))
    n0 = len(hist(EH))
    assert [d["kind"] for d in hist(EH)[-2:]] == ["command_set", "command_sent"]
    saved = json.load(open(lora_rx.LATEST, encoding="utf-8"))["devices"][EH]
    assert saved["cal_hist"]["want"]["set_ms"] == t and saved["cal_hist"]["base_ms"] and saved["cal_want"]["sent_n"] == 1   # 줄을 쓰면 바로 남김
    lora_rx._devices.clear()                                                 # 수신기를 다시 켬
    lora_rx._load()
    lte_e(EH, t + 60 * S, cook(41), signed=False)
    assert len(hist(EH)) == n0                                               # 다시 켠 뒤 첫 보고: 이미 적은 명령을 또 안 적음
    lte_e(EH, t + 130 * S, cal_up(0b10000111, molar_gmol=28.0, **ABR))       # 전과 같은 값 (아직 안 들어감) — 이 대답에 2번째로 실림
    h = hist(EH)
    assert [d["kind"] for d in h[n0:]] == ["command_sent"] and h[-1]["sent_n"] == 2, h[n0:]
    lte_e(EH, t + 200 * S, cal_up(0b11000111, molar_gmol=28.0, visc_s_k=111.0, **ABR))
    h = hist(EH)
    assert h[-1]["kind"] == "applied" and h[-1]["changes"] == {"visc_s_k": {"old": 220.0, "new": 111.0}} and h[-1]["who"] == "유섭"
    assert len([d for d in h if d["kind"] == "first_report"]) == 1
    # 처음 보는 기기: 명령을 적어 둔 뒤 온 첫 포트 4 보고가 이미 그 값 → 적음 · 처음 본 값 · 들어감(옛 값 모름 = null)
    want_e(EH2, t, fields={"c_re_min": 2000.0}, why="첫 설치")
    lte_e(EH2, t + 10 * S, cal_up(0b100, c_re_min=2000.0))
    h = hist(EH2)
    assert [d["kind"] for d in h] == ["command_set", "first_report", "applied"]
    assert h[2]["changes"] == {"c_re_min": {"old": None, "new": 2000.0}} and "set_fields" not in h[2] and h[2]["why"] == "첫 설치"
    assert h[1]["values"]["c_re_min"] == 2000.0 and h[1]["set_fields"] == ["c_re_min"]
    # 이력을 남기기 전부터 교정값을 알던 기기(기기 칸 cal 은 있고 cal_hist 는 없음): 다음 보고가 기준(first_report) + 바뀐 것
    lte_e(EH3, t, cal_up(0))
    d3 = lora_rx._devices[EH3]
    d3.pop("cal_hist")
    n3 = len(hist(EH3))
    lte_e(EH3, t + 60 * S, cal_up(0b100000, visc_upas=14.0))
    h = hist(EH3)[n3:]
    assert [d["kind"] for d in h] == ["first_report", "changed"] and h[0]["values"]["visc_upas"] == F32(14.0)
    assert h[1]["changes"] == {"visc_upas": {"old": F32(13.18), "new": F32(14.0)}}


def test_history_file():
    """파일 다루기: 보태기만 함 · 쓰다 끊긴 줄 뒤엔 새 줄로 · NaN 도 엄격한 JSON · 못 써도 받기는 그대로 · 다른 일을 적는 자리(_cal_history_note)"""
    t = T0 + 140000 * S
    before = open(lora_rx.CAL_HIST, "rb").read()
    assert lora_rx._cal_history_note(EH3, "gm-3", "zero", t, sensor="hsc", old_pa=1.25, new_pa=0.0, via="lte") is True   # 나중에 영점 기록 등
    after = open(lora_rx.CAL_HIST, "rb").read()
    assert after.startswith(before) and after.count(b"\n") == before.count(b"\n") + 1                # 앞 줄은 그대로
    assert body(hist(EH3)[-1]) == {"kind": "zero", "sensor": "hsc", "old_pa": 1.25, "new_pa": 0.0, "via": "lte"} and hist(EH3)[-1]["name"] == "gm-3"
    assert lora_rx._cal_history_note(EH3, "gm-3", "zero", t, ms=1, time="x", note="머리 칸은 못 덮음") is True
    assert hist(EH3)[-1]["ms"] == t and hist(EH3)[-1]["kind"] == "zero" and hist(EH3)[-1]["note"] == "머리 칸은 못 덮음"
    # 계량기가 NaN · 무한대를 알려도 줄은 엄격한 JSON (글로 적음)
    v = [float("nan"), float("inf")] + list(DEF[2:])
    lte_e(EH3, t + 60 * S, (4, struct.pack(">BB8f", 1, 0, *v).hex()))
    last = hist(EH3)[-1]
    assert last["kind"] == "changed" and last["changes"]["c_re_a"]["new"] == "NaN" and last["changes"]["c_re_b"]["new"] == "Infinity"
    lte_e(EH3, t + 120 * S, (4, struct.pack(">BB8f", 1, 0, *v).hex()))
    assert hist(EH3)[-1] == last, "같은 NaN 을 다시 알리면 안 씀"
    # 쓰다 끊긴 줄(줄바꿈 없음) 뒤에 붙지 않음 — 페이지 쪽은 그 줄만 건너뜀
    good = open(lora_rx.CAL_HIST, "rb").read()
    with open(lora_rx.CAL_HIST, "ab") as f:
        f.write(b'{"ms": 1, "time": "x", "eui": "' + EH3.encode() + b'", "kind": "cut')
    assert lora_rx._cal_history_note(EH3, "gm-3", "zero", t + 200 * S, note="끊긴 줄 다음") is True
    raw = open(lora_rx.CAL_HIST, "rb").read()
    assert raw.startswith(good) and raw.endswith(b"\n") and raw.split(b"\n")[-3].endswith(b'"kind": "cut')
    assert json.loads(raw.split(b"\n")[-2])["note"] == "끊긴 줄 다음"
    got = meter_server.get_cal_history(EH3, 3)
    assert got["ok"] and [d["kind"] for d in got["lines"]] == ["zero", "changed", "zero"] and got["lines"][-1]["note"] == "끊긴 줄 다음"
    with open(lora_rx.CAL_HIST, "wb") as f:                                  # 시험이 넣은 끊긴 줄만 걷어냄 (뒤 시험이 줄 모양을 다시 봄)
        f.write(good + raw.split(b"\n")[-2] + b"\n")
    # 못 써도 예외 없이 False · 보고 받기는 그대로
    real = lora_rx.CAL_HIST
    lora_rx.CAL_HIST = os.path.join(lora_rx.LATEST, "x.jsonl")               # 파일 밑이라 못 엶
    try:
        assert lora_rx._cal_history_note(EH3, "gm-3", "zero", t + 300 * S) is False
        n, _ = lte_e(EH3, t + 300 * S, cal_up(0b100000, visc_upas=15.0))
        assert n == 1 and lora_rx._devices[EH3]["cal"]["visc_upas"] == F32(15.0)
    finally:
        lora_rx.CAL_HIST = real


def test_history_page():
    """페이지 쪽: set_cal 의 who · why · get_cal_history · get_meter 의 cal_history"""
    ms = meter_server
    assert ms.CAL_HIST == lora_rx.CAL_HIST and (ms.CAL_WHO_MAX, ms.CAL_WHY_MAX) == (lora_rx.CAL_WHO_MAX, lora_rx.CAL_WHY_MAX)
    t = T0 + 150000 * S
    r = ms.set_cal(EH, visc_upas=16.5, who="  최유섭\n", why="점성 다시 맞춤\t(공기 → 바이오가스)  ")
    assert r["ok"] and r["want"]["who"] == "최유섭" and r["want"]["why"] == "점성 다시 맞춤 (공기 → 바이오가스)" and list(r["want"]) == ["fields", "set_ms", "who", "why"]
    assert json.load(open(lora_rx._cal_path(EH), encoding="utf-8")) == r["want"]
    assert lora_rx._cal_want(EH, lora_rx._devices[EH]["cal"]) == r["want"]   # 수신기가 그대로 읽음
    _, rep = lte_e(EH, t, cook(50))
    h = hist(EH)
    assert c_lines(rep) and [d["kind"] for d in h[-2:]] == ["command_set", "command_sent"] and h[-1]["who"] == "최유섭" and h[-2]["why"] == r["want"]["why"]
    r2 = ms.set_cal(EH, reset=True, who="x" * 100, why="y" * 300)            # 길면 자름
    assert len(r2["want"]["who"]) == 64 and len(r2["want"]["why"]) == 200
    r3 = ms.set_cal(EH, report=True)                                         # 안 주면 파일에도 없음 (옛 모양 그대로)
    assert set(r3["want"]) == {"report", "set_ms"} and ms.set_cal(EH, report=True, who="", why="   ")["want"].keys() == {"report", "set_ms"}
    assert ms.set_cal(EH, cancel=True, who="z")["ok"]
    lte_e(EH, t + 200 * S, cook(51))
    assert hist(EH)[-1]["kind"] == "cancelled" and hist(EH)[-1]["who"] == "최유섭"   # 수신기가 본 것은 첫 명령뿐 — 그것이 취소됨
    # get_cal_history: 기기별 · 모두 · 줄 수 · 틀린 입력
    all_ = hist()
    g = ms.get_cal_history()
    assert g["ok"] and g["total"] == len(all_) and g["lines"] == all_[-100:] and len(g["lines"]) <= 100
    g = ms.get_cal_history(EH.upper(), 5)
    assert g["total"] == len(hist(EH)) and g["lines"] == hist(EH)[-5:] and g["lines"][-1]["kind"] == "cancelled"
    assert ms.get_cal_history(EH2, 1000)["lines"] == hist(EH2) and ms.get_cal_history(EH, 0)["lines"] == hist(EH)[-1:]
    assert ms.get_cal_history("70b3d57ed00cffff") == {"ok": True, "total": 0, "lines": []}
    assert ms.get_cal_history("xyz")["ok"] is False and ms.get_cal_history(EH, True)["ok"] is False
    assert ms.get_cal_history(limit=10 ** 6)["lines"] == all_[-1000:]
    # get_meter: 기기마다 최근 20줄 (옛것부터)
    gm = ms.get_meter()["devices"]
    assert gm[EH]["cal_history"] == hist(EH)[-20:] and len(hist(EH)) > 20 and len(gm[EH]["cal_history"]) == 20
    assert gm[EH2]["cal_history"] == hist(EH2) and gm[EUI]["cal_history"] == hist(EUI)[-20:]
    k = [d["kind"] for d in hist(EUI)]                                       # 앞 시험들(교정 명령 흐름)도 이력을 남김
    assert k[:7] == ["command_set", "command_sent", "first_report", "command_sent", "changed", "changed", "applied"], k
    assert k.count("first_report") == 1 and k.count("applied") == 6 and k.count("cancelled") == 3 and k[-3:] == ["command_set", "command_sent", "applied"]
    assert {d["kind"] for d in all_} <= {"command_set", "command_sent", "applied", "changed", "cancelled", "first_report", "zero"}
    # 파일이 없으면 빈 목록
    real = ms.CAL_HIST
    ms.CAL_HIST = os.path.join(LOGS, "none.jsonl")
    try:
        assert ms.get_cal_history() == {"ok": True, "total": 0, "lines": []} and ms.get_meter()["devices"][EH]["cal_history"] == []
    finally:
        ms.CAL_HIST = real
    assert ms.get_cal_history(EH, 2)["lines"] == hist(EH)[-2:]


def test_udp():
    """UDP 길 한 바퀴 (handle_udp → handle_lte): 서명된 대답 패킷에 교정 명령이 실리고, 포트 4 보고가 UDP 로 오면 끝"""
    g = lora_rx.gm_udp
    eui, k = bytes.fromhex(EUI), g.derive(bytes((7 * i + 3) & 0xFF for i in range(32)))   # 시험용 키
    t = T0 + 20000 * S

    def udp(ctr, now_ms, port, hx):
        pkt = g.seal(k, False, 0, eui, ctr, g.pack_items([(port, bytes.fromhex(hx))]))
        out = lora_rx.handle_udp(pkt, now_ms, {eui: k})
        assert len(out) == 1, out
        plain = g.open_(k, True, out[0], pkt[-g.TAG:])
        assert plain is not None and plain[0] == 0, plain
        return plain[2:].decode("ascii").splitlines()

    assert dev()["cal"]["has"] == 7
    want_file(set_ms=t, reset=True)
    lines = udp(5001, t, *cook(40))
    assert lines[0] == c_line("0500") and dev()["cal_want"]["sent_n"] == 1, lines
    lines = udp(5002, t + 60 * S, *cal_up(0))
    assert not c_lines(lines) and not has_file() and dev()["cal"]["has"] == 0
    assert dev()["cal_done"] == {"reset": True, "set_ms": t, "done_ms": t + 60 * S, "sent_n": 1}


def main():
    steps = []
    try:
        for label, fn in (("명령 바이트 (3칸 · 6칸 · 05FF · 0500)", test_cmd),
                          ("범위 검사 — 펌웨어 cal_ok · 페이지 쪽과 같은 답", test_valid),
                          ("파일 형식 — 셋 중 하나 · 틀리면 안 봄", test_bad_file),
                          ("파일 → C 줄(UDP 길만) · 2분 간격 · float32 로 같은 값 알림이면 끝", test_send_and_confirm),
                          ("차례: 갱신 → 셀 문턱 → 교정", test_priority),
                          ("보고만(05FF) · 기본값으로(0500)", test_report_and_reset),
                          ("취소 · 지금 값 위에서 틀린 파일", test_cancel),
                          ("latest.json 에 남음", test_saved),
                          ("페이지 도구 set_cal · get_meter", test_page_tool),
                          ("UDP 길 한 바퀴 — 서명된 대답에 실림", test_udp),
                          ("이력: 처음 본 값 → 적음 → 보냄 → 들어감 · 다시 알리면 안 씀", test_history_flow),
                          ("이력: 명령 없이 바뀜 · float32 로 견줌 · who/why 없는 옛 파일", test_history_changed),
                          ("이력: 취소 (지움 · 바뀜 · 틀린 파일) · 보고만", test_history_cancel),
                          ("이력: 다시 켜도 안 겹침 · 처음 보는 기기", test_history_restart_and_first),
                          ("이력 파일: 보태기만 · 끊긴 줄 · NaN · 못 써도 받기는 그대로", test_history_file),
                          ("이력: 페이지 도구 (set_cal who · why, get_cal_history, get_meter)", test_history_page)):
            fn()
            steps.append(label)
            print("통과:", label, flush=True)
        assert REPO_TOKEN_WAS or not os.path.exists(REPO_TOKEN), "저장소에 lte_token.txt 가 생김"
    finally:
        shutil.rmtree(TMP, ignore_errors=True)
    print(f"모두 통과 ({len(steps)}묶음)")


if __name__ == "__main__":
    main()
