#!/usr/bin/env python3
"""원격 갱신 파일(.ota) 만들기 — ELF → bin → 판 번호 찾기 → 서명 → <out>/gasmeter_pcb3_<보드>-<판 8 hex>-<DevEUI 끝 4글자>.ota

형식은 bench/server/ota_srv.py (= Core/Inc/ota.h): bin(0xFF 로 채움) + 설명 16 B + 서명 64 B(ECDSA P-256 r‖s).
서명은 OpenSSL 명령으로 함 (파이썬 cryptography 모듈 없이). 비밀 키는 저장소 밖에 둠.

쓰는 법 (먼저 source ~/toolchains/env.sh — arm-none-eabi-objcopy 를 씀):
    python3 tools/ota_pack.py --keygen                                   # 키가 없으면 만들고 Core/Inc/ota_pubkey.h 를 다시 씀
    python3 tools/ota_pack.py --elf build.nosync/gasmeter_pcb3_2.elf --board 2 --eui <그 기기 DevEUI 16진 16글자>
    python3 tools/ota_pack.py --bin fw.bin --board 3 --ver 1A2B3C4D --no-eui-check      # bin 을 바로 (시험용)

옵션: --key <pem>(기본 ~/bench/server/ota_key.pem) · --out <폴더>(기본 ~/bench/server/ota) · --ver <hex>(bin 안 표 대신)
      --pubkey-out <경로>(--keygen 이 쓰는 머리 파일, 기본 Core/Inc/ota_pubkey.h)
판 번호: bin 안의 글자 표 "GMFWVER:XXXXXXXX" (16진 8자리). 없으면 --ver 로 줘야 함.
기기 확인 (12/17): 기기마다 키 · DevEUI 가 펌웨어에 들어 있어(secrets.h) 한 기기의 파일을 다른 기기가 받으면 그 기기 행세를 함.
    --eui <DevEUI> 를 꼭 줌 → bin 안에 그 8 바이트(16진 글자 차례 그대로)가 없으면 안 묶음. 시험용 파일만 --no-eui-check 로 건너뜀
    (수신기 lora_rx.py 도 같은 것을 확인해, DevEUI 가 없는 파일은 그 기기에 안 알림).
파일 이름 (12/17): gasmeter_pcb3_<보드>-<판>-<DevEUI 소문자 끝 4글자>.ota (예: gasmeter_pcb3_3-6B239F2B-c92a.ota) — 파일마다 그 기기의 키가 들어 있어
    같은 판을 두 기기용으로 묶어도 서로 덮어쓰지 않게. --no-eui-check 로 묶은 시험용 파일만 옛 이름 gasmeter_pcb3_<보드>-<판>.ota.
    수신기는 offer.json 에 적힌 이름을 그대로 읽으므로 옛 이름의 파일도 전처럼 알림.
만든 뒤 계량기에 알리려면 <out>/offer.json 에 {"<DevEUI 소문자>": "<파일 이름>"} 을 적음 (수신기 lora_rx.py 가 읽음).
"""
import argparse
import glob
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(_HERE, "..", "bench", "server"))
import ota_srv  # noqa: E402

KEY_DEFAULT = "~/bench/server/ota_key.pem"
OUT_DEFAULT = "~/bench/server/ota"
PUBKEY_DEFAULT = os.path.join(_HERE, "..", "Core", "Inc", "ota_pubkey.h")
VER_TAG = re.compile(rb"GMFWVER:([0-9A-Fa-f]{8})")
PUBKEY_HEAD = "/* 원격 갱신 서명 검사용 공개 키 (P-256) — tools/ota_pack.py --keygen 이 씀. 비밀 키는 저장소 밖 (~/bench/server/ota_key.pem) */"


class Stop(Exception):
    """쓰는 사람에게 한 줄로 알리고 끝낼 일"""


def run(cmd, data=None):
    """명령을 돌려 표준 출력을 돌려줌. 실패면 Stop"""
    try:
        r = subprocess.run(cmd, input=data, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
    except OSError as e:
        raise Stop(f"{cmd[0]} 를 못 돌림: {e}") from e
    if r.returncode != 0:
        raise Stop(f"{cmd[0]} {cmd[1] if len(cmd) > 1 else ''} 실패: " + r.stderr.decode("utf-8", "replace").strip()[:300])
    return r.stdout


def find_objcopy():
    p = shutil.which("arm-none-eabi-objcopy")
    if p:
        return p
    for p in sorted(glob.glob(os.path.expanduser("~/toolchains/*/bin/arm-none-eabi-objcopy")), reverse=True):
        if os.access(p, os.X_OK):
            return p
    raise Stop("arm-none-eabi-objcopy 가 없음 — 먼저 source ~/toolchains/env.sh")


def elf_to_bin(elf):
    if not os.path.isfile(elf):
        raise Stop(f"ELF 가 없음: {elf}")
    with tempfile.TemporaryDirectory(prefix="ota_pack_") as d:
        out = os.path.join(d, "fw.bin")
        run([find_objcopy(), "-O", "binary", elf, out])
        with open(out, "rb") as f:
            return f.read()


def find_ver(b):
    """bin 안의 "GMFWVER:XXXXXXXX" → 판 번호. 없으면 None, 서로 다른 값이 여럿이면 Stop"""
    vers = sorted({int(m.group(1), 16) for m in VER_TAG.finditer(b)})
    if len(vers) > 1:
        raise Stop("bin 안에 판 번호 표가 여럿이고 값이 다름: " + " ".join("%08X" % v for v in vers))
    return vers[0] if vers else None


def rs_to_der(rs):
    """r‖s 64 B → DER (SEQ { INT r, INT s }) — openssl 로 다시 검사할 때 씀"""
    def integer(v):
        v = v.lstrip(b"\x00") or b"\x00"
        if v[0] & 0x80:
            v = b"\x00" + v
        return b"\x02" + bytes([len(v)]) + v
    body = integer(rs[:32]) + integer(rs[32:])
    return b"\x30" + bytes([len(body)]) + body


def pub_point(key):
    """비밀 키 → 공개 점 (X 32 B, Y 32 B)"""
    der = run(["openssl", "pkey", "-in", key, "-pubout", "-outform", "DER"])
    if len(der) != 91 or der[-65] != 0x04 or b"\x2a\x86\x48\xce\x3d\x03\x01\x07" not in der:
        raise Stop("P-256 키가 아님: " + key)
    return der[-64:-32], der[-32:]


def pubkey_header(x, y):
    def arr(name, v):
        return "static const uint8_t %s[32] = { %s };\n" % (name, ", ".join("0x%02X" % c for c in v))
    return PUBKEY_HEAD + "\n#pragma once\n#include <stdint.h>\n" + arr("OTA_PUBKEY_X", x) + arr("OTA_PUBKEY_Y", y)


def keygen(key, pubkey_out):
    if not os.path.exists(key):
        os.makedirs(os.path.dirname(os.path.abspath(key)), exist_ok=True)
        pem = run(["openssl", "ecparam", "-name", "prime256v1", "-genkey", "-noout"])
        fd = os.open(key, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)   # 처음부터 나만 읽게
        with os.fdopen(fd, "wb") as f:
            f.write(pem)
        os.chmod(key, 0o600)
        print(f"키를 새로 만듦: {key} (비밀 — 저장소에 올리지 말 것 · 잃으면 현장 기기를 원격으로 못 바꿈)")
    else:
        print(f"키가 이미 있음 — 그대로 씀: {key}")
    x, y = pub_point(key)
    os.makedirs(os.path.dirname(os.path.abspath(pubkey_out)), exist_ok=True)
    with open(pubkey_out, "w", encoding="utf-8") as f:
        f.write(pubkey_header(x, y))
    print(f"공개 키를 씀: {os.path.normpath(pubkey_out)}")


def sign_with(key, d):
    """해시 32 B → r‖s 64 B (openssl pkeyutl: 해시를 그대로 넣어 ECDSA 서명)"""
    def sign(dig):
        dfile = os.path.join(d, "digest.bin")
        with open(dfile, "wb") as f:
            f.write(dig)
        return ota_srv.der_to_rs(run(["openssl", "pkeyutl", "-sign", "-inkey", key, "-in", dfile]))
    return sign


def verify(key, ota, d):
    """다 만든 파일을 다시 풀어 openssl 로 서명 검사 (공개 키로). 틀리면 Stop"""
    n = len(ota) - ota_srv.TRAILER
    dig = ota_srv.digest(ota[:n], ota[n:n + ota_srv.META_LEN])
    paths = {k: os.path.join(d, k) for k in ("v_digest.bin", "v_sig.der", "v_pub.pem")}
    with open(paths["v_digest.bin"], "wb") as f:
        f.write(dig)
    with open(paths["v_sig.der"], "wb") as f:
        f.write(rs_to_der(ota[-ota_srv.SIG_LEN:]))
    with open(paths["v_pub.pem"], "wb") as f:
        f.write(run(["openssl", "pkey", "-in", key, "-pubout"]))
    try:
        run(["openssl", "pkeyutl", "-verify", "-pubin", "-inkey", paths["v_pub.pem"], "-in", paths["v_digest.bin"], "-sigfile", paths["v_sig.der"]])
    except Stop as e:
        raise Stop("만든 서명이 검사에서 틀림 — 파일을 안 씀") from e


def ota_name(board, ver, eui=None):
    """만드는 파일 이름. eui(DevEUI 16진 16글자)를 주면 그 끝 4글자(소문자)를 붙임 (12/17) — 기기마다 파일이 따로 (내용에 그 기기의 키가 있음).
    안 주면(--no-eui-check 시험용) 옛 이름 그대로."""
    return "gasmeter_pcb3_%d-%08X%s.ota" % (board, ver, "-" + eui.lower()[-4:] if eui else "")


def pack(a):
    key = os.path.expanduser(a.key)
    out_dir = os.path.expanduser(a.out)
    if not os.path.isfile(key):
        raise Stop(f"키가 없음: {key} (처음이면 --keygen)")
    if a.bin:
        if not os.path.isfile(a.bin):
            raise Stop(f"bin 이 없음: {a.bin}")
        with open(a.bin, "rb") as f:
            raw = f.read()
        src = a.bin
    else:
        raw = elf_to_bin(a.elf)
        src = a.elf
    if not raw:
        raise Stop("bin 이 비었음")
    m = re.search(r"pcb3_(\d)", os.path.basename(src))
    if m and int(m.group(1)) != a.board:
        raise Stop(f"파일 이름은 PCB3_{m.group(1)} 인데 --board {a.board} — 다른 보드용으로 묶지 않음")
    # 이 기기용으로 빌드한 펌웨어인지 (12/17 유섭님): bin 안에 그 기기 DevEUI 8 바이트가 있어야 함. 없으면 다른 기기의 secrets.h 로 빌드한 것 →
    # 받은 기기가 그 기기의 키 · DevEUI 로 켜짐. 수신기(lora_rx.py _ota_same_dev)도 같은 것을 보고 안 알림
    eui = eui_n = None
    if a.no_eui_check:
        print("주의: 기기 DevEUI 확인을 건너뜀 (--no-eui-check, 시험용) — 수신기는 DevEUI 가 안 든 파일을 그 기기에 안 알림", file=sys.stderr)
    else:
        eui = a.eui.strip().lower()
        eui_n = raw.count(bytes.fromhex(eui))
        if eui_n == 0:
            raise Stop(f"bin 안에 DevEUI {eui} 8 바이트가 없음 — 다른 기기용으로 빌드한 펌웨어(secrets.h 의 DevEUI)이거나 --eui 가 틀림. "
                       "그 기기가 받으면 다른 기기의 키 · DevEUI 로 켜지므로 안 묶음")
    tag = find_ver(raw)
    if a.ver is not None:
        try:
            ver = int(a.ver, 16)
        except ValueError as e:
            raise Stop("--ver 는 16진 (예: 1A2B3C4D)") from e
        if not 0 <= ver <= 0xFFFFFFFF:
            raise Stop("--ver 는 16진 8자리까지")
        if tag is not None and tag != ver:
            print(f"주의: bin 안의 판 번호 표는 {tag:08X} 인데 --ver {ver:08X} 로 묶음 — 계량기가 켜진 뒤 알리는 판과 달라 '확정'이 안 맞을 수 있음", file=sys.stderr)
    elif tag is not None:
        ver = tag
    else:
        raise Stop('bin 안에 판 번호 표 "GMFWVER:XXXXXXXX" 가 없음 — --ver <hex> 로 줄 것')
    # 묶는 펌웨어 안에 이 키의 공개 키(X · Y)가 들어 있는지 — 없으면 OTA 를 끈 판(OTA_ENABLE 기본 OFF)이거나 다른 키로 만든 판.
    # 받은 기기는 바꾸고 확정까지 하지만 그 뒤 원격으로 다시 못 고침 (12/3 검수 7번). ELF 는 막고, 시험용 --bin 은 주의만
    px, py = pub_point(key)
    if px not in raw or py not in raw:
        msg = ("묶는 펌웨어에 이 키의 공개 키가 없음 — OTA 를 끈 빌드(-DOTA_ENABLE=ON 이 아님)이거나 다른 키로 만든 판. "
               "받은 기기는 다음부터 원격 갱신을 못 함")
        if a.elf and not a.allow_no_ota:
            raise Stop(msg + " (일부러면 --allow-no-ota)")
        print("주의: " + msg, file=sys.stderr)
    # 저장소의 공개 키(펌웨어에 들어가는 것)와 이 키가 짝인지 — 아니면 계량기가 다 받고 나서 서명에서 버림(LTE 데이터만 씀)
    try:
        with open(os.path.expanduser(a.pubkey_out), encoding="utf-8") as f:
            if f.read() != pubkey_header(*pub_point(key)):
                print(f"주의: {os.path.normpath(a.pubkey_out)} 의 공개 키가 이 키({key})와 짝이 아님 — 계량기가 서명에서 버릴 수 있음", file=sys.stderr)
    except OSError:
        pass
    with tempfile.TemporaryDirectory(prefix="ota_pack_") as d:
        try:
            ota = ota_srv.build(raw, ver, a.board, sign_with(key, d))
        except ValueError as e:
            raise Stop(f"묶기 실패: {e} (bin {len(raw)} B, 최대 {ota_srv.MAX_SIZE - ota_srv.TRAILER} B)") from e
        verify(key, ota, d)
    inf = ota_srv.info(ota)
    if (inf["ver"], inf["board"]) != (ver, a.board):
        raise Stop("만든 파일의 꼬리가 넣은 값과 다름")
    os.makedirs(out_dir, exist_ok=True)
    name = ota_name(a.board, ver, eui)
    path = os.path.join(out_dir, name)
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:      # 수신기가 읽는 폴더라 다 쓴 뒤 이름을 바꿈
        f.write(ota)
    os.replace(tmp, path)
    print(f"만듦: {path}")
    print(f"  크기 {inf['size']} B (bin {len(raw)} B) · {inf['lines']}줄 · 판 {inf['ver']:08X} · 보드 PCB3_{inf['board']}")
    print(f"  sha256(bin+설명) {inf['sha256']}")
    print(f"  sha256(파일)     {hashlib.sha256(ota).hexdigest()}")
    if eui:
        print(f"  기기 DevEUI {eui} 확인함 (bin 안에 {eui_n}번) — 이 기기에만 알릴 것")
    else:
        print("  기기 DevEUI 확인 안 함 (--no-eui-check)")
    print(f'  알리려면 {os.path.join(out_dir, "offer.json")} 에 {{"{eui or "<DevEUI 소문자>"}": "{name}"}}')


def main(argv=None):
    ap = argparse.ArgumentParser(description="원격 갱신 파일(.ota) 만들기 · 서명 키 만들기")
    ap.add_argument("--elf", help="펌웨어 ELF (arm-none-eabi-objcopy 로 bin 을 뽑음)")
    ap.add_argument("--bin", help="ELF 대신 bin 을 바로 (시험용)")
    ap.add_argument("--board", type=int, choices=(2, 3), help="보드: 2 = PCB3_2, 3 = PCB3_3")
    ap.add_argument("--key", default=KEY_DEFAULT, help="서명 키 PEM (기본 %(default)s)")
    ap.add_argument("--out", default=OUT_DEFAULT, help="만든 파일을 둘 폴더 (기본 %(default)s)")
    ap.add_argument("--ver", help="판 번호 16진 (bin 안의 GMFWVER 표 대신)")
    ap.add_argument("--allow-no-ota", action="store_true", help="펌웨어에 이 키의 공개 키가 없어도 묶음 (OTA 를 끄는 마지막 판을 일부러 낼 때만)")
    ap.add_argument("--eui", help="이 파일을 받을 기기의 DevEUI 16진 16글자 — bin 안에 그 8 바이트가 없으면 안 묶음 (묶을 때 꼭 줌)")
    ap.add_argument("--no-eui-check", action="store_true", help="기기 DevEUI 확인을 건너뜀 (DevEUI 가 안 든 시험용 파일만)")
    ap.add_argument("--keygen", action="store_true", help="키가 없으면 만들고 공개 키 머리 파일을 다시 씀")
    ap.add_argument("--pubkey-out", default=PUBKEY_DEFAULT, help="--keygen 이 쓰는 머리 파일 (기본 Core/Inc/ota_pubkey.h)")
    a = ap.parse_args(argv)
    if a.elf and a.bin:
        ap.error("--elf 와 --bin 은 하나만")
    if not (a.elf or a.bin) and not a.keygen:
        ap.error("--elf 가 필요함 (키만 만들려면 --keygen)")
    if (a.elf or a.bin) and a.board is None:
        ap.error("--board 2|3 가 필요함")
    if a.eui and a.no_eui_check:
        ap.error("--eui 와 --no-eui-check 는 하나만")
    if a.eui and not re.fullmatch(r"[0-9A-Fa-f]{16}", a.eui.strip()):
        ap.error("--eui 는 DevEUI 16진 16글자")
    if (a.elf or a.bin) and not (a.eui or a.no_eui_check):
        ap.error("--eui <받을 기기 DevEUI 16진 16글자> 가 필요함 — 그 기기용으로 빌드한 펌웨어인지 확인함 (시험용 파일이면 --no-eui-check)")
    try:
        if a.keygen:
            keygen(os.path.expanduser(a.key), os.path.expanduser(a.pubkey_out))
        if a.elf or a.bin:
            pack(a)
    except Stop as e:
        print("안 됨:", e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
