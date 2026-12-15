#!/usr/bin/env python3
"""원격 갱신(OTA) 서버 쪽 시험 — 묶기 · 서명(tools/ota_pack.py), 줄 주기(ota_srv.py), 수신기(lora_rx.py)의 알림 · 줄 · 상태 처리.

    python3 bench/server/test_ota_srv.py          # 그냥 돌리면 됨 (pytest 없이, assert 만)

주의: lora_rx.py 는 불러오는 순간 자기 옆에 lte_token.txt 를 만듦 → 저장소 폴더의 것을 바로 불러오지 않고
lora_rx.py · ota_srv.py · report_decode.py 를 임시 폴더로 복사해 거기서 불러옴. 키 · 갱신 파일도 모두 임시 폴더에만 만듦.
임시 폴더: 환경변수 OTA_TEST_DIR (없으면 새로 만들고 끝나면 지움). ~/bench/server (돌고 있는 수신기)는 안 건드림.
"""
import base64
import binascii
import glob
import hashlib
import http.client
import importlib.util
import json
import os
import re
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import threading

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", ".."))
PACK = os.path.join(REPO, "tools", "ota_pack.py")
OWN_TMP = not os.environ.get("OTA_TEST_DIR")
TMP = os.path.abspath(os.environ.get("OTA_TEST_DIR") or tempfile.mkdtemp(prefix="ota_srv_test_"))
SRV = os.path.join(TMP, "srv")          # 수신기 복사본 (이 옆에 lte_token.txt · ota 폴더가 생김)
WORK = os.path.join(TMP, "pack")        # 키 · 가짜 bin
OTA_DIR = os.path.join(SRV, "ota")
KEY = os.path.join(WORK, "key.pem")
PUBH = os.path.join(WORK, "ota_pubkey.h")
REPO_TOKEN = os.path.join(HERE, "lte_token.txt")
REPO_TOKEN_WAS = os.path.exists(REPO_TOKEN)

for d in (SRV, WORK, os.path.join(TMP, "logs")):
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
for src in (os.path.join(HERE, "lora_rx.py"), os.path.join(HERE, "ota_srv.py"), os.path.join(HERE, "gm_udp.py"),
            os.path.join(REPO, "tools", "report_decode.py")):
    shutil.copy(src, SRV)
os.environ["BENCH_LOG_DIR"] = os.path.join(TMP, "logs")
os.environ.pop("BENCH_OTA_DIR", None)   # 기본 자리(수신기 옆 ota)를 시험
sys.path[:] = [p for p in sys.path if os.path.abspath(p or ".") != HERE]   # 저장소의 lora_rx 가 잡히지 않게
sys.path.insert(0, SRV)


def _load(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(SRV, name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


ota_srv = _load("ota_srv")
lora_rx = _load("lora_rx")
lora_rx.TIME_LINE_DAY_MS = 10 ** 15   # 시각 줄 "T,…"(12/15)은 test_time.py 에서 — 여기 대답 비교엔 안 끼게
assert os.path.dirname(os.path.abspath(lora_rx.__file__)) == SRV and lora_rx.ota_srv is ota_srv
assert lora_rx.OTA_DIR == OTA_DIR and os.path.dirname(lora_rx.TOKEN_FILE) == SRV
lora_rx.ACK_HOLD_MS = 0   # 처음 보는 기기에도 A 를 바로 (12/1 검수 c-1 의 3시간 기다림은 test_ack.py 에서 봄)

VER = 0x1A2B3C4D
BOARD = 2
EUI = "70b3d57ed0061234"
EUI2 = "70b3d57ed0065678"
T0 = 1_800_000_000_000
S = 1000
MIN = 60 * S


def sh(cmd, ok=True):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if ok:
        assert r.returncode == 0, (cmd, r.stderr.decode("utf-8", "replace"))
    return r


def pack(*args, ok=True):
    r = sh([sys.executable, "-B", PACK, "--key", KEY, "--pubkey-out", PUBH, *args], ok=False)
    if ok:
        assert r.returncode == 0, r.stderr.decode("utf-8", "replace")
    return r


def fake_bin(n, tag=b"GMFWVER:1A2B3C4D"):
    """아무 값으로 채운 가짜 프로그램 (늘 같은 값) — 가운데에 판 번호 표"""
    out = b""
    i = 0
    while len(out) < n:
        out += hashlib.sha256(b"fw%d" % i).digest()
        i += 1
    out = bytearray(out[:n])
    if tag:
        out[100:100 + len(tag)] = tag
    return bytes(out)


def der(rs):
    """r‖s → DER (시험이 따로 짠 것)"""
    parts = b""
    for v in (rs[:32], rs[32:]):
        i = int.from_bytes(v, "big")
        b = i.to_bytes((i.bit_length() + 8) // 8, "big")     # 맨 윗비트가 서면 앞에 00 이 붙음
        parts += b"\x02" + bytes([len(b)]) + b
    return b"\x30" + bytes([len(parts)]) + parts


def openssl_verify(ota_bytes, pub_pem):
    """갱신 파일의 서명을 openssl 이 직접 해시해서 검사 (도구 · ota_srv.digest 를 안 거침)"""
    msg, sig, pub = (os.path.join(WORK, n) for n in ("t_msg.bin", "t_sig.der", "t_pub.pem"))
    with open(msg, "wb") as f:
        f.write(ota_bytes[:-64])                             # bin ‖ 설명
    with open(sig, "wb") as f:
        f.write(der(ota_bytes[-64:]))
    with open(pub, "wb") as f:
        f.write(pub_pem)
    return sh(["openssl", "dgst", "-sha256", "-verify", pub, "-signature", sig, msg], ok=False).returncode == 0


def up_req(ver, idx, n):
    return (b"\x01" + struct.pack(">IHB", ver, idx, n)).hex()


def up_status(ver, state, err=0, pct=0, run=1):
    return (b"\x02" + struct.pack(">IBBBI", ver, state, err, pct, run)).hex()


def lte(now_ms, *lines):
    return lora_rx.handle_lte("\n".join(lines) + "\n", now_ms=now_ms)


def lora(now_ms, eui, port, hx):
    return lora_rx.handle_event("up", {"deviceInfo": {"devEui": eui, "deviceName": "meter"}, "fPort": port, "fCnt": 1,
                                       "data": base64.b64encode(bytes.fromhex(hx)).decode()}, now_ms=now_ms, via="lora")


def set_offer(d):
    os.makedirs(OTA_DIR, exist_ok=True)
    with open(os.path.join(OTA_DIR, "offer.json"), "w", encoding="utf-8") as f:
        json.dump(d, f)


def get_offer():
    with open(os.path.join(OTA_DIR, "offer.json"), encoding="utf-8") as f:
        return json.load(f)


def get_done():
    with open(os.path.join(OTA_DIR, "done.json"), encoding="utf-8") as f:
        return json.load(f)


def check_f(line, ota):
    """갱신 줄 하나를 계량기처럼 검사 (길이 108 · CRC) → (줄 번호, 내용 48 B)"""
    assert len(line) == 108 and line[:2] == "F," and line[6] == "," and line[103] == ",", line
    idx = int(line[2:6], 16)
    data = bytes.fromhex(line[7:103])
    assert binascii.crc_hqx(struct.pack(">H", idx) + data, 0xFFFF) == int(line[104:], 16), line
    assert data == ota[idx * 48:(idx + 1) * 48]
    return idx, data


def test_crc_and_decode():
    assert ota_srv.crc16(b"123456789") == 0x29B1 == binascii.crc_hqx(b"123456789", 0xFFFF)
    assert ota_srv.decode_up(bytes.fromhex(up_req(VER, 0x0123, 16))) == {"type": "req", "ver": VER, "idx": 0x0123, "n": 16}
    d = ota_srv.decode_up(bytes.fromhex(up_status(VER, 5, 7, 99, 0x00000042)))
    assert (d["type"], d["ver"], d["state"], d["err"], d["pct"], d["run_ver"]) == ("status", VER, 5, 7, 99, 0x42)
    assert d["state_name"] == "실패" and d["err_name"] == "서명 틀림"
    for bad in ("", "01", up_req(VER, 0, 1) + "00", up_status(VER, 2)[:-2], "03" + "00" * 7, "02" + "00" * 7, "01" + "00" * 11):
        try:
            ota_srv.decode_up(bytes.fromhex(bad))
        except ValueError:
            continue
        raise AssertionError("틀린 포트 7 을 받아들임: " + bad)
    assert ota_srv.offer_cmd(VER, 0x012345, 3) == bytes.fromhex("071A2B3C4D01234503")


def test_keygen():
    r = pack("--keygen")
    assert os.path.isfile(KEY) and stat.S_IMODE(os.stat(KEY).st_mode) == 0o600
    assert "BEGIN EC PRIVATE KEY" not in (r.stdout + r.stderr).decode("utf-8", "replace")
    h = open(PUBH, encoding="utf-8").read()
    lines = h.split("\n")
    assert lines[0] == "/* 원격 갱신 서명 검사용 공개 키 (P-256) — tools/ota_pack.py --keygen 이 씀. 비밀 키는 저장소 밖 (~/bench/server/ota_key.pem) */"
    assert lines[1] == "#pragma once" and lines[2] == "#include <stdint.h>" and lines[5] == "" and len(lines) == 6
    xy = []
    for ln, nm in ((lines[3], "OTA_PUBKEY_X"), (lines[4], "OTA_PUBKEY_Y")):
        m = re.fullmatch(r"static const uint8_t %s\[32\] = \{ ((?:0x[0-9A-F]{2}, ){31}0x[0-9A-F]{2}) \};" % nm, ln)
        assert m, ln
        xy.append(bytes(int(v, 16) for v in m.group(1).split(", ")))
    # openssl 이 글로 보여 주는 공개 점(04 ‖ X ‖ Y)과 대조
    txt = sh(["openssl", "pkey", "-in", KEY, "-noout", "-text_pub"]).stdout.decode()
    pt = bytes.fromhex("".join(re.findall(r"[0-9a-f]{2}(?=:|\s|$)", txt.split("pub:")[1].split("ASN1")[0])))
    assert len(pt) == 65 and pt[0] == 4 and pt[1:33] == xy[0] and pt[33:] == xy[1]
    # 한 번 더: 키는 그대로, 머리 파일만 다시 씀
    key0 = open(KEY, "rb").read()
    os.remove(PUBH)
    pack("--keygen")
    assert open(KEY, "rb").read() == key0 and open(PUBH, encoding="utf-8").read() == h
    # 키만 만들 땐 --board 없이도 됨 · 묶을 땐 있어야 함
    assert pack("--bin", os.path.join(WORK, "none.bin"), ok=False).returncode != 0


def test_pack():
    raw = fake_bin(5000)
    fw = os.path.join(WORK, "fw.bin")
    with open(fw, "wb") as f:
        f.write(raw)
    r = pack("--bin", fw, "--board", str(BOARD), "--out", OTA_DIR)
    out = r.stdout.decode()
    name = "gasmeter_pcb3_2-1A2B3C4D.ota"
    path = os.path.join(OTA_DIR, name)
    ota = open(path, "rb").read()
    assert os.listdir(OTA_DIR) == [name]                     # 임시 파일을 안 남김
    assert len(ota) % 48 == 0 and len(ota) <= ota_srv.MAX_SIZE
    n = len(ota) - 80
    assert n % 16 == 0 and ota[:5000] == raw and set(ota[5000:n]) <= {0xFF} and n - 5000 < 48
    assert ota[n:n + 16] == b"GMOT" + struct.pack(">IIBBH", VER, n, BOARD, 1, 0)
    inf = ota_srv.info(ota)
    assert inf == {"ver": VER, "board": BOARD, "size": len(ota), "lines": len(ota) // 48, "sha256": hashlib.sha256(ota[:n + 16]).hexdigest()}
    for want in (str(len(ota)), "%d줄" % inf["lines"], "1A2B3C4D", inf["sha256"]):
        assert want in out, (want, out)
    # 서명: 도구와 따로, openssl 이 직접 해시해서 검사
    pub = sh(["openssl", "pkey", "-in", KEY, "-pubout"]).stdout
    assert openssl_verify(ota, pub)
    bad = bytearray(ota)
    bad[10] ^= 1
    assert not openssl_verify(bytes(bad), pub)
    bad = bytearray(ota)
    bad[n + 5] ^= 1                                          # 설명(판 번호)을 바꿔도 틀려야 함
    assert not openssl_verify(bytes(bad), pub)
    sh(["openssl", "ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", os.path.join(WORK, "other.pem")])
    assert not openssl_verify(ota, sh(["openssl", "pkey", "-in", os.path.join(WORK, "other.pem"), "-pubout"]).stdout)
    # info 가 틀린 파일을 가려냄
    for broken in (ota[:-1], ota[:-48], ota[:n] + b"XXXX" + ota[n + 4:], ota[:n + 13] + b"\x02" + ota[n + 14:], b""):
        try:
            ota_srv.info(broken)
        except ValueError:
            continue
        raise AssertionError("틀린 파일을 받아들임")
    # 판 번호 표가 없으면 안 만듦 · --ver 로 주면 만듦 · 표와 --ver 가 다르면 주의만
    out2 = os.path.join(WORK, "out2")
    with open(os.path.join(WORK, "notag.bin"), "wb") as f:
        f.write(fake_bin(3000, tag=None))
    r = pack("--bin", os.path.join(WORK, "notag.bin"), "--board", "3", "--out", out2, ok=False)
    assert r.returncode == 1 and "GMFWVER" in r.stderr.decode() and not os.path.exists(out2)
    pack("--bin", os.path.join(WORK, "notag.bin"), "--board", "3", "--out", out2, "--ver", "00c0ffee")
    o3 = open(os.path.join(out2, "gasmeter_pcb3_3-00C0FFEE.ota"), "rb").read()
    assert ota_srv.info(o3)["ver"] == 0xC0FFEE and ota_srv.info(o3)["board"] == 3 and openssl_verify(o3, pub)
    r = pack("--bin", fw, "--board", "2", "--out", out2, "--ver", "00000002")
    assert "주의" in r.stderr.decode() and os.path.exists(os.path.join(out2, "gasmeter_pcb3_2-00000002.ota"))
    # 다른 보드 이름의 파일 · 없는 키 · 너무 큰 bin 은 거절
    shutil.copy(fw, os.path.join(WORK, "gasmeter_pcb3_3.bin"))
    assert pack("--bin", os.path.join(WORK, "gasmeter_pcb3_3.bin"), "--board", "2", "--out", out2, ok=False).returncode == 1
    r = sh([sys.executable, "-B", PACK, "--key", os.path.join(WORK, "nokey.pem"), "--pubkey-out", PUBH, "--bin", fw, "--board", "2", "--out", out2], ok=False)
    assert r.returncode == 1 and not os.path.exists(os.path.join(WORK, "nokey.pem"))
    with open(os.path.join(WORK, "big.bin"), "wb") as f:
        f.write(fake_bin(ota_srv.MAX_SIZE))
    assert pack("--bin", os.path.join(WORK, "big.bin"), "--board", "2", "--out", out2, ok=False).returncode == 1
    # 가장 큰 것(448 KB 꽉 참)은 됨
    with open(os.path.join(WORK, "max.bin"), "wb") as f:
        f.write(fake_bin(ota_srv.MAX_SIZE - 80 - 40, tag=b"GMFWVER:0000BEEF"))
    pack("--bin", os.path.join(WORK, "max.bin"), "--board", "2", "--out", out2)
    assert os.path.getsize(os.path.join(out2, "gasmeter_pcb3_2-0000BEEF.ota")) <= ota_srv.MAX_SIZE
    # ELF 길 (도구가 있을 때만): bin 을 ELF 로 싸서 넣으면 같은 파일이 나와야 함 (ECDSA 서명은 매번 달라 서명 앞까지만 견줌)
    oc = shutil.which("arm-none-eabi-objcopy") or next(iter(sorted(glob.glob(os.path.expanduser("~/toolchains/*/bin/arm-none-eabi-objcopy")))), None)
    if oc:
        elf = os.path.join(WORK, "gasmeter_pcb3_2.elf")
        sh([oc, "-I", "binary", "-O", "elf32-littlearm", fw, elf])
        # 12/3 검수 7번: 이 bin 엔 공개 키가 없음(OTA 끈 판과 같음) → ELF 는 거절, --allow-no-ota 면 묶음
        r = pack("--elf", elf, "--board", "2", "--out", os.path.join(WORK, "out_elf"), ok=False)
        assert r.returncode == 1 and "공개 키가 없음" in r.stderr.decode() and not os.path.exists(os.path.join(WORK, "out_elf", name))
        pack("--elf", elf, "--board", "2", "--out", os.path.join(WORK, "out_elf"), "--allow-no-ota")
        e = open(os.path.join(WORK, "out_elf", name), "rb").read()
        assert e[:-64] == ota[:-64] and openssl_verify(e, pub)
        # 공개 키(X · Y)가 들어 있는 판은 그대로 묶음
        txt = open(PUBH, encoding="utf-8").read()
        xy = b"".join(bytes(int(v, 16) for v in re.search(r"%s\[32\] = \{ ([^}]*) \}" % nm, txt).group(1).split(", "))
                      for nm in ("OTA_PUBKEY_X", "OTA_PUBKEY_Y"))
        fwk = os.path.join(WORK, "fwk.bin")
        with open(fwk, "wb") as f:
            f.write(raw[:1000] + xy + raw[1000 + len(xy):])
        elfk = os.path.join(WORK, "gasmeter_pcb3_2_k.elf")
        sh([oc, "-I", "binary", "-O", "elf32-littlearm", fwk, elfk])
        r = pack("--elf", elfk, "--board", "2", "--out", os.path.join(WORK, "out_elfk"))
        assert "공개 키가 없음" not in r.stderr.decode() and os.path.exists(os.path.join(WORK, "out_elfk", name))
    else:
        print("  (arm-none-eabi-objcopy 가 없어 ELF 길은 건너뜀)")
    return name, ota


def test_lines(ota):
    n = len(ota) // 48
    ls = ota_srv.lines(ota, 0, 3)
    assert len(ls) == 3 and all(re.fullmatch(r"F,[0-9A-F]{4},[0-9A-F]{96},[0-9A-F]{4}", x) for x in ls)
    assert [check_f(x, ota)[0] for x in ls] == [0, 1, 2]
    assert [check_f(x, ota)[0] for x in ota_srv.lines(ota, n - 2, 16)] == [n - 2, n - 1]      # 끝을 넘으면 있는 데까지
    assert ota_srv.lines(ota, n, 16) == [] and ota_srv.lines(ota, 0, 0) == [] and ota_srv.lines(ota, 5, -1) == []
    assert b"".join(check_f(x, ota)[1] for x in ota_srv.lines(ota, 0, n)) == ota


def test_flow(name, ota):
    inf = ota_srv.info(ota)
    cmd = ota_srv.offer_line(VER, len(ota), BOARD)
    c = ota_srv.offer_cmd(VER, len(ota), BOARD)
    assert cmd == "C,071A2B3C4D%06X02,%04X" % (len(ota), ota_srv.crc16(c))
    t = T0
    # 올려 둔 것이 없으면 아무것도 안 보냄 (줄을 달라고 해도)
    report = struct.pack(">BHIIHhhhHBH", 1, 7, 1_800_000_000, 12345, 250, 2800, 100, 215, 51325, 140, 0).hex()   # 1분 보고 (옛 24 B)
    assert lte(t, f"{EUI},9,00", f"{EUI},1,{report}") == (2, [lora_rx.ack_line(7)])   # 1분 보고엔 받은 순번 줄만 (12/1 유섭님)
    assert lora_rx._devices[EUI]["last"]["seq"] == 7 and lora_rx._devices[EUI]["last"]["batt_mv"] == 3900
    assert lte(t + 1 * S, f"{EUI},7,{up_req(VER, 0, 16)}") == (1, [])
    assert "ota" not in lora_rx._devices[EUI]
    t += 5 * MIN
    # 올리면 다음 LTE 보고의 대답에 명령 줄 하나 — 1분에 한 번만
    set_offer({EUI.upper(): name})                           # 대문자로 적어도 됨
    assert lte(t, f"{EUI},9,00") == (1, [cmd])
    assert lte(t + 10 * S, f"{EUI},9,00") == (1, [])
    assert lte(t + 59 * S, f"{EUI},9,00", f"{EUI},9,01") == (2, [])
    assert lte(t + 60 * S, f"{EUI},9,00", f"{EUI},9,01") == (2, [cmd])       # 한 POST 에 줄이 여럿이어도 명령은 하나
    assert lte(t + 61 * S, f"{EUI2},9,00") == (1, [])        # 다른 기기엔 안 보냄
    assert lora(t + 62 * S, EUI, 9, "00") is not None        # LoRa 로 온 것엔 대답이 없음 (알림 간격도 안 건드림)
    t += 2 * MIN
    # 줄 달라 → 그 대답에 줄 (받는 중이라 명령 줄은 없음)
    n, rep = lte(t, f"{EUI},7,{up_req(VER, 0, 16)}")
    assert n == 1 and len(rep) == 16 and [check_f(x, ota)[0] for x in rep] == list(range(16))
    assert rep == ["F," + x[2:].lower() for x in ota_srv.lines(ota, 0, 16)]
    assert not any(re.search(r"C,[0-9A-Fa-f]", x[1:]) for x in rep)          # 끊겨 읽혀도 명령 줄처럼 보일 꼬리가 없음
    assert lora_rx._devices[EUI]["ota_req"] == {"ver": VER, "idx": 0, "n": 16, "lines": inf["lines"], "rx_ms": t}
    n, rep = lte(t + 1 * S, f"{EUI},7,{up_req(VER, 3, 200)}")
    assert [check_f(x, ota)[0] for x in rep] == list(range(3, 35))           # 한 번에 32줄까지
    n, rep = lte(t + 2 * S, f"{EUI},7,{up_req(VER, inf['lines'] - 2, 16)}")
    assert [check_f(x, ota)[0] for x in rep] == [inf["lines"] - 2, inf["lines"] - 1]
    assert lte(t + 3 * S, f"{EUI},7,{up_req(VER, inf['lines'], 16)}") == (1, [])
    assert lte(t + 4 * S, f"{EUI},7,{up_req(VER, 0xFFFF, 255)}") == (1, [])
    assert lte(t + 5 * S, f"{EUI},7,{up_req(VER + 1, 0, 16)}") == (1, [])    # 다른 판을 달라면 안 줌
    assert lte(t + 6 * S, f"{EUI},7,{up_req(VER, 0, 0)}") == (1, [])
    n, rep = lte(t + 7 * S, *[f"{EUI},7,{up_req(VER, 0, 32)}"] * 5)          # POST 하나의 대답은 64줄까지
    assert n == 5 and len(rep) == 64
    assert lte(t + 8 * S, f"{EUI2},7,{up_req(VER, 0, 16)}") == (1, [])       # 올려 둔 것이 없는 기기는 줄도 못 받음
    assert lte(t + 30 * S, f"{EUI},9,00") == (1, [])         # 받는 중 (마지막으로 달라고 한 지 1분 안)
    assert lte(t + 66 * S, f"{EUI},9,00") == (1, [])
    assert lte(t + 67 * S, f"{EUI},9,00") == (1, [cmd])      # 1분 넘게 안 달라면 다시 알림
    # 틀린 포트 7 이 섞여도 같은 POST 의 다른 줄은 그대로
    t += 5 * MIN
    rx0 = lora_rx._devices[EUI]["rx_total"]
    n, rep = lte(t, f"{EUI},7,ffff", f"{EUI},7,", f"{EUI},7,{up_status(VER, 2)[:-2]}", f"{EUI},7,{up_req(VER, 7, 2)}", f"{EUI},9,00",
                 f"{EUI},7,03{'00' * 7}")
    assert n == 6 and [check_f(x, ota)[0] for x in rep] == [7, 8]
    assert lora_rx._devices[EUI]["rx_total"] == rx0 + 1 and "ota" not in lora_rx._devices[EUI]
    assert lora(t + 1 * S, EUI, 7, "ffff") is None           # LoRa 로 온 틀린 것 · 줄 달라는 것도 조용히 버림
    assert lora(t + 2 * S, EUI, 7, up_req(VER, 0, 16)) is None
    try:
        lte(t + 3 * S, f"{EUI},7,zz")                        # 16진이 아닌 줄은 전처럼 POST 전체가 400
        raise AssertionError("16진이 아닌 줄을 받아들임")
    except ValueError:
        pass
    # 상태 → 기기의 ota 칸 · latest.json · 추적 사건. 같은 상태가 LoRa 로 또 와도 한 번만
    t += 5 * MIN
    def ota_events():
        return [e for e in lora_rx._devices[EUI]["track"]["events"] if e["kind"] == "ota"]
    ev0 = len(ota_events())
    hx = up_status(VER, 2, 0, 0, 1)
    assert lte(t, f"{EUI},7,{hx}")[0] == 1
    o = lora_rx._devices[EUI]["ota"]
    assert (o["type"], o["ver"], o["state"], o["state_name"], o["err"], o["pct"], o["run_ver"], o["rx_ms"], o["via"]) == \
           ("status", VER, 2, "받는 중", 0, 0, 1, t, "lte")
    saved = json.load(open(lora_rx.LATEST, encoding="utf-8"))["devices"][EUI]["ota"]
    assert saved["state"] == 2 and saved["rx_ms"] == t and saved["via"] == "lte"
    ev = ota_events()
    assert len(ev) == ev0 + 1 and ev[-1]["ms"] == t and "받는 중" in ev[-1]["text"] and "1A2B3C4D" in ev[-1]["text"]
    assert lora(t + 3 * S, EUI, 7, hx) is None
    o = lora_rx._devices[EUI]["ota"]
    assert len(ota_events()) == ev0 + 1 and o["rx_ms"] == t and o["lora_ms"] == t + 3 * S and o["lte_ms"] == t
    # 실패 3번이면 그만 알림 — 두 길로 온 같은 실패는 한 번으로 셈
    t += 5 * MIN
    fail = up_status(VER, 5, 8, 40, 1)
    lte(t, f"{EUI},7,{fail}")
    lora(t + 2 * S, EUI, 7, fail)
    lte(t + 5 * S, f"{EUI},7,{fail}")                        # 같은 길로 바로 또 옴 (다시 보냄)
    assert lora_rx._ota_dev[EUI]["fails"] == {VER: 1} and get_offer() == {EUI.upper(): name}
    lte(t + 70 * S, f"{EUI},7,{up_status(VER + 1, 5, 8, 0, 1)}")             # 다른 판의 실패는 안 셈
    lora(t + 80 * S, EUI, 7, fail)                           # LoRa 가 먼저
    lte(t + 82 * S, f"{EUI},7,{fail}")
    assert lora_rx._ota_dev[EUI]["fails"] == {VER: 2} and get_offer() == {EUI.upper(): name}
    assert lte(t + 150 * S, f"{EUI},7,{fail}") == (1, [])    # 세 번째 → 그만 (이 대답에도 명령 줄 없음)
    assert get_offer() == {}
    done = get_done()
    assert len(done) == 1 and (done[0]["eui"], done[0]["file"], done[0]["ver"], done[0]["result"], done[0]["state"], done[0]["err"]) == \
           (EUI, name, "1A2B3C4D", "failed", 5, 8)
    assert lte(t + 5 * MIN, f"{EUI},9,00") == (1, [])
    assert lte(t + 5 * MIN, f"{EUI},7,{up_req(VER, 0, 16)}") == (1, [])
    # 다시 올림: 받음(4) · 새 판으로 켜짐(6) 뒤엔 명령을 쉬고, 확정(7 · 지금 판 = 올려 둔 판)이면 끝
    t += 20 * MIN
    set_offer({EUI: name, EUI2: name})
    assert lte(t, f"{EUI},9,00", f"{EUI2},9,00") == (2, [cmd, cmd])          # 두 기기가 한 POST 에 — 기기마다 하나
    lte(t + 10 * S, f"{EUI},7,{up_status(VER, 4, 0, 100, 1)}")
    assert lte(t + 3 * MIN, f"{EUI},9,00") == (1, [])
    lte(t + 4 * MIN, f"{EUI},7,{up_status(VER, 6, 0, 100, VER)}")
    assert lte(t + 9 * MIN, f"{EUI},9,00") == (1, [])
    lte(t + 10 * MIN, f"{EUI},7,{up_status(VER, 7, 0, 100, 1)}")             # 확정인데 지금 판이 다름 → 안 끝남
    assert get_offer() == {EUI: name, EUI2: name}
    assert lora(t + 11 * MIN, EUI, 7, up_status(VER, 7, 0, 100, VER)) is None    # 확정이 LoRa 로 와도 끝
    assert get_offer() == {EUI2: name}
    assert [d["result"] for d in get_done()] == ["failed", "confirmed"] and get_done()[1]["run_ver"] == "1A2B3C4D"
    assert lora_rx._devices[EUI]["ota"]["state"] == 7 and lora_rx._devices[EUI]["ota"]["via"] == "lora"
    assert lte(t + 12 * MIN, f"{EUI},7,{up_status(VER, 7, 0, 100, VER)}") == (1, [])   # 같은 확정이 LTE 로 또 와도 그대로
    assert len(get_done()) == 2
    assert lte(t + 30 * MIN, f"{EUI},9,00") == (1, [])
    # 되돌림(8) → 끝
    assert lte(t + 30 * MIN, f"{EUI2},9,00") == (1, [cmd])
    assert lte(t + 31 * MIN, f"{EUI2},7,{up_status(VER, 8, 0, 0, 1)}") == (1, [])
    assert get_offer() == {} and get_done()[2]["result"] == "rolled_back" and get_done()[2]["eui"] == EUI2
    # 이미 그 판으로 돌고 있으면 (실패 · 지금 판과 같음) 한 번에 끝
    t += 60 * MIN
    set_offer({EUI: name})
    assert lte(t, f"{EUI},9,00") == (1, [cmd])
    assert lte(t + 2 * S, f"{EUI},7,{up_status(VER, 5, 3, 0, VER)}") == (1, [])
    assert get_offer() == {} and get_done()[3]["result"] == "already"
    # 파일 이름에 폴더 표시 · 없는 파일 · 깨진 파일 · 깨진 offer.json → 안 알리고, 받기는 그대로
    t += 60 * MIN
    shutil.copy(os.path.join(OTA_DIR, name), os.path.join(TMP, "outside.ota"))
    os.makedirs(os.path.join(OTA_DIR, "sub"), exist_ok=True)
    shutil.copy(os.path.join(OTA_DIR, name), os.path.join(OTA_DIR, "sub", "in.ota"))
    with open(os.path.join(OTA_DIR, "junk.ota"), "wb") as f:
        f.write(b"\x00" * 4800)
    for i, bad in enumerate(("../../outside.ota", "sub/in.ota", os.path.join(OTA_DIR, name), "..", "", "none.ota", "junk.ota", 5, None, ["x"])):
        set_offer({EUI: bad})
        assert lte(t + i * 2 * MIN, f"{EUI},9,00", f"{EUI},7,{up_req(VER, 0, 4)}") == (2, []), bad
    with open(os.path.join(OTA_DIR, "offer.json"), "w", encoding="utf-8") as f:
        f.write("{ 깨짐")
    assert lte(t + 30 * MIN, f"{EUI},9,00") == (1, [])
    with open(os.path.join(OTA_DIR, "offer.json"), "w", encoding="utf-8") as f:
        f.write("[1, 2]")
    assert lte(t + 32 * MIN, f"{EUI},9,00") == (1, [])
    os.remove(os.path.join(OTA_DIR, "offer.json"))
    assert lte(t + 34 * MIN, f"{EUI},9,00") == (1, [])
    # 파일을 바꿔 올리면(같은 이름 · 다른 내용) 새 내용으로 줌
    t += 60 * MIN
    r = pack("--bin", os.path.join(WORK, "fw.bin"), "--board", "3", "--out", OTA_DIR, "--ver", "00000009")
    name9 = "gasmeter_pcb3_3-00000009.ota"
    ota9 = open(os.path.join(OTA_DIR, name9), "rb").read()
    set_offer({EUI: name9})
    assert lte(t, f"{EUI},9,00") == (1, [ota_srv.offer_line(9, len(ota9), 3)])
    n, rep = lte(t + 1 * S, f"{EUI},7,{up_req(9, 0, 2)}")
    assert [check_f(x, ota9)[0] for x in rep] == [0, 1]
    shutil.copy(os.path.join(OTA_DIR, name), os.path.join(OTA_DIR, name9))   # 내용이 판 1A2B3C4D 로 바뀜
    os.utime(os.path.join(OTA_DIR, name9), ns=(1, 1))
    assert lte(t + 2 * S, f"{EUI},7,{up_req(9, 0, 2)}") == (1, [])
    n, rep = lte(t + 3 * S, f"{EUI},7,{up_req(VER, 0, 2)}")
    assert [check_f(x, ota)[0] for x in rep] == [0, 1]
    set_offer({})


def test_reply_body():
    ls = ["C,071A2B3C4D00140002"] + ["F," + x[2:].lower() for x in ota_srv.lines(bytes(range(48)) * 40, 0, 32)]
    body = lora_rx.lte_reply_body(ls)
    assert body.endswith(b"\n") and not body.endswith(b"\n\n") and b"\r" not in body and body.decode("ascii").split("\n")[:-1] == ls
    assert all(len(x) <= 127 for x in body.decode().split("\n"))
    assert lora_rx.lte_reply_body(["F," + "0" * 126, "C,07"]) == b"C,07\n"       # 128 글자 줄은 안 실음
    assert lora_rx.lte_reply_body(["F," + "0" * 125]) == b"F," + b"0" * 125 + b"\n"


def post(port, path, body):
    c = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    c.request("POST", path, body=body.encode("ascii"), headers={"User-Agent": "gm"})
    r = c.getresponse()
    out = (r.status, r.getheader("Content-Type"), r.getheader("Content-Length"), r.read())
    c.close()
    return out


def test_http(name, ota):
    """진짜 HTTP 로: 계량기처럼 알림을 받고 → 16줄씩 달라고 해 다 받고 → 상태를 올림"""
    srv = lora_rx.ThreadingHTTPServer(("127.0.0.1", 0), lora_rx.Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    port = srv.server_address[1]
    path = "/lte/" + lora_rx.TOKEN
    eui = "70b3d57ed006abcd"
    try:
        # 올려 둔 것이 없을 땐 전과 같은 JSON 대답
        st, ct, cl, body = post(port, path, f"{eui},9,00\n")
        assert (st, ct, json.loads(body)) == (200, "application/json; charset=utf-8", {"ok": True, "n": 1})
        st, ct, cl, body = post(port, path, f"70b3d57ed006ffff,7,{up_req(VER, 0, 16)}\n")   # 줄을 달라고 해도 (다른 기기)
        assert st == 200 and ct.startswith("application/json") and json.loads(body) == {"ok": True, "n": 1}
        assert post(port, "/lte/" + "x" * len(lora_rx.TOKEN), f"{eui},9,00\n")[0] == 404
        assert post(port, path, "not a line\n")[0] == 400
        # 올림 → 명령 줄
        set_offer({eui: name})
        st, ct, cl, body = post(port, path, f"{eui},9,00\n")
        assert (st, ct, int(cl)) == (200, "text/plain", len(body))
        assert body == (ota_srv.offer_line(VER, len(ota), BOARD) + "\n").encode()
        hx, crc = body.decode().strip()[2:].split(",")                      # 계량기가 푸는 대로: C,<07 판4 길이3 보드1>,<CRC>
        c = bytes.fromhex(hx)
        assert int(crc, 16) == ota_srv.crc16(c)
        assert len(c) == 9 and c[0] == 7
        ver, size, board = int.from_bytes(c[1:5], "big"), int.from_bytes(c[5:8], "big"), c[8]
        assert (ver, size, board) == (VER, len(ota), BOARD) and size % 48 == 0
        # 16줄씩 다 받음 (본문은 줄마다 \n, 끝에도 \n, 127 글자 이하)
        lines, got = size // 48, {}
        while len(got) < lines:
            idx = next(i for i in range(lines) if i not in got)
            st, ct, cl, body = post(port, path, f"{eui},7,{up_req(ver, idx, 16)}\n")
            assert (st, ct, int(cl)) == (200, "text/plain", len(body)) and body.endswith(b"\n")
            for ln in body.decode("ascii").split("\n")[:-1]:
                assert len(ln) <= 127 and ln.startswith("F,")
                i, d = check_f(ln, ota)
                got[i] = d
        whole = b"".join(got[i] for i in range(lines))
        assert whole == ota and hashlib.sha256(whole[:-64]).hexdigest() == ota_srv.info(ota)["sha256"]
        # LoRa 쪽(ChirpStack 이벤트)으로 온 상태도 받음 — 대답은 전과 같은 JSON
        c = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
        c.request("POST", "/?event=up", body=json.dumps({"deviceInfo": {"devEui": eui, "deviceName": "pcb3_2"}, "fPort": 7, "fCnt": 3,
                  "data": base64.b64encode(bytes.fromhex(up_status(ver, 4, 0, 100, 1))).decode()}).encode())
        r = c.getresponse()
        assert r.status == 200 and json.loads(r.read()) == {"ok": True}
        c.close()
        assert lora_rx._devices[eui]["ota"]["state"] == 4 and lora_rx._devices[eui]["ota"]["via"] == "lora"
        # 확정 → JSON 대답으로 돌아가고 더는 안 알림
        st, ct, cl, body = post(port, path, f"{eui},7,{up_status(ver, 7, 0, 100, ver)}\n")
        assert st == 200 and ct.startswith("application/json")
        assert get_offer() == {} and get_done()[-1]["eui"] == eui and get_done()[-1]["result"] == "confirmed"
        st, ct, cl, body = post(port, path, f"{eui},9,00\n")
        assert ct.startswith("application/json") and json.loads(body) == {"ok": True, "n": 1}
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
        step("CRC · 포트 7 풀기 · 명령 07", test_crc_and_decode)
        step("키 만들기 · 공개 키 머리 파일", test_keygen)
        name, ota = step("묶기 · 서명 (openssl 로 따로 검사) · info", test_pack)
        step("줄로 나눠 주기", test_lines, ota)
        step("알림 → 줄 달라 → 상태 → 끝 (수신기 함수)", test_flow, name, ota)
        step("대답 본문 모양", test_reply_body)
        step("HTTP 로 처음부터 끝까지", test_http, name, ota)
        assert REPO_TOKEN_WAS or not os.path.exists(REPO_TOKEN), "저장소에 lte_token.txt 가 생김"
        assert not os.path.exists(os.path.join(HERE, "ota")), "저장소에 ota 폴더가 생김"
    finally:
        if OWN_TMP:
            shutil.rmtree(TMP, ignore_errors=True)
    print(f"모두 통과 ({len(steps)}묶음)")


if __name__ == "__main__":
    main()
