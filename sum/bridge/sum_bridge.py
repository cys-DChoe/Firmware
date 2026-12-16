#!/usr/bin/env python3
"""SUM 블루투스 수집기 (맥) — SUM 기기에 붙어 기록을 받아 CSV 로 쌓고, 127.0.0.1:8093 으로 상태 · 기록 · 명령을 내줌.

길: SUM(nRF52832) ─블루투스→ 이 수집기 ─HTTP(이 맥 안에서만)→ MCP 서버 sum_mcp.py ─→ 아티팩트 'SUM 모니터'
왜 따로 도는가: 아티팩트 화면 안에서는 웹 블루투스가 막혀 있고(프레임 allow 에 bluetooth 없음), Claude 앱이 띄운
프로그램은 맥 블루투스 권한이 없어 죽음(12/15). launchd 가 띄운 파이썬은 됨(12/16 확인).

하는 일
  · SUM- 으로 시작하는 기기를 찾아 연결 → 상태 읽기 → 시각이 안 맞춰져 있으면 맞춤 → 아직 안 받은 번호부터 전부 받음
  · 2초마다 상태를 읽어 새 기록이 생기면 받아 옴 (기기는 5초 또는 60초마다 한 건 저장)
  · 기록은 날짜(한국 시각) 폴더별로: logs/<YYYY-MM-DD>/<기기 이름>_<log_id>.csv 에 한 줄씩 (원본 8 B 도 16진으로),
    사건은 logs/<YYYY-MM-DD>/events.jsonl. 시각을 모르는 기록(켠 뒤 초만 있고 맞출 근거 없음)은 logs/시각모름/
    (12/16 유섭님: 하루 기준으로 보고 저장 폴더도 날짜로 나눔. 그 전의 한 파일 logs/<key>.csv 는 켤 때 날짜별로 나누고 logs/_old/ 로 옮김)
  · 명령: 부저 · 시각 맞춤 · 확인(ack) · 연결 끊기/잇기 · 전부 다시 받기(속도 재기) · 표시 남기기

밖에서 보기(12/16): 127.0.0.1:8094 에 읽기 전용 창구를 따로 둠 — /v/<토큰>/ 이 페이지(sum_view.html), 그 아래 state · days · day 만.
  명령(/cmd)은 이 창구에 아예 없음. 터널(cloudflared → 8094)로 내보냄. 토큰은 view_token.txt(이 맥에만, 600).
  아티팩트는 맥에서 그 화면이 보이는 동안만 로컬 서버를 부를 수 있어(가려지면 server_unavailable) 공유가 끊김 → 이 길을 만듦.

실행: launchd (deploy_mac.sh 가 ~/bench/sum 에 복사하고 등록). 손으로: /usr/local/bin/python3 sum_bridge.py
규약: sum/core/sumproto.h · sumrec.h (설계 문서 4절)
"""
import asyncio
import glob
import hmac
import json
import os
import secrets
import struct
import threading
import time
from concurrent.futures import Future
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

from bleak import BleakClient, BleakScanner

HOME = os.path.expanduser(os.environ.get("SUM_DIR", "~/bench/sum"))
LOGS = os.path.join(HOME, "logs")
PORT = int(os.environ.get("SUM_PORT", "8093"))
VIEW_PORT = int(os.environ.get("SUM_VIEW_PORT", "8094"))     # 읽기 전용 창구 (터널이 여기로)
VIEW_HTML = os.path.join(HOME, "sum_view.html")
TOKEN_FILE = os.path.join(HOME, "view_token.txt")
NAME_PREFIX = os.environ.get("SUM_NAME", "SUM-")
POLL_S = 2.0
RANGE_BATCH = 3000          # 한 번에 요청하는 건수
IDLE_S = 4.0                # 알림이 이만큼 안 오면 그 요청은 끝난 것으로 봄
MEM_MAX = 200000            # 메모리에 쥐는 기록 수
BASE = "-8f3c-4b8e-9a51-53554d000000"
SVC, STATUS, CMD, DATA = (f"5a6d000{i}{BASE}" for i in (1, 2, 3, 4))
CSV_HEAD = "seq,t_ms,time_kst,time_s,tc_raw,tc_c,board_c,batt_mv,tc_open,time_unset,raw_hex,rx_ms\n"
NO_TIME = "시각모름"
TIME_MIN_S = 1_600_000_000  # 이보다 작은 '맞춘 시각'은 깨진 기록(12/16 번호 193 = 1970년)으로 보고 시각모름에 둠

lock = threading.Lock()
S = {                       # HTTP 스레드가 읽는 상태
    "conn": "idle", "want": True, "name": None, "addr": None, "rssi": None, "mtu": None, "since_ms": None,
    "status": None, "status_ms": None, "err": None, "start_ms": int(time.time() * 1000),
    "fetch": None, "speed": None, "saved": 0, "missing": 0, "file": None, "time_offset_ms": None,
}
R = []                      # 기록: (seq, t_ms, time_s, tc_raw, board_c, st)  — 번호 순
EV = []                     # 사건: {id, ms, kind, msg}
ev_id = 0


def now_ms():
    return int(time.time() * 1000)


def event(kind, msg):
    global ev_id
    with lock:
        ev_id += 1
        e = {"id": ev_id, "ms": now_ms(), "kind": kind, "msg": msg}
        EV.append(e)
        del EV[:-500]
    try:
        d = os.path.join(LOGS, day_of(e["ms"]))
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, "events.jsonl"), "a", encoding="utf-8") as f:
            f.write(json.dumps(e, ensure_ascii=False) + "\n")
    except OSError:
        pass
    print(time.strftime("%H:%M:%S"), kind, msg, flush=True)


def dec_status(b):
    fw, = struct.unpack_from("<H", b, 2)
    log_id, dev_time, oldest, nxt, ack, batt = struct.unpack_from("<IIIIIH", b, 12)
    return {"proto": b[0], "format": b[1], "fw": f"{fw >> 8}.{fw & 0xFF}", "device_id": b[4:12].hex(), "log_id": log_id,
            "device_time": dev_time, "oldest_seq": oldest, "next_seq": nxt, "ack_next": ack, "batt_mv": batt,
            "time_unset": bool(b[34] & 1), "sending": bool(b[34] & 2)}


def kst(ms):
    return time.strftime("%Y-%m-%d %H:%M:%S", time.gmtime(ms / 1000 + 9 * 3600))


def day_of(ms):
    """한국 시각 날짜 폴더 이름. 시각을 모르면 '시각모름'"""
    return NO_TIME if ms is None else time.strftime("%Y-%m-%d", time.gmtime(ms / 1000 + 9 * 3600))


def csv_line(seq, t, time_s, tc, board, st, raw, rx):
    return (f"{seq},{'' if t is None else t},{'' if t is None else kst(t)},{time_s},{tc},"
            f"{'' if tc == 32767 else tc / 10},{board},{2000 + (st & 0x1F) * 50},{int(bool(st & 0x20))},"
            f"{int(bool(st & 0x40))},{raw.hex()},{rx}\n")


def read_csv(path):
    """기록 CSV → [(seq, t_ms, time_s, tc_raw, board_c, st, raw, rx)]"""
    out = []
    try:
        with open(path, encoding="utf-8") as f:
            next(f, None)
            for ln in f:
                p = ln.rstrip("\n").split(",")
                try:
                    raw = bytes.fromhex(p[10])
                    out.append((int(p[0]), int(p[1]) if p[1] else None, int(p[3]), int(p[4]), int(p[6]), raw[7], raw,
                                int(p[11]) if len(p) > 11 and p[11] else 0))
                except (ValueError, IndexError):
                    continue
    except OSError:
        pass
    return out


def day_files(key):
    """이 기록 묶음(key)의 날짜 파일 {날짜: 경로}"""
    return {os.path.basename(os.path.dirname(p)): p for p in glob.glob(os.path.join(LOGS, "*", key + ".csv"))
            if os.path.basename(os.path.dirname(p)) != "_old"}


class Bridge:
    def __init__(self):
        self.client = None
        self.cmds = asyncio.Queue()
        self.cursor = None          # 다음에 받을 번호
        self.log_key = None
        self.fhs = {}               # 날짜 → 열린 CSV
        self.pending = []           # 아직 시각을 안 매긴 새 기록
        self.last_rx = 0.0
        self.test = None            # 속도 재기 중이면 {n, bytes, t0, t1}
        self.offset_ms = None       # 이번에 켜진 뒤의 '켠 뒤 초 → 실제 시각' 차이
        self.gone = asyncio.Event()

    # ── 기록 파일 ──
    def open_log(self, name, st):
        key = f"{name}_{st['log_id']:08x}"
        if key == self.log_key:
            return
        self.close_files()
        old = os.path.join(LOGS, key + ".csv")
        if os.path.exists(old):                      # 12/16 전의 한 파일 → 날짜 폴더로 나눔
            have = {r[0] for p in day_files(key).values() for r in read_csv(p)}
            moved = 0
            for r in read_csv(old):
                if r[0] in have:
                    continue
                self.fh_for(day_of(r[1]), key).write(csv_line(*r))
                moved += 1
            self.close_files()
            os.makedirs(os.path.join(LOGS, "_old"), exist_ok=True)
            os.replace(old, os.path.join(LOGS, "_old", key + ".csv"))
            print(time.strftime("%H:%M:%S"), "move", f"한 파일 {key}.csv → 날짜 폴더 ({moved}건), 옛 파일은 logs/_old/", flush=True)
        seen, rows = set(), []
        for p in day_files(key).values():
            for r in read_csv(p):
                if r[0] not in seen:
                    seen.add(r[0])
                    rows.append(r[:6])
        rows.sort()
        self.log_key = key
        self.cursor = rows[-1][0] + 1 if rows else None
        try:
            with open(os.path.join(LOGS, key + ".offset.json"), encoding="utf-8") as f:
                self.offset_ms = json.load(f).get("offset_ms")
        except (OSError, ValueError):
            self.offset_ms = None
        with lock:
            R[:] = rows[-MEM_MAX:]
            S["file"] = os.path.join(LOGS, "<날짜>", key + ".csv")
            S["key"] = key
            S["saved"] = len(rows)
            S["missing"] = 0

    def fh_for(self, day, key=None):
        key = key or self.log_key
        f = self.fhs.get((day, key))
        if f is None:
            d = os.path.join(LOGS, day)
            os.makedirs(d, exist_ok=True)
            path = os.path.join(d, key + ".csv")
            new = not os.path.exists(path)
            f = open(path, "a", encoding="utf-8")
            if new:
                f.write(CSV_HEAD)
            self.fhs[(day, key)] = f
        return f

    def close_files(self):
        for f in self.fhs.values():
            f.close()
        self.fhs = {}

    def flush(self):
        """새 기록에 시각을 매겨 파일 · 메모리에 넣음. 시각 미확정 기록은 이번에 켜진 뒤 것만 추정(뒤에서부터 켠 뒤 초가 줄어드는 동안)."""
        rows, self.pending = self.pending, []
        if not rows:
            return
        rows.sort()
        same_boot, prev = self.offset_ms is not None, None
        out = []
        for seq, time_s, tc, board, st, raw, rx in reversed(rows):
            if not st & 0x40:
                t = time_s * 1000 if time_s >= TIME_MIN_S else None
            elif same_boot and (prev is None or time_s <= prev):
                t, prev = self.offset_ms + time_s * 1000, time_s
            else:
                same_boot, t = False, None
            out.append((seq, t, time_s, tc, board, st, raw, rx))
        out.reverse()
        days = set()
        for o in out:
            d = day_of(o[1])
            self.fh_for(d).write(csv_line(*o))
            days.add(d)
        for d in days:
            self.fhs[(d, self.log_key)].flush()
        with lock:
            R.extend((o[0], o[1], o[2], o[3], o[4], o[5]) for o in out)
            del R[:-MEM_MAX]
            S["saved"] += len(out)

    # ── 블루투스 ──
    def on_data(self, _h, data):
        b = bytes(data)
        self.last_rx = time.monotonic()
        if len(b) < 4 or (len(b) - 4) % 8:
            return
        first, = struct.unpack_from("<I", b, 0)
        n = (len(b) - 4) // 8
        if self.test is not None:
            self.test["n"] += n
            self.test["bytes"] += len(b)
            self.test["t1"] = time.monotonic()
            return
        rx = now_ms()
        for i in range(n):
            raw = b[4 + i * 8: 12 + i * 8]
            seq = first + i
            if self.cursor is not None and seq < self.cursor:
                continue
            if raw[7] & 0x80:
                with lock:
                    S["missing"] += 1
            else:
                time_s, tc, board = struct.unpack_from("<Ihb", raw, 0)
                self.pending.append((seq, time_s, tc, board, raw[7], raw, rx))
            self.cursor = seq + 1
        with lock:
            if S["fetch"]:
                S["fetch"]["got"] = self.cursor - S["fetch"]["first"]

    async def write(self, payload):
        await self.client.write_gatt_char(CMD, payload, response=True)

    async def read_status(self):
        st = dec_status(bytes(await self.client.read_gatt_char(STATUS)))
        with lock:
            S["status"], S["status_ms"] = st, now_ms()
        if st["time_unset"]:
            self.set_offset(now_ms() - st["device_time"] * 1000)
        return st

    def set_offset(self, off):
        if self.offset_ms is not None and abs(off - self.offset_ms) < 3000:
            return
        self.offset_ms = off
        with lock:
            S["time_offset_ms"] = off
        try:
            with open(os.path.join(LOGS, self.log_key + ".offset.json"), "w", encoding="utf-8") as f:
                json.dump({"offset_ms": off, "set_ms": now_ms()}, f)
        except (OSError, TypeError):
            pass

    async def wait_range(self, target):
        self.last_rx = time.monotonic()
        while self.cursor < target and time.monotonic() - self.last_rx < IDLE_S and not self.gone.is_set():
            await asyncio.sleep(0.05)

    async def fetch(self, st):
        """아직 안 받은 번호를 받음"""
        if self.cursor is None or self.cursor < st["oldest_seq"]:
            if self.cursor is not None:
                event("gap", f"기기가 이미 덮어쓴 번호 {self.cursor}–{st['oldest_seq'] - 1} 는 못 받음")
            self.cursor = st["oldest_seq"]
        if self.cursor > st["next_seq"]:
            event("warn", f"기기 번호({st['next_seq']})가 받아 둔 번호({self.cursor})보다 작음 — 기록이 지워졌을 수 있음, 처음부터 다시 받음")
            self.cursor = st["oldest_seq"]
        first, total = self.cursor, st["next_seq"] - self.cursor
        if total <= 0:
            return
        big = total > 20
        if big:
            with lock:
                S["fetch"] = {"first": first, "total": total, "got": 0}
            event("fetch", f"기록 {total}건 받기 시작 (번호 {first}–{st['next_seq'] - 1})")
        t0 = time.monotonic()
        while self.cursor < st["next_seq"] and not self.gone.is_set():
            n = min(RANGE_BATCH, st["next_seq"] - self.cursor)
            before = self.cursor
            await self.write(struct.pack("<BII", 2, self.cursor, n))
            await self.wait_range(self.cursor + n)
            if self.cursor == before:
                event("warn", f"번호 {before} 부터 응답 없음")
                break
        self.flush()
        if big:
            dt = time.monotonic() - t0
            got = self.cursor - first
            event("fetch", f"기록 {got}건 받음 · {dt:.1f}초 · {got / dt:.0f}건/초" if dt > 0 else f"기록 {got}건 받음")
            with lock:
                S["fetch"] = None

    async def speedtest(self):
        st = await self.read_status()
        total = st["next_seq"] - st["oldest_seq"]
        if total <= 0:
            return {"ok": False, "error": "기기에 기록이 없음"}
        self.test = {"n": 0, "bytes": 0, "t0": time.monotonic(), "t1": time.monotonic()}
        event("test", f"전부 다시 받기 시작 ({total}건, 저장은 안 함)")
        first = st["oldest_seq"]
        while first < st["next_seq"] and not self.gone.is_set():
            n = min(RANGE_BATCH, st["next_seq"] - first)
            want = self.test["n"] + n
            await self.write(struct.pack("<BII", 2, first, n))
            self.last_rx = time.monotonic()
            while self.test["n"] < want and time.monotonic() - self.last_rx < IDLE_S and not self.gone.is_set():
                await asyncio.sleep(0.05)
            if self.test["n"] < want:
                break
            first += n
        t, self.test = self.test, None
        dt = max(t["t1"] - t["t0"], 0.001)
        res = {"records": t["n"], "bytes": t["bytes"], "seconds": round(dt, 2), "rec_per_s": round(t["n"] / dt),
               "kbit_per_s": round(t["bytes"] * 8 / dt / 1000, 1), "expected": total, "ms": now_ms()}
        with lock:
            S["speed"] = res
        event("test", f"전부 다시 받기: {t['n']}/{total}건 · {dt:.1f}초 · {res['rec_per_s']}건/초 · {res['kbit_per_s']} kbit/s")
        return {"ok": t["n"] == total, "speed": res}

    async def do_cmd(self, op, a):
        """연결된 동안 받는 명령"""
        if op == "beep":
            n = max(1, min(int(a.get("value") or 1), 10))
            await self.write(bytes([4, n]))
            event("cmd", f"부저 {n}번")
            return {"ok": True}
        if op == "set_time":
            st = await self.read_status()
            t = int(time.time())
            await self.write(struct.pack("<BI", 1, t))
            st2 = await self.read_status()
            event("cmd", f"시각 맞춤 → {kst(t * 1000)} (기기가 읽어 준 값과 차이 {st2['device_time'] - int(time.time())}초"
                         + (", 전에는 미확정" if st["time_unset"] else f", 전 차이 {st['device_time'] - t}초") + ")")
            return {"ok": not st2["time_unset"]}
        if op == "ack":
            st = await self.read_status()
            v = int(a.get("value") or 0) or min(self.cursor or 0, st["next_seq"])
            await self.write(struct.pack("<BI", 3, v))
            st2 = await self.read_status()
            event("cmd", f"확인 보냄: 다음 번호 {v} → 기기 확인 번호 {st2['ack_next']}")
            return {"ok": st2["ack_next"] == v, "ack_next": st2["ack_next"]}
        if op == "stop":
            await self.write(bytes([5]))
            event("cmd", "보내기 멈춤")
            return {"ok": True}
        if op == "speedtest":
            return await self.speedtest()
        return {"ok": False, "error": f"모르는 명령 {op}"}

    async def session(self, dev, rssi):
        self.gone.clear()
        with lock:
            S.update(conn="connecting", name=dev.name, addr=dev.address, rssi=rssi, err=None)
        async with BleakClient(dev, disconnected_callback=lambda _c: self.gone.set(), timeout=20) as c:
            self.client = c
            await c.start_notify(DATA, self.on_data)
            st = dec_status(bytes(await c.read_gatt_char(STATUS)))
            self.open_log(dev.name, st)
            st = await self.read_status()
            with lock:
                S.update(conn="connected", mtu=c.mtu_size, since_ms=now_ms())
            event("conn", f"연결됨: {dev.name} · 신호 {rssi} dBm · MTU {c.mtu_size} · 펌웨어 {st['fw']} · 기록 {st['oldest_seq']}–{st['next_seq'] - 1}")
            if st["time_unset"]:
                t = int(time.time())
                await self.write(struct.pack("<BI", 1, t))
                event("time", f"기기 시각이 안 맞춰져 있어 맞춤 → {kst(t * 1000)} (켠 뒤 {st['device_time']}초째)")
                st = await self.read_status()
            await self.fetch(st)
            while not self.gone.is_set() and S["want"]:
                try:
                    op, a, fut = await asyncio.wait_for(self.cmds.get(), timeout=POLL_S)
                except asyncio.TimeoutError:
                    op = None
                if op:
                    try:
                        fut.set_result(await self.do_cmd(op, a))
                    except Exception as e:  # noqa: BLE001 — 명령 하나가 실패해도 수집은 계속
                        fut.set_result({"ok": False, "error": str(e)})
                        event("warn", f"명령 {op} 실패: {e}")
                    continue
                st = await self.read_status()
                if st["next_seq"] > self.cursor:
                    await self.fetch(st)
            self.flush()
        self.client = None

    async def run(self):
        event("start", f"수집기 시작 (포트 {PORT}, 찾는 이름 {NAME_PREFIX}*)")
        while True:
            while not self.cmds.empty():      # 연결이 없을 때 온 명령은 바로 거절
                op, a, fut = self.cmds.get_nowait()
                fut.set_result({"ok": False, "error": "기기에 연결돼 있지 않음"})
            if not S["want"]:
                with lock:
                    S["conn"] = "paused"
                await asyncio.sleep(0.5)
                continue
            with lock:
                S["conn"] = "scanning"
            found = {}

            def seen(d, ad):
                if (d.name or ad.local_name or "").startswith(NAME_PREFIX):
                    found[d.address] = (d, ad.rssi)
            try:
                async with BleakScanner(seen):
                    for _ in range(40):
                        if found or not S["want"]:
                            break
                        await asyncio.sleep(0.25)
                if not found:
                    continue
                dev, rssi = max(found.values(), key=lambda x: x[1])
                await self.session(dev, rssi)
                event("conn", "연결 끊김" if S["want"] else "연결 끊음 (요청)")
            except Exception as e:  # noqa: BLE001 — 블루투스 오류는 적고 다시 시도
                with lock:
                    S["err"] = str(e) or type(e).__name__
                event("warn", f"연결 오류: {S['err']}")
                self.client = None
                try:
                    self.flush()
                except Exception:  # noqa: BLE001
                    self.pending = []
                await asyncio.sleep(3)


bridge = None
loop = None


def api_state(q):
    since = int(q.get("since_seq", ["-1"])[0])
    before = q.get("before_seq", [None])[0]
    limit = max(1, min(int(q.get("limit", ["400"])[0]), 2000))
    since_ev = int(q.get("since_event", ["0"])[0])
    with lock:
        if before is not None:
            rows = [r for r in R if r[0] < int(before)][-limit:]
        else:
            rows = [r for r in R if r[0] > since][-limit:]
        s = dict(S)
        evs = [e for e in EV if e["id"] > since_ev][-200:]
        first = R[0][0] if R else None
        last = R[-1][0] if R else None
    return {"now_ms": now_ms(), "bridge": {"ok": True, "start_ms": s.pop("start_ms"), "port": PORT}, "dev": s,
            "recs": rows, "held": {"first_seq": first, "last_seq": last, "n": len(R)}, "events": evs,
            "cols": ["seq", "t_ms", "time_s", "tc_raw", "board_c", "st"]}


_days_cache = {}


def cur_key():
    k = S.get("key")
    if k:
        return k
    ps = sorted(glob.glob(os.path.join(LOGS, "*", "*.csv")), key=os.path.getmtime)
    return os.path.splitext(os.path.basename(ps[-1]))[0] if ps else None


def api_days():
    """날짜별 요약: [{date, n, first_ms, last_ms, tc_max, tc_min}] — 새 날짜부터. 파일이 안 바뀌었으면 앞서 센 값을 씀"""
    key = cur_key()
    out = []
    for day, path in sorted((day_files(key) if key else {}).items(), key=lambda kv: (kv[0] != NO_TIME, kv[0]), reverse=True):
        m = os.path.getmtime(path)
        c = _days_cache.get(path)
        if not c or c[0] != m:
            rs = read_csv(path)
            tcs = [r[3] / 10 for r in rs if r[3] != 32767 and not r[5] & 0x20]
            ts = [r[1] for r in rs if r[1] is not None]
            c = (m, {"date": day, "n": len(rs), "first_ms": min(ts) if ts else None, "last_ms": max(ts) if ts else None,
                     "tc_max": max(tcs) if tcs else None, "tc_min": min(tcs) if tcs else None})
            _days_cache[path] = c
        out.append(c[1])
    return {"key": key, "days": out, "dir": LOGS}


def api_day(q):
    """그날 기록을 번호 순으로 limit 건씩: after_seq 다음부터. events = 그날 사건(표시 포함)"""
    date = q.get("date", [""])[0]
    if not (date == NO_TIME or (len(date) == 10 and date[4] == "-" and date[7] == "-" and date.replace("-", "").isdigit())):
        return {"error": "date 는 YYYY-MM-DD"}
    after = int(q.get("after_seq", ["-1"])[0])
    limit = max(1, min(int(q.get("limit", ["3000"])[0]), 5000))
    key = cur_key()
    path = os.path.join(LOGS, date, (key or "") + ".csv")
    rs = sorted({r[0]: r[:6] for r in read_csv(path)}.values()) if key else []
    total = len(rs)
    rs = [r for r in rs if r[0] > after]
    page = rs[:limit]
    evs = []
    if after < 0:
        try:
            with open(os.path.join(LOGS, date, "events.jsonl"), encoding="utf-8") as f:
                for ln in f:
                    try:
                        evs.append(json.loads(ln))
                    except ValueError:
                        pass
        except OSError:
            pass
    return {"date": date, "key": key, "total": total, "recs": page, "more": len(rs) > limit,
            "next_after": page[-1][0] if page else after, "events": evs[-500:],
            "cols": ["seq", "t_ms", "time_s", "tc_raw", "board_c", "st"], "file": path}


def api_cmd(body):
    op = str(body.get("op") or "")
    if op == "connect":
        S["want"] = True
        event("cmd", "연결 켬")
        return {"ok": True}
    if op == "disconnect":
        S["want"] = False
        if bridge.client is not None:
            loop.call_soon_threadsafe(bridge.gone.set)
        event("cmd", "연결 끔 (수집 멈춤 — 기기는 계속 저장함)")
        return {"ok": True}
    if op == "mark":
        text = str(body.get("text") or "").strip()[:80] or "표시"
        event("mark", text)
        return {"ok": True}
    if bridge.client is None or S["conn"] != "connected":
        return {"ok": False, "error": "기기에 연결돼 있지 않음"}
    fut = Future()
    loop.call_soon_threadsafe(bridge.cmds.put_nowait, (op, body, fut))
    try:
        return fut.result(timeout=120 if op == "speedtest" else 15)
    except Exception as e:  # noqa: BLE001
        return {"ok": False, "error": f"시간 안에 답이 없음 ({type(e).__name__})"}


class H(BaseHTTPRequestHandler):
    def _send(self, code, obj):
        b = json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(b)))
        self._cors()
        self.end_headers()
        self.wfile.write(b)

    def _cors(self):
        """이 맥에서 띄운 시험 페이지(localhost)만 브라우저로 부를 수 있게"""
        o = self.headers.get("Origin") or ""
        if o.startswith(("http://localhost:", "http://127.0.0.1:")):
            self.send_header("Access-Control-Allow-Origin", o)
            self.send_header("Access-Control-Allow-Headers", "Content-Type")

    def do_GET(self):
        u = urlparse(self.path)
        try:
            if u.path == "/state":
                self._send(200, api_state(parse_qs(u.query)))
            elif u.path == "/days":
                self._send(200, api_days())
            elif u.path == "/day":
                self._send(200, api_day(parse_qs(u.query)))
            else:
                self._send(404, {"error": "없음"})
        except ValueError:
            self._send(400, {"error": "숫자 아님"})

    def do_POST(self):
        if urlparse(self.path).path != "/cmd":
            return self._send(404, {"error": "없음"})
        try:
            body = json.loads(self.rfile.read(int(self.headers.get("Content-Length") or 0)) or b"{}")
        except ValueError:
            return self._send(400, {"error": "JSON 아님"})
        self._send(200, api_cmd(body if isinstance(body, dict) else {}))

    def do_OPTIONS(self):
        self.send_response(204)
        self._cors()
        self.end_headers()

    def log_message(self, *a):
        pass


def split_old_events():
    """12/16 전의 logs/events.jsonl → 날짜 폴더로 나누고 logs/_old/ 로 옮김"""
    old = os.path.join(LOGS, "events.jsonl")
    if not os.path.exists(old):
        return
    by = {}
    with open(old, encoding="utf-8") as f:
        for ln in f:
            try:
                by.setdefault(day_of(json.loads(ln)["ms"]), []).append(ln if ln.endswith("\n") else ln + "\n")
            except (ValueError, KeyError):
                pass
    for d, lines in by.items():
        os.makedirs(os.path.join(LOGS, d), exist_ok=True)
        path = os.path.join(LOGS, d, "events.jsonl")
        have = open(path, encoding="utf-8").read() if os.path.exists(path) else ""
        with open(path, "w", encoding="utf-8") as f:
            f.write("".join(lines) + have)
    os.makedirs(os.path.join(LOGS, "_old"), exist_ok=True)
    os.replace(old, os.path.join(LOGS, "_old", "events.jsonl"))


def view_token():
    try:
        t = open(TOKEN_FILE, encoding="utf-8").read().strip()
        if len(t) >= 24:
            return t
    except OSError:
        pass
    t = secrets.token_urlsafe(24)
    fd = os.open(TOKEN_FILE, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w", encoding="utf-8") as f:
        f.write(t + "\n")
    return t


def public(o):
    """밖으로 나가는 응답에서 이 맥의 경로 · 블루투스 주소를 뺌"""
    o = dict(o)
    for k in ("file", "dir"):
        o.pop(k, None)
    if isinstance(o.get("dev"), dict):
        o["dev"] = {k: v for k, v in o["dev"].items() if k not in ("file", "addr")}
    return o


class V(BaseHTTPRequestHandler):
    """읽기 전용 창구: /v/<토큰>/ 아래 GET 만. 그 밖은 전부 404"""
    token = ""

    def _raw(self, code, body, ctype):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Robots-Tag", "noindex, nofollow")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        self.wfile.write(body)

    def _json(self, obj):
        self._raw(200, json.dumps(public(obj), ensure_ascii=False, separators=(",", ":")).encode(), "application/json; charset=utf-8")

    def do_GET(self):
        u = urlparse(self.path)
        parts = u.path.split("/")          # ['', 'v', token, sub]
        if len(parts) < 3 or parts[1] != "v" or not hmac.compare_digest(parts[2].encode(), self.token.encode()):
            return self._raw(404, b"not found\n", "text/plain")
        sub = "/".join(parts[3:]) if len(parts) > 3 else None
        try:
            if sub is None:                 # /v/<토큰> → /v/<토큰>/ (상대 주소가 맞게)
                self.send_response(302)
                self.send_header("Location", u.path + "/")
                self.send_header("Content-Length", "0")
                self.end_headers()
            elif sub == "":
                with open(VIEW_HTML, "rb") as f:
                    self._raw(200, f.read(), "text/html; charset=utf-8")
            elif sub == "state":
                self._json(api_state(parse_qs(u.query)))
            elif sub == "days":
                self._json(api_days())
            elif sub == "day":
                self._json(api_day(parse_qs(u.query)))
            else:
                self._raw(404, b"not found\n", "text/plain")
        except ValueError:
            self._raw(400, b"bad request\n", "text/plain")
        except OSError:
            self._raw(503, b"page not deployed\n", "text/plain")

    def _no(self):
        self._raw(405, b"read only\n", "text/plain")

    do_POST = do_PUT = do_DELETE = do_PATCH = _no

    def log_message(self, *a):
        pass


def main():
    global bridge, loop
    os.makedirs(LOGS, exist_ok=True)
    split_old_events()
    srv = ThreadingHTTPServer(("127.0.0.1", PORT), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    V.token = view_token()
    vsrv = ThreadingHTTPServer(("127.0.0.1", VIEW_PORT), V)
    threading.Thread(target=vsrv.serve_forever, daemon=True).start()
    loop = asyncio.new_event_loop()
    asyncio.set_event_loop(loop)
    bridge = Bridge()
    loop.run_until_complete(bridge.run())


if __name__ == "__main__":
    main()
