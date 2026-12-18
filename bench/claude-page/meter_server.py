"""가스 계량기 LoRa 보고를 Claude 실시간 페이지로 넘기는 MCP 서버 (11/30, 벤치 Nucleo 용 breadboard_server.py 를 대신함).

길: 계량기(PCB3_2 …) → LoRa → 게이트웨이 ChirpStack → HTTP 연동 → 수신기(bench/server/lora_rx.py)
    → <기록 폴더>/lora/latest.json → 이 서버의 get_meter → 페이지.

이 서버는 파일만 읽음 (보드 · 시리얼 · MQTT 는 안 씀). 수신기가 안 돌면 '수신기 멈춤'으로 알려 줌.
쓰는 것은 셋: set_batt_thr (12/3) 가 <기록 폴더>/lora/cmd/<DevEUI>.json 에 바꿀 셀 문턱을,
set_cal (12/17) 이 <기록 폴더>/lora/cmd/<DevEUI>.cal.json 에 바꿀 교정값(14칸 중 12칸 — 칸마다 기본값으로 되돌리기 포함)을,
zero_now (12/17) 가 <기록 폴더>/lora/cmd/<DevEUI>.zero.json 에 원격 영점 명령을 적음 → 수신기가 LTE 대답에 실어 보냄.
교정 이력 (12/17): 수신기가 <기록 폴더>/lora/cal-history.jsonl 에 한 줄씩 보탬 (명령 적음 · 보냄 · 들어감 · 취소 · 값 바뀜 · 영점 · 계량기가 알린 교정값 바뀜
— lora_rx.py _cal_hist_* · _ev_zero · _ev_cal). 이 서버는 읽기만 함: get_cal_history 도구 · get_meter 의 기기마다 cal_history (최근 20줄).
센서 상태 · 영점 (12/17, 이벤트 기록 종류 8–11): get_meter 의 기기마다 sens · zero_last · zero_want · zero_done · zero_file, events 줄의 text · sens · zero · cal.
셋째 묶음 (12/17, 이벤트 기록 종류 12–14 · LTE 묶음 간격 늘리기): get_meter 의 기기마다 boot · fw · lte_sum · clock_last · expect_gap_s · contact · contact_st,
1분 보고 줄(recent · last)의 unix_fix_s · time_fixed (안 맞춘 시계로 만든 기록의 고친 시각), events 줄의 clock · boot · lte.
expect_gap_s · contact 는 시간이 흐르면 바뀌는 값이라 수신기 파일에 없음 — 수신기가 남긴 contact_st 로 부를 때마다 셈 (_contact_state = lora_rx.py contact_state 와 같은 식).

환경변수: METER_LOG_DIR (기본 ~/bench/server/logs — 수신기의 BENCH_LOG_DIR 과 같은 곳)
Claude 데스크톱 앱 claude_desktop_config.json 의 mcpServers 에 'gasmeter-lora' 로 등록. 고치면 앱을 완전히 껐다 켜야 함.
"""

import csv
import json
import math
import os
import re
import struct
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
               "box_c", "total_m3",   # 12/1 보고 v3
               "unix_fix_s", "time_fixed")   # 12/17 셋째 묶음: 안 맞춘 시계(TIME_UNSYNCED)로 만든 기록의 고친 시각 (수신기가 종류 12 로 고침 — 안 고친 줄은 null)
LIVE_KEYS = ("rx_ms", "fcnt", "live_seq", "dp_pa", "pg_pa", "flow_nm3h", "total_nm3", "total_m3", "t_c", "state", "flowing",
             "zero_unset", "read_miss", "n", "rssi", "snr", "via", "lora_ms", "lte_ms", "sdp810_pa")   # sdp810_pa = 빠른 보고 형식 3 (12/17)
EVENT_KEYS = ("rx_ms", "kind", "kind_name", "event_seq", "start_unix", "end_unix", "dur_s", "std_l", "act_l", "via",
              "lora_ms", "lte_ms", "thr",   # 이벤트 기록 (포트 9, 12/1 · 종류 7 셀 문턱의 thr 는 12/3)
              "text", "sens", "zero", "cal", "repeats", "seen_ms",   # 12/17 종류 8–11: 읽는 글 · 풀어 낸 칸 (sens 8 · 9, zero 10, cal 11) · 같은 상태를 이은 횟수
              "clock", "boot", "lte")   # 12/17 셋째 묶음 종류 12–14: 풀어 낸 칸 (clock 12 시계 맞춤 · boot 13 켜짐 · lte 14 LTE 연결 요약)
EVENT_DROP = ("hex", "batt_missing")   # 페이지에 안 넘기는 칸. EVENT_KEYS 밖이라도 풀어 낸 묶음(dict)은 넘김 — 펌웨어가 늘리는 새 종류(12 …)용
EVENTS_MAX = 100

CMD_DIR = os.path.join(LOG_DIR, "lora", "cmd")
# 셀 문턱 (12/3) — 펌웨어 app.h APP_CFG_BATT · 수신기 lora_rx.py thr_valid 와 같은 값
THR_DEF = (3250, 3450, 3300)
THR_LO, THR_HI, THR_ON_HI, THR_GAP = 2900, 3600, 4100, 100
# 교정 명령 (12/17) — 펌웨어 app.c cal_command · cal_ok · 수신기 lora_rx.py cal_valid 와 같은 값. 칸 차례 = tools/report_decode.py CAL_NAMES_ALL (칸 번호 01–0E)
CAL_NAMES = ("c_re_a", "c_re_b", "c_re_min", "throat_mm", "inlet_mm", "visc_upas", "visc_s_k", "molar_gmol")   # 옛 8칸 (칸 01–08)
CAL_NAMES_NEW = ("sdp_c_re_a", "sdp_c_re_b", "sdp_c_re_min", "q_start_m3h", "flow_src", "zero_mode")           # 12/17 새 6칸 (칸 09–0E)
CAL_NAMES_ALL = CAL_NAMES + CAL_NAMES_NEW
CAL_SET = ("c_re_a", "c_re_b", "c_re_min", "visc_upas", "visc_s_k", "molar_gmol",
           "sdp_c_re_a", "sdp_c_re_b", "sdp_c_re_min", "q_start_m3h", "flow_src", "zero_mode")   # 여기서 바꿀 수 있는 칸 (목 · 입구 지름은 안 됨)
CAL_INT = ("flow_src", "zero_mode")            # 정수만 받는 칸
CAL_A_IDX = (CAL_NAMES_ALL.index("c_re_a"), CAL_NAMES_ALL.index("sdp_c_re_a"))   # C = a + b/Re 의 a — 뒤 두 칸이 b · Re 최소 (HSC 식 · SDP810 식)
CAL_Q_FROM = CAL_NAMES_ALL.index("sdp_c_re_min")   # 이 칸부터(0B–0E)는 저장 눈금으로 깎임 — 범위는 깎기 전 값으로 봄
CAL_MAX_FIELDS = 6                             # LTE 명령 하나에 실리는 칸 수 — 더 많으면 수신기가 명령 둘(옛 칸 · 새 칸)로 나눠 보냄
CAL_DEF = (0.97739, -158.91, 1725.0, 4.0, 16.0, 13.18, 220.0, 27.228, 0.93671, -134.55, 1774.0, 0.0, 0.0, 15.0)   # 펌웨어 기본값
CAL_LO = (0.5, -5000.0, 100.0, 1.0, 3.0, 5.0, 20.0, 2.0, 0.5, -5000.0, 100.0, 0.0, 0.0, 0.0)
CAL_HI = (1.2, 5000.0, 100000.0, 30.0, 100.0, 40.0, 600.0, 100.0, 1.2, 5000.0, 60000.0, 1.0, 2.0, 15.0)
CAL_BETA_LO, CAL_BETA_HI = 0.05, 0.8
CAL_C_MIN, CAL_C_MAX = 0.5, 1.05
CAL_RE_BIG = 1e6
CAL_WHO_MAX, CAL_WHY_MAX = 64, 200   # set_cal 의 who · why 글자 수 한도 (수신기 lora_rx.py 와 같은 값)
CAL_HIST = os.path.join(LOG_DIR, "lora", "cal-history.jsonl")
CAL_HIST_TAIL = 4 * 1024 * 1024      # 이력 파일이 이보다 크면 끝의 이만큼만 읽음
CAL_HIST_DEV = 20                    # get_meter 가 기기마다 싣는 최근 줄 수
CAL_HIST_MAX = 1000                  # get_cal_history 한 번에 돌려주는 줄 수 상한
# 연락 간격 (12/17 셋째 묶음) — 수신기 lora_rx.py 의 CONTACT_* · contact_state 와 같은 값 · 같은 식 (test_contact.py 가 두 쪽을 맞대 봄)
CONTACT_MIN_S = 60
CONTACT_MIN_LIMIT_MS = 3 * 60 * 1000
CONTACT_HOUR_S = 3600
CONTACT_SLACK_S = 15 * 60
CONTACT_BO_S = (3600, 3600, 7200, 14400, 21600)
CONTACT_LOST_S = 7 * 3600
CONTACT_LORA_MS = 3600 * 1000
CONTACT_MODES = ("min", "hourly", "backoff")

mcp = FastMCP("gasmeter-lora")
_cache = {"mtime": None, "data": None}
_hist_cache = {"key": None, "lines": []}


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
    """줄이 마지막으로 바뀐 시각 — 같은 보고가 나중에 다른 길로 오면 수신기가 옛 줄에 도착 시각(lora_ms · lte_ms)만 보탬 (12/1 검수 c-2).
    12/17 셋째 묶음: 시각을 나중에 고친 줄(fix_ms — unix_fix_s · time_fixed 가 붙음)도 다시 넘어가게"""
    return max(r.get("rx_ms") or 0, r.get("lora_ms") or 0, r.get("lte_ms") or 0, r.get("fix_ms") or 0)


def _contact_state(st, now_ms):
    """수신기 lora_rx.py contact_state 와 같음: contact_st {ms, mode} 와 지금 시각 → {expect_gap_s, contact, age_s, missed, next_ms, mode}.
      mode min     매분 오는 기기 — 예상 60초, 3분 넘으면 lost
           hourly  LTE 한 시간 묶음만 오는 기기 — 예상 3600초, 75분 넘으면 lost
           backoff 간격 늘리기를 켠 판 — 묶음을 놓칠 때마다 다음 간격 3600 · 3600 · 7200 · 14400 · 21600, contact ok · late(놓쳤지만 7시간 안) · lost(7시간 넘음)"""
    if not isinstance(st, dict) or not isinstance(st.get("ms"), (int, float)) or isinstance(st.get("ms"), bool):
        return {"expect_gap_s": None, "contact": None, "age_s": None, "missed": None, "next_ms": None, "mode": None}
    mode = st.get("mode") if st.get("mode") in CONTACT_MODES else "min"
    last = int(st["ms"])
    age = max(0, int(now_ms) - last)
    if mode == "min":
        missed = 1 if age > CONTACT_MIN_LIMIT_MS else 0
        out = {"expect_gap_s": CONTACT_MIN_S, "contact": "lost" if missed else "ok", "next_ms": last + CONTACT_MIN_S * 1000}
    elif mode == "hourly":
        missed = max(0, (age - CONTACT_SLACK_S * 1000 - 1) // (CONTACT_HOUR_S * 1000))   # k시간 + 15분을 넘긴 k 의 수
        out = {"expect_gap_s": CONTACT_HOUR_S, "contact": "lost" if missed else "ok", "next_ms": last + (missed + 1) * CONTACT_HOUR_S * 1000}
    else:
        missed, due = 0, CONTACT_BO_S[0]
        while age > (due + CONTACT_SLACK_S) * 1000 and missed < 10000:
            missed += 1
            due += CONTACT_BO_S[min(missed, len(CONTACT_BO_S) - 1)]
        out = {"expect_gap_s": CONTACT_BO_S[min(missed, len(CONTACT_BO_S) - 1)],
               "contact": "ok" if not missed else "lost" if age >= CONTACT_LOST_S * 1000 else "late", "next_ms": last + due * 1000}
    return dict(out, age_s=age // 1000, missed=missed, mode=mode)


def _contact_seed(v):
    """수신기가 아직 contact_st 를 안 남긴 기기 (셋째 묶음 수신기로 바꾼 뒤 아직 보고가 없음): 추적 기록의 길별 마지막 도착으로 지어냄
    (수신기 lora_rx.py _contact_seed · _contact_mode 와 같음). 없으면 None"""
    tr = v.get("track") if isinstance(v.get("track"), dict) else {}
    paths = tr.get("paths") if isinstance(tr.get("paths"), dict) else {}
    get = lambda k: paths[k].get("last_ms") if isinstance(paths.get(k), dict) else None
    ms = max([x for x in (get("mcu"), get("lora"), get("lte")) if isinstance(x, (int, float))], default=None)
    if ms is None:
        return None
    lora, p = get("lora"), paths.get("lte")
    if isinstance(lora, (int, float)) and 0 <= ms - lora <= CONTACT_LORA_MS:
        mode = "min"
    elif isinstance(v.get("lte_sum"), dict) and v["lte_sum"].get("backoff_on") is True:
        mode = "backoff"
    elif isinstance(p, dict) and isinstance(p.get("bursts"), list) and len(p["bursts"]) >= 3 and p.get("hourly"):
        mode = "hourly"
    else:
        mode = "min"
    return {"ms": ms, "lora_ms": lora, "lte_ms": get("lte"), "mode": mode}


def _contact_of(v, now_ms):
    st = v.get("contact_st") if isinstance(v.get("contact_st"), dict) else _contact_seed(v)
    return _contact_state(st, now_ms)


def _slim(rows, keys, since_ms, cap):
    out = [{k: r.get(k) for k in keys} for r in (rows or []) if isinstance(r, dict) and _seen_ms(r) > since_ms]
    return out[-cap:]


def _slim_events(rows, cap):
    """이벤트 줄: EVENT_KEYS 칸(없으면 null) + 그 밖에 수신기가 풀어 둔 묶음(dict) 칸 — 새 종류의 칸이 생겨도 페이지까지 감"""
    out = []
    for r in rows or []:
        if not isinstance(r, dict):
            continue
        d = {k: r.get(k) for k in EVENT_KEYS}
        d.update({k: v for k, v in r.items() if k not in d and k not in EVENT_DROP and isinstance(v, dict)})
        out.append(d)
    return out[-cap:]


@mcp.tool(annotations=ToolAnnotations(readOnlyHint=True))
def get_meter(since_ms: int = 0) -> dict:
    """계량기 LoRa 보고. since_ms 보다 뒤에 받은(또는 다른 길로 또 온) 것만 (0 이면 최근 것 전부 — 1분 보고 4시간 · 5초 보고 30분).
    devices{devEui: {name, last(마지막 1분 보고), recent[1분 보고], live[5초 빠른 보고], lte(마지막 LTE 시험), lte_hist[],
    counts(횟수 보고), cal(교정값 보고 — 12/17 형식 2 면 새 칸 sdp_c_re_a … zero_mode · zero_pa · zero_src 포함, format 1 = 옛 펌웨어),
    cal_want(수신기가 보내는 중 — sent_n · sent_ms · blocked(옛 펌웨어라 안 보내는 까닭 글) · 명령 둘로 나뉘면 part · parts[{fields, sent_n, sent_ms, done_ms}]),
    cal_done · cal_file(교정 명령 — set_cal) · cal_file_blocked(적어 둔 파일이 옛 펌웨어라 막힐 까닭 글, 아니면 null),
    cal_history[교정 이력 최근 20줄, 옛것부터],
    sens(두 차압 센서 상태 — state "ok" · "mismatch" · "both_bad", since_unix, dp_hsc_pa, dp_sdp_pa, used_name / why_names, phase, rx_ms — 이벤트 종류 8 · 9),
    zero_last(가장 새 영점 기록 — 종류 10: old_pa, new_pa, method_name, result_name, ok, sdp_pa, meas_pa, spread_pa, by_name, start_unix, text),
    zero_want(원격 영점 명령 보내는 중 — set_ms, who, why, sent_n, sent_ms, blocked(옛 펌웨어라 안 보냄) · waiting("cal" = 교정 명령이 끝나길 기다림)) · zero_done(그 결과 — done_ms, ok, result, result_name, old_pa, new_pa,
    method_name, sdp_pa, meas_pa, spread_pa) · zero_file(zero_now 가 적어 둔 것) · zero_file_blocked,
    joined_ms, rx_total, track(장시간 시험 추적),
    events[이벤트 기록 — 조리 · 고갈 · 방출 · 누설 · 센서 상태 · 영점 · 교정값 바뀜 · 시계 맞춤 · 켜짐 · LTE 연결 요약, 시작 시각 순, since_ms 와 상관없이 최근 100개 —
    12/17 종류 8–11 은 text(읽는 글)와 풀어 낸 칸 sens · zero · cal, 종류 12–14 는 text 와 clock · boot · lte 가 붙음],
    12/17 셋째 묶음:
    boot(가장 새 켜짐 기록 — 종류 13: reason, reason_name, boot_cause, boot_cause_name, periodic, fault_code, abnormal_streak, lte_mark, lte_mark_counted,
    ring_dead, ota_trial, lte_mark_run, fault_pc, fw_version + start_unix(계량기 시각 — 시계를 안 맞춘 켜짐이면 2000년), event_seq, rx_ms, via, text),
    fw {ver(판 번호 16진 8글자), since_ms(이 판을 처음 본 맥 시각), prev(앞 판 · 없으면 null)},
    lte_sum(가장 새 LTE 연결 요약 — 종류 14: fails, streak, backoff_step, backoff_h, periodic, backoff_on, udp, last_code, last_code_name, last_data,
    last_data_name, last_err, csq, dbm, on_s + start_unix, event_seq, rx_ms, via, text),
    clock_last(가장 새 시계 맞춤 — 종류 12: old_unix, new_unix, step_s, unsynced_before, via(1 LoRa · 2 LTE — 시각을 받은 길), via_name + start_unix, event_seq, rx_ms,
    rx_via(기록이 온 길), text),
    expect_gap_s(다음 연락까지 지금 예상하는 간격 초 — 매분 오는 기기 60 · 한 시간 묶음 3600 · 간격 늘리기를 켠 LTE 전용 판은 묶음을 놓칠 때마다 3600 → 3600 → 7200 → 14400 → 21600),
    contact("ok" · "late"(간격 늘리기 판이 묶음을 놓쳤지만 7시간 안) · "lost"(7시간 넘음 — 간격 늘리기를 안 켠 기기는 전과 같이 매분 3분 · 한 시간 묶음 75분) · 아직 모르면 null),
    contact_st {ms(마지막 도착), lora_ms, lte_ms, mode(min · hourly · backoff), age_s, missed(놓친 연락 수), next_ms(다음 연락 예정)}}}
    — 각 줄의 rx_ms 는 맥이 받은 시각(ms). 1분 보고 줄(recent · last)의 unix_fix_s · time_fixed: 시계를 안 맞춘 채(TIME_UNSYNCED) 만든 기록을 수신기가
    시계 맞춤 기록(종류 12)으로 고친 시각 (unix_s 는 원래 값 그대로 · 못 고친 줄은 null) — 나중에 고쳐진 줄은 since_ms 뒤여도 recent 에 다시 실림.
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
            "events": _slim_events(v.get("events"), EVENTS_MAX),
            "batt_thr": v.get("batt_thr"),             # 계량기가 마지막으로 알린 셀 문턱 (종류 7) — 없으면 기본값으로 봄
            "batt_thr_want": v.get("batt_thr_want"),   # 수신기가 보내는 중 (sent_n · sent_ms)
            "batt_thr_done": v.get("batt_thr_done"),   # 마지막으로 들어간 것 (done_ms)
            "batt_thr_file": _thr_file(eui),           # 페이지가 적어 둔 바꿀 값 (수신기가 아직 안 본 것 포함)
            "cal_want": v.get("cal_want"),             # 교정 명령 (12/17): 수신기가 보내는 중 (sent_n · sent_ms)
            "cal_done": v.get("cal_done"),             # 마지막으로 들어간 것 (done_ms)
            "cal_file": _cal_file(eui),                # 페이지가 적어 둔 바꿀 것 (수신기가 아직 안 본 것 포함)
            "cal_file_blocked": _cal_blocked(_cal_file(eui), v.get("cal")),   # 그 파일이 옛 펌웨어라 안 나갈 까닭 (12/17 — 수신기 것은 cal_want.blocked)
            "sens": v.get("sens"),                     # 두 차압 센서 상태 (12/17, 이벤트 종류 8 · 9)
            "zero_last": v.get("zero_last"),           # 가장 새 영점 기록 (종류 10)
            "zero_want": v.get("zero_want"),           # 원격 영점 명령 (12/17): 수신기가 보내는 중
            "zero_done": v.get("zero_done"),           # 마지막 원격 영점 명령의 결과 (잡음 · 거절)
            "zero_file": _zero_file(eui),              # 페이지가 적어 둔 영점 명령 (수신기가 아직 안 본 것 포함)
            "zero_file_blocked": _zero_blocked(v.get("cal")) if _zero_file(eui) else None,
            "cal_history": _cal_hist(eui, CAL_HIST_DEV),   # 교정 이력 최근 20줄, 옛것부터 (12/17 — 줄의 칸은 get_cal_history 설명)
            "boot": v.get("boot"),                     # 12/17 셋째 묶음: 가장 새 켜짐 기록 (종류 13)
            "fw": v.get("fw"),                         # 펌웨어 판 {ver, since_ms, prev}
            "lte_sum": v.get("lte_sum"),               # 가장 새 LTE 연결 요약 (종류 14)
            "clock_last": v.get("clock_last"),         # 가장 새 시계 맞춤 (종류 12)
        }
        st = v.get("contact_st") if isinstance(v.get("contact_st"), dict) else (_contact_seed(v) or {})
        ct = _contact_state(st, int(now * 1000))       # 연락 간격 — 지금 시각으로 셈 (수신기 파일에는 마지막 도착 · 방식만 있음)
        devs[eui].update(expect_gap_s=ct["expect_gap_s"], contact=ct["contact"],
                         contact_st={"ms": st.get("ms"), "lora_ms": st.get("lora_ms"), "lte_ms": st.get("lte_ms"), "mode": ct["mode"],
                                     "age_s": ct["age_s"], "missed": ct["missed"], "next_ms": ct["next_ms"]})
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


def _cal_file(eui):
    try:
        with open(os.path.join(CMD_DIR, eui.lower() + ".cal.json"), encoding="utf-8") as f:
            w = json.load(f)
        return w if isinstance(w, dict) else None
    except (OSError, ValueError):
        return None


def _cal_hist_lines():
    """교정 이력 파일의 줄들 (옛것부터). 파일이 바뀌었을 때만 다시 읽음. 못 읽는 줄(쓰다 끊긴 줄 · JSON 객체가 아닌 줄)은 건너뜀"""
    try:
        st = os.stat(CAL_HIST)
    except OSError:
        return []
    key = (st.st_mtime_ns, st.st_size)
    if key != _hist_cache["key"]:
        out = []
        try:
            with open(CAL_HIST, "rb") as f:
                if st.st_size > CAL_HIST_TAIL:
                    f.seek(st.st_size - CAL_HIST_TAIL)
                    f.readline()                     # 잘린 첫 줄은 버림
                for raw in f:
                    try:
                        d = json.loads(raw.decode("utf-8"))
                    except ValueError:               # UnicodeDecodeError 도 ValueError
                        continue
                    if isinstance(d, dict):
                        out.append(d)
        except OSError:
            return _hist_cache["lines"]
        _hist_cache.update(key=key, lines=out)
    return _hist_cache["lines"]


def _cal_hist(eui, limit):
    """한 기기(eui 가 비면 모든 기기)의 교정 이력 최근 limit 줄 — 옛것부터"""
    rows = _cal_hist_lines()
    if eui:
        rows = [r for r in rows if r.get("eui") == eui]
    return rows[-limit:] if limit > 0 else []


@mcp.tool(annotations=ToolAnnotations(readOnlyHint=True))
def get_cal_history(dev_eui: str = "", limit: int = 100) -> dict:
    """교정 이력 (12/17) — 수신기가 남기는 <기록 폴더>/lora/cal-history.jsonl 의 최근 limit 줄 (1–1000, 옛것부터 · 맨 끝이 가장 새것).
    dev_eui 를 주면 그 기기 것만. 읽기만 함. 줄마다 {ms(맥이 적은 시각), time(맥 시각 글), eui, name, kind, …}:
      command_set  바꿀 것을 적음: fields{칸: 값 — null 은 그 칸만 기본값으로} · report · reset 중 하나, set_ms, who, why
                   (+ 6칸이 넘어 명령 둘로 나뉘면 parts[[첫 명령의 칸], [둘째 명령의 칸]] — 아래 줄에도 붙음)
      command_sent 명령 줄을 계량기에 보냄: sent_n, path, cmd(16진) + 위 명령 칸 (+ 나뉜 명령이면 part · part_sent_n · part_fields)
      part_applied 나뉜 명령 하나가 들어간 것이 확인됨: part, part_fields, changes, via + 위 명령 칸
      applied      계량기가 포트 4 보고로 알려 들어간 것이 확인됨: changes{칸: {old, new}}, set_fields{old, new}(바뀌었을 때), via, sent_n + 위 명령 칸
      changed      명령이 들어간 것이 아닌데 계량기 값이 전과 다름: changes, set_fields, via, pending_set_ms(걸려 있던 명령이 있으면), format{old, new}(보고 형식이 바뀜)
      cancelled    들어가기 전에 없어짐: reason(removed · replaced · invalid), sent_n + 위 명령 칸
      blocked      옛 펌웨어라 새 칸이 든 명령을 안 보냄: reason + 위 명령 칸
      first_report 그 기기 교정값을 처음 봄: values{8칸 · 형식 2 는 14칸}, set_fields[], via
      zero         계량기가 알린 영점 (이벤트 종류 10 — 잡음 · 거절): event_seq, start_unix, start, old_pa, new_pa, method_name, result_name, ok, sdp_pa, meas_pa,
                   spread_pa, by_name, text, via, command{set_ms, who, why, sent_n}(원격 영점 명령의 결과일 때)
      cal_event    계량기가 알린 교정값 바뀜 (이벤트 종류 11): event_seq, start_unix, start, changed_fields[], field_name, old, new, cmd_via_name, text, via
      zero_set · zero_sent · zero_cancelled · zero_blocked  원격 영점 명령(zero_now)을 적음 · 보냄 · 취소 · 옛 펌웨어라 안 보냄: set_ms, who, why (+ sent_n · reason)
    돌려줌: {ok, error?, total(조건에 맞는 줄 수), lines[]}"""
    eui = (dev_eui or "").strip().lower()
    if eui and (len(eui) != 16 or any(c not in "0123456789abcdef" for c in eui)):
        return {"ok": False, "error": "DevEUI 는 16진 16글자"}
    if not isinstance(limit, int) or isinstance(limit, bool):
        return {"ok": False, "error": "limit 는 정수"}
    n = max(1, min(limit, CAL_HIST_MAX))
    rows = _cal_hist(eui, 10 ** 9)
    return {"ok": True, "total": len(rows), "lines": rows[-n:]}


def _note_text(x, n):
    """who · why: 글이면 앞뒤 빈칸을 떼고 줄바꿈 · 제어 글자는 빈칸으로, n 글자까지 (수신기 lora_rx.py _cal_note_text 와 같음). 비면 None"""
    if not isinstance(x, str):
        return None
    x = "".join(c if c.isprintable() else " " for c in x).strip()[:n]
    return x or None


def _as_f32(x):
    return struct.unpack(">f", struct.pack(">f", x))[0]


def _q_int(v, hi):
    """펌웨어 persist.c q_int: 0 … hi 정수로 반올림 (NaN · 음수는 0)"""
    if not v > 0.0:
        return 0
    r = math.floor(v + 0.5)
    return hi if r >= hi else int(r)


def _cal_quant(k, f):
    """펌웨어 persist.c cal_quant (수신기 lora_rx.py cal_quant 와 같음): 칸 0B–0E 가 저장되는 눈금"""
    n = CAL_NAMES_ALL[k]
    if n == "sdp_c_re_min":
        return float(_q_int(f, 65535))
    if n == "q_start_m3h":
        return _as_f32(_q_int(_as_f32(f * 10000.0), 65535) / 10000.0)
    if n == "flow_src":
        return float(_q_int(f, 3))
    if n == "zero_mode":
        return float(_q_int(f, 15))
    return f


def _cal_check(fields, current=None):
    """넣을 칸 {이름: 값 또는 None(그 칸만 기본값으로)}을 계량기의 지금 값(current = get_meter 의 cal, 없는 칸은 펌웨어 기본값) 위에 얹어
    펌웨어 cal_command · cal_ok 와 같이 검사 (수신기 lora_rx.py cal_valid 와 같은 답). 틀리면 까닭 글, 맞으면 None"""
    if not fields:
        return "넣을 칸이 없음"
    if not isinstance(fields, dict) or len(fields) > len(CAL_SET):
        return "넣을 칸이 너무 많음"
    cur = current if isinstance(current, dict) else {}
    v = [float(cur[n]) if isinstance(cur.get(n), (int, float)) and not isinstance(cur.get(n), bool) and math.isfinite(cur[n]) else d
         for n, d in zip(CAL_NAMES_ALL, CAL_DEF)]
    for n, x in fields.items():
        if n not in CAL_SET:
            return f"{n} 은 여기서 못 바꿈"
        k = CAL_NAMES_ALL.index(n)
        if x is None:
            v[k] = CAL_DEF[k]                    # 이 칸만 기본값으로
            continue
        if not isinstance(x, (int, float)) or isinstance(x, bool) or not math.isfinite(x):
            return f"{n} 은 수여야 함"
        try:
            f = _as_f32(x)                       # 계량기는 float32 로 받음
        except (OverflowError, struct.error):
            return f"{n} 이 너무 큼"
        if k >= CAL_Q_FROM:                      # 깎이는 칸은 깎기 전 값으로 봄 (끝값으로 안 깎음)
            if n in CAL_INT and f != math.floor(f):
                return f"{n} 은 정수만 ({CAL_LO[k]:g}–{CAL_HI[k]:g})"
            if not CAL_LO[k] <= f <= CAL_HI[k]:
                return f"{n} 은 {CAL_LO[k]:g}–{CAL_HI[k]:g}"
        v[k] = _cal_quant(k, f)
    for k, x in enumerate(v):
        if k in CAL_A_IDX and x == 0.0:
            continue                             # a 0 = C(Re) 끔
        if not CAL_LO[k] <= x <= CAL_HI[k]:
            return f"{CAL_NAMES_ALL[k]} 은 {CAL_LO[k]:g}–{CAL_HI[k]:g}" + (" (또는 0 = C(Re) 끔)" if k in CAL_A_IDX else "")
        if CAL_NAMES_ALL[k] in CAL_INT and x != math.floor(x):
            return f"{CAL_NAMES_ALL[k]} 은 정수만"
    if not CAL_BETA_LO <= v[3] / v[4] <= CAL_BETA_HI:
        return f"목 ÷ 입구 지름은 {CAL_BETA_LO:g}–{CAL_BETA_HI:g}"
    for i, who in zip(CAL_A_IDX, ("HSC", "SDP810")):
        a, b, re_min = v[i], v[i + 1], v[i + 2]
        if a > 0.0:
            c_lo, c_hi = a + b / re_min, a + b / CAL_RE_BIG
            if not CAL_C_MIN <= c_lo <= CAL_C_MAX:
                return f"{who} 식: Re 최소({re_min:g})에서 C = {c_lo:.4f} — {CAL_C_MIN:g}–{CAL_C_MAX:g} 여야 함"
            if not CAL_C_MIN <= c_hi <= CAL_C_MAX:
                return f"{who} 식: 큰 Re 에서 C = {c_hi:.4f} — {CAL_C_MIN:g}–{CAL_C_MAX:g} 여야 함"
    return None


def _cal_split(fields):
    """수신기 lora_rx.py cal_parts 와 같음: 6칸 이하면 한 명령, 넘으면 옛 칸(01–08) 한 명령 + 새 칸(09–0E) 한 명령 — 명령마다 칸 이름"""
    names = [n for n in CAL_NAMES_ALL if n in fields]
    if len(names) <= CAL_MAX_FIELDS:
        return [names]
    return [p for p in ([n for n in names if n in CAL_NAMES], [n for n in names if n in CAL_NAMES_NEW]) if p]


def _cal_blocked(w, cal):
    """바꿀 것 w(파일 내용)가 옛 펌웨어라 안 나갈 까닭 (수신기 lora_rx.py _cal_blocked 와 같은 글, 없으면 None):
    새 칸(09–0E)이 들어 있는데 계량기의 마지막 교정값 보고가 형식 1 (12/17 앞 펌웨어 — 새 칸이 든 명령을 통째로 버림)"""
    fields = w.get("fields") if isinstance(w, dict) else None
    new = [n for n in CAL_NAMES_ALL if n in CAL_NAMES_NEW and isinstance(fields, dict) and n in fields]
    if not new or not isinstance(cal, dict) or not cal or (cal.get("format") or 1) != 1:
        return None
    return (f"계량기 펌웨어가 옛 판(교정값 보고 형식 1)이라 새 칸({' · '.join(new)})을 못 받음 — 안 보냄. "
            "펌웨어를 올려 형식 2 보고가 오면 보냄")


def _zero_blocked(cal):
    """원격 영점 명령이 옛 펌웨어라 안 나갈 까닭 (수신기 lora_rx.py _zero_blocked 와 같은 글, 없으면 None)"""
    if not isinstance(cal, dict) or not cal or (cal.get("format") or 1) != 1:
        return None
    return "계량기 펌웨어가 옛 판(교정값 보고 형식 1)이라 원격 영점(명령 0A)을 모름 — 안 보냄. 펌웨어를 올려 형식 2 보고가 오면 보냄"


def _dev_cal(eui):
    data, _ = _load()
    dev = ((data or {}).get("devices") or {}).get(eui)
    return dev.get("cal") if isinstance(dev, dict) else None


def _write_cmd(path, w):
    os.makedirs(CMD_DIR, exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(w, f, ensure_ascii=False)
    os.replace(tmp, path)


@mcp.tool()
def set_cal(dev_eui: str, c_re_a: float | None = None, c_re_b: float | None = None, c_re_min: float | None = None,
            visc_upas: float | None = None, visc_s_k: float | None = None, molar_gmol: float | None = None,
            sdp_c_re_a: float | None = None, sdp_c_re_b: float | None = None, sdp_c_re_min: float | None = None,
            q_start_m3h: float | None = None, flow_src: float | None = None, zero_mode: float | None = None,
            reset_fields: list[str] | None = None,
            report: bool = False, reset: bool = False, cancel: bool = False, who: str = "", why: str = "") -> dict:
    """계량기 교정값을 바꿈 (12/17). 넣은 칸만 바뀜:
      c_re_a · c_re_b · c_re_min = HSC 센서의 C(Re) = a + b/Re 와 그 식을 쓰는 Re 최소 (a 0.5–1.2 또는 0 = 고정 C · b ±5000 · Re 최소 100–100000)
      visc_upas = 20 °C 점성 µPa·s (5–40) · visc_s_k = 서덜랜드 S K (20–600) · molar_gmol = 몰질량 g/mol (2–100)
      sdp_c_re_a · sdp_c_re_b · sdp_c_re_min = SDP810 센서의 같은 식 (a 0.5–1.2 또는 0 · b ±5000 · Re 최소 100–60000, 정수로 반올림돼 저장)
      q_start_m3h = 흐름 시작 문턱 m³/h (0–1.0, 0 = 끔, 0.0001 눈금) · flow_src = 유량에 쓸 센서 (0 두 센서 평균 · 1 HSC · 2 SDP810)
      zero_mode = 영점 방식 비트 0–15 (1 켤 때 영점 · 2 SDP810 따라가기 · 4 버튼 영점 · 8 원격 영점, 기본 15)
    (목 · 입구 지름은 여기서 못 바꿈.) 넣고 나서 HSC 식 · SDP810 식 각각 Re 최소와 큰 Re 에서 C 가 0.5–1.05 여야 함.
    flow_src · zero_mode 는 정수만 (소수면 {ok: false} — 도구 오류로 튀지 않게 인자 형은 수로 받음).
    reset_fields = 그 칸만 펌웨어 기본값으로 되돌릴 칸 이름들 (위 12칸 중 — 값을 넣는 칸과 겹치면 안 됨).
    report=True 면 지금 값만 알려 달라고 함 · reset=True 면 모두 펌웨어 기본값으로 (칸(reset_fields 포함) · report · reset 중 하나만).
    적어 두면 수신기가 그 계량기의 다음 LTE 보고 대답에 명령 05 를 실음(2분마다, 들어갈 때까지) — 서명되는 UDP 길로 온 보고의 대답에만
    (계량기는 HTTPS 로 온 05 를 버림). 칸이 6개를 넘으면 명령 둘(옛 칸 · 새 칸)로 나눠, 앞 것이 계량기 보고로 확인된 뒤 다음 것을 보냄.
    계량기가 교정값 보고(포트 4)로 같은 값을 알리면 들어간 것 (get_meter 의 cal · cal_done).
    새 칸(sdp_* · q_start_m3h · flow_src · zero_mode)은 12/17 펌웨어부터: 계량기의 마지막 교정값 보고가 형식 1(옛 펌웨어)이면 적어는 두되 안 보냄
    — 돌려주는 blocked 와 get_meter 의 cal_file_blocked · cal_want.blocked 에 까닭.
    cancel=True 면 아직 안 들어간 것을 지움. who = 누가 · why = 왜 바꾸는지 (글, 안 줘도 됨 — 64 · 200 글자까지): 바꿀 것 파일에 같이 적혀
    수신기가 교정 이력(get_cal_history)의 줄마다 옮겨 적음 (취소할 때 준 것은 안 남음 — 취소 줄에는 그 명령을 적을 때의 who · why).
    돌려줌: {ok, error?, want?, blocked?(안 나갈 까닭), parts?(명령 둘로 나뉠 때 명령마다 칸 이름)}"""
    eui = (dev_eui or "").strip().lower()
    if len(eui) != 16 or any(c not in "0123456789abcdef" for c in eui):
        return {"ok": False, "error": "DevEUI 는 16진 16글자"}
    path = os.path.join(CMD_DIR, eui + ".cal.json")
    if cancel:
        try:
            os.remove(path)
        except OSError:
            pass
        return {"ok": True, "want": None}
    args = (c_re_a, c_re_b, c_re_min, visc_upas, visc_s_k, molar_gmol, sdp_c_re_a, sdp_c_re_b, sdp_c_re_min, q_start_m3h, flow_src, zero_mode)
    given = {n: x for n, x in zip(CAL_SET, args) if x is not None}
    back = reset_fields if reset_fields is not None else []
    if not isinstance(back, (list, tuple)) or any(not isinstance(n, str) for n in back):
        return {"ok": False, "error": "reset_fields 는 칸 이름 목록"}
    for n in back:
        if n not in CAL_SET:
            return {"ok": False, "error": f"reset_fields: {n} 은 여기서 못 바꾸는 칸"}
        if n in given:
            return {"ok": False, "error": f"{n} 에 값도 넣고 기본값으로도 되돌릴 수는 없음"}
    given.update({n: None for n in back})
    if bool(given) + bool(report) + bool(reset) != 1:
        return {"ok": False, "error": "넣을 칸 · report · reset 중 하나만" if given or report or reset else "넣을 칸이 없음"}
    out = {}
    if report:
        w = {"report": True}
    elif reset:
        w = {"reset": True}
    else:
        cal = _dev_cal(eui)
        err = _cal_check(given, cal)
        if err:
            return {"ok": False, "error": err}
        w = {"fields": {n: None if given[n] is None else int(given[n]) if n in CAL_INT else float(given[n]) for n in CAL_NAMES_ALL if n in given}}
        blocked = _cal_blocked(w, cal)
        if blocked:
            out["blocked"] = blocked
        parts = _cal_split(w["fields"])
        if len(parts) > 1:
            out["parts"] = parts
    w["set_ms"] = int(time.time() * 1000)
    for k, t in (("who", _note_text(who, CAL_WHO_MAX)), ("why", _note_text(why, CAL_WHY_MAX))):
        if t:
            w[k] = t                                 # 준 것만 적음 (없는 옛 파일과 같은 모양)
    _write_cmd(path, w)
    return dict({"ok": True, "want": w}, **out)


def _zero_file(eui):
    try:
        with open(os.path.join(CMD_DIR, eui.lower() + ".zero.json"), encoding="utf-8") as f:
            w = json.load(f)
        return w if isinstance(w, dict) else None
    except (OSError, ValueError):
        return None


@mcp.tool()
def zero_now(dev_eui: str, cancel: bool = False, who: str = "", why: str = "") -> dict:
    """계량기에 원격 영점을 시킴 (12/17, 설정 명령 0A). 계량기는 최근 30초의 (HSC 원값 − SDP810)으로 'SDP810 기준 영점'을 해 봄 —
    30초 내내 흐름이 없고(|SDP810| ≤ 1 Pa) 값이 안 흔들리고(차이 최대−최소 < 3 Pa) 두 센서 차이 평균이 ±20 Pa 안이어야 잡음. 안 맞으면 아무것도 안 바꿈
    (SDP810 이 없는 판 · 영점 방식 zero_mode 의 원격 비트(8)가 꺼진 판은 늘 거절).
    적어 두면 수신기가 그 계량기의 다음 LTE 보고 대답(서명되는 UDP 길)에 명령 0A 를 실음 (2분마다 · 걸려 있는 교정 명령이 있으면 그것이 끝난 뒤).
    계량기가 이벤트 기록(종류 10)으로 결과를 알리면 끝 — 잡았든 거절됐든 한 번으로 끝 (거절이면 다시 불러야 함).
    결과는 get_meter 의 zero_done {done_ms, ok, result, result_name, old_pa, new_pa, method_name, sdp_pa, meas_pa, spread_pa}, 보내는 중은 zero_want,
    교정 이력(get_cal_history)에도 남음. 옛 펌웨어(마지막 교정값 보고가 형식 1)에는 안 보냄 — 돌려주는 blocked · zero_want.blocked 에 까닭.
    cancel=True 면 아직 결과가 안 온 것을 지움. who = 누가 · why = 왜 (글, 안 줘도 됨 — 64 · 200 글자까지, 이력에 옮겨 적힘).
    돌려줌: {ok, error?, want?, blocked?}"""
    eui = (dev_eui or "").strip().lower()
    if len(eui) != 16 or any(c not in "0123456789abcdef" for c in eui):
        return {"ok": False, "error": "DevEUI 는 16진 16글자"}
    path = os.path.join(CMD_DIR, eui + ".zero.json")
    if cancel:
        try:
            os.remove(path)
        except OSError:
            pass
        return {"ok": True, "want": None}
    w = {"set_ms": int(time.time() * 1000)}
    for k, t in (("who", _note_text(who, CAL_WHO_MAX)), ("why", _note_text(why, CAL_WHY_MAX))):
        if t:
            w[k] = t
    _write_cmd(path, w)
    blocked = _zero_blocked(_dev_cal(eui))
    return dict({"ok": True, "want": w}, **({"blocked": blocked} if blocked else {}))


# ── 기록 찾아보기 (12/18 유섭님: "로그 탐색도 전체 가능하게 … 찾기까지, 탭으로") ──
# 수신기가 남기는 기록 파일을 종류별로 읽어 줄 단위로 돌려줌 (읽기만 함). 파일은 아래 표에 적은 것만 — 이름을 밖에서 받지 않음.
# 터널 주소 · 토큰 · 키가 든 파일(tunnel.log · credentials · lte_token · udp_keys · cmd/)은 표에 없음. 줄마다 한 번 더 가림(_log_redact).
# 찾기 · 세기도 가린 뒤의 글로 함 — 가려진 글을 찾을 글로 한 글자씩 맞혀 보지 못하게 (12/18 검수).
LOG_KINDS = (
    # (종류, 이름, 꼴, 파일 이름 정규식 — 날짜가 있으면 묶음 1)
    ("min_lte", "1분 기록 (LTE)", "csv", r"^lte-(\d{4}-\d{2}-\d{2})\.csv$"),
    ("min_lora", "1분 기록 (LoRa)", "csv", r"^(\d{4}-\d{2}-\d{2})\.csv$"),
    ("events", "이벤트", "csv", r"^events-(\d{4}-\d{2}-\d{2})\.csv$"),
    ("live_lte", "빠른 보고 (LTE)", "csv", r"^live-lte-(\d{4}-\d{2}-\d{2})\.csv$"),
    ("live_lora", "빠른 보고 (LoRa)", "csv", r"^live-(\d{4}-\d{2}-\d{2})\.csv$"),
    ("timesync", "시계 맞춤", "csv", r"^timesync-(\d{4}-\d{2}-\d{2})(?:-c\d+)?\.csv$"),
    ("timefix", "시각 고침", "csv", r"^timefix-(\d{4}-\d{2}-\d{2})(?:-c\d+)?\.csv$"),
    ("lte_sum", "LTE 연결 요약", "csv", r"^lte-summary-(\d{4}-\d{2}-\d{2})(?:-c\d+)?\.csv$"),
    ("boot", "켜짐 이력", "jsonl", r"^boot-history\.jsonl$"),
    ("cal", "교정 · 영점 이력", "jsonl", r"^cal-history\.jsonl$"),
    ("rx", "수신기 로그", "text", r"^lora_rx\.out\.log$"),
    ("rxerr", "수신기 오류 로그", "text", r"^lora_rx\.err\.log$"),
)
LOG_LIMIT_MAX = 500          # 한 번에 돌려주는 줄 수 상한
LOG_FULL_LIMIT_MAX = 2000    # full(내려받기용 — 칸을 안 자름)일 때의 상한. 응답 크기 상한(LOG_RESP_MAX)은 그대로라 넘으면 truncated 로 끊김 → 이어서 받음
LOG_CELL_MAX = 160           # 칸 하나의 글자 수 상한 (넘으면 자르고 … 붙임)
LOG_TEXT_MAX = 600           # 글 줄 · jsonl '내용' 칸의 글자 수 상한
LOG_RESP_MAX = 300 * 1024    # 응답 글자 수 어림 상한 — 너무 크면 앱 다리를 못 넘음 (넘으면 거기서 끊고 truncated)
LOG_Q_MAX = 120
LOG_JSON_HEAD = ("time", "eui", "name", "kind")
LOG_JSON_COLS = LOG_JSON_HEAD + ("내용",)
LOG_TEXT_COLS = ("줄",)
_LOG_SECRET = r"[A-Za-z0-9_]*(?:token|key|password|passwd|secret|authorization)[A-Za-z0-9_]*"
_LOG_SECRET_COL = re.compile(r"(?i)token|key|password|passwd|secret|authorization|^host$")
_LOG_RED = (
    (re.compile(r"[A-Za-z][A-Za-z0-9+.\-]*://[^\s\"',;)]+"), "(주소 가림)"),                       # 주소 줄 (http://… · mqtt://… 등)
    (re.compile(r"/lte/[^\s\"',;)]+"), "/lte/…"),                                                  # LTE 받는 길의 토큰
    (re.compile(r"[A-Za-z0-9.\-]+\.(?:trycloudflare\.com|ply\.gg|playit\.gg|joinmc\.link)(?::\d+)?", re.I), "(주소 가림)"),
    (re.compile(r"(?i)\bBearer\s+[^\s\"',;]+"), "Bearer (가림)"),
    # 이름 = 값 꼴 (이름에 token · key · password · secret · authorization 이 들어가거나 낱말 host): 따옴표 · JSON 꼴 · 값이 목록 · 묶음인 것도.
    # 이미 가린 표시("(가림)" 등)로 시작하는 값은 다시 안 건드림
    (re.compile(r"(?i)([\"']?)(" + _LOG_SECRET + r"|(?<![A-Za-z0-9_])host)\1\s*[=:]\s*(?![\"']?\((?:가림|주소 가림|IP 가림|16진 가림)\))"
                r"(\[[^\]]*\]|\{[^}]*\}|\"[^\"]*\"|'[^']*'|[^\s,;\"'}]+)"), r"\2=(가림)"),
    (re.compile(r"/(?:Users|home)/[^/\s\"',;)]+"), "~"),                                           # 집 폴더 (사용자 이름)
    (re.compile(r"(?<![\d.])(?:\d{1,3}\.){3}\d{1,3}(?::\d+)?(?![\d.])"), "(IP 가림)"),
)
_LOG_HEX_LONG = re.compile(r"(?<![0-9A-Fa-f])[0-9A-Fa-f]{60,}(?![0-9A-Fa-f])")   # 글 로그 · jsonl: 보고 16진(60자 안쪽)보다 긴 16진 덩이 = 키일 수 있음
_LOG_HEX_CELL = re.compile(r"^[0-9A-Fa-f]{32,}$")                                 # CSV: hex 칸이 아닌데 통째로 긴 16진인 칸
# 가릴 것이 있을 수 있는 줄만 정규식을 돌림 (3만 줄 찾기가 4 s → 0.1 s 안쪽)
_LOG_TRIG = ("://", "/lte/", "trycloudflare", "ply.gg", "playit", "joinmc", "bearer", "token", "key", "password", "passwd", "secret",
             "authorization", "host", "/users/", "/home/")
_LOG_IPISH = re.compile(r"\d\.\d{1,3}\.\d{1,3}\.\d")


def _log_redact(t, hexrun=True):
    low = t.lower()
    if any(k in low for k in _LOG_TRIG) or _LOG_IPISH.search(t):
        for rx, to in _LOG_RED:
            t = rx.sub(to, t)
    if hexrun and len(t) >= 60:
        t = _LOG_HEX_LONG.sub("(16진 가림)", t)
    return t


def _log_files(kind):
    """그 종류의 파일들 [(날짜 또는 '', 경로, 이름)] — 새 것부터 (날짜 · 같은 날이면 고친 시각). 수신기 로그는 기록 폴더 바로 아래, 나머지는 lora/ 아래"""
    spec = next((k for k in LOG_KINDS if k[0] == kind), None) if isinstance(kind, str) else None
    if not spec:
        return None, []
    base = LOG_DIR if spec[2] == "text" else os.path.join(LOG_DIR, "lora")
    rx = re.compile(spec[3])
    root = os.path.realpath(base)
    out = []
    try:
        names = os.listdir(base)
    except OSError:
        names = []
    for n in names:
        m = rx.fullmatch(n)
        path = os.path.join(base, n)
        if m and os.path.isfile(path) and not os.path.islink(path) and os.path.dirname(os.path.realpath(path)) == root:
            try:
                mt = os.path.getmtime(path)
            except OSError:
                mt = 0
            out.append((m.group(1) if m.groups() else "", path, n, mt))
    out.sort(key=lambda x: (x[0], x[3], x[2]), reverse=True)   # 같은 날 파일이 둘(시계 맞춤의 -c13)이면 나중에 쓴 것이 새것
    return spec, [x[:3] for x in out]


def _log_mask_json(o):
    """JSON 값에서 비밀 꼴 이름의 칸을 '(가림)' 으로 (안쪽까지)"""
    if isinstance(o, dict):
        return {k: ("(가림)" if _LOG_SECRET_COL.search(str(k)) else _log_mask_json(v)) for k, v in o.items()}   # 빈 값도 가림 표시로 (아래 이름=값 규칙이 JSON 꼴을 깨지 않게)
    if isinstance(o, list):
        return [_log_mask_json(v) for v in o]
    return o


def _log_cut(t, n):
    return t if len(t) <= n else t[:n] + "…"


def _log_head(cells):
    """CSV 머리 칸 이름 — 빈 이름 · 겹친 이름은 번호를 붙여 서로 다르게"""
    out = []
    for i, h in enumerate(cells):
        h = _log_cut(_log_redact(h.strip()), 40) or "칸%d" % (i + 1)
        if re.fullmatch(r"\+\d+", h):
            h = "칸" + h            # '+1' 은 머리보다 긴 줄의 남는 칸 이름으로 씀
        base, n = h, 2
        while h in out:
            h, n = "%s_%d" % (base, n), n + 1
        out.append(h)
    return out


def _log_row_cells(head, sec, raw, cut):
    """CSV 한 줄 → {칸 이름: 가린 글}. sec = 비밀 꼴 이름의 칸 번호들"""
    try:
        cells = next(csv.reader([raw]))
    except (csv.Error, StopIteration):
        cells = [raw]
    row = {}
    for k2, c in enumerate(cells):
        h = head[k2] if k2 < len(head) else "+%d" % (k2 - len(head) + 1)
        row[h] = ("(가림)" if c and (k2 in sec or (h != "hex" and _LOG_HEX_CELL.match(c))) else cut(_log_redact(c, h != "hex"), LOG_CELL_MAX))
    return row


@mcp.tool(annotations=ToolAnnotations(readOnlyHint=True))
def get_logs(kind: str = "", date: str = "", q: str = "", dev_eui: str = "", offset: int = 0, limit: int = 200,
             newest_first: bool = True, full: bool = False) -> dict:
    """기록 찾아보기 (12/18) — 수신기가 이 맥에 남기는 기록 파일을 줄 단위로 읽어 줌. 읽기만 함.
    kind 를 비우면 종류 목록: {ok, kinds[{kind, label, form(csv · jsonl · text), dates[새 날짜부터], files, bytes}]}.
    kind: min_lte(1분 기록 LTE) · min_lora(1분 기록 LoRa) · events(이벤트) · live_lte · live_lora(빠른 보고) · timesync(시계 맞춤) ·
          timefix(시각 고침) · lte_sum(LTE 연결 요약) · boot(켜짐 이력) · cal(교정 · 영점 이력) · rx(수신기 로그) · rxerr(수신기 오류 로그)
    date: 'YYYY-MM-DD' = 그 날 파일만. 날짜별 파일이 아닌 종류는 jsonl 이면 줄에 그 날짜 글이 있는 것만, 글 로그(rx · rxerr)는 줄에 날짜가
          안 찍혀 있어 날짜를 안 봄. 비우면 모든 날짜.
    q:    찾을 글 — 빈칸으로 나눈 낱말이 모두 들어 있는 줄만 (대소문자 안 가림, 가린 뒤의 글에서 찾음). 비우면 전부.
    dev_eui: 그 기기(DevEUI 16글자) 줄만. 비우면 전부.
    offset · limit: 조건에 맞는 줄 가운데 offset 번째부터 limit 줄 (1–500). newest_first = True 면 새 줄부터.
    full: True = 내려받기용 (12/18 유섭님: "Raw 데이터 다운도") — 칸을 안 자르고 limit 을 2000 까지 받음. csv 는 칸 그대로, jsonl · 글 로그는 원래 줄을
          통째로 '줄' 한 칸에. 가림은 똑같이 함. 응답이 크면 truncated 로 끊기니 offset 을 받은 줄 수만큼 올려 이어서 부름.
    돌려줌: {ok, error?, kind, label, form, columns[], rows[[칸 글 …]], total(조건에 맞는 줄 수), offset, limit, truncated(응답이 커서 덜 줌),
             dates[], files(읽은 파일 수)}. columns 는 읽은 파일들의 머리 칸을 모은 것(쪽마다 같음) — 머리보다 칸이 많은 줄은 '+1' · '+2' … 칸에.
             칸이 길면 잘라 … 를 붙임. 주소 · 토큰 꼴의 글은 가려서 줌."""
    if kind is None:
        kind = ""
    if not isinstance(kind, str):
        return {"ok": False, "error": "모르는 종류: " + str(kind)[:40]}
    if not kind:
        kinds = []
        for k, label, form, _ in LOG_KINDS:
            _, fs = _log_files(k)
            size = 0
            for _, path, _n in fs:
                try:
                    size += os.path.getsize(path)
                except OSError:
                    pass
            kinds.append({"kind": k, "label": label, "form": form, "dates": sorted({d for d, _, _ in fs if d}, reverse=True),
                          "files": len(fs), "bytes": size})
        return {"ok": True, "kinds": kinds}
    spec, files = _log_files(kind)
    if not spec:
        return {"ok": False, "error": "모르는 종류: " + str(kind)[:40]}
    if not isinstance(date, str) or not isinstance(dev_eui, str):
        return {"ok": False, "error": "date · dev_eui 는 글"}
    date = date.strip()
    if date and not re.match(r"^\d{4}-\d{2}-\d{2}$", date):
        return {"ok": False, "error": "날짜는 YYYY-MM-DD"}
    eui = dev_eui.strip().lower()
    if eui and (len(eui) != 16 or any(c not in "0123456789abcdef" for c in eui)):
        return {"ok": False, "error": "DevEUI 는 16진 16글자"}
    for v in (offset, limit):
        if not isinstance(v, int) or isinstance(v, bool):
            return {"ok": False, "error": "offset · limit 는 정수"}
    if not isinstance(q, str) or len(q) > LOG_Q_MAX:
        return {"ok": False, "error": "찾을 글은 %d글자까지" % LOG_Q_MAX}
    full = full is True
    off, lim = max(0, offset), max(1, min(limit, LOG_FULL_LIMIT_MAX if full else LOG_LIMIT_MAX))
    cut = (lambda t, n: t) if full else _log_cut
    terms = [t for t in q.lower().split() if t]
    form = spec[2]
    all_dates = sorted({d for d, _, _ in files if d}, reverse=True)
    dated = bool(all_dates)
    if date and dated:
        files = [f for f in files if f[0] == date]
    if not newest_first:
        files = files[::-1]
    names = set()
    if eui and form == "text":          # 글 로그에는 DevEUI 대신 기기 이름이 찍힘 → 이름으로도 찾음
        data, _ = _load()
        devs = data.get("devices") if isinstance(data, dict) else None
        dv = devs.get(eui) if isinstance(devs, dict) else None
        nm = dv.get("name") if isinstance(dv, dict) else None
        names = {str(nm).lower()} if nm else set()
    columns = list(LOG_TEXT_COLS if form == "text" or (full and form == "jsonl") else LOG_JSON_COLS if form == "jsonl" else ())
    picked, total, size, truncated, nfiles = [], 0, 0, False, 0
    for _d, path, _n in files:
        try:
            with open(path, encoding="utf-8-sig", errors="replace", newline="") as f:
                lines = [ln[:-1] if ln.endswith("\r") else ln for ln in f.read().split("\n")]
        except OSError:
            continue
        nfiles += 1
        head = None
        if form == "csv":
            while lines and not lines[0].strip():
                lines = lines[1:]
            if not lines:
                continue
            try:
                head = _log_head(next(csv.reader([lines[0]])))
            except (csv.Error, StopIteration):
                head = ["줄"]
            try:
                raw_head = next(csv.reader([lines[0]]))
            except (csv.Error, StopIteration):
                raw_head = []
            sec = {k2 for k2, h in enumerate(raw_head) if _LOG_SECRET_COL.search(h.strip())}
            lines = lines[1:]
            extra, nh = 0, len(head)
            for ln2 in lines:
                if ln2.count(",") >= nh:        # 쉼표가 머리 칸 수 이상일 때만 제대로 셈
                    try:
                        extra = max(extra, len(next(csv.reader([ln2]))) - nh)
                    except (csv.Error, StopIteration):
                        pass
            for h in head + ["+%d" % (k2 + 1) for k2 in range(extra)]:
                if h not in columns:
                    columns.append(h)
        if newest_first:
            lines = lines[::-1]
        for raw in lines:
            if not raw.strip():
                continue
            obj = row = None
            if form == "jsonl":
                try:
                    obj = _log_mask_json(json.loads(raw))
                except ValueError:
                    obj = None
                ln = _log_redact(json.dumps(obj, ensure_ascii=False, separators=(",", ":")) if isinstance(obj, (dict, list)) else raw)
            elif form == "csv" and (terms or sec):
                row = _log_row_cells(head, sec, raw, lambda t, n: t)   # 찾을 글이 있으면 가린 칸들(자르기 전)로 찾음 — 가려진 칸의 값은 못 찾게
                ln = ",".join(row.values())
                if not full:
                    row = {h: _log_cut(v, LOG_CELL_MAX) for h, v in row.items()}
            else:
                ln = _log_redact(raw, form != "csv")
            low = ln.lower()
            if eui and eui not in low and not any(n in low for n in names):
                continue
            if date and not dated and form == "jsonl" and date not in ln:
                continue
            if terms and not all(t in low for t in terms):
                continue
            total += 1
            if total <= off or len(picked) >= lim or truncated:
                continue
            if form == "csv":
                if row is None:
                    row = _log_row_cells(head, sec, raw, cut)
            elif form == "jsonl" and full:
                row = {"줄": ln}
            elif form == "jsonl":
                if isinstance(obj, dict):
                    row = {k: _log_cut(_log_redact("" if obj.get(k) is None else str(obj.get(k))), LOG_CELL_MAX) for k in LOG_JSON_HEAD}
                    rest = {k: v for k, v in obj.items() if k not in LOG_JSON_HEAD and k not in ("ms", "text")}
                    txt = obj.get("text")
                    body = (str(txt) + " · " if txt not in (None, "") else "") + json.dumps(rest, ensure_ascii=False, separators=(",", ":"))
                    row["내용"] = _log_cut(_log_redact(body), LOG_TEXT_MAX)
                else:
                    row = {"내용": _log_cut(ln, LOG_TEXT_MAX)}
            else:
                row = {"줄": cut(ln, LOG_TEXT_MAX)}
            if not picked and sum(len(v) for v in row.values()) + 4 * len(row) > LOG_RESP_MAX:   # 한 줄이 상한보다 큼 → 잘라서라도 줌 (안 그러면 이어 받기가 거기서 못 나아감)
                row = {h: _log_cut(v, max(1, LOG_RESP_MAX // max(1, len(row)) - 8)) for h, v in row.items()}
            size += sum(len(v) for v in row.values()) + 4 * len(row)
            if size > LOG_RESP_MAX and picked:      # 쪽의 첫 줄은 늘 줌
                truncated = True
                continue
            for h in row:
                if h not in columns:
                    columns.append(h)
            picked.append(row)
    rows = [[r.get(h, "") for h in columns] for r in picked]
    return {"ok": True, "kind": kind, "label": spec[1], "form": form, "columns": columns, "rows": rows, "total": total, "offset": off,
            "limit": lim, "truncated": truncated, "dates": all_dates, "files": nfiles, "full": full}


if __name__ == "__main__":
    mcp.run()
