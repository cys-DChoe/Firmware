#!/usr/bin/env python3
"""LoRa 보고 수신기 — 게이트웨이(ChirpStack)의 HTTP 연동이 보내는 보고를 받아 파일로 남김.

길: 계량기(PCB3_2 …) → LoRa → 게이트웨이 ChirpStack → HTTP POST → 이 프로그램 → logs/lora/latest.json
     → 실시간 페이지 서버(claude-page/breadboard_server.py 의 get_history 가 lora 칸으로 넘김) → 페이지.

ChirpStack 쪽 설정: Applications → gasmeter → Integrations → HTTP
    Payload encoding = JSON, Event endpoint URL = http://<이 PC 주소>:8091/

남기는 것 (기록 폴더 = BENCH_LOG_DIR, 기본은 이 파일 옆 logs):
    lora/latest.json      기기별 마지막 보고 + 최근 보고(최대 RECENT_MAX 개). 보고가 올 때마다 통째로 다시 씀
    lora/YYYY-MM-DD.csv   1분 보고(포트 1) 중 LoRa 로 온 것, 하루 한 파일에 한 줄씩 (전파 칸 채움)
    lora/lte-YYYY-MM-DD.csv       1분 보고 중 LTE 로 온 것 (전파 칸 빔)
    lora/live-YYYY-MM-DD.csv      빠른 보고(포트 5, 벤치 빌드) 중 LoRa 로 온 것
    lora/live-lte-YYYY-MM-DD.csv  빠른 보고 중 LTE 로 온 것

환경변수: LORA_RX_PORT(8091) · LORA_RX_BIND(0.0.0.0) · BENCH_LOG_DIR
보고 풀기는 저장소 tools/report_decode.py 를 그대로 씀(deploy_mac.sh 가 이 파일 옆으로 복사).
외부 패키지 없이 파이썬 기본 모듈만 씀.
"""
import base64
import csv
import hmac
import secrets
import ipaddress
import json
import os
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
sys.path.insert(1, os.path.join(_HERE, "..", "..", "tools"))  # 저장소에서 바로 돌릴 때
import report_decode  # noqa: E402

PORT = int(os.environ.get("LORA_RX_PORT", "8091"))
BIND = os.environ.get("LORA_RX_BIND", "0.0.0.0")
LOG_DIR = os.path.join(os.environ.get("BENCH_LOG_DIR", os.path.join(_HERE, "logs")), "lora")
LATEST = os.path.join(LOG_DIR, "latest.json")
RECENT_MAX = 240          # 기기마다 쌓아 두는 최근 보고 수 (1분 보고면 4시간)
LIVE_MAX = 720            # 빠른 보고(포트 5, 벤치 빌드) 쌓아 두는 수 (5초면 1시간)
BODY_MAX = 64 * 1024      # 이보다 큰 요청은 버림
MERGE_LIVE_MS = 15 * 60 * 1000   # 두 길 합치기 창: 5초 보고 — 순번이 RTC 시각 ÷ 5 s 에서 시작해 다시 켜도 안 겹침(12/1).
                                 # LTE 쪽은 다시 여느라 줄을 몇 분 쥐고 있다 보낼 수 있어 창을 넓게 (12/1 검수 고칠 것 2)
MERGE_LOOK = 200                 # 합칠 짝을 찾을 때 볼 최근 줄 수 (5초 보고 15분 = 180줄)
MERGE_MIN_MS = 15 * 60 * 1000    # 1분 보고 (순번 · 시각이 들어 있어 다시 켜도 같은 바이트가 안 나옴)
# 장시간 시험 추적 (12/1): 기기마다 track = 시험 시작 · 길별(MCU = 아무 보고 · LoRa · LTE) 처음/마지막 받은 시각과 그때 셀 전압,
# 10분마다 셀 전압, 사건 목록. 끊긴 길이 다시 들어오면 사건으로 남김. 기록 폴더에 track_reset 파일을 두면 다음 보고 때 새로 시작.
TRACK_GAP_MS = 3 * 60 * 1000     # 한 길에서 이보다 오래 안 오다 오면 '끊겼다 다시 들어옴'
TRACK_BATT_MS = 10 * 60 * 1000   # 셀 전압 기록 간격
TRACK_BATT_MAX = 30 * 24 * 6     # 30일치
TRACK_EVENTS_MAX = 300
TRACK_RESET = os.path.join(LOG_DIR, "track_reset")
# LTE 길 (11/30): 계량기가 LTE 로 직접 보내는 보고. 바깥(터널)에서 오는 요청은 /lte/<토큰> 만 받음.
# 토큰은 처음 켤 때 이 파일 옆 lte_token.txt 에 만들어 둠 (git 에 안 올림 · 펌웨어 빌드 때 이 값을 넣음)
TOKEN_FILE = os.path.join(_HERE, "lte_token.txt")


def _token():
    try:
        with open(TOKEN_FILE, encoding="utf-8") as f:
            t = f.read().strip()
        if len(t) >= 16:
            return t
    except OSError:
        pass
    t = secrets.token_urlsafe(18)
    with open(TOKEN_FILE, "w", encoding="utf-8") as f:
        f.write(t + "\n")
    os.chmod(TOKEN_FILE, 0o600)
    return t


TOKEN = _token()
CSV_HEAD = ["rx_time", "dev_eui", "name", "fcnt", "seq", "unix_s", "total_nm3", "flow_nm3h", "pg_pa", "dp_pa", "t_c",
            "patm_pa", "batt_mv", "flags", "flag_names", "sdp810_pa", "ds18b20_c", "dr", "rssi", "snr", "hex"]

_lock = threading.Lock()
_lte_src = {}  # LTE 요청이 어디서 왔나: 바깥 IP → [처음 ms, 마지막 ms, 수, 나라] (터널이 붙이는 CF-Connecting-IP · CF-IPCountry)
_devices = {}  # dev_eui → {name, last, recent[], counts, cal, joined_ms, rx_total}


def _load():
    """다시 켰을 때 앞서 받은 최근 보고를 이어 감."""
    try:
        with open(LATEST, encoding="utf-8") as f:
            d = json.load(f)
        if isinstance(d.get("devices"), dict):
            _devices.update(d["devices"])
    except (OSError, ValueError):
        pass


def _save(now_ms):
    os.makedirs(LOG_DIR, exist_ok=True)
    tmp = LATEST + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump({"updated_ms": now_ms, "devices": _devices}, f, ensure_ascii=False, separators=(",", ":"))
    os.replace(tmp, LATEST)


RADIO_KEYS = ("fcnt", "dr", "rssi", "snr")   # LoRa 전파 칸 — LTE 로 온 줄의 CSV 엔 비움


def _csv(row, eui, name, via="lora"):
    """1분 보고: LoRa 로 온 것은 lora/YYYY-MM-DD.csv, LTE 로 온 것은 lora/lte-YYYY-MM-DD.csv (rx_time = 그 길로 도착한 시각).
    두 길로 다 오면 두 파일에 한 줄씩 — LoRa 파일은 늘 전파 칸(fcnt · dr · rssi · snr)이 채워짐 (11/30 검수 고칠 것 2)"""
    os.makedirs(LOG_DIR, exist_ok=True)
    if via == "lte":
        row = dict(row, **{k: None for k in RADIO_KEYS})
    path = os.path.join(LOG_DIR, ("lte-" if via == "lte" else "") + time.strftime("%Y-%m-%d", time.localtime(row["rx_ms"] / 1000)) + ".csv")
    new = not os.path.exists(path)
    with open(path, "a", encoding="utf-8-sig" if new else "utf-8", newline="") as f:
        w = csv.writer(f)
        if new:
            w.writerow(CSV_HEAD)
        t = time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(row["rx_ms"] / 1000)) + ".%03d" % (row["rx_ms"] % 1000)
        w.writerow([t, eui, name, row.get("fcnt"), row.get("seq"), row.get("unix_s"), row.get("total_nm3"), row.get("flow_nm3h"),
                    row.get("pg_pa"), row.get("dp_pa"), row.get("t_c"), row.get("patm_pa"), row.get("batt_mv"), row.get("flags"),
                    " ".join(row.get("flag_names") or []), row.get("sdp810_pa"), row.get("ds18b20_c"), row.get("dr"),
                    row.get("rssi"), row.get("snr"), row.get("hex")])


LIVE_HEAD = ["rx_time", "dev_eui", "name", "fcnt", "live_seq", "dp_pa", "pg_pa", "flow_nm3h", "total_nm3", "t_c", "state", "n",
             "rssi", "snr", "hex"]


def _csv_live(row, eui, name, via="lora"):
    """빠른 보고는 따로 lora/live-YYYY-MM-DD.csv 에. LTE 로 온 것은 live-lte-YYYY-MM-DD.csv (rx_time = 그 길로 도착한 시각)"""
    os.makedirs(LOG_DIR, exist_ok=True)
    if via == "lte":
        row = dict(row, **{k: None for k in RADIO_KEYS})
    path = os.path.join(LOG_DIR, ("live-lte-" if via == "lte" else "live-") + time.strftime("%Y-%m-%d", time.localtime(row["rx_ms"] / 1000)) + ".csv")
    new = not os.path.exists(path)
    with open(path, "a", encoding="utf-8-sig" if new else "utf-8", newline="") as f:
        w = csv.writer(f)
        if new:
            w.writerow(LIVE_HEAD)
        t = time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(row["rx_ms"] / 1000)) + ".%03d" % (row["rx_ms"] % 1000)
        w.writerow([t, eui, name, row.get("fcnt"), row.get("live_seq"), row.get("dp_pa"), row.get("pg_pa"), row.get("flow_nm3h"),
                    row.get("total_nm3"), row.get("t_c"), row.get("state"), row.get("n"), row.get("rssi"), row.get("snr"), row.get("hex")])


def _pick(d, *names):
    for n in names:
        if isinstance(d, dict) and n in d:
            return d[n]
    return None


def _eui_ok(s):
    return isinstance(s, str) and len(s) == 16 and all(c in "0123456789abcdefABCDEF" for c in s)


def _other_path(rows, row, via, now_ms, win_ms, look=MERGE_LOOK):
    """같은 보고(바이트가 같음)가 다른 길(LoRa ↔ LTE)로 이미 와 있으면 그 줄에 도착 시각만 적고 그 줄을 돌려줌.
    같은 길로 또 온 것(다시 보냄)이면 "dup". win_ms 보다 오래된 줄과는 안 합침.
    (11/30 펌웨어는 5초 보고 순번을 0 부터 세서 다시 켜면 같은 바이트가 나왔음 — 12/1 부터 RTC 시각에서 시작)"""
    for r in reversed(rows[-look:]):
        if r.get("hex") == row["hex"] and now_ms - r.get("rx_ms", 0) < win_ms:
            if r.get(via + "_ms") is not None:
                return "dup"
            r[via + "_ms"] = now_ms
            return r
    return None


def _track_event(tr, ms, kind, text):
    ev = tr.setdefault("events", [])
    ev.append({"ms": ms, "kind": kind, "text": text})
    del ev[:-TRACK_EVENTS_MAX]


def _track(dev, via, now_ms, port, dec=None):
    """장시간 시험 기록. via = lora · lte, dec = 풀어 낸 보고(있으면 셀 전압 · 표시를 씀)."""
    if os.path.exists(TRACK_RESET):
        for d in _devices.values():
            d.pop("track", None)
        try:
            os.remove(TRACK_RESET)
        except OSError:
            pass
    tr = dev.get("track")
    if not isinstance(tr, dict):
        tr = dev["track"] = {"start_ms": now_ms, "paths": {}, "batt": [], "events": []}
        _track_event(tr, now_ms, "start", "시험 기록 시작")
    mv = (dec or {}).get("batt_mv")
    paths = tr.setdefault("paths", {})
    for key in ("mcu", via):
        p = paths.get(key)
        if not isinstance(p, dict):
            p = paths[key] = {"first_ms": now_ms, "last_ms": None, "n": 0, "mv": None, "first_mv": mv}
            if key != "mcu":
                _track_event(tr, now_ms, key + "_first", ("LoRa" if key == "lora" else "LTE") + " 첫 보고")
        elif p.get("last_ms") and now_ms - p["last_ms"] > TRACK_GAP_MS:
            name = {"mcu": "보고 전체", "lora": "LoRa", "lte": "LTE"}[key]
            _track_event(tr, now_ms, key + "_back", f"{name} 다시 들어옴 — {round((now_ms - p['last_ms']) / 60000)}분 끊겼었음")
        p["last_ms"] = now_ms
        p["n"] = int(p.get("n") or 0) + 1
        if mv is not None:
            p["mv"] = mv
            p["mv_ms"] = now_ms
    if port == 1 and dec:
        names = set(dec.get("flag_names") or [])
        old = set(tr.get("flags") or [])
        for f, text in (("BOOT", "MCU 다시 켜짐 (BOOT)"), ("BATT_WARN", "셀 낮음 표시 (BATT_WARN)"), ("BATT_QUALITY", "셀 매우 낮음 표시 (BATT_QUALITY)")):
            if f in names and (f == "BOOT" or f not in old):
                ev = tr.get("events") or []
                if f == "BOOT" and any(e.get("kind") == "boot" and now_ms - e.get("ms", 0) < 120000 for e in ev[-5:]):
                    continue   # 같은 보고가 다른 길로 한 번 더 옴
                _track_event(tr, now_ms, f.lower(), text)
        tr["flags"] = sorted(names)
        if mv is not None:
            b = tr.setdefault("batt", [])
            if not b or now_ms - b[-1][0] >= TRACK_BATT_MS:
                b.append([now_ms, mv])
                del b[:-TRACK_BATT_MAX]


def handle_lte(text, now_ms=None):
    """LTE 로 온 본문: 한 줄에 '<DevEUI 16진>,<포트>,<보고 16진>' (여러 줄 가능 — 나중에 묶어 보낼 때). 받은 줄 수를 돌려줌."""
    n = 0
    for line in text.splitlines():
        line = line.strip()
        if not line:
            continue
        parts = line.split(",")
        if len(parts) != 3 or not _eui_ok(parts[0]):
            raise ValueError("줄 형식이 '<DevEUI>,<포트>,<16진>' 이 아님")
        eui, port, hx = parts[0].lower(), int(parts[1]), bytes.fromhex(parts[2])
        name = (_devices.get(eui) or {}).get("name") or eui
        handle_event("up", {"deviceInfo": {"devEui": eui, "deviceName": name}, "fPort": port,
                            "data": base64.b64encode(hx).decode()}, now_ms=now_ms, via="lte")
        n += 1
    return n


def handle_event(event, body, now_ms=None, via="lora"):
    """ChirpStack 이벤트 하나 처리. 받아들였으면 짧은 설명 글, 무시했으면 None.
    형식이 이상하면 ValueError."""
    now_ms = int(time.time() * 1000) if now_ms is None else now_ms
    info = _pick(body, "deviceInfo", "device_info") or {}
    eui = _pick(info, "devEui", "dev_eui")
    if not _eui_ok(eui):
        raise ValueError("devEui 가 없음")
    eui = eui.lower()
    name = str(_pick(info, "deviceName", "device_name") or eui)[:64]
    with _lock:
        dev = _devices.setdefault(eui, {"name": name, "last": None, "recent": [], "counts": None, "cal": None, "joined_ms": None, "rx_total": 0})
        dev["name"] = name
        if event == "join":
            dev["joined_ms"] = now_ms
            if isinstance(dev.get("track"), dict):
                _track_event(dev["track"], now_ms, "join", "LoRa 가입")
            _save(now_ms)
            return f"{name} 가입"
        if event != "up":
            return None
        port = _pick(body, "fPort", "f_port")
        data = _pick(body, "data")
        if not isinstance(port, int) or not isinstance(data, str):
            raise ValueError("fPort · data 가 없음")
        raw = base64.b64decode(data, validate=True)
        rx = [r for r in (_pick(body, "rxInfo", "rx_info") or []) if isinstance(r, dict)]
        best = max(rx, key=lambda r: r.get("rssi", -999)) if rx else {}
        row = {"rx_ms": now_ms, "fcnt": _pick(body, "fCnt", "f_cnt"), "port": port, "dr": _pick(body, "dr"),
               "rssi": best.get("rssi"), "snr": best.get("snr"), "hex": raw.hex(), "via": via, via + "_ms": now_ms}
        try:
            _track(dev, via, now_ms, port, report_decode.decode(raw) if port == 1 else None)
        except Exception as e:  # 추적이 받기를 막지 않게
            print("추적 기록 실패:", e, flush=True)
        if port in (1, 5):
            # 두 길로 보내는 시험: 같은 보고가 다른 길로 먼저 와 있으면 새 줄을 안 만들고 도착 시각만 보탬
            hit = _other_path(dev["recent"] if port == 1 else dev.setdefault("live", []), row, via, now_ms,
                              MERGE_MIN_MS if port == 1 else MERGE_LIVE_MS)
            if hit is not None:
                if hit != "dup":
                    if via == "lora":   # LTE 로 먼저 온 줄에 전파 정보를 채움
                        hit.update({k: row[k] for k in ("fcnt", "dr", "rssi", "snr")})
                    dev["rx_total"] = int(dev.get("rx_total") or 0) + 1
                    if port == 5:
                        _csv_live(dict(hit, rx_ms=now_ms), eui, name, via)
                    else:
                        _csv(dict(hit, rx_ms=now_ms), eui, name, via)
                    _save(now_ms)
                return None
        if port == 1:
            row.update(report_decode.decode(raw))
            dev["last"] = row
            dev["recent"].append(row)
            del dev["recent"][:-RECENT_MAX]
            _csv(row, eui, name, via)
            what = f"{name} 보고 #{row['seq']}"
        elif port == 5:
            row.update(report_decode.decode_live(raw))
            live = dev.setdefault("live", [])
            live.append(row)
            del live[:-LIVE_MAX]
            _csv_live(row, eui, name, via)
            what = None  # 5초마다라 화면 로그는 안 찍음
        elif port == 2:
            row.update(report_decode.decode_lte(raw))
            dev["lte"] = row
            if isinstance(dev.get("track"), dict):
                _track_event(dev["track"], now_ms, "lte_result", "LTE 결과: " + str(row.get("code_name")) +
                             (" · " + str(row.get("data_name")) if row.get("data_name") else "") +
                             (f" · {row['dbm']} dBm" if row.get("dbm") is not None else ""))
            hist = dev.setdefault("lte_hist", [])
            hist.append(row)
            del hist[:-20]
            what = f"{name} LTE 시험: {row['code_name']}" + (f" · {row['dbm']} dBm" if row.get("dbm") is not None else "")
        elif port == 3:
            dev["counts"] = dict(report_decode.decode_counts(raw), rx_ms=now_ms)
            what = f"{name} 횟수 보고"
        elif port == 4:
            dev["cal"] = dict(report_decode.decode_cal(raw), rx_ms=now_ms)
            what = f"{name} 교정값 보고"
        else:
            what = f"{name} 포트 {port} (안 풂)"
        dev["rx_total"] = int(dev.get("rx_total") or 0) + 1
        _save(now_ms)
        return what


def _lan(addr):
    try:
        ip = ipaddress.ip_address(addr)
    except ValueError:
        return False
    return ip.is_private or ip.is_loopback


class Handler(BaseHTTPRequestHandler):
    server_version = "lora_rx/1"

    def _reply(self, code, obj):
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _outside(self):
        """터널(cloudflared)을 거쳐 바깥에서 온 요청인가 — 터널은 이 맥 안에서 붙으므로 주소로는 구분이 안 됨"""
        return any(self.headers.get(h) for h in ("CF-Connecting-IP", "Cf-Ray", "Cdn-Loop", "X-Forwarded-For"))

    def do_GET(self):  # 살아 있는지 보기용
        if self._outside():
            return self._reply(404, {"error": "not found"})
        if not _lan(self.client_address[0]):
            return self._reply(403, {"error": "lan only"})
        with _lock:
            devs = {e: {"name": d.get("name"), "last_rx_ms": (d.get("last") or {}).get("rx_ms"), "rx_total": d.get("rx_total")} for e, d in _devices.items()}
        self._reply(200, {"ok": True, "devices": devs})

    def do_POST(self):
        if not _lan(self.client_address[0]):
            return self._reply(403, {"error": "lan only"})
        try:
            n = int(self.headers.get("Content-Length") or 0)
        except ValueError:
            n = -1
        if n <= 0 or n > BODY_MAX:
            return self._reply(413, {"error": "bad length"})
        raw = self.rfile.read(n)
        path = urlparse(self.path).path
        if path.startswith("/lte/"):
            if not hmac.compare_digest(path[5:].encode(), TOKEN.encode()):
                return self._reply(404, {"error": "not found"})
            src = self.headers.get("CF-Connecting-IP") or ("LAN " + self.client_address[0])
            with _lock:
                now_ms = int(time.time() * 1000)
                rec = _lte_src.get(src)
                if rec is None:
                    _lte_src[src] = rec = [now_ms, now_ms, 0, self.headers.get("CF-IPCountry")]
                    print(time.strftime("%H:%M:%S"), "LTE 새 출발지:", src, rec[3] or "", flush=True)
                rec[1] = now_ms
                rec[2] += 1
                try:
                    with open(os.path.join(LOG_DIR, "lte_src.json"), "w", encoding="utf-8") as f:
                        json.dump(_lte_src, f)
                except OSError:
                    pass
            try:
                cnt = handle_lte(raw.decode("ascii"))   # 잠금은 handle_event 안에서 잡음
            except Exception as e:
                print(time.strftime("%H:%M:%S"), "LTE 버림:", type(e).__name__, e, flush=True)
                return self._reply(400, {"error": "bad body"})
            return self._reply(200, {"ok": True, "n": cnt})
        if self._outside():
            return self._reply(404, {"error": "not found"})   # 바깥에서는 /lte/<토큰> 만
        event = (parse_qs(urlparse(self.path).query).get("event") or [""])[0]
        try:
            body = json.loads(raw)
            if not isinstance(body, dict):
                raise ValueError("JSON 객체가 아님")
            what = handle_event(event, body)
        except Exception as e:  # 형식이 이상한 요청 하나 때문에 죽지 않게
            print(time.strftime("%H:%M:%S"), "버림:", event, type(e).__name__, e, flush=True)
            return self._reply(400, {"error": str(e)})
        if what:
            print(time.strftime("%H:%M:%S"), what, flush=True)
        self._reply(200, {"ok": True})

    def log_message(self, *a):  # 기본 접속 기록은 끔 (위에서 한 줄씩 찍음)
        pass


def main():
    _load()
    srv = ThreadingHTTPServer((BIND, PORT), Handler)
    print(f"LoRa 보고 수신 대기 {BIND}:{PORT} → {LOG_DIR}", flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
