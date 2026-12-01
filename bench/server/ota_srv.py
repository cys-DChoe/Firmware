"""원격 갱신(OTA) 서버 쪽 — 파일 묶기 · 줄로 나눠 주기 · 계량기가 보낸 포트 7 풀기 (Core/Inc/ota.h 와 같은 형식)

파일(.ota) = bin(0xFF 로 채움) + 설명 16 B + 서명 64 B, 전체 길이는 48 의 배수.
  설명 = "GMOT" · 판 4(큰 쪽 먼저) · bin 길이 4 · 보드 1 · 형식 1(=1) · 0 0
  서명 = ECDSA P-256 r‖s over SHA-256(bin ‖ 설명)
줄 = F,<줄 번호 4 hex>,<48 B hex>,<CRC-16 4 hex>      CRC-16/CCITT-FALSE(줄 번호 2 B + 내용 48 B)
"""
import hashlib
import struct

LINE = 48
META_LEN = 16
SIG_LEN = 64
TRAILER = META_LEN + SIG_LEN
MAX_SIZE = 448 * 1024
FMT = 1
PORT = 7                 # 계량기 → 서버: 1 = 줄 달라, 2 = 상태
CFG_OTA = 0x07           # 서버 → 계량기 명령: 07 판4 길이3 보드1
STATES = {0: "쉼", 1: "지우는 중", 2: "받는 중", 3: "검사 중", 4: "받음 · 바꾸기 직전", 5: "실패", 6: "새 판으로 켜짐 · 지켜보는 중", 7: "새 판 확정", 8: "옛 판으로 되돌림", 9: "켤 때 표식 버림 (진단)"}
ERRS = {0: "없음", 1: "길이 틀림", 2: "다른 보드용", 3: "지금 판과 같음", 4: "받는 중", 5: "플래시 오류", 6: "꼬리가 다름", 7: "서명 틀림",
        8: "줄이 안 옴", 9: "그만둠", 10: "셀이 낮음", 11: "LTE 주소 없음", 12: "방금 되돌린 판",
        13: "은행 바뀜이 표식과 다름", 14: "모르는 상태 칸", 15: "'OT' 표식 아님"}   # 12–15 · 상태 9: 12/1 검수 c-9 · 표식 진단


def crc16(b: bytes) -> int:
    c = 0xFFFF
    for x in b:
        c ^= x << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c


def pad_bin(b: bytes) -> bytes:
    """전체(bin + 80)가 48 의 배수가 되게 0xFF 로 채움 (bin 길이는 16 의 배수가 됨)"""
    n = len(b)
    while (n + TRAILER) % LINE != 0 or n % 16 != 0:
        n += 1
    return b + b"\xff" * (n - len(b))


def meta(ver: int, bin_len: int, board: int) -> bytes:
    return b"GMOT" + struct.pack(">IIBBH", ver, bin_len, board, FMT, 0)


def digest(bin_padded: bytes, m: bytes) -> bytes:
    return hashlib.sha256(bin_padded + m).digest()


def der_to_rs(der: bytes) -> bytes:
    """openssl 이 내는 ECDSA 서명(DER: SEQ { INT r, INT s }) → r‖s 64 B"""
    if der[0] != 0x30:
        raise ValueError("DER 서명이 아님")
    i = 2 if der[1] < 0x80 else 2 + (der[1] & 0x7F)
    out = b""
    for _ in range(2):
        if der[i] != 0x02:
            raise ValueError("DER 정수가 아님")
        n = der[i + 1]
        v = der[i + 2:i + 2 + n].lstrip(b"\x00")
        if len(v) > 32:
            raise ValueError("P-256 서명이 아님")
        out += v.rjust(32, b"\x00")
        i += 2 + n
    return out


def build(bin_raw: bytes, ver: int, board: int, sign) -> bytes:
    """sign(해시 32 B) → r‖s 64 B. 완성된 .ota 내용을 돌려줌"""
    b = pad_bin(bin_raw)
    m = meta(ver, len(b), board)
    sig = sign(digest(b, m))
    if len(sig) != SIG_LEN:
        raise ValueError("서명 길이가 64 가 아님")
    out = b + m + sig
    if len(out) > MAX_SIZE or len(out) % LINE != 0:
        raise ValueError("파일이 너무 크거나 길이가 틀림")
    return out


def info(ota: bytes) -> dict:
    """.ota 꼬리를 풂 (판 · 보드 · 길이)"""
    if len(ota) <= TRAILER or len(ota) % LINE != 0:
        raise ValueError("길이가 틀림")
    m = ota[-TRAILER:-SIG_LEN]
    if m[:4] != b"GMOT":
        raise ValueError("표가 없음")
    ver, bin_len, board, fmt, _ = struct.unpack(">IIBBH", m[4:])
    if bin_len != len(ota) - TRAILER or fmt != FMT:
        raise ValueError("꼬리가 내용과 다름")
    return {"ver": ver, "board": board, "size": len(ota), "lines": len(ota) // LINE, "sha256": digest(ota[:bin_len], m).hex()}


def lines(ota: bytes, idx: int, n: int) -> list:
    """idx 번 줄부터 n 줄 (끝을 넘으면 있는 데까지)"""
    out = []
    for i in range(idx, min(idx + max(n, 0), len(ota) // LINE)):
        d = struct.pack(">H", i) + ota[i * LINE:(i + 1) * LINE]
        out.append("F,%04X,%s,%04X" % (i, d[2:].hex().upper(), crc16(d)))
    return out


def offer_cmd(ver: int, size: int, board: int) -> bytes:
    """계량기 설정 명령(포트 10) 07: 이 판을 받아라"""
    return bytes([CFG_OTA]) + struct.pack(">I", ver) + size.to_bytes(3, "big") + bytes([board])


def offer_line(ver: int, size: int, board: int) -> str:
    """LTE 대답 본문에 싣는 명령 줄: C,<명령 hex>,<CRC-16 4 hex> (계량기는 CRC 가 맞고 명령이 07 일 때만 받음)"""
    c = offer_cmd(ver, size, board)
    return "C,%s,%04X" % (c.hex().upper(), crc16(c))


def decode_up(b: bytes) -> dict:
    """계량기가 포트 7 로 보낸 것"""
    if len(b) == 8 and b[0] == 1:
        ver, idx, n = struct.unpack(">IHB", b[1:])
        return {"type": "req", "ver": ver, "idx": idx, "n": n}
    if len(b) == 12 and b[0] == 2:
        ver, st, err, pct, run = struct.unpack(">IBBBI", b[1:])
        return {"type": "status", "ver": ver, "state": st, "state_name": STATES.get(st, "?"), "err": err, "err_name": ERRS.get(err, "?"),
                "pct": pct, "run_ver": run}
    raise ValueError("포트 7 형식이 아님")
