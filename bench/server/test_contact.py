#!/usr/bin/env python3
"""연락 간격 (12/17 셋째 묶음 — proto_B 3절: LTE 전용 판은 묶음이 실패할 때마다 다음 묶음을 1 → 2 → 4 → 6시간으로 늦춤) 수신기 쪽 시험 — lora_rx.py:
  contact_state 표 (min · hourly · backoff) · 페이지 서버(meter_server.py _contact_state)와 같은 답
  간격 늘리기를 켠 LTE 전용 기기: expect_gap_s 3600 → 3600 → 7200 → 14400 → 21600, contact ok → late → lost(7시간)
  LoRa 로 매분 오는 기기(PCB3_2): 전과 같음 (3분 · 추적 사건 글 그대로) · 간격 늘리기 알림이 없는 한 시간 묶음 기기: 전과 같은 75분
  추적 사건: 한 시간 묶음 기기는 평소 묶음마다 '끊겼었음'을 안 냄 · 늦게 오면 '늦게 들어옴' · 7시간 넘으면 '끊겼었음'
  받은 순번 시계: 간격 늘리기로 조용했던 시간은 '이어진 연락'으로 안 셈 — 돌아온 첫 줄에서 빈 칸을 안 건너뜀 · hold 도 안 풀림

    python3 bench/server/test_contact.py      # 그냥 돌리면 됨 (pytest 없이, assert 만)

test_cal.py 처럼 lora_rx.py 등을 임시 폴더로 복사해 거기서 불러옴. 기록도 임시 폴더에만 씀.
"""
import base64
import contextlib
import importlib.util
import io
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
TMP = tempfile.mkdtemp(prefix="contact_test_")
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
    class FastMCP:
        def __init__(self, *a, **k):
            pass

        def tool(self, *a, **k):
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
lora_rx.ACK_HOLD_MS = 0              # 받은 순번: 새로 세기 시작한 기기의 3시간 기다림은 그 시험(test_ack_hold)에서만 켬

T0 = int(time.mktime((2026, 12, 17, 6, 0, 0, 0, 0, -1)) * 1000)
S = 1000
MIN = 60 * S
H = 60 * MIN


def rep(seq, unix_s, flags=0):
    return (1, struct.pack(">BHIIHhhhHBH", 1, seq & 0xFFFF, unix_s, 12345, 250, 2800, 100, 215, 51325, 140, flags).hex())


def ev14(eseq, t, sf=0x60, fails=0, streak=0, code=0xFF, data=0xFF, err=0xFFFF, csq=14, on_s=60):
    """LTE 연결 요약 — sf 비트 5(0x20) = 간격 늘리기를 켠 빌드"""
    return (9, struct.pack(">BBHIHBBBBHBBH", 1, 14, eseq, t, fails, streak, sf, code, data, err, csq, 0xFF, on_s).hex())


def lte(eui, now_ms, *lines):
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        return lora_rx.handle_lte("".join(f"{eui},{p},{h}\n" for p, h in lines), now_ms=now_ms, signed=True)


def lora(eui, now_ms, port, hx):
    return lora_rx.handle_event("up", {"deviceInfo": {"devEui": eui, "deviceName": "pcb3-2-" + eui[-2:]}, "fPort": port,
                                       "data": base64.b64encode(bytes.fromhex(hx)).decode(), "fCnt": 1,
                                       "rxInfo": [{"rssi": -70, "snr": 9.5}]}, now_ms=now_ms, via="lora")


def batch(eui, t, seqs):
    """LTE 묶음 하나: 1분 보고 여러 줄이 2초 간격으로 (보고 시각 = 그때 맥 시각)"""
    out = []
    for i, s in enumerate(seqs):
        out = lte(eui, t + 2 * S * i, rep(s, (t + 2 * S * i) // 1000))[1]
    return out


def dev(eui):
    return lora_rx._devices[eui]


def ct(eui, now_ms):
    return lora_rx.contact_of(dev(eui), now_ms)


def page(eui, now_ms):
    """페이지 서버 get_meter 를 '지금 = now_ms' 로 부름 → 그 기기 칸"""
    real = meter_server.time
    meter_server.time = types.SimpleNamespace(time=lambda: now_ms / 1000)
    try:
        return meter_server.get_meter(0)["devices"][eui]
    finally:
        meter_server.time = real


def track_kinds(eui, since_ms=0):
    return [(e["kind"], e["text"]) for e in dev(eui)["track"]["events"] if e["ms"] >= since_ms and (e["kind"].endswith("_back") or e["kind"].endswith("_late"))]


def test_schedule():
    """contact_state 표 — 마지막 연락 뒤 흐른 분 → (예상 간격, 상태, 놓친 수)"""
    cs = lora_rx.contact_state
    st = {"ms": T0, "lora_ms": None, "lte_ms": T0, "mode": "backoff"}
    want = [(0, 3600, "ok", 0), (60, 3600, "ok", 0), (75, 3600, "ok", 0),        # 한 시간 묶음 + 15분까지는 제때
            (76, 3600, "late", 1), (135, 3600, "late", 1),                       # 하나 놓침 — 계량기는 1시간 뒤(2시간째) 다시
            (136, 7200, "late", 2), (255, 7200, "late", 2),                      # 둘 놓침 — 다음은 2시간 뒤(4시간째)
            (256, 14400, "late", 3), (419, 14400, "late", 3),                    # 셋 놓침 — 다음은 4시간 뒤(8시간째)
            (420, 14400, "lost", 3), (495, 14400, "lost", 3),                    # 7시간 넘으면 끊김
            (496, 21600, "lost", 4), (855, 21600, "lost", 4), (856, 21600, "lost", 5), (3000, 21600, "lost", 10)]   # 그 뒤로 6시간마다
    for m, gap, state, missed in want:
        r = cs(st, T0 + m * MIN)
        assert (r["expect_gap_s"], r["contact"], r["missed"], r["mode"], r["age_s"]) == (gap, state, missed, "backoff", m * 60), (m, r)
    assert [cs(st, T0 + m * MIN)["next_ms"] - T0 for m in (0, 76, 136, 256, 496, 856)] == [1 * H, 2 * H, 4 * H, 8 * H, 14 * H, 20 * H]
    assert list(lora_rx.CONTACT_BO_S) == [3600 * h for h in (1, 1, 2, 4, 6)] and report_decode.LTE_BACKOFF_H == [1, 2, 4, 6]   # 펌웨어 표 (이어진 실패 수 0 · 1 → 1시간 …)
    # 한 시간 묶음 · 간격 늘리기 없음: 전과 같이 75분 (늦음 없이 바로 끊김)
    st["mode"] = "hourly"
    assert [(cs(st, T0 + m * MIN)["expect_gap_s"], cs(st, T0 + m * MIN)["contact"]) for m in (0, 75, 76, 500)] == \
        [(3600, "ok"), (3600, "ok"), (3600, "lost"), (3600, "lost")]
    assert [cs(st, T0 + m * MIN)["missed"] for m in (75, 76, 135, 136, 500)] == [0, 1, 1, 2, 8]
    # 매분: 전과 같이 3분
    st["mode"] = "min"
    assert [(cs(st, T0 + x)["expect_gap_s"], cs(st, T0 + x)["contact"]) for x in (0, 3 * MIN, 3 * MIN + 1, 7 * H)] == \
        [(60, "ok"), (60, "ok"), (60, "lost"), (60, "lost")]
    assert lora_rx.CONTACT_MIN_LIMIT_MS == lora_rx.TRACK_GAP_MS == 3 * MIN and lora_rx.ACK_CONTACT_MS == 75 * MIN
    # 모르는 방식 = 매분 · 상태가 없으면 값도 없음 · 시각이 앞이어도(맥 시계가 뒤로 감) 예외 없음
    assert cs({"ms": T0, "mode": "weird"}, T0 + 4 * MIN)["contact"] == "lost" and cs({"ms": T0}, T0)["mode"] == "min"
    none = {"expect_gap_s": None, "contact": None, "age_s": None, "missed": None, "next_ms": None, "mode": None}
    assert cs(None, T0) == none and cs({}, T0) == none and cs({"ms": None, "mode": "backoff"}, T0) == none
    assert cs({"ms": T0, "mode": "backoff"}, T0 - 5 * H)["contact"] == "ok"
    # 페이지 서버와 같은 값 · 같은 식
    ms = meter_server
    for n in ("CONTACT_MIN_S", "CONTACT_MIN_LIMIT_MS", "CONTACT_HOUR_S", "CONTACT_SLACK_S", "CONTACT_BO_S", "CONTACT_LOST_S", "CONTACT_LORA_MS", "CONTACT_MODES"):
        assert getattr(ms, n) == getattr(lora_rx, n), n
    for mode in ("min", "hourly", "backoff", None, "x"):
        for st_ in ({"ms": T0, "mode": mode}, {"ms": float(T0) + 0.5, "mode": mode, "lora_ms": 1}, {"mode": mode}, {"ms": True, "mode": mode}):
            for m in list(range(0, 1000, 7)) + [75, 76, 135, 136, 255, 256, 419, 420, 495, 496, 100000]:
                assert ms._contact_state(st_, T0 + m * MIN) == cs(st_, T0 + m * MIN), (st_, m)
            assert ms._contact_state(st_, T0 + 3 * MIN + 1) == cs(st_, T0 + 3 * MIN + 1)


def test_backoff_device():
    """간격 늘리기를 켠 LTE 전용 기기 (PCB3_3): 종류 14 가 알림 → 묶음을 놓칠 때마다 1 → 1 → 2 → 4 → 6시간, 7시간 넘어야 끊김"""
    eui, t = "5f6d85a430cf0001", T0
    batch(eui, t, [1, 2, 3])
    assert dev(eui)["contact_st"] == {"ms": t + 4 * S, "lora_ms": None, "lte_ms": t + 4 * S, "mode": "min"}   # 아직 모름 — 전과 같이 매분으로 봄
    lte(eui, t + 6 * S, ev14(0, t // 1000, sf=0x60))                          # 요약: 간격 늘리기를 켠 빌드 · UDP
    assert dev(eui)["contact_st"]["mode"] == "backoff" and dev(eui)["lte_sum"]["backoff_on"] is True
    last = t + 6 * S
    for m, gap, state in ((1, 3600, "ok"), (74, 3600, "ok"), (76, 3600, "late"), (137, 7200, "late"), (257, 14400, "late"),
                          (421, 14400, "lost"), (497, 21600, "lost")):
        r = ct(eui, last + m * MIN)
        assert (r["expect_gap_s"], r["contact"]) == (gap, state), (m, r)
        g = page(eui, last + m * MIN)                                        # 페이지가 받는 값
        assert (g["expect_gap_s"], g["contact"]) == (gap, state) and g["contact_st"]["mode"] == "backoff" and g["contact_st"]["ms"] == last, (m, g)
        assert g["contact_st"]["age_s"] == m * 60 and g["contact_st"]["missed"] == r["missed"] and g["contact_st"]["next_ms"] == r["next_ms"]
    assert "expect_gap_s" not in dev(eui) and "contact" not in dev(eui)       # 흐르는 값이라 수신기 파일에는 안 적음
    # 평소: 한 시간마다 묶음 — '끊겼었음' · '늦게 들어옴' 사건이 안 생김 (전엔 묶음마다 60분 끊겼었음)
    seq = 4
    for k in range(1, 6):
        batch(eui, t + k * H, [seq, seq + 1, seq + 2])
        seq += 3
        assert ct(eui, t + k * H + 30 * MIN)["contact"] == "ok" and dev(eui)["contact_st"]["mode"] == "backoff"
    assert track_kinds(eui) == [], track_kinds(eui)
    # 묶음 하나를 놓치고 2시간 10분 만에: 늦게 들어옴 (끊김 아님)
    t1 = t + 5 * H
    t2 = t1 + 130 * MIN
    assert (ct(eui, t2 - S)["contact"], ct(eui, t2 - S)["expect_gap_s"]) == ("late", 3600)
    batch(eui, t2, [seq, seq + 1])
    seq += 2
    assert track_kinds(eui, t2) == [("mcu_late", "보고 전체 늦게 들어옴 — 2.2시간 만에 (묶음 1번 놓침 · 간격 늘리기)"),
                                    ("lte_late", "LTE 늦게 들어옴 — 2.2시간 만에 (묶음 1번 놓침 · 간격 늘리기)")], track_kinds(eui, t2)
    assert ct(eui, t2 + 10 * MIN)["contact"] == "ok" and ct(eui, t2 + 10 * MIN)["expect_gap_s"] == 3600   # 돌아오면 다시 1시간
    # 6시간 간격까지 늘어난 뒤(8시간 만에) 돌아옴: 끊겼었음
    t3 = t2 + 8 * H
    assert ct(eui, t3 - S)["contact"] == "lost"
    batch(eui, t3, [seq, seq + 1])
    seq += 2
    assert track_kinds(eui, t3) == [("mcu_back", "보고 전체 다시 들어옴 — 8.0시간 끊겼었음"), ("lte_back", "LTE 다시 들어옴 — 8.0시간 끊겼었음")]
    # 6시간 50분 만에 (간격이 6시간까지 늘어난 채): 아직 '늦음'
    t4 = t3 + 6 * H + 50 * MIN
    assert (ct(eui, t4 - S)["contact"], ct(eui, t4 - S)["expect_gap_s"]) == ("late", 14400)
    batch(eui, t4, [seq])
    assert [k for k, _ in track_kinds(eui, t4)] == ["mcu_late", "lte_late"] and "묶음 3번 놓침" in track_kinds(eui, t4)[0][1]
    # 요약이 '간격 늘리기 안 켬'으로 바뀌면(다른 빌드를 구움) 한 시간 묶음 기기로 — 묶음으로 오던 기기라 hourly
    lte(eui, t4 + 10 * S, ev14(9, t4 // 1000, sf=0x40))
    assert dev(eui)["contact_st"]["mode"] == "hourly" and ct(eui, t4 + 76 * MIN)["contact"] == "lost"


def test_lora_device_unchanged():
    """PCB3_2 (LoRa 매분 + LTE 한 시간 묶음 · 간격 늘리기 없음): 방식 min · 3분 · 추적 사건 글 — 전과 같음"""
    eui, t = "70b3d57ed0320001", T0 + 100 * H
    seq = 0
    for m in range(0, 241):                                                  # 4시간: LoRa 는 매분, LTE 는 한 시간마다 그 시간 것을 다시 (이미 받은 것)
        seq += 1
        lora(eui, t + m * MIN, *rep(seq, (t + m * MIN) // 1000))
        if m % 60 == 30:
            for i in range(3):
                lte(eui, t + m * MIN + (5 + i) * S, rep(seq - 2 + i, (t + (m - 2 + i) * MIN) // 1000))
            assert dev(eui)["contact_st"]["mode"] == "min"                   # LTE 로 온 순간에도 (LoRa 가 한 시간 안에 왔음)
    last = t + 240 * MIN
    st = dev(eui)["contact_st"]
    assert st["mode"] == "min" and st["ms"] == last and st["lora_ms"] == last and st["lte_ms"] == t + 210 * MIN + 7 * S
    assert dev(eui)["track"]["paths"]["lte"]["hourly"] is True                # LTE 길은 묶음으로 오지만 기기는 매분 오는 기기
    assert [(ct(eui, last + x)["expect_gap_s"], ct(eui, last + x)["contact"]) for x in (MIN, 3 * MIN, 3 * MIN + S, 2 * H, 8 * H)] == \
        [(60, "ok"), (60, "ok"), (60, "lost"), (60, "lost"), (60, "lost")]
    g = page(eui, last + 4 * MIN)
    assert (g["expect_gap_s"], g["contact"], g["contact_st"]["mode"]) == (60, "lost", "min")
    # 추적 사건: LTE 길은 전과 같이 묶음마다 '60분 끊겼었음' (LoRa · 보고 전체는 사건 없음)
    assert track_kinds(eui) == [("lte_back", "LTE 다시 들어옴 — 60분 끊겼었음")] * 3, track_kinds(eui)
    # 종류 14 가 와도 (PCB3_2 빌드는 간격 늘리기 안 켬 = 비트 5 꺼짐) 그대로 · 켰다고 와도 LoRa 가 오는 동안은 매분
    lora(eui, last + 10 * S, *ev14(0, last // 1000, sf=0x40))
    assert dev(eui)["contact_st"]["mode"] == "min" and dev(eui)["lte_sum"]["backoff_on"] is False
    lora(eui, last + 20 * S, *ev14(1, last // 1000, sf=0x60))
    lora(eui, last + MIN, *rep(seq + 1, (last + MIN) // 1000))
    assert dev(eui)["contact_st"]["mode"] == "min"
    # LoRa 가 5분 비면: 전과 같은 글 (분으로)
    t2 = last + 6 * MIN
    lora(eui, t2, *rep(seq + 2, t2 // 1000))
    assert track_kinds(eui, t2) == [("mcu_back", "보고 전체 다시 들어옴 — 5분 끊겼었음"), ("lora_back", "LoRa 다시 들어옴 — 5분 끊겼었음")]
    # 받은 순번 시계의 한도도 전과 같은 75분
    assert lora_rx._ack_contact_ms(dev(eui)) == 75 * MIN


def test_hourly_without_backoff():
    """간격 늘리기 알림이 없는 LTE 전용 기기 (옛 펌웨어): 묶음 간격을 두 번 본 뒤 hourly — 전과 같은 75분, 늦음 없이 끊김"""
    eui, t = "5f6d85a430cf0002", T0 + 200 * H
    seq = 0
    for k in range(6):
        batch(eui, t + k * H, [seq + 1, seq + 2, seq + 3])
        seq += 3
        assert dev(eui)["contact_st"]["mode"] == ("min" if k < 2 else "hourly"), k
    # 가리기 전(묶음 2 · 3번째)에는 전과 같이 '60분 끊겼었음', 가린 뒤에는 평소 묶음에 사건 없음
    assert track_kinds(eui) == [("mcu_back", "보고 전체 다시 들어옴 — 60분 끊겼었음"), ("lte_back", "LTE 다시 들어옴 — 60분 끊겼었음")] * 2, track_kinds(eui)
    last = dev(eui)["contact_st"]["ms"]
    assert [(ct(eui, last + m * MIN)["expect_gap_s"], ct(eui, last + m * MIN)["contact"]) for m in (10, 75, 76, 200)] == \
        [(3600, "ok"), (3600, "ok"), (3600, "lost"), (3600, "lost")]
    assert page(eui, last + 76 * MIN)["contact"] == "lost" and page(eui, last + 76 * MIN)["expect_gap_s"] == 3600
    t2 = t + 5 * H + 3 * H
    batch(eui, t2, [seq + 1])
    assert track_kinds(eui, t2) == [("mcu_back", "보고 전체 다시 들어옴 — 3.0시간 끊겼었음"), ("lte_back", "LTE 다시 들어옴 — 3.0시간 끊겼었음")]
    # 추적을 새로 시작해도(track_reset) 가린 방식은 이어 감
    dev(eui).pop("track")
    batch(eui, t2 + H, [seq + 2])
    assert dev(eui)["contact_st"]["mode"] == "hourly"
    # LoRa 가 오기 시작하면 매분으로
    lora(eui, t2 + H + MIN, *rep(seq + 3, (t2 + H + MIN) // 1000))
    assert dev(eui)["contact_st"]["mode"] == "min"


def test_seed_and_page_match():
    """contact_st 가 아직 없는 기기 (이 기능 전부터 받던 기기): 추적 기록으로 지어냄 — 수신기와 페이지 서버가 같은 답"""
    ms = meter_server
    burst = lambda t, n: [[t + k * H, t + k * H + 4 * S] for k in range(n)]
    devs = {
        "lte_only_hourly": {"track": {"paths": {"mcu": {"last_ms": T0 + 3 * H}, "lte": {"last_ms": T0 + 3 * H, "hourly": True, "bursts": burst(T0, 4)}}}},
        "lte_only_backoff": {"lte_sum": {"backoff_on": True}, "track": {"paths": {"mcu": {"last_ms": T0 + 3 * H}, "lte": {"last_ms": T0 + 3 * H, "hourly": False, "bursts": burst(T0, 1)}}}},
        "pcb3_2": {"lte_sum": {"backoff_on": False}, "track": {"paths": {"mcu": {"last_ms": T0 + 3 * H}, "lora": {"last_ms": T0 + 3 * H}, "lte": {"last_ms": T0 + 3 * H - 20 * MIN, "hourly": True, "bursts": burst(T0, 4)}}}},
        "lora_stopped": {"track": {"paths": {"mcu": {"last_ms": T0 + 3 * H}, "lora": {"last_ms": T0 + H}, "lte": {"last_ms": T0 + 3 * H, "hourly": True, "bursts": burst(T0, 4)}}}},
        "lte_few_bursts": {"track": {"paths": {"mcu": {"last_ms": T0 + H}, "lte": {"last_ms": T0 + H, "hourly": False, "bursts": burst(T0, 2)}}}},
        "nothing": {}, "no_paths": {"track": {"paths": {}}}, "bad": {"track": 5, "contact_st": 7},
        "has_state": {"contact_st": {"ms": T0 + 3 * H, "lora_ms": None, "lte_ms": T0 + 3 * H, "mode": "backoff"}, "track": {"paths": {"mcu": {"last_ms": T0}}}},
    }
    want = {"lte_only_hourly": "hourly", "lte_only_backoff": "backoff", "pcb3_2": "min", "lora_stopped": "hourly", "lte_few_bursts": "min",
            "nothing": None, "no_paths": None, "bad": None, "has_state": "backoff"}
    for name, d in devs.items():
        for m in (0, 2, 4, 74, 76, 140, 300, 430, 600):
            a, b = lora_rx.contact_of(d, T0 + 3 * H + m * MIN), ms._contact_of(d, T0 + 3 * H + m * MIN)
            assert a == b and a["mode"] == want[name], (name, m, a, b)
        assert "contact_st" not in d or name in ("has_state", "bad")          # 보기만 하고 기기 칸은 안 바꿈
    assert lora_rx.contact_of(devs["nothing"], T0)["contact"] is None


def _ack(eui):
    return dev(eui)["ack"]


def test_ack_backoff_no_skip():
    """받은 순번: 간격 늘리기로 조용했던 시간은 빈 칸 시계에 안 셈 — 6시간 만에 돌아온 첫 줄에서 빈 칸을 안 건너뜀 (계량기는 돌아오면 S 뒤를 다 다시 보냄)"""
    eui, t = "5f6d85a430cf0003", T0 + 400 * H
    lte(eui, t - S, ev14(0, t // 1000, sf=0x60))
    batch(eui, t, range(1, 11))                                              # #1–#10
    batch(eui, t + H, range(12, 21))                                         # #12–#20 — #11 이 길에서 빠짐
    ak = _ack(eui)
    assert ak["s"] == 10 and ak["front"] == [10, 12] and dev(eui)["contact_st"]["mode"] == "backoff"
    seq = 21
    for k in range(2, 6):                                                    # 4시간 더 한 시간 묶음 (빈 칸은 그대로 · 아직 6시간 안)
        batch(eui, t + k * H, [seq, seq + 1, seq + 2])
        seq += 3
    assert ak["s"] == 10 and not ak.get("skips")
    front0 = ak["front_ms"]
    # 간격 늘리기: 6시간 10분 조용 → 돌아옴. 빈 칸이 생긴 지 10시간이 넘었지만 건너뛰면 안 됨
    t2 = t + 5 * H + 6 * H + 10 * MIN
    c = ct(eui, t2 - S)
    assert c["contact"] == "late" and c["expect_gap_s"] == 14400 and lora_rx._ack_contact_ms(dev(eui)) == 75 * MIN < c["expect_gap_s"] * 1000
    assert t2 - front0 > lora_rx.ACK_SKIP_MS
    rep_lines = batch(eui, t2, [seq, seq + 1])
    seq += 2
    assert ak["s"] == 10 and not ak.get("skips") and ak["front"] == [10, 12] and ak["front_ms"] == t2, ak   # 시계를 새로
    assert [x for x in rep_lines if x.startswith("A,")] in ([], [lora_rx.ack_line(10)])                    # 알리는 값은 여전히 #10
    # 그 뒤로도 2 · 4 · 6 · 6시간 간격으로만 옴 (망이 나쁨) — 30시간이 지나도 건너뛰지 않음
    tt = t2
    for gap_h in (2, 4, 6, 6, 6, 6):
        tt += gap_h * H
        batch(eui, tt, [seq, seq + 1])
        seq += 2
        assert ak["s"] == 10 and not ak.get("skips"), (gap_h, ak)
    # 계량기가 #11 을 다시 보내면 빈 칸이 메워짐
    lte(eui, tt + 10 * S, rep(11, (t + 30 * S) // 1000))
    assert ak["s"] == seq - 1 and ak.get("front") is None and not ak.get("skips")
    # 견줌: 연락이 한 시간마다 이어진 채 6시간 그대로인 빈 칸은 전처럼 건너뜀 (간격 늘리기 기기라고 건너뛰기가 꺼진 것은 아님)
    t3 = tt + H
    batch(eui, t3, [seq + 1, seq + 2])                                       # #seq 가 빠짐
    gap = seq
    seq += 3
    for k in range(1, 7):
        assert ak["s"] == gap - 1 and not ak.get("skips"), k
        batch(eui, t3 + k * H, [seq])
        seq += 1
    assert ak.get("skips") == 1 and ak["s"] == seq - 1


def test_ack_hold():
    """받은 순번: 새로 세기 시작한 기기의 hold(3시간)도 조용했던 시간을 안 셈 — 간격 늘리기에서 돌아온 직후엔 안 풀림"""
    lora_rx.ACK_HOLD_MS = 3 * H
    try:
        eui, t = "5f6d85a430cf0004", T0 + 600 * H
        lte(eui, t - S, ev14(0, t // 1000, sf=0x60))
        assert [x for x in batch(eui, t, [500, 501]) if x.startswith("A,")] == [] and _ack(eui)["hold"] is True
        batch(eui, t + H, [502])
        batch(eui, t + 2 * H, [503])                                         # 2시간째 — 아직 hold
        t2 = t + 2 * H + 5 * H                                               # 5시간 조용 (묶음을 놓쳐 2 · 4시간으로 늦춘 것)
        out = batch(eui, t2, [504])
        assert _ack(eui).get("hold") is True and _ack(eui)["hold_ms"] == t2 and not [x for x in out if x.startswith("A,")]   # 시작한 지 7시간이지만 안 풀림
        batch(eui, t2 + H, [505])
        batch(eui, t2 + 2 * H, [506])
        assert _ack(eui).get("hold") is True
        out = batch(eui, t2 + 3 * H, [507])                                  # 돌아온 뒤 3시간 이어짐 → 풀림
        assert not _ack(eui).get("hold") and [x for x in out if x.startswith("A,")] == [lora_rx.ack_line(507)]
    finally:
        lora_rx.ACK_HOLD_MS = 0


def main():
    steps = []
    try:
        for label, fn in (("contact_state 표 · 페이지 서버와 같은 식", test_schedule),
                          ("간격 늘리기 LTE 전용 기기: 3600 → 21600 · ok · late · lost · 추적 사건", test_backoff_device),
                          ("LoRa 기기(PCB3_2)는 전과 같음", test_lora_device_unchanged),
                          ("간격 늘리기 알림이 없는 한 시간 묶음 기기는 전과 같은 75분", test_hourly_without_backoff),
                          ("contact_st 없는 기기 — 추적 기록으로 · 페이지 서버와 같은 답", test_seed_and_page_match),
                          ("받은 순번: 간격 늘리기 동안 빈 칸을 안 건너뜀", test_ack_backoff_no_skip),
                          ("받은 순번: hold 도 조용했던 시간을 안 셈", test_ack_hold)):
            fn()
            steps.append(label)
            print("통과:", label, flush=True)
        assert REPO_TOKEN_WAS or not os.path.exists(REPO_TOKEN), "저장소에 lte_token.txt 가 생김"
    finally:
        shutil.rmtree(TMP, ignore_errors=True)
    print(f"모두 통과 ({len(steps)}묶음)")


if __name__ == "__main__":
    main()
