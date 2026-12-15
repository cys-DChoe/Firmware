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
    lora/events-YYYY-MM-DD.csv    이벤트 기록(포트 9, 12/1) — 두 길로 와도 처음 온 한 번만 (via 칸 = 처음 온 길)
  배터리 없음 의심 (12/2, 포트 9 종류 5 · 6): latest.json 기기 칸에 batt_missing(True · False) · batt_missing_ms(마지막으로 '의심' 기록을
    받은 시각) · batt_gone(자세한 것) — 아래 _batt_state 설명
  셀 문턱 (12/3, 포트 9 종류 7 · 설정 명령 09): 계량기가 알린 지금 값 = 기기 칸 batt_thr. 바꿀 값은 lora/cmd/<DevEUI>.json
    ({"off_mv", "on_mv", "lte_mv", "set_ms"}, 0 = 펌웨어 기본값 — 모니터 페이지 → meter_server.py set_batt_thr 가 씀)에 두면
    LTE 대답에 명령 줄 "C,09…" 를 2분마다 실음(갱신 명령 줄이 없을 때만). 계량기가 같은 값을 종류 7 로 알리면 파일을 지우고 끝.
    보내는 중인 것 = batt_thr_want (sent_n · sent_ms), 끝난 것 = batt_thr_done — 아래 _thr_* 설명

원격 갱신 (12/1, 형식은 ota_srv.py · 저장소 Core/Inc/ota.h): 이 파일 옆 ota 폴더 (BENCH_OTA_DIR 로 바꿀 수 있음)
    ota/<이름>.ota        tools/ota_pack.py 가 만든 갱신 파일
    ota/offer.json        {"<DevEUI 소문자>": "<ota 폴더 안 파일 이름>"} — 여기 적힌 기기에만 갱신을 알림. 고치면 바로 반영(다시 안 켜도 됨)
    ota/done.json         끝난 갱신 기록 (확정 · 되돌림 · 실패 3번 · 이미 그 판) — 끝나면 offer.json 에서 그 기기를 뺌
  LTE 로 보고가 온 기기에 올려 둔 갱신이 있으면 대답 본문에 명령 줄 "C,<hex>,<CRC>" 를 실음 (1분에 한 번, 받는 중이면 안 실음).
  계량기가 포트 7 로 줄을 달라고 하면 같은 대답 본문에 "F,…" 줄을 실어 줌. 올려 둔 갱신이 없는 기기엔 아무것도 안 보냄(LTE 데이터 아낌).

LTE UDP 길 (12/7, 패킷 형식 · 암호화 · 서명은 gm_udp.py · 저장소 Core/Inc/gmudp.h): 계량기가 HTTPS POST 대신 UDP 패킷으로 같은 줄을 보냄.
    UDP 포트(LORA_RX_UDP_PORT, 기본 8092, 0 = 끔)로 받아 서명을 확인하고 풀어 "<DevEUI>,<포트>,<16진>" 줄로 되돌린 뒤 handle_lte 에 그대로 넘김
    → 기록 · 받음 알림 · 명령 · 갱신 줄이 HTTPS 길과 똑같이 돎 (via 칸도 "lte"). 대답 줄은 다시 암호화 · 서명한 패킷으로 보낸 주소에 돌려줌.
    기기 키 = 이 파일 옆 udp_keys.json {"<DevEUI>": "<64 hex>"} (git 에 안 올림 — python3 gm_udp.py newkey <DevEUI> 가 만들고 secrets.h 에도 넣음).
    모르는 기기 · 머리 서명 · 서명이 틀린 패킷 · 순번 ctr 가 기기별 마지막 값 이하인 패킷(다시 보낸 옛 패킷)은 아무 대답 없이 버림. Cloudflare 터널은 UDP 를 못 실으므로 이 포트는
    공인 IP 로 직접 닿아야 함 (공유기 포트 넘기기 · 클라우드 서버) — HTTPS 길(/lte/<토큰>)은 그대로 같이 열려 있음.
    udp_ctr.json (키 파일 옆, 0600, 기기 하나에 한 줄): 기기별 마지막으로 받은 ctr — 수신기를 다시 켜도 옛 패킷을 다시 못 씀 (12/7 검수 막1).
      계량기 플래시를 지워 ctr 가 처음부터 다시 시작하면 '낡은 ctr' 로 버려짐 — 로그(1분에 한 번)에 계량기 ctr · 마지막 값이 찍힘.
      → python3 gm_udp.py setctr <DevEUI> <로그의 계량기 ctr − 1> --force (낮추는 것이라 --force). 손으로 줄을 지우지 않음 (2차 검수 S3:
      지우면 그 기기의 옛 패킷을 다시 받게 되고, 파일 전체가 한 덩어리였을 때는 파일이 통째로 비었음). 다시 안 켜도 다음 패킷에 반영.
      켤 때 파일이 없으면 빈 표 (모든 기기가 아무 ctr 나 받음 — 처음 켤 때를 위해) · 키는 있는데 파일이 없으면 켤 때 경고.
      켜져 있는 동안 파일이 깨지거나 없어지면 마지막으로 잘 읽은 메모리 표를 그대로 쓰고(로그) 다음 받은 패킷 때 그 표로 다시 씀.
      켤 때부터 깨져 있으면(메모리 표 없음) 고칠 때까지 UDP 패킷을 모두 버림 (로그 · udp_stat.json 의 ctr_err).
    대답 평문 = [상태 1 B][조각 수 1 B] + 줄들, 줄 차례 C → A → F (C · A 는 늘 조각 0). 형식은 gm_udp.py 머리 설명.
    막기 (12/7 3차 검수): 패킷 머리에 머리 서명 8 B (HMAC 한 번, gm_udp.head_ok) — 풀기(ChaCha20) 전에 값싸게 거름.
      차례: 머리 읽기 → 키(모르는 기기 버림) → ctr ≤ 마지막 버림 → 머리 서명 틀림 버림(bad_head, 풀지 않음) → 풀기 일 한도 → 풀고 서명 확인 → ctr 저장 → 처리.
      머리 서명이 맞고 ctr 가 새것인 패킷은 키를 가진 쪽(진짜 계량기)만 만들 수 있으므로 위조를 아무리 보내도 진짜 계량기는 안 밀림 —
      풀기 일 한도(초당 UDP_RATE 단위, 넉넉히)는 진짜 계량기들의 CPU 만 묶음. 2차 때의 IP 별 무시 · 최근 기기 몫은 없앰 (그것 자체가 악용될 수 있었음).
      길 가운데서 진짜 패킷을 가로채 몸만 바꿔 되풀어 보내는 것은 그 기기 ctr 하나에 한 번만 풀어 봄 (bad_again, 메모리만).
    lora/udp_stat.json: 받음 · 모르는 기기 · 머리 틀림 · 서명 틀림 · 겹침 · 낡은 ctr · 한도 넘음 · 틀린 기록 셈 (1분에 한 번 다시 씀).

환경변수: LORA_RX_PORT(8091) · LORA_RX_BIND(0.0.0.0) · LORA_RX_UDP_PORT(8092) · BENCH_LOG_DIR · BENCH_OTA_DIR
보고 풀기는 저장소 tools/report_decode.py 를 그대로 씀(deploy_mac.sh 가 이 파일 옆으로 복사). 갱신 쪽은 이 파일 옆 ota_srv.py.
외부 패키지 없이 파이썬 기본 모듈만 씀.
"""
import base64
import csv
import hmac
import secrets
import socket
import struct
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
import ota_srv  # noqa: E402
import gm_udp  # noqa: E402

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
MERGE_MIN_MS = 15 * 60 * 1000    # 원격 갱신 상태가 다른 길로 또 온 것을 가리는 창. 1분 보고는 창 없이 (순번, 보고 시각)으로 합침 (12/1 검수 c-2)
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
# 원격 갱신 (12/1): 올려 둔 파일은 토큰 파일과 같은 자리(이 파일 옆)의 ota 폴더. 맨 위 설명 참고
OTA_DIR = os.environ.get("BENCH_OTA_DIR", os.path.join(_HERE, "ota"))
OTA_REQ_MAX = 32                 # 한 번에 주는 줄 수 상한 (계량기는 16줄씩 달라고 함)
OTA_POST_MAX = 64                # POST 하나의 대답에 싣는 갱신 줄 상한
OTA_OFFER_GAP_MS = 60 * 1000     # 명령 줄 "C,…" 은 기기마다 이 간격으로 한 번만
# 셀 문턱 (12/3 유섭님 — 펌웨어 Core/Inc/app.h APP_CFG_BATT 와 같은 값 · 같은 범위 검사)
THR_DIR = os.path.join(LOG_DIR, "cmd")
THR_DEF = (3250, 3450, 3300)      # 멈춤 · 다시 보냄 · LTE 켜기 최소 mV (0 을 보내면 이 값)
THR_LO, THR_HI, THR_ON_HI, THR_GAP = 2900, 3600, 4100, 100
THR_GAP_MS = 120 * 1000           # 같은 기기에 명령 줄을 다시 싣는 간격 (계량기는 다음 1분에 종류 7 로 알림)
OTA_FETCH_MS = 60 * 1000         # 줄을 달라고 한 지 이만큼 안 지났으면 받는 중 → 명령 줄 안 보냄
OTA_HOLD_MS = 60 * 60 * 1000     # "받음 · 바꾸기 직전" · "새 판으로 켜짐" 을 들은 뒤 이만큼은 명령 줄을 쉼 (확정 · 되돌림을 기다림 — 확정은 켠 뒤 10분 + 보고 1번이라 넉넉히)
OTA_FAIL_MAX = 3                 # 같은 판에서 실패 보고가 이만큼 오면 그만 알림
OTA_DUP_MS = 30 * 1000           # 같은 길로 이 안에 똑같은 상태가 또 오면 다시 보낸 것으로 봄 (실패를 두 번 세지 않게)
OTA_LINE_MAX = 127               # 계량기 줄 칸 128 글자(끝 0 포함) — 이보다 긴 줄은 안 보냄
OTA_DONE_MAX = 500
# 12/1 보고 v3: 함체 안 온도 · 누적 실제 부피를 맨 끝에 붙임 (옛 칸 자리는 그대로 — 옛 파일과 같이 읽어도 됨)
CSV_HEAD = ["rx_time", "dev_eui", "name", "fcnt", "seq", "unix_s", "total_nm3", "flow_nm3h", "pg_pa", "dp_pa", "t_c",
            "patm_pa", "batt_mv", "flags", "flag_names", "sdp810_pa", "ds18b20_c", "dr", "rssi", "snr", "hex",
            "box_c", "total_m3"]

_lock = threading.Lock()
_lte_src = {}  # LTE 요청이 어디서 왔나: 바깥 IP → [처음 ms, 마지막 ms, 수, 나라] (터널이 붙이는 CF-Connecting-IP · CF-IPCountry) — 최근 LTE_SRC_MAX 개
_devices = {}  # dev_eui → {name, last, recent[], counts, cal, joined_ms, rx_total}
# ChirpStack 에 없는 기기(LTE 로만 보고)의 이름 (12/15) — ChirpStack deviceName 이 오면 그게 우선. 페이지 탭은 이름으로 고름(pcb3-3 → PCB3_3 탭)
LOCAL_NAMES = {"5f6d85a430cfc92a": "gasmeter-pcb3-3-01"}
_ota_offers = {"key": None, "map": {}}   # offer.json 을 읽어 둔 것 (key = 파일 시각 · 크기 — 바뀌면 다시 읽음)
_ota_files = {}   # 파일 이름 → (파일 시각 · 크기, 내용 또는 None, 꼬리를 푼 것)
_ota_dev = {}     # 기기 → {offer_ms, req_ms, hold: [판, ms], fails: {판: 수}, st: 마지막 상태 보고, say: {…}, pct10}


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
                    row.get("rssi"), row.get("snr"), row.get("hex"), row.get("box_c"), row.get("total_m3")])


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


# 이벤트 기록 (포트 9, 20 B, 12/1 유섭님): 조리 · 고갈 · 방출 · 누설이 끝날 때 하나. 풀기는 report_decode.decode_event.
# latest.json 의 기기마다 events = 최근 EVENTS_MAX 개 (시작 시각 순). 같은 기록(이벤트 순번 + 시작 시각)이 LoRa · LTE 로 또 오면
# 도착 시각만 보태고 한 번으로 셈. CSV 도 처음 온 한 번만.
EVENTS_MAX = 100
EVENT_HEAD = ["rx_time", "dev_eui", "name", "kind", "event_seq", "start", "end", "dur_s", "std_l", "act_l", "via", "hex"]


def _iso(unix_s):
    return time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(unix_s))


def _csv_event(ev, eui, name):
    """이벤트 기록 한 줄 → lora/events-YYYY-MM-DD.csv (날짜 = 받은 날, 시작 · 끝 = 맥 시간대)"""
    os.makedirs(LOG_DIR, exist_ok=True)
    path = os.path.join(LOG_DIR, "events-" + time.strftime("%Y-%m-%d", time.localtime(ev["rx_ms"] / 1000)) + ".csv")
    new = not os.path.exists(path)
    with open(path, "a", encoding="utf-8-sig" if new else "utf-8", newline="") as f:
        w = csv.writer(f)
        if new:
            w.writerow(EVENT_HEAD)
        t = time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(ev["rx_ms"] / 1000)) + ".%03d" % (ev["rx_ms"] % 1000)
        w.writerow([t, eui, name, ev["kind_name"], ev["event_seq"], _iso(ev["start_unix"]), _iso(ev["end_unix"]), ev["dur_s"],
                    ev["std_l"], ev["act_l"], ev["via"], ev["hex"]])


# 배터리 없음 의심 (12/2 유섭님 — 펌웨어 Core/Inc/app.h APP_BATT_GONE_*, 형식 report.h · tools/report_decode.py):
# 계량기가 이벤트 기록(포트 9) 종류 5 = 의심 중(의심이 선 때 + 풀릴 때까지 10분마다, 시작은 그대로 · 길이만 늘어남),
# 종류 6 = 풀림(배터리 돌아옴, 한 번)으로 알림. LoRa · LTE 어느 길로 와도 같음 (조리 · 누설 기록과 같은 길).
#   events 목록: 같은 의심(시작이 같은 종류 5)은 한 줄 — 되풀이가 오면 그 줄의 길이 · 끝 · 순번만 고침 (10분마다 줄이 늘어
#     조리 기록을 밀어내지 않게). 종류 6 은 따로 한 줄. CSV 에는 받은 기록마다 한 줄 (같은 기록이 다른 길로 또 온 것은 빼고).
#   '돌아옴' 기록을 놓쳤을 때: 의심 기록 없이 새 1분 보고가 BATT_STALE_REPORTS 개 이어지면 풀린 것으로 봄
#     (의심 중이면 보고 10개마다 하나씩 오므로 180개 = 18번을 다 놓칠 일은 없음. 보고가 안 오는 동안은 상태를 안 바꿈).
BATT_STALE_REPORTS = 180


def _evseq_d(a, b):
    """이벤트 순번 a − b (16비트, −32768 … 32767). 계량기는 순번을 저장해 다시 켜도 이어 감 (12/1)"""
    return (a - b + 0x8000) % 0x10000 - 0x8000


EVSEQ_RESET = 1000   # 이보다 크게 뒤로 가면 순번을 처음부터 다시 센 것(플래시 지움)으로 봄


def _batt_state(dev, dec, via, now_ms):
    """처음 받은 종류 5 · 6 기록 하나로 기기의 배터리 없음 의심 상태를 고침. 상태가 바뀌었으면 True. 잠금(_lock) 안에서 부름.
    latest.json 기기 칸:
      batt_missing     True = 의심 중 · False = 풀림 (이 기록을 한 번도 안 받은 기기 — 옛 펌웨어 · 늘 배터리가 있던 기기 — 는 칸이 없음)
      batt_missing_ms  마지막으로 '의심'(종류 5) 기록을 받은 시각 (맥 ms, 없으면 None)
      batt_gone        since_unix 의심이 선 때 · seen_unix 계량기가 마지막으로 '의심 중'이라 한 때 · dur_s 이어진 초 · n 받은 종류 5 수
                       · seen_ms · via(마지막 것이 온 길) · quiet_n(그 뒤 의심 기록 없이 온 새 1분 보고 수)
                       · cleared_ms · cleared_unix · cleared_by("event" = 돌아옴 기록 · "stale" = 의심 기록이 오래 안 옴) · last_unix
    늦게 온 옛 기록으로는 상태를 안 바꿈 — 차례는 이벤트 순번으로 봄(12/3 검수 15번: 배터리가 없으면 RTC 가 2000년부터 돌아
    시각으로는 차례를 못 가림 → 늦게 온 의심이 풀림을 3시간 되돌리던 것). 순번이 없는 옛 기록만 두 시각이 다 맞을 때 시각으로."""
    bg = dev.get("batt_gone")
    if not isinstance(bg, dict):
        bg = dev["batt_gone"] = {}
    t = dec["end_unix"]
    seq = dec.get("event_seq")
    last_seq = bg.get("last_seq")
    if isinstance(seq, int) and isinstance(last_seq, int):
        if -EVSEQ_RESET < _evseq_d(seq, last_seq) <= 0:
            return False
    else:
        last = bg.get("last_unix")
        if isinstance(last, int) and min(last, t) >= ACK_RTC_MIN and t < last:
            return False
    was = dev.get("batt_missing")
    bg.update(last_unix=t, quiet_n=0)
    if isinstance(seq, int):
        bg["last_seq"] = seq
    if dec["kind"] == report_decode.EV_BATT_GONE:
        if was is not True:
            bg["n"] = 0                                  # 새 의심
            for k in ("cleared_ms", "cleared_unix", "cleared_by"):
                bg.pop(k, None)
        bg.update(since_unix=dec["start_unix"], seen_unix=t, dur_s=dec["dur_s"], seen_ms=now_ms, via=via, n=int(bg.get("n") or 0) + 1)
        dev["batt_missing"] = True
        dev["batt_missing_ms"] = now_ms
        if was is not True and isinstance(dev.get("track"), dict):
            _track_event(dev["track"], now_ms, "batt_missing", "배터리 없음 의심 — 셀 전압이 분마다 크게 뜀 (J_BAT 확인)")
    else:
        bg.update(cleared_ms=now_ms, cleared_unix=t, cleared_by="event", dur_s=dec["dur_s"])
        bg.setdefault("since_unix", dec["start_unix"])
        dev["batt_missing"] = False
        dev.setdefault("batt_missing_ms", None)
        if was is not False and isinstance(dev.get("track"), dict):
            _track_event(dev["track"], now_ms, "batt_back", f"배터리 돌아옴 — 의심 {round(dec['dur_s'] / 60)}분")
    return was is not dev["batt_missing"]


def _batt_quiet(dev, now_ms):
    """새 1분 보고가 하나 올 때마다: 의심 중인데 의심 기록 없이 BATT_STALE_REPORTS 개째면 풀린 것으로 봄 ('돌아옴' 기록을 놓침)"""
    if dev.get("batt_missing") is not True:
        return
    bg = dev.get("batt_gone")
    if not isinstance(bg, dict):
        bg = dev["batt_gone"] = {}
    bg["quiet_n"] = int(bg.get("quiet_n") or 0) + 1
    if bg["quiet_n"] >= BATT_STALE_REPORTS:
        dev["batt_missing"] = False
        bg.update(cleared_ms=now_ms, cleared_by="stale")
        bg.pop("cleared_unix", None)
        _ota_log(f"배터리 없음 의심: {dev.get('name')} 의심 기록이 1분 보고 {BATT_STALE_REPORTS}개 동안 안 옴 — 풀린 것으로 봄")
        if isinstance(dev.get("track"), dict):
            _track_event(dev["track"], now_ms, "batt_back", "배터리 없음 의심 풀림 — 의심 기록이 오래 안 옴 ('돌아옴' 기록은 못 받음)")


def _batt_open_row(evs, dec):
    """dec(종류 5)가 이을 의심 줄: 사이에 '돌아옴'(종류 6)이 없는 종류 5 줄 가운데 순번이 가장 가까운 것. 없으면 None.
    순번이 EVSEQ_RESET 넘게 떨어진 줄(순번을 다시 센 기기의 옛 줄)은 안 봄 (12/3 검수 15번)."""
    q = dec["event_seq"]
    backs = [e["event_seq"] for e in evs if e.get("kind") == report_decode.EV_BATT_BACK and isinstance(e.get("event_seq"), int)
             and abs(_evseq_d(q, e["event_seq"])) < EVSEQ_RESET]
    best = None
    for e in evs:
        if e.get("kind") != report_decode.EV_BATT_GONE or not isinstance(e.get("event_seq"), int):
            continue
        d = _evseq_d(q, e["event_seq"])
        if abs(d) >= EVSEQ_RESET:
            continue
        lo, hi = (e["event_seq"], q) if d > 0 else (q, e["event_seq"])
        if any(_evseq_d(x, lo) > 0 and _evseq_d(hi, x) > 0 for x in backs):
            continue                                     # 사이에 '돌아옴' — 다른 의심
        if best is None or abs(d) < abs(_evseq_d(q, best["event_seq"])):
            best = e
    return best


def _event_up(dev, eui, name, raw, via, now_ms):
    """포트 9 올림 하나. 화면 로그 글 또는 None (같은 기록이 또 옴). 잠금(_lock) 안에서 부름.
    형식이 틀려도 예외를 안 냄 — LTE 로 같이 온 다른 줄(1분 보고)은 그대로 받게. 버린 글은 돌려주고,
    LTE 로 온 것은 여기서 찍음 (LTE 쪽은 돌려준 글을 안 찍음)."""
    try:
        dec = report_decode.decode_event(raw)
    except ValueError as e:
        what = f"{name} 이벤트 기록 버림 ({raw.hex()[:48]}) — {e}"
        if via == "lte":
            print(time.strftime("%H:%M:%S"), what, flush=True)
        return what
    evs = dev.get("events")
    if not isinstance(evs, list):
        evs = dev["events"] = []
    for old in evs:
        if old.get("event_seq") == dec["event_seq"] and old.get("start_unix") == dec["start_unix"]:
            old[via + "_ms"] = old.get(via + "_ms") or now_ms   # 다른 길로 또 옴 (또는 다시 보냄) — 처음 도착 시각만 둠
            return None
    batt = dec["kind"] in (report_decode.EV_BATT_GONE, report_decode.EV_BATT_BACK)   # 배터리 없음 의심 · 돌아옴 (12/2)
    if dec["kind"] == report_decode.EV_BATT_GONE:
        old = _batt_open_row(evs, dec)
        if old is not None:
            # 같은 의심의 되풀이(10분마다): 새 줄을 안 만들고 그 줄의 길이 · 끝 · 순번만 고침. 늦게 온 앞 것(순번이 앞)은 버림.
            # 같은 의심 = 사이에 '돌아옴'(종류 6)이 없는 종류 5 — 시작 시각이 달라도(시계를 맞추며 옮겨짐) 이음 (12/3 검수 15번)
            if _evseq_d(dec["event_seq"], old.get("event_seq") or 0) <= 0:
                return None
            old.update(dec, hex=raw.hex(), seen_ms=now_ms, repeats=int(old.get("repeats") or 0) + 1)
            old[via + "_ms"] = old.get(via + "_ms") or now_ms
            evs.sort(key=lambda e: (e.get("start_unix") or 0, e.get("event_seq") or 0))
            _csv_event(dict(old, rx_ms=now_ms, via=via), eui, name)
            _batt_state(dev, dec, via, now_ms)
            return None                # 10분마다라 화면 로그는 안 찍음 (None 이어도 부른 쪽이 latest.json 은 씀)
    ev = dict(dec, rx_ms=now_ms, via=via, hex=raw.hex(), **{via + "_ms": now_ms})
    evs.append(ev)
    while len(evs) > EVENTS_MAX:
        # 가장 먼저 받은 것을 뺌 — 시작 시각 순으로 자르면 시계가 안 맞은(2000년) 새 기록이 바로 밀려났음 (12/3 검수 작은 것 6번)
        evs.remove(min(evs, key=lambda e: e.get("rx_ms") or 0))
    evs.sort(key=lambda e: (e.get("start_unix") or 0, e.get("event_seq") or 0))
    _csv_event(ev, eui, name)
    if dec["kind"] == report_decode.EV_BATT_THR:
        done = _thr_seen(dev, eui, dec, via, now_ms)
        t = dec["thr"]
        what = (f"{name} 셀 문턱 멈춤 {t['off_mv']} · 다시 {t['on_mv']} · LTE {t['lte_mv']} mV"
                f"{' — 페이지에서 보낸 값 들어감' if done else ''} ({'LTE' if via == 'lte' else 'LoRa'})")
        if via == "lte":
            print(time.strftime("%H:%M:%S"), what, flush=True)
        return what
    if batt:
        _batt_state(dev, dec, via, now_ms)
        what = f"{name} 이벤트 #{dec['event_seq']} {dec['kind_name']} · {dec['dur_s']} s ({'LTE' if via == 'lte' else 'LoRa'})"
        if via == "lte":
            print(time.strftime("%H:%M:%S"), what, flush=True)   # LTE 쪽은 돌려준 글을 안 찍음 — 드문 일이라 여기서 한 줄
        return what
    vol = "넘침" if dec["std_l"] is None else f"{dec['std_l']:.1f} NL"
    return f"{name} 이벤트 #{dec['event_seq']} {dec['kind_name']} · {dec['dur_s']} s · {vol} ({'LTE' if via == 'lte' else 'LoRa'})"


def thr_valid(off, on, lte):
    """펌웨어 thr_ok 와 같음: 0 = 기본값, 넣은 칸은 범위 안, 실제 값으로 다시 ≥ 멈춤 + 100"""
    v = (off, on, lte)
    if not all(isinstance(x, int) and 0 <= x <= 0xFFFF for x in v):
        return False
    if (off and not THR_LO <= off <= THR_HI) or (on and not THR_LO + THR_GAP <= on <= THR_ON_HI) or (lte and not THR_LO <= lte <= THR_HI):
        return False
    eff = [x or d for x, d in zip(v, THR_DEF)]
    return eff[1] >= eff[0] + THR_GAP


def thr_cmd(off, on, lte):
    """설정 명령 09 바이트: 09 멈춤2 다시2 LTE2 (큰 쪽 먼저)"""
    return struct.pack(">BHHH", 9, off, on, lte)


def _thr_path(eui):
    return os.path.join(THR_DIR, eui.lower() + ".json")


def _thr_want(eui):
    """lora/cmd/<eui>.json 의 바꿀 값 (형식 · 범위가 틀리면 None)"""
    try:
        with open(_thr_path(eui), encoding="utf-8") as f:
            w = json.load(f)
    except (OSError, ValueError):
        return None
    if not isinstance(w, dict):
        return None
    off, on, lte = w.get("off_mv"), w.get("on_mv"), w.get("lte_mv")
    if not thr_valid(off, on, lte):
        return None
    return {"off_mv": off, "on_mv": on, "lte_mv": lte, "set_ms": w.get("set_ms")}


def _thr_line(eui, now_ms):
    """LTE 대답에 실을 셀 문턱 명령 줄 "C,09…,<CRC>" (없거나 아직 다시 보낼 때가 아니면 None). 잠금(_lock) 안에서 부름."""
    dev = _devices.get(eui)
    if dev is None:
        return None
    w = _thr_want(eui)
    old = dev.get("batt_thr_want") if isinstance(dev.get("batt_thr_want"), dict) else {}
    if w is None:
        if old:
            dev["batt_thr_want"] = None          # 파일을 지움 (페이지에서 취소)
        return None
    same = all(old.get(k) == w[k] for k in ("off_mv", "on_mv", "lte_mv", "set_ms"))
    st = dict(w, sent_n=old.get("sent_n", 0) if same else 0, sent_ms=old.get("sent_ms") if same else None)
    dev["batt_thr_want"] = st
    if st["sent_ms"] is not None and 0 <= now_ms - st["sent_ms"] < THR_GAP_MS:
        return None
    st["sent_ms"] = now_ms
    st["sent_n"] += 1
    c = thr_cmd(w["off_mv"], w["on_mv"], w["lte_mv"])
    print(time.strftime("%H:%M:%S"), f"셀 문턱: {dev.get('name') or eui} 에 보냄 ({st['sent_n']}번째) — {c.hex()}", flush=True)
    return "C,%s,%04X" % (c.hex().upper(), ota_srv.crc16(c))


def _thr_seen(dev, eui, dec, via, now_ms):
    """종류 7 하나: 기기 칸 batt_thr 를 고치고, 보내던 값과 같으면 파일을 지우고 True. 잠금(_lock) 안에서 부름.
    늦게 온 옛 알림(이벤트 순번이 앞)은 batt_thr 를 안 고침."""
    t = dec["thr"]
    cur = dev.get("batt_thr") if isinstance(dev.get("batt_thr"), dict) else None
    if cur and isinstance(cur.get("event_seq"), int) and -EVSEQ_RESET < _evseq_d(dec["event_seq"], cur["event_seq"]) <= 0:
        return False
    dev["batt_thr"] = dict(t, event_seq=dec["event_seq"], unix=dec["start_unix"], rx_ms=now_ms, via=via)
    w = _thr_want(eui)
    if w is None:
        return False
    for k, key in enumerate(("off_mv", "on_mv", "lte_mv")):
        if (w[key] == 0 and t["set"][k]) or (w[key] != 0 and (not t["set"][k] or t[key] != w[key])):
            return False
    try:
        os.remove(_thr_path(eui))
    except OSError:
        pass
    sent = dev.get("batt_thr_want") if isinstance(dev.get("batt_thr_want"), dict) else {}
    dev["batt_thr_done"] = dict(w, done_ms=now_ms, sent_n=sent.get("sent_n"))
    dev["batt_thr_want"] = None
    return True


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


def _min_same(rows, dec):
    """같은 1분 보고 기록(순번 + 보고 시각)이 recent 에 있으면 그 줄 (12/1 검수 c-2).
    바이트로는 안 봄 — LoRa 다시 보냄은 RESENT 비트로 바이트가 다르고, 매시간 LTE 묶음은 1시간 전 보고를 또 실음 (창도 없음)"""
    for r in reversed(rows):
        if r.get("port") == 1 and r.get("seq") == dec["seq"] and r.get("unix_s") == dec["unix_s"]:
            return r
    return None


def _min_newer(dec, last, reset=False):
    """dec 가 last 보다 새 1분 보고인가 (c-2: 늦게 온 옛 보고로 last 를 덮지 않게). 두 시각이 다 맞으면 시각으로,
    아니면 16비트 순번 차로. 순번 다시 셈(reset)이면 새것."""
    if reset or not isinstance(last, dict) or not isinstance(last.get("seq"), int):
        return True
    ta, tb = dec.get("unix_s"), last.get("unix_s")
    if isinstance(ta, int) and isinstance(tb, int) and min(ta, tb) >= ACK_RTC_MIN and ta != tb:
        return ta > tb
    return (dec["seq"] - last["seq"] + 0x8000) % 0x10000 - 0x8000 > 0


def _track_event(tr, ms, kind, text):
    ev = tr.setdefault("events", [])
    ev.append({"ms": ms, "kind": kind, "text": text})
    del ev[:-TRACK_EVENTS_MAX]


def _track(dev, via, now_ms, port, dec=None, fresh=True, newest=True):
    """장시간 시험 기록. via = lora · lte, dec = 풀어 낸 보고(있으면 셀 전압 · 표시를 씀).
    fresh = 처음 받은 기록 (아니면 BOOT 등 사건을 다시 안 냄), newest = 가장 새 보고 (아니면 셀 · 표시를 옛 값으로 안 되돌림) — 12/1 검수 c-2.
    길의 도착(처음/마지막 · 수)은 같은 기록이 또 와도 셈 — 그 길이 살아 있다는 뜻"""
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
    mv = (dec or {}).get("batt_mv") if newest else None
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
        if key == "lte":
            _track_burst(p, now_ms)
        p["last_ms"] = now_ms
        p["n"] = int(p.get("n") or 0) + 1
        if mv is not None:
            p["mv"] = mv
            p["mv_ms"] = now_ms
    if port == 1 and dec and fresh:
        names = set(dec.get("flag_names") or [])
        old = set(tr.get("flags") or [])
        for f, text in (("BOOT", "MCU 다시 켜짐 (BOOT)"), ("BATT_WARN", "셀 낮음 표시 (BATT_WARN)"), ("BATT_QUALITY", "셀 매우 낮음 표시 (BATT_QUALITY)")):
            if f != "BOOT" and not newest:
                continue   # 늦게 온 옛 보고 — 셀 표시가 바뀐 것으로 안 봄
            if f in names and (f == "BOOT" or f not in old):
                ev = tr.get("events") or []
                if f == "BOOT" and any(e.get("kind") == "boot" and now_ms - e.get("ms", 0) < 120000 for e in ev[-5:]):
                    continue   # 같은 보고가 다른 길로 한 번 더 옴
                _track_event(tr, now_ms, f.lower(), text)
        if newest:
            tr["flags"] = sorted(names)
        if mv is not None:
            b = tr.setdefault("batt", [])
            if not b or now_ms - b[-1][0] >= TRACK_BATT_MS:
                b.append([now_ms, mv])
                del b[:-TRACK_BATT_MAX]


TRACK_BURST_MS = 5 * 60 * 1000    # LTE 도착이 이보다 벌어지면 새 묶음 (12/1 검수 c 참고: 페이지 묶음 판정)
TRACK_BURST_N = 9                 # 묶음 [시작, 끝] 을 이만큼 둠 → 간격 8개의 가운데 값
TRACK_HOURLY_MS = 30 * 60 * 1000  # 묶음 간격 가운데 값이 이보다 길고
TRACK_BURST_LEN_MS = 10 * 60 * 1000   # 묶음 길이 가운데 값이 이보다 짧으면 'LTE 는 시간 묶음으로 옴' (묶음 최대 8분, 켜 둔 빌드는 몇 시간짜리 한 덩어리)


def _track_burst(p, now_ms):
    """LTE 길: 묶음(5분 안에 붙어 온 도착)의 [시작, 끝] 을 모아 간격 가운데 값 burst_gap_ms · hourly 를 둠.
    페이지가 '다음 묶음 기다림'(70분)을 이것으로 판단 — 시간당 LTE 가 1–2줄뿐이어도 맞게. _track 이 last_ms 를 고치기 전에 부름"""
    b = p.get("bursts")
    if not isinstance(b, list):
        b = p["bursts"] = []
    if b and p.get("last_ms") and now_ms - p["last_ms"] <= TRACK_BURST_MS:
        b[-1][1] = now_ms
        return
    b.append([now_ms, now_ms])
    del b[:-TRACK_BURST_N]
    gaps = sorted(y[0] - x[0] for x, y in zip(b, b[1:]))
    lens = sorted(x[1] - x[0] for x in b[:-1])        # 끝난 묶음만
    p["burst_gap_ms"] = gaps[len(gaps) // 2] if gaps else None
    p["hourly"] = len(gaps) >= 2 and p["burst_gap_ms"] >= TRACK_HOURLY_MS and lens[len(lens) // 2] <= TRACK_BURST_LEN_MS


def _ota_log(*a):
    print(time.strftime("%H:%M:%S"), *a, flush=True)


def _ota_say(st, key, now_ms, *a):
    """되풀이되는 일은 1분에 한 줄만 찍음"""
    say = st.setdefault("say", {})
    if not 0 <= now_ms - say.get(key, -OTA_OFFER_GAP_MS) < OTA_OFFER_GAP_MS:
        say[key] = now_ms
        _ota_log(*a)


def _ota_stat(path):
    try:
        s = os.stat(path)
        return (s.st_mtime_ns, s.st_size)
    except OSError:
        return None


def _ota_write_json(path, obj):
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(obj, f, ensure_ascii=False, indent=1)
        f.write("\n")
    os.replace(tmp, path)


def _ota_offer(eui):
    """이 기기에 올려 둔 갱신: (파일 이름, 내용, 꼬리를 푼 것) 또는 None.
    offer.json 은 바뀌었을 때만 다시 읽고, 파일 내용은 (이름 · 파일 시각)으로 기억해 둠. 잠금(_lock)을 잡고 부를 것."""
    path = os.path.join(OTA_DIR, "offer.json")
    key = _ota_stat(path)
    if key != _ota_offers["key"]:
        m = {}
        if key is not None:
            try:
                with open(path, encoding="utf-8") as f:
                    d = json.load(f)
                if not isinstance(d, dict):
                    raise ValueError("JSON 객체가 아님")
                m = {str(k).lower(): v for k, v in d.items()}
            except (OSError, ValueError) as e:
                _ota_log("갱신: offer.json 을 못 읽음 —", e)
        _ota_offers.update(key=key, map=m)
        for k in [k for k in _ota_files if k not in m.values()]:
            del _ota_files[k]
    name = _ota_offers["map"].get(eui)
    if name is None:
        return None
    if not isinstance(name, str) or name in ("", ".", "..") or "/" in name or "\\" in name or os.sep in name:
        _ota_say(_ota_dev.setdefault(eui, {}), "name", int(time.time() * 1000), "갱신: offer.json 의 파일 이름이 이상함 (폴더 표시는 안 됨) —", eui)
        return None
    fpath = os.path.join(OTA_DIR, name)
    fkey = _ota_stat(fpath)
    c = _ota_files.get(name)
    if c is None or c[0] != fkey:
        data = inf = None
        try:
            with open(fpath, "rb") as f:
                data = f.read(ota_srv.MAX_SIZE + 1)
            if len(data) > ota_srv.MAX_SIZE:
                raise ValueError("너무 큼")
            inf = ota_srv.info(data)
        except (OSError, ValueError) as e:
            data = None
            _ota_log("갱신: 파일을 못 씀", name, "—", e)
        c = _ota_files[name] = (fkey, data, inf)
        if data is not None:
            _ota_log(f"갱신: 올려 둔 파일 {name} · 판 {inf['ver']:08X} · 보드 {inf['board']} · {inf['size']} B · {inf['lines']}줄")
    if c[1] is None:
        return None
    return name, c[1], c[2]


def _ota_end(eui, name, inf, result, dec, now_ms):
    """그만 알림: offer.json 에서 이 기기를 빼고 done.json 에 한 줄 보탬. result = confirmed · rolled_back · failed · already"""
    path = os.path.join(OTA_DIR, "offer.json")
    try:
        with open(path, encoding="utf-8") as f:
            d = json.load(f)
        if not isinstance(d, dict):
            raise ValueError("JSON 객체가 아님")
        for k in [k for k in d if str(k).lower() == eui]:
            del d[k]
        _ota_write_json(path, d)
        _ota_offers["key"] = None      # 다음에 다시 읽음
    except (OSError, ValueError) as e:
        _ota_log("갱신: offer.json 을 못 고침 (이 프로그램이 켜져 있는 동안 · offer.json 이 바뀔 때까지는 안 알림) —", e)
    _ota_offers["map"].pop(eui, None)
    done_path = os.path.join(OTA_DIR, "done.json")
    done = []
    try:
        with open(done_path, encoding="utf-8") as f:
            done = json.load(f)
        if not isinstance(done, list):
            done = []
    except (OSError, ValueError):
        pass
    done.append({"eui": eui, "file": name, "ver": "%08X" % inf["ver"], "board": inf["board"], "result": result,
                 "ms": now_ms, "time": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(now_ms / 1000)),
                 "state": dec.get("state"), "err": dec.get("err"), "pct": dec.get("pct"), "run_ver": "%08X" % dec.get("run_ver", 0)})
    del done[:-OTA_DONE_MAX]
    try:
        _ota_write_json(done_path, done)
    except OSError as e:
        _ota_log("갱신: done.json 을 못 씀 —", e)
    st = _ota_dev.get(eui) or {}
    for k in ("offer_ms", "req_ms", "hold", "fails", "pct10"):   # 마지막 상태(st)는 둠 — 같은 상태가 다른 길로 또 올 때 가려내려고
        st.pop(k, None)
    text = {"confirmed": "새 판 확정", "rolled_back": "옛 판으로 되돌림", "failed": f"실패 {OTA_FAIL_MAX}번", "already": "이미 그 판으로 돌고 있음"}[result]
    _ota_log(f"갱신: {eui} · {name} 그만 알림 — {text}")


def _ota_up(dev, eui, name, raw, via, now_ms, replies):
    """포트 7 (원격 갱신) 올림 하나. latest.json 에 남길 것이 있으면 True. 형식이 틀리면 ValueError. 잠금(_lock) 안에서 부름.
    줄 달라(LTE 만): 올려 둔 파일의 판과 같으면 replies 에 "F,…" 줄을 보탬. 상태: 기기의 ota 칸 · 추적 사건에 남기고, 끝났으면 그만 알림."""
    dec = ota_srv.decode_up(raw)
    off = _ota_offer(eui)
    st = _ota_dev.setdefault(eui, {})
    if dec["type"] == "req":
        if via != "lte" or replies is None:
            _ota_say(st, "lora_req", now_ms, f"갱신: {name} 줄 달라는 보고가 LTE 가 아닌 길로 옴 — 무시")
            return False
        st["req_ms"] = now_ms              # 받는 중 → 명령 줄을 쉼
        if off is None:
            _ota_say(st, "no_offer", now_ms, f"갱신: {name} 가 판 {dec['ver']:08X} 줄을 달라는데 올려 둔 파일이 없음 — 안 줌")
            return False
        fname, data, inf = off
        if inf["ver"] != dec["ver"]:
            _ota_say(st, "ver", now_ms, f"갱신: {name} 가 달라는 판 {dec['ver']:08X} 이 올려 둔 판 {inf['ver']:08X} 과 다름 — 안 줌")
            return False
        room = OTA_POST_MAX - sum(1 for r in replies if r.startswith("F,"))
        got = ota_srv.lines(data, dec["idx"], min(dec["n"], OTA_REQ_MAX, max(room, 0)))
        # 16진은 소문자로: 대답이 1500 B 씩 끊겨 읽힐 때 줄 꼬리 "C,<CRC>" 가 명령 줄처럼 보이는 일을 없앰 (계량기는 대소문자 다 받음)
        replies.extend("F," + r[2:].lower() for r in got)
        dev["ota_req"] = {"ver": dec["ver"], "idx": dec["idx"], "n": len(got), "lines": inf["lines"], "rx_ms": now_ms}
        p10 = min(dec["idx"] * 10 // max(inf["lines"], 1), 10)
        if st.get("pct10") != (inf["ver"], p10):
            st["pct10"] = (inf["ver"], p10)
            _ota_log(f"갱신: {name} 받는 중 · 판 {inf['ver']:08X} · 줄 {dec['idx']}/{inf['lines']}")
        return False
    hx = raw.hex()
    last = st.get("st")
    if last and last["hex"] == hx and (0 <= now_ms - last[via + "_ms"] < OTA_DUP_MS if last.get(via + "_ms") is not None
                                        else 0 <= now_ms - last["ms"] < MERGE_MIN_MS):
        last[via + "_ms"] = now_ms         # 같은 상태가 다른 길로 한 번 더 옴 (또는 다시 보냄) — 도착 시각만 적음
        if isinstance(dev.get("ota"), dict) and dev["ota"].get("hex") == hx:
            dev["ota"][via + "_ms"] = now_ms
        return True
    st["st"] = {"hex": hx, "ms": now_ms, via + "_ms": now_ms}
    dev["ota"] = dict(dec, rx_ms=now_ms, via=via, hex=hx, **{via + "_ms": now_ms})
    text = f"{dec['state_name']} · 판 {dec['ver']:08X}" + (f" · 오류: {dec['err_name']}" if dec["err"] or dec["state"] == 5 else "") + \
           f" · {dec['pct']} % · 지금 판 {dec['run_ver']:08X}"
    _ota_log(f"갱신: {name} 상태({'LTE' if via == 'lte' else 'LoRa'}) — {text}")
    if isinstance(dev.get("track"), dict):
        _track_event(dev["track"], now_ms, "ota", "갱신: " + text)
    if off is not None:
        fname, data, inf = off
        ver = inf["ver"]
        if dec["state"] == 7 and dec["run_ver"] == ver:
            _ota_end(eui, fname, inf, "confirmed", dec, now_ms)
        elif dec["state"] == 8:
            _ota_end(eui, fname, inf, "rolled_back", dec, now_ms)
        elif dec["state"] == 5 and dec["ver"] == ver:
            if dec["err"] == 3 and dec["run_ver"] == ver:      # 지금 판과 같음 → 더 알릴 것 없음
                _ota_end(eui, fname, inf, "already", dec, now_ms)
            elif dec["err"] == 12:                              # 방금 되돌린 판 (계량기가 거절) → 다시 알려 봐야 같음 (12/1 검수 c-9)
                _ota_end(eui, fname, inf, "rolled_back", dec, now_ms)
            else:
                fails = st.setdefault("fails", {})
                fails[ver] = fails.get(ver, 0) + 1
                _ota_log(f"갱신: {name} 판 {ver:08X} 실패 {fails[ver]}/{OTA_FAIL_MAX}")
                if fails[ver] >= OTA_FAIL_MAX:
                    _ota_end(eui, fname, inf, "failed", dec, now_ms)
        elif dec["state"] in (4, 6) and ver in (dec["ver"], dec["run_ver"]):
            st["hold"] = [ver, now_ms]     # 곧 다시 켜지거나 지켜보는 중 → 확정 · 되돌림을 기다림
        elif dec["state"] in (1, 2, 3) and dec["ver"] == ver:
            st["req_ms"] = now_ms          # 지우는 중 · 받는 중 · 검사 중 → 받는 중으로 침
    return True


def _ota_offer_line(eui, now_ms):
    """LTE 로 보고가 온 기기에 올려 둔 갱신이 있으면 명령 줄 "C,<hex>,<CRC>" 하나. 1분에 한 번만 · 받는 중이면 안 보냄. 잠금(_lock) 안에서 부름."""
    off = _ota_offer(eui)
    if off is None:
        return None
    fname, data, inf = off
    st = _ota_dev.setdefault(eui, {})
    if 0 <= now_ms - st.get("req_ms", -OTA_FETCH_MS) < OTA_FETCH_MS or 0 <= now_ms - st.get("offer_ms", -OTA_OFFER_GAP_MS) < OTA_OFFER_GAP_MS:
        return None
    hold = st.get("hold")
    if hold and hold[0] == inf["ver"] and 0 <= now_ms - hold[1] < OTA_HOLD_MS:
        return None
    st["offer_ms"] = now_ms
    _ota_log(f"갱신: {eui} 에 알림 — {fname} · 판 {inf['ver']:08X} · {inf['size']} B")
    return ota_srv.offer_line(inf["ver"], inf["size"], inf["board"])


# ── 받은 순번 알림 (ack, 12/1 유섭님) ──
# 1분 보고(포트 1) 순번(16비트, 한 바퀴 돎)을 기기마다 두 길(LoRa · LTE) 합쳐 셈 → S 를 계량기에 알림.
#   S = 7일 창 안에서 가장 오래된 순번부터 빠짐없이 이어 받은 가장 큰 순번.
#   - 받은 순번은 이어진 덩어리 runs = [[처음, 끝, 처음 시각, 끝 시각], …] 로 둠 (순번은 한 바퀴 넘어도 계속 커지게 편 값, 시각 = 보고 안 RTC 초).
#   - 빠진 순번은 바로 뒤에 받은 순번의 시각에 만들어진 것으로 침(가장 늦은 경우) → 그 시각이 7일 창을 벗어나야 건너뜀.
#     그래서 계량기가 아직 다시 보낼 수 있는 순번을 '받음'으로 알리는 일은 없음. 빈 칸 하나 = 그 뒤 덩어리는 7일 동안 S 에 안 들어감.
#   - 처음 보는 기기(또는 순번을 다시 센 기기)는 처음 받은 순번부터 셈. 이 기능 전부터 받던 기기는 recent 의 1분 보고로 채우고 시작.
#   - 계량기가 다시 켜져도 순번은 이어짐(app.c 가 링에서 되살림). 순번이 뒤로 갔는데 시각은 새것이거나, 지난 시간으로는 못 갈 만큼
#     앞으로 뛰면 '순번을 다시 셈'(플래시 지움 · 기기 바꿈)으로 보고 새로 시작 — RTC 시각이 맞을 때만 판단.
#   - latest.json 기기 칸 ack 에 남김 (다시 켜도 이어 감): s · s_hex · s_ms(바뀐 시각) · sent_s · sent_ms · sent_via · lte · lora · runs · resets
#     · hold · hold_ms · rx_ms(마지막 도착) · front · front_ms · skips
#   - 새로 세기 시작한 기기 (처음 · 순번 다시 셈) 에는 바로 안 알림 (12/1 검수 c-1): 계량기는 S 를 'S 이하 다 받음'으로 써서,
#     서버가 처음 본 순번보다 앞의 밀린 기록(아직 안 보낸 것)까지 받음으로 침. 그래서 hold 동안은 A 를 안 보내고
#     처음 순번보다 앞의 기록도 runs 앞에 보탬(그 앞이 비면 S 는 거기서 멈춤). 풀림 = 둘 중 하나:
#       ① 처음 순번보다 앞의 기록이 ACK_HOLD_MS(3시간) 동안 새로 안 옴 — '받음 없음'인 계량기는 안 보낸 기록을 LoRa 20 s 간격 ·
#          LTE 매시간 묶음으로 오래된 것부터 보내므로, 밀린 것이 있으면 3시간(묶음 3번) 안에 앞의 것이 옴. 연락이 75분 넘게 끊기면 시계를 새로.
#       ② 처음 받은 순번의 보고 시각이 7일 창(계량기가 다시 보내는 한도)보다 오래됨 — 그 앞은 계량기도 안 보냄.
#     값: hold 동안 계량기는 전처럼 '송신 끝 = 보냄'으로 돎 (받음 알림이 없을 때 동작). 늦게 풀려도 손해는 다시 보내기가 조금 늘 뿐.
#   - 빈 칸 건너뛰기 (c-3): 맨 앞 빈 칸(S 바로 뒤)이 연락이 이어진 채 ACK_SKIP_MS(6시간) 동안 그대로면 그 칸은 영영 안 옴으로 보고 건너뜀.
#     계량기는 S 뒤를 오래된 것부터 다시 보내므로(LTE 묶음 첫 줄 = S 바로 뒤) 보낼 수 있는 기록이면 1–2시간 안에 참.
#     밀린 것을 다 보내는 동안은 맨 앞 칸이 계속 줄어 시계가 새로 시작됨 → 그동안은 안 건너뜀. 75분 넘게 아무것도 안 오면 시계를 새로.
#     값 고른 까닭: 짧으면 S 가 빨리 풀려 '다시 보냄 폭주'(LTE 묶음이 시간마다 60줄씩 늘고 LoRa 120개/시간)가 6시간에서 멈춤,
#     길면 늦게 오는 기록을 받을 틈이 늘지만 폭주도 길어짐. 6시간 = LTE 묶음 6번이 다 그 칸을 못 실은 것.
# LTE: /lte/<토큰> 대답 본문에 "A,<SSSS>,<CRC-16>" 한 줄 — 1분 보고가 실린 POST 에만, S 가 바뀌었거나 10분 지났을 때.
# LoRa: 설정 명령(포트 10) 08 SS SS — ChirpStack 큐에 넣는 길이 아직 없어 꺼 둠(ACK_LORA_SEND). 넣을 것은 ack.lora.want 에 남김.
ACK_CFG = 0x08                    # 설정 명령 08: 받은 순번
ACK_WIN_S = 7 * 24 * 3600         # 계량기가 다시 보내는 창 7일
ACK_LTE_GAP_MS = 10 * 60 * 1000   # S 가 그대로여도 LTE 대답에 이 간격마다 한 번
ACK_LORA_GAP_MS = 30 * 60 * 1000  # LoRa 내림은 기기마다 이 간격 이상 · S 가 바뀌었을 때만 (이 안에 LTE 로 알렸으면 안 함)
ACK_LORA_SEND = False             # True 로 바꾸기 전에 _ack_chirpstack_enqueue 를 채울 것
ACK_SLACK_S = 60                  # 다시 셈 판단 여유 — 보고 안 RTC 시각(만든 시각)으로 보므로 길에서 늦게 와도 상관없음
ACK_JUMP_MIN = 1024               # 앞으로 이보다 적게 뛴 것은 다시 셈으로 안 봄 (더 크면 '1초에 1번'보다 빨리 늘었을 때만 다시 셈)
ACK_RTC_MIN = 1_700_000_000       # 이보다 이른 보고 시각은 RTC 가 안 맞은 것 → 받은 시각을 씀
ACK_RUNS_MAX = 2000               # 덩어리가 이보다 많으면 두 번째 것을 버림 (빈 칸이 늘어 S 가 늦어질 뿐 · 잘못 알리지는 않음)
ACK_HOLD_MS = 3 * 3600 * 1000     # 새로 세기 시작한 기기: 처음 순번보다 앞의 기록이 이만큼 안 와야 A 를 알림 (12/1 검수 c-1, 위 설명)
ACK_SKIP_MS = 6 * 3600 * 1000     # 맨 앞 빈 칸이 연락이 이어진 채 이만큼 그대로면 건너뜀 (c-3)
ACK_CONTACT_MS = 75 * 60 * 1000   # 이보다 오래 1분 보고가 없다 오면 연락이 끊겼던 것 — hold · 빈 칸 시계를 새로 (LTE 묶음 60분 + 8분 + 여유)
# 시계가 안 맞은 계량기의 순번 되감김 (12/3 검수 14번): 시각으로 다시 셈을 못 가리므로, 이미 받은 순번이 1씩 늘며
# 실제 1분 간격으로 잇달아 오면 새로 세는 것으로 봄. 묶음(한 POST 에 여러 줄) · LoRa 다시 보냄(20 s 간격)은 간격이 짧아 안 걸림
ACK_UDUP_N = 3                    # 이만큼 잇달아
ACK_UDUP_GAP_MS = 45 * 1000       # 앞 것과 이만큼 넘게 떨어져 도착


def ack_cmd(s):
    """LoRa 설정 명령(포트 10) 08 SS SS"""
    return bytes([ACK_CFG]) + (s & 0xFFFF).to_bytes(2, "big")


def ack_line(s):
    """LTE 대답 줄 A,<SSSS>,<CRC-16> — CRC 는 순번 2 B(큰 쪽 먼저)"""
    s &= 0xFFFF
    return "A,%04X,%04X" % (s, ota_srv.crc16(s.to_bytes(2, "big")))


def _ack_add(ak, seq, t_s, rtc):
    """순번 하나를 runs 에 보탬. 새로 받은 것이면 True, 다시 셈이면 "reset", 이미 받음이면 "dup",
    hold 동안 처음 순번보다 앞의 것이면 "back"(runs 앞에 보탬), 셈 밖(창 밖 · 세기 전)이면 False."""
    runs = ak.setdefault("runs", [])
    if not runs:
        runs.append([seq, seq, t_s, t_s])
        return True
    top = runs[-1]
    d = (seq - top[1] + 0x8000) % 0x10000 - 0x8000      # 가장 큰 순번과의 차 (-32768 … 32767)
    if rtc and ((d <= 0 and t_s > top[3] + ACK_SLACK_S) or (d > ACK_JUMP_MIN and d > max(t_s - top[3], 0) + ACK_SLACK_S)):
        runs[:] = [[seq, seq, t_s, t_s]]
        return "reset"
    u = top[1] + d
    back = u < runs[0][0]
    if back and not ak.get("hold"):
        return False                                     # 창 밖으로 넘긴 칸 · 세기 전 것
    i = 0
    while i < len(runs) and runs[i][1] < u:
        i += 1
    if i < len(runs) and runs[i][0] <= u:
        return "dup"                                     # 이미 받음 (다른 길 · 다시 보냄)
    left = runs[i - 1] if i > 0 and runs[i - 1][1] == u - 1 else None
    right = runs[i] if i < len(runs) and runs[i][0] == u + 1 else None
    if left and right:
        left[1], left[3] = right[1], right[3]
        del runs[i]
    elif left:
        left[1], left[3] = u, t_s
    elif right:
        right[0], right[2] = u, t_s
    else:
        runs.insert(i, [u, u, t_s, t_s])
        if len(runs) > ACK_RUNS_MAX:
            del runs[1]
    return "back" if back else True


def _ack_settle(ak, now_ms):
    """빈 칸이 7일 창을 벗어났으면 건너뛰고 S 를 다시 정함. S 가 바뀌었으면 True."""
    runs = ak.get("runs") or []
    if not runs:
        return False
    old = now_ms // 1000 - ACK_WIN_S
    while len(runs) > 1 and runs[1][2] <= old:
        del runs[0]          # 첫 덩어리 뒤 빈 칸이 창 밖 → 다음 덩어리까지 받은 것으로
    front = [runs[0][1], runs[1][0]] if len(runs) > 1 else None
    if front != ak.get("front"):
        ak.update(front=front, front_ms=now_ms)      # 맨 앞 빈 칸이 바뀜(줄었음 · 새로 생김) → 시계 새로
    elif front and now_ms - (ak.get("front_ms") or now_ms) >= ACK_SKIP_MS:
        # 12/1 검수 c-3: 연락이 이어진 채 6시간 그대로 → 영영 안 옴으로 봄 (예: 링 저장 실패로 어느 길로도 안 나간 순번)
        _ota_log(f"받은 순번: #{(front[0] + 1) & 0xFFFF}–#{(front[1] - 1) & 0xFFFF} 이 {ACK_SKIP_MS // 3600000}시간 안 와서 건너뜀")
        del runs[0]
        ak["skips"] = int(ak.get("skips") or 0) + 1
        front = [runs[0][1], runs[1][0]] if len(runs) > 1 else None
        ak.update(front=front, front_ms=now_ms)
    s = runs[0][1] & 0xFFFF
    if s == ak.get("s"):
        return False
    ak.update(s=s, s_hex="%04X" % s, s_ms=now_ms)
    return True


def _ack_note(dev, eui, raw, now_ms, via):
    """1분 보고 하나를 순번 셈에 넣음 (두 길 다, 같은 보고가 두 번 와도 됨). 잠금(_lock) 안에서 부름. 실패해도 받기는 그대로.
    _ack_add 의 결과를 돌려줌 (True · "dup" · "back" · "reset" · False, 실패면 None) — "dup" = 이미 받은 순번 (c-2 같은 기록 가리기)."""
    try:
        dec = report_decode.decode(raw)
        ak = dev.get("ack")
        if not isinstance(ak, dict):
            ak = dev["ack"] = {"s": None, "runs": [], "resets": 0}
            _ack_hold(ak, now_ms)
            for r in dev.get("recent") or []:              # 이 기능 전부터 받던 것으로 채움
                if r.get("port") == 1 and isinstance(r.get("seq"), int):
                    _ack_put(ak, r["seq"], r.get("unix_s"), r.get("rx_ms") or now_ms)
        res = _ack_put(ak, dec["seq"], dec["unix_s"], now_ms)
        res = _ack_udup(ak, dec, res, now_ms)
        if res == "reset":
            ak["resets"] = int(ak.get("resets") or 0) + 1
            ak["reset_ms"] = now_ms
            ak.pop("lte", None)
            ak.pop("lora", None)
            _ack_hold(ak, now_ms)
            first = ak["runs"][0][0] if ak.get("runs") else dec["seq"]   # 시계 미동기 되감김이면 잇단 첫 순번 (12/3)
            _ota_log(f"받은 순번: {dev.get('name')} 순번을 다시 셈 — #{first} 부터 새로")
            if isinstance(dev.get("track"), dict):
                _track_event(dev["track"], now_ms, "ack_reset", f"1분 보고 순번 다시 셈 (#{first} 부터)")
        if ak.get("rx_ms") is not None and now_ms - ak["rx_ms"] > ACK_CONTACT_MS:
            ak["front_ms"] = now_ms                          # 연락이 끊겼었음 — 계량기가 다시 보낼 틈이 없었으니 시계 새로
            if ak.get("hold"):
                ak["hold_ms"] = now_ms
        ak["rx_ms"] = now_ms
        if res == "back":
            ak["hold_ms"] = now_ms                           # 처음 순번보다 앞의 밀린 기록이 옴 — 더 올 수 있음
        _ack_settle(ak, now_ms)
        _ack_release(dev, ak, now_ms)
        if via == "lora" and not ak.get("hold"):
            _ack_lora(eui, ak, now_ms)
        return res
    except Exception as e:
        print("받은 순번 셈 실패:", type(e).__name__, e, flush=True)
        return None


def _ack_udup(ak, dec, res, now_ms):
    """시계가 안 맞은 '이미 받음'이 순번 1씩 · 1분 간격으로 ACK_UDUP_N 개 이어지면 다시 셈 (12/3 검수 14번).
    다시 셈이면 그 잇단 순번을 받은 것으로 넣고 "reset", 아니면 res 그대로."""
    seq = dec["seq"] & 0xFFFF
    rtc = isinstance(dec.get("unix_s"), int) and ACK_RTC_MIN <= dec["unix_s"] <= now_ms // 1000 + 86400
    if res != "dup" or rtc:
        ak.pop("udup", None)
        return res
    u = ak.get("udup")
    if isinstance(u, list) and len(u) == 4 and seq == u[1]:
        return res                                       # 같은 순번이 다른 길로 또 옴 — 셈은 그대로
    if isinstance(u, list) and len(u) == 4 and seq == (u[1] + 1) & 0xFFFF and now_ms - u[2] > ACK_UDUP_GAP_MS:
        u[1], u[2], u[3] = seq, now_ms, u[3] + 1
    else:
        u = ak["udup"] = [seq, seq, now_ms, 1]           # [처음 순번, 마지막 순번, 마지막 도착 ms, 개수]
    if u[3] < ACK_UDUP_N:
        return res
    now_s = now_ms // 1000
    first = u[0]
    ak.pop("udup", None)
    ak["runs"] = [[first, seq, now_s, now_s]]
    return "reset"


def _ack_hold(ak, now_ms):
    """새로 세기 시작 (c-1): 풀릴 때까지 A 를 안 알림"""
    if ACK_HOLD_MS > 0:
        ak.update(hold=True, hold_ms=now_ms)


def _ack_release(dev, ak, now_ms):
    """hold 풀기 (c-1): 앞의 기록이 3시간 새로 안 옴 · 또는 처음 순번이 7일 창보다 오래됨"""
    if not ak.get("hold"):
        return
    runs = ak.get("runs") or []
    old = bool(runs) and runs[0][2] <= now_ms // 1000 - ACK_WIN_S
    if now_ms - (ak.get("hold_ms") or now_ms) < ACK_HOLD_MS and not old:
        return
    ak.pop("hold", None)
    ak.pop("hold_ms", None)
    _ota_log(f"받은 순번: {dev.get('name')} 셈이 자리 잡음 — 이제 S 를 알림 (S #{ak.get('s')})")


def _ack_put(ak, seq, unix_s, rx_ms):
    now_s = rx_ms // 1000
    rtc = isinstance(unix_s, int) and ACK_RTC_MIN <= unix_s <= now_s + 86400
    return _ack_add(ak, seq & 0xFFFF, unix_s if rtc else now_s, rtc)


def _ack_sent(ak, via, now_ms):
    ak[via] = dict(ak.get(via) or {}, s=ak["s"], ms=now_ms)
    ak.update(sent_s=ak["s"], sent_ms=now_ms, sent_via=via)


def _ack_lte_reply(euis, replies, now_ms):
    """1분 보고가 실린 LTE POST 의 대답에 "A,…" 한 줄 (POST 에 기기가 하나일 때만 — 줄에 기기 표시가 없음).
    S 가 마지막으로 LTE 로 알린 값과 다르거나 10분 지났을 때. 명령 줄 "C,…" 바로 뒤(없으면 맨 앞)에 넣음."""
    if len(euis) != 1:
        return
    with _lock:
        dev = _devices.get(euis[0]) or {}
        ak = dev.get("ack")
        if not isinstance(ak, dict) or ak.get("s") is None or ak.get("hold"):
            return                         # hold (c-1): 새로 세기 시작한 기기엔 아직 안 알림
        last = ak.get("lte") or {}
        if last.get("s") == ak["s"] and 0 <= now_ms - (last.get("ms") or 0) < ACK_LTE_GAP_MS:
            return
        _ack_sent(ak, "lte", now_ms)
        replies.insert(1 if replies and replies[0].startswith("C,") else 0, ack_line(ak["s"]))
        _save(now_ms)


def _ack_lora(eui, ak, now_ms):
    """LoRa 로 1분 보고가 오면: S 가 마지막 LoRa 알림과 다르고 30분 지났고 그 사이 LTE 로 안 알렸으면 08 SS SS 를 내림."""
    lo = ak.setdefault("lora", {})
    lte = ak.get("lte") or {}
    if lo.get("s") == ak["s"] or 0 <= now_ms - (lo.get("ms") or -ACK_LORA_GAP_MS) < ACK_LORA_GAP_MS:
        return
    if lte.get("s") == ak["s"] or 0 <= now_ms - (lte.get("ms") or -ACK_LORA_GAP_MS) < ACK_LORA_GAP_MS:
        return
    payload = ack_cmd(ak["s"])
    lo.update(want=payload.hex().upper(), want_ms=now_ms)    # 꺼져 있는 동안은 ChirpStack Queue(포트 10)에 손으로 넣을 값
    if not ACK_LORA_SEND:
        return
    try:
        _ack_chirpstack_enqueue(eui, payload)
    except Exception as e:
        _ota_log("받은 순번: LoRa 내림 실패 —", type(e).__name__, e)
        return
    _ack_sent(ak, "lora", now_ms)


def _ack_chirpstack_enqueue(eui, payload):
    """TODO(받은 순번 LoRa 내림): ChirpStack 큐에 포트 10 내림을 넣는 길이 저장소에 아직 없음 (지금은 Queue 화면에서 손으로 넣음).
    필요한 것 — 하나를 골라 채우고 ACK_LORA_SEND = True:
      · ChirpStack v4 API 키 (웹 화면 API keys 에서 만듦, 저장소 밖 ~/bench/server 에 파일로 · git 에 안 올림) +
        REST 프록시(chirpstack-rest-api) POST /api/devices/<devEui>/queue  {"queueItem": {"devEui", "confirmed": false, "fPort": 10, "data": <base64>}}
        (게이트웨이 내장 ChirpStack 은 gRPC 만 열려 있을 수 있음 — 그러면 grpc 패키지가 필요해 '기본 모듈만' 규칙과 부딪힘)
      · 또는 게이트웨이 MQTT 브로커에 application/<응용 ID>/device/<devEui>/command/down 으로 같은 JSON 을 올림 (브로커 주소 · 계정 · 응용 ID 필요)
    실패하면 예외를 낼 것 (그때는 보낸 것으로 안 침)."""
    raise NotImplementedError("ChirpStack 내림 길이 없음")


def lte_reply_body(lines):
    """대답 본문 (text/plain): 줄을 \\n 으로 잇고 끝에도 \\n. 계량기 줄 칸보다 긴 줄은 뺌."""
    return "".join(r + "\n" for r in lines if len(r) <= OTA_LINE_MAX).encode("ascii")


# 서버 시각 "T,<Unix 초 8 hex>,<CRC-16>" (12/15): LoRa 가 없으면 계량기가 시계를 못 맞춰 기록 시각이 2000 년으로 찍힘(TIME_UNSYNCED).
# 대답에 이 줄을 실어 LTE 로도 맞추게 함 — 1분 보고에 TIME_UNSYNCED 가 있으면 10분에 한 번, 아니어도 하루에 한 번(시계 밀림).
# 계량기는 2초 넘게 어긋날 때만 RTC 를 고침. 줄에 기기 표시가 없어 POST 에 기기가 하나일 때만 실음 (A 줄과 같음)
TIME_LINE_GAP_MS = 10 * 60 * 1000
TIME_LINE_DAY_MS = 24 * 3600 * 1000
_time_sent = {}   # dev_eui → 마지막으로 T 줄을 실은 ms


def time_line(now_ms):
    s = int(now_ms // 1000) & 0xFFFFFFFF
    return "T,%08X,%04X" % (s, ota_srv.crc16(s.to_bytes(4, "big")))


def _time_lte_reply(euis, unsynced, replies, now_ms):
    """대답에 T 줄을 실을지 정하고 실음 (C 줄 바로 뒤, 없으면 맨 앞 — 뒤에 오는 A 줄이 그 앞에 끼어듦). 잠금 밖에서 불러도 됨(딕셔너리 한 칸)."""
    if len(euis) != 1:
        return
    eui = euis[0]
    last = _time_sent.get(eui, 0)
    if (eui in unsynced and now_ms - last >= TIME_LINE_GAP_MS) or now_ms - last >= TIME_LINE_DAY_MS:
        replies.insert(1 if replies and replies[0].startswith("C,") else 0, time_line(now_ms))
        _time_sent[eui] = now_ms


def handle_lte(text, now_ms=None, bad=None):
    """LTE 로 온 본문: 한 줄에 '<DevEUI 16진>,<포트>,<보고 16진>' (여러 줄 가능 — 나중에 묶어 보낼 때). 이벤트 기록은 '<DevEUI>,9,<40 hex>'.
    (받은 줄 수, 대답 본문에 실을 줄들)을 돌려줌 — 실을 줄 차례는 원격 갱신 · 문턱 명령 "C,…" → 받은 순번 "A,…" → 갱신 줄 "F,…" (없으면 빈 목록).
    bad = None(HTTPS 길): 틀린 줄 하나면 예외 — 본문 전체를 400 으로.
    bad = 목록(UDP 길, 12/7 검수 고7): 줄마다 따로 처리하고 틀린 줄만 건너뜀 — (줄 번호, 까닭)을 bad 에 보탬."""
    now_ms = int(time.time() * 1000) if now_ms is None else now_ms
    n = 0
    replies, euis = [], []
    acks = []    # 1분 보고가 실린 기기 (받은 순번 알림)
    unsynced = set()   # 시계 안 맞음 표시가 있는 1분 보고를 보낸 기기 (T 줄, 12/15)
    for i, line in enumerate(text.splitlines()):
        line = line.strip()
        if not line:
            continue
        try:
            parts = line.split(",")
            if len(parts) != 3 or not _eui_ok(parts[0]):
                raise ValueError("줄 형식이 '<DevEUI>,<포트>,<16진>' 이 아님")
            eui, port, hx = parts[0].lower(), int(parts[1]), bytes.fromhex(parts[2])
            name = (_devices.get(eui) or {}).get("name") or LOCAL_NAMES.get(eui) or eui
            handle_event("up", {"deviceInfo": {"devEui": eui, "deviceName": name}, "fPort": port,
                                "data": base64.b64encode(hx).decode()}, now_ms=now_ms, via="lte", replies=replies)
        except Exception as e:
            if bad is None:
                raise
            bad.append((i, f"{type(e).__name__}: {e}"))
            continue
        n += 1
        if eui not in euis:
            euis.append(eui)
        if port == 1 and eui not in acks:
            acks.append(eui)
        if port == 1 and eui not in unsynced:
            try:
                if "TIME_UNSYNCED" in (report_decode.decode(hx).get("flag_names") or []):
                    unsynced.add(eui)
            except Exception:
                pass
    with _lock:
        for eui in euis:
            try:
                c = _ota_offer_line(eui, now_ms)
            except Exception as e:  # 갱신 쪽 문제로 보고 받기를 막지 않게
                c = None
                print("갱신 알림 실패:", type(e).__name__, e, flush=True)
            if not c:
                c = _thr_line(eui, now_ms)   # 셀 문턱 (12/3) — 계량기는 명령 줄을 한 번에 하나만 받음, 갱신이 먼저
            if c:
                replies.insert(0, c)   # 명령 줄을 맨 앞에 (대답 첫 토막에 들어가게)
    _time_lte_reply(euis, unsynced, replies, now_ms)   # 서버 시각 "T,…" (12/15)
    _ack_lte_reply(acks, replies, now_ms)   # 받은 순번 "A,…" (12/1 유섭님)
    return n, replies


# ---------- LTE UDP 길 (12/7) ----------
UDP_PORT = int(os.environ.get("LORA_RX_UDP_PORT", "8092"))   # 0 = 끔
UDP_KEYS_FILE = os.path.join(_HERE, "udp_keys.json")
# 기기별 마지막으로 받은 순번 ctr (12/7 검수 막1) — {"<DevEUI 16진>": ctr}, 기기 하나에 한 줄. 키 파일 옆 · 0600 · git · 배포에 안 들어감.
#   서명이 맞고 ctr > 마지막 인 패킷만 받고, 처리 전에 새 마지막 값을 디스크에 씀 → 수신기를 다시 켜도 옛 패킷을 다시 못 씀.
#   계량기 ctr 는 절대 안 되돌아감(플래시에 예약한 값 · RTC 초 중 큰 것에서 시작, 다시 보낼 때도 새 ctr).
#   계량기 플래시를 지워 ctr 가 처음부터 다시 시작하면: python3 gm_udp.py setctr <DevEUI> <계량기 ctr − 1> --force
#   (계량기 ctr 는 '낡은 ctr' 로그에 찍힘 · 수신기는 파일이 바뀐 것을 보고 다시 읽음 — 다시 안 켜도 됨). 손으로 줄을 지우지 않음 (2차 검수 S3).
#   줄이 없는 기기 · 켤 때 파일이 없으면 아무 ctr 나 받음 (빈 표 — 키는 있는데 파일이 없으면 켤 때 경고).
#   켜져 있는 동안 다시 읽기가 실패하면(깨짐 · 없어짐) 마지막으로 잘 읽은 메모리 표를 그대로 씀 · 켤 때부터 깨져 있으면 고칠 때까지 모든 UDP 패킷을 버림.
UDP_CTR_FILE = os.path.join(os.path.dirname(UDP_KEYS_FILE), "udp_ctr.json")
# 풀고 서명 확인하는 일 한도 (12/7 검수 고5 · 2차 S1 · 3차) — 단위 = 패킷 하나 1 + 암호문 64 B 블록 수 (36 B 빈 패킷 1 · 1200 B 패킷 20).
#   머리 서명이 맞는 패킷만 이 한도까지 옴 (3차 — 키 없는 위조는 머리에서 버려 한도를 못 깎음). 그래서 이 한도는 진짜 계량기들의 풀기 일만 묶음 —
#   넉넉히: 초당 2000 단위 = 1200 B 패킷 100개 (1분 보고 하나는 20 단위 이하).
UDP_RATE = 2000.0          # 초당 단위
UDP_BURST = 2000.0
UDP_STALE_LOG_S = 60.0     # 낡은 ctr 로그는 기기마다 이만큼에 한 번
UDP_STAT_S = 60.0          # udp_stat.json 쓰는 간격
LTE_SRC_MAX = 200          # lte_src.json 에 두는 출발지 수 (가장 최근에 본 것)
_udp_lock = threading.Lock()
_udp_keys = {}             # DevEUI 8 B → (K_mac, K_올림, K_내림)
_udp_keys_mtime = None     # 마지막으로 잘 읽은 키 파일의 (시각, 크기, inode)
_udp_keys_retry = 0.0      # 키 파일을 못 읽었을 때 다음에 다시 읽을 때 (monotonic)
_udp_ctr = None            # {"<DevEUI 16진>": 마지막 ctr} — None 이면 아직 안 읽음 · 파일이 깨졌으면 _udp_ctr_err
_udp_ctr_key = None        # 읽은 ctr 파일의 (시각, 크기, inode) — 바뀌면 다시 읽음
_udp_ctr_err = None
_udp_last_tag = {}         # DevEUI 8 B → 마지막으로 받은 패킷 서명 (같은 패킷 겹침 · 낡은 ctr 를 셈에서 가르는 데만 씀)
_udp_bucket = [UDP_BURST, None]   # 풀기 일 한도 [남은 단위, 마지막 monotonic]
_udp_bad_ctr = {}          # DevEUI 8 B → 머리는 맞는데 서명이 틀린 가장 큰 ctr (메모리만) — 그 이하는 다시 안 풂 (키 있는 기기만 생김)
_udp_stale_said = {}       # DevEUI 8 B → 마지막으로 낡은 ctr 를 찍은 monotonic
_udp_stat = {"ok": 0, "unknown": 0, "bad_head": 0, "bad": 0, "bad_again": 0, "dup": 0, "stale": 0, "rate": 0, "ctr_err": 0,
             "store_err": 0, "bad_rec": 0}
_udp_stat_last = {}        # 셈 이름 → 마지막 DevEUI · 출발지 (키 틀린 계량기 찾기용)
_udp_stat_said = {}        # 셈 이름 → 이번 1분에 이미 찍었나
_udp_stat_next = 0.0       # 다음에 udp_stat.json 을 쓸 때 (monotonic)
_lte_src_next = 0.0


def _mono():
    return time.monotonic()


def _say(*a):
    """로그 한 줄. stdout 이 끊기거나 디스크가 차도 예외를 안 냄 (12/7 검수 고4)"""
    try:
        print(time.strftime("%H:%M:%S"), *a, flush=True)
    except Exception:
        pass


def _lte_src_note(src, country, now_ms):
    """LTE 출발지 기록 (HTTPS · UDP 공통) — 가장 최근 LTE_SRC_MAX 개만, 파일은 새 출발지거나 10초 지났을 때만 씀. _lock 안에서 부름"""
    global _lte_src_next
    rec = _lte_src.pop(src, None)
    new = rec is None
    if new:
        rec = [now_ms, now_ms, 0, country]
        _say("LTE 새 출발지:", src, country or "")
    _lte_src[src] = rec                          # 맨 뒤로 (최근에 본 차례)
    rec[1] = now_ms
    rec[2] += 1
    while len(_lte_src) > LTE_SRC_MAX:
        del _lte_src[next(iter(_lte_src))]
    t = _mono()
    if new or t >= _lte_src_next:
        _lte_src_next = t + 10
        try:
            os.makedirs(LOG_DIR, exist_ok=True)
            tmp = os.path.join(LOG_DIR, "lte_src.json.tmp")
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(_lte_src, f)
            os.replace(tmp, os.path.join(LOG_DIR, "lte_src.json"))
        except OSError:
            pass


def _udp_load_keys():
    """키 파일이 바뀌었으면 다시 읽음 (기기를 더해도 수신기를 다시 안 켜도 되게).
    못 읽으면(쓰는 중 · 깨짐) 옛 키를 그대로 쓰고 바뀐 시각을 안 적음 → 1초 뒤 다음 패킷에서 다시 읽음 (12/7 검수 작10)"""
    global _udp_keys, _udp_keys_mtime, _udp_keys_retry
    try:
        st = os.stat(UDP_KEYS_FILE)
        m = (st.st_mtime_ns, st.st_size, st.st_ino)
    except OSError:
        m = None
    if m == _udp_keys_mtime:
        return _udp_keys
    if m is None:
        _udp_keys, _udp_keys_mtime = {}, None
        return _udp_keys
    if _mono() < _udp_keys_retry:
        return _udp_keys
    try:
        keys = gm_udp.load_keys(UDP_KEYS_FILE, strict=True)
    except Exception as e:
        _udp_keys_retry = _mono() + 1.0
        _say("UDP 키 파일을 못 읽음 — 옛 키를 그대로 씀:", type(e).__name__, e)
        return _udp_keys
    _udp_keys, _udp_keys_mtime = keys, m
    return _udp_keys


def _udp_ctr_table():
    """ctr 표 (파일이 바뀌었으면 다시 읽음). _udp_lock 안에서 부름.
    켤 때 파일이 없으면 빈 표. 다시 읽기가 실패하면(깨짐 · 없어짐) 마지막으로 잘 읽은 메모리 표를 그대로 돌려줌 (로그, 2차 검수 S3) —
    다음 받은 패킷 때 그 표로 파일을 다시 씀. 켤 때부터 못 읽으면(메모리 표 없음) None — 고칠 때까지 UDP 패킷은 모두 버림."""
    global _udp_ctr, _udp_ctr_key, _udp_ctr_err
    try:
        st = os.stat(UDP_CTR_FILE)
        k = (st.st_mtime_ns, st.st_size, st.st_ino)
    except FileNotFoundError:
        k = "none"
    except OSError as e:
        k = "err " + str(e)
    if k == _udp_ctr_key and (_udp_ctr is not None or _udp_ctr_err):
        return _udp_ctr
    _udp_ctr_key = k
    try:
        if k == "none":
            if _udp_ctr is None:                       # 켤 때 파일 없음 = 빈 표 (처음 켤 때)
                _udp_ctr, _udp_ctr_err = {}, None
                return _udp_ctr
            raise FileNotFoundError("파일이 없어짐")
        with open(UDP_CTR_FILE, encoding="utf-8") as f:
            table = gm_udp.parse_ctr(json.load(f))
        _udp_ctr, _udp_ctr_err = table, None
        _udp_bad_ctr.clear()                           # setctr 로 낮춘 ctr 가 옛 '서명 틀린 ctr' 에 막히지 않게 (메모리 거름이라 지워도 됨)
    except Exception as e:
        _udp_ctr_err = f"{type(e).__name__}: {e}"
        if _udp_ctr is None:
            _say("UDP ctr 파일을 못 읽음 — 고칠 때까지 UDP 패킷을 모두 버림:", UDP_CTR_FILE, _udp_ctr_err)
        else:
            _say(f"UDP ctr 파일을 다시 못 읽음 — 마지막으로 잘 읽은 표(기기 {len(_udp_ctr)}개)를 그대로 씀 · 다음 받은 패킷 때 그 표로 다시 씀:",
                 UDP_CTR_FILE, _udp_ctr_err)
    return _udp_ctr


def _udp_ctr_store(table):
    """ctr 표를 디스크에 씀 (0600 임시 파일 → os.replace, 기기 하나에 한 줄) · 다음에 내 쓰기를 다시 안 읽게 파일 상태를 적음. _udp_lock 안에서 부름"""
    global _udp_ctr_key, _udp_ctr_err
    d = os.path.dirname(UDP_CTR_FILE)
    if d:
        os.makedirs(d, exist_ok=True)
    gm_udp.write_private(UDP_CTR_FILE, gm_udp.dump_ctr(table))
    st = os.stat(UDP_CTR_FILE)
    _udp_ctr_key = (st.st_mtime_ns, st.st_size, st.st_ino)
    _udp_ctr_err = None


def _udp_ctr_start_check():
    """켤 때: 키는 있는데 ctr 파일이 없으면 경고 (빈 표로 시작 — 모든 기기가 아무 ctr 나 받음, 옛 패킷을 다시 받을 수 있음). 경고했으면 True"""
    if _udp_load_keys() and not os.path.exists(UDP_CTR_FILE):
        _say(f"경고: UDP 기기 키 {len(_udp_keys)}개가 있는데 ctr 파일이 없음 ({UDP_CTR_FILE}) — 빈 표로 시작 (기기마다 처음 받는 패킷은 "
             "아무 ctr 나 받음). 옮기다 빠뜨렸으면 옛 파일을 되살리거나 gm_udp.py setctr 로 기기마다 마지막 ctr 를 넣음")
        return True
    return False


def _udp_count(kind, eui=None, src=None, ctr=None, last=None):
    """셈 하나 올림. 모르는 기기 · 머리 틀림 · 서명 틀림 · 한도 넘음 · ctr 파일 문제는 셈마다 1분에 한 번 로그 (키가 틀린 계량기를 수신기에서 보게).
    _udp_lock 안에서 부름.
    udp_stat.json 의 last 에 패킷 ctr · 그 기기 마지막 ctr(겹침 · 낡은 ctr) 도 적음 (2차 검수 S3)"""
    _udp_stat[kind] = _udp_stat.get(kind, 0) + 1
    _udp_stat_last[kind] = {"eui": eui.hex() if eui else None, "src": src, "ms": int(time.time() * 1000), "ctr": ctr, "last": last}
    if kind in ("unknown", "bad_head", "bad", "rate", "ctr_err", "store_err") and not _udp_stat_said.get(kind):
        _udp_stat_said[kind] = True
        _say(f"UDP {kind} 셈 올라감 ({_udp_stat[kind]}) — 기기 {eui.hex() if eui else '-'} · 출발지 {src or '-'}")


def _udp_stat_flush(force=False):
    """udp_stat.json (기록 폴더 lora/) — 1분에 한 번만 씀. _udp_lock 안에서 부름"""
    global _udp_stat_next
    t = _mono()
    if not force and t < _udp_stat_next:
        return
    _udp_stat_next = t + UDP_STAT_S
    _udp_stat_said.clear()
    for e in [e for e, v in _udp_stale_said.items() if t - v >= UDP_STALE_LOG_S]:
        del _udp_stale_said[e]
    try:
        os.makedirs(LOG_DIR, exist_ok=True)
        tmp = os.path.join(LOG_DIR, "udp_stat.json.tmp")
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump({"updated_ms": int(time.time() * 1000), "stat": _udp_stat, "last": _udp_stat_last,
                       "ctr_err": _udp_ctr_err, "ctr_blocked": _udp_ctr is None and _udp_ctr_err is not None},
                      f, ensure_ascii=False)
        os.replace(tmp, os.path.join(LOG_DIR, "udp_stat.json"))
    except (OSError, TypeError, ValueError):
        pass


def _bucket_take(b, rate, burst, cost, t):
    """토큰 통 b = [남은 단위, 마지막 monotonic] 에서 cost 를 씀. 모자라면 안 쓰고 False"""
    tok = burst if b[1] is None else min(burst, b[0] + (t - b[1]) * rate)
    b[1] = t
    if tok < cost:
        b[0] = tok
        return False
    b[0] = tok - cost
    return True


def _udp_cost(pkt):
    """풀기 · 서명 확인 일 = 1 + 암호문 64 B 블록 수 (2차 검수 S1 — 큰 패킷은 그만큼 더 셈)"""
    return 1 + (len(pkt) - gm_udp.HDR - gm_udp.TAG + 63) // 64


def _udp_take(cost):
    """풀기 일 한도에서 cost 를 씀 → 썼으면 True (머리 서명이 맞는 패킷만 부름)"""
    return _bucket_take(_udp_bucket, UDP_RATE, UDP_BURST, cost, _mono())


def handle_udp(pkt, now_ms=None, keys=None, src=None):
    """UDP 패킷 하나 → 돌려줄 대답 패킷들. 버리는 것(대답 없음 — 포트를 훑는 쪽에 단서를 안 줌, 셈은 _udp_stat), 값싼 것부터 (12/7 3차):
    머리 모양 아님 · 모르는 기기(unknown) · ctr 파일 깨짐(ctr_err) · ctr ≤ 마지막(같은 패킷이면 dup, 아니면 stale — 기기마다 1분에 한 번 로그) ·
    머리 서명 틀림(bad_head — 풀지 않음, 키 없는 위조는 다 여기서 끝남) · 머리는 맞는데 전에 서명이 틀린 ctr 이하(bad_again — 다시 안 풂) ·
    풀기 일 한도 넘음(rate) · 서명 틀림(bad) · ctr 저장 실패(store_err). src = 출발지 IP (로그 · 셈 기록에만 씀).
    받으면 ctr 를 먼저 디스크에 적고, 기록들을 '<DevEUI>,<포트>,<16진>' 줄로 되돌려 handle_lte 에 넘기고, 그 대답 줄을 조각(패킷 하나 1200 B)으로 나눠 암호화 · 서명.
    상태: 기록 모양 자체를 못 풀면 1, 아니면 0 — 틀린 기록은 그것만 건너뜀 (12/7 검수 고7, 셈 bad_rec)."""
    h = gm_udp.head(pkt)
    if h is None or h[0] != gm_udp.T_UP:
        return []
    eui, ctr = h[3], h[4]
    tag = pkt[-gm_udp.TAG:]
    with _udp_lock:
        try:
            t = _mono()
            k = (_udp_load_keys() if keys is None else keys).get(eui)
            if k is None:
                _udp_count("unknown", eui, src)
                return []
            table = _udp_ctr_table()
            if table is None:
                _udp_count("ctr_err", eui, src)
                return []
            last = table.get(eui.hex())
            if last is not None and ctr <= last:          # 머리 서명 확인 전 값싼 거름 — 낡은 ctr 는 풀지도 않음
                kind = "dup" if ctr == last and hmac.compare_digest(tag, _udp_last_tag.get(eui, b"")) else "stale"
                _udp_count(kind, eui, src, ctr, last)
                if kind == "stale" and t - _udp_stale_said.get(eui, t - UDP_STALE_LOG_S) >= UDP_STALE_LOG_S:
                    _udp_stale_said[eui] = t
                    _say(f"UDP {eui.hex()} 낡은 ctr {ctr} ≤ 마지막 {last} — 버림 (출발지 {src or '-'} · 머리 서명 확인 전 값 · 이 기기는 1분에 한 번만 찍음)."
                         f" 계량기 플래시를 지워 ctr 가 처음부터 다시 시작한 것이면: python3 gm_udp.py setctr {eui.hex()} {max(ctr - 1, 0)} --force"
                         " · 아니면 옛 패킷을 누가 다시 보낸 것 (그대로 둠)")
                return []
            if not gm_udp.head_ok(k, False, pkt):          # HMAC 한 번 — 키 없는 위조는 여기서 끝 (풀지 않음 · 한도도 안 깎음)
                _udp_count("bad_head", eui, src, ctr, last)
                return []
            if ctr <= _udp_bad_ctr.get(eui, -1):           # 가로챈 진짜 패킷의 몸만 바꿔 되풀어 보내는 것 — 그 ctr 는 한 번만 풀어 봄
                _udp_count("bad_again", eui, src, ctr, last)
                return []
            if not _udp_take(_udp_cost(pkt)):
                _udp_count("rate", eui, src, ctr, last)
                return []
            plain = gm_udp.open_(k, False, pkt)
            if plain is None:
                _udp_count("bad", eui, src, ctr, last)
                _udp_bad_ctr[eui] = max(ctr, _udp_bad_ctr.get(eui, -1))   # 계량기는 다시 보낼 때 새 ctr 를 쓰므로 진짜 패킷은 안 막힘
                return []
            new = dict(table)
            new[eui.hex()] = ctr
            try:
                _udp_ctr_store(new)                         # 처리 전에 디스크에 — 이 뒤로 같은 패킷은 영영 못 씀
            except Exception as e:
                _udp_count("store_err", eui, src)
                _say("UDP ctr 저장 실패 — 패킷 버림 (계량기가 새 ctr 로 다시 보냄):", type(e).__name__, e)
                return []
            table[eui.hex()] = ctr
            _udp_last_tag[eui] = tag
            _udp_stat["ok"] += 1
        finally:
            _udp_stat_flush()
    status, lines, bad = 0, [], []
    try:
        items = gm_udp.unpack_items(plain)
    except ValueError as e:   # 서명은 맞는데 기록 모양이 틀림 → 거절 대답 (계량기는 그 줄을 다시 안 보냄 — HTTPS 의 400 과 같음)
        _say("UDP 버림:", eui.hex(), type(e).__name__, e)
        items, status = [], 1
    if items:
        try:
            _, lines = handle_lte("".join(f"{eui.hex()},{p},{b.hex()}\n" for p, b in items), now_ms, bad=bad)   # 잠금은 handle_event 안에서 잡음
        except Exception as e:   # 기록은 이미 저장됨 (줄마다 따로 처리) — 대답 줄만 못 만듦
            _say("UDP 대답 줄 실패:", eui.hex(), type(e).__name__, e)
            lines = []
    if bad:
        with _udp_lock:
            _udp_stat["bad_rec"] += len(bad)
        _say(f"UDP {eui.hex()} ctr {ctr}: 기록 {len(items)}개 중 {len(bad)}개 건너뜀 —", "; ".join(f"#{i} {why}" for i, why in bad[:3]))
    return [gm_udp.seal(k, True, i, eui, ctr, part, tag) for i, part in enumerate(gm_udp.reply_parts(lines, status, OTA_LINE_MAX))]


def _udp_once(sock):
    try:
        pkt, addr = sock.recvfrom(2048)
    except OSError as e:
        _say("UDP 받기 실패:", e)
        time.sleep(1)
        return
    out = handle_udp(pkt, src=addr[0])
    for o in out:
        sock.sendto(o, addr)
    if out:                 # 서명이 맞은 것만 출발지로 적음
        with _lock:
            _lte_src_note("UDP " + addr[0], None, int(time.time() * 1000))


def _udp_serve(sock):
    """UDP 받기 스레드 — 무슨 예외든 삼키고 계속 돎 (12/7 검수 고4: print 실패 하나로 스레드가 죽어 UDP 길만 소리 없이 멈추던 것)"""
    while True:
        try:
            _udp_once(sock)
        except Exception as e:
            _say("UDP 처리 실패:", type(e).__name__, e)


def handle_event(event, body, now_ms=None, via="lora", replies=None):
    """ChirpStack 이벤트 하나 처리. 받아들였으면 짧은 설명 글, 무시했으면 None.
    형식이 이상하면 ValueError. replies = LTE 대답 본문에 실을 줄을 보탤 목록 (원격 갱신 줄 — LTE 로 온 것만)."""
    now_ms = int(time.time() * 1000) if now_ms is None else now_ms
    info = _pick(body, "deviceInfo", "device_info") or {}
    eui = _pick(info, "devEui", "dev_eui")
    if not _eui_ok(eui):
        raise ValueError("devEui 가 없음")
    eui = eui.lower()
    name = str(_pick(info, "deviceName", "device_name") or LOCAL_NAMES.get(eui) or eui)[:64]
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
        # 1분 보고: 같은 기록 = (순번, 보고 시각) (12/1 검수 c-2). recent 에 있으면 그 줄, 없어도 순번 셈이 '이미 받음'이면 옛 기록
        dec1 = hit = None
        old_dup = False
        if port == 1:
            try:
                dec1 = report_decode.decode(raw)
            except ValueError:
                dec1 = None                       # 아래 row.update 에서 전처럼 버림
            if dec1 is not None:
                hit = _min_same(dev["recent"], dec1)
        res = _ack_note(dev, eui, raw, now_ms, via) if port == 1 else None   # 받은 순번 알림 (12/1 유섭님)
        rtc1 = dec1 is not None and isinstance(dec1.get("unix_s"), int) and ACK_RTC_MIN <= dec1["unix_s"] <= now_ms // 1000 + 86400
        if dec1 is not None and hit is None and res == "dup" and rtc1:
            # recent(4시간) 밖의 옛 기록 — 같은 순번이 다른 시각으로 recent 에 있으면(이상한 경우) 새 기록으로 둠.
            # 시계가 안 맞은 보고는 옛것인지 순번이 되감긴 새것인지 못 가리므로 버리지 않고 저장 (12/3 검수 14번 — 전엔 바이트도 안 남음)
            old_dup = not any(r.get("port") == 1 and r.get("seq") == dec1["seq"] for r in dev["recent"])
        fresh = hit is None and not old_dup
        newest = dec1 is not None and fresh and _min_newer(dec1, dev.get("last"), res == "reset")
        try:
            if port != 1 or dec1 is not None:    # 못 푼 1분 보고는 전처럼 추적에도 안 넣음
                _track(dev, via, now_ms, port, dec1, fresh=fresh, newest=newest)
        except Exception as e:  # 추적이 받기를 막지 않게
            print("추적 기록 실패:", e, flush=True)
        if port == ota_srv.PORT:
            # 원격 갱신: 줄 달라 · 상태. 화면 로그는 _ota_up 이 찍음. 형식이 틀려도 같은 POST 의 다른 줄은 그대로 받음
            try:
                keep = _ota_up(dev, eui, name, raw, via, now_ms, replies)
            except Exception as e:
                keep = False
                print(time.strftime("%H:%M:%S"), f"갱신: {name} 포트 7 버림 ({raw.hex()[:32]}) —", type(e).__name__, e, flush=True)
            if keep:
                dev["rx_total"] = int(dev.get("rx_total") or 0) + 1
                _save(now_ms)
            return None
        if port == 1 and not fresh:
            # 이미 받은 1분 보고가 또 옴 (다른 길 · LoRa 다시 보냄 · 매시간 LTE 묶음): 도착 시각만 보탬.
            # last · recent 는 그대로, CSV 는 그 길로 처음 온 한 번만 (길마다 파일이 따로라 다른 길이면 그 파일에 한 줄), 추적 사건도 안 냄
            if hit is not None and hit.get(via + "_ms") is None:
                hit[via + "_ms"] = now_ms
                if via == "lora":   # LTE 로 먼저 온 줄에 전파 정보를 채움
                    hit.update({k: row[k] for k in RADIO_KEYS})
                last = dev.get("last")
                if isinstance(last, dict) and last is not hit and last.get("seq") == hit.get("seq") and last.get("unix_s") == hit.get("unix_s"):
                    last.update({k: hit.get(k) for k in (via + "_ms",) + (RADIO_KEYS if via == "lora" else ())})   # 다시 켠 뒤엔 다른 객체
                dev["rx_total"] = int(dev.get("rx_total") or 0) + 1
                _csv(dict(hit, rx_ms=now_ms), eui, name, via)
            else:
                dev["dup_total"] = int(dev.get("dup_total") or 0) + 1   # 같은 길로 또 옴 · recent 밖 옛 기록
            _save(now_ms)
            return None
        if port == 5:
            # 두 길로 보내는 시험: 같은 보고가 다른 길로 먼저 와 있으면 새 줄을 안 만들고 도착 시각만 보탬
            hit = _other_path(dev.setdefault("live", []), row, via, now_ms, MERGE_LIVE_MS)
            if hit is not None:
                if hit != "dup":
                    if via == "lora":   # LTE 로 먼저 온 줄에 전파 정보를 채움
                        hit.update({k: row[k] for k in ("fcnt", "dr", "rssi", "snr")})
                    dev["rx_total"] = int(dev.get("rx_total") or 0) + 1
                    _csv_live(dict(hit, rx_ms=now_ms), eui, name, via)
                    _save(now_ms)
                return None
        if port == 1:
            row.update(report_decode.decode(raw))
            if newest:
                dev["last"] = row          # 늦게 처음 온 옛 보고(밀린 것)는 recent · CSV 에만 — last 는 뒤로 안 감 (c-2)
                _batt_quiet(dev, now_ms)   # 배터리 없음 의심: '돌아옴' 기록을 놓쳤을 때 풀기 (12/2)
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
        elif port == report_decode.EVENT_PORT:
            what = _event_up(dev, eui, name, raw, via, now_ms)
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
    # 연결마다 읽기 한도 — 머리만 보내고 본문을 안 보내는 연결이 스레드 · 파일 번호를 끝없이 쥐던 것 (12/3 검수 13번)
    timeout = 20

    def _reply(self, code, obj):
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _reply_text(self, code, lines):
        """원격 갱신 줄 · 명령을 실은 대답: text/plain, 줄마다 \n (끝에도)"""
        body = lte_reply_body(lines)
        self.send_response(code)
        self.send_header("Content-Type", "text/plain")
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
        path = urlparse(self.path).path
        if path.startswith("/lte/") and not hmac.compare_digest(path[5:].encode(), TOKEN.encode()):
            self.close_connection = True
            return self._reply(404, {"error": "not found"})     # 토큰이 틀리면 본문을 안 읽음 (12/3 검수 13번)
        try:
            raw = self.rfile.read(n)
        except OSError:                                          # 읽기 한도(timeout) 넘김 · 끊김
            self.close_connection = True
            return None
        if len(raw) != n:
            self.close_connection = True
            return self._reply(400, {"error": "short body"})
        if path.startswith("/lte/"):
            src = self.headers.get("CF-Connecting-IP") or ("LAN " + self.client_address[0])
            with _lock:
                _lte_src_note(src, self.headers.get("CF-IPCountry"), int(time.time() * 1000))
            try:
                cnt, lines = handle_lte(raw.decode("ascii"))   # 잠금은 handle_event 안에서 잡음
            except Exception as e:
                print(time.strftime("%H:%M:%S"), "LTE 버림:", type(e).__name__, e, flush=True)
                return self._reply(400, {"error": "bad body"})
            if lines:
                return self._reply_text(200, lines)   # 원격 갱신: 명령 "C,…" · 갱신 줄 "F,…"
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
    if UDP_PORT > 0:
        try:
            us = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            us.bind((BIND, UDP_PORT))
            threading.Thread(target=_udp_serve, args=(us,), daemon=True).start()
            print(f"LTE UDP 수신 대기 {BIND}:{UDP_PORT} · 기기 키 {len(_udp_load_keys())}개 ({UDP_KEYS_FILE})", flush=True)
            _udp_ctr_start_check()
        except OSError as e:   # 포트를 못 열어도 LoRa · HTTPS 길은 그대로 돎
            print("LTE UDP 포트를 못 엶:", e, flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
