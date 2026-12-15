#!/usr/bin/env python3
"""SUM 로그 보기 — RTT 고리 버퍼를 nrfutil 메모리 읽기로 가져옴(J-Link RTT 도구 없이, 굽는 선 그대로).
    python3 sum/tools/rtt_dump.py          지난번 읽은 뒤 새로 쌓인 로그만 (읽은 자리를 칩에 적어 둠 → 고리가 안 막힘)
    python3 sum/tools/rtt_dump.py all      고리에 남은 것 전부
"""
import glob, os, re, struct, subprocess, sys
FW = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
ELF = os.path.join(FW, "build.nosync/sum_v01/app/zephyr/zephyr.elf")
NRF, SN = os.path.expanduser("~/toolchains/nrf.sh"), "1050317088"

def rd(a, n, tries=5):
    """USB · 접촉이 불안해서 읽기 실패면 최대 5번 다시 읽음"""
    for _ in range(tries):
        d = rd1(a, n)
        if len(d) == n:
            return d
    raise SystemExit("메모리 읽기 5번 실패 — SWD 가 안 붙음(./sum/tools/swd_wake.sh 먼저)")

def rd1(a, n):
    o = subprocess.run([NRF, "device", "read", "--address", hex(a), "--bytes", str(n), "--direct", "--serial-number", SN],
                       capture_output=True, text=True).stdout
    d = b""
    for m in re.finditer(r"0x[0-9A-Fa-f]{8}:((?: [0-9A-Fa-f]{8})+)", o):
        d += b"".join(struct.pack("<I", int(w, 16)) for w in m.group(1).split())
    return d[:n]

nm = (glob.glob("/opt/nordic/ncs/toolchains/*/opt/zephyr-sdk/gnu/arm-zephyr-eabi/bin/arm-zephyr-eabi-nm") or ["nm"])[0]
cb = next(int(l.split()[0], 16) for l in subprocess.run([nm, ELF], capture_output=True, text=True).stdout.splitlines()
          if l.endswith(" _SEGGER_RTT"))
up = cb + 24   # aUp[0]: 이름 · 버퍼 · 크기 · WrOff · RdOff · 플래그
_, buf, size, wr, rdo, _ = struct.unpack("<6I", rd(up, 24))
b = rd(buf, size)
if "all" in sys.argv:
    raw = (b[wr:] + b[:wr]).replace(b"\x00", b"")
else:
    raw = b[rdo:wr] if wr >= rdo else b[rdo:] + b[:wr]
    subprocess.run([NRF, "device", "write", "--address", hex(up + 16), "--value", hex(wr), "--direct",
                    "--serial-number", SN], capture_output=True)
print(re.sub(r"\x1b\[[0-9;]*m", "", raw.decode("utf-8", "replace")))
