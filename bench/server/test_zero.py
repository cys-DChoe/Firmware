#!/usr/bin/env python3
"""이벤트 기록 종류 8–11 (12/17) · 센서 상태 · 영점 이력 · 원격 영점 명령(설정 명령 0A) 수신기 쪽 시험.

    python3 bench/server/test_zero.py          # 그냥 돌리면 됨 (pytest 없이, assert 만)

보는 것 (약속은 proto_A §3 · §4 — 펌웨어 Core/Inc/report.h · app.h APP_CFG_ZERO):
  · proto_A 의 시험 벡터 6개가 events 목록 · events CSV 에 읽는 글(text)과 함께 남음 · 모르는 종류(12 이상)도 안 깨짐
  · 종류 8 · 9 → 기기 칸 sens (ok · mismatch · both_bad — 둘 다 서 있으면 both_bad) · 같은 상태의 기록은 events 한 줄로 이음
  · 종류 10 · 11 → 교정 이력 zero · cal_event, 두 길로 · 다시 와도 한 번만 (events 목록에서 밀려난 뒤에도) · 기기 칸 zero_last
  · 원격 영점: lora/cmd/<DevEUI>.zero.json → 서명된 UDP 대답에만 "C,0A,40BA", 차례는 맨 끝(갱신 → 셀 문턱 → 교정 → 영점), 2분 간격,
    누가 = 원격 명령인 종류 10 이 명령 뒤 시각으로 오면 끝 — 잡았든 거절됐든 (거절은 다시 안 보냄)
  · 페이지 도구 zero_now · get_meter 의 sens · zero_want · zero_done · zero_file · zero_last

test_cal.py 처럼 lora_rx.py · ota_srv.py · report_decode.py · meter_server.py 를 임시 폴더로 복사해 거기서 불러옴. 기록도 임시 폴더에만 씀.
"""
import base64
import contextlib
import csv
import glob
import importlib.util
import io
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
TMP = tempfile.mkdtemp(prefix="zero_test_")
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

T0 = int(time.mktime((2026, 12, 17, 21, 0, 0, 0, 0, -1)) * 1000)
S = 1000
NOW = T0 // 1000
ALL = tuple(report_decode.CAL_NAMES_ALL)
DEF = lora_rx.CAL_DEF
EA, EB, EC, ED, EE, EF, EG = ("70b3d57ed00f000%d" % i for i in range(1, 8))
ZLINE = "C,0A,40BA"                      # proto_A §3
VSTART = 0x692D4F80                      # proto_A §4 시험 벡터의 시각
VEC = {8: "010801F4692D4F8000000E100FA00BB80301FFFF", 9: "010901F5692D4F8000000000800080000500FFFF",
       "10ok": "010A01F6692D4F80800001630300FFEC01630401", "10no": "010A01F7692D4F80FF9CFF9C040204E28000FF03",
       "11": "010B01F8692D4F80080101023F0000003F800000", "11none": "010B01F9692D4F8000000001FFFFFFFFFFFFFFFF"}


def pa(x):
    return 0x8000 if x is None else int(round(x * 100)) & 0xFFFF


def ev_sens(kind, seq, start, dur, hsc, sdp, info, phase):
    return struct.pack(">BBHIIHHBBH", 1, kind, seq, start, dur, pa(hsc), pa(sdp), info, phase, 0xFFFF).hex()


def ev_zero(seq, t, old, new, method, result, sdp, meas, spread, by):
    return struct.pack(">BBHIHHBBHHBB", 1, 10, seq, t, pa(old), pa(new), method, result, pa(sdp), pa(meas),
                       255 if spread is None else int(round(spread * 10)), by).hex()


def ev_cal(seq, t, changed, field, via, old, new):
    tail = b"\xff" * 8 if field == 0 else struct.pack(">ff", old, new)
    return (struct.pack(">BBHIHBB", 1, 11, seq, t, changed, field, via) + tail).hex()


def cook(seq, start=NOW - 600):
    return struct.pack(">BBHIIII", 1, 1, seq, start, 300, 1000, 1000).hex()


def report_v3(seq, unix_s, flags=0):
    return (struct.pack(">BHIIHhhhHBH", 3, seq, unix_s, 0, 0, 600, 0, 250, 51325, 120, flags) + struct.pack(">hhhI", -32768, -32768, -32768, 0)).hex()


def cal1(has=0):
    return struct.pack(">BB8f", 1, has, *DEF[:8]).hex()


def cal2(has=0, zero_pa=None, zero_src=0, **over):
    v = [over.get(n, d) for n, d in zip(ALL, DEF)]
    zero = 0x8000 if zero_pa is None else int(round(zero_pa * 100)) & 0xFFFF
    return (struct.pack(">BH10f", 2, has, *v[:10])
            + struct.pack(">HHBBH", int(round(v[10])), int(round(v[11] * 10000)), int(v[12]) | (zero_src << 4), int(v[13]), zero)).hex()


def lte(eui, now_ms, *lines, signed=True):
    return lora_rx.handle_lte("\n".join(f"{eui},{p},{h}" for p, h in lines) + "\n", now_ms=now_ms, signed=signed)


def lora(eui, now_ms, port, hx):
    return lora_rx.handle_event("up", {"deviceInfo": {"devEui": eui, "deviceName": "gm-" + eui[-2:]}, "fPort": port, "fCnt": 3,
                                       "data": base64.b64encode(bytes.fromhex(hx)).decode()}, now_ms=now_ms, via="lora")


def dev(eui):
    return lora_rx._devices[eui]


def saved(eui):
    with open(lora_rx.LATEST, encoding="utf-8") as f:
        return json.load(f)["devices"][eui]


def c_lines(replies):
    return [r for r in replies if r.startswith("C,")]


def zfile(eui, set_ms, **w):
    os.makedirs(lora_rx.THR_DIR, exist_ok=True)
    with open(lora_rx._zero_path(eui), "w", encoding="utf-8") as f:
        json.dump(dict(w, set_ms=set_ms), f, ensure_ascii=False)


def has_zfile(eui):
    return os.path.exists(lora_rx._zero_path(eui))


def hist(eui, kinds=None):
    try:
        raw = open(lora_rx.CAL_HIST, "rb").read()
    except FileNotFoundError:
        return []

    def no(c):
        raise ValueError("엄격한 JSON 이 아님: " + c)
    out = [json.loads(x, parse_constant=no) for x in raw.decode("utf-8").split("\n")[:-1]]
    return [d for d in out if d["eui"] == eui and (kinds is None or d["kind"] in kinds)]


def csv_rows(eui):
    rows = []
    for p in sorted(glob.glob(os.path.join(LOGS, "lora", "events-*.csv"))):
        with open(p, encoding="utf-8-sig", newline="") as f:
            rows += [r for r in csv.DictReader(f) if r["dev_eui"] == eui]
    return rows


def test_vectors():
    """proto_A §4 시험 벡터: 만든 바이트가 벡터와 같고 · events 목록 · CSV 에 읽는 글과 함께 남음 · 두 길로 와도 한 번"""
    assert ev_sens(8, 500, VSTART, 3600, 40.0, 30.0, 3, 1).upper() == VEC[8] and ev_sens(9, 501, VSTART, 0, None, None, 5, 0).upper() == VEC[9]
    assert ev_zero(502, VSTART, None, 3.55, 3, 0, -0.20, 3.55, 0.4, 1).upper() == VEC["10ok"]
    assert ev_zero(503, VSTART, -1.0, -1.0, 4, 2, 12.5, None, None, 3).upper() == VEC["10no"]
    assert ev_cal(504, VSTART, 0x0801, 1, 2, 0.5, 1.0).upper() == VEC["11"] and ev_cal(505, VSTART, 0, 0, 1, 0, 0).upper() == VEC["11none"]
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        whats = [lora(EA, T0 + i * S, 9, VEC[k]) for i, k in enumerate((8, 9, "10ok"))]
        n, _ = lte(EA, T0 + 10 * S, *[(9, VEC[k]) for k in ("10no", "11", "11none", 8, "10ok")], signed=False)   # 뒤 둘은 다른 길로 또 온 것
    assert n == 5
    assert whats[0] is None and "차압 센서 둘 다 나쁨" in whats[1] and "#501" in whats[1] and "영점 잡음" in whats[2] and "(LoRa)" in whats[2], whats
    out = buf.getvalue()
    assert out.count("영점 안 잡음(흐름 있음)") == 1 and out.count("교정값 바뀜") == 1 and out.count("교정값 명령 받음") == 1 and "(LTE)" in out   # LTE 로 온 드문 일은 한 줄씩
    e = {x["event_seq"]: x for x in saved(EA)["events"]}
    assert sorted(e) == [500, 501, 502, 503, 504, 505] and all(x["start_unix"] == VSTART for x in e.values())
    assert e[500]["kind_name"] == "두 차압 센서 어긋남" and e[500]["dur_s"] == 3600 and e[500]["end_unix"] == VSTART + 3600 and e[500]["std_l"] is None
    assert e[500]["sens"] == {"dp_hsc_pa": 40.0, "dp_sdp_pa": 30.0, "phase": 1, "phase_name": "이어지는 중", "used": 3, "used_name": "둘 중 작은 쪽"}
    assert e[500]["text"] == "두 차압 센서 어긋남 · 이어지는 중 60분 · HSC 40.00 Pa · SDP810 30.00 Pa · 유량에 쓰는 센서: 둘 중 작은 쪽"
    assert e[500]["lora_ms"] == T0 and e[500]["lte_ms"] == T0 + 10 * S and e[500]["via"] == "lora"
    assert e[501]["sens"]["why_names"] == ["HSC 못 읽음", "SDP810 못 읽음 · 없음"] and e[501]["sens"]["dp_hsc_pa"] is None
    assert e[501]["text"] == "차압 센서 둘 다 나쁨 · 선 때 · HSC 값 없음 · SDP810 값 없음 · 까닭: HSC 못 읽음, SDP810 못 읽음 · 없음"
    assert e[502]["zero"]["ok"] is True and e[502]["zero"]["new_pa"] == 3.55 and e[502]["zero"]["old_pa"] is None and e[502]["lte_ms"] == T0 + 10 * S
    assert e[502]["text"] == "영점 잡음 · 켤 때 · SDP810 기준 · 없음 → 3.55 Pa · 잰 값 3.55 Pa · SDP810 -0.20 Pa · 흔들림 0.4 Pa"
    assert e[503]["zero"]["result"] == 2 and e[503]["zero"]["by"] == 3 and e[503]["via"] == "lte"
    assert e[503]["text"] == "영점 안 잡음(흐름 있음) · 원격 명령 · 원격 명령(SDP810 기준) · -1.00 Pa 그대로 · SDP810 12.50 Pa"
    assert e[504]["cal"]["changed_fields"] == ["c_re_a", "q_start_m3h"] and e[504]["cal"]["via_name"] == "LTE"
    assert e[504]["text"] == "교정값 바뀜 · LTE 명령 · 바뀐 칸 c_re_a, q_start_m3h · c_re_a 0.5 → 1"
    assert e[505]["cal"]["old"] is None and e[505]["text"] == "교정값 명령 받음 · LoRa 명령 · 바뀐 칸 없음(같은 값)"
    rows = csv_rows(EA)
    assert len(rows) == 6 and [r["event_seq"] for r in rows] == ["500", "501", "502", "503", "504", "505"]
    assert all(r["text"] == e[int(r["event_seq"])]["text"] and r["hex"].upper() in VEC.values() and r["std_l"] == "" for r in rows)
    assert rows[0]["kind"] == "두 차압 센서 어긋남" and rows[0]["dur_s"] == "3600" and rows[3]["via"] == "lte"
    assert rows[0]["start"] == time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(VSTART))
    # 페이지 쪽: 풀어 낸 칸 · 글이 그대로 감 (hex 는 안 감)
    g = {x["event_seq"]: x for x in meter_server.get_meter()["devices"][EA]["events"]}
    assert g[500]["text"] == e[500]["text"] and g[500]["sens"] == e[500]["sens"] and g[502]["zero"] == e[502]["zero"] and g[504]["cal"] == e[504]["cal"]
    assert "hex" not in g[500] and g[500]["zero"] is None and g[502]["sens"] is None and set(meter_server.EVENT_KEYS) <= set(g[500])
    # 옛 종류(조리)는 전과 같은 줄 (text 없음 → CSV 칸은 빔)
    lora(EA, T0 + 20 * S, 9, cook(600))
    n0 = len(saved(EA)["events"])
    assert n0 == 7 and "text" not in saved(EA)["events"][-1] and len(csv_rows(EA)) == 7
    row600 = [r for r in csv_rows(EA) if r["event_seq"] == "600"][0]
    assert row600["text"] == "" and row600["kind"] == "조리" and row600["std_l"] == "100.0"
    # 다음 펌웨어 묶음의 종류 12 · 13 · 14: 풀든(디코더가 먼저 올라옴) 못 풀든 받기는 안 깨짐 — 같은 본문의 다른 줄도 그대로 받음
    tail = "0102030405060708090a0b0c"
    for k, kind in enumerate((12, 13, 14)):
        lora(EA, T0 + (21 + k) * S, 9, struct.pack(">BBHI", 1, kind, 601 + k, NOW).hex() + tail)
    n, _ = lte(EA, T0 + 25 * S, *[(9, struct.pack(">BBHI", 1, kind, 611 + k, NOW).hex() + tail) for k, kind in enumerate((12, 13, 14))],
               (9, cook(620, NOW - 300)), signed=False)
    assert n == 4 and any(e["event_seq"] == 620 for e in saved(EA)["events"])
    # 모르는 종류(200)는 '모름'으로 줄 · CSV 에 남음 (text 없음)
    what = lora(EA, T0 + 26 * S, 9, struct.pack(">BBHI", 1, 200, 630, NOW).hex() + tail)
    assert what and "#630" in what and "모름" in what, what
    e200 = [x for x in saved(EA)["events"] if x["kind"] == 200]
    assert len(e200) == 1 and e200[0]["kind_name"] == "모름" and "text" not in e200[0] and e200[0]["hex"].endswith(tail)
    assert [r for r in csv_rows(EA) if r["event_seq"] == "630"][0]["kind"] == "모름"
    n_ev, n_csv = len(saved(EA)["events"]), len(csv_rows(EA))
    lora(EA, T0 + 30 * S, 9, VEC["11"])                                      # 같은 길로 다시 보냄 → 그대로
    assert len(saved(EA)["events"]) == n_ev and len(csv_rows(EA)) == n_csv
    # 새 종류의 풀어 낸 묶음(dict)이 생기면 페이지까지 감 (EVENT_KEYS 에 없어도)
    assert meter_server._slim_events([{"kind": 12, "event_seq": 1, "clock": {"old_unix": 1, "new_unix": 2}, "hex": "00", "junk": [1]}], 5) == [
        dict({k: None for k in meter_server.EVENT_KEYS}, kind=12, event_seq=1, clock={"old_unix": 1, "new_unix": 2})]


def test_sens():
    """종류 8 · 9 → 기기 칸 sens: 섬 → 이어짐(같은 줄) → 둘 다 나쁨이 이김 → 하나씩 풀림 → ok. 늦게 온 옛 기록 · 다시 켬"""
    t, s0 = T0 + 1000 * S, NOW + 1000
    assert "sens" not in dev(EA) or dev(EA)["sens"]                          # 앞 시험의 벡터가 이미 상태를 만들었음 — 새 기기로 봄
    lora(EB, t, 9, cook(1))
    assert "sens" not in dev(EB) and meter_server.get_meter()["devices"][EB]["sens"] is None
    # 어긋남이 섬
    what = lora(EB, t + 1 * S, 9, ev_sens(8, 10, s0, 0, 12.0, 6.5, 3, 0))
    assert "두 차압 센서 어긋남 · 선 때" in what, what
    sn = dev(EB)["sens"]
    assert (sn["state"], sn["since_unix"], sn["dp_hsc_pa"], sn["dp_sdp_pa"], sn["used_name"], sn["phase"], sn["rx_ms"]) == (
        "mismatch", s0, 12.0, 6.5, "둘 중 작은 쪽", 0, t + 1 * S), sn
    assert "why_names" not in sn and sn["dur_s"] == 0 and sn["event_seq"] == 10
    n_ev = len(dev(EB)["events"])
    # 한 시간 뒤 '이어지는 중': 같은 줄을 고침 (새 줄 아님) · 로그는 조용히 · CSV 는 한 줄 더
    assert lora(EB, t + 3600 * S, 9, ev_sens(8, 11, s0, 3600, 14.0, 7.0, 3, 1)) is None
    sn = dev(EB)["sens"]
    assert (sn["state"], sn["since_unix"], sn["phase"], sn["dur_s"], sn["dp_hsc_pa"], sn["rx_ms"]) == ("mismatch", s0, 1, 3600, 14.0, t + 3600 * S)
    rows = [e for e in dev(EB)["events"] if e["kind"] == 8]
    assert len(dev(EB)["events"]) == n_ev and len(rows) == 1 and rows[0]["event_seq"] == 11 and rows[0]["repeats"] == 1 and rows[0]["sens"]["phase"] == 1
    assert "이어지는 중 60분" in rows[0]["text"] and len([r for r in csv_rows(EB) if r["kind"] == "두 차압 센서 어긋남"]) == 2
    # 늦게 온 앞 단계(순번이 앞)는 상태도 줄도 안 건드림
    lte(EB, t + 3610 * S, (9, ev_sens(8, 10, s0, 0, 12.0, 6.5, 3, 0)), signed=False)
    assert dev(EB)["sens"]["phase"] == 1 and len([e for e in dev(EB)["events"] if e["kind"] == 8]) == 1
    # 둘 다 나쁨도 섬 → 둘 다 서 있으면 both_bad 가 이김
    s1 = s0 + 4000
    lora(EB, t + 4000 * S, 9, ev_sens(9, 12, s1, 0, None, 327.67, 0x0A, 0))     # ±327.67 Pa 로 잘려 옴
    sn = dev(EB)["sens"]
    assert (sn["state"], sn["since_unix"], sn["dp_hsc_pa"], sn["dp_sdp_pa"], sn["why_names"], sn["phase"]) == (
        "both_bad", s1, None, 327.67, ["HSC 범위 밖", "SDP810 범위 밖"], 0), sn
    assert "used_name" not in sn
    lora(EB, t + 5000 * S, 9, ev_sens(8, 13, s0, 7200, 15.0, 7.0, 3, 1))     # 어긋남의 되풀이가 와도 both_bad 그대로
    assert dev(EB)["sens"]["state"] == "both_bad" and dev(EB)["sens"]["since_unix"] == s1
    # 둘 다 나쁨이 풀림 → 어긋남은 아직 서 있음
    what = lora(EB, t + 6000 * S, 9, ev_sens(9, 14, s1, 2000, 3.0, 3.1, 0, 2))
    assert "풀림" in what
    sn = dev(EB)["sens"]
    assert (sn["state"], sn["since_unix"], sn["used_name"], sn["dur_s"], sn["phase"]) == ("mismatch", s0, "둘 중 작은 쪽", 7200, 1), sn
    # 어긋남도 풀림 → ok (since_unix = 풀린 때)
    lora(EB, t + 9000 * S, 9, ev_sens(8, 15, s0, 9000, 3.0, 3.1, 0, 2))
    sn = dev(EB)["sens"]
    assert (sn["state"], sn["since_unix"], sn["phase"], sn["was"], sn["was_since_unix"], sn["cleared_by"]) == ("ok", s0 + 9000, 2, "mismatch", s0, "event"), sn
    assert (sn["dp_hsc_pa"], sn["dp_sdp_pa"], sn["rx_ms"]) == (3.0, 3.1, t + 9000 * S)
    kinds = [e["kind"] for e in dev(EB)["track"]["events"] if e["kind"].startswith("sens_")]
    assert kinds == ["sens_mismatch", "sens_both_bad", "sens_mismatch", "sens_ok"], kinds
    assert saved(EB)["sens"] == sn and meter_server.get_meter()["devices"][EB]["sens"] == sn
    ev8 = [e for e in dev(EB)["events"] if e["kind"] == 8]
    assert len(ev8) == 1 and ev8[0]["sens"]["phase"] == 2 and ev8[0]["dur_s"] == 9000 and ev8[0]["repeats"] == 3
    # 다시 섬(새 '선 때') → 다시 켜도 상태가 이어짐 · '풀림' 기록만 와도(선 때를 놓침) ok
    lora(EB, t + 10000 * S, 9, ev_sens(9, 16, s0 + 10000, 0, None, None, 5, 0))
    lora_rx._devices.clear()
    lora_rx._load()
    assert dev(EB)["sens"]["state"] == "both_bad" and len([e for e in dev(EB)["events"] if e["kind"] == 9]) == 2
    lora(EB, t + 10100 * S, 9, ev_sens(9, 17, s0 + 10000, 100, 2.0, 2.0, 0, 2))
    assert dev(EB)["sens"]["state"] == "ok" and dev(EB)["sens"]["was"] == "both_bad" and dev(EB)["sens"]["since_unix"] == s0 + 10100
    lora(EC, t, 9, ev_sens(8, 5, s0, 600, 1.0, 1.0, 0, 2))
    assert dev(EC)["sens"]["state"] == "ok" and dev(EC)["sens"]["was"] == "mismatch"
    # 섰는데 기록 없이 1분 보고만 180개 (계량기가 다시 켜져 상태를 잊음 — '풀림'이 안 옴) → 풀린 것으로 봄
    lora(EC, t + 100 * S, 9, ev_sens(8, 6, s0 + 100, 0, 9.0, 3.0, 3, 0))
    assert dev(EC)["sens"]["state"] == "mismatch"
    for i in range(179):
        lora(EC, t + (200 + 60 * i) * S, 1, report_v3(100 + i, s0 + 200 + 60 * i))
    assert dev(EC)["sens"]["state"] == "mismatch"
    lora(EC, t + (200 + 60 * 179) * S, 1, report_v3(279, s0 + 200 + 60 * 179))
    sn = dev(EC)["sens"]
    assert (sn["state"], sn["cleared_by"], sn["was"], sn["since_unix"]) == ("ok", "stale", "mismatch", (t + (200 + 60 * 179) * S) // 1000), sn


def test_zero_history():
    """종류 10 · 11 → 교정 이력 zero · cal_event (풀어 낸 칸 모두 + 읽는 글) · 다시 와도 한 번 · 기기 칸 zero_last = 가장 새 영점 기록"""
    t = T0 + 30000 * S
    z1 = ev_zero(20, NOW + 30000, None, 3.55, 3, 0, -0.20, 3.55, 0.4, 1)
    lora(ED, t, 9, z1)
    h = hist(ED)
    assert len(h) == 1 and list(h[0])[:5] == ["ms", "time", "eui", "name", "kind"] and h[0]["kind"] == "zero" and h[0]["ms"] == t and h[0]["name"] == "gm-04"
    assert {k: h[0][k] for k in ("event_seq", "start_unix", "old_pa", "new_pa", "method", "method_name", "result", "result_name", "ok", "sdp_pa", "meas_pa",
                                 "spread_pa", "by", "by_name", "via")} == {
        "event_seq": 20, "start_unix": NOW + 30000, "old_pa": None, "new_pa": 3.55, "method": 3, "method_name": "SDP810 기준", "result": 0,
        "result_name": "잡음", "ok": True, "sdp_pa": -0.2, "meas_pa": 3.55, "spread_pa": 0.4, "by": 1, "by_name": "켤 때", "via": "lora"}
    assert h[0]["text"].startswith("영점 잡음 · 켤 때") and h[0]["start"] == time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(NOW + 30000)) and "command" not in h[0]
    zl = dev(ED)["zero_last"]
    assert (zl["start_unix"], zl["new_pa"], zl["old_pa"], zl["ok"], zl["by_name"], zl["method_name"], zl["event_seq"], zl["rx_ms"]) == (
        NOW + 30000, 3.55, None, True, "켤 때", "SDP810 기준", 20, t)
    # 같은 기록이 다른 길로 · 같은 길로 또 옴 → 이력은 그대로 한 줄
    lte(ED, t + 5 * S, (9, z1), signed=False)
    lte(ED, t + 6 * S, (9, z1))
    lora(ED, t + 7 * S, 9, z1)
    assert len(hist(ED)) == 1 and dev(ED)["events"][-1]["lte_ms"] == t + 5 * S
    # 교정값 바뀜 (종류 11) · 버튼 영점 거절
    c1 = ev_cal(21, NOW + 30100, 0x0801, 1, 2, 0.5, 1.0)
    lte(ED, t + 100 * S, (9, c1), (9, ev_cal(22, NOW + 30110, 0, 0, 1, 0, 0)))
    z2 = ev_zero(23, NOW + 30200, 3.55, 3.55, 0, 6, None, None, None, 2)
    lte(ED, t + 200 * S, (9, z2), signed=False)
    h = hist(ED)
    assert [x["kind"] for x in h] == ["zero", "cal_event", "cal_event", "zero"]
    assert {k: h[1][k] for k in ("event_seq", "start_unix", "changed", "changed_fields", "field", "field_name", "cmd_via", "cmd_via_name", "old", "new", "via")} == {
        "event_seq": 21, "start_unix": NOW + 30100, "changed": 0x0801, "changed_fields": ["c_re_a", "q_start_m3h"], "field": 1, "field_name": "c_re_a",
        "cmd_via": 2, "cmd_via_name": "LTE", "old": 0.5, "new": 1.0, "via": "lte"}
    assert h[1]["text"] == "교정값 바뀜 · LTE 명령 · 바뀐 칸 c_re_a, q_start_m3h · c_re_a 0.5 → 1"
    assert h[2]["changed_fields"] == [] and h[2]["old"] is None and h[2]["cmd_via_name"] == "LoRa" and "바뀐 칸 없음" in h[2]["text"]
    assert (h[3]["ok"], h[3]["result_name"], h[3]["by_name"], h[3]["method_name"], h[3]["old_pa"], h[3]["new_pa"]) == (
        False, "영점 방식 설정이 막음", "버튼", "안 해 봄", 3.55, 3.55) and "영점 안 잡음(영점 방식 설정이 막음)" in h[3]["text"]
    assert dev(ED)["zero_last"]["event_seq"] == 23 and dev(ED)["zero_last"]["ok"] is False and dev(ED)["zero_last"]["text"] == h[3]["text"]
    # 늦게 온 옛 영점 기록(순번이 앞): 이력에는 적되 zero_last 는 뒤로 안 감
    lora(ED, t + 300 * S, 9, ev_zero(19, NOW + 29000, None, None, 1, 7, None, 61.0, 0.3, 1))
    assert len(hist(ED)) == 5 and hist(ED)[-1]["result_name"] == "HSC 평균이 ±50 Pa 넘음" and dev(ED)["zero_last"]["event_seq"] == 23
    # events 목록(100개)에서 밀려난 뒤 다시 와도 이력은 한 번만 · 다시 켜도
    for i in range(100):
        lora(ED, t + (400 + i) * S, 9, cook(1000 + i, NOW + 31000 + i * 10))
    assert not any(e["kind"] in (10, 11) for e in dev(ED)["events"])
    lora_rx._devices.clear()
    lora_rx._load()
    for hx in (z1, c1, z2):
        lte(ED, t + 600 * S, (9, hx), signed=False)
    assert len(hist(ED)) == 5 and any(e["kind"] == 10 for e in dev(ED)["events"])       # 줄은 다시 생겨도 이력은 그대로
    assert dev(ED)["zero_last"]["event_seq"] == 23
    g = meter_server.get_meter()["devices"][ED]
    assert g["zero_last"] == dev(ED)["zero_last"] and g["zero_want"] is None and g["zero_done"] is None and g["zero_file"] is None
    assert [x["kind"] for x in g["cal_history"]] == ["zero", "cal_event", "cal_event", "zero", "zero"]
    assert meter_server.get_cal_history(ED)["lines"] == hist(ED)


def test_remote_zero():
    """원격 영점: 파일 → 서명된 대답에만 C,0A,40BA · 2분 간격 · 명령 뒤의 '원격 명령' 영점 기록이 오면 끝 (잡음)"""
    t = T0 + 50000 * S
    lte(EE, t, (4, cal2(0, zero_pa=0.4, zero_src=1)))
    zfile(EE, t + 1 * S, who="유섭", why="설치 뒤 영점")
    _, rep = lte(EE, t + 10 * S, (9, cook(1)), signed=False)
    assert not c_lines(rep), "HTTPS 길(서명 없음)엔 안 실음"
    zw = dev(EE)["zero_want"]
    assert zw == {"set_ms": t + 1 * S, "who": "유섭", "why": "설치 뒤 영점", "sent_n": 0, "sent_ms": None, "first_sent_ms": None}, zw
    assert [x["kind"] for x in hist(EE)] == ["first_report", "zero_set"] and hist(EE)[1]["who"] == "유섭" and hist(EE)[1]["set_ms"] == t + 1 * S
    # 아직 안 보냈는데 온 '원격 명령' 영점 기록(앞선 명령의 것)은 이 명령의 결과가 아님
    lte(EE, t + 20 * S, (9, ev_zero(30, NOW + 50015, 0.4, 0.9, 4, 0, 0.1, 0.9, 0.2, 3)), signed=False)
    assert has_zfile(EE) and dev(EE)["zero_want"]["sent_n"] == 0 and dev(EE).get("zero_done") is None
    _, rep = lte(EE, t + 60 * S, (9, cook(2)))
    assert c_lines(rep) == [ZLINE] and rep[0] == ZLINE, rep
    zw = dev(EE)["zero_want"]
    assert (zw["sent_n"], zw["sent_ms"], zw["first_sent_ms"]) == (1, t + 60 * S, t + 60 * S)
    _, rep = lte(EE, t + 100 * S, (9, cook(3)))
    assert not c_lines(rep), "2분 안엔 다시 안 실음"
    # 명령보다 앞선 시각의 '원격 명령' 기록(늦게 온 옛 것) · 명령 뒤지만 켤 때 · 버튼 영점 → 끝 아님
    lte(EE, t + 110 * S, (9, ev_zero(31, NOW + 50030, 0.9, 0.9, 4, 2, 5.0, None, None, 3)))
    lte(EE, t + 120 * S, (9, ev_zero(32, NOW + 50100, 0.9, 1.1, 3, 0, 0.0, 1.1, 0.1, 2)))
    assert has_zfile(EE) and dev(EE)["zero_want"]["sent_n"] == 1 and dev(EE).get("zero_done") is None
    _, rep = lte(EE, t + 190 * S, (9, cook(4)))
    assert c_lines(rep) == [ZLINE] and dev(EE)["zero_want"]["sent_n"] == 2 and dev(EE)["zero_want"]["first_sent_ms"] == t + 60 * S
    # 계량기가 잡음 (명령을 처음 보낸 뒤 시각 · 누가 = 원격 명령) → 끝: 파일 지움 · zero_done · 이력
    zok = ev_zero(33, NOW + 50191, 1.1, 5.2, 4, 0, 0.3, 5.2, 0.6, 3)
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        _, rep = lte(EE, t + 200 * S, (9, zok), (4, cal2(0, zero_pa=5.2, zero_src=4)))
    assert not c_lines(rep) and not has_zfile(EE) and dev(EE)["zero_want"] is None
    assert "원격 영점 명령의 결과" in buf.getvalue()
    zd = dev(EE)["zero_done"]
    assert zd == {"set_ms": t + 1 * S, "who": "유섭", "why": "설치 뒤 영점", "sent_n": 2, "done_ms": t + 200 * S, "ok": True, "result": 0, "result_name": "잡음",
                  "old_pa": 1.1, "new_pa": 5.2, "method": 4, "method_name": "원격 명령(SDP810 기준)", "sdp_pa": 0.3, "meas_pa": 5.2, "spread_pa": 0.6,
                  "by_name": "원격 명령", "start_unix": NOW + 50191, "event_seq": 33, "via": "lte", "text": zd["text"]}, zd
    assert dev(EE)["cal"]["zero_pa"] == 5.2 and dev(EE)["cal"]["zero_src"] == 4 and dev(EE)["cal"]["zero_src_name"] == "원격 명령"
    h = hist(EE)
    assert [x["kind"] for x in h] == ["first_report", "zero_set", "zero", "zero_sent", "zero", "zero", "zero_sent", "zero"], [x["kind"] for x in h]
    assert (h[3]["sent_n"], h[3]["path"], h[3]["cmd"], h[3]["who"], h[3]["why"], h[3]["set_ms"]) == (1, "udp", "0A", "유섭", "설치 뒤 영점", t + 1 * S)
    assert h[6]["sent_n"] == 2 and all("command" not in x for x in h[:7])
    assert h[7]["command"] == {"set_ms": t + 1 * S, "who": "유섭", "why": "설치 뒤 영점", "sent_n": 2} and h[7]["ok"] is True and h[7]["new_pa"] == 5.2
    # 영점이 바뀌며 온 교정값 보고(영점 칸만 다름)는 이력에 changed 로 안 적힘 · 끝난 뒤엔 더 안 보냄
    for i in range(3):
        _, rep = lte(EE, t + (400 + 200 * i) * S, (9, cook(10 + i)))
        assert not c_lines(rep)
    lte(EE, t + 1000 * S, (9, zok))                                          # 같은 결과 기록이 다시 와도 그대로
    assert len(hist(EE)) == 8 and dev(EE)["zero_done"] == zd
    g = meter_server.get_meter()["devices"][EE]
    assert g["zero_done"] == zd and g["zero_want"] is None and g["zero_file"] is None and g["zero_last"]["event_seq"] == 33 and g["zero_file_blocked"] is None
    assert saved(EE)["zero_done"] == zd


def test_remote_zero_refused():
    """거절돼도 한 번으로 끝 (다시 안 보냄) · 계량기 시계가 안 맞으면 도착 차례로 · 차례는 맨 끝 · 취소 · 바뀜"""
    t = T0 + 60000 * S
    # 거절: 흐름 있음
    zfile(EE, t)
    _, rep = lte(EE, t + 10 * S, (9, cook(20)))
    assert c_lines(rep) == [ZLINE]
    lte(EE, t + 15 * S, (9, ev_zero(40, NOW + 60012, 5.2, 5.2, 4, 2, 12.5, None, None, 3)))
    zd = dev(EE)["zero_done"]
    assert not has_zfile(EE) and dev(EE)["zero_want"] is None
    assert (zd["ok"], zd["result"], zd["result_name"], zd["old_pa"], zd["new_pa"], zd["sdp_pa"], zd["meas_pa"], zd["spread_pa"], zd["sent_n"], zd["done_ms"]) == (
        False, 2, "흐름 있음", 5.2, 5.2, 12.5, None, None, 1, t + 15 * S)
    assert "who" in zd and zd["who"] == "" and hist(EE)[-1]["kind"] == "zero" and hist(EE)[-1]["command"]["sent_n"] == 1 and hist(EE)[-1]["ok"] is False
    for i in range(4):
        _, rep = lte(EE, t + (200 + 150 * i) * S, (9, cook(30 + i)))
        assert not c_lines(rep), "거절된 영점은 알아서 다시 안 보냄"
    # 계량기 시계가 맥보다 몇 초 늦어도(여유 10초) 받음 · 그보다 더 앞이면 아님
    t += 2000 * S
    zfile(EE, t)
    lte(EE, t + 10 * S, (9, cook(40)))
    lte(EE, t + 12 * S, (9, ev_zero(41, (t + 10 * S) // 1000 - 11, 5.2, 5.2, 4, 3, 0.2, 9.0, 4.0, 3)))
    assert has_zfile(EE)
    lte(EE, t + 14 * S, (9, ev_zero(42, (t + 10 * S) // 1000 - 9, 5.2, 5.2, 4, 3, 0.2, 9.0, 4.0, 3)))
    assert not has_zfile(EE) and dev(EE)["zero_done"]["result_name"] == "값이 흔들림" and dev(EE)["zero_done"]["spread_pa"] == 4.0
    # 시계가 안 맞은 계량기(2000년): 시각으로는 못 가리므로 보낸 뒤 처음 온 '원격 명령' 기록이면 끝
    t += 2000 * S
    zfile(EE, t)
    lte(EE, t + 5 * S, (9, ev_zero(43, 946684900, 5.2, 5.2, 4, 2, 3.0, None, None, 3)), signed=False)    # 보내기 전 — 아님
    assert has_zfile(EE)
    lte(EE, t + 10 * S, (9, cook(41)))
    lte(EE, t + 12 * S, (9, ev_zero(44, 946685000, 5.2, 4.8, 4, 0, 0.1, 4.8, 0.2, 3)))
    assert not has_zfile(EE) and dev(EE)["zero_done"]["ok"] is True and dev(EE)["zero_done"]["start_unix"] == 946685000
    # 차례: 갱신 알림 → 셀 문턱 → 교정 → 영점. 교정 명령이 걸려 있으면 그것이 끝난 뒤에
    t += 2000 * S
    zfile(EE, t)
    os.makedirs(lora_rx.THR_DIR, exist_ok=True)
    with open(lora_rx._thr_path(EE), "w", encoding="utf-8") as f:
        json.dump({"off_mv": 3000, "on_mv": 3200, "lte_mv": 3000, "set_ms": t}, f)
    with open(lora_rx._cal_path(EE), "w", encoding="utf-8") as f:
        json.dump({"fields": {"zero_mode": 15, "flow_src": 1}, "set_ms": t}, f)
    real = lora_rx._ota_offer_line
    lora_rx._ota_offer_line = lambda eui, now_ms: "C,OTA"
    try:
        _, rep = lte(EE, t + 10 * S, (9, cook(50)))
    finally:
        lora_rx._ota_offer_line = real
    assert c_lines(rep) == ["C,OTA"] and dev(EE)["zero_want"]["sent_n"] == 0  # 줄은 안 실려도 파일은 봄
    _, rep = lte(EE, t + 20 * S, (9, cook(51)))
    assert c_lines(rep)[0].startswith("C,09") and len(c_lines(rep)) == 1
    _, rep = lte(EE, t + 30 * S, (9, cook(52)))
    assert c_lines(rep)[0].startswith("C,050D") and len(c_lines(rep)) == 1    # 교정
    _, rep = lte(EE, t + 40 * S, (9, cook(53)))
    assert not c_lines(rep) and dev(EE)["zero_want"]["sent_n"] == 0, "셀 문턱 · 교정이 2분 쉬는 틈에도 영점은 교정이 끝날 때까지 안 나감"
    assert dev(EE)["zero_want"]["waiting"] == "cal" and saved(EE)["zero_want"]["waiting"] == "cal" and saved(EE)["cal_want"]["sent_n"] == 1   # 페이지가 읽는 파일에도 바로
    os.remove(lora_rx._thr_path(EE))
    _, rep = lte(EE, t + 50 * S, (4, cal2(0x3000, flow_src=1, zero_mode=15, zero_pa=4.8, zero_src=4)))   # 교정 들어감 → 그 대답에 영점
    assert c_lines(rep) == [ZLINE] and not os.path.exists(lora_rx._cal_path(EE)) and dev(EE)["zero_want"]["sent_n"] == 1
    assert "waiting" not in dev(EE)["zero_want"] and saved(EE)["zero_want"]["sent_n"] == 1
    # 취소: 파일을 지우면 걸린 것 정리 + 이력. 그 뒤 온 결과 기록은 '끝'으로 안 적음
    done = dict(dev(EE)["zero_done"])
    os.remove(lora_rx._zero_path(EE))
    lte(EE, t + 60 * S, (9, ev_zero(45, NOW + 66060, 4.8, 5.0, 4, 0, 0.0, 5.0, 0.1, 3)))
    assert dev(EE)["zero_want"] is None and dev(EE)["zero_done"] == done
    h = hist(EE)
    assert [x["kind"] for x in h[-2:]] == ["zero", "zero_cancelled"] and "command" not in h[-2] and h[-1]["reason"] == "removed" and h[-1]["sent_n"] == 1
    # 다시 적으면(set_ms 다름) 앞 것은 replaced · 새 것은 1번째부터
    t += 2000 * S
    zfile(EE, t, who="a")
    lte(EE, t + 10 * S, (9, cook(60)))
    zfile(EE, t + 20 * S, who="b")
    _, rep = lte(EE, t + 30 * S, (9, cook(61)))
    assert c_lines(rep) == [ZLINE] and dev(EE)["zero_want"]["who"] == "b" and dev(EE)["zero_want"]["sent_n"] == 1 and dev(EE)["zero_want"]["first_sent_ms"] == t + 30 * S
    k = [(x["kind"], x.get("who"), x.get("reason")) for x in hist(EE)[-5:]]
    assert k == [("zero_set", "a", None), ("zero_sent", "a", None), ("zero_cancelled", "a", "replaced"), ("zero_set", "b", None), ("zero_sent", "b", None)], k
    # 깨진 파일 → 걸린 것을 거둠 (invalid) · 안 보냄
    with open(lora_rx._zero_path(EE), "w", encoding="utf-8") as f:
        f.write("[1, 2")
    _, rep = lte(EE, t + 300 * S, (9, cook(62)))
    assert not c_lines(rep) and dev(EE)["zero_want"] is None and hist(EE)[-1]["kind"] == "zero_cancelled" and hist(EE)[-1]["reason"] == "invalid"
    os.remove(lora_rx._zero_path(EE))


def test_remote_zero_blocked_and_page():
    """옛 펌웨어(형식 1 보고)엔 0A 를 안 보냄 — zero_want.blocked · 로그 한 줄 · 풀리면 나감. 페이지 도구 zero_now · get_meter"""
    ms = meter_server
    t = T0 + 80000 * S
    import inspect
    assert list(inspect.signature(ms.zero_now).parameters) == ["dev_eui", "cancel", "who", "why"]
    lte(EF, t, (4, cal1(0)))
    r = ms.zero_now(EF.upper(), who="  유섭\n", why="x" * 300)
    assert r["ok"] and r["want"]["who"] == "유섭" and len(r["want"]["why"]) == 200 and isinstance(r["want"]["set_ms"], int) and list(r["want"]) == ["set_ms", "who", "why"]
    assert "형식 1" in r["blocked"] and "0A" in r["blocked"] and r["blocked"] == lora_rx._zero_blocked(dev(EF)["cal"])
    g = ms.get_meter()["devices"][EF]
    assert g["zero_file"] == r["want"] and g["zero_file_blocked"] == r["blocked"] and g["zero_want"] is None      # 수신기가 아직 안 봄
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        for i in range(3):
            _, rep = lte(EF, t + (10 + 200 * i) * S, (9, cook(1 + i)))
            assert not c_lines(rep)
    zw = dev(EF)["zero_want"]
    assert zw["blocked"] == r["blocked"] and zw["sent_n"] == 0 and len([x for x in buf.getvalue().splitlines() if "영점 명령" in x and "안 보냄" in x]) == 1
    assert [x["kind"] for x in hist(EF)] == ["first_report", "zero_set", "zero_blocked"] and hist(EF)[2]["reason"] == r["blocked"]
    assert ms.get_meter()["devices"][EF]["zero_want"]["blocked"] == r["blocked"]
    _, rep = lte(EF, t + 1000 * S, (4, cal2(0, zero_pa=1.0, zero_src=1)))    # 펌웨어를 올림 → 형식 2 → 풀려서 그 대답에 나감
    assert c_lines(rep) == [ZLINE] and "blocked" not in dev(EF)["zero_want"] and ms.get_meter()["devices"][EF]["zero_file_blocked"] is None
    assert ms.zero_now(EF, cancel=True) == {"ok": True, "want": None} and not has_zfile(EF) and ms.zero_now(EF, cancel=True)["ok"]
    lte(EF, t + 1100 * S, (9, cook(9)), signed=False)                        # 서명 없는 길의 보고에서도 취소를 알아챔
    assert dev(EF)["zero_want"] is None and hist(EF)[-1]["kind"] == "zero_cancelled"
    # 틀린 입력 · 안 준 who · why 는 파일에도 없음 · 다른 명령 파일과 안 섞임
    assert ms.zero_now("xyz")["ok"] is False and "want" not in ms.zero_now("xyz")
    r = ms.zero_now(EG)
    assert r["ok"] and list(r["want"]) == ["set_ms"] and "blocked" not in r and lora_rx._zero_want(EG) == r["want"]
    assert ms.set_batt_thr(EG, 3000, 3200, 3000)["ok"] and ms.set_cal(EG, report=True)["ok"]
    assert ms._thr_file(EG)["off_mv"] == 3000 and ms._cal_file(EG)["report"] is True and ms._zero_file(EG) == r["want"]
    assert not [x for x in os.listdir(ms.CMD_DIR) if x.endswith(".tmp")]
    for fn in (lambda: ms.set_batt_thr(EG, cancel=True), lambda: ms.set_cal(EG, cancel=True), lambda: ms.zero_now(EG, cancel=True)):
        assert fn()["ok"]
    # get_meter: 약속한 열쇠가 기기마다 다 있음
    for d in ms.get_meter()["devices"].values():
        assert {"sens", "zero_want", "zero_done", "zero_file", "zero_last", "cal", "cal_want", "cal_done", "cal_file", "cal_file_blocked", "cal_history",
                "zero_file_blocked", "events"} <= set(d)


def test_udp():
    """UDP 길 한 바퀴 (handle_udp → handle_lte): 서명된 대답 패킷에 C,0A 가 실리고, 결과 기록이 UDP 로 오면 끝"""
    g = lora_rx.gm_udp
    eui, k = bytes.fromhex(EG), g.derive(bytes((5 * i + 1) & 0xFF for i in range(32)))   # 시험용 키
    t = T0 + 90000 * S

    def udp(ctr, now_ms, port, hx):
        pkt = g.seal(k, False, 0, eui, ctr, g.pack_items([(port, bytes.fromhex(hx))]))
        out = lora_rx.handle_udp(pkt, now_ms, {eui: k})
        assert len(out) == 1, out
        plain = g.open_(k, True, out[0], pkt[-g.TAG:])
        assert plain is not None and plain[0] == 0, plain
        return plain[2:].decode("ascii").splitlines()

    zfile(EG, t)
    lines = udp(7001, t + 1 * S, 9, cook(1))
    assert lines[0] == ZLINE and dev(EG)["zero_want"]["sent_n"] == 1, lines
    lines = udp(7002, t + 31 * S, 9, ev_zero(2, (t + 31 * S) // 1000, None, None, 0, 1, None, 2.0, 0.1, 3))   # SDP810 없는 판: 늘 거절
    assert not c_lines(lines) and not has_zfile(EG)
    zd = dev(EG)["zero_done"]
    assert (zd["ok"], zd["result_name"], zd["old_pa"], zd["new_pa"], zd["method_name"]) == (False, "SDP810 값이 없음", None, None, "안 해 봄")


def main():
    steps = []
    try:
        for label, fn in (("proto_A 시험 벡터 → events · CSV · 읽는 글 · 모르는 종류", test_vectors),
                          ("종류 8 · 9 → sens (ok · mismatch · both_bad) · 한 줄로 이음 · 기록 없이 사라지면 풀림", test_sens),
                          ("종류 10 · 11 → 교정 이력 zero · cal_event · 다시 와도 한 번 · zero_last", test_zero_history),
                          ("원격 영점: C,0A,40BA(UDP 길만) · 2분 간격 · 명령 뒤 결과가 오면 끝 (잡음)", test_remote_zero),
                          ("원격 영점: 거절돼도 끝 · 시계 · 차례(갱신 → 문턱 → 교정 → 영점) · 취소 · 바뀜", test_remote_zero_refused),
                          ("원격 영점: 옛 펌웨어엔 안 보냄 · 페이지 도구 zero_now · get_meter 열쇠", test_remote_zero_blocked_and_page),
                          ("UDP 길 한 바퀴 — 서명된 대답에 C,0A", test_udp)):
            fn()
            steps.append(label)
            print("통과:", label, flush=True)
        assert REPO_TOKEN_WAS or not os.path.exists(REPO_TOKEN), "저장소에 lte_token.txt 가 생김"
    finally:
        shutil.rmtree(TMP, ignore_errors=True)
    print(f"모두 통과 ({len(steps)}묶음)")


if __name__ == "__main__":
    main()
