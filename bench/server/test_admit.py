#!/usr/bin/env python3
"""HTTPS 길(/lte/<토큰>)은 아는 기기만 (12/17) 시험 — lora_rx.py handle_lte(signed=False) · _lte_known · _lte_unknown_note.

    python3 bench/server/test_admit.py        # 그냥 돌리면 됨 (pytest 없이, assert 만)

서명이 없는 HTTPS 길에서는 DevEUI 가 이미 아는 기기(latest.json · LOCAL_NAMES · UDP 키)일 때만 받고, 모르는 기기의 줄은 버리고 셈.
LoRa(ChirpStack) 길 · 서명된 UDP 길은 전과 같음 (모르는 기기도 LoRa 로는 새로 만들어짐 · UDP 는 키가 있어야 함).
지금 돌고 있는 기기 — PCB3_2(LoRa + HTTPS) · PCB3_3 두 대(UDP) — 가 그대로 받아지는지도 봄.
다른 시험처럼 lora_rx.py 등을 임시 폴더로 복사해 거기서 불러옴. 기록 · 키 파일도 임시 폴더에만 씀 (키는 시험용으로 여기서 만든 값).
"""
import base64
import contextlib
import http.client
import importlib.util
import io
import json
import os
import shutil
import struct
import sys
import tempfile
import threading

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", ".."))
TMP = tempfile.mkdtemp(prefix="admit_test_")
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

PCB32 = "8992a03278a79d8b"          # gasmeter-pcb3-2-01 — LoRa(ChirpStack) + HTTPS, 수신기의 latest.json 에 이미 있는 기기
PCB33_1 = "5f6d85a430cfc92a"        # gasmeter-pcb3-3-01 — UDP (LOCAL_NAMES 에 있음)
PCB33_2 = "8d8c4436300e3ae7"        # gasmeter-pcb3-3-02 — UDP (LOCAL_NAMES 에 있음)
KEYED = "70b3d57ed00a0001"          # LOCAL_NAMES 엔 없고 UDP 키만 있는 기기
NEW_LORA = "70b3d57ed00a0002"       # 처음 보는 기기가 LoRa 로 옴
STRANGER = "70b3d57ed00a0666"       # 아무 데도 없는 기기
T0 = 1_800_000_000_000
S = 1000
MIN = 60 * S

# 다시 켠 수신기처럼: 앞서 받던 기기가 latest.json 에 있음 (PCB3_2 — LoRa 로 가입해 만들어진 기기)
os.makedirs(os.path.join(LOGS, "lora"))
with open(os.path.join(LOGS, "lora", "latest.json"), "w", encoding="utf-8") as f:
    json.dump({"updated_ms": T0 - MIN, "devices": {PCB32: {"name": "gasmeter-pcb3-2-01", "last": None, "recent": [], "counts": None,
                                                            "cal": None, "joined_ms": T0 - 10 * MIN, "rx_total": 5}}}, f)


def _load(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(SRV, name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


report_decode = _load("report_decode")
ota_srv = _load("ota_srv")
g = _load("gm_udp")
lora_rx = _load("lora_rx")
lora_rx._load()                     # main() 이 켤 때 하는 일
lora_rx.ACK_HOLD_MS = 0
MASTER = {e: bytes((k * 16 + 7 * i + 1) & 0xFF for i in range(32)) for k, e in enumerate((KEYED, PCB33_1, PCB33_2))}   # 시험용 키
ctr = [1000]


def rep(seq, unix_s=None):
    return struct.pack(">BHIIHhhhHBH", 1, seq & 0xFFFF, T0 // 1000 + 60 * seq if unix_s is None else unix_s,
                       12345, 250, 2800, 100, 215, 51325, 140, 0).hex()


def https(now_ms, *lines):
    """HTTPS 길 본문 하나 (수신기 do_POST 가 부르는 그대로 — signed 없음)"""
    return lora_rx.handle_lte("\n".join(lines) + "\n", now_ms=now_ms)


def lora(now_ms, eui, port, hx, name="meter", event="up"):
    return lora_rx.handle_event(event, {"deviceInfo": {"devEui": eui, "deviceName": name}, "fPort": port, "fCnt": 1,
                                        "data": base64.b64encode(bytes.fromhex(hx)).decode()}, now_ms=now_ms, via="lora")


def udp(eui, now_ms, port, hx):
    """UDP 패킷 하나 → 대답 줄들 (키 파일에서 읽은 키로 — 진짜 길 그대로). 대답이 없으면 None"""
    k = g.derive(MASTER[eui])
    ctr[0] += 1
    pkt = g.seal(k, False, 0, bytes.fromhex(eui), ctr[0], g.pack_items([(port, bytes.fromhex(hx))]))
    out = lora_rx.handle_udp(pkt, now_ms)
    if not out:
        return None
    plain = g.open_(k, True, out[0], pkt[-g.TAG:])
    assert plain is not None and plain[0] == 0
    return plain[2:].decode("ascii").splitlines()


def saved():
    with open(lora_rx.LATEST, encoding="utf-8") as f:
        return json.load(f)["devices"]


def unknown_file():
    with open(os.path.join(lora_rx.LOG_DIR, "lte_unknown.json"), encoding="utf-8") as f:
        return json.load(f)


def quiet(fn, *a):
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        r = fn(*a)
    return r, buf.getvalue()


def test_known():
    """_lte_known: latest.json 에 있음 · LOCAL_NAMES · UDP 키 — 그 밖은 모름"""
    k = lora_rx._lte_known
    assert lora_rx.LOCAL_NAMES == {PCB33_1: "gasmeter-pcb3-3-01", PCB33_2: "gasmeter-pcb3-3-02"}
    assert k(PCB32) and k(PCB33_1) and k(PCB33_2)             # 지금 돌고 있는 세 대
    assert not k(KEYED) and not k(STRANGER) and not k(NEW_LORA) and not k("") and not k("zz")
    with open(lora_rx.UDP_KEYS_FILE, "w", encoding="utf-8") as f:
        json.dump({KEYED: MASTER[KEYED].hex(), PCB33_1: MASTER[PCB33_1].hex(), PCB33_2: MASTER[PCB33_2].hex()}, f)
    assert k(KEYED) and not k(STRANGER)                       # 키 파일은 다시 안 켜도 읽힘
    assert os.path.dirname(lora_rx.UDP_KEYS_FILE) == SRV


def test_https_drops_unknown():
    """모르는 기기의 줄: 기기를 안 만들고 버림 · 셈 · 로그는 기기마다 1시간에 한 줄 · 대답은 전과 같은 모양(받은 줄 수만 0)"""
    t = T0
    before = json.dumps(saved(), sort_keys=True)
    r, out = quiet(https, t, f"{STRANGER},1,{rep(1)}")
    assert r == (0, []) and STRANGER not in lora_rx._devices and json.dumps(saved(), sort_keys=True) == before
    assert out.count("\n") == 1 and STRANGER in out and "모르는 기기" in out and "LOCAL_NAMES" in out, out
    assert not [x for x in os.listdir(lora_rx.LOG_DIR) if x.endswith(".csv")], "CSV 에도 안 남음"
    u = unknown_file()
    assert u["total"] == 1 and u["devices"][STRANGER] == {"n": 1, "first_ms": t, "last_ms": t, "said_ms": t}
    # 1분마다 한 시간 동안 와도 로그는 그 한 줄뿐 · 셈은 올라감 · 시각 줄 · 받은 순번 줄 · 명령 줄도 없음
    os.makedirs(lora_rx.THR_DIR, exist_ok=True)
    with open(lora_rx._thr_path(STRANGER), "w", encoding="utf-8") as f:      # 모르는 기기 앞으로 명령이 적혀 있어도 안 나감
        json.dump({"off_mv": 3000, "on_mv": 3200, "lte_mv": 3000, "set_ms": t}, f)
    outs = ""
    for i in range(1, 60):
        r, out = quiet(https, t + i * MIN, f"{STRANGER},1,{rep(1 + i)}", f"{STRANGER},9,00")
        assert r == (0, []), r
        outs += out
    assert outs == "" and lora_rx._lte_unknown["devices"][STRANGER]["n"] == 1 + 59 * 2 and lora_rx._lte_unknown["total"] == 119
    r, out = quiet(https, t + 60 * MIN, f"{STRANGER},1,{rep(99)}")
    assert r == (0, []) and out.count("\n") == 1 and "120줄째" in out, out   # 한 시간 뒤 한 줄 더
    assert STRANGER not in lora_rx._devices and STRANGER not in lora_rx._time_sent
    assert not [x for x in os.listdir(lora_rx.LOG_DIR) if x.startswith("timesync-")], "시각 맞춤 기록에도 안 남음"
    os.remove(lora_rx._thr_path(STRANGER))
    # 틀린 줄은 전처럼 예외(본문 전체 400) — 모르는 기기여도 형식 검사가 먼저
    for bad in (f"{STRANGER},1,zz", f"{STRANGER},x,00", "not a line", f"{STRANGER[:-1]},1,00"):
        try:
            quiet(https, t + 61 * MIN, bad)
            raise AssertionError("틀린 줄을 받아들임: " + bad)
        except ValueError:
            pass


def test_https_known_devices():
    """아는 기기는 HTTPS 길로 전과 똑같이: PCB3_2(latest.json) · PCB3_3(LOCAL_NAMES) · UDP 키만 있는 기기"""
    t = T0 + 2 * 60 * MIN
    n, r = https(t, f"{PCB32},1,{rep(10)}")
    assert n == 1 and [x[:2] for x in r] == ["A,", "T,"], r                  # 받은 순번 · 시각 줄도 전처럼
    d = lora_rx._devices[PCB32]
    assert d["name"] == "gasmeter-pcb3-2-01" and d["last"]["seq"] == 10 and d["last"]["via"] == "lte" and d["rx_total"] == 6
    assert saved()[PCB32]["last"]["seq"] == 10 and saved()[PCB32]["joined_ms"] == T0 - 10 * MIN
    n, r = https(t + S, f"{PCB33_1},1,{rep(20)}")
    assert n == 1 and lora_rx._devices[PCB33_1]["name"] == "gasmeter-pcb3-3-01" and lora_rx._devices[PCB33_1]["last"]["seq"] == 20
    n, r = https(t + 2 * S, f"{KEYED},9,00")                                 # 포트 9 틀린 기록 — 전처럼 줄 수엔 들어감
    assert n == 1 and KEYED in lora_rx._devices
    # 한 본문에 아는 기기 · 모르는 기기가 섞임 → 아는 기기 줄만 받음 (대답 줄도 그 기기 것만)
    (n, r), out = quiet(https, t + 3 * MIN, f"{STRANGER},1,{rep(5)}", f"{PCB32},1,{rep(11)}", f"{STRANGER},9,00")
    assert n == 1 and [x[:2] for x in r] == ["A,"] and lora_rx._devices[PCB32]["last"]["seq"] == 11 and STRANGER not in lora_rx._devices
    assert r == [lora_rx.ack_line(11)]


def test_lora_unchanged():
    """LoRa(ChirpStack) 길은 그대로: 처음 보는 기기도 만들어지고, 그 뒤엔 HTTPS 길로도 받음 (PCB3_2 가 쓰는 길)"""
    t = T0 + 4 * 60 * MIN
    assert not lora_rx._lte_known(NEW_LORA)
    assert quiet(https, t, f"{NEW_LORA},1,{rep(1)}")[0] == (0, [])          # LoRa 로 오기 전엔 HTTPS 로 안 받음
    assert lora(t + S, NEW_LORA, 0, "00", name="gasmeter-new", event="join") == "gasmeter-new 가입"
    assert lora_rx._lte_known(NEW_LORA) and lora_rx._devices[NEW_LORA]["joined_ms"] == t + S
    assert lora(t + 2 * S, NEW_LORA, 1, rep(2), name="gasmeter-new") == "gasmeter-new 보고 #2"
    n, r = https(t + 3 * S, f"{NEW_LORA},1,{rep(3)}")
    assert n == 1 and lora_rx._devices[NEW_LORA]["last"]["seq"] == 3 and lora_rx._devices[NEW_LORA]["name"] == "gasmeter-new"
    n, r = https(t + 4 * S, f"{NEW_LORA},1,{rep(2)}")                        # LoRa 로 온 보고가 HTTPS 로 또 옴 → 한 줄로 합침 (전과 같음)
    row = [x for x in lora_rx._devices[NEW_LORA]["recent"] if x["seq"] == 2][0]
    assert n == 1 and row["lora_ms"] == t + 2 * S and row["lte_ms"] == t + 4 * S
    # 이름 없는 처음 보는 기기가 LoRa 로 — 전처럼 만들어짐
    other = "70b3d57ed00a0003"
    assert lora_rx.handle_event("up", {"deviceInfo": {"devEui": other}, "fPort": 1, "fCnt": 1,
                                       "data": base64.b64encode(bytes.fromhex(rep(1))).decode()}, now_ms=t + 5 * S) == f"{other} 보고 #1"
    assert other in lora_rx._devices


def test_udp_unchanged():
    """서명된 UDP 길은 그대로: 키가 있으면 처음 보는 기기도 받고(PCB3_3 두 대), 키가 없으면 전처럼 대답 없이 버림"""
    t = T0 + 6 * 60 * MIN
    two = "8d8c4436300e3ae7"
    assert two == PCB33_2 and PCB33_2 not in lora_rx._devices
    lines = udp(PCB33_2, t, 1, rep(30))
    assert lines is not None and [x[:2] for x in lines] == ["A,", "T,"], lines
    d = lora_rx._devices[PCB33_2]
    assert d["name"] == "gasmeter-pcb3-3-02" and d["last"]["seq"] == 30 and d["last"]["via"] == "lte"
    lines = udp(PCB33_1, t + S, 1, rep(21))
    assert lines is not None and lora_rx._devices[PCB33_1]["last"]["seq"] == 21
    lines = udp(KEYED, t + 2 * S, 1, rep(1))
    assert lines is not None and lora_rx._devices[KEYED]["last"]["seq"] == 1 and lora_rx._devices[KEYED]["name"] == KEYED
    # 키 없는 기기: 전처럼 unknown 셈 · 대답 없음 (HTTPS 쪽 셈과는 따로)
    MASTER[STRANGER] = bytes(range(32))
    n0, u0 = lora_rx._udp_stat["unknown"], lora_rx._lte_unknown["total"]
    (lines, _out) = quiet(udp, STRANGER, t + 3 * S, 1, rep(1))
    assert lines is None and lora_rx._udp_stat["unknown"] == n0 + 1 and lora_rx._lte_unknown["total"] == u0
    assert STRANGER not in lora_rx._devices
    # UDP 한 패킷 안의 줄은 서명된 그 기기 것뿐 — handle_lte(signed=True) 는 '아는 기기' 검사를 안 거침
    fresh = "70b3d57ed00a0009"
    assert not lora_rx._lte_known(fresh)
    n, r = lora_rx.handle_lte(f"{fresh},1,{rep(1)}\n", now_ms=t + 4 * S, bad=[], signed=True)
    assert n == 1 and fresh in lora_rx._devices


def test_log_limit():
    """DevEUI 를 바꿔 가며 보내도: 로그는 1시간에 LTE_UNKNOWN_LOG_MAX 줄 · 셈 표는 LTE_UNKNOWN_MAX 대 · 기기는 하나도 안 생김"""
    t = T0 + 30 * 60 * MIN
    devs0 = set(lora_rx._devices)
    total0 = lora_rx._lte_unknown["total"]

    def flood(base_ms, n, tag):
        for i in range(n):
            https(base_ms + i, f"70b3d57e{tag:02x}{i:06x},9,00")
    _, out = quiet(flood, t, 500, 0xE1)
    assert out.count("\n") == lora_rx.LTE_UNKNOWN_LOG_MAX == 30, out.count("\n")
    assert set(lora_rx._devices) == devs0 and lora_rx._lte_unknown["total"] == total0 + 500
    assert len(lora_rx._lte_unknown["devices"]) == lora_rx.LTE_UNKNOWN_MAX == 200
    assert "70b3d57ee10001f3" in lora_rx._lte_unknown["devices"] and "70b3d57ee1000000" not in lora_rx._lte_unknown["devices"]   # 최근 것만
    _, out = quiet(flood, t + 30 * MIN, 100, 0xE2)
    assert out == ""                                                         # 같은 한 시간 안
    _, out = quiet(flood, t + 61 * MIN, 5, 0xE3)
    assert out.count("\n") == 5                                              # 한 시간이 지나면 다시
    lora_rx._lte_unknown_next = 0.0
    quiet(https, t + 62 * MIN, f"{STRANGER},9,00")
    u = unknown_file()
    assert u["total"] == lora_rx._lte_unknown["total"] == total0 + 606 and len(u["devices"]) == 200 and u["updated_ms"] == t + 62 * MIN


def post(port, path, body):
    c = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    c.request("POST", path, body=body.encode("ascii"), headers={"User-Agent": "gm"})
    r = c.getresponse()
    out = (r.status, r.getheader("Content-Type"), r.read())
    c.close()
    return out


def test_http():
    """진짜 HTTP 로: /lte/<토큰> 에 모르는 기기 → 200 {"ok": true, "n": 0} (기기 안 생김) · 아는 기기 → 전처럼 · ChirpStack 연동 길은 그대로"""
    srv = lora_rx.ThreadingHTTPServer(("127.0.0.1", 0), lora_rx.Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    port = srv.server_address[1]
    path = "/lte/" + lora_rx.TOKEN
    stranger2, new = "70b3d57ed00a0777", "70b3d57ed00a0888"
    lora_rx._time_sent.update({e: 10 ** 15 for e in (PCB32, KEYED, new)})    # 시각 줄은 여기서 안 봄 (진짜 시계로 도는 시험)
    buf = io.StringIO()
    try:
        with contextlib.redirect_stdout(buf):
            st, ct, body = post(port, path, f"{stranger2},9,00\n")
            assert (st, json.loads(body)) == (200, {"ok": True, "n": 0}) and ct.startswith("application/json")
            assert stranger2 not in lora_rx._devices and stranger2 not in saved()
            st, ct, body = post(port, path, f"{KEYED},9,00\n{stranger2},9,00\n")
            assert (st, json.loads(body)) == (200, {"ok": True, "n": 1})
            assert post(port, path, "not a line\n")[0] == 400
            assert post(port, "/lte/" + "x" * len(lora_rx.TOKEN), f"{KEYED},9,00\n")[0] == 404
            rx0 = lora_rx._devices[PCB32]["rx_total"]
            st, ct, body = post(port, path, f"{PCB32},9,00\n")
            assert (st, json.loads(body)) == (200, {"ok": True, "n": 1}) and lora_rx._devices[PCB32]["rx_total"] == rx0 + 1
            # ChirpStack 연동(LAN) 길: 처음 보는 기기도 전처럼 받음
            c = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
            c.request("POST", "/?event=up", body=json.dumps({"deviceInfo": {"devEui": new, "deviceName": "gasmeter-lan"}, "fPort": 1, "fCnt": 3,
                      "data": base64.b64encode(bytes.fromhex(rep(1))).decode()}).encode())
            r = c.getresponse()
            assert r.status == 200 and json.loads(r.read()) == {"ok": True}
            c.close()
            assert lora_rx._devices[new]["name"] == "gasmeter-lan"
            st, ct, body = post(port, path, f"{new},9,00\n")                 # 이제 아는 기기
            assert (st, json.loads(body)) == (200, {"ok": True, "n": 1})
    finally:
        srv.shutdown()
        srv.server_close()
    assert len([x for x in buf.getvalue().splitlines() if "모르는 기기" in x and stranger2 in x]) == 1, buf.getvalue()


def main():
    steps = []
    try:
        for label, fn in (("아는 기기 가리기 — latest.json · LOCAL_NAMES · UDP 키", test_known),
                          ("HTTPS: 모르는 기기는 버림 · 셈 · 로그 1시간에 한 줄", test_https_drops_unknown),
                          ("HTTPS: 아는 기기(PCB3_2 · PCB3_3 · 키만 있는 기기)는 전과 같음", test_https_known_devices),
                          ("LoRa 길은 그대로 — 처음 보는 기기도 만들어짐", test_lora_unchanged),
                          ("UDP 길은 그대로 — 키 있는 기기만", test_udp_unchanged),
                          ("DevEUI 를 바꿔 가며 보내도 로그 · 셈 표가 안 넘침", test_log_limit),
                          ("진짜 HTTP 로", test_http)):
            fn()
            steps.append(label)
            print("통과:", label, flush=True)
        assert REPO_TOKEN_WAS or not os.path.exists(REPO_TOKEN), "저장소에 lte_token.txt 가 생김"
        assert not os.path.exists(os.path.join(HERE, "ota")), "저장소에 ota 폴더가 생김"
    finally:
        shutil.rmtree(TMP, ignore_errors=True)
    print(f"모두 통과 ({len(steps)}묶음)")


if __name__ == "__main__":
    main()
