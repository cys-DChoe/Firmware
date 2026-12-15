#!/usr/bin/env python3
"""SUM 블루투스 시험 — 맥에서 기기를 찾아 상태 읽기 · 시각 맞춤 · 전부 내려받기 · 확인까지, 속도를 잼.
    python3 sum/tools/sum_ble_test.py            # SUM- 으로 시작하는 첫 기기
    python3 sum/tools/sum_ble_test.py SUM-DEE0
(pip install --user bleak 필요. 앱 개발자가 같은 순서를 따라 하면 됨: 설계 문서 4절)
"""
import asyncio
import sys
import time
import struct

from bleak import BleakClient, BleakScanner

sys.path.insert(0, __file__.rsplit("/", 1)[0])
import sum_decode as d

BASE = "-8f3c-4b8e-9a51-53554d000000"
SVC, STATUS, CMD, DATA = (f"5a6d000{i}{BASE}" for i in (1, 2, 3, 4))


async def main(name):
    print("찾는 중…")
    dev = await BleakScanner.find_device_by_filter(lambda dv, ad: (dv.name or "").startswith(name), timeout=15)
    if dev is None:
        print("못 찾음")
        return 1
    async with BleakClient(dev) as c:
        print(f"연결: {dev.name} (MTU {c.mtu_size})")
        st = d.status(bytes(await c.read_gatt_char(STATUS)))
        print("상태:", st)
        got, t_first = {}, None
        done = asyncio.Event()
        want = st["next_seq"] - st["oldest_seq"]

        def on_data(_, b):
            nonlocal t_first
            t_first = t_first or time.time()
            for seq, r in d.chunk(bytes(b)):
                got[seq] = r
            if len(got) >= want:
                done.set()

        await c.start_notify(DATA, on_data)
        t0 = time.time()
        await c.write_gatt_char(CMD, struct.pack("<BII", 2, st["oldest_seq"], want), response=True)
        try:
            await asyncio.wait_for(done.wait(), timeout=60)
        except asyncio.TimeoutError:
            print("시간 초과")
        dt = time.time() - t0
        ok = sum(1 for r in got.values() if r)
        print(f"받음: {len(got)}건 (올바른 {ok}) · {dt:.2f} 초 · {len(got) * 8 / max(dt, 1e-6) / 1024:.1f} KB/s")
        if got:
            last = got[max(got)]
            print("마지막 기록:", max(got), last)
        await c.write_gatt_char(CMD, struct.pack("<BI", 1, int(time.time())), response=True)
        await c.write_gatt_char(CMD, struct.pack("<BI", 3, st["oldest_seq"] + len(got)), response=True)
        await c.write_gatt_char(CMD, bytes([4, 2]), response=True)
        st2 = d.status(bytes(await c.read_gatt_char(STATUS)))
        print(f"시각 맞춤 · 확인 뒤: 시각 미확정={st2['time_unset']} · 확인 번호={st2['ack_next']} · 기기 시각 차={st2['device_time'] - int(time.time())} 초")
    return 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main(sys.argv[1] if len(sys.argv) > 1 else "SUM-")))
