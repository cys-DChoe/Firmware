#!/usr/bin/env python3
"""이벤트 기록 종류 12–14 (12/17 셋째 묶음 — 펌웨어 둘째 묶음, 약속은 proto_B 1절) 수신기 쪽 시험 — lora_rx.py:
  종류 12 시계 맞춤 → 시각 맞춤 기록 stepped 줄(한 번만 · 새 칸) · clock_last · 안 맞춘 시계로 만든 1분 보고의 시각 고치기
                     (이어진 순번만 · BOOT 에서 멈춤 · 늦게 온 기록 · 표시 없는 줄은 그대로 · lora/timefix-날짜.csv)
  종류 13 켜짐      → lora/boot-history.jsonl (보태기만) · 기기 칸 boot · fw · 판이 바뀌면 fw_change · 이상 재시작 로그
  종류 14 LTE 요약  → 기기 칸 lte_sum · lora/lte-summary-날짜.csv
  읽는 글 (EVENT_TEXT) · 페이지 도구 get_meter (claude-page/meter_server.py — mcp 패키지는 가짜로 대신함)

    python3 bench/server/test_ev12.py         # 그냥 돌리면 됨 (pytest 없이, assert 만)

연락 간격(expect_gap_s · contact)은 test_contact.py. test_cal.py 처럼 lora_rx.py 등을 임시 폴더로 복사해 거기서 불러옴. 기록도 임시 폴더에만 씀.
"""
import base64
import contextlib
import csv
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
TMP = tempfile.mkdtemp(prefix="ev12_test_")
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
    """meter_server.py 가 부르는 mcp 패키지 자리 (도구 함수만 바로 부름)"""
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
assert os.path.dirname(os.path.abspath(lora_rx.__file__)) == SRV

T0 = int(time.mktime((2026, 12, 17, 12, 0, 0, 0, 0, -1)) * 1000)   # 맥 시간대 12/17 12:00
S = 1000
N = T0 // 1000                       # 맞는 시계의 '지금'
Y2K = 946684800                      # 안 맞춘 시계가 시작하는 값
UNSYNC = 1 << report_decode.FLAGS.index("TIME_UNSYNCED")
BOOT = 1 << report_decode.FLAGS.index("BOOT")
DAY = time.strftime("%Y-%m-%d", time.localtime(T0 / 1000))


def rep(seq, unix_s, flags=0):
    """1분 보고 (형식 1, 24 B)"""
    return (1, struct.pack(">BHIIHhhhHBH", 1, seq & 0xFFFF, unix_s, 12345, 250, 2800, 100, 215, 51325, 140, flags).hex())


def ev12(eseq, old, new, unsynced=True, via=2):
    return (9, struct.pack(">BBHIIIBBH", 1, 12, eseq, new, old, new, 1 if unsynced else 0, via, 0xFFFF).hex())


def ev13(eseq, t, reason=0, cause=None, code=0, streak=0, flags=0, pc=0, fw=0x6B239F2B):
    cause = reason if cause is None else cause
    return (9, struct.pack(">BBHIBBBBII", 1, 13, eseq, t, (cause << 4) | reason, code, streak, flags, pc, fw).hex())


def ev14(eseq, t, fails=0, streak=0, sf=0x60, code=0xFF, data=0xFF, err=0xFFFF, csq=14, on_s=360):
    return (9, struct.pack(">BBHIHBBBBHBBH", 1, 14, eseq, t, fails, streak, sf, code, data, err, csq, 0xFF, on_s).hex())


def lte(eui, now_ms, *lines):
    """서명된 UDP 길로 온 것처럼 (handle_udp 가 풀어서 넘기는 모양)"""
    return lora_rx.handle_lte("".join(f"{eui},{p},{h}\n" for p, h in lines), now_ms=now_ms, signed=True)


def lora(eui, now_ms, port, hx):
    return lora_rx.handle_event("up", {"deviceInfo": {"devEui": eui, "deviceName": "gm-" + eui[-4:]}, "fPort": port,
                                       "data": base64.b64encode(bytes.fromhex(hx)).decode(), "fCnt": 1,
                                       "rxInfo": [{"rssi": -70, "snr": 9.5}]}, now_ms=now_ms, via="lora")


def dev(eui):
    return lora_rx._devices[eui]


def rows(eui, seqs=None):
    """recent 의 1분 보고 줄 {순번: 줄}"""
    return {r["seq"]: r for r in dev(eui)["recent"] if r.get("port") == 1 and (seqs is None or r["seq"] in seqs)}


def read_csv(name):
    path = os.path.join(lora_rx.LOG_DIR, name)
    if not os.path.exists(path):
        return [], []
    with open(path, encoding="utf-8-sig", newline="") as f:
        rs = list(csv.reader(f))
    return rs[0], [dict(zip(rs[0], r)) for r in rs[1:]]


def fix_rows(eui):
    return [x for x in read_csv(f"timefix-{DAY}.csv")[1] if x["dev_eui"] == eui]


def sync_rows(eui, kind="stepped"):
    return [x for x in read_csv(f"timesync-{DAY}.csv")[1] if x["dev_eui"] == eui and x["kind"] == kind]


def boot_hist(eui=None):
    try:
        with open(lora_rx.BOOT_HIST, encoding="utf-8") as f:
            out = [json.loads(x) for x in f.read().splitlines()]
    except OSError:
        return []
    return [d for d in out if eui is None or d["eui"] == eui]


def quiet(fn, *a, **k):
    """화면 로그를 잡아서 (결과, 로그 글)"""
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        r = fn(*a, **k)
    return r, buf.getvalue()


def fixes(eui):
    return dev(eui)["timefix"]["fixes"]


# ── 읽는 글 ──
def test_texts():
    text = lambda hx: lora_rx._event_text(report_decode.decode_event(bytes.fromhex(hx)))
    # proto_B 시험 벡터
    assert text("010C01FE692D4F80386D44AC692D4F800102FFFF") == "시계 맞춤 · 안 맞춘 시계였음(켜진 지 5분) · LTE"
    assert text("010C01FF692D4F80692D4FA5692D4F800001FFFF") == "시계 맞춤 · 37초 뒤로 · LoRa"
    assert text("010D0200692D4F8022000213000000006941F2A0") == \
        "켜짐 · 워치독 · 이어진 이상 재시작 2번 · LTE 표식 남음(실패로 셈 · 이어서 1번) · 판 6941F2A0"
    assert text("010D0201692D4F80360201040800C1A46941F2A0") == \
        "켜져 있음(주기) · 켠 까닭 오류(HardFault) · 주소 0x0800C1A4 · 이어진 이상 재시작 1번 · 링 못 씀 · 판 6941F2A0"
    assert text("010E0202692D4F80000505630009000311FF0474") == "LTE 요약 · 실패 5번 · 마지막 연결 끊김(오류 3) · 신호 17 · 간격 6시간 · 켜 둔 19분"
    assert text("010E0203692D4F8000000050FFFFFFFF63FF0B40") == "LTE 요약(주기) · 실패 없음 · 신호 모름 · 켜 둔 48분"
    assert text("010E0204692D4F8000010221F000000016FF005F") == \
        "LTE 요약 · 실패 1번(이어서 2번) · 마지막 LTE 중 재시작(켠 까닭 전원) · 신호 22 · 간격 2시간 · 켜 둔 95초"
    # 부탁받은 예
    assert text(ev12(1, N - 12, N, False, 2)[1]) == "시계 맞춤 · 12초 앞으로 · LTE"
    assert text(ev13(2, N)[1]) == "켜짐 · 전원 · 판 6B239F2B"
    assert text(ev14(3, N, fails=3, streak=3, sf=0x22, code=5, data=0, err=0, csq=14, on_s=360)[1]) == \
        "LTE 요약 · 실패 3번 · 마지막 망 등록 안 됨 · 신호 14 · 간격 4시간 · 켜 둔 6분"
    assert text(ev13(4, N, reason=4, flags=0x09)[1]) == "켜짐 · 소프트웨어 · LTE 표식 남음(안 셈) · 원격 갱신 시험 중 · 판 6B239F2B"
    assert text(ev13(5, N, reason=3, code=1, pc=0x08001234)[1]) == "켜짐 · 오류(Error_Handler) · 주소 0x08001234 · 판 6B239F2B"
    assert text(ev14(6, N, sf=0x00, csq=20, on_s=30)[1]) == "LTE 요약 · 실패 없음 · 신호 20 · 켜 둔 30초"      # 간격 늘리기를 안 켠 판 (PCB3_2)
    for k in (12, 13, 14):
        assert k in lora_rx.EVENT_TEXT and k in lora_rx.EVENT_ACT
    # 펌웨어(C)가 만든 대조 벡터 (tests/host/run.sh → report_vectors.txt 의 T: · B: · N: 줄, 12/17) — 끝값이 섞여 있어도 글이 나옴
    c_vec = {"010c01ae6afac610386d43856afac6100102ffff": "시계 맞춤 · 안 맞춘 시계였음(켜진 지 5초) · LTE",
             "010c01b06afac6106afab8006afac6100002ffff": "시계 맞춤 · 60분 앞으로 · LTE",
             "010d01b86afac73c00000000000000006941f2a0": "켜짐 · 전원 · 판 6941F2A0",
             "010d01b96afac73d3302032b0800c1a56941f2a0": "켜짐 · 오류(HardFault) · 주소 0x0800C1A5 · 이어진 이상 재시작 3번 · LTE 표식 남음(실패로 셈 · 이어서 2번) · 원격 갱신 시험 중 · 판 6941F2A0",
             "010d01ba6afac73e2600010400000000fffffffe": "켜져 있음(주기) · 켠 까닭 워치독 · 이어진 이상 재시작 1번 · 링 못 씀 · 판 FFFFFFFE",
             "010d01bb6afac73f1100fff10000000000000000": "켜짐 · 리셋 핀 · 이어진 이상 재시작 255번 · LTE 표식 남음(안 셈 · 이어서 15번) · 판 00000000",
             "010e01c26afac7a0000303620500000f63ff0258": "LTE 요약 · 실패 3번 · 마지막 망 등록 안 됨(거절 사유 15) · 신호 모름 · 간격 4시간 · 켜 둔 10분",
             "010e01c36afac7a100000050ffffffff15ff0b4a": "LTE 요약(주기) · 실패 없음 · 신호 21 · 켜 둔 48분",
             "010e01c46afac7a200010723f00000000cffffff": "LTE 요약 · 실패 1번(이어서 7번) · 마지막 LTE 중 재시작(켠 까닭 전원) · 신호 12 · 간격 6시간 · 켜 둔 18.2시간",
             "010e01c56afac7a3ffffff03000802431fffffff": "LTE 요약 · 실패 65535번(이어서 255번) · 마지막 TLS 못 엶(오류 579) · 신호 31 · 켜 둔 18.2시간"}
    for hx, want in c_vec.items():
        assert text(hx) == want, (hx, text(hx))
    eui = "70b3d57ed01200c0"                                                 # 그대로 받아도 예외 없이 기기 칸 · 파일에 남음
    quiet(lte, eui, T0 - 100 * S, *[(9, hx) for hx in c_vec])
    assert len(dev(eui)["events"]) == len(c_vec) and all(e.get("text") for e in dev(eui)["events"])
    assert dev(eui)["boot"]["event_seq"] == 443 and dev(eui)["lte_sum"]["event_seq"] == 453 and dev(eui)["clock_last"]["event_seq"] == 432
    assert dev(eui)["fw"]["ver"] == "00000000" and [x["kind"] for x in boot_hist(eui)].count("fw_change") == 2   # 6941F2A0 → FFFFFFFE → 00000000 (주기 기록의 판도 따라감)
    assert lora_rx._event_text({"kind": 15}) is None                                                     # 모르는 종류는 전처럼


# ── 종류 12: 시각 맞춤 기록 ──
def test_clock_note_once():
    """처음 온 기록마다 stepped 한 줄 — 두 길 · 다시 보냄 · events 목록에서 밀려난 뒤에도 한 번만. 새 칸 3개"""
    eui, t = "70b3d57ed0120001", T0
    e = ev12(40, N - 12, N, False, 2)                                        # 맞춰져 있던 시계가 12초 늦었음 · LTE T 줄로 맞춤
    lte(eui, t, e)
    lte(eui, t + 2 * S, e)                                                   # 링의 '안 보냄' 칸으로 한 번 더
    lora(eui, t + 3 * S, *e)                                                 # 다른 길로도
    head, _ = read_csv(f"timesync-{DAY}.csv")
    assert head == lora_rx.TIMESYNC_HEAD and head[-3:] == ["unsynced_before", "set_via", "event_seq"]
    got = sync_rows(eui)
    assert len(got) == 1, got
    assert {k: got[0][k] for k in head[3:]} == {"kind": "stepped", "reason": "drift", "path": "lte", "sent_unix": "", "old_unix": str(N - 12),
                                                "new_unix": str(N), "diff_s": "12", "unsynced_before": "0", "set_via": "lte", "event_seq": "40"}
    evs = dev(eui)["events"]
    assert len(evs) == 1 and evs[0]["text"] == "시계 맞춤 · 12초 앞으로 · LTE" and evs[0]["clock"]["step_s"] == 12 and evs[0]["lora_ms"] == t + 3 * S
    assert dev(eui)["clock_last"]["new_unix"] == N and dev(eui)["clock_last"]["text"] == evs[0]["text"] and dev(eui)["clock_last"]["event_seq"] == 40
    assert "timefix" not in dev(eui)                                         # 밀림 맞춤은 앞 기록을 안 고침
    _, erows = read_csv(f"events-{DAY}.csv")
    mine = [x for x in erows if x["dev_eui"] == eui]
    assert len(mine) == 1 and mine[0]["kind"] == "시계 맞춤" and mine[0]["text"] == evs[0]["text"]
    dev(eui)["events"].clear()                                               # 목록(100개)에서 밀려난 뒤 계량기가 또 보냄
    lte(eui, t + 9 * S, e)
    assert len(sync_rows(eui)) == 1 and len(dev(eui)["events"]) == 1
    # 다른 기록(순번이 다름)은 새 줄 · LoRa 망 시각으로 안 맞춘 시계를 맞춘 것
    lora(eui, t + 20 * S, *ev12(41, Y2K + 90, N + 20, True, 1))
    got = sync_rows(eui)
    assert len(got) == 2 and (got[1]["reason"], got[1]["path"], got[1]["unsynced_before"], got[1]["set_via"], got[1]["event_seq"]) == \
        ("unsynced", "lora", "1", "lora", "41") and int(got[1]["diff_s"]) == N + 20 - (Y2K + 90)
    cl = dev(eui)["clock_last"]
    assert (cl["event_seq"], cl["via"], cl["via_name"], cl["rx_via"], cl["unsynced_before"]) == (41, 1, "LoRa", "lora", True)   # via = 시각을 받은 길 · rx_via = 기록이 온 길


# ── 종류 12: 1분 보고 시각 고치기 ──
def test_fix_run():
    """기록이 먼저 와 있을 때 (LoRa 로 매분 오는 기기): 맞춘 자리에서 순번이 이어지는 표시 있는 줄만 · BOOT 까지 · 앞 켜짐 것은 그대로"""
    eui, t = "70b3d57ed0120002", T0 + 100 * S
    old, new = Y2K + 330, N + 200
    diff = new - old
    # 앞 켜짐: #97(BOOT) · #98 · #99 — 맞추지 못하고 꺼짐. 이번 켜짐: #100(BOOT) … #104 — 시각대가 앞 켜짐과 겹침
    seq = [(97, 60, BOOT), (98, 120, 0), (99, 180, 0), (100, 60, BOOT), (101, 120, 0), (102, 180, 0), (103, 240, 0), (104, 300, 0)]
    for i, (s, dt, fl) in enumerate(seq):
        lora(eui, t + i * S, *rep(s, Y2K + dt, UNSYNC | fl))
    lora(eui, t + 20 * S, *rep(105, new + 30))                               # 맞춘 뒤 첫 보고 (표시 없음)
    assert not any(r.get("time_fixed") for r in dev(eui)["recent"]) and not fix_rows(eui)
    what, log = quiet(lora, eui, t + 21 * S, *ev12(7, old, new, True, 1))
    assert "그 앞 1분 보고 5개 시각 고침" in what and "시각 고침" in log and "#100–#104 5개" in log, (what, log)
    r = rows(eui)
    for s, dt, fl in seq[3:]:
        assert r[s]["unix_fix_s"] == Y2K + dt + diff and r[s]["time_fixed"] is True and r[s]["unix_s"] == Y2K + dt, r[s]   # 원래 값은 그대로
        assert isinstance(r[s]["unix_fix_s"], int) and r[s]["fix_ms"] == t + 21 * S
    assert r[104]["unix_fix_s"] == new - 30 and r[100]["unix_fix_s"] == new - 270
    for s in (97, 98, 99, 105):                                              # 앞 켜짐 · 표시 없는 줄은 안 건드림
        assert "unix_fix_s" not in r[s] and "time_fixed" not in r[s], r[s]
    assert dev(eui)["last"]["seq"] == 105 and "time_fixed" not in dev(eui)["last"]
    fx = fixes(eui)[-1]
    assert (fx["state"], fx["n"], fx["hi"], fx["lo"], fx["event_seq"], fx["diff_s"]) == ("done", 5, 104, 100, 7, diff) and "BOOT" in fx["end"]
    # 고친 것마다 timefix CSV 한 줄: 기기 · 순번 · 원래 · 고친 시각 · 차이 · 이벤트 순번
    head, _ = read_csv(f"timefix-{DAY}.csv")
    assert head == ["time", "dev_eui", "name", "seq", "unix_s", "unix_fix_s", "diff_s", "event_seq"] == lora_rx.TIMEFIX_HEAD
    got = fix_rows(eui)
    assert sorted((int(x["seq"]), int(x["unix_s"]), int(x["unix_fix_s"]), int(x["diff_s"]), int(x["event_seq"])) for x in got) == \
        [(s, Y2K + dt, Y2K + dt + diff, diff, 7) for s, dt, fl in seq[3:]]
    assert all(x["name"] == "gm-0002" for x in got)
    # 원래 CSV 줄은 원래 시각 그대로
    _, day = read_csv(f"{DAY}.csv")
    mine = {int(x["seq"]): x for x in day if x["dev_eui"] == eui}
    assert mine[104]["unix_s"] == str(Y2K + 300) and "TIME_UNSYNCED" in mine[104]["flag_names"]
    # 같은 종류 12 가 또 와도 · 그 뒤 기록이 와도 더 안 고침
    lora(eui, t + 30 * S, *ev12(7, old, new, True, 1))
    lora(eui, t + 60 * S, *rep(106, new + 90))
    assert len(fix_rows(eui)) == 5 and len(fixes(eui)) == 1 and len(sync_rows(eui)) == 1
    # 기다리던 것에 앞 켜짐의 기록은 남아 있음 (고친 것만 빠짐)
    assert dev(eui)["timefix"]["pend"] == [[97, Y2K + 60, 3, 1, dev(eui)["timefix"]["pend"][0][4]]]


def test_fix_lte_order():
    """LTE 묶음의 차례: 첫 요청(켜짐 기록)의 대답 T 줄로 맞추고 바로 종류 12 → 밀린 기록이 오래된 것부터 → 맞춘 뒤 첫 보고.
    첫 보고가 올 때까지는 안 고침 (앞 켜짐의 기록과 못 가림). 고친 뒤 다시 온 기록에도 같은 값"""
    eui, t = "70b3d57ed0120003", T0 + 200 * S
    old, new = Y2K + 320, N + 300
    diff = new - old
    lte(eui, t, ev13(0, Y2K + 2))                                            # 켜짐 기록 (2000년 시각)
    what, _ = quiet(lte, eui, t + 1 * S, ev12(1, old, new, True, 2))
    assert fixes(eui)[-1]["state"] == "wait" and fixes(eui)[-1]["n"] == 0
    for i, s in enumerate(range(200, 205)):                                  # 밀린 기록 #200(BOOT) … #204, 오래된 것부터
        lte(eui, t + (2 + i) * S, rep(s, Y2K + 60 * (i + 1), UNSYNC | (BOOT if s == 200 else 0)))
        assert not any(r.get("time_fixed") for r in dev(eui)["recent"])     # 아직 맞춘 자리를 모름
    assert dev(eui)["timefix"]["pend"][0][:4] == [200, Y2K + 60, 5, 1]        # 이어진 기록은 한 칸
    _, log = quiet(lte, eui, t + 10 * S, rep(205, new + 40))                 # 맞춘 뒤 첫 보고 → 여기서 한꺼번에
    r = rows(eui)
    assert all(r[s]["unix_fix_s"] == r[s]["unix_s"] + diff and r[s]["time_fixed"] is True for s in range(200, 205)), r
    assert "time_fixed" not in r[205] and "#200–#204 5개" in log
    assert fixes(eui)[-1]["state"] == "done" and len(fix_rows(eui)) == 5 and dev(eui)["timefix"]["pend"] == []
    assert fixes(eui)[-1]["runs"] == [[200, Y2K + 60, 5]]
    # 링의 '안 보냄' 칸으로 종류 12 가 한 번 더 — 아무것도 안 바뀜
    lte(eui, t + 11 * S, ev12(1, old, new, True, 2))
    assert len(fixes(eui)) == 1 and len(fix_rows(eui)) == 5 and len(sync_rows(eui)) == 1
    # recent 에서 밀려난 뒤 같은 기록이 다시 옴 (새 줄로 저장됨) → 같은 고친 값 · 기록 파일에는 또 안 적음
    dev(eui)["recent"][:] = [x for x in dev(eui)["recent"] if x.get("seq") != 202]
    lte(eui, t + 20 * S, rep(202, Y2K + 180, UNSYNC))
    again = [x for x in dev(eui)["recent"] if x.get("seq") == 202]
    assert len(again) == 1 and again[0]["unix_fix_s"] == Y2K + 180 + diff and again[0]["time_fixed"] is True and again[0]["rx_ms"] == t + 20 * S
    assert len(fix_rows(eui)) == 5
    # 순번은 같은데 시각이 다른 안 맞춘 기록 (그 뒤 또 꺼졌다 켜진 것) → 안 고침
    dev(eui)["recent"][:] = [x for x in dev(eui)["recent"] if x.get("seq") != 203]
    lte(eui, t + 30 * S, rep(203, Y2K + 999, UNSYNC))
    assert not [x for x in dev(eui)["recent"] if x.get("seq") == 203][0].get("time_fixed")


def test_fix_gap_then_late():
    """순번이 비면 거기서 멈추고 기다림 — 빈 순번의 기록이 늦게 오면 이어서 BOOT 까지"""
    eui, t = "70b3d57ed0120004", T0 + 300 * S
    old, new = Y2K + 310, N + 400
    diff = new - old
    for i, (s, dt, fl) in enumerate([(300, 60, BOOT), (301, 120, 0), (303, 240, 0), (304, 300, 0)]):   # #302 가 아직 안 옴
        lte(eui, t + i * S, rep(s, Y2K + dt, UNSYNC | fl))
    lte(eui, t + 5 * S, rep(305, new + 20))
    lte(eui, t + 6 * S, ev12(3, old, new, True, 2))
    r = rows(eui)
    assert [s for s in sorted(r) if r[s].get("time_fixed")] == [303, 304] and fixes(eui)[-1]["state"] == "open"
    assert (fixes(eui)[-1]["lo"], fixes(eui)[-1]["n"]) == (303, 2) and len(fix_rows(eui)) == 2
    lte(eui, t + 3600 * S, rep(306, new + 80), rep(302, Y2K + 180, UNSYNC))   # 다음 묶음에 빠졌던 것이 옴
    r = rows(eui)
    assert [s for s in sorted(r) if r[s].get("time_fixed")] == [300, 301, 302, 303, 304]
    assert all(r[s]["unix_fix_s"] == r[s]["unix_s"] + diff for s in range(300, 305))
    assert r[302]["fix_ms"] == r[300]["fix_ms"] == t + 3600 * S and r[304]["fix_ms"] == t + 6 * S
    fx = fixes(eui)[-1]
    assert (fx["state"], fx["n"], fx["lo"]) == ("done", 5, 300) and len(fix_rows(eui)) == 5
    assert sorted(int(x["seq"]) for x in fix_rows(eui)) == [300, 301, 302, 303, 304]


def test_fix_stops_at_boot():
    """안 맞춘 채 한 번 더 켜진 기기: 순번이 이어져도 BOOT 표시 기록 앞은 다른 켜짐 (시계가 다른 값에서 다시 시작) — 안 고침"""
    eui, t = "70b3d57ed0120005", T0 + 400 * S
    old, new = Y2K + 150, N + 500
    for i, (s, dt, fl) in enumerate([(400, 60, BOOT), (401, 120, 0), (402, 60, BOOT), (403, 120, 0)]):
        lte(eui, t + i * S, rep(s, Y2K + dt, UNSYNC | fl))
    lte(eui, t + 5 * S, rep(404, new + 30), ev12(9, old, new, True, 2))
    r = rows(eui)
    assert [s for s in sorted(r) if r[s].get("time_fixed")] == [402, 403], r
    assert not r[401].get("time_fixed") and r[401]["unix_s"] <= old          # 시각 조건만으로는 걸렸을 줄
    assert fixes(eui)[-1]["state"] == "done" and sorted(int(x["seq"]) for x in fix_rows(eui)) == [402, 403]


def test_fix_refused():
    """고치지 않는 경우들 — 틀리게 고치느니 그대로 둠"""
    t = T0 + 500 * S
    new = N + 600
    # 가: 맞춘 뒤 첫 보고가 BOOT (켜자마자 맞춤 — 맞추기 앞에 만든 기록이 없음). 앞 켜짐의 #500 은 그대로
    a = "70b3d57ed012000a"
    lte(a, t, rep(500, Y2K + 60, UNSYNC | BOOT))
    lte(a, t + 1 * S, ev12(1, Y2K + 90, new, True, 2), rep(501, new + 10, BOOT))
    assert fixes(a)[-1]["state"] == "none" and "BOOT" in fixes(a)[-1]["end"] and not rows(a)[500].get("time_fixed") and not fix_rows(a)
    # 나: 맞추기 바로 앞 기록이 맞춘 때에서 너무 멂 (9분 — 사이 기록이 없음)
    b = "70b3d57ed012000b"
    lte(b, t, rep(510, Y2K + 60, UNSYNC))
    lte(b, t + 1 * S, rep(511, new + 10), ev12(1, Y2K + 600, new, True, 2))
    assert fixes(b)[-1]["state"] == "none" and "시각" in fixes(b)[-1]["end"] and not rows(b)[510].get("time_fixed")
    # 다: 순번이 안 이어짐 — 이어진 데까지만 (#520 은 그대로, 기다림)
    c = "70b3d57ed012000c"
    lte(c, t, rep(520, Y2K + 60, UNSYNC), rep(522, Y2K + 180, UNSYNC), rep(523, new + 10))
    lte(c, t + 1 * S, ev12(1, Y2K + 200, new, True, 2))
    assert rows(c)[522].get("time_fixed") and not rows(c)[520].get("time_fixed") and fixes(c)[-1]["state"] == "open"
    # 라: 맞춘 뒤 첫 보고가 아직 없음 · 창(80초) 밖의 보고는 첫 보고로 안 봄
    d = "70b3d57ed012000d"
    lte(d, t, rep(530, Y2K + 60, UNSYNC | BOOT), ev12(1, Y2K + 100, new, True, 2))
    assert fixes(d)[-1]["state"] == "wait" and not rows(d)[530].get("time_fixed")
    lte(d, t + 1 * S, rep(531, new + 200))
    assert fixes(d)[-1]["state"] == "wait" and not rows(d)[530].get("time_fixed") and not fix_rows(d)
    # 마: 표시(TIME_UNSYNCED) 없는 줄은 시각이 2000년대여도 안 건드림 · 맞추기 앞 기록의 시각이 old 보다 뒤면 안 고침
    e = "70b3d57ed012000e"
    lte(e, t, rep(540, Y2K + 60, BOOT), rep(541, Y2K + 120, 0))
    lte(e, t + 1 * S, rep(542, new + 10), ev12(1, Y2K + 130, new, True, 2))
    assert fixes(e)[-1]["state"] == "open" and fixes(e)[-1]["n"] == 0 and not any(x.get("time_fixed") for x in dev(e)["recent"])
    f = "70b3d57ed012000f"
    lte(f, t, rep(550, Y2K + 500, UNSYNC), rep(551, new + 10), ev12(1, Y2K + 130, new, True, 2))
    assert fixes(f)[-1]["state"] == "none" and not rows(f)[550].get("time_fixed")
    # 바: 8일보다 앞선 기록은 안 고침 (순번이 이어져도) — 창 안의 것까지만 고치고 끝
    g = "70b3d57ed0120010"
    old = Y2K + 9 * 86400 + 30
    lte(g, t, rep(560, old - 8 * 86400 - 30, UNSYNC), rep(561, old - 8 * 86400 + 30, UNSYNC), rep(562, old - 60, UNSYNC), rep(563, old, UNSYNC))
    lte(g, t + 1 * S, rep(564, new + 10), ev12(1, old, new, True, 2))
    assert [s for s in sorted(rows(g)) if rows(g)[s].get("time_fixed")] == [561, 562, 563]
    assert fixes(g)[-1]["state"] == "done" and "8일" in fixes(g)[-1]["end"] and dev(g)["timefix"]["pend"][0][:3] == [560, old - 8 * 86400 - 30, 1]
    # 사: 새 시각이 이상한 종류 12 (2026 앞) — 안 고침
    h = "70b3d57ed0120011"
    lte(h, t, rep(570, Y2K + 60, UNSYNC), rep(571, Y2K + 500), ev12(1, Y2K + 70, Y2K + 480, True, 2))
    assert not (dev(h).get("timefix") or {}).get("fixes") and not rows(h)[570].get("time_fixed")
    # 순번을 다시 센 기기: 기다리던 것 · 고친 목록을 버림
    lora_rx._tfix_reset(dev(c))
    assert dev(c)["timefix"]["pend"] == [] and fixes(c)[-1]["state"] == "done" and "runs" not in fixes(c)[-1]


def test_fix_eight_day_window():
    """8일 창: 60초 간격으로 이어진 한 칸(pend) 안에서도 창 안의 기록만 고치고 나머지는 남김"""
    t, new = T0 + 600 * S, N + 700
    eui2 = "70b3d57ed0120013"
    old3 = Y2K + 9 * 86400
    seqs = [(700, old3 - 8 * 86400 - 60), (701, old3 - 8 * 86400), (702, old3 - 8 * 86400 + 60)]   # 60초 간격 한 칸: 창 밖 · 딱 창 끝(밖) · 창 안
    for i, (s, u) in enumerate(seqs):
        lte(eui2, t + i * S, rep(s, u, UNSYNC))
    assert dev(eui2)["timefix"]["pend"][0][:3] == [700, seqs[0][1], 3]
    lora_rx.TFIX_ADJ_S, keep = 8 * 86400, lora_rx.TFIX_ADJ_S                 # (이 시험만) 맞춘 때와의 거리 조건을 풀어 창 조건만 봄
    try:
        lte(eui2, t + 9 * S, rep(703, new + 10), ev12(2, old3, new, True, 2))
    finally:
        lora_rx.TFIX_ADJ_S = keep
    assert [s for s in sorted(rows(eui2)) if rows(eui2)[s].get("time_fixed")] == [702]
    assert fixes(eui2)[-1]["state"] == "done" and "8일" in fixes(eui2)[-1]["end"] and dev(eui2)["timefix"]["pend"][0][:3] == [700, seqs[0][1], 2]


def test_fix_big_backlog():
    """밀린 기록이 recent(240줄)보다 많아도 — 6시간 넘게 시계를 못 맞춘 LTE 전용 판 — timefix CSV 에는 다 남음"""
    eui, t = "70b3d57ed0120020", T0 + 1000 * S
    n = 600
    old, new = Y2K + 60 * n + 20, N + 2000
    diff = new - old
    quiet(lte, eui, t, ev12(5, old, new, True, 2))
    for i in range(n):                                                       # #1000(BOOT) … #1599, 오래된 것부터 한 줄씩
        lora_rx.handle_lte(f"{eui},1,{rep(1000 + i, Y2K + 60 * (i + 1), UNSYNC | (BOOT if i == 0 else 0))[1]}\n", now_ms=t + (i + 1) * 100, signed=True)
    assert len(dev(eui)["timefix"]["pend"]) == 1 and dev(eui)["timefix"]["pend"][0][:4] == [1000, Y2K + 60, n, 1]   # 기다리는 것은 한 칸
    assert not fix_rows(eui)
    _, log = quiet(lte, eui, t + 100 * S, rep(1000 + n, new + 40))
    got = fix_rows(eui)
    assert len(got) == n and sorted(int(x["seq"]) for x in got) == list(range(1000, 1000 + n))
    assert all(int(x["unix_fix_s"]) - int(x["unix_s"]) == diff == int(x["diff_s"]) for x in got)
    r = rows(eui)
    assert len(dev(eui)["recent"]) == lora_rx.RECENT_MAX and all(x.get("time_fixed") for s, x in r.items() if s != 1000 + n)
    fx = fixes(eui)[-1]
    assert (fx["state"], fx["n"], fx["runs"]) == ("done", n, [[1000, Y2K + 60, n]]) and dev(eui)["timefix"]["pend"] == []
    assert f"{n}개" in log
    # 고친 시각이 한 줄로 이어짐: 마지막 안 맞춘 기록 = 맞춘 때 20초 앞
    assert r[1000 + n - 1]["unix_fix_s"] == new - 20


# ── 종류 13: 켜짐 이력 · 펌웨어 판 ──
def test_boot_history():
    eui, t = "70b3d57ed0130001", T0 + 2000 * S
    A, B = 0x6B239F2B, 0x6941F2A0
    size0 = os.path.getsize(lora_rx.BOOT_HIST) if os.path.exists(lora_rx.BOOT_HIST) else 0
    what, log = quiet(lte, eui, t, ev13(0, N + 2000, reason=0, fw=A))
    d = dev(eui)
    assert d["fw"] == {"ver": "6B239F2B", "since_ms": t, "prev": None}
    assert d["boot"]["reason_name"] == "전원" and d["boot"]["fw_version"] == A and d["boot"]["start_unix"] == N + 2000 and d["boot"]["rx_ms"] == t
    assert d["boot"]["text"] == "켜짐 · 전원 · 판 6B239F2B" and d["boot"]["event_seq"] == 0 and d["boot"]["via"] == "lte"
    assert "이상 재시작" not in log and "켜짐 · 전원 · 판 6B239F2B" in log   # LTE 로 온 것도 로그 한 줄
    h = boot_hist(eui)
    assert len(h) == 1 and h[0]["kind"] == "boot" and h[0]["ms"] == t and h[0]["name"] == eui and h[0]["fw"] == "6B239F2B" and h[0]["text"] == d["boot"]["text"]
    assert h[0]["time"] == time.strftime("%Y-%m-%d %H:%M:%S %z", time.localtime(t / 1000)) and h[0]["start_unix"] == N + 2000 and h[0]["via"] == "lte"
    dec = report_decode.decode_event(bytes.fromhex(ev13(0, N + 2000, reason=0, fw=A)[1]))["boot"]
    assert all(h[0][k] == v for k, v in dec.items()), (h[0], dec)            # 풀어 낸 칸 전부
    # 같은 기록이 또 옴 (같은 묶음 · 다른 길 · 목록에서 밀려난 뒤) — 한 줄만
    lte(eui, t + 2 * S, ev13(0, N + 2000, reason=0, fw=A))
    lora(eui, t + 3 * S, *ev13(0, N + 2000, reason=0, fw=A))
    dev(eui)["events"].clear()
    lte(eui, t + 4 * S, ev13(0, N + 2000, reason=0, fw=A))
    assert len(boot_hist(eui)) == 1
    # 24시간 주기 기록 — 같은 판: 이력에 한 줄, fw 는 그대로 (since_ms 안 바뀜)
    lte(eui, t + 86400 * S, ev13(5, N + 2000 + 86400, reason=6, cause=0, fw=A))
    assert dev(eui)["fw"] == {"ver": "6B239F2B", "since_ms": t, "prev": None} and dev(eui)["boot"]["periodic"] is True
    assert [x["kind"] for x in boot_hist(eui)] == ["boot", "boot"] and boot_hist(eui)[1]["periodic"] is True
    # 원격 갱신으로 새 판: 소프트웨어 재시작 · 시험 중 → boot 줄 + fw_change 줄
    t2 = t + 90000 * S
    what, log = quiet(lte, eui, t2, ev13(6, N + 92000, reason=4, flags=0x08, fw=B))
    assert dev(eui)["fw"] == {"ver": "6941F2A0", "since_ms": t2, "prev": "6B239F2B"} and dev(eui)["boot"]["ota_trial"] is True
    h = boot_hist(eui)
    assert [x["kind"] for x in h] == ["boot", "boot", "boot", "fw_change"]
    assert (h[3]["old"], h[3]["new"], h[3]["event_seq"], h[3]["ms"]) == ("6B239F2B", "6941F2A0", 6, t2) and h[2]["fw"] == "6941F2A0"
    assert "펌웨어 판 6B239F2B → 6941F2A0" in log and "이상 재시작" not in log
    assert any(e["kind"] == "fw_change" for e in dev(eui)["track"]["events"])
    # 워치독 · 오류 · LTE 표식을 실패로 센 켜짐 → 로그에 '이상 재시작'
    _, log = quiet(lte, eui, t2 + 100 * S, ev13(7, N + 92100, reason=2, streak=2, flags=0x13, fw=B))
    assert "이상 재시작: 워치독 · LTE 를 켜는 · 쓰는 중에 꺼졌었음 · 이어서 2번째" in log, log
    assert dev(eui)["track"]["events"][-1]["kind"] == "boot_abnormal" and dev(eui)["boot"]["lte_mark_counted"] is True
    _, log = quiet(lora, eui, t2 + 200 * S, *ev13(8, N + 92200, reason=3, code=2, streak=1, pc=0x0800C1A4, fw=B))
    assert dev(eui)["boot"]["fault_pc"] == 0x0800C1A4 and dev(eui)["boot"]["via"] == "lora"
    what = lora(eui, t2 + 201 * S, *ev13(9, N + 92300, reason=0, flags=0x03, fw=B))     # 전원인데 LTE 를 켜다 꺼진 것 (배터리 · 충전 문제)
    assert "이상 재시작: LTE 를 켜는 · 쓰는 중에 꺼졌었음" in what and what.endswith("(LoRa)")
    what = lora(eui, t2 + 202 * S, *ev13(10, N + 92400, reason=1, flags=0x01, fw=B))    # 리셋 핀 · 표식은 남았지만 안 셈 — 이상으로 안 침
    assert "이상 재시작" not in what
    what = lora(eui, t2 + 203 * S, *ev13(11, N + 92500, reason=6, cause=2, streak=3, fw=B))   # 주기 기록은 켠 까닭이 워치독이어도 다시 알리지 않음
    assert "이상 재시작:" not in what and "켜져 있음(주기) · 켠 까닭 워치독 · 이어진 이상 재시작 3번" in what
    # 늦게 온 옛 켜짐 기록 (이벤트 순번이 앞 · 옛 판): 이력에는 남고 boot · fw 는 안 되돌림
    lte(eui, t2 + 300 * S, ev13(3, N + 50000, reason=1, fw=A))
    assert dev(eui)["fw"]["ver"] == "6941F2A0" and dev(eui)["boot"]["event_seq"] == 11
    h = boot_hist(eui)
    assert h[-1]["kind"] == "boot" and h[-1]["event_seq"] == 3 and h[-1]["fw"] == "6B239F2B" and [x["kind"] for x in h].count("fw_change") == 1
    # 판을 되돌리면(옛 판으로 다시) 또 fw_change
    lte(eui, t2 + 400 * S, ev13(12, N + 93000, reason=4, fw=A))
    assert dev(eui)["fw"] == {"ver": "6B239F2B", "since_ms": t2 + 400 * S, "prev": "6941F2A0"} and boot_hist(eui)[-1]["kind"] == "fw_change"
    # 플래시를 지우고 새 판을 구운 계량기: 이벤트 순번이 0 부터 · 안 맞춘 시계의 같은 2000년 초 — 옛 켜짐 기록과 순번 · 시각이 겹쳐도 바이트(판)가 다르면 새 기록
    e2, te = "70b3d57ed0130002", t2 + 1000 * S
    lte(e2, te, ev13(0, Y2K + 2, fw=A))
    lte(e2, te + 100 * S, ev13(0, Y2K + 2, fw=A))                            # 같은 바이트 = 다시 보낸 것
    assert len(boot_hist(e2)) == 1 and len(dev(e2)["events"]) == 1
    lte(e2, te + 200 * S, ev13(0, Y2K + 2, fw=B))                            # 지우고 새 판으로 켬
    assert [x["kind"] for x in boot_hist(e2)] == ["boot", "boot", "fw_change"] and dev(e2)["fw"] == {"ver": "6941F2A0", "since_ms": te + 200 * S, "prev": "6B239F2B"}
    assert len(dev(e2)["events"]) == 2
    dev(e2)["events"].clear()                                                # 목록에서 밀려난 뒤에도 둘 다 한 번씩만
    lte(e2, te + 300 * S, ev13(0, Y2K + 2, fw=A), ev13(0, Y2K + 2, fw=B))
    assert len(boot_hist(e2)) == 3
    # 보태기만 함: 앞부분은 그대로 · 줄마다 JSON
    raw = open(lora_rx.BOOT_HIST, "rb").read()
    assert len(raw) > size0 and raw.endswith(b"\n") and all(json.loads(x) for x in raw.decode("utf-8").splitlines())
    first = raw.splitlines()[0]
    lte(eui, t2 + 500 * S, ev13(13, N + 93100, reason=6, cause=4, fw=A))
    raw2 = open(lora_rx.BOOT_HIST, "rb").read()
    assert raw2.startswith(raw) and raw2.splitlines()[0] == first and len(raw2.splitlines()) == len(raw.splitlines()) + 1
    # 이력을 못 써도 받기는 그대로
    real = lora_rx.BOOT_HIST
    lora_rx.BOOT_HIST = os.path.join(lora_rx.LATEST, "x", "boot-history.jsonl")   # 파일 밑이라 못 만듦
    try:
        _, log = quiet(lte, eui, t2 + 600 * S, ev13(14, N + 93200, reason=0, fw=A))
    finally:
        lora_rx.BOOT_HIST = real
    assert "켜짐 이력을 못 씀" in log and dev(eui)["boot"]["event_seq"] == 14 and dev(eui)["events"][-1]["boot"]["reason"] == 0


# ── 종류 14: LTE 연결 요약 ──
def test_lte_summary():
    eui, t = "70b3d57ed0140001", T0 + 3000 * S
    e = ev14(20, N + 3000, fails=3, streak=3, sf=0x62, code=5, data=0, err=0, csq=14, on_s=360)
    what, log = quiet(lte, eui, t, e)
    text = "LTE 요약 · 실패 3번 · 마지막 망 등록 안 됨 · 신호 14 · 간격 4시간 · 켜 둔 6분"
    assert log.count(text) == 1 and "(LTE)" in log                           # 로그 한 줄
    s = dev(eui)["lte_sum"]
    dec = report_decode.decode_event(bytes.fromhex(e[1]))["lte"]
    assert all(s[k] == v for k, v in dec.items()) and (s["start_unix"], s["rx_ms"], s["text"], s["event_seq"], s["via"]) == (N + 3000, t, text, 20, "lte")
    assert s["backoff_on"] is True and s["backoff_h"] == 4 and s["udp"] is True and s["dbm"] == -85
    lte(eui, t + 2 * S, e)                                                   # 같은 연결에서 링으로 한 번 더 — 한 번만
    dev(eui)["events"].clear()
    lte(eui, t + 3 * S, e)
    head, all_ = read_csv(f"lte-summary-{DAY}.csv")
    assert head == lora_rx.LTE_SUM_HEAD
    mine = [x for x in all_ if x["dev_eui"] == eui]
    assert len(mine) == 1, mine
    assert (mine[0]["event_seq"], mine[0]["fails"], mine[0]["streak"], mine[0]["backoff_step"], mine[0]["backoff_h"], mine[0]["periodic"],
            mine[0]["backoff_on"], mine[0]["udp"], mine[0]["last_code"], mine[0]["last_code_name"], mine[0]["last_data"], mine[0]["last_err"],
            mine[0]["csq"], mine[0]["dbm"], mine[0]["on_s"], mine[0]["via"], mine[0]["text"]) == \
        ("20", "3", "3", "2", "4", "0", "1", "1", "5", "망 등록 안 됨", "0", "0", "14", "-85", "360", "lte", text)
    assert mine[0]["start"] == time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(N + 3000))
    ev_row = dev(eui)["events"][-1]
    assert ev_row["text"] == text and ev_row["lte"]["fails"] == 3 and ev_row["kind_name"] == "LTE 연결 요약"
    assert dev(eui)["track"]["events"][-1] == {"ms": t, "kind": "lte_sum", "text": text}
    # 주기 요약 (실패 없음): 칸이 비는 것은 빈 칸으로 · 늦게 온 옛 요약으로 lte_sum 을 안 되돌림
    lte(eui, t + 86400 * S, ev14(30, N + 3000 + 86400, sf=0x70, csq=99, on_s=2880))
    s = dev(eui)["lte_sum"]
    assert s["periodic"] is True and s["fails"] == 0 and s["last_code"] is None and s["dbm"] is None and s["text"] == "LTE 요약(주기) · 실패 없음 · 신호 모름 · 간격 1시간 · 켜 둔 48분"
    lte(eui, t + 86500 * S, ev14(25, N + 50000, fails=1, streak=1, sf=0x60, code=3, data=0, err=0))
    assert dev(eui)["lte_sum"]["event_seq"] == 30
    day2 = time.strftime("%Y-%m-%d", time.localtime((t + 86400 * S) / 1000))
    rows2 = [x for x in read_csv(f"lte-summary-{day2}.csv")[1] if x["dev_eui"] == eui]
    assert [x["event_seq"] for x in rows2] == ["30", "25"] and (rows2[0]["last_code"], rows2[0]["last_code_name"], rows2[0]["dbm"], rows2[0]["periodic"]) == ("", "", "", "1")


# ── 다시 켜도 이어 감 · 페이지 도구 ──
def test_restart():
    """수신기를 다시 켜도: 같은 기록을 또 안 적음 · 고친 목록으로 다시 온 기록을 알아봄 · 기다리던 것을 이어 고침"""
    eui, t = "70b3d57ed0120030", T0 + 4000 * S
    old, new = Y2K + 200, N + 4000
    lte(eui, t, ev13(0, Y2K + 3, fw=0x11112222), rep(800, Y2K + 60, UNSYNC | BOOT), rep(802, Y2K + 180, UNSYNC),
        ev12(1, old, new, True, 2), ev14(2, new + 5, fails=1, streak=1, code=5, data=0, err=0), rep(803, new + 30))
    assert rows(eui)[802].get("time_fixed") and not rows(eui)[800].get("time_fixed") and fixes(eui)[-1]["state"] == "open"
    n_boot, n_sync, n_fix = len(boot_hist(eui)), len(sync_rows(eui)), len(fix_rows(eui))
    lora_rx._save(t)
    lora_rx._devices.clear()
    lora_rx._load()
    assert dev(eui)["fw"]["ver"] == "11112222" and dev(eui)["lte_sum"]["fails"] == 1 and dev(eui)["last"]["seq"] == 803
    dev(eui)["events"].clear()
    lte(eui, t + 10 * S, ev13(0, Y2K + 3, fw=0x11112222), ev12(1, old, new, True, 2), ev14(2, new + 5, fails=1, streak=1, code=5, data=0, err=0))
    assert (len(boot_hist(eui)), len(sync_rows(eui)), len(fix_rows(eui))) == (n_boot, n_sync, n_fix) and len(fixes(eui)) == 1
    lte(eui, t + 20 * S, rep(801, Y2K + 120, UNSYNC))                        # 빠졌던 것이 다시 켠 뒤에 옴
    r = rows(eui)
    assert all(r[s]["unix_fix_s"] == r[s]["unix_s"] + new - old for s in (800, 801, 802)) and fixes(eui)[-1]["state"] == "done"
    assert len(fix_rows(eui)) == 3
    # last 가 안 맞춘 기록일 때 last 에도 붙음 (다시 켠 뒤엔 recent 의 줄과 다른 객체)
    eui2 = "70b3d57ed0120031"
    lte(eui2, t, rep(900, Y2K + 60, UNSYNC | BOOT), rep(901, Y2K + 120, UNSYNC))
    lora_rx._save(t)
    lora_rx._devices.clear()
    lora_rx._load()
    assert dev(eui2)["last"] is not dev(eui2)["recent"][-1]
    lte(eui2, t + 5 * S, ev12(1, Y2K + 150, new, True, 2))
    lora_rx.handle_lte(f"{eui2},1,{rep(902, new + 20)[1]}\n", now_ms=t + 6 * S, signed=True)
    assert rows(eui2)[901]["time_fixed"] and rows(eui2)[900]["time_fixed"]
    eui3 = "70b3d57ed0120032"                                                # 가장 새 보고(last)가 안 맞춘 기록인 채로 고쳐짐
    lte(eui3, t, rep(950, Y2K + 60, UNSYNC | BOOT), rep(951, Y2K + 120, UNSYNC))
    lora_rx._save(t)
    lora_rx._devices.clear()
    lora_rx._load()
    lte(eui3, t + 5 * S, ev12(1, Y2K + 150, new, True, 2))
    dev(eui3)["recent"].append(dict(port=1, seq=952, unix_s=new + 20, flag_names=[], rx_ms=t + 6 * S))   # 맞춘 뒤 첫 보고가 늦게 처음 온 옛 보고처럼 (last 는 그대로)
    lora_rx._tfix_row(dev(eui3), eui3, "x", dev(eui3)["recent"][-1], t + 6 * S)
    assert dev(eui3)["last"]["seq"] == 951 and dev(eui3)["last"]["time_fixed"] is True and dev(eui3)["last"]["unix_fix_s"] == Y2K + 120 + new - (Y2K + 150)


def test_page_tool():
    """get_meter: 기기마다 boot · fw · lte_sum · clock_last · expect_gap_s · contact, 줄의 unix_fix_s · time_fixed, events 줄의 text · clock · boot · lte"""
    ms = meter_server
    eui, t = "70b3d57ed0120040", T0 + 5000 * S
    old, new = Y2K + 140, N + 5000
    lte(eui, t, ev13(0, Y2K + 3, fw=0xABCDEF01), rep(10, Y2K + 60, UNSYNC | BOOT), rep(11, Y2K + 120, UNSYNC))
    since = t + 1 * S
    g = ms.get_meter(0)["devices"][eui]
    assert all(k in g for k in ("boot", "fw", "lte_sum", "expect_gap_s", "contact", "clock_last", "contact_st"))
    assert g["fw"] == {"ver": "ABCDEF01", "since_ms": t, "prev": None} and g["boot"]["text"] == "켜짐 · 전원 · 판 ABCDEF01" and g["lte_sum"] is None
    assert [(r["seq"], r["unix_fix_s"], r["time_fixed"]) for r in g["recent"]] == [(10, None, None), (11, None, None)]   # 안 고친 줄은 null
    assert g["last"]["seq"] == 11 and g["last"]["time_fixed"] is None
    lte(eui, t + 2 * S, ev12(1, old, new, True, 2), ev14(2, new + 3, fails=2, streak=2, sf=0x61, code=5, data=0, err=0), rep(12, new + 25))
    g = ms.get_meter(0)["devices"][eui]
    diff = new - old
    assert [(r["seq"], r["unix_fix_s"], r["time_fixed"]) for r in g["recent"]] == [(10, Y2K + 60 + diff, True), (11, Y2K + 120 + diff, True), (12, None, None)]
    assert g["recent"][0]["unix_s"] == Y2K + 60 and g["last"]["seq"] == 12
    assert g["lte_sum"]["fails"] == 2 and g["lte_sum"]["backoff_on"] is True and g["lte_sum"]["text"].startswith("LTE 요약 · 실패 2번")
    assert g["clock_last"]["unsynced_before"] is True and g["clock_last"]["step_s"] == diff
    ev = {e["kind"]: e for e in g["events"]}
    assert ev[12]["text"].startswith("시계 맞춤 · 안 맞춘 시계였음") and ev[12]["clock"]["old_unix"] == old and ev[12]["boot"] is None
    assert ev[13]["boot"]["fw_version"] == 0xABCDEF01 and ev[13]["text"] == g["boot"]["text"] and ev[14]["lte"]["fails"] == 2 and ev[14]["text"] == g["lte_sum"]["text"]
    assert all("hex" not in e for e in g["events"])
    # 이미 넘긴 줄이 나중에 고쳐지면 since_ms 뒤여도 다시 실림 (도착 시각은 그대로)
    g2 = ms.get_meter(t + 1 * S)["devices"][eui]
    assert [(r["seq"], r["time_fixed"]) for r in g2["recent"]] == [(10, True), (11, True), (12, None)] and g2["recent"][0]["rx_ms"] == t
    assert ms.get_meter(t + 3 * S)["devices"][eui]["recent"] == []
    # 연락: 종류 14 가 간격 늘리기를 알림 → backoff (자세한 것은 test_contact.py)
    assert g["contact_st"]["mode"] == "backoff" and g["contact"] in ("ok", "late", "lost") and g["expect_gap_s"] in (3600, 7200, 14400, 21600)
    assert ms.RECENT_KEYS[-2:] == ("unix_fix_s", "time_fixed") and {"clock", "boot", "lte"} <= set(ms.EVENT_KEYS)


def test_udp():
    """UDP 길 한 바퀴 (handle_udp → handle_lte): 켜짐 → 대답의 T 줄 → 종류 12 · 요약 · 맞춘 뒤 첫 보고 → 그 앞 보고의 시각이 고쳐짐"""
    g = lora_rx.gm_udp
    eui = "70b3d57ed0120050"
    eb, k = bytes.fromhex(eui), g.derive(bytes((5 * i + 1) & 0xFF for i in range(32)))   # 시험용 키
    t = T0 + 6000 * S

    def udp(ctr, now_ms, *items):
        pkt = g.seal(k, False, 0, eb, ctr, g.pack_items([(p, bytes.fromhex(h)) for p, h in items]))
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            out = lora_rx.handle_udp(pkt, now_ms, {eb: k})
        assert len(out) == 1, out
        plain = g.open_(k, True, out[0], pkt[-g.TAG:])
        assert plain is not None and plain[0] == 0, plain
        return plain[2:].decode("ascii").splitlines()

    lines = udp(9001, t, ev13(0, Y2K + 2, fw=0x6941F2A0), rep(50, Y2K + 60, UNSYNC | BOOT), rep(51, Y2K + 120, UNSYNC))
    tl = [x for x in lines if x.startswith("T,")]
    assert len(tl) == 1 and int(tl[0][2:10], 16) == t // 1000                 # 안 맞춘 시계 → 서버 시각을 실음
    new = t // 1000 + 1
    lines = udp(9002, t + 3 * S, ev12(1, Y2K + 125, new, True, 2), ev14(2, new, fails=4, streak=4, sf=0x63, code=5, data=0, err=0, csq=9, on_s=2000))
    assert fixes(eui)[-1]["state"] == "wait" and dev(eui)["contact_st"]["mode"] == "backoff" and dev(eui)["lte_sum"]["backoff_h"] == 6
    udp(9003, t + 70 * S, rep(52, new + 55))
    r = rows(eui)
    assert r[50]["unix_fix_s"] == Y2K + 60 + new - (Y2K + 125) and r[51]["time_fixed"] is True and not r[52].get("time_fixed")
    assert r[51]["unix_fix_s"] == new - 5 and dev(eui)["fw"]["ver"] == "6941F2A0" and len(fix_rows(eui)) == 2
    assert [x["kind"] for x in sync_rows(eui, "sent")] == ["sent"] and len(sync_rows(eui)) == 1 and sync_rows(eui)[0]["path"] == "lte"


def main():
    steps = []
    try:
        for label, fn in (("읽는 글 — 종류 12 · 13 · 14 (proto_B 벡터)", test_texts),
                          ("종류 12: 시각 맞춤 기록 stepped — 한 번만 · 새 칸", test_clock_note_once),
                          ("시각 고치기: 이어진 순번 · BOOT 까지 · 앞 켜짐은 그대로 · timefix CSV", test_fix_run),
                          ("시각 고치기: LTE 차례 (종류 12 가 먼저) · 다시 온 기록", test_fix_lte_order),
                          ("시각 고치기: 빈 순번에서 멈춤 → 늦게 온 기록으로 이어 감", test_fix_gap_then_late),
                          ("시각 고치기: 사이의 BOOT 에서 멈춤", test_fix_stops_at_boot),
                          ("시각 고치기: 안 고치는 경우들 · 표시 없는 줄", test_fix_refused),
                          ("시각 고치기: 8일 창", test_fix_eight_day_window),
                          ("시각 고치기: 밀린 기록 600개 (recent 밖)", test_fix_big_backlog),
                          ("종류 13: 켜짐 이력 · fw · fw_change · 이상 재시작", test_boot_history),
                          ("종류 14: lte_sum · lte-summary CSV · 로그", test_lte_summary),
                          ("다시 켜도 이어 감", test_restart),
                          ("UDP 길 한 바퀴 — 켜짐 → T 줄 → 시계 맞춤 → 시각 고침", test_udp),
                          ("페이지 도구 get_meter", test_page_tool)):
            fn()
            steps.append(label)
            print("통과:", label, flush=True)
        assert REPO_TOKEN_WAS or not os.path.exists(REPO_TOKEN), "저장소에 lte_token.txt 가 생김"
    finally:
        shutil.rmtree(TMP, ignore_errors=True)
    print(f"모두 통과 ({len(steps)}묶음)")


if __name__ == "__main__":
    main()
