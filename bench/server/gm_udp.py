#!/usr/bin/env python3
"""LTE UDP 보고 패킷 (12/7) — 암호화 + 서명. 형식 · 이유는 저장소 Core/Inc/gmudp.h (계량기 쪽 Core/Src/gmudp.c 와 같은 계산).

기본 모듈만 씀 (hashlib · hmac). ChaCha20 은 RFC 8439 2.4 그대로 — 한 시간에 몇 KB 라 느려도 됨.

    패킷 = 머리 24 B + 암호문 + 서명 12 B (전체 최대 1200 B · 평문 최대 1164 B)
    머리 = 종류(0xA1 올림 · 0xA2 내림) · 조각 번호 · 전체 길이 2 · DevEUI 8 · 순번 4 · 머리 서명 8
    머리 서명 hm = HMAC-SHA256(K_mac, "gm-udp hdr" ‖ 머리 앞 16 B ‖ [내림만: 대답하는 올림의 서명])[:8]
      — 풀기 전에 값싸게 거름 (12/7 3차 검수: 진짜 DevEUI · 새 ctr 를 단 위조도 풀어야 거르던 것. 파이썬 ChaCha20 은 1200 B 에 1 ms 쯤)
    서명 T = HMAC-SHA256(K_mac, 머리 24 B ‖ [내림만: 대답하는 올림의 서명] ‖ 평문)[:12]
    암호문 = 평문 XOR ChaCha20(K_올림 | K_내림, nonce = T, 블록 셈 0)
    올림 평문 = 기록들 [포트 1 · 길이 1 · 바이트] …
    내림 평문 = [상태 1 B (0 받음 · 1 기록 모양 틀림)] [조각 수 1 B = 이 대답의 전체 조각 수 1..8, 조각마다 같은 값] + 글 줄들 (줄마다 \n)
      줄 차례는 "C,…"(명령) → "A,…"(받은 순번) → "F,…"(갱신 줄) — C · A 는 늘 조각 0 에 들어감 (12/7 검수 고1)

    python3 bench/server/gm_udp.py newkey <DevEUI 16진>            # 새 기기 키를 만들어 udp_keys.json 과 Core/Inc/secrets.h 에 넣음 (값은 안 찍음)
    python3 bench/server/gm_udp.py newkey <DevEUI 16진> --rotate   # 이미 키가 있는 기기의 키를 바꿈 — 옛 키로 구운 계량기는 UDP · 갱신이 막힘
    python3 bench/server/gm_udp.py export <DevEUI 16진>            # udp_keys.json 에 있는 그 기기 키를 secrets.h 에 다시 넣음 (그 계량기 펌웨어를 다시 구울 때)
    python3 bench/server/gm_udp.py setctr <DevEUI 16진> <값> [--force]   # udp_ctr.json 의 그 기기 마지막 ctr 를 바꿈

  newkey 는 이미 키가 있는 기기면 멈춤 (12/7 2차 검수 S4: secrets.h 에는 키가 하나뿐이라, 다시 만들면 구운 계량기의 유일한 키가 사라짐).
  secrets.h 에 SECRET_DEV_EUI 가 있고 (0 이 아니고) 주어진 DevEUI 와 다르면 newkey · export 둘 다 멈춤 (다른 계량기 키를 굽지 않게).
  setctr: 계량기 플래시를 지워 ctr 가 처음부터 다시 시작하면 수신기가 '낡은 ctr' 로 버림 (로그에 계량기 ctr · 마지막 값이 찍힘).
    → 값 = 로그의 계량기 ctr − 1 로 맞춤. 지금 값보다 낮추는 것은 --force 가 있어야 함 — 그 사이 ctr 의 옛 패킷을 다시 받을 수 있게 되기 때문.
    수신기가 켜져 있어도 됨 (파일이 바뀐 것을 보고 다시 읽음). 키 파일 · ctr 파일 자리는 환경변수 GM_UDP_KEYS · GM_UDP_CTR (기본 ~/bench/server/).
"""
import hashlib
import hmac
import json
import os
import re
import struct
import sys
import tempfile

HEAD, HM, TAG, MAX = 16, 8, 12, 1200   # 머리 앞쪽(종류 … ctr) · 머리 서명 · 서명 · 패킷 최대
HDR = HEAD + HM                          # 머리 24 B
PLAIN_MAX = MAX - HDR - TAG
T_UP, T_DOWN = 0xA1, 0xA2
PARTS_MAX = 8            # 계량기는 대답 하나에 조각 8개까지 받음 (lte.h LTE_UDP_PARTS)
_M = 0xFFFFFFFF


def _rotl(v, n):
    return ((v << n) & _M) | (v >> (32 - n))


def _qr(x, a, b, c, d):
    x[a] = (x[a] + x[b]) & _M; x[d] = _rotl(x[d] ^ x[a], 16)
    x[c] = (x[c] + x[d]) & _M; x[b] = _rotl(x[b] ^ x[c], 12)
    x[a] = (x[a] + x[b]) & _M; x[d] = _rotl(x[d] ^ x[a], 8)
    x[c] = (x[c] + x[d]) & _M; x[b] = _rotl(x[b] ^ x[c], 7)


def chacha20(key, nonce, counter, data):
    """data 를 XOR 한 것을 돌려줌 (암호화 = 복호화)"""
    st = [0x61707865, 0x3320646E, 0x79622D32, 0x6B206574] + list(struct.unpack("<8L", key)) + [0] + list(struct.unpack("<3L", nonce))
    out = bytearray()
    for off in range(0, len(data), 64):
        st[12] = (counter + off // 64) & _M
        x = st[:]
        for _ in range(10):
            _qr(x, 0, 4, 8, 12); _qr(x, 1, 5, 9, 13); _qr(x, 2, 6, 10, 14); _qr(x, 3, 7, 11, 15)
            _qr(x, 0, 5, 10, 15); _qr(x, 1, 6, 11, 12); _qr(x, 2, 7, 8, 13); _qr(x, 3, 4, 9, 14)
        ks = struct.pack("<16L", *((x[i] + st[i]) & _M for i in range(16)))
        out += bytes(a ^ b for a, b in zip(data[off:off + 64], ks))
    return bytes(out)


def _h(key, *parts):
    return hmac.new(key, b"".join(parts), hashlib.sha256).digest()


def derive(master):
    """기기 키 32 B → (K_mac, K_올림, K_내림)"""
    if len(master) != 32:
        raise ValueError("기기 키는 32 B")
    return _h(master, b"gm-udp mac"), _h(master, b"gm-udp up"), _h(master, b"gm-udp dn")


def _hm(keys, head16, bind):
    """머리 서명 = HMAC(K_mac, "gm-udp hdr" ‖ 머리 앞 16 B ‖ bind) 앞 8 B"""
    return _h(keys[0], b"gm-udp hdr", head16, bind)[:HM]


def seal(keys, down, part, eui, ctr, plain, bind=b""):
    """패킷 하나. eui = 8 B, bind = 내림일 때 대답하는 올림의 서명 12 B"""
    if len(plain) > PLAIN_MAX or len(eui) != 8 or len(bind) not in (0, TAG):
        raise ValueError("패킷에 못 담음")
    h16 = struct.pack(">BBH8sL", T_DOWN if down else T_UP, part, HDR + len(plain) + TAG, eui, ctr & _M)
    hdr = h16 + _hm(keys, h16, bind)
    tag = _h(keys[0], hdr, bind, plain)[:TAG]
    return hdr + chacha20(keys[2] if down else keys[1], tag, 0, plain) + tag


def head(pkt):
    """머리만 읽음 (머리 서명 확인 전 값) → (종류, 조각, 길이, eui 8 B, ctr). 모양이 아니면 None"""
    if len(pkt) < HDR + TAG or len(pkt) > MAX:
        return None
    t, part, ln, eui, ctr = struct.unpack(">BBH8sL", pkt[:HEAD])
    return (t, part, ln, eui, ctr) if ln == len(pkt) and t in (T_UP, T_DOWN) else None


def head_ok(keys, down, pkt, bind=b""):
    """머리만 값싸게 확인 (풀지 않음, HMAC 한 번): 종류 · 길이 칸 = 패킷 길이 · 길이 범위 · 머리 서명 (끝까지 견줌).
    bind = 내림일 때 대답하는 올림의 서명 12 B (올림은 b"") — C 쪽 gmudp_head_ok 와 같음"""
    h = head(pkt)
    if h is None or h[0] != (T_DOWN if down else T_UP):
        return False
    return hmac.compare_digest(_hm(keys, pkt[:HEAD], bind), pkt[HEAD:HDR])


def open_(keys, down, pkt, bind=b""):
    """머리(head_ok) · 서명이 맞으면 평문, 아니면 None — 머리가 틀리면 풀지도 않음"""
    if not head_ok(keys, down, pkt, bind):
        return None
    tag = pkt[-TAG:]
    plain = chacha20(keys[2] if down else keys[1], tag, 0, pkt[HDR:-TAG])
    return plain if hmac.compare_digest(_h(keys[0], pkt[:HDR], bind, plain)[:TAG], tag) else None


def unpack_items(plain):
    """올림 평문 → [(포트, 바이트)]. 모양이 틀리면 ValueError"""
    out, i = [], 0
    while i < len(plain):
        if i + 2 > len(plain) or plain[i + 1] == 0 or i + 2 + plain[i + 1] > len(plain) or plain[i] > 9:
            raise ValueError("기록 모양이 틀림")
        out.append((plain[i], plain[i + 2:i + 2 + plain[i + 1]]))
        i += 2 + plain[i + 1]
    return out


def pack_items(items):
    return b"".join(bytes([p, len(b)]) + b for p, b in items)


def reply_parts(lines, status=0, line_max=127):
    """대답 줄들 → 조각마다의 평문 [상태 1 B · 조각 수 1 B + 줄들]. 계량기 줄 칸보다 긴 줄은 뺌.
    조각 8개를 넘는 줄은 버림 (뒤쪽 F 줄만 잘림 — 계량기가 다시 달라고 함). 조각 수는 모든 조각에 같은 값 (계량기가 다 받았는지 앎)"""
    room = PLAIN_MAX - 2
    bodies, cur = [], b""
    for r in lines:
        if len(r) > line_max:
            continue
        b = r.encode("ascii") + b"\n"
        if cur and len(cur) + len(b) > room:
            bodies.append(cur)
            cur = b""
        cur += b
    bodies.append(cur)
    bodies = bodies[:PARTS_MAX]
    return [bytes([status, len(bodies)]) + b for b in bodies]


# ---------- 기기 키 ----------

def _parse_keys(raw):
    """{"<DevEUI 16진>": "<키 64 hex>"} → {eui 8 B: 키 셋}. 모양이 틀린 줄은 하나씩 건너뜀 (12/7 검수 작10)"""
    out = {}
    for e, k in (raw.items() if isinstance(raw, dict) else ()):
        try:
            eui = bytes.fromhex(e)
            if len(eui) == 8:
                out[eui] = derive(bytes.fromhex(k))
        except (ValueError, TypeError, AttributeError):
            pass
    return out


def load_keys(path, strict=False):
    """udp_keys.json → {eui 8 B: (K_mac, K_올림, K_내림)}. 파일이 없으면 빈 것.
    strict 이면 파일을 못 읽거나 JSON 객체가 아닐 때 ValueError (수신기는 옛 키를 그대로 쥐고 다음에 다시 읽음),
    아니면 빈 것. 틀린 줄은 어느 쪽이든 건너뜀."""
    try:
        with open(path, encoding="utf-8") as f:
            raw = json.load(f)
        if not isinstance(raw, dict):
            raise ValueError("키 파일이 JSON 객체가 아님")
    except FileNotFoundError:
        return {}
    except (OSError, ValueError) as e:
        if strict:
            raise ValueError(f"키 파일을 못 읽음: {type(e).__name__}") from None
        return {}
    return _parse_keys(raw)


def write_private(path, data):
    """파일을 0600 임시 파일로 쓰고 fsync 뒤 os.replace — 반쯤 쓴 파일 · 0644 틈이 안 생김. data = bytes"""
    d = os.path.dirname(path) or "."
    fd, tmp = tempfile.mkstemp(dir=d, prefix="." + os.path.basename(path) + ".")   # mkstemp 는 늘 0600
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise
    try:                                   # 이름 바꾼 것까지 디스크에 (안 되는 파일 시스템이면 넘어감)
        dfd = os.open(d, os.O_RDONLY)
        try:
            os.fsync(dfd)
        finally:
            os.close(dfd)
    except OSError:
        pass


def dump_ctr(table):
    """ctr 표 {"<DevEUI 16진>": ctr} → 파일 바이트. 기기 하나에 한 줄 (indent=1) — 수신기 · setctr 둘 다 이걸로 씀"""
    return (json.dumps(table, indent=1, sort_keys=True) + "\n").encode("ascii")


def parse_ctr(raw):
    """읽은 JSON → {"<DevEUI 소문자>": ctr}. 모양이 틀리면 ValueError (한 줄이라도)"""
    if not isinstance(raw, dict) or not all(isinstance(e, str) and len(e) == 16 and all(c in "0123456789abcdefABCDEF" for c in e)
                                            and type(v) is int and 0 <= v <= _M for e, v in raw.items()):
        raise ValueError("{\"<DevEUI>\": ctr} 모양이 아님")
    return {e.lower(): v for e, v in raw.items()}


def _eui_arg(eui_hex):
    try:
        eui = bytes.fromhex(eui_hex)
    except ValueError:
        eui = b""
    if len(eui) != 8:
        raise SystemExit("DevEUI 는 16진 16자")
    return eui


def _read_keys_raw(keys_path):
    """키 파일 → JSON 객체 그대로. 없으면 {} · 못 읽으면 멈춤 (다른 기기 키가 지워지지 않게)"""
    try:
        with open(keys_path, encoding="utf-8") as f:
            raw = json.load(f)
        if not isinstance(raw, dict):
            raise ValueError("JSON 객체가 아님")
    except FileNotFoundError:
        return {}
    except (OSError, ValueError) as e:
        raise SystemExit(f"{keys_path} 를 못 읽음 ({type(e).__name__}) — 다른 기기 키가 지워지지 않게 멈춤. 파일을 고친 뒤 다시")
    return raw


def secrets_dev_eui(src):
    """secrets.h 글 → SECRET_DEV_EUI 8 B (주석은 뺌). 없으면 None, 있는데 못 읽으면 ValueError. 다른 값은 안 봄 · 안 찍음"""
    code = re.sub(r"/\*.*?\*/|//[^\n]*", " ", src, flags=re.S)
    if not re.search(r"\bSECRET_DEV_EUI\b", code):
        return None
    m = re.search(r"\bSECRET_DEV_EUI\s*\[\s*8?\s*\]\s*=\s*\{([^}]*)\}", code)
    try:
        b = bytes(int(x.strip(), 0) for x in m.group(1).split(",") if x.strip())
    except (AttributeError, ValueError):
        raise ValueError("SECRET_DEV_EUI 를 못 읽음") from None
    if len(b) != 8:
        raise ValueError("SECRET_DEV_EUI 가 8 B 가 아님")
    return b


def _open_secrets(eui, secrets_path):
    """secrets.h 를 쓸 수 있는지 · SECRET_DEV_EUI 가 eui 와 같은지 (0 이면 아직 안 넣은 것 — 넘어감) 확인하고 글을 돌려줌"""
    if not os.path.isfile(secrets_path) or not os.access(secrets_path, os.R_OK | os.W_OK) \
            or not os.access(os.path.dirname(os.path.abspath(secrets_path)), os.W_OK):
        raise SystemExit(f"{secrets_path} 가 없거나 못 씀 — secrets.example.h 를 복사해 만든 뒤 다시 (키 파일은 안 건드림)")
    with open(secrets_path, encoding="utf-8") as f:
        src = f.read()
    try:
        dev = secrets_dev_eui(src)
    except ValueError as e:
        raise SystemExit(f"{secrets_path}: {e} — 고친 뒤 다시 (아무것도 안 바꿈)")
    if dev is not None and dev != bytes(8) and dev != eui:
        raise SystemExit(f"{secrets_path} 의 SECRET_DEV_EUI 가 {eui.hex()} 가 아님 — 다른 계량기의 secrets.h 에 키를 넣지 않게 멈춤 (아무것도 안 바꿈)")
    return src


def _with_key(src, key):
    """secrets.h 글에서 옛 UDP 키 칸을 빼고 끝에 새 칸을 붙임"""
    beg, end = "/* UDP 기기 키 — gm_udp.py newkey 가 넣음 */\n", "/* UDP 기기 키 끝 */\n"
    if beg in src and end in src:
        src = src[:src.index(beg)] + src[src.index(end) + len(end):]
    rows = [", ".join("0x%02X" % b for b in key[i:i + 8]) for i in range(0, 32, 8)]
    return src.rstrip("\n") + "\n" + beg + "#define SECRETS_HAVE_UDP_KEY 1\nstatic const uint8_t SECRET_UDP_KEY[32] = {" + \
        ",\n                                           ".join(rows) + "};\n" + end


def _newkey(eui_hex, keys_path, secrets_path, rotate=False):
    """기기 키를 새로 만들어 키 파일과 secrets.h 에 넣음 (12/7 검수 고6):
    키 파일이 있는데 못 읽으면 멈춤(다른 기기 키를 지우지 않게) · secrets.h 를 먼저 확인 · 둘 다 0600 임시 파일 → 이름 바꾸기.
    secrets.h 를 먼저 바꾸고 키 파일을 나중에 — 둘째가 실패하면 secrets.h 를 되돌림 (서버만 새 키를 갖는 일이 없게).
    이미 키가 있는 기기면 rotate 없이는 멈춤 (2차 검수 S4 — 구운 계량기의 유일한 키를 지우지 않게, 같은 키가 필요하면 export)"""
    eui = _eui_arg(eui_hex)
    src_old = _open_secrets(eui, secrets_path)
    raw = _read_keys_raw(keys_path)
    had = [e for e in raw if isinstance(e, str) and e.lower() == eui.hex()]
    if had and not rotate:
        raise SystemExit(f"기기 {eui.hex()} 는 이미 키가 있음 — 같은 키를 secrets.h 에 다시 넣으려면: gm_udp.py export {eui.hex()}\n"
                         "  정말 새 키로 바꾸려면 --rotate (옛 키로 구운 계량기는 새 펌웨어를 구울 때까지 UDP · 갱신이 막힘). 아무것도 안 바꿈")
    for e in had:
        del raw[e]
    key = os.urandom(32)
    raw[eui.hex()] = key.hex()
    keys_data = (json.dumps(raw, indent=1) + "\n").encode("utf-8")
    kd = os.path.dirname(keys_path)
    if kd:
        os.makedirs(kd, exist_ok=True)
    write_private(secrets_path, _with_key(src_old, key).encode("utf-8"))
    try:
        write_private(keys_path, keys_data)
    except BaseException:
        write_private(secrets_path, src_old.encode("utf-8"))     # 되돌림 — 둘이 늘 같은 키
        raise
    print(f"기기 {eui.hex()} 키를 {'바꿈' if had else '새로 만듦'} → {keys_path} · {secrets_path} (값은 안 찍음 · 둘 다 git 에 안 올라감)")
    if had:
        print("  주의: 옛 키로 구운 계량기는 이 secrets.h 로 다시 구울 때까지 UDP 보고 · 갱신이 막힘")


def _export(eui_hex, keys_path, secrets_path):
    """키 파일에 이미 있는 그 기기 키를 secrets.h 에 넣음 (키 파일은 안 건드림 · 값은 안 찍음) — 계량기 펌웨어를 다시 구울 때"""
    eui = _eui_arg(eui_hex)
    src_old = _open_secrets(eui, secrets_path)
    raw = _read_keys_raw(keys_path)
    hexkey = next((k for e, k in raw.items() if isinstance(e, str) and e.lower() == eui.hex()), None)
    try:
        key = bytes.fromhex(hexkey)
    except (TypeError, ValueError):
        key = b""
    if len(key) != 32:
        raise SystemExit(f"{keys_path} 에 기기 {eui.hex()} 의 키가 없거나 모양이 틀림 — 새 기기면 newkey (아무것도 안 바꿈)")
    write_private(secrets_path, _with_key(src_old, key).encode("utf-8"))
    print(f"기기 {eui.hex()} 키를 {keys_path} 에서 {secrets_path} 로 넣음 (값은 안 찍음 · git 에 안 올라감)")


def _setctr(eui_hex, value, ctr_path, force=False):
    """udp_ctr.json 의 그 기기 마지막 ctr 를 value 로 (0600 임시 파일 → 이름 바꾸기). 낮추는 것은 force 일 때만 · 경고를 찍음.
    파일이 있는데 못 읽으면 멈춤 (다른 기기 ctr 가 지워지지 않게)"""
    eui = _eui_arg(eui_hex)
    try:
        v = int(str(value), 0)
    except ValueError:
        v = -1
    if not 0 <= v <= _M:
        raise SystemExit("값은 0 … 4294967295 (10진 또는 0x 16진)")
    try:
        with open(ctr_path, encoding="utf-8") as f:
            table = parse_ctr(json.load(f))
    except FileNotFoundError:
        table = {}
    except (OSError, ValueError) as e:
        raise SystemExit(f"{ctr_path} 를 못 읽음 ({type(e).__name__}) — 다른 기기 ctr 가 지워지지 않게 멈춤. 파일을 고친 뒤 다시")
    old = table.get(eui.hex())
    if old is not None and v < old:
        if not force:
            raise SystemExit(f"기기 {eui.hex()} ctr 를 {old} → {v} 로 낮추려면 --force — 낮추면 그 사이 ctr ({v + 1} … {old}) 의 옛 패킷을 "
                             "누가 다시 보내도 받게 됨. 계량기 플래시를 지운 때만 (값 = 수신기 로그의 계량기 ctr − 1). 아무것도 안 바꿈")
        print(f"경고: 기기 {eui.hex()} ctr 를 {old} → {v} 로 낮춤 — ctr {v + 1} … {old} 의 옛 패킷을 다시 받을 수 있음 (계량기가 그 위로 올라갈 때까지)")
    table[eui.hex()] = v
    d = os.path.dirname(ctr_path)
    if d:
        os.makedirs(d, exist_ok=True)
    write_private(ctr_path, dump_ctr(table))
    print(f"기기 {eui.hex()} ctr {old if old is not None else '없음'} → {v} ({ctr_path})")


if __name__ == "__main__":
    here = os.path.dirname(os.path.abspath(__file__))
    keys_p = os.environ.get("GM_UDP_KEYS", os.path.expanduser("~/bench/server/udp_keys.json"))
    sec_p = os.environ.get("GM_SECRETS_H", os.path.normpath(os.path.join(here, "..", "..", "Core", "Inc", "secrets.h")))
    ctr_p = os.environ.get("GM_UDP_CTR", os.path.join(os.path.dirname(keys_p), "udp_ctr.json"))
    a = sys.argv[1:]
    flags = {x for x in a if x.startswith("--")}
    a = [x for x in a if not x.startswith("--")]
    if a[:1] == ["newkey"] and len(a) == 2 and flags <= {"--rotate"}:
        _newkey(a[1], keys_p, sec_p, rotate="--rotate" in flags)
    elif a[:1] == ["export"] and len(a) == 2 and not flags:
        _export(a[1], keys_p, sec_p)
    elif a[:1] == ["setctr"] and len(a) == 3 and flags <= {"--force"}:
        _setctr(a[1], a[2], ctr_p, force="--force" in flags)
    else:
        raise SystemExit(__doc__)
