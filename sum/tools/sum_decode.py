#!/usr/bin/env python3
"""SUM 블루투스 규약 · 기록 풀기 — 서버 쪽 참고 구현 (펌웨어 sum/core/sumrec.h · sumproto.h 와 같은 형식).

    python3 sum/tools/sum_decode.py rec 3d2c1b6a390b1f14
    python3 sum/tools/sum_decode.py status 0101...
    python3 sum/tools/sum_decode.py chunk 00000000e803...
    python3 sum/tools/sum_decode.py --selftest build.nosync/sum/vectors.txt
"""
import struct
import sys

REC = 8
TC_FAIL = 32767


def rec(b):
    """8 B → dict. 없는 기록(상태 비트 7 = 1)이면 None"""
    if len(b) != REC:
        raise ValueError("기록은 8 B")
    t, tc, board, st = struct.unpack("<IhbB", b)
    if st & 0x80:
        return None
    return {
        "time_s": t,
        "tc_c": None if tc == TC_FAIL else tc / 10,
        "tc_raw": tc,
        "board_c": board,
        "batt_mv": 2000 + (st & 0x1F) * 50,
        "tc_open": bool(st & 0x20),
        "time_unset": bool(st & 0x40),
    }


def status(b):
    if len(b) != 36:
        raise ValueError("상태는 36 B")
    proto, fmt, fw = struct.unpack_from("<BBH", b, 0)
    dev = b[4:12].hex()
    log_id, dtime, oldest, nxt, ack, batt, flags = struct.unpack_from("<IIIIIHB", b, 12)
    return {"proto": proto, "format": fmt, "fw": f"{fw >> 8}.{fw & 0xFF}", "device_id": dev, "log_id": log_id,
            "device_time": dtime, "oldest_seq": oldest, "next_seq": nxt, "ack_next": ack, "batt_mv": batt,
            "time_unset": bool(flags & 1), "sending": bool(flags & 2)}


def chunk(b):
    """묶음 → [(번호, 기록 dict 또는 None), …]"""
    if len(b) < 4 or (len(b) - 4) % REC:
        raise ValueError("묶음 = 4 B + 8 B × n")
    first = struct.unpack_from("<I", b, 0)[0]
    return [(first + i, rec(b[4 + i * REC:12 + i * REC])) for i in range((len(b) - 4) // REC)]


def fix_time(records, device_clock, phone_clock):
    """시각 미확정 기록에 (폰 시각 − 기기 시각)을 더함. 같은 켜짐 안의 기록만 넘길 것"""
    d = phone_clock - device_clock
    return [dict(r, time_s=r["time_s"] + d, time_unset=False) if r and r["time_unset"] else r for r in records]


def selftest(path):
    n = 0
    for ln in open(path):
        k, h, *want = ln.split()
        b = bytes.fromhex(h)
        if k == "rec":
            r = rec(b)
            t, tc, board, batt, opn, unset = map(int, want)
            assert r["time_s"] == t and r["tc_raw"] == tc and r["board_c"] == board and r["batt_mv"] == batt, r
            assert r["tc_open"] == bool(opn) and r["time_unset"] == bool(unset), r
            assert (r["tc_c"] is None) == (tc == TC_FAIL)
        elif k == "status":
            s = status(b)
            assert s["proto"] == 1 and s["format"] == 1 and s["log_id"] == 0x1234ABCD and s["oldest_seq"] == 510, s
            assert s["next_seq"] == 2104 and s["ack_next"] == 2000 and s["batt_mv"] == 2987 and s["time_unset"], s
            assert s["device_id"] == "0102030405060708" and s["fw"] == "0.1", s
        elif k == "chunk":
            c = chunk(b)
            assert [q for q, _ in c] == [0, 1, 2, 3] and c[3][1] is None and c[1][1]["time_s"] == 1060, c
        n += 1
    assert rec(bytes([0xFF] * 8)) is None
    f = fix_time([rec(bytes.fromhex("7d0000006bfef460"))], 125, 1_796_880_000)
    assert f[0]["time_s"] == 1_796_880_000 and not f[0]["time_unset"]
    print(f"  파이썬 풀기 대조: {n}개 통과")


if __name__ == "__main__":
    a = sys.argv[1:]
    if a[:1] == ["--selftest"]:
        selftest(a[1])
    elif len(a) == 2 and a[0] in ("rec", "status", "chunk"):
        print({"rec": rec, "status": status, "chunk": chunk}[a[0]](bytes.fromhex(a[1])))
    else:
        print(__doc__)
        sys.exit(2)
