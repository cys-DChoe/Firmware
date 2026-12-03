"""가스 계량기 LoRa 보고를 Claude 실시간 페이지로 넘기는 MCP 서버 (11/30, 벤치 Nucleo 용 breadboard_server.py 를 대신함).

길: 계량기(PCB3_2 …) → LoRa → 게이트웨이 ChirpStack → HTTP 연동 → 수신기(bench/server/lora_rx.py)
    → <기록 폴더>/lora/latest.json → 이 서버의 get_meter → 페이지.

이 서버는 파일만 읽음 (보드 · 시리얼 · MQTT 는 안 씀). 수신기가 안 돌면 '수신기 멈춤'으로 알려 줌.
쓰는 것은 하나 (12/3): set_batt_thr 가 <기록 폴더>/lora/cmd/<DevEUI>.json 에 바꿀 셀 문턱을 적음 → 수신기가 LTE 대답에 실어 보냄.

환경변수: METER_LOG_DIR (기본 ~/bench/server/logs — 수신기의 BENCH_LOG_DIR 과 같은 곳)
Claude 데스크톱 앱 claude_desktop_config.json 의 mcpServers 에 'gasmeter-lora' 로 등록. 고치면 앱을 완전히 껐다 켜야 함.
"""

import json
import os
import time

from mcp.server.fastmcp import FastMCP
from mcp.types import ToolAnnotations

LOG_DIR = os.path.expanduser(os.environ.get("METER_LOG_DIR", "~/bench/server/logs"))
LATEST = os.path.join(LOG_DIR, "lora", "latest.json")
RECENT_MAX = 240     # 1분 보고 (4시간)
LIVE_MAX = 720       # 5초 빠른 보고 (1시간)
LIVE_FIRST = 360     # 처음 부를 때 빠른 보고는 30분치만 (응답이 너무 크면 앱 다리를 못 넘음)
RECENT_KEYS = ("rx_ms", "fcnt", "seq", "unix_s", "total_nm3", "flow_nm3h", "pg_pa", "dp_pa", "t_c", "patm_pa", "batt_mv",
               "flags", "flag_names", "sdp810_pa", "ds18b20_c", "dr", "rssi", "snr", "via", "lora_ms", "lte_ms",
               "box_c", "total_m3")   # 12/1 보고 v3
LIVE_KEYS = ("rx_ms", "fcnt", "live_seq", "dp_pa", "pg_pa", "flow_nm3h", "total_nm3", "total_m3", "t_c", "state", "flowing",
             "zero_unset", "read_miss", "n", "rssi", "snr", "via", "lora_ms", "lte_ms")
EVENT_KEYS = ("rx_ms", "kind", "kind_name", "event_seq", "start_unix", "end_unix", "dur_s", "std_l", "act_l", "via",
              "lora_ms", "lte_ms", "thr")   # 이벤트 기록 (포트 9, 12/1 · 종류 7 셀 문턱의 thr 는 12/3)
EVENTS_MAX = 100

CMD_DIR = os.path.join(LOG_DIR, "lora", "cmd")
# 셀 문턱 (12/3) — 펌웨어 app.h APP_CFG_BATT · 수신기 lora_rx.py thr_valid 와 같은 값
THR_DEF = (3250, 3450, 3300)
THR_LO, THR_HI, THR_ON_HI, THR_GAP = 2900, 3600, 4100, 100

mcp = FastMCP("gasmeter-lora")
_cache = {"mtime": None, "data": None}


def _load():
    try:
        m = os.path.getmtime(LATEST)
    except OSError:
        return None, None
    if m != _cache["mtime"]:
        try:
            with open(LATEST, encoding="utf-8") as f:
                _cache.update(mtime=m, data=json.load(f))
        except (OSError, ValueError):
            pass  # 수신기가 쓰는 중 — 앞서 읽은 것을 씀
    return _cache["data"], m


def _seen_ms(r):
    """줄이 마지막으로 바뀐 시각 — 같은 보고가 나중에 다른 길로 오면 수신기가 옛 줄에 도착 시각(lora_ms · lte_ms)만 보탬 (12/1 검수 c-2)"""
    return max(r.get("rx_ms") or 0, r.get("lora_ms") or 0, r.get("lte_ms") or 0)


def _slim(rows, keys, since_ms, cap):
    out = [{k: r.get(k) for k in keys} for r in (rows or []) if isinstance(r, dict) and _seen_ms(r) > since_ms]
    return out[-cap:]


@mcp.tool(annotations=ToolAnnotations(readOnlyHint=True))
def get_meter(since_ms: int = 0) -> dict:
    """계량기 LoRa 보고. since_ms 보다 뒤에 받은(또는 다른 길로 또 온) 것만 (0 이면 최근 것 전부 — 1분 보고 4시간 · 5초 보고 30분).
    devices{devEui: {name, last(마지막 1분 보고), recent[1분 보고], live[5초 빠른 보고], lte(마지막 LTE 시험), lte_hist[],
    counts(횟수 보고), cal(교정값 보고), joined_ms, rx_total, track(장시간 시험 추적),
    events[이벤트 기록 — 조리 · 고갈 · 방출 · 누설, 시작 시각 순, since_ms 와 상관없이 최근 100개]}} — 각 줄의 rx_ms 는 맥이 받은 시각(ms).
    receiver = {ok, age_s}: 수신기 파일이 마지막으로 바뀐 뒤 흐른 초."""
    data, mtime = _load()
    now = time.time()
    since = max(0, int(since_ms or 0))
    devs = {}
    for eui, v in ((data or {}).get("devices") or {}).items():
        if not isinstance(v, dict):
            continue
        devs[eui] = {
            "name": v.get("name"),
            "last": {k: (v.get("last") or {}).get(k) for k in RECENT_KEYS} if isinstance(v.get("last"), dict) else None,
            "recent": _slim(v.get("recent"), RECENT_KEYS, since, RECENT_MAX),
            "live": _slim(v.get("live"), LIVE_KEYS, since, LIVE_MAX if since else LIVE_FIRST),
            "lte": v.get("lte"),
            "lte_hist": (v.get("lte_hist") or [])[-10:],
            "counts": v.get("counts"),
            "cal": v.get("cal"),
            "joined_ms": v.get("joined_ms"),
            "rx_total": v.get("rx_total"),
            "track": v.get("track"),
            "events": _slim(v.get("events"), EVENT_KEYS, 0, EVENTS_MAX),
            "batt_thr": v.get("batt_thr"),             # 계량기가 마지막으로 알린 셀 문턱 (종류 7) — 없으면 기본값으로 봄
            "batt_thr_want": v.get("batt_thr_want"),   # 수신기가 보내는 중 (sent_n · sent_ms)
            "batt_thr_done": v.get("batt_thr_done"),   # 마지막으로 들어간 것 (done_ms)
            "batt_thr_file": _thr_file(eui),           # 페이지가 적어 둔 바꿀 값 (수신기가 아직 안 본 것 포함)
        }
    return {
        "now_ms": int(now * 1000),
        "updated_ms": (data or {}).get("updated_ms"),
        "receiver": {"ok": mtime is not None, "age_s": None if mtime is None else round(now - mtime, 1)},
        "devices": devs,
    }


def _thr_file(eui):
    try:
        with open(os.path.join(CMD_DIR, eui.lower() + ".json"), encoding="utf-8") as f:
            w = json.load(f)
        return w if isinstance(w, dict) else None
    except (OSError, ValueError):
        return None


def _thr_check(off, on, lte):
    for x in (off, on, lte):
        if not isinstance(x, int) or isinstance(x, bool) or x < 0:
            return "값은 0 이상 정수 mV"
    if off and not THR_LO <= off <= THR_HI:
        return f"멈춤은 {THR_LO}–{THR_HI} mV"
    if on and not THR_LO + THR_GAP <= on <= THR_ON_HI:
        return f"다시 보냄은 {THR_LO + THR_GAP}–{THR_ON_HI} mV"
    if lte and not THR_LO <= lte <= THR_HI:
        return f"LTE 최소는 {THR_LO}–{THR_HI} mV"
    eff = [x or d for x, d in zip((off, on, lte), THR_DEF)]
    if eff[1] < eff[0] + THR_GAP:
        return f"다시 보냄({eff[1]})은 멈춤({eff[0]}) + {THR_GAP} mV 이상"
    return None


@mcp.tool()
def set_batt_thr(dev_eui: str, off_mv: int = 0, on_mv: int = 0, lte_mv: int = 0, cancel: bool = False) -> dict:
    """계량기 셀 문턱을 바꿈 (12/3). off_mv = 보내기 멈춤 · on_mv = 다시 보냄 · lte_mv = LTE 켜기 최소, mV · 0 = 펌웨어 기본값
    (3250 · 3450 · 3300). 범위: 멈춤 · LTE 2900–3600, 다시 3000–4100, 다시 ≥ 멈춤 + 100.
    적어 두면 수신기가 그 계량기의 다음 LTE 보고 대답에 명령 09 를 실음(2분마다, 들어갈 때까지). 계량기가 셀이 낮아 쉬는 중이면
    LTE 를 안 켜서 못 받음. cancel=True 면 아직 안 들어간 것을 지움. 돌려줌: {ok, error?, file?}"""
    eui = (dev_eui or "").strip().lower()
    if len(eui) != 16 or any(c not in "0123456789abcdef" for c in eui):
        return {"ok": False, "error": "DevEUI 는 16진 16글자"}
    path = os.path.join(CMD_DIR, eui + ".json")
    if cancel:
        try:
            os.remove(path)
        except OSError:
            pass
        return {"ok": True, "file": None}
    err = _thr_check(off_mv, on_mv, lte_mv)
    if err:
        return {"ok": False, "error": err}
    w = {"off_mv": off_mv, "on_mv": on_mv, "lte_mv": lte_mv, "set_ms": int(time.time() * 1000)}
    os.makedirs(CMD_DIR, exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(w, f)
    os.replace(tmp, path)
    return {"ok": True, "file": w}


if __name__ == "__main__":
    mcp.run()
