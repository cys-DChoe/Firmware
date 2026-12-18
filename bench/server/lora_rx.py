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
    lora/events-YYYY-MM-DD.csv    이벤트 기록(포트 9, 12/1) — 두 길로 와도 처음 온 한 번만 (via 칸 = 처음 온 길 · 끝 칸 text = 읽는 글, 12/17 종류 8–11)
  배터리 없음 의심 (12/2, 포트 9 종류 5 · 6): latest.json 기기 칸에 batt_missing(True · False) · batt_missing_ms(마지막으로 '의심' 기록을
    받은 시각) · batt_gone(자세한 것) — 아래 _batt_state 설명
  셀 문턱 (12/3, 포트 9 종류 7 · 설정 명령 09): 계량기가 알린 지금 값 = 기기 칸 batt_thr. 바꿀 값은 lora/cmd/<DevEUI>.json
    ({"off_mv", "on_mv", "lte_mv", "set_ms"}, 0 = 펌웨어 기본값 — 모니터 페이지 → meter_server.py set_batt_thr 가 씀)에 두면
    LTE 대답에 명령 줄 "C,09…" 를 2분마다 실음(갱신 명령 줄이 없을 때만). 계량기가 같은 값을 종류 7 로 알리면 파일을 지우고 끝.
    보내는 중인 것 = batt_thr_want (sent_n · sent_ms), 끝난 것 = batt_thr_done — 아래 _thr_* 설명
  교정 명령 (12/17, 설정 명령 05 · 포트 4 교정값 보고): 계량기가 알린 지금 교정값 = 기기 칸 cal. 바꿀 값은 lora/cmd/<DevEUI>.cal.json 에
    셋 중 하나로 둠 (모니터 페이지 → meter_server.py set_cal 이 씀):
      {"fields": {"c_re_a": 0.95, …}, "set_ms"}  칸 c_re_a · c_re_b · c_re_min · visc_upas · visc_s_k · molar_gmol 과 12/17 새 칸 sdp_c_re_a · sdp_c_re_b ·
                                                 sdp_c_re_min · q_start_m3h · flow_src(정수 0 · 1 · 2) · zero_mode(정수 0–15) 중 넣을 것만 (목 · 입구 지름은 여기서 못 바꿈).
                                                 값이 null 인 칸 = 그 칸만 펌웨어 기본값으로 (명령의 칸 번호 | 0x80)
      {"report": true, "set_ms"}                 지금 값만 알려 달라 (05 FF)
      {"reset": true, "set_ms"}                  모두 펌웨어 기본값으로 (05 00)
    서명이 확인되는 UDP 길 대답에만 명령 줄 "C,05…" 를 2분마다 실음 (갱신 · 셀 문턱 줄이 없을 때만 — 계량기는 HTTPS 본문으로 온 05 를 버림).
    계량기가 포트 4 로 같은 값을 알리면 파일을 지우고 끝. 보내는 중 = cal_want (sent_n · sent_ms), 끝난 것 = cal_done — 아래 _cal_* 설명
    칸이 6개를 넘으면 (12/17 — LTE 명령 줄 하나에 6칸까지) 명령 둘로: 옛 칸(01–08) 먼저 → 계량기 보고로 확인되면 새 칸(09–0E). cal_want 에 part · parts 가 붙음 (cal_parts · _cal_state).
    옛 펌웨어(마지막 교정값 보고가 형식 1)에는 새 칸이 든 명령을 안 보냄 → cal_want.blocked 에 까닭 글 · 로그 한 줄 · 교정 이력 blocked (_cal_blocked).
  원격 영점 (12/17, 설정 명령 0A): lora/cmd/<DevEUI>.zero.json {"set_ms", "who", "why"} (meter_server.py zero_now 가 씀) → 서명된 UDP 길 대답에만 "C,0A,40BA",
    차례는 맨 끝(갱신 → 셀 문턱 → 교정 → 영점 · 걸린 교정 명령이 끝난 뒤), 2분마다. 계량기가 이벤트 종류 10(누가 = 원격 명령)으로 결과를 알리면 끝 — 잡았든 거절됐든.
    보내는 중 = zero_want, 결과 = zero_done — 아래 _zero_* 설명
  이벤트 종류 8–11 (12/17): 8 두 차압 센서 어긋남 · 9 둘 다 나쁨 → 기기 칸 sens (state ok · mismatch · both_bad, _sens_state) ·
    10 영점 → 기기 칸 zero_last + 교정 이력 zero · 11 교정값 바뀜 → 교정 이력 cal_event. 종류마다 할 일은 EVENT_TEXT · EVENT_ACT 표 (_event_up 앞)
  교정 이력 (12/17): lora/cal-history.jsonl — 한 줄에 JSON 하나, 뒤에 보태기만 함(다시 쓰지 않음 · 관리자가 읽는 기록).
    명령을 적음 · 보냄 · 들어감 · 취소 · 명령 없이 값이 바뀜 · 처음 본 교정값 · 계량기가 알린 영점(zero) · 교정값 바뀜(cal_event) · 원격 영점 명령.
    바꿀 것 파일에 "who" · "why" 가 있으면 줄마다 옮겨 적음
    — 아래 _cal_history_note · _cal_hist_* 설명
  시각 맞춤 기록 (12/17): lora/timesync-YYYY-MM-DD.csv — 대답에 T 줄을 실을 때마다 한 줄 (아래 _timesync_note)
  HTTPS 길은 아는 기기만 (12/17): /lte/<토큰> 으로 온 줄은 DevEUI 가 latest.json · LOCAL_NAMES · UDP 키 중 하나에 있을 때만 받음.
    모르는 기기의 줄은 버리고 셈 (lora/lte_unknown.json · 로그는 기기마다 1시간에 한 줄) — LoRa(ChirpStack) · UDP 길은 그대로
  셋째 묶음 (12/17 — 펌웨어 둘째 묶음의 이벤트 종류 12–14 · LTE 묶음 간격 늘리기, 약속은 proto_B):
    종류 12 시계 맞춤 → 시각 맞춤 기록에 stepped 한 줄(칸 unsynced_before · set_via · event_seq 가 늘었음 — 그날 파일이 옛 칸 이름으로 시작됐으면
      timesync-날짜-c13.csv 에) · 기기 칸 clock_last. 앞 시계가 '안 맞춘 시계'였으면 그 켜짐에 만든 1분 보고의 시각을 고침 (_tfix_* 설명):
      원래 CSV 줄은 그대로 두고 latest.json 의 recent · last 줄에 unix_fix_s(= unix_s + 새 − 앞) · time_fixed 를 달고, 고친 것마다
      lora/timefix-YYYY-MM-DD.csv 에 한 줄 (기기 · 순번 · 원래 시각 · 고친 시각 · 차이 · 이벤트 순번). 기기 칸 timefix = 고치는 중인 것 · 기다리는 기록.
    종류 13 켜짐 → lora/boot-history.jsonl (뒤에 보태기만 함 — 켜짐 · 펌웨어 판 기록) · 기기 칸 boot(가장 새 켜짐 기록) · fw {ver, since_ms, prev}.
      판이 바뀌면 이력에 fw_change 한 줄. 워치독 · 오류 · LTE 표식이 남은 켜짐은 로그에 '이상 재시작' 한 줄.
    종류 14 LTE 연결 요약 → 기기 칸 lte_sum · lora/lte-summary-YYYY-MM-DD.csv · 로그 한 줄.
    연락 간격 (기기 칸 contact_st {ms, lora_ms, lte_ms, mode}, _contact_* 설명): mode = min(매분 옴 — 전과 같이 3분 넘으면 끊김) ·
      hourly(LTE 한 시간 묶음만 옴 — 전과 같이 75분) · backoff(간격 늘리기를 켠 판 = 종류 14 가 알림 — 묶음을 놓칠 때마다 1 → 1 → 2 → 4 → 6시간,
      7시간 넘어야 끊김). 지금 값은 contact_state(기기 칸 contact_st, 지금 ms) → expect_gap_s · contact(ok · late · lost) — 시간이 흐르면 바뀌는 값이라
      latest.json 에는 안 적고 읽는 쪽(meter_server.get_meter)이 같은 식으로 셈. 받은 순번 시계(hold · 빈 칸 건너뛰기)의 75분 한도는 그대로 (_ack_contact_ms).

원격 갱신 (12/1, 형식은 ota_srv.py · 저장소 Core/Inc/ota.h): 이 파일 옆 ota 폴더 (BENCH_OTA_DIR 로 바꿀 수 있음)
    ota/<이름>.ota        tools/ota_pack.py 가 만든 갱신 파일
    ota/offer.json        {"<DevEUI 소문자>": "<ota 폴더 안 파일 이름>"} — 여기 적힌 기기에만 갱신을 알림. 고치면 바로 반영(다시 안 켜도 됨)
    ota/done.json         끝난 갱신 기록 (확정 · 되돌림 · 실패 3번 · 이미 그 판) — 끝나면 offer.json 에서 그 기기를 뺌
  파일은 그 기기용이어야 함 (12/17): 기기마다 키 · DevEUI 가 펌웨어에 들어 있어, 파일의 프로그램 부분에 그 기기 DevEUI 8 바이트가 없으면
    알리지도 줄을 주지도 않음 (기기 · 파일마다 로그 한 줄). 묶을 때 tools/ota_pack.py --eui <DevEUI> 가 같은 것을 확인함.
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
import math
import os
import sys
import threading
import time
import zlib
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
# 연락 간격 (12/17 셋째 묶음 — 펌웨어 app.h APP_LTE_BO_STEPS · proto_B 3절): LTE 전용 판은 묶음이 실패할 때마다 다음 묶음을 늦춤
# (이어진 실패 수 0 · 1 → 1시간, 2 → 2시간, 3 → 4시간, 4 이상 → 6시간). 그래서 '안 온 지 75분 = 끊김'을 기기마다 달리 봄 — 아래 contact_state 설명
CONTACT_MIN_S = 60                # 매분 오는 기기의 예상 간격
CONTACT_MIN_LIMIT_MS = TRACK_GAP_MS   # 매분 오는 기기: 이보다 오래 안 오면 끊김 (전과 같은 3분)
CONTACT_HOUR_S = 3600             # 한 시간 묶음
CONTACT_SLACK_S = 15 * 60         # 묶음 하나(최대 8분) + 여유 — 한 시간 묶음은 75분까지 '제때'
CONTACT_BO_S = (3600, 3600, 7200, 14400, 21600)   # 놓친 묶음 수 0 · 1 · 2 · 3 · 4 이상일 때 다음 묶음까지 (계량기의 이어진 실패 수와 같은 표)
CONTACT_LOST_S = 7 * 3600         # 간격 늘리기 기기: 이만큼 안 오면 끊김 (가장 긴 간격 6시간 + 묶음 + 여유)
CONTACT_LORA_MS = 3600 * 1000     # LoRa 가 이 안에 왔으면 매분 오는 기기 (페이지의 '한 시간 묶음' 판정과 같은 기준)
CONTACT_MODES = ("min", "hourly", "backoff")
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
# 교정 명령 (12/17 유섭님 — 펌웨어 Core/Src/app.c cal_command · cal_ok 와 같은 형식 · 같은 범위 검사). 칸 차례 = report_decode.CAL_NAMES_ALL (칸 번호 01–0E)
CAL_ALL = tuple(report_decode.CAL_NAMES_ALL)   # 14칸 = 옛 8칸(CAL_OLD, 칸 01–08) + 12/17 새 6칸(CAL_NEW, 칸 09–0E)
CAL_OLD = tuple(report_decode.CAL_NAMES)
CAL_NEW = tuple(report_decode.CAL_NAMES_NEW)
CAL_SET = ("c_re_a", "c_re_b", "c_re_min", "visc_upas", "visc_s_k", "molar_gmol",
           "sdp_c_re_a", "sdp_c_re_b", "sdp_c_re_min", "q_start_m3h", "flow_src", "zero_mode")   # 여기서 바꿀 수 있는 칸 (목 · 입구 지름은 안 됨)
CAL_INT = ("flow_src", "zero_mode")            # 정수만 받는 칸 (유량에 쓸 센서 0 · 1 · 2 · 영점 방식 비트 0–15)
CAL_A_IDX = (CAL_ALL.index("c_re_a"), CAL_ALL.index("sdp_c_re_a"))   # C = a + b/Re 의 a (0 = 고정 C) — 바로 뒤 두 칸이 b · Re 최소 (HSC 식 · SDP810 식)
CAL_Q_FROM = CAL_ALL.index("sdp_c_re_min")     # 이 칸부터(0B–0E)는 저장 눈금으로 깎임 — 범위는 깎기 전 값으로 봄
CAL_MAX_FIELDS = 6                # LTE 명령 하나 = 1 + 5 × 칸 수 ≤ 31 B (계량기 명령 칸 32 B) — 칸이 더 많으면 명령 둘로 나눔 (cal_parts)
# 펌웨어 기본값 (Core/Src/meter.c meter_default_cfg · app.c cal_default) — 계량기 값을 아직 모를 때 · 범위 (app.c CAL_LO · CAL_HI)
CAL_DEF = (0.97739, -158.91, 1725.0, 4.0, 16.0, 13.18, 220.0, 27.228, 0.93671, -134.55, 1774.0, 0.0, 0.0, 15.0)
CAL_LO = (0.5, -5000.0, 100.0, 1.0, 3.0, 5.0, 20.0, 2.0, 0.5, -5000.0, 100.0, 0.0, 0.0, 0.0)
CAL_HI = (1.2, 5000.0, 100000.0, 30.0, 100.0, 40.0, 600.0, 100.0, 1.2, 5000.0, 60000.0, 1.0, 2.0, 15.0)
CAL_BETA_LO, CAL_BETA_HI = 0.05, 0.8
CAL_C_MIN, CAL_C_MAX = 0.5, 1.05  # meter.h METER_C_MIN · METER_C_MAX
CAL_RE_BIG = 1e6                  # '아주 큰 Re' — 여기서도 C 가 범위 안이어야 함
CAL_WHO_MAX, CAL_WHY_MAX = 64, 200   # 바꿀 것 파일의 who · why 글자 수 한도 (12/17 교정 이력)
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
LOCAL_NAMES = {"5f6d85a430cfc92a": "gasmeter-pcb3-3-01", "8d8c4436300e3ae7": "gasmeter-pcb3-3-02"}   # 3-3 2호 (12/17)
_ota_offers = {"key": None, "map": {}}   # offer.json 을 읽어 둔 것 (key = 파일 시각 · 크기 — 바뀌면 다시 읽음)
_ota_files = {}   # 파일 이름 → (파일 시각 · 크기, 내용 또는 None, 꼬리를 푼 것)
_ota_dev = {}     # 기기 → {offer_ms, req_ms, hold: [판, ms], fails: {판: 수}, st: 마지막 상태 보고, say: {…}, pct10}
_ota_eui = {}     # (기기, 파일 이름) → (파일 시각 · 크기, 파일 안에 그 기기 DevEUI 가 있나) (12/17)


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
             "rssi", "snr", "hex", "sdp810_pa"]   # sdp810_pa = 형식 3 (12/17) — 끝에 붙여 옛 파일 칸이 안 밀리게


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
                    row.get("total_nm3"), row.get("t_c"), row.get("state"), row.get("n"), row.get("rssi"), row.get("snr"), row.get("hex"),
                    row.get("sdp810_pa")])


# 이벤트 기록 (포트 9, 20 B, 12/1 유섭님): 조리 · 고갈 · 방출 · 누설이 끝날 때 하나. 풀기는 report_decode.decode_event.
# latest.json 의 기기마다 events = 최근 EVENTS_MAX 개 (시작 시각 순). 같은 기록(이벤트 순번 + 시작 시각)이 LoRa · LTE 로 또 오면
# 도착 시각만 보태고 한 번으로 셈. CSV 도 처음 온 한 번만.
EVENTS_MAX = 100
EVENT_HEAD = ["rx_time", "dev_eui", "name", "kind", "event_seq", "start", "end", "dur_s", "std_l", "act_l", "via", "hex",
              "text"]   # text = 읽는 글 (12/17 종류 8–11) — 끝에 붙여 옛 파일 칸이 안 밀리게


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
                    ev.get("std_l"), ev.get("act_l"), ev["via"], ev["hex"], ev.get("text")])


# ── 뒤에 보태기만 하는 기록 두 가지 (12/17 유섭님): 시각 맞춤 기록 · 교정 이력 ──
# 둘 다 한 줄씩 뒤에 보탬 (고치거나 지우지 않음). 못 써도 예외를 안 냄 — 기록 때문에 보고 받기가 막히지 않게 (로그 한 줄).
_note_lock = threading.Lock()   # 두 파일에 줄 보태기 — 안에서 다른 잠금을 안 잡으므로 _lock 안에서 불러도 됨
# 시각 맞춤 기록 lora/timesync-YYYY-MM-DD.csv (날짜 = 맥 날짜 · 첫 줄 = 칸 이름 · time = 맥 시각, 다른 CSV 와 같은 모양)
#   kind = sent    대답에 T 줄을 실음: reason = unsynced(계량기 시계가 안 맞음) · periodic(주기 — 시계 밀림 맞춤), path = udp · https,
#                  sent_unix = 실어 보낸 Unix 초
#   kind = stepped 계량기가 시계를 실제로 고쳤다고 알림 (이벤트 기록 종류 12 — 12/17 셋째 묶음, _ev_clock 이 처음 온 기록마다 한 줄):
#                  old_unix · new_unix(고치기 전 · 뒤 Unix 초) · diff_s(= 새 − 옛, 안 주면 계산), path = 그 알림이 온 길(lora · lte),
#                  reason = unsynced(앞 시계가 안 맞춘 시계) · drift(맞춰져 있던 시계가 밀림), unsynced_before(1 · 0) · set_via(계량기가 시각을 받은 길 lora · lte)
#                  · event_seq(그 이벤트 기록의 순번)
# 칸 unsynced_before · set_via · event_seq 는 12/17 셋째 묶음에 끝에 붙임. 그날 파일이 옛 칸 이름(10칸)으로 이미 시작됐으면 그 파일은 그대로 두고
# timesync-YYYY-MM-DD-c13.csv 에 씀 (_csv_day_path — 한 파일 안에서 칸 수가 안 섞이게. 다음 날부터는 다시 timesync-YYYY-MM-DD.csv)
TIMESYNC_HEAD = ["time", "dev_eui", "name", "kind", "reason", "path", "sent_unix", "old_unix", "new_unix", "diff_s",
                 "unsynced_before", "set_via", "event_seq"]
TIMESYNC_KINDS = ("sent", "stepped")
# 교정 이력 lora/cal-history.jsonl — 줄마다 {"ms", "time"(맥 시각 "YYYY-MM-DD HH:MM:SS +0900"), "eui", "name", "kind", …}. kind 와 그 줄의 칸은 _cal_hist_* 설명
CAL_HIST = os.path.join(LOG_DIR, "cal-history.jsonl")
_cal_hist_n = 0                 # 이 프로그램이 켜진 뒤 쓴 교정 이력 줄 수 (줄을 썼으면 latest.json 도 바로 남기려고 봄)
# 켜짐 · 펌웨어 판 이력 lora/boot-history.jsonl (12/17 셋째 묶음) — 교정 이력과 같은 줄 모양 · 뒤에 보태기만 함. kind 와 칸은 _ev_boot 설명
BOOT_HIST = os.path.join(LOG_DIR, "boot-history.jsonl")
_csv_head_seen = {}             # CSV 경로 → 그 파일의 첫 줄(칸 이름)이 지금 칸 이름과 같은가 (_csv_day_path)


def _csv_day_path(stem, head, lt):
    """하루 한 파일인 CSV 의 경로 <기록 폴더>/<stem>-YYYY-MM-DD.csv. 그 파일이 다른 칸 이름으로 이미 시작됐으면(칸을 늘린 날 하루)
    <stem>-YYYY-MM-DD-c<칸 수>.csv — 옛 파일은 안 건드림. _note_lock 안에서 부름"""
    day = time.strftime("%Y-%m-%d", lt)
    path = os.path.join(LOG_DIR, f"{stem}-{day}.csv")
    ok = _csv_head_seen.get(path)
    if ok is None:
        try:
            with open(path, encoding="utf-8-sig", newline="") as f:
                ok = next(csv.reader(f), None) == list(head)
        except FileNotFoundError:
            return path                      # 새로 만들 파일 (기억은 다음에 — 그때는 내가 쓴 칸 이름이 있음)
        except (OSError, ValueError):
            ok = False
        if len(_csv_head_seen) > 200:
            _csv_head_seen.clear()
        _csv_head_seen[path] = ok
    return path if ok else os.path.join(LOG_DIR, f"{stem}-{day}-c{len(head)}.csv")


def _timesync_note(eui, name, kind, now_ms=None, **fields):
    """시각 맞춤 기록 한 줄. fields 는 TIMESYNC_HEAD 의 칸 이름으로 (reason · path · sent_unix · old_unix · new_unix · diff_s ·
    unsynced_before · set_via · event_seq) — 안 준 칸은 빔.
    썼으면 True. 못 쓰거나 kind · 칸 이름이 틀려도 예외를 안 냄 (틀린 칸은 빼고 씀 · 로그 한 줄)."""
    try:
        now_ms = int(time.time() * 1000) if now_ms is None else now_ms
        if kind not in TIMESYNC_KINDS:
            raise ValueError(f"모르는 kind {kind!r}")
        extra = [k for k in fields if k not in TIMESYNC_HEAD[4:]]
        if extra:
            _say("시각 맞춤 기록: 모르는 칸은 안 씀 —", " ".join(extra))
        f_ = dict(fields)
        if f_.get("diff_s") is None and isinstance(f_.get("old_unix"), int) and isinstance(f_.get("new_unix"), int):
            f_["diff_s"] = f_["new_unix"] - f_["old_unix"]
        lt = time.localtime(now_ms / 1000)
        t = time.strftime("%Y-%m-%dT%H:%M:%S", lt) + ".%03d" % (now_ms % 1000)
        with _note_lock:
            os.makedirs(LOG_DIR, exist_ok=True)
            path = _csv_day_path("timesync", TIMESYNC_HEAD, lt)
            new = not os.path.exists(path)
            with open(path, "a", encoding="utf-8-sig" if new else "utf-8", newline="") as f:
                w = csv.writer(f)
                if new:
                    w.writerow(TIMESYNC_HEAD)
                w.writerow([t, eui, name, kind] + [f_.get(k) for k in TIMESYNC_HEAD[4:]])
        return True
    except Exception as e:
        _say("시각 맞춤 기록을 못 씀 —", type(e).__name__, e)
        return False


def _json_plain(x):
    """JSON 에 그대로 못 담는 수(NaN · 무한대)는 글로 — 줄마다 엄격한 JSON 이게 (계량기가 알린 값은 무엇이든 올 수 있음)"""
    if isinstance(x, float) and (x != x or x in (float("inf"), float("-inf"))):
        return "NaN" if x != x else ("Infinity" if x > 0 else "-Infinity")
    if isinstance(x, dict):
        return {str(k): _json_plain(v) for k, v in x.items()}
    if isinstance(x, (list, tuple)):
        return [_json_plain(v) for v in x]
    return x


def _cal_history_note(eui, name, kind, now_ms=None, **fields):
    """교정 이력 한 줄을 lora/cal-history.jsonl 끝에 보탬: {"ms", "time", "eui", "name", "kind", **fields} (fields 는 준 차례대로).
    교정 명령 쪽(_cal_hist_*)이 쓰고, 계량기가 알리는 다른 교정 일(영점 잡기 등)도 이 함수로 남길 것 — kind 는 새 이름으로.
    썼으면 True. 못 써도 예외를 안 냄 (로그 한 줄). 앞 줄이 쓰다 끊겨 줄바꿈이 없으면 줄바꿈부터 넣음(두 줄이 붙지 않게)."""
    global _cal_hist_n
    try:
        _jsonl_note(CAL_HIST, eui, name, kind, now_ms, fields)
        _cal_hist_n += 1
        return True
    except Exception as e:
        _say("교정 이력을 못 씀 —", type(e).__name__, e)
        return False


def _jsonl_note(path, eui, name, kind, now_ms, fields):
    """뒤에 보태기만 하는 이력 파일(교정 이력 · 켜짐 이력)에 한 줄: {"ms", "time", "eui", "name", "kind", **fields}. 못 쓰면 예외.
    앞 줄이 쓰다 끊겨 줄바꿈이 없으면 줄바꿈부터 넣음(두 줄이 붙지 않게) · 줄은 한 번에 쓰고 디스크까지 내림"""
    now_ms = int(time.time() * 1000) if now_ms is None else now_ms
    obj = {"ms": now_ms, "time": time.strftime("%Y-%m-%d %H:%M:%S %z", time.localtime(now_ms / 1000)), "eui": eui, "name": name, "kind": kind}
    obj.update({k: v for k, v in fields.items() if k not in obj})
    line = json.dumps(_json_plain(obj), ensure_ascii=False, allow_nan=False, separators=(",", ":"))
    with _note_lock:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "ab+") as f:
            f.seek(0, os.SEEK_END)
            cut = False
            if f.tell() > 0:
                f.seek(-1, os.SEEK_END)
                cut = f.read(1) != b"\n"
            f.write((b"\n" if cut else b"") + line.encode("utf-8") + b"\n")   # 한 번에 씀
            f.flush()
            os.fsync(f.fileno())


def _boot_history_note(eui, name, kind, now_ms=None, **fields):
    """켜짐 · 펌웨어 판 이력 한 줄을 lora/boot-history.jsonl 끝에 보탬 (12/17 셋째 묶음 — 다시 쓰지 않는 기록). 썼으면 True, 못 써도 예외를 안 냄"""
    try:
        _jsonl_note(BOOT_HIST, eui, name, kind, now_ms, fields)
        return True
    except Exception as e:
        _say("켜짐 이력을 못 씀 —", type(e).__name__, e)
        return False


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


# ── 이벤트 기록 종류 8–11 (12/17 유섭님 — 펌웨어 report.h · 풀기는 report_decode.decode_event) ──
# 종류마다 할 일은 아래 두 표에 올림 (새 종류는 함수를 하나씩 짜서 표에 보태면 됨 — 모르는 종류는 전처럼 줄만 남김):
#   EVENT_TEXT[종류] = fn(dec) → 읽는 글 (events 줄의 text 칸 · events CSV 의 text 칸 · 화면 로그)
#   EVENT_ACT[종류]  = fn(dev, eui, name, dec, via, now_ms) → 화면 로그에 덧붙일 글 또는 None (기기 칸 · 교정 이력 고치기). 처음 온 기록에만 부름
#   EVENT_QUIET[종류] = fn(dec) → True 면 화면 로그를 안 찍음 (한 시간마다 되풀이 등)
# 종류 8 · 9 (두 차압 센서 어긋남 · 둘 다 나쁨): 한 상태의 기록들(선 때 → 한 시간마다 → 풀림, 시작 시각이 같음)은 events 목록에서 한 줄로 묶음
#   — 줄의 단계 · 길이 · 순번을 고침 (종류 5 와 같은 방식, CSV 에는 받은 기록마다 한 줄). 기기 칸 sens 는 _sens_state 설명.
# 종류 10 (영점) → 기기 칸 zero_last · 교정 이력 zero · 원격 영점 명령의 끝(_zero_seen). 종류 11 (교정값 바뀜) → 교정 이력 cal_event.
CAL_EV_SEEN_MAX = 300      # 교정 이력에 적은 종류 10 · 11 기록의 (이벤트 순번, 시작 시각)을 기기마다 이만큼 기억 — events 목록(100개)에서 밀려난 뒤 다시 와도 한 번만
SENS_STALE_REPORTS = 180   # 서 있는 센서 상태: 그 기록 없이 새 1분 보고가 이만큼 이어지면 풀린 것으로 봄 (한 시간마다 와야 할 기록을 3번 놓침 = 다시 켜져 상태를 잊음)
SENS_KEYS = {report_decode.EV_SENS_MISMATCH: "mismatch", report_decode.EV_SENS_BAD: "both_bad"}


def _pa_text(x):
    return "값 없음" if x is None else f"{x:.2f} Pa"


def _dur_text(s):
    return f"{s} s" if s < 120 else f"{s // 60}분" if s < 7200 else f"{s / 3600:.1f}시간"


def _text_sens(dec):
    """종류 8 · 9: "두 차압 센서 어긋남 · 이어지는 중 60분 · HSC 40.00 Pa · SDP810 30.00 Pa · 유량에 쓰는 센서: 둘 중 작은 쪽" """
    s = dec["sens"]
    t = f"{dec['kind_name']} · {s['phase_name']}" + (f" {_dur_text(dec['dur_s'])}" if dec["dur_s"] else "")
    t += f" · HSC {_pa_text(s['dp_hsc_pa'])} · SDP810 {_pa_text(s['dp_sdp_pa'])}"
    if "used_name" in s:
        return t + f" · 유량에 쓰는 센서: {s['used_name']}"
    return t + " · 까닭: " + (", ".join(s.get("why_names") or []) or "없음")


def _text_zero(dec):
    """종류 10: "영점 잡음 · 켤 때 · SDP810 기준 · 없음 → 3.55 Pa · 잰 값 3.55 Pa · SDP810 -0.20 Pa · 흔들림 0.4 Pa" /
    "영점 안 잡음(흐름 있음) · 원격 명령 · 원격 명령(SDP810 기준) · -1.00 Pa 그대로 · SDP810 12.50 Pa" """
    z = dec["zero"]
    head = "영점 잡음" if z["ok"] else f"영점 안 잡음({z['result_name']})" if z["old_pa"] == z["new_pa"] else f"영점 잡음 — {z['result_name']}"
    pa = lambda x: "없음" if x is None else f"{x:.2f} Pa"
    t = f"{head} · {z['by_name']} · {z['method_name']} · " + (f"{pa(z['old_pa'])} 그대로" if z["old_pa"] == z["new_pa"] else f"{pa(z['old_pa'])} → {pa(z['new_pa'])}")
    if z["meas_pa"] is not None:
        t += f" · 잰 값 {z['meas_pa']:.2f} Pa"
    if z["sdp_pa"] is not None:
        t += f" · SDP810 {z['sdp_pa']:.2f} Pa"
    if z["spread_pa"] is not None:
        t += f" · 흔들림 {z['spread_pa']:.1f} Pa" + (" 이상" if z["spread_pa"] >= 25.4 else "")
    return t


def _text_cal(dec):
    """종류 11: "교정값 바뀜 · LTE 명령 · 바뀐 칸 c_re_a, q_start_m3h · c_re_a 0.5 → 1" / "교정값 명령 받음 · LoRa 명령 · 바뀐 칸 없음(같은 값)" """
    c = dec["cal"]
    if not c["changed"]:
        return f"교정값 명령 받음 · {c['via_name']} 명령 · 바뀐 칸 없음(같은 값)"
    t = f"교정값 바뀜 · {c['via_name']} 명령 · 바뀐 칸 " + (", ".join(c["changed_fields"]) or "0x%04X" % c["changed"])
    if c["old"] is not None and c["new"] is not None:
        t += f" · {c['field_name'] or '칸 %d' % c['field']} {c['old']:.6g} → {c['new']:.6g}"
    return t


def _sens_pub(dev, now_ms):
    """기기 칸 sens 를 다시 정함 (잠금 안에서 부름): 서 있는 상태가 있으면 그것 — 둘 다 서 있으면 '둘 다 나쁨'(both_bad)이 이김 —, 없으면 ok.
      state        "ok" · "mismatch"(종류 8 두 센서 어긋남) · "both_bad"(종류 9 둘 다 나쁨)
      since_unix   그 상태가 선 때 (계량기 Unix 초) — ok 면 풀린 때 (기록의 시작 + 길이 · 기록 없이 풀린 것으로 본 경우는 맥 시각)
      dp_hsc_pa · dp_sdp_pa  그 기록의 마지막 1분 평균 차압 (없으면 None)
      used · used_name (종류 8 — 유량에 쓰는 센서) / why · why_names (종류 9 — 까닭)
      phase · phase_name(0 선 때 · 1 이어지는 중 · 2 풀림) · dur_s(선 뒤 지난 초) · event_seq · rx_ms(맥이 받은 시각) · via
      ok 일 때: was("mismatch" · "both_bad" — 방금 풀린 상태) · was_since_unix · cleared_by("event" 풀림 기록 · "stale" 기록이 오래 안 옴)"""
    st = dev.get("sens_st") if isinstance(dev.get("sens_st"), dict) else {}
    recs = {k: st[k] for k in ("both_bad", "mismatch") if isinstance(st.get(k), dict)}
    if not recs:
        return
    was = (dev.get("sens") or {}).get("state") if isinstance(dev.get("sens"), dict) else None
    act = next((k for k in ("both_bad", "mismatch") if k in recs and recs[k].get("active")), None)
    keep = ("dp_hsc_pa", "dp_sdp_pa", "used", "used_name", "why", "why_names", "phase", "phase_name", "dur_s", "event_seq", "rx_ms", "via")
    if act:
        r = recs[act]
        dev["sens"] = dict({"state": act, "since_unix": r.get("since_unix")}, **{k: r[k] for k in keep if k in r})
    else:
        k, r = max(recs.items(), key=lambda kv: (kv[1].get("rx_ms") or 0, kv[1].get("cleared_unix") or 0))   # 가장 나중에 풀린 것
        dev["sens"] = dict({"state": "ok", "since_unix": r.get("cleared_unix")}, **{x: r[x] for x in keep if x in r},
                           was=k, was_since_unix=r.get("since_unix"), cleared_by=r.get("cleared_by"))
    now = dev["sens"]["state"]
    if now != was and isinstance(dev.get("track"), dict):
        text = {"ok": "차압 센서 상태 풀림", "mismatch": "두 차압 센서(HSC · SDP810) 어긋남", "both_bad": "차압 센서 둘 다 나쁨"}[now]
        _track_event(dev["track"], now_ms, "sens_" + now, text)


def _sens_state(dev, dec, via, now_ms):
    """처음 받은 종류 8 · 9 기록 하나로 기기의 센서 상태를 고침. 받아들였으면 True (늦게 온 옛 기록 — 이벤트 순번이 앞 — 이면 False). 잠금 안에서 부름.
    종류마다 따로 둠 (기기 칸 sens_st = {"mismatch": {…}, "both_bad": {…}} — active · since_unix · … · quiet_n) → 합친 것이 기기 칸 sens (_sens_pub).
    단계 0 · 1 = 서 있음, 2 = 풀림. 계량기가 다시 켜지면 상태를 잊고(풀림 기록 없음) 이어지면 새 '선 때'가 옴 → 같은 종류의 새 기록이 옛 것을 덮음."""
    key = SENS_KEYS[dec["kind"]]
    st = dev.get("sens_st")
    if not isinstance(st, dict):
        st = dev["sens_st"] = {}
    cur = st.get(key) if isinstance(st.get(key), dict) else None
    seq = dec["event_seq"]
    if cur and isinstance(cur.get("event_seq"), int) and -EVSEQ_RESET < _evseq_d(seq, cur["event_seq"]) <= 0:
        return False
    s = dec["sens"]
    rec = dict({k: v for k, v in s.items()}, active=s["phase"] != 2, since_unix=dec["start_unix"], dur_s=dec["dur_s"], event_seq=seq,
               rx_ms=now_ms, via=via, quiet_n=0)
    if not rec["active"]:
        rec.update(cleared_unix=dec["end_unix"], cleared_by="event")
    st[key] = rec
    _sens_pub(dev, now_ms)
    return True


def _sens_quiet(dev, now_ms):
    """새 1분 보고가 하나 올 때마다: 서 있는 센서 상태인데 그 기록 없이 SENS_STALE_REPORTS 개째면 풀린 것으로 봄
    (서 있는 동안은 한 시간마다 기록이 옴 — 계량기가 다시 켜져 상태를 잊으면 '풀림' 기록이 안 오므로)"""
    st = dev.get("sens_st")
    if not isinstance(st, dict):
        return
    hit = False
    for key, r in st.items():
        if not isinstance(r, dict) or not r.get("active"):
            continue
        r["quiet_n"] = int(r.get("quiet_n") or 0) + 1
        if r["quiet_n"] >= SENS_STALE_REPORTS:
            r.update(active=False, cleared_unix=now_ms // 1000, cleared_by="stale", rx_ms=now_ms)
            hit = True
            _ota_log(f"센서 상태: {dev.get('name')} {key} 기록이 1분 보고 {SENS_STALE_REPORTS}개 동안 안 옴 — 풀린 것으로 봄")
    if hit:
        _sens_pub(dev, now_ms)


def _sens_open_row(evs, dec):
    """dec(종류 8 · 9)가 이을 줄: 같은 종류 · 같은 '선 때'(시작 시각)의 줄. 없으면 None"""
    for e in evs:
        if e.get("kind") == dec["kind"] and e.get("start_unix") == dec["start_unix"] and isinstance(e.get("event_seq"), int) \
                and abs(_evseq_d(dec["event_seq"], e["event_seq"])) < EVSEQ_RESET:
            return e
    return None


def _ev_new(dev, key, dec, with_crc=False):
    """이 기록을 처음 처리하는 것인가 — (이벤트 순번, 시작 시각)을 기기 칸 key 에 CAL_EV_SEEN_MAX 개까지 기억 (다시 켜도 이어 감).
    events 목록(100개)에서 밀려난 뒤 계량기가 다시 보내도 이력 · 기록 파일에 한 번만 남게. 잠금 안에서 부름.
    with_crc (12/17 셋째 묶음 종류 12–14): 기록 바이트의 CRC(dec["crc"] — _event_act 가 붙임)도 같이 견줌 — 다시 보낸 기록은 바이트가 같음.
    플래시를 지워 이벤트 순번이 0 부터 다시 시작한 계량기의 켜짐 기록(순번 0 · 안 맞춘 시계의 같은 2000년 초)을 옛 기록으로 잘못 버리지 않게"""
    seen = dev.get(key)
    if not isinstance(seen, list):
        seen = dev[key] = []
    k = [dec["event_seq"], dec["start_unix"]] + ([dec["crc"]] if with_crc and isinstance(dec.get("crc"), int) else [])
    if k in seen:
        return False
    seen.append(k)
    del seen[:-CAL_EV_SEEN_MAX]
    return True


def _cal_ev_new(dev, dec):
    """종류 10 · 11 기록을 교정 이력에 처음 적는 것인가 — 기기 칸 cal_ev_seen. 잠금 안에서 부름"""
    return _ev_new(dev, "cal_ev_seen", dec)   # (순번, 시각)만 — 12/17 둘째 묶음에 적어 둔 목록과 같은 모양


def _hist_fields(d):
    """풀어 낸 묶음을 교정 이력 줄에 옮길 때: 줄 머리 칸과 이름이 겹치는 것은 뺌 (_cal_history_note 의 인자 이름과도 안 부딪히게)"""
    return {k: v for k, v in d.items() if k not in ("ms", "time", "eui", "name", "kind", "now_ms")}


def _ev_thr(dev, eui, name, dec, via, now_ms):
    done = _thr_seen(dev, eui, dec, via, now_ms)
    return "페이지에서 보낸 값 들어감" if done else None


def _ev_batt(dev, eui, name, dec, via, now_ms):
    _batt_state(dev, dec, via, now_ms)
    return None


def _ev_sens(dev, eui, name, dec, via, now_ms):
    _sens_state(dev, dec, via, now_ms)
    return None


def _ev_zero(dev, eui, name, dec, via, now_ms):
    """종류 10: 기기 칸 zero_last(가장 새 영점 기록 — 풀어 낸 칸 + start_unix · event_seq · rx_ms · via · text) · 원격 영점 명령의 끝 · 교정 이력 zero 한 줄"""
    if not _cal_ev_new(dev, dec):
        return None
    z = dec["zero"]
    last = dev.get("zero_last") if isinstance(dev.get("zero_last"), dict) else None
    if not (last and isinstance(last.get("event_seq"), int) and -EVSEQ_RESET < _evseq_d(dec["event_seq"], last["event_seq"]) <= 0):
        dev["zero_last"] = dict(z, start_unix=dec["start_unix"], event_seq=dec["event_seq"], rx_ms=now_ms, via=via, text=_text_zero(dec))
    cmd = _zero_seen(dev, eui, dec, via, now_ms)
    line = dict(event_seq=dec["event_seq"], start_unix=dec["start_unix"], start=_iso(dec["start_unix"]))
    line.update(_hist_fields(z), text=_text_zero(dec), via=via, **({"command": cmd} if cmd else {}))   # 풀어 낸 칸은 있는 대로 다 (펌웨어가 칸을 늘려도)
    _cal_history_note(eui, name, "zero", now_ms, **line)
    return "원격 영점 명령의 결과" if cmd else None


def _ev_cal(dev, eui, name, dec, via, now_ms):
    """종류 11: 교정 이력 cal_event 한 줄 (계량기가 명령 05 를 받아들인 때 · 바뀐 칸 · 가장 낮은 칸의 앞 · 새 값)"""
    if not _cal_ev_new(dev, dec):
        return None
    c = dec["cal"]
    _cal_history_note(eui, name, "cal_event", now_ms, event_seq=dec["event_seq"], start_unix=dec["start_unix"], start=_iso(dec["start_unix"]),
                      changed=c["changed"], changed_fields=c["changed_fields"], field=c["field"], field_name=c["field_name"],
                      cmd_via=c["via"], cmd_via_name=c["via_name"], old=c["old"], new=c["new"], text=_text_cal(dec), via=via)
    return None


# ── 이벤트 기록 종류 12–14 (12/17 셋째 묶음 — 펌웨어 둘째 묶음 report.h · proto_B 1절, 풀기는 report_decode.decode_event) ──
# 종류 12 시계 맞춤 → 시각 맞춤 기록 stepped 한 줄 · 기기 칸 clock_last · (앞 시계가 안 맞춘 시계였으면) 그 켜짐의 1분 보고 시각 고치기 (_tfix_*)
# 종류 13 켜짐 → 켜짐 이력 boot-history.jsonl · 기기 칸 boot · fw
# 종류 14 LTE 연결 요약 → 기기 칸 lte_sum · lte-summary-날짜.csv
# 셋 다 계량기가 같은 기록을 두 번 보낼 수 있음 (연결이 열려 있을 때 바로 한 줄 + 링의 '안 보냄' 칸으로 또) → (이벤트 순번, 시작 시각)으로 한 번만 (_ev_new)
Y2K_S = 946684800          # 2000-01-01 00:00:00 UTC — 전원이 완전히 나갔다 온 RTC 가 시작하는 값 (안 맞춘 시계 = 이 값 + 켜진 뒤 흐른 초)
BOOT_FAULT = {1: "Error_Handler", 2: "HardFault", 3: "NMI", 4: "abort"}
BOOT_ABNORMAL = (2, 3)     # 켠 까닭: 워치독 · 오류 — 로그에 '이상 재시작'
CLOCK_SET_VIA = {1: "lora", 2: "lte"}   # 시각 맞춤 기록 set_via 칸 (계량기가 시각을 받은 길)
LTE_SUM_HEAD = ["time", "dev_eui", "name", "event_seq", "start", "fails", "streak", "backoff_step", "backoff_h", "periodic", "backoff_on", "udp",
                "last_code", "last_code_name", "last_data", "last_data_name", "last_err", "csq", "dbm", "on_s", "via", "text"]


def _secs_text(s):
    s = abs(int(s))
    return f"{s}초" if s < 120 else f"{s // 60}분" if s < 7200 else f"{s / 3600:.1f}시간" if s < 172800 else f"{s / 86400:.1f}일"


def _text_clock(dec):
    """종류 12: "시계 맞춤 · 12초 앞으로 · LTE" / "시계 맞춤 · 37초 뒤로 · LoRa" / "시계 맞춤 · 안 맞춘 시계였음(켜진 지 5분) · LTE" """
    c = dec["clock"]
    if c["unsynced_before"]:
        up = c["old_unix"] - Y2K_S
        return "시계 맞춤 · 안 맞춘 시계였음" + (f"(켜진 지 {_secs_text(up)})" if 0 <= up < 3650 * 86400 else "") + f" · {c['via_name']}"
    d = c["step_s"]
    return f"시계 맞춤 · {_secs_text(d)} {'앞으로' if d > 0 else '뒤로'} · {c['via_name']}"


def _boot_cause_text(b, cause, name):
    if cause != 3:
        return name
    t = "오류" + (f"({BOOT_FAULT.get(b['fault_code'], '코드 %d' % b['fault_code'])})" if b["fault_code"] else "")
    return t + (f" · 주소 0x{b['fault_pc']:08X}" if b["fault_pc"] else "")


def _text_boot(dec):
    """종류 13: "켜짐 · 전원 · 판 6B239F2B" / "켜짐 · 워치독 · 이어진 이상 재시작 2번 · LTE 표식 남음(실패로 셈 · 이어서 1번) · 판 6941F2A0" /
    "켜져 있음(주기) · 켠 까닭 오류(HardFault) · 주소 0x0800C1A4 · 이어진 이상 재시작 1번 · 링 못 씀 · 판 6941F2A0" """
    b = dec["boot"]
    if b["periodic"]:
        t = "켜져 있음(주기) · 켠 까닭 " + _boot_cause_text(b, b["boot_cause"], b["boot_cause_name"])
    else:
        t = "켜짐 · " + _boot_cause_text(b, b["reason"], b["reason_name"])
    if b["abnormal_streak"]:
        t += f" · 이어진 이상 재시작 {b['abnormal_streak']}번"
    if b["lte_mark"]:
        t += " · LTE 표식 남음(" + ("실패로 셈" if b["lte_mark_counted"] else "안 셈") + (f" · 이어서 {b['lte_mark_run']}번" if b["lte_mark_run"] else "") + ")"
    if b["ring_dead"]:
        t += " · 링 못 씀"
    if b["ota_trial"]:
        t += " · 원격 갱신 시험 중"
    return t + f" · 판 {b['fw_version']:08X}"


def _text_lte(dec):
    """종류 14: "LTE 요약 · 실패 3번 · 마지막 망 등록 안 됨 · 신호 14 · 간격 4시간 · 켜 둔 6분" /
    "LTE 요약 · 실패 5번 · 마지막 연결 끊김(오류 3) · 신호 17 · 간격 6시간 · 켜 둔 19분" / "LTE 요약(주기) · 실패 없음 · 신호 모름 · 켜 둔 48분" """
    s = dec["lte"]
    t = "LTE 요약" + ("(주기)" if s["periodic"] else "") + (f" · 실패 {s['fails']}번" if s["fails"] else " · 실패 없음")
    if s["streak"] and s["streak"] != s["fails"]:
        t += f"(이어서 {s['streak']}번)"
    if s["last_code"] is not None:
        if s["last_code"] == report_decode.LTE_CODE_MARK:
            t += f" · 마지막 LTE 중 재시작(켠 까닭 {s['last_data_name']})"
        elif s["last_code"] == 0 and s["last_data"]:
            t += f" · 마지막 {s['last_data_name']}" + (f"(오류 {s['last_err']})" if s["last_err"] else "")
        else:
            t += f" · 마지막 {s['last_code_name']}" + (f"(거절 사유 {s['last_err']})" if s["last_err"] else "")
    t += " · 신호 " + ("모름" if s["dbm"] is None else str(s["csq"]))
    if s["backoff_on"]:
        t += f" · 간격 {s['backoff_h']}시간" if s["backoff_h"] else f" · 간격 단계 {s['backoff_step']}"
    return t + f" · 켜 둔 {_secs_text(s['on_s'])}"


def _ev_newer(dec, last):
    """dec 가 기기 칸에 둔 마지막 기록(last)보다 새 기록인가 — 늦게 온 옛 기록으로 기기 칸(boot · fw · lte_sum · clock_last)을 안 되돌리게.
    차례는 이벤트 순번으로 봄. 순번이 같거나 조금(EVSEQ_RESET 안) 뒤로 간 기록은 옛 기록 — 다만 순번을 다시 센 계량기(플래시 지움)일 수 있어:
      · 순번이 같은데 여기까지 왔으면 바이트가 다른 기록(같은 기록이 또 온 것은 앞에서 걸러짐) → 새것
      · 두 시각이 다 맞는 시계이고 dec 가 2분 넘게 뒤면 → 새것
    안 맞춘 시계(2000년)로 순번이 조금 뒤로 간 것은 못 가림 → 옛 기록으로 봄 (그 뒤 순번이 앞지르거나 시계를 맞춘 기록이 오면 따라감)"""
    if not (isinstance(last, dict) and isinstance(last.get("event_seq"), int)):
        return True
    d = _evseq_d(dec["event_seq"], last["event_seq"])
    if d > 0 or d <= -EVSEQ_RESET or d == 0:
        return True
    ta, tb = dec.get("start_unix"), last.get("start_unix")
    return isinstance(ta, int) and isinstance(tb, int) and min(ta, tb) >= ACK_RTC_MIN and ta > tb + 120


# ── 안 맞춘 시계로 만든 1분 보고의 시각 고치기 (12/17 셋째 묶음 유섭님 — 종류 12 가 '앞 시계가 안 맞춘 시계였음'으로 올 때) ──
# 전원이 완전히 나갔다 온 계량기는 시계를 맞출 때까지 RTC 가 2000-01-01 + 켜진 뒤 흐른 초 → 그동안의 1분 보고는 TIME_UNSYNCED 표시와 2000년 시각으로 옴.
# 종류 12 가 앞(old) → 새(new) 시각을 알리면 그 켜짐에 만든 기록의 맞는 시각 = unix_s + (new − old).
# 어느 기록이 '그 켜짐'의 것인가 — 조심스럽게 (틀리게 고치느니 안 고침. 켜졌다 꺼지기를 되풀이하면 앞 켜짐의 기록도 같은 2000년 시각대라 시각만으로는 못 가림):
#   ① 맞춘 자리(순번): 맞춘 뒤 첫 1분 보고 = TIME_UNSYNCED 가 없고 시각이 new − 2 … new + TFIX_NEXT_S 인 보고 (분 경계가 새 시계로 옮겨져 60초 안에 나옴).
#      그 보고의 순번 − 1 이 맞추기 바로 앞 기록. 그 보고에 BOOT(켠 뒤 첫 기록) 표시가 있으면 맞추기 앞에 만든 기록이 없는 것 → 고칠 것 없음.
#      이 보고가 올 때까지는 아무것도 안 고침 (LTE 한 시간 묶음이면 다음 묶음까지 기다릴 수 있음).
#   ② 거기서 순번이 하나씩 이어지는 대로 뒤로: TIME_UNSYNCED 표시 · unix_s ≤ old · > old − 8일 · 뒤로 갈수록 시각이 같거나 작음 ·
#      첫 칸은 old 에서 TFIX_ADJ_S 안. BOOT 표시가 있는 기록까지 고치고 멈춤 (그 앞은 다른 켜짐 — 시계가 다른 값에서 다시 시작했음).
#      순번이 비면 거기서 기다림 — 빈 순번의 기록이 나중에 오면(밀린 기록 · 다시 보냄) 이어서 고침.
#   종류 12 가 기록보다 먼저 와도(LTE: 첫 요청의 대답 T 줄로 맞추고 바로 종류 12, 밀린 기록은 그 뒤에 오래된 것부터) 나중에 와도 됨.
# 원래 값은 안 건드림: CSV(날짜.csv · lte-날짜.csv)의 줄 · recent 줄의 unix_s 는 그대로. 고친 것은
#   · latest.json 의 recent · last 줄에 unix_fix_s(정수) · time_fixed: true · fix_ms(고친 맥 시각 — 페이지 서버가 그 줄을 다시 넘기게)
#   · lora/timefix-YYYY-MM-DD.csv 에 고친 기록마다 한 줄 (날짜 = 고친 날): time, dev_eui, name, seq, unix_s(원래), unix_fix_s, diff_s, event_seq(그 종류 12)
#     — recent(4시간치)에서 밀려난 기록도 여기에는 남음 (밀린 기록이 많을 때)
# 기기 칸 timefix = {"fixes": [최근 TFIX_KEEP 개], "pend": [아직 못 고친 안 맞춘 기록]}
#   fixes[i] = {event_seq, old_unix, new_unix, diff_s, rx_ms, via, state, hi, lo, lo_unix, n, runs, end}
#     state  "wait"(맞춘 뒤 첫 보고를 기다림) · "open"(고치는 중 — 빈 순번을 기다림) · "done"(BOOT 까지 다 고침 · 더 못 감) · "none"(고칠 것 없음 · 못 고침 — end 에 까닭)
#     hi = 맞추기 바로 앞 기록의 순번 · lo · lo_unix = 지금까지 고친 가장 앞 기록 · n = 고친 수 · runs = 고친 기록 [[처음 순번, 처음 시각, 개수], …] (60초 간격으로 이어진 묶음)
#   pend[i] = [처음 순번, 처음 unix_s, 개수, 첫 기록에 BOOT 이 있나, 마지막으로 보탠 맥 초] — 순번 +1 · 시각 +60초로 이어지는 기록을 한 칸에 (BOOT 기록은 늘 새 칸의 처음)
# 고친 뒤 같은 기록이 다시 오면(recent 밖 — 새 줄로 저장됨) runs 로 알아보고 같은 값을 닮. 순번을 다시 센 기기(_ack_note 의 reset)는 기다리던 것 · runs 를 버림.
# 한계: 한 시간에 한 줄만 오는 판(링 못 씀)은 순번이 안 이어져 못 고침 · 맞춘 뒤 첫 보고가 영영 안 오면 못 고침 · 이벤트 기록(종류 13 등)의 2000년 시각은 안 고침.
TFIX_WIN_S = 8 * 24 * 3600     # 맞춘 때에서 이보다 앞선 기록은 안 고침 · 이보다 오래 기다린 것은 버림
TFIX_NEXT_S = 80               # 맞춘 뒤 첫 1분 보고는 new 에서 이 안 (다음 분 경계 60초 + 여유)
TFIX_ADJ_S = 150               # 맞추기 바로 앞 기록은 old 에서 이 안 (1분 + 여유)
TFIX_KEEP = 8
TFIX_PEND_MAX = 4000           # 기다리는 칸 수 한도 (이어진 기록은 한 칸이라 보통 몇 칸)
TIMEFIX_HEAD = ["time", "dev_eui", "name", "seq", "unix_s", "unix_fix_s", "diff_s", "event_seq"]


def _tfix_state(dev):
    tf = dev.get("timefix")
    if not isinstance(tf, dict):
        tf = dev["timefix"] = {}
    for k in ("fixes", "pend"):
        if not isinstance(tf.get(k), list):
            tf[k] = []
    return tf


def _tfix_unsynced(row):
    return "TIME_UNSYNCED" in (row.get("flag_names") or [])


def _tfix_pend_find(pend, seq, unix_s=None):
    """기다리는 기록에서 순번 seq (unix_s 를 주면 시각도 같은 것) → (칸 번호, 칸 안 차례) 또는 None. 나중에 보탠 칸부터 봄"""
    for i in range(len(pend) - 1, -1, -1):
        r = pend[i]
        off = (seq - r[0]) & 0xFFFF
        if off < r[2] and (unix_s is None or r[1] + 60 * off == unix_s):
            return i, off
    return None


def _tfix_pend_add(pend, seq, unix_s, boot, now_ms):
    """안 맞춘 시계로 만든 1분 보고 하나를 기다리는 기록에 보탬 (이미 있으면 안 보탬). 앞 칸에 순번 · 60초로 이어지면 그 칸을 늘림"""
    now_s = now_ms // 1000
    if _tfix_pend_find(pend, seq, unix_s) is not None:
        return
    if pend and now_s - pend[0][4] > TFIX_WIN_S:
        pend[:] = [r for r in pend if now_s - r[4] <= TFIX_WIN_S]   # 8일 넘게 기다린 칸은 버림
    for r in reversed(pend[-16:]):
        if not boot and (r[0] + r[2]) & 0xFFFF == seq and r[1] + 60 * r[2] == unix_s:
            r[2] += 1
            r[4] = now_s
            return
        if not r[3] and (r[0] - 1) & 0xFFFF == seq and r[1] - 60 == unix_s:   # 새것부터 거꾸로 올 때 (그 칸의 첫 기록이 BOOT 이면 그 앞은 다른 켜짐)
            r[0], r[1], r[2], r[3], r[4] = seq, unix_s, r[2] + 1, 1 if boot else 0, now_s
            return
    pend.append([seq, unix_s, 1, 1 if boot else 0, now_s])
    del pend[:-TFIX_PEND_MAX]


def _csv_timefix(eui, name, fx, got, now_ms):
    """고친 기록들을 lora/timefix-YYYY-MM-DD.csv 에 한 줄씩 (got = [(순번, 원래 unix_s), …]). 못 써도 예외를 안 냄 (로그 한 줄)"""
    try:
        lt = time.localtime(now_ms / 1000)
        t = time.strftime("%Y-%m-%dT%H:%M:%S", lt) + ".%03d" % (now_ms % 1000)
        with _note_lock:
            os.makedirs(LOG_DIR, exist_ok=True)
            path = _csv_day_path("timefix", TIMEFIX_HEAD, lt)
            new = not os.path.exists(path)
            with open(path, "a", encoding="utf-8-sig" if new else "utf-8", newline="") as f:
                w = csv.writer(f)
                if new:
                    w.writerow(TIMEFIX_HEAD)
                w.writerows([t, eui, name, s, u, u + fx["diff_s"], fx["diff_s"], fx["event_seq"]] for s, u in got)
        return True
    except Exception as e:
        _say("시각 고침 기록을 못 씀 —", type(e).__name__, e)
        return False


def _tfix_mark(row, diff, now_ms):
    row.update(unix_fix_s=row["unix_s"] + diff, time_fixed=True, fix_ms=now_ms)


def _tfix_walk(dev, eui, name, fx, now_ms):
    """고치는 중인 것(fx, state open) 하나를 기다리는 기록으로 더 나아가 봄 — 위 ② 설명. 이번에 고친 기록 수. 잠금(_lock) 안에서 부름"""
    if fx.get("state") != "open" or not isinstance(fx.get("hi"), int):
        return 0
    pend = _tfix_state(dev)["pend"]
    old, diff = fx["old_unix"], fx["diff_s"]
    floor = old - TFIX_WIN_S
    first = not fx.get("n")
    q = fx["hi"] if first else (fx["lo"] - 1) & 0xFFFF
    prev_u = old if first else fx["lo_unix"]
    got, end = [], None
    while end is None:
        hit = _tfix_pend_find(pend, q)
        if hit is None:
            break                                    # 그 순번의 기록이 아직 안 옴 — 기다림
        i, off = hit
        r = pend[i]
        u = r[1] + 60 * off
        if u > prev_u or (first and not got and old - u > TFIX_ADJ_S):
            end = "시각이 안 이어짐"                  # 순번은 이어지는데 시각이 뒤보다 늦거나 · 맞춘 때에서 너무 멂 — 다른 켜짐의 기록일 수 있음
            break
        if u <= floor:
            end = "8일보다 앞선 기록"
            break
        a = max(0, (floor - r[1]) // 60 + 1) if r[1] <= floor else 0      # 이 칸에서 고칠 가장 앞 차례 (8일 창 안)
        got.extend(((r[0] + j) & 0xFFFF, r[1] + 60 * j) for j in range(off, a - 1, -1))
        fx.setdefault("runs", []).append([(r[0] + a) & 0xFFFF, r[1] + 60 * a, off - a + 1])
        rest = ([[r[0], r[1], a, r[3], r[4]]] if a > 0 else []) + \
               ([[(r[0] + off + 1) & 0xFFFF, r[1] + 60 * (off + 1), r[2] - off - 1, 0, r[4]]] if off < r[2] - 1 else [])
        pend[i:i + 1] = rest                         # 고친 기록은 기다리는 기록에서 뺌
        if a > 0:
            end = "8일보다 앞선 기록"
        elif r[3]:
            end = "켠 뒤 첫 기록(BOOT)까지"
        else:
            q, prev_u = (r[0] - 1) & 0xFFFF, r[1]
    if got:
        want = set(got)
        rows = list(dev.get("recent") or []) + [dev.get("last")]
        for row in rows:
            if isinstance(row, dict) and row.get("port") == 1 and (row.get("seq"), row.get("unix_s")) in want and _tfix_unsynced(row):
                _tfix_mark(row, diff, now_ms)
        fx["n"] = int(fx.get("n") or 0) + len(got)
        fx["lo"], fx["lo_unix"] = got[-1]
        fx["fix_ms"] = now_ms
        _csv_timefix(eui, name, fx, got, now_ms)
        _say(f"시각 고침: {name} 1분 보고 #{got[-1][0]}–#{got[0][0]} {len(got)}개 · {diff:+d}초 (시계 맞춤 이벤트 #{fx['event_seq']})")
    if end is not None:
        fx["state"] = "done" if fx.get("n") else "none"
        fx["end"] = end
    return len(got)


def _tfix_next(fx, row):
    """맞춘 뒤 첫 1분 보고(위 ①)인지 봄: 맞으면 fx 의 맞춘 자리(hi)를 정함. row = TIME_UNSYNCED 가 없는 1분 보고 줄"""
    if fx.get("state") not in ("wait", "open") or fx.get("n"):
        return
    u, seq = row.get("unix_s"), row.get("seq")
    if not isinstance(u, int) or not isinstance(seq, int) or not fx["new_unix"] - 2 <= u <= fx["new_unix"] + TFIX_NEXT_S:
        return
    hi = (seq - 1) & 0xFFFF
    if isinstance(fx.get("hi"), int) and _evseq_d(hi, fx["hi"]) >= 0:
        return                                       # 더 앞의 보고를 이미 앎 (창 안에 두 개가 들 수 있음 — 순번이 앞선 쪽이 첫 보고)
    fx["hi"] = hi
    if "BOOT" in (row.get("flag_names") or []):
        fx.update(state="none", end="맞춘 뒤 첫 보고가 켠 뒤 첫 기록(BOOT) — 맞추기 앞에 만든 기록이 없음")
    else:
        fx["state"] = "open"


def _tfix_start(dev, eui, name, dec, via, now_ms):
    """처음 받은 종류 12(앞 시계가 안 맞춘 시계) 하나 → 고칠 것을 기기 칸 timefix 에 올리고 지금 가진 기록으로 고쳐 봄. 고친 수. 잠금 안에서 부름"""
    c = dec["clock"]
    if c["new_unix"] < ACK_RTC_MIN:
        _say(f"시각 고침: {name} 시계 맞춤 이벤트 #{dec['event_seq']} 의 새 시각이 이상함({c['new_unix']}) — 안 고침")
        return 0
    tf = _tfix_state(dev)
    fx = {"event_seq": dec["event_seq"], "old_unix": c["old_unix"], "new_unix": c["new_unix"], "diff_s": c["new_unix"] - c["old_unix"],
          "rx_ms": now_ms, "via": via, "state": "wait", "hi": None, "n": 0}
    tf["fixes"].append(fx)
    del tf["fixes"][:-TFIX_KEEP]
    rows = [r for r in dev.get("recent") or [] if isinstance(r, dict) and r.get("port") == 1 and isinstance(r.get("seq"), int)
            and isinstance(r.get("unix_s"), int)]
    for r in rows:                                   # 이 기능 전부터 받아 둔 안 맞춘 기록도 (아직 안 고친 것만)
        if _tfix_unsynced(r) and not r.get("time_fixed"):
            _tfix_pend_add(tf["pend"], r["seq"], r["unix_s"], "BOOT" in (r.get("flag_names") or []), r.get("rx_ms") or now_ms)
    for r in rows:                                   # 맞춘 뒤 첫 보고가 먼저 와 있으면 (LoRa 로 매분 오는 기기)
        if not _tfix_unsynced(r):
            _tfix_next(fx, r)
    return _tfix_walk(dev, eui, name, fx, now_ms)


def _tfix_row(dev, eui, name, row, now_ms):
    """처음 받은 1분 보고 줄 하나 (recent 에 넣은 뒤 부름): 안 맞춘 기록이면 기다리는 기록에 보태고 · 고치는 중인 것을 나아가 봄,
    맞은 기록이면 '맞춘 뒤 첫 보고'인지 봄. 예외를 안 냄 — 보고 받기는 그대로. 잠금(_lock) 안에서 부름"""
    try:
        tf = dev.get("timefix") if isinstance(dev.get("timefix"), dict) else None
        seq, u = row.get("seq"), row.get("unix_s")
        if not isinstance(seq, int) or not isinstance(u, int):
            return
        if tf and tf.get("fixes"):
            for fx in tf["fixes"]:                   # 8일 넘게 기다린 것은 그만둠 · 다시 온 기록을 알아보는 것(runs)도 8일까지만
                if now_ms - (fx.get("rx_ms") or now_ms) > TFIX_WIN_S * 1000:
                    if fx.get("state") in ("wait", "open"):
                        fx.update(state="done" if fx.get("n") else "none", end="8일 넘게 기다림")
                    fx.pop("runs", None)
        if not _tfix_unsynced(row):
            for fx in (tf or {}).get("fixes") or []:
                was = fx.get("hi")
                _tfix_next(fx, row)
                if fx.get("hi") != was:
                    _tfix_walk(dev, eui, name, fx, now_ms)
            return
        tf = _tfix_state(dev)
        for fx in reversed(tf["fixes"]):             # 이미 고친 기록이 다시 옴 (recent 에서 밀려난 뒤 — 새 줄로 들어왔음)
            for r in fx.get("runs") or []:
                off = (seq - r[0]) & 0xFFFF
                if off < r[2] and r[1] + 60 * off == u:
                    _tfix_mark(row, fx["diff_s"], now_ms)
                    return
        _tfix_pend_add(tf["pend"], seq, u, "BOOT" in (row.get("flag_names") or []), now_ms)
        for fx in tf["fixes"]:
            _tfix_walk(dev, eui, name, fx, now_ms)
    except Exception as e:
        _say("시각 고침 실패 —", type(e).__name__, e)


def _tfix_reset(dev):
    """1분 보고 순번을 다시 센 기기: 기다리던 기록 · 고친 기록 목록은 옛 순번이라 버림 (같은 순번 · 같은 2000년 시각의 새 기록에 옛 차이를 달지 않게)"""
    tf = dev.get("timefix")
    if not isinstance(tf, dict):
        return
    tf["pend"] = []
    for fx in tf.get("fixes") or []:
        if fx.get("state") in ("wait", "open"):
            fx.update(state="done" if fx.get("n") else "none", end="순번을 다시 셈")
        fx.pop("runs", None)


def _ev_clock(dev, eui, name, dec, via, now_ms):
    """종류 12: 시각 맞춤 기록 stepped 한 줄 · 기기 칸 clock_last(가장 새 시계 맞춤 — 풀어 낸 칸 + start_unix · event_seq · rx_ms · rx_via(기록이 온 길 —
    풀어 낸 칸의 via · via_name 은 계량기가 시각을 받은 길) · text) ·
    앞 시계가 안 맞춘 시계였으면 그 켜짐의 1분 보고 시각 고치기 (_tfix_start)"""
    if not _ev_new(dev, "clock_ev_seen", dec, True):
        return None
    c = dec["clock"]
    _timesync_note(eui, name, "stepped", now_ms, reason="unsynced" if c["unsynced_before"] else "drift", path=via,
                   old_unix=c["old_unix"], new_unix=c["new_unix"], diff_s=c["step_s"], unsynced_before=1 if c["unsynced_before"] else 0,
                   set_via=CLOCK_SET_VIA.get(c["via"], str(c["via"])), event_seq=dec["event_seq"])
    if _ev_newer(dec, dev.get("clock_last")):
        dev["clock_last"] = dict(c, start_unix=dec["start_unix"], event_seq=dec["event_seq"], rx_ms=now_ms, rx_via=via, text=_text_clock(dec))
    if not c["unsynced_before"]:
        return None
    n = _tfix_start(dev, eui, name, dec, via, now_ms)
    if n:
        return f"그 앞 1분 보고 {n}개 시각 고침"
    fx = (_tfix_state(dev)["fixes"] or [{}])[-1]
    return "그 앞 1분 보고는 맞춘 뒤 첫 보고가 오면 고침" if fx.get("state") == "wait" else None


def _ev_boot(dev, eui, name, dec, via, now_ms):
    """종류 13: 켜짐 이력 lora/boot-history.jsonl 에 한 줄 (kind "boot" — 처음 온 기록마다, 뒤에 보태기만 함):
      {ms, time, eui, name, kind, event_seq, start_unix, start(맥 시각 글 — 시계를 안 맞춘 켜짐이면 2000년), 풀어 낸 칸 전부(reason … fw_version),
       fw(판 번호 16진 8글자), text(읽는 글), via(기록이 온 길)}
    기기 칸 boot = 가장 새 켜짐 기록 (풀어 낸 칸 + start_unix · event_seq · rx_ms · via · text) · fw = {ver(16진 8글자 대문자), since_ms(이 판을 처음 본 맥 시각), prev(앞 판 · 없으면 None)}.
    판이 바뀌면 이력에 kind "fw_change" 한 줄 {old, new, event_seq, start_unix, via}. 워치독 · 오류 · LTE 표식을 실패로 센 켜짐은 로그 글에 '이상 재시작'."""
    if not _ev_new(dev, "boot_ev_seen", dec, True):
        return None
    b = dec["boot"]
    ver = "%08X" % b["fw_version"]
    text = _text_boot(dec)
    line = dict(event_seq=dec["event_seq"], start_unix=dec["start_unix"], start=_iso(dec["start_unix"]))
    line.update(_hist_fields(b), fw=ver, text=text, via=via)
    _boot_history_note(eui, name, "boot", now_ms, **line)
    notes = []
    if _ev_newer(dec, dev.get("boot")):
        dev["boot"] = dict(b, start_unix=dec["start_unix"], event_seq=dec["event_seq"], rx_ms=now_ms, via=via, text=text)
        fw = dev.get("fw") if isinstance(dev.get("fw"), dict) else None
        if fw is None or fw.get("ver") != ver:
            prev = fw.get("ver") if fw else None
            dev["fw"] = {"ver": ver, "since_ms": now_ms, "prev": prev}
            if prev:
                _boot_history_note(eui, name, "fw_change", now_ms, old=prev, new=ver, event_seq=dec["event_seq"], start_unix=dec["start_unix"], via=via)
                notes.append(f"펌웨어 판 {prev} → {ver}")
                if isinstance(dev.get("track"), dict):
                    _track_event(dev["track"], now_ms, "fw_change", f"펌웨어 판 {prev} → {ver}")
    bad = []
    if not b["periodic"]:
        if b["reason"] in BOOT_ABNORMAL:
            bad.append(b["reason_name"])
        if b["lte_mark_counted"]:
            bad.append("LTE 를 켜는 · 쓰는 중에 꺼졌었음")
        if bad:
            if b["abnormal_streak"] > 1:
                bad.append(f"이어서 {b['abnormal_streak']}번째")
            notes.append("이상 재시작: " + " · ".join(bad))
            if isinstance(dev.get("track"), dict):
                _track_event(dev["track"], now_ms, "boot_abnormal", "이상 재시작 — " + text)
    return " · ".join(notes) or None


def _csv_lte_sum(dec, eui, name, via, text, now_ms):
    """종류 14 하나 → lora/lte-summary-YYYY-MM-DD.csv (날짜 = 받은 날 · 예/아니오 칸은 1 · 0). 못 써도 예외를 안 냄"""
    try:
        s = dec["lte"]
        lt = time.localtime(now_ms / 1000)
        t = time.strftime("%Y-%m-%dT%H:%M:%S", lt) + ".%03d" % (now_ms % 1000)
        cell = lambda k: int(s[k]) if isinstance(s.get(k), bool) else s.get(k)
        with _note_lock:
            os.makedirs(LOG_DIR, exist_ok=True)
            path = _csv_day_path("lte-summary", LTE_SUM_HEAD, lt)
            new = not os.path.exists(path)
            with open(path, "a", encoding="utf-8-sig" if new else "utf-8", newline="") as f:
                w = csv.writer(f)
                if new:
                    w.writerow(LTE_SUM_HEAD)
                w.writerow([t, eui, name, dec["event_seq"], _iso(dec["start_unix"])] + [cell(k) for k in LTE_SUM_HEAD[5:-2]] + [via, text])
    except Exception as e:
        _say("LTE 요약 기록을 못 씀 —", type(e).__name__, e)


def _ev_lte(dev, eui, name, dec, via, now_ms):
    """종류 14: 기기 칸 lte_sum = 가장 새 LTE 연결 요약 (풀어 낸 칸 + start_unix · event_seq · rx_ms · via · text) · lte-summary-날짜.csv 한 줄.
    backoff_on(간격 늘리기를 켠 판)이 여기서 알려짐 → 연락 간격 방식(contact_st.mode)을 바로 다시 정함"""
    if not _ev_new(dev, "lte_ev_seen", dec, True):
        return None
    s = dec["lte"]
    text = _text_lte(dec)
    _csv_lte_sum(dec, eui, name, via, text, now_ms)
    if _ev_newer(dec, dev.get("lte_sum")):
        dev["lte_sum"] = dict(s, start_unix=dec["start_unix"], event_seq=dec["event_seq"], rx_ms=now_ms, via=via, text=text)
        st = dev.get("contact_st")
        if isinstance(st, dict):
            st["mode"] = _contact_mode(dev, st, now_ms)
    if s["fails"] and isinstance(dev.get("track"), dict):
        _track_event(dev["track"], now_ms, "lte_sum", text)
    return None


EVENT_TEXT = {report_decode.EV_SENS_MISMATCH: _text_sens, report_decode.EV_SENS_BAD: _text_sens,
              report_decode.EV_ZERO: _text_zero, report_decode.EV_CAL: _text_cal,
              report_decode.EV_CLOCK: _text_clock, report_decode.EV_BOOT: _text_boot, report_decode.EV_LTE: _text_lte}
EVENT_ACT = {report_decode.EV_BATT_THR: _ev_thr, report_decode.EV_BATT_GONE: _ev_batt, report_decode.EV_BATT_BACK: _ev_batt,
             report_decode.EV_SENS_MISMATCH: _ev_sens, report_decode.EV_SENS_BAD: _ev_sens,
             report_decode.EV_ZERO: _ev_zero, report_decode.EV_CAL: _ev_cal,
             report_decode.EV_CLOCK: _ev_clock, report_decode.EV_BOOT: _ev_boot, report_decode.EV_LTE: _ev_lte}
EVENT_QUIET = {report_decode.EV_SENS_MISMATCH: lambda dec: dec["sens"]["phase"] == 1, report_decode.EV_SENS_BAD: lambda dec: dec["sens"]["phase"] == 1}
# 종류 12(시계 맞춤) · 13(켜짐) · 14(LTE 요약)는 12/17 셋째 묶음에 올림 (위 _text_clock · _ev_clock 등). 그 뒤 종류(15 …)는 전처럼 '모름'으로 줄 · CSV 만 남음


def _event_text(dec):
    """기록 하나의 읽는 글 (EVENT_TEXT 에 없는 종류 · 글을 못 만들면 None — 기록 받기는 그대로)"""
    fn = EVENT_TEXT.get(dec.get("kind"))
    if fn is None:
        return None
    try:
        return fn(dec)
    except Exception as e:
        _say("이벤트 글을 못 만듦 —", type(e).__name__, e)
        return None


def _event_act(dev, eui, name, dec, via, now_ms):
    """종류마다 할 일 (EVENT_ACT). 실패해도 예외를 안 냄 — 기록(events · CSV)은 이미 남았음"""
    fn = EVENT_ACT.get(dec.get("kind"))
    if fn is None:
        return None
    try:
        return fn(dev, eui, name, dec, via, now_ms)
    except Exception as e:
        _say(f"이벤트 종류 {dec.get('kind')} 처리 실패 —", type(e).__name__, e)
        return None


def _event_up(dev, eui, name, raw, via, now_ms):
    """포트 9 올림 하나. 화면 로그 글 또는 None (같은 기록이 또 옴). 잠금(_lock) 안에서 부름.
    형식이 틀려도 예외를 안 냄 — LTE 로 같이 온 다른 줄(1분 보고)은 그대로 받게. 버린 글은 돌려주고,
    LTE 로 온 것은 여기서 찍음 (LTE 쪽은 돌려준 글을 안 찍음).
    모든 종류가 같은 길: 풀기 → 같은 기록 가리기 → (종류 5 · 8 · 9 는 같은 상태의 줄에 이음) → events 줄 · CSV → 종류마다 할 일(EVENT_ACT).
    모르는 종류(펌웨어가 늘린 것)는 줄 · CSV 만 남김."""
    try:
        dec = report_decode.decode_event(raw)
    except Exception as e:             # ValueError(길이 · 형식) 말고도 — 디코더가 새 종류를 풀다 내는 어떤 오류든 이 줄만 버림 (12/17)
        what = f"{name} 이벤트 기록 버림 ({raw.hex()[:48]}) — {e}"
        if via == "lte":
            print(time.strftime("%H:%M:%S"), what, flush=True)
        return what
    evs = dev.get("events")
    if not isinstance(evs, list):
        evs = dev["events"] = []
    hx = raw.hex()
    for old in evs:
        # 같은 기록 = 순번 · 시작 시각이 같고 바이트도 같음 (12/17 셋째 묶음: 바이트까지 — 플래시를 지워 순번이 0 부터 다시 시작한 계량기의
        # 켜짐 기록이 옛 기록과 순번 · 2000년 시각이 겹쳐도 판 번호 등이 다르면 새 기록. 다시 보낸 기록은 늘 바이트가 같음)
        if old.get("event_seq") == dec["event_seq"] and old.get("start_unix") == dec["start_unix"] and old.get("hex", hx) == hx:
            old[via + "_ms"] = old.get(via + "_ms") or now_ms   # 다른 길로 또 옴 (또는 다시 보냄) — 처음 도착 시각만 둠
            return None
    kind = dec["kind"]
    text = _event_text(dec)
    more = {"text": text} if text else {}
    batt = kind in (report_decode.EV_BATT_GONE, report_decode.EV_BATT_BACK)   # 배터리 없음 의심 · 돌아옴 (12/2)
    if kind == report_decode.EV_BATT_GONE:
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
    merged = False
    if kind in SENS_KEYS:
        old = _sens_open_row(evs, dec)
        if old is not None:
            # 같은 상태(시작 시각이 같음)의 다음 단계 (12/17): 새 줄을 안 만들고 그 줄을 고침. 늦게 온 앞 단계(순번이 앞)는 버림
            if _evseq_d(dec["event_seq"], old.get("event_seq") or 0) <= 0:
                return None
            old.update(dec, hex=raw.hex(), seen_ms=now_ms, repeats=int(old.get("repeats") or 0) + 1, **more)
            old[via + "_ms"] = old.get(via + "_ms") or now_ms
            evs.sort(key=lambda e: (e.get("start_unix") or 0, e.get("event_seq") or 0))
            _csv_event(dict(old, rx_ms=now_ms, via=via), eui, name)
            merged = True
    if not merged:
        ev = dict(dec, rx_ms=now_ms, via=via, hex=raw.hex(), **more, **{via + "_ms": now_ms})
        evs.append(ev)
        while len(evs) > EVENTS_MAX:
            # 가장 먼저 받은 것을 뺌 — 시작 시각 순으로 자르면 시계가 안 맞은(2000년) 새 기록이 바로 밀려났음 (12/3 검수 작은 것 6번)
            evs.remove(min(evs, key=lambda e: e.get("rx_ms") or 0))
        evs.sort(key=lambda e: (e.get("start_unix") or 0, e.get("event_seq") or 0))
        _csv_event(ev, eui, name)
    note = _event_act(dev, eui, name, dict(dec, crc=zlib.crc32(raw)), via, now_ms)
    path = "LTE" if via == "lte" else "LoRa"
    if kind == report_decode.EV_BATT_THR:
        t = dec["thr"]
        what = f"{name} 셀 문턱 멈춤 {t['off_mv']} · 다시 {t['on_mv']} · LTE {t['lte_mv']} mV{' — ' + note if note else ''} ({path})"
        if via == "lte":
            print(time.strftime("%H:%M:%S"), what, flush=True)
        return what
    if batt:
        what = f"{name} 이벤트 #{dec['event_seq']} {dec['kind_name']} · {dec['dur_s']} s ({path})"
        if via == "lte":
            print(time.strftime("%H:%M:%S"), what, flush=True)   # LTE 쪽은 돌려준 글을 안 찍음 — 드문 일이라 여기서 한 줄
        return what
    if text:
        quiet = EVENT_QUIET.get(kind)
        if quiet is not None and quiet(dec):
            return None                # 한 시간마다 되풀이 — 화면 로그는 안 찍음 (None 이어도 부른 쪽이 latest.json 은 씀)
        what = f"{name} 이벤트 #{dec['event_seq']} {text}{' — ' + note if note else ''} ({path})"
        if via == "lte":
            print(time.strftime("%H:%M:%S"), what, flush=True)   # 드문 일 — LTE 로 온 것도 한 줄
        return what
    vol = "넘침" if dec.get("std_l") is None else f"{dec['std_l']:.1f} NL"
    return f"{name} 이벤트 #{dec['event_seq']} {dec['kind_name']} · {dec['dur_s']} s · {vol} ({path})"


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


def _f32(x):
    """float32 로 보낼 때의 4 바이트 (큰 쪽 먼저). 못 담는 값이면 OverflowError · struct.error"""
    return struct.pack(">f", x)


def _as_f32(x):
    """float32 로 줄인 값 (계량기가 받는 값). 못 담으면 OverflowError · struct.error"""
    return struct.unpack(">f", struct.pack(">f", x))[0]


def _cal_num(x):
    return isinstance(x, (int, float)) and not isinstance(x, bool) and x == x and x not in (float("inf"), float("-inf"))


def _cal_cur(current):
    """계량기가 지금 쓰는 값 14개 (CAL_ALL 차례): 포트 4 보고(기기 칸 cal)가 있으면 그 값, 없는 칸(형식 1 보고의 새 칸 포함)은 펌웨어 기본값"""
    cur = current if isinstance(current, dict) else {}
    return [float(cur[n]) if _cal_num(cur.get(n)) else d for n, d in zip(CAL_ALL, CAL_DEF)]


def _q_int(v, hi):
    """펌웨어 persist.c q_int: 0 … hi 정수로 반올림 (NaN · 음수는 0)"""
    if not v > 0.0:
        return 0
    r = math.floor(v + 0.5)
    return hi if r >= hi else int(r)


def cal_quant(k, f):
    """펌웨어 persist.c cal_quant (12/17): 칸 k(0 부터)에 float32 값 f 를 넣으면 저장되는 값. 칸 0B–0E 만 저장 눈금으로 깎임
    (Re 최소 = 정수 · 흐름 시작 문턱 = 0.0001 · 센서 번호 · 영점 방식 = 정수) — 계량기가 포트 4 로 알리는 값도 이 눈금"""
    n = CAL_ALL[k]
    if n == "sdp_c_re_min":
        return float(_q_int(f, 65535))
    if n == "q_start_m3h":
        return _as_f32(_q_int(_as_f32(f * 10000.0), 65535) / 10000.0)   # 펌웨어: q_int(v * 10000.0f) — float32 곱
    if n == "flow_src":
        return float(_q_int(f, 3))
    if n == "zero_mode":
        return float(_q_int(f, 15))
    return f


def cal_valid(fields, current=None):
    """펌웨어 cal_command · cal_ok 와 같음 (12/17 14칸): 넣을 칸을 지금 값(current = 기기 칸 cal, 없으면 기본값) 위에 얹어 봄.
      fields = {칸 이름: 값 또는 None} — CAL_SET 칸만 · 1개 이상. None = 그 칸만 펌웨어 기본값으로 (명령의 칸 번호 | 0x80)
      값: 수(NaN · 무한대 안 됨) → float32 로 줄임. 칸 0B–0E 는 깎기 '전' 값으로 범위를 봄 (끝값으로 깎지 않음), flow_src · zero_mode 는 정수만
      넣고 난 뒤 전체: 칸마다 범위(a 0 = C(Re) 끔은 통과) · β 0.05–0.8 · HSC 식과 SDP810 식 각각 a > 0 이면 Re 최소와 아주 큰 Re 에서 C 가 0.5–1.05
    6칸이 넘으면 명령 둘로 나눠 보냄(cal_parts) — 같이 봐야 하는 a · b · Re 최소는 늘 한 명령이라, 다 넣은 뒤가 맞으면 나눠 넣는 중간도 맞음"""
    if not isinstance(fields, dict) or not 1 <= len(fields) <= len(CAL_SET):
        return False
    v = _cal_cur(current)
    for n, x in fields.items():
        if n not in CAL_SET:
            return False
        k = CAL_ALL.index(n)
        if x is None:
            v[k] = CAL_DEF[k]                    # 이 칸만 기본값으로
            continue
        if not _cal_num(x):
            return False
        try:
            f = _as_f32(x)
        except (OverflowError, struct.error):
            return False
        if k >= CAL_Q_FROM and ((n in CAL_INT and f != math.floor(f)) or not CAL_LO[k] <= f <= CAL_HI[k]):
            return False                         # 깎이는 칸은 깎기 전에 봄 (−0.1 · 1.5 · 16 은 거절)
        v[k] = cal_quant(k, f)
    for k, x in enumerate(v):
        if k in CAL_A_IDX and x == 0.0:
            continue                             # a 0 = C(Re) 끔
        if not CAL_LO[k] <= x <= CAL_HI[k]:
            return False
        if CAL_ALL[k] in CAL_INT and x != math.floor(x):
            return False
    if not CAL_BETA_LO <= v[3] / v[4] <= CAL_BETA_HI:
        return False
    for i in CAL_A_IDX:                          # HSC 식(칸 01–03) · SDP810 식(칸 09–0B)
        a, b, re_min = v[i], v[i + 1], v[i + 2]
        if a > 0.0 and not (CAL_C_MIN <= a + b / re_min <= CAL_C_MAX and CAL_C_MIN <= a + b / CAL_RE_BIG <= CAL_C_MAX):
            return False
    return True


def cal_parts(fields):
    """넣을 칸을 명령 단위로 나눔 (LTE 명령 하나 = 6칸까지): 6칸 이하면 한 명령, 넘으면 옛 칸(01–08) 한 명령 + 새 칸(09–0E) 한 명령
    — 늘 이 차례 · 이 묶음 (HSC 의 a · b · Re 최소도, SDP810 의 a · b · Re 최소도 갈라지지 않음). 칸 차례는 칸 번호순."""
    f = {n: fields[n] for n in CAL_ALL if n in fields}
    if len(f) <= CAL_MAX_FIELDS:
        return [f]
    return [p for p in ({n: x for n, x in f.items() if n in CAL_OLD}, {n: x for n, x in f.items() if n in CAL_NEW}) if p]


def cal_cmd(fields=None, report=False, reset=False):
    """설정 명령 05 바이트: 05 뒤에 칸마다 [칸 번호 01–0E][float32 큰 쪽 먼저] (칸 번호순). 값이 None 인 칸은 [칸 번호 | 0x80][00 00 00 00] (그 칸만 기본값으로).
    report = 05 FF (보고만) · reset = 05 00 (모두 기본값)"""
    if report:
        return b"\x05\xff"
    if reset:
        return b"\x05\x00"
    return b"\x05" + b"".join((bytes([(k + 1) | 0x80]) + b"\x00" * 4) if fields[n] is None else (bytes([k + 1]) + _f32(fields[n]))
                              for k, n in enumerate(CAL_ALL) if n in fields)


def _cal_path(eui):
    return os.path.join(THR_DIR, eui.lower() + ".cal.json")


def _cal_note_text(x, n):
    """바꿀 것 파일의 who · why: 글이면 앞뒤 빈칸을 떼고 줄바꿈 · 제어 글자는 빈칸으로, n 글자까지. 글이 아니거나 비었으면 None"""
    if not isinstance(x, str):
        return None
    x = "".join(c if c.isprintable() else " " for c in x).strip()[:n]
    return x or None


def _cal_want(eui, current=None):
    """lora/cmd/<eui>.cal.json 의 바꿀 것 — fields · report · reset 중 꼭 하나 (형식 · 범위가 틀리면 None).
    fields 는 칸 번호순으로 다시 줄 세움 (값 None = 그 칸만 기본값으로 · flow_src · zero_mode 는 정수로). current = 기기 칸 cal (범위 검사에 씀).
    who · why (12/17 — 누가 · 왜, 교정 이력에 옮겨 적음): 파일에 글로 있을 때만 붙음 (없는 옛 파일도 그대로 받음)"""
    try:
        with open(_cal_path(eui), encoding="utf-8") as f:
            w = json.load(f)
    except (OSError, ValueError):
        return None
    if not isinstance(w, dict):
        return None
    fields, report, reset = w.get("fields"), w.get("report"), w.get("reset")
    if any(x is not None and not isinstance(x, bool) for x in (report, reset)):
        return None
    if (fields is not None) + bool(report) + bool(reset) != 1:
        return None
    note = {k: t for k, t in (("who", _cal_note_text(w.get("who"), CAL_WHO_MAX)), ("why", _cal_note_text(w.get("why"), CAL_WHY_MAX))) if t}
    if report:
        return dict({"report": True, "set_ms": w.get("set_ms")}, **note)
    if reset:
        return dict({"reset": True, "set_ms": w.get("set_ms")}, **note)
    if not cal_valid(fields, current):
        return None
    norm = {n: None if fields[n] is None else int(fields[n]) if n in CAL_INT else float(fields[n]) for n in CAL_ALL if n in fields}
    return dict({"fields": norm, "set_ms": w.get("set_ms")}, **note)


def _cal_same(old, w):
    """보내던 것(기기 칸 cal_want)이 파일의 것 w 와 같은가"""
    return all(old.get(k) == w.get(k) for k in ("fields", "report", "reset", "set_ms"))


def _cal_field_ok(n, x, cal):
    """계량기의 포트 4 보고(cal)에서 칸 n 이 바라는 값 x 로 들어가 있는가.
      x None(기본값으로) — '넣은 칸'에서 빠져 있음
      그 밖 — '넣은 칸'에 있고 값이 같음: float32 4 바이트로 견줌. 깎이는 칸(sdp_c_re_min 정수 · q_start_m3h 0.0001 · flow_src · zero_mode)은
               펌웨어가 저장하는 눈금으로 깎은 값끼리 견줌 (cal_quant)"""
    got = cal.get("set_fields") or []
    if x is None:
        return n not in got
    if n not in got or not _cal_num(cal.get(n)):
        return False
    try:
        k = CAL_ALL.index(n)
        if k < CAL_Q_FROM:
            return _f32(cal[n]) == _f32(x)
        q = cal_quant(k, _as_f32(x))
        if n == "q_start_m3h":
            return int(round(cal[n] * 10000.0)) == int(round(q * 10000.0))
        return int(round(cal[n])) == int(q)
    except (OverflowError, struct.error, ValueError):
        return False


def _cal_blocked(w, cal):
    """안 보내는 까닭 (없으면 None) — 12/17: 바꿀 것에 새 칸(09–0E)이 있는데 계량기의 마지막 교정값 보고가 형식 1(12/17 앞 펌웨어 — 새 칸을 모름,
    명령 전체를 버림)이면 안 보냄. 펌웨어를 올려 형식 2 보고가 오면 풀림. 교정값 보고를 아직 한 번도 못 본 기기는 막지 않음(보내 봄).
    12/17 앞 디코더가 남긴 cal(format 칸 없음)도 형식 1."""
    new = [n for n in (w.get("fields") or {}) if n in CAL_NEW]
    if not new or not isinstance(cal, dict) or not cal or (cal.get("format") or 1) != 1:
        return None
    return (f"계량기 펌웨어가 옛 판(교정값 보고 형식 1)이라 새 칸({' · '.join(new)})을 못 받음 — 안 보냄. "
            "펌웨어를 올려 형식 2 보고가 오면 보냄")


def _cal_state(dev, w):
    """기기 칸 cal_want 를 파일의 것 w 로 맞춤 (같은 명령이면 보낸 횟수 · 시각 · 나눈 명령의 상태를 이어 감). 잠금(_lock) 안에서 부름.
    칸이 6개를 넘어 명령 둘로 나뉘면 parts = [{"fields", "sent_n", "sent_ms", "done_ms"}, …] · part = 지금 보낼 차례(1 부터) 가 붙음
    (나뉘지 않는 명령은 전과 같은 모양 — 이 두 칸이 없음)"""
    old = dev.get("cal_want") if isinstance(dev.get("cal_want"), dict) else {}
    same = _cal_same(old, w)
    st = dict(w, sent_n=old.get("sent_n", 0) if same else 0, sent_ms=old.get("sent_ms") if same else None)
    parts = cal_parts(w["fields"]) if w.get("fields") else []
    if len(parts) > 1:
        op = old.get("parts") if same and isinstance(old.get("parts"), list) and len(old["parts"]) == len(parts) else None
        st["parts"] = [{"fields": p, "sent_n": int((op[i].get("sent_n") if op else 0) or 0), "sent_ms": op[i].get("sent_ms") if op else None,
                        "done_ms": op[i].get("done_ms") if op else None} for i, p in enumerate(parts)]
        st["part"] = _cal_part_now(st["parts"]) + 1
    if same and old.get("blocked"):
        st["blocked"] = old["blocked"]
    dev["cal_want"] = st
    return st


def _cal_part_now(parts):
    """나눈 명령 중 지금 보낼 것의 차례(0 부터): 아직 확인 안 된 첫 명령 (다 확인됐으면 마지막)"""
    return next((i for i, p in enumerate(parts) if p.get("done_ms") is None), len(parts) - 1)


def _cal_block_sync(dev, eui, st, w, now_ms):
    """막힌 명령이면 cal_want 에 blocked(까닭 글)를 달고 True — 처음 막힐 때 로그 한 줄 · 교정 이력 blocked 한 줄. 풀렸으면 떼고 False"""
    why = _cal_blocked(w, dev.get("cal"))
    if not why:
        st.pop("blocked", None)
        return False
    if st.get("blocked") != why:
        st["blocked"] = why
        _say(f"교정 명령: {dev.get('name') or eui} 에 안 보냄 — {why}")
        _cal_history_note(eui, dev.get("name") or eui, "blocked", now_ms, reason=why, **_cal_what(w))
    return True


def _cal_line(eui, now_ms):
    """LTE 대답(서명된 UDP 길)에 실을 교정 명령 줄 "C,05…,<CRC>" (없거나 아직 다시 보낼 때가 아니면 None). 잠금(_lock) 안에서 부름.
    줄을 실을 때마다 교정 이력에 command_sent 한 줄 (12/17).
    명령 둘로 나뉜 것(cal_parts): 한 대답에 하나만 — 앞 명령이 계량기의 교정값 보고로 확인돼야(parts[i].done_ms) 다음 것을 실음.
    다시 싣는 간격(THR_GAP_MS)은 명령마다 따로 봐서, 앞 것이 확인된 그 보고의 대답에 바로 다음 것이 나감."""
    dev = _devices.get(eui)
    if dev is None:
        return None
    w = _cal_want(eui, dev.get("cal"))
    old = dev.get("cal_want") if isinstance(dev.get("cal_want"), dict) else {}
    _cal_hist_sync(dev, eui, w, now_ms)          # 교정 이력 (12/17): 새로 적은 것 · 취소
    if w is None:
        if old:
            dev["cal_want"] = None               # 파일을 지움 (페이지에서 취소)
        return None
    st = _cal_state(dev, w)
    if _cal_block_sync(dev, eui, st, w, now_ms):
        return None                              # 옛 펌웨어 — 새 칸을 못 받음 (12/17)
    cur, fields, extra = st, w.get("fields"), {}
    if st.get("parts"):
        i = _cal_part_now(st["parts"])
        cur, fields = st["parts"][i], st["parts"][i]["fields"]
        st["part"] = i + 1
    if cur["sent_ms"] is not None and 0 <= now_ms - cur["sent_ms"] < THR_GAP_MS:
        return None
    cur["sent_ms"] = now_ms
    cur["sent_n"] += 1
    if cur is not st:
        st["sent_ms"] = now_ms
        st["sent_n"] += 1
        extra = {"part": st["part"], "part_sent_n": cur["sent_n"], "part_fields": fields}
    c = cal_cmd(fields, bool(w.get("report")), bool(w.get("reset")))
    print(time.strftime("%H:%M:%S"), f"교정 명령: {dev.get('name') or eui} 에 보냄 ({st['sent_n']}번째"
          + (f" · 나눈 명령 {st['part']}/{len(st['parts'])}" if extra else "") + f") — {c.hex()}", flush=True)
    _cal_history_note(eui, dev.get("name") or eui, "command_sent", now_ms, sent_n=st["sent_n"], path="udp", cmd=c.hex().upper(), **extra, **_cal_what(w))
    return "C,%s,%04X" % (c.hex().upper(), ota_srv.crc16(c))


def _cal_seen(dev, eui, now_ms, note=None):
    """포트 4 교정값 보고 하나 (기기 칸 cal 을 고친 뒤 부름): 보내던 것이 들어갔으면 파일을 지우고 True. 잠금(_lock) 안에서 부름.
      fields — 넣을 칸마다 계량기가 '넣은 칸'으로 알리고 값이 같음 (None 인 칸은 '넣은 칸'에서 빠짐) — _cal_field_ok
               명령 둘로 나뉜 것은 명령마다 따로 봐서 parts[i].done_ms 를 적음(다시 안 맞게 되면 지움 → 그 명령부터 다시 보냄). 둘 다 맞아야 끝.
               이번 보고로 새로 확인된 명령의 차례(0 부터)는 note["parts"] 에 (아직 다 끝나지 않았을 때만 — 이력 part_applied 용)
      report — 명령을 한 번이라도 보낸 뒤 온 보고
      reset  — 넣은 칸이 하나도 없음 (has 0)"""
    cal = dev.get("cal") if isinstance(dev.get("cal"), dict) else {}
    sent = dev.get("cal_want") if isinstance(dev.get("cal_want"), dict) else {}
    w = _cal_want(eui, cal)
    _cal_hist_sync(dev, eui, w, now_ms)          # 교정 이력 (12/17): 새로 적은 것 · 취소 — '들어감' 줄보다 먼저
    if w is None:
        if sent:
            dev["cal_want"] = None               # 파일을 지움 (페이지에서 취소)
        return False
    if w.get("report"):
        if not (_cal_same(sent, w) and sent.get("sent_ms") is not None):
            return False
    elif w.get("reset"):
        if cal.get("has") != 0:
            return False
    else:
        ok = [all(_cal_field_ok(n, x, cal) for n, x in p.items()) for p in cal_parts(w["fields"])]
        if len(ok) > 1:
            sent = _cal_state(dev, w)
            new = []
            for i, p in enumerate(sent["parts"]):
                if not ok[i]:
                    p["done_ms"] = None
                elif p["done_ms"] is None:
                    p["done_ms"] = now_ms
                    new.append(i)
            sent["part"] = _cal_part_now(sent["parts"]) + 1
            if note is not None and not all(ok):
                note["parts"] = new
        if not all(ok):
            return False
    try:
        os.remove(_cal_path(eui))
    except OSError:
        pass
    dev["cal_done"] = dict(w, done_ms=now_ms, sent_n=sent.get("sent_n") if _cal_same(sent, w) else None,
                           **({"parts": sent["parts"]} if _cal_same(sent, w) and sent.get("parts") else {}))
    dev["cal_want"] = None
    return True


# ── 교정 이력 (12/17 유섭님) — lora/cal-history.jsonl, 관리자가 읽는 기록이라 뒤에 보태기만 함 ──
# 줄마다 {"ms", "time", "eui", "name", "kind", …}. kind 와 그 줄의 칸:
#   command_set   바꿀 것 파일을 처음 봄: fields{칸: 값 — null 은 그 칸만 기본값으로} · report · reset 중 하나, set_ms(페이지가 적은 시각), who, why (없으면 "")
#                 + 칸이 6개를 넘어 명령 둘로 나뉘면 parts[[첫 명령의 칸 이름], [둘째 명령의 칸 이름]] (아래 줄들에도 같이 붙음)
#   command_sent  명령 줄을 대답에 실음(실을 때마다): sent_n(몇 번째), path("udp"), cmd(명령 16진) + 위 명령 칸
#                 + 나뉜 명령이면 part(몇째 명령, 1 부터) · part_sent_n(그 명령을 몇 번째) · part_fields{그 명령에 실은 칸: 값}
#   part_applied  나뉜 명령 가운데 하나가 계량기의 포트 4 보고로 확인됨(아직 다 끝난 것은 아님): part · part_fields · changes · via + 위 명령 칸
#   applied       계량기의 포트 4 보고로 들어간 것이 확인됨: changes{칸: {"old", "new"}} (명령에 넣은 칸은 값이 같아도 적음 · 그 밖에 바뀐 칸도),
#                 set_fields{"old", "new"}('넣은 칸' 목록이 바뀌었을 때만), via(보고가 온 길), sent_n + 위 명령 칸. old = 그 전에 알던 값 (모르면 null)
#   changed       보내던 명령이 들어간 것이 아닌데 포트 4 보고가 전에 알던 값과 다름: changes · set_fields(위와 같음), via,
#                 pending_set_ms(그때 걸려 있던 명령이 있으면 그 set_ms), format{"old", "new"}(보고 형식이 바뀌었을 때 — 펌웨어를 올림 · 되돌림)
#   cancelled     들어가기 전에 바꿀 것 파일이 없어짐: reason = removed(지움) · replaced(다른 명령으로 바뀜 — 바로 뒤에 command_set) ·
#                 invalid(파일은 있는데 형식 · 범위가 틀려 안 보냄), sent_n(그때까지 보낸 횟수) + 위 명령 칸
#   blocked       옛 펌웨어(교정값 보고 형식 1)라 새 칸이 든 명령을 안 보냄: reason(까닭 글) + 위 명령 칸 — 명령마다 한 번 (_cal_blocked)
#   first_report  이 기기의 포트 4 보고를 (이력을 남기기 시작한 뒤) 처음 봄: values{형식 1 은 8칸 · 형식 2 는 14칸}, set_fields[넣은 칸], via — 그 뒤 비교의 기준
#                 (형식 2 면 zero_pa · zero_src_name 도 — 그때의 영점)
#   계량기가 이벤트 기록(포트 9)으로 알린 것 (12/17 — 같은 기록이 두 길로 · 다시 와도 한 번만: 기기 칸 cal_ev_seen 의 (이벤트 순번, 시작 시각)):
#   zero          종류 10 영점 (잡음 · 거절): event_seq, start_unix, start(맥 시각 글), old_pa, new_pa, method, method_name, result, result_name, ok,
#                 sdp_pa, meas_pa, spread_pa, by, by_name, text(읽는 글), via(기록이 온 길), command{set_ms, who, why, sent_n}(원격 영점 명령의 결과일 때만)
#   cal_event     종류 11 교정값 바뀜 (계량기가 명령 05 를 받아들임): event_seq, start_unix, start, changed, changed_fields[], field, field_name,
#                 cmd_via, cmd_via_name(명령이 온 길 — LoRa · LTE), old, new, text, via(기록이 온 길)
#   원격 영점 명령 (lora/cmd/<DevEUI>.zero.json — _zero_*):
#   zero_set      영점 명령 파일을 처음 봄: set_ms, who, why
#   zero_sent     명령 줄 C,0A 를 대답에 실음: sent_n, path("udp"), cmd("0A") + set_ms, who, why
#   zero_cancelled  결과(종류 10)가 오기 전에 파일이 없어짐: reason(removed · replaced · invalid), sent_n + set_ms, who, why
#   zero_blocked  옛 펌웨어라 안 보냄: reason + set_ms, who, why
# 값 비교는 float32 4 바이트로 (_cal_bytes) — 같은 값을 다시 알리거나 같은 보고가 다른 길로 또 오면 아무 줄도 안 씀.
# 영점(zero_pa · zero_src)은 포트 4 보고끼리 견주지 않음 — SDP810 을 따라가며 조금씩 움직이므로 영점이 바뀐 것은 종류 10 기록(zero 줄)으로만 남김.
# 기기 칸 cal_hist = {"base_ms": first_report 를 쓴 시각, "want": 마지막으로 command_set 을 적은 명령(들어가거나 취소되면 None)} — 다시 켜도 이어 감.
# 한계: 포트 4 보고에는 순번 · 시각이 없어, 늦게 온 옛 보고는 '값이 옛 값으로 바뀜'(changed)으로 적힘.
def _cal_what(w):
    """이력 줄에 옮겨 적을 명령 내용: fields · report · reset 중 있는 것 + set_ms + who · why (없으면 빈 글) + 명령 둘로 나뉘면 parts(명령마다 칸 이름)"""
    d = {k: w[k] for k in ("fields", "report", "reset") if w.get(k)}
    d.update(set_ms=w.get("set_ms"), who=w.get("who") or "", why=w.get("why") or "")
    parts = cal_parts(d["fields"]) if isinstance(d.get("fields"), dict) else []
    if len(parts) > 1:
        d["parts"] = [list(p) for p in parts]
    return d


def _cal_bytes(x):
    """견줄 때 쓰는 float32 4 바이트 (수가 아니거나 못 담으면 None)"""
    try:
        return _f32(x)
    except (TypeError, OverflowError, struct.error):
        return None


def _cal_hist_sync(dev, eui, w, now_ms):
    """바꿀 것 파일(w = _cal_want 결과, 없으면 None)을 마지막으로 적어 둔 명령과 견줘 command_set · cancelled 를 씀. 잠금(_lock) 안에서 부름.
    줄을 못 썼으면 적어 둔 것을 안 바꿈 (다음에 다시 씀). 예외를 안 냄."""
    try:
        h = dev.get("cal_hist") if isinstance(dev.get("cal_hist"), dict) else {}
        old = h.get("want") if isinstance(h.get("want"), dict) else None
        if (w is None and old is None) or (w is not None and old is not None and _cal_same(old, w)):
            return
        name = dev.get("name") or eui
        if old is not None:
            sent = dev.get("cal_want") if isinstance(dev.get("cal_want"), dict) else {}
            reason = "replaced" if w is not None else ("invalid" if os.path.exists(_cal_path(eui)) else "removed")
            if not _cal_history_note(eui, name, "cancelled", now_ms, reason=reason,
                                     sent_n=int(sent.get("sent_n") or 0) if _cal_same(sent, old) else 0, **_cal_what(old)):
                return
            h["want"] = None
            dev["cal_hist"] = h
        if w is not None and _cal_history_note(eui, name, "command_set", now_ms, **_cal_what(w)):
            h["want"] = _cal_what(w)
            dev["cal_hist"] = h
    except Exception as e:
        _say("교정 이력(명령) 실패 —", type(e).__name__, e)


def _cal_hist_peek(eui, now_ms):
    """명령 줄을 안 싣는 대답(HTTPS 길 · 갱신 · 셀 문턱 줄이 먼저)에서도 바꿀 것 파일이 새로 생김 · 없어짐을 이력에 적음. 잠금(_lock) 안에서 부름.
    옛 펌웨어라 막힌 명령(_cal_blocked)은 여기서도 cal_want 에 blocked 를 달아 페이지가 보게 함 · 파일이 없어졌으면 cal_want 를 비움 (12/17)"""
    dev = _devices.get(eui)
    if dev is None:
        return
    w = _cal_want(eui, dev.get("cal"))
    _cal_hist_sync(dev, eui, w, now_ms)
    if w is None:
        if dev.get("cal_want"):
            dev["cal_want"] = None
    elif _cal_blocked(w, dev.get("cal")):
        _cal_block_sync(dev, eui, _cal_state(dev, w), w, now_ms)


def _cal_hist_report(dev, eui, name, prev, done, via, now_ms, parts_new=None):
    """포트 4 교정값 보고 하나를 이력에 (기기 칸 cal 을 고치고 _cal_seen 을 부른 뒤): prev = 그 전의 기기 칸 cal, done = _cal_seen 결과,
    parts_new = 이번 보고로 새로 확인된 나눈 명령의 차례들(_cal_seen 의 note["parts"]).
    first_report(처음) → applied(보내던 것이 들어감) · part_applied(나눈 명령 하나가 들어감) · changed(그 밖에 값이 달라짐). 값이 그대로면 아무것도 안 씀.
    견주는 칸: 형식 2 보고면 14칸, 형식 1 이면 8칸 (영점 칸은 안 봄 — 종류 10 기록으로 남김). 잠금(_lock) 안에서 부름. 예외를 안 냄."""
    try:
        cal = dev.get("cal") if isinstance(dev.get("cal"), dict) else {}
        fmt = cal.get("format") or 1
        names = CAL_ALL if fmt != 1 else CAL_OLD
        h = dev.get("cal_hist") if isinstance(dev.get("cal_hist"), dict) else {}
        dev["cal_hist"] = h
        got = list(cal.get("set_fields") or [])
        if not h.get("base_ms"):
            zero = {"zero_pa": cal.get("zero_pa"), "zero_src_name": cal.get("zero_src_name")} if fmt != 1 else {}
            if _cal_history_note(eui, name, "first_report", now_ms, values={n: cal.get(n) for n in names}, set_fields=got, **zero, via=via):
                h["base_ms"] = now_ms
        known = isinstance(prev, dict)
        was_fmt = (prev.get("format") or 1) if known else None
        # 14칸을 다 견줌: 형식 1 끼리는 새 칸이 둘 다 없어(None) 안 걸림 · 형식이 바뀌면 새 칸이 null ↔ 값으로 적힘
        changes = {n: {"old": prev.get(n), "new": cal.get(n)} for n in CAL_ALL
                   if known and _cal_bytes(prev.get(n)) != _cal_bytes(cal.get(n))}
        was = list(prev.get("set_fields") or []) if known else None
        extra = {"set_fields": {"old": was, "new": got}} if known and was != got else {}
        if known and was_fmt != fmt:
            extra["format"] = {"old": was_fmt, "new": fmt}
        if done:
            w = dev.get("cal_done") if isinstance(dev.get("cal_done"), dict) else {}
            for n in (w.get("fields") or {}):            # 명령에 넣은 칸은 값이 같았어도 적음 (전 값을 모르면 old = null)
                changes.setdefault(n, {"old": prev.get(n) if known else None, "new": cal.get(n)})
            changes = {n: changes[n] for n in CAL_ALL if n in changes}
            h["want"] = None                             # 들어감 — 파일이 없어진 것을 취소로 적지 않게
            _cal_history_note(eui, name, "applied", now_ms, changes=changes, **extra, via=via, sent_n=w.get("sent_n"), **_cal_what(w))
        elif parts_new:
            st = dev.get("cal_want") if isinstance(dev.get("cal_want"), dict) else {}
            for i in parts_new:                          # 나눈 명령 하나가 들어감 (12/17) — 남은 명령이 다 들어가면 applied
                pf = (st.get("parts") or [])[i]["fields"]
                ch = dict(changes)
                for n in pf:
                    ch.setdefault(n, {"old": prev.get(n) if known else None, "new": cal.get(n)})
                _cal_history_note(eui, name, "part_applied", now_ms, part=i + 1, part_fields=pf, changes={n: ch[n] for n in CAL_ALL if n in ch},
                                  **extra, via=via, **_cal_what(st))
        elif changes or extra:
            pend = h.get("want") if isinstance(h.get("want"), dict) else None
            _cal_history_note(eui, name, "changed", now_ms, changes=changes, **extra, via=via,
                              **({"pending_set_ms": pend.get("set_ms")} if pend else {}))
    except Exception as e:
        _say("교정 이력(보고) 실패 —", type(e).__name__, e)


# ── 원격 영점 (12/17 유섭님 — 설정 명령 0A, 펌웨어 app.h APP_CFG_ZERO · zero_remote) ──
# 페이지 → meter_server.py zero_now 가 lora/cmd/<DevEUI>.zero.json {"set_ms", "who", "why"} 를 적음 → 서명이 확인되는 UDP 길 대답에만 명령 줄 "C,0A,40BA".
#   차례는 맨 끝: 갱신 알림 → 셀 문턱 → 교정 명령 → 영점. 걸려 있는 교정 명령(막힌 것 빼고)이 끝날 때까지는 안 보냄
#   (교정 명령이 영점 방식 zero_mode 를 바꾸는 것일 수 있어 — 차례가 뒤바뀌면 영점이 '설정이 막음'으로 거절됨). 다시 싣는 간격 = THR_GAP_MS (2분).
#   끝 = 계량기의 이벤트 기록 종류 10 가운데 누가(by) = 원격 명령(3)이고 그 시각이 명령을 처음 보낸 때 뒤인 것이 옴 — 잡았든 거절됐든 한 번으로 끝
#   (거절된 영점은 알아서 다시 보내지 않음 — 결과를 보고 사람이 다시 누름). 계량기 시계가 안 맞으면(2000년) 시각 대신 도착 차례로 봄.
#   끝나면 파일을 지움. 보내는 중 = 기기 칸 zero_want {set_ms, who, why, sent_n, sent_ms, first_sent_ms, blocked?(옛 펌웨어라 안 보내는 까닭 글),
#                        waiting?("cal" = 걸려 있는 교정 명령이 끝나길 기다림)},
#   끝난 것 = zero_done {set_ms, who, why, sent_n, done_ms, ok, result, result_name, old_pa, new_pa, method, method_name, sdp_pa, meas_pa, spread_pa,
#                        by_name, start_unix, event_seq, via, text}
#   옛 펌웨어(마지막 교정값 보고가 형식 1)는 0A 를 모름 → 안 보내고 zero_want.blocked 에 까닭 (교정 명령의 새 칸과 같음).
#   교정 이력에: zero_set · zero_sent · zero_cancelled · zero_blocked, 결과는 종류 10 의 zero 줄에 command{…} 로 붙음.
ZERO_CMD = b"\x0a"
ZERO_SLACK_S = 10          # 계량기 시계가 맥보다 이만큼 늦어도 '명령 뒤'로 봄 (계량기는 2초 넘게 어긋나야 시계를 고침)


def zero_cmd():
    """설정 명령 0A 바이트 (1 B, 인자 없음)"""
    return ZERO_CMD


def _zero_path(eui):
    return os.path.join(THR_DIR, eui.lower() + ".zero.json")


def _zero_want(eui):
    """lora/cmd/<eui>.zero.json 의 영점 명령 {"set_ms", who?, why?} (없거나 JSON 객체가 아니면 None)"""
    try:
        with open(_zero_path(eui), encoding="utf-8") as f:
            w = json.load(f)
    except (OSError, ValueError):
        return None
    if not isinstance(w, dict):
        return None
    note = {k: t for k, t in (("who", _cal_note_text(w.get("who"), CAL_WHO_MAX)), ("why", _cal_note_text(w.get("why"), CAL_WHY_MAX))) if t}
    return dict({"set_ms": w.get("set_ms")}, **note)


def _zero_same(old, w):
    return all(old.get(k) == w.get(k) for k in ("set_ms", "who", "why"))


def _zero_what(w):
    return {"set_ms": w.get("set_ms"), "who": w.get("who") or "", "why": w.get("why") or ""}


def _zero_blocked(cal):
    """영점 명령을 안 보내는 까닭 (없으면 None): 마지막 교정값 보고가 형식 1 = 12/17 앞 펌웨어 (명령 0A 를 모름)"""
    if not isinstance(cal, dict) or not cal or (cal.get("format") or 1) != 1:
        return None
    return "계량기 펌웨어가 옛 판(교정값 보고 형식 1)이라 원격 영점(명령 0A)을 모름 — 안 보냄. 펌웨어를 올려 형식 2 보고가 오면 보냄"


def _zero_sync(dev, eui, now_ms):
    """영점 명령 파일을 기기 칸 zero_want 에 맞춤: 새로 생김(zero_set) · 없어짐 · 바뀜(zero_cancelled) · 막힘(zero_blocked)을 교정 이력에.
    지금 걸려 있는 것(zero_want)을 돌려줌 (없으면 None). 잠금(_lock) 안에서 부름. 예외를 안 냄."""
    try:
        w = _zero_want(eui)
        st = dev.get("zero_want") if isinstance(dev.get("zero_want"), dict) else None
        name = dev.get("name") or eui
        if st is not None and (w is None or not _zero_same(st, w)):
            reason = "replaced" if w is not None else ("invalid" if os.path.exists(_zero_path(eui)) else "removed")
            _cal_history_note(eui, name, "zero_cancelled", now_ms, reason=reason, sent_n=int(st.get("sent_n") or 0), **_zero_what(st))
            dev["zero_want"] = st = None
        if w is None:
            return None
        if st is None:
            st = dev["zero_want"] = dict(w, sent_n=0, sent_ms=None, first_sent_ms=None)
            _cal_history_note(eui, name, "zero_set", now_ms, **_zero_what(w))
        why = _zero_blocked(dev.get("cal"))
        if not why:
            st.pop("blocked", None)
        elif st.get("blocked") != why:
            st["blocked"] = why
            _say(f"영점 명령: {name} 에 안 보냄 — {why}")
            _cal_history_note(eui, name, "zero_blocked", now_ms, reason=why, **_zero_what(w))
        return st
    except Exception as e:
        _say("영점 명령 파일 보기 실패 —", type(e).__name__, e)
        return None


def _zero_peek(eui, now_ms):
    """명령 줄을 안 싣는 대답에서도 영점 명령 파일이 새로 생김 · 없어짐을 기기 칸 · 이력에 반영. 잠금(_lock) 안에서 부름."""
    dev = _devices.get(eui)
    if dev is not None:
        _zero_sync(dev, eui, now_ms)


def _zero_line(eui, now_ms):
    """LTE 대답(서명된 UDP 길)에 실을 영점 명령 줄 "C,0A,40BA" (없거나 · 막혔거나 · 교정 명령이 걸려 있거나 · 아직 다시 보낼 때가 아니면 None).
    잠금(_lock) 안에서 부름. 실을 때마다 교정 이력에 zero_sent 한 줄."""
    dev = _devices.get(eui)
    if dev is None:
        return None
    st = _zero_sync(dev, eui, now_ms)
    if st is None or st.get("blocked"):
        return None
    cw = _cal_want(eui, dev.get("cal"))
    if cw is not None and not _cal_blocked(cw, dev.get("cal")):
        st["waiting"] = "cal"                    # 교정 명령이 먼저 끝나야 함 (위 설명) — 페이지가 왜 안 나가는지 보게
        return None
    st.pop("waiting", None)
    if st.get("sent_ms") is not None and 0 <= now_ms - st["sent_ms"] < THR_GAP_MS:
        return None
    st["sent_ms"] = now_ms
    st["sent_n"] = int(st.get("sent_n") or 0) + 1
    if st.get("first_sent_ms") is None:
        st["first_sent_ms"] = now_ms
    c = zero_cmd()
    print(time.strftime("%H:%M:%S"), f"영점 명령: {dev.get('name') or eui} 에 보냄 ({st['sent_n']}번째) — {c.hex()}", flush=True)
    _cal_history_note(eui, dev.get("name") or eui, "zero_sent", now_ms, sent_n=st["sent_n"], path="udp", cmd=c.hex().upper(), **_zero_what(st))
    return "C,%s,%04X" % (c.hex().upper(), ota_srv.crc16(c))


def _zero_seen(dev, eui, dec, via, now_ms):
    """처음 받은 종류 10 기록 하나: 걸려 있는 원격 영점 명령의 결과면 파일을 지우고 zero_done 을 적고 그 명령{set_ms, who, why, sent_n}을 돌려줌 (아니면 None).
    결과 = 누가(by) 3(원격 명령) · 명령을 한 번이라도 보낸 뒤 · 기록 시각 ≥ 처음 보낸 때 − ZERO_SLACK_S (시계가 안 맞은 기록은 도착 차례만 봄).
    잡았든(ok) 거절됐든 끝 — 거절은 다시 안 보냄. 파일이 그 사이 없어졌으면(취소) 끝으로 안 적음. 잠금(_lock) 안에서 부름."""
    z = dec["zero"]
    st = dev.get("zero_want") if isinstance(dev.get("zero_want"), dict) else None
    if z.get("by") != 3 or st is None or st.get("first_sent_ms") is None:
        return None
    w = _zero_want(eui)
    if w is None or not _zero_same(st, w):
        return None
    t = dec["start_unix"]
    if t >= ACK_RTC_MIN and t < st["first_sent_ms"] // 1000 - ZERO_SLACK_S:
        return None                              # 이 명령보다 앞선 영점 (늦게 온 옛 기록)
    try:
        os.remove(_zero_path(eui))
    except OSError:
        pass
    cmd = dict(_zero_what(st), sent_n=st.get("sent_n"))
    dev["zero_done"] = dict(cmd, done_ms=now_ms, ok=z["ok"], result=z["result"], result_name=z["result_name"], old_pa=z["old_pa"], new_pa=z["new_pa"],
                            method=z["method"], method_name=z["method_name"], sdp_pa=z["sdp_pa"], meas_pa=z["meas_pa"], spread_pa=z["spread_pa"],
                            by_name=z["by_name"], start_unix=t, event_seq=dec["event_seq"], via=via, text=_text_zero(dec))
    dev["zero_want"] = None
    return cmd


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


# ── 연락 간격 (12/17 셋째 묶음 유섭님 — proto_B 3절: LTE 전용 판은 묶음이 실패하면 다음 묶음을 1 → 2 → 4 → 6시간으로 늦춤) ──
# 기기 칸 contact_st = {"ms": 마지막으로 무엇이든 받은 맥 시각, "lora_ms" · "lte_ms": 길마다, "mode"} — 올림이 올 때마다 고침 (_contact_note).
#   mode "min"     매분 오는 기기 (LoRa 가 한 시간 안에 왔음 · 또는 LTE 가 묶음이 아님). 예상 간격 60초, 3분 넘게 안 오면 lost — 전과 같음
#        "hourly"  LTE 한 시간 묶음만 오는 기기 (LoRa 없음 · 한 시간 넘게 안 옴)이고 간격 늘리기를 켰다는 알림이 없음. 예상 3600초, 75분 넘으면 lost — 전과 같음
#        "backoff" 간격 늘리기를 켠 판 = 마지막 종류 14(lte_sum)의 backoff_on 이 참 (LTE 전용 빌드만 켬). 마지막 연락 뒤 묶음 예정 = 1 · 2 · 4 · 8 · 14 · 20시간 …
#                  (놓칠 때마다 다음 간격 1 → 1 → 2 → 4 → 6시간, 계량기의 '이어진 실패 수' 표와 같음). 예정 + 15분을 넘기면 하나 놓친 것:
#                  expect_gap_s = 지금 계량기가 쓰고 있을 간격 (3600 · 3600 · 7200 · 14400 · 21600), contact = ok(하나도 안 놓침) · late(놓쳤지만 7시간 안) · lost(7시간 넘음)
#   PCB3_2 (LoRa + 한 시간 LTE 묶음, 간격 늘리기 없음)는 LoRa 가 오는 동안 늘 min — 바뀐 것 없음.
# 지금 상태는 contact_state(contact_st, 지금 ms) — 시간이 흐르면 바뀌므로 latest.json 에는 안 적음. 페이지 서버(meter_server.py _contact)가 같은 식으로 셈.
# 받은 순번 시계(hold · 빈 칸 건너뛰기)는 이 표를 안 따름 — _ack_contact_ms 설명.
def contact_state(st, now_ms):
    """연락 상태: {"expect_gap_s", "contact", "age_s", "missed", "next_ms", "mode"}. st = 기기 칸 contact_st (없거나 시각이 없으면 값이 다 None).
    missed = 놓친 것으로 보는 연락 수 · next_ms = 다음 연락 예정 (맥 ms)"""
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
        missed, due = 0, CONTACT_BO_S[0]             # due = 마지막 연락 뒤 다음 묶음 예정 (초)
        while age > (due + CONTACT_SLACK_S) * 1000 and missed < 10000:
            missed += 1
            due += CONTACT_BO_S[min(missed, len(CONTACT_BO_S) - 1)]
        out = {"expect_gap_s": CONTACT_BO_S[min(missed, len(CONTACT_BO_S) - 1)],
               "contact": "ok" if not missed else "lost" if age >= CONTACT_LOST_S * 1000 else "late", "next_ms": last + due * 1000}
    return dict(out, age_s=age // 1000, missed=missed, mode=mode)


def _contact_mode(dev, st, at_ms):
    """연락 간격 방식 (위 설명): at_ms = 견줄 시각 (LoRa 가 그 앞 한 시간 안에 왔으면 min). 잠금 안에서 부름"""
    lora = st.get("lora_ms")
    if isinstance(lora, (int, float)) and 0 <= at_ms - lora <= CONTACT_LORA_MS:
        return "min"
    if isinstance(dev.get("lte_sum"), dict) and dev["lte_sum"].get("backoff_on") is True:
        return "backoff"
    p = ((dev.get("track") or {}).get("paths") or {}).get("lte") if isinstance(dev.get("track"), dict) else None
    if isinstance(p, dict) and isinstance(p.get("bursts"), list) and len(p["bursts"]) >= 3:
        return "hourly" if p.get("hourly") else "min"     # 묶음 간격을 2번 넘게 봤음 — 추적 기록의 판정대로
    return "hourly" if st.get("mode") in ("hourly", "backoff") else "min"   # 아직 못 가림(추적을 새로 시작함 등) — 앞 판정을 이어 감


def _contact_seed(dev):
    """contact_st 가 아직 없는 기기 (이 기능 전부터 받던 기기): 추적 기록(track)의 길별 마지막 도착으로 지어냄. 없으면 None"""
    paths = (dev.get("track") or {}).get("paths") if isinstance(dev.get("track"), dict) else None
    get = lambda k: (paths.get(k) or {}).get("last_ms") if isinstance(paths, dict) and isinstance(paths.get(k), dict) else None
    ms = max([x for x in (get("mcu"), get("lora"), get("lte")) if isinstance(x, (int, float))], default=None)
    if ms is None:
        return None
    st = {"ms": ms, "lora_ms": get("lora"), "lte_ms": get("lte"), "mode": None}
    st["mode"] = _contact_mode(dev, st, ms)
    return st


def contact_of(dev, now_ms):
    """기기 하나의 지금 연락 상태 (contact_state 의 값) — contact_st 가 없으면 추적 기록으로 지어냄. 기기 칸을 안 바꿈"""
    st = dev.get("contact_st") if isinstance(dev.get("contact_st"), dict) else _contact_seed(dev)
    return contact_state(st, now_ms)


def _contact_note(dev, via, now_ms):
    """올림 하나가 도착함 (어느 포트든 · _track 뒤에 부름): 기기 칸 contact_st 의 마지막 도착 · 방식을 고침. 잠금 안에서 부름"""
    st = dev.get("contact_st")
    if not isinstance(st, dict):
        st = dev["contact_st"] = {"ms": None, "lora_ms": None, "lte_ms": None, "mode": None}
    st["ms"] = now_ms
    st[via + "_ms"] = now_ms
    st["mode"] = _contact_mode(dev, st, now_ms)


def _gap_text(ms):
    m = round(ms / 60000)
    return f"{m}분" if m < 120 else f"{ms / 3600000:.1f}시간"


def _track_back(key, name, gap, ct):
    """한 길이 gap(ms) 만에 다시 들어왔을 때 남길 사건 (종류, 글) 또는 None (평소 간격). ct = 이번 도착 앞의 연락 상태(contact_of) — 방식만 씀.
    매분 오는 기기(min · ct 없음)와 그런 기기의 LTE 길: 전과 같이 3분(TRACK_GAP_MS) 넘으면 '끊겼었음'.
    한 시간 묶음만 오는 기기(hourly · backoff)의 보고 전체 · LTE 길 (12/17): 75분까지는 평소 간격 — 사건 없음. 넘으면
      간격 늘리기 기기(backoff)가 7시간 안에 오면 '늦게 들어옴'(key_late · 놓친 묶음 수), 그 밖에는 '끊겼었음'(key_back)"""
    mode = (ct or {}).get("mode")
    if mode not in ("hourly", "backoff") or key == "lora":
        return (key + "_back", f"{name} 다시 들어옴 — {round(gap / 60000)}분 끊겼었음") if gap > TRACK_GAP_MS else None
    if gap <= (CONTACT_HOUR_S + CONTACT_SLACK_S) * 1000:
        return None
    if mode == "backoff" and gap < CONTACT_LOST_S * 1000:
        missed = contact_state({"ms": 0, "mode": mode}, gap)["missed"]
        return key + "_late", f"{name} 늦게 들어옴 — {_gap_text(gap)} 만에 (묶음 {missed}번 놓침 · 간격 늘리기)"
    return key + "_back", f"{name} 다시 들어옴 — {_gap_text(gap)} 끊겼었음"


def _track(dev, via, now_ms, port, dec=None, fresh=True, newest=True, ct=None):
    """장시간 시험 기록. via = lora · lte, dec = 풀어 낸 보고(있으면 셀 전압 · 표시를 씀).
    fresh = 처음 받은 기록 (아니면 BOOT 등 사건을 다시 안 냄), newest = 가장 새 보고 (아니면 셀 · 표시를 옛 값으로 안 되돌림) — 12/1 검수 c-2.
    길의 도착(처음/마지막 · 수)은 같은 기록이 또 와도 셈 — 그 길이 살아 있다는 뜻.
    ct = 이번 도착 앞의 연락 상태 (contact_of — 12/17): '다시 들어옴' 사건의 한도를 기기마다 달리 봄 (_track_back)"""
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
            back = _track_back(key, {"mcu": "보고 전체", "lora": "LoRa", "lte": "LTE"}[key], now_ms - p["last_ms"], ct)
            if back:
                _track_event(tr, now_ms, back[0], back[1])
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
        for k in [k for k in _ota_eui if m.get(k[0]) != k[1]]:
            del _ota_eui[k]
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
    if not _ota_same_dev(eui, name, c):
        return None
    return name, c[1], c[2]


def _ota_same_dev(eui, name, c):
    """올려 둔 파일이 이 기기용인가 (12/17 유섭님): 파일의 프로그램 부분(꼬리 80 B 앞)에 이 기기 DevEUI 8 바이트(EUI 16진 글자 차례 그대로)가 있어야 함.
    기기마다 키 · DevEUI 가 펌웨어에 들어 있어, 다른 기기의 파일을 받으면 그 기기 행세를 하게 됨 → 없으면 안 알리고 줄도 안 줌.
    (기기, 파일)마다 한 번만 보고 기억함 — 거절 로그도 그때 한 줄 (파일이 바뀌면 다시 봄). c = _ota_files 의 (파일 시각 · 크기, 내용, 꼬리를 푼 것)"""
    k = (eui, name)
    r = _ota_eui.get(k)
    if r is None or r[0] != c[0]:
        try:
            ok = bytes.fromhex(eui) in c[1][:len(c[1]) - ota_srv.TRAILER]
        except ValueError:
            ok = False
        r = _ota_eui[k] = (c[0], ok)
        if not ok:
            _ota_log(f"갱신: {name} 을 {eui} 에 안 알림 — 파일 안에 이 기기 DevEUI 8 바이트가 없음 = 다른 기기용으로 빌드한 펌웨어"
                     f" (받으면 그 기기의 키 · DevEUI 로 켜짐). 이 기기용으로 빌드해 tools/ota_pack.py --eui {eui} 로 다시 묶을 것")
    return r[1]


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
ACK_CONTACT_MS = (CONTACT_HOUR_S + CONTACT_SLACK_S) * 1000   # = 75분. 이보다 오래 1분 보고가 없다 오면 연락이 끊겼던 것 — hold · 빈 칸 시계를 새로 (LTE 묶음 60분 + 8분 + 여유)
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
        if ak.get("rx_ms") is not None and now_ms - ak["rx_ms"] > _ack_contact_ms(dev):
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


def _ack_contact_ms(dev):
    """받은 순번 시계(hold 3시간 · 빈 칸 건너뛰기 6시간)가 '연락이 이어졌다'고 보는 한도 (ms) — 기기의 평소 묶음 간격(1시간) + 묶음 길이 + 여유 = 75분.
    12/17 셋째 묶음: 연락 간격 방식(contact_st.mode)이 backoff 여서 계량기가 묶음을 2 · 4 · 6시간으로 늦춘 동안에도 이 한도는 안 늘림 —
    두 시계는 '그동안 계량기가 다시 보낼 기회(묶음)가 있었다'를 시간으로 세는 것인데, 놓친 묶음 동안은 기회가 없었음.
    늘어난 간격을 '이어진 연락'으로 치면 6시간 만에 돌아온 첫 줄에서 맨 앞 빈 칸을 바로 건너뛰고(계량기는 돌아오면 S 뒤를 다 다시 보내는데도),
    새로 세던 기기는 밀린 기록이 오기도 전에 hold 가 풀림. 그래서 평소 간격을 넘긴 틈은 기기 방식과 상관없이 늘 '끊겼던 것' — 시계를 새로.
    (한 시간 묶음이 기본인 지금 펌웨어는 모든 기기가 같은 값. 평소 간격이 다른 기기가 생기면 여기서 기기마다 달리 줄 것)"""
    return ACK_CONTACT_MS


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
# 대답에 이 줄을 실어 LTE 로도 맞추게 함 — 1분 보고에 TIME_UNSYNCED 가 있으면 10분에 한 번, 아니어도 한 시간에 한 번(시계 밀림, 12/17 유섭님 —
# 전엔 하루에 한 번). 계량기 묶음은 3599–3609초마다 와서 60분으로 견주면 한 묶음 걸러 실리므로 50분으로 둠 → 매시간 묶음마다 한 번.
# 계량기는 2초 넘게 어긋날 때만 RTC 를 고침. 줄에 기기 표시가 없어 POST 에 기기가 하나일 때만 실음 (A 줄과 같음).
# 실을 때마다 시각 맞춤 기록(lora/timesync-YYYY-MM-DD.csv)에 한 줄 (12/17, _timesync_note).
TIME_LINE_GAP_MS = 10 * 60 * 1000
TIME_LINE_HOUR_MS = 50 * 60 * 1000
_time_sent = {}   # dev_eui → 마지막으로 T 줄을 실은 ms (메모리만 — 다시 켜면 기기마다 첫 대답에 한 번 실음)


def time_line(now_ms):
    s = int(now_ms // 1000) & 0xFFFFFFFF
    return "T,%08X,%04X" % (s, ota_srv.crc16(s.to_bytes(4, "big")))


def _time_lte_reply(euis, unsynced, replies, now_ms, signed=False):
    """대답에 T 줄을 실을지 정하고 실음 (C 줄 바로 뒤, 없으면 맨 앞 — 뒤에 오는 A 줄이 그 앞에 끼어듦). 잠금 밖에서 불러도 됨(딕셔너리 한 칸).
    실었으면 시각 맞춤 기록에 한 줄: reason = unsynced(시계 안 맞음 표시가 있던 기기) · periodic(주기), path = udp(signed) · https."""
    if len(euis) != 1:
        return
    eui = euis[0]
    last = _time_sent.get(eui, 0)
    if (eui in unsynced and now_ms - last >= TIME_LINE_GAP_MS) or now_ms - last >= TIME_LINE_HOUR_MS:
        replies.insert(1 if replies and replies[0].startswith("C,") else 0, time_line(now_ms))
        _time_sent[eui] = now_ms
        _timesync_note(eui, (_devices.get(eui) or {}).get("name") or LOCAL_NAMES.get(eui) or eui, "sent", now_ms,
                       reason="unsynced" if eui in unsynced else "periodic", path="udp" if signed else "https",
                       sent_unix=int(now_ms // 1000) & 0xFFFFFFFF)


def _want_snap(eui):
    """기기에 걸려 있는 명령 상태(셀 문턱 · 교정 · 영점)를 견주기 쉬운 글로 — 대답 줄을 정한 뒤 바뀌었으면 latest.json 을 바로 씀. 잠금(_lock) 안에서 부름"""
    dev = _devices.get(eui) or {}
    try:
        return json.dumps([dev.get("batt_thr_want"), dev.get("cal_want"), dev.get("zero_want")], sort_keys=True, default=str)
    except (TypeError, ValueError):
        return None


def handle_lte(text, now_ms=None, bad=None, signed=False):
    """LTE 로 온 본문: 한 줄에 '<DevEUI 16진>,<포트>,<보고 16진>' (여러 줄 가능 — 나중에 묶어 보낼 때). 이벤트 기록은 '<DevEUI>,9,<40 hex>'.
    (받은 줄 수, 대답 본문에 실을 줄들)을 돌려줌 — 실을 줄 차례는 원격 갱신 · 문턱 · 교정 명령 "C,…" → 받은 순번 "A,…" → 갱신 줄 "F,…" (없으면 빈 목록).
    signed = True(UDP 길 — 대답이 서명됨)일 때만 교정 명령 05 를 실음: 계량기는 HTTPS 본문으로 온 05 를 버림 (12/17).
    bad = None(HTTPS 길): 틀린 줄 하나면 예외 — 본문 전체를 400 으로.
    bad = 목록(UDP 길, 12/7 검수 고7): 줄마다 따로 처리하고 틀린 줄만 건너뜀 — (줄 번호, 까닭)을 bad 에 보탬.
    signed 가 아니면(HTTPS 길) 아는 기기의 줄만 받음 (12/17, _lte_known) — 모르는 기기의 줄은 버리고 셈 (받은 줄 수에 안 들어감 · 예외 아님)."""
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
            if not signed and not _lte_known(eui):
                _lte_unknown_note(eui, now_ms)   # HTTPS 길은 아는 기기만 (12/17) — 기기를 새로 만들지 않고 버림
                continue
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
        hist_n = _cal_hist_n
        wants = {eui: _want_snap(eui) for eui in euis}
        for eui in euis:
            try:
                c = _ota_offer_line(eui, now_ms)
            except Exception as e:  # 갱신 쪽 문제로 보고 받기를 막지 않게
                c = None
                print("갱신 알림 실패:", type(e).__name__, e, flush=True)
            if not c:
                c = _thr_line(eui, now_ms)   # 셀 문턱 (12/3) — 계량기는 명령 줄을 한 번에 하나만 받음, 갱신이 먼저
            if not c and signed:
                c = _cal_line(eui, now_ms)   # 교정 명령 (12/17) — 갱신 · 셀 문턱 다음, 서명된 UDP 대답에만
            else:
                _cal_hist_peek(eui, now_ms)  # 교정 이력 (12/17): 줄을 안 실을 때도 새로 적은 것 · 취소는 적음
            if not c and signed:
                c = _zero_line(eui, now_ms)  # 원격 영점 (12/17) — 맨 끝 차례, 서명된 UDP 대답에만
            else:
                _zero_peek(eui, now_ms)      # 줄을 안 실을 때도 영점 명령 파일이 생김 · 없어짐은 반영
            if c:
                replies.insert(0, c)   # 명령 줄을 맨 앞에 (대답 첫 토막에 들어가게)
        # 이력 줄을 썼으면 그 상태(cal_hist · cal_want)도 바로 남김 — 다시 켰을 때 같은 줄을 또 안 쓰게.
        # 보내는 중인 명령의 상태(보낸 횟수 · 막힘 · 기다림)가 바뀌었을 때도 (12/17 — 페이지가 바로 보게)
        if _cal_hist_n != hist_n or any(_want_snap(eui) != wants[eui] for eui in euis):
            try:
                _save(now_ms)
            except OSError as e:
                _say("latest.json 을 못 씀 —", e)
    _time_lte_reply(euis, unsynced, replies, now_ms, signed)   # 서버 시각 "T,…" (12/15)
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


# HTTPS 길(/lte/<토큰>)은 아는 기기만 (12/17 유섭님): 서명이 없는 길이라, 전엔 토큰만 알면 아무 DevEUI 로나 기기를 새로 만들 수 있었음.
#   아는 기기 = latest.json 에 이미 있음(LoRa 로 가입 · 보고한 기기, 전부터 받던 기기) · LOCAL_NAMES · UDP 키가 있음.
#   모르는 기기의 줄은 버리고(대답은 전과 같은 200 — 받은 줄 수에만 안 들어감) lora/lte_unknown.json 에 셈.
#   로그는 기기마다 1시간에 한 줄 · 다 합쳐 1시간에 LTE_UNKNOWN_LOG_MAX 줄 (DevEUI 를 바꿔 가며 보내도 로그가 안 넘치게).
#   새 기기를 HTTPS 길로 받으려면 LOCAL_NAMES 에 올리거나(다시 켬) UDP 키를 만듦 — LoRa(ChirpStack) · UDP 길은 이 검사를 안 거침.
LTE_UNKNOWN_LOG_MS = 3600 * 1000
LTE_UNKNOWN_LOG_MAX = 30
LTE_UNKNOWN_MAX = 200      # 셈을 두는 기기 수 (가장 최근에 본 것)
_lte_unknown = {"total": 0, "devices": {}, "log_ms": 0, "log_n": 0}   # devices: DevEUI → {n, first_ms, last_ms, said_ms}
_lte_unknown_next = 0.0    # 다음에 lte_unknown.json 을 쓸 때 (monotonic)


def _lte_known(eui):
    """HTTPS 길로 온 줄을 받아도 되는 기기인가 (eui = 소문자 16진 16글자)"""
    if eui in _devices or eui in LOCAL_NAMES:
        return True
    try:
        with _udp_lock:
            return bytes.fromhex(eui) in _udp_load_keys()
    except Exception:
        return False


def _lte_unknown_note(eui, now_ms):
    """HTTPS 길로 온 모르는 기기의 줄 하나를 셈 (버림). 파일은 10초에 한 번만 씀. 잠금 밖에서 부름 (안에서 _lock 을 잡음)"""
    global _lte_unknown_next
    with _lock:
        u = _lte_unknown
        u["total"] += 1
        rec = u["devices"].pop(eui, None) or {"n": 0, "first_ms": now_ms, "last_ms": now_ms, "said_ms": None}
        u["devices"][eui] = rec                      # 맨 뒤로 (최근에 본 차례)
        rec["n"] += 1
        rec["last_ms"] = now_ms
        while len(u["devices"]) > LTE_UNKNOWN_MAX:
            del u["devices"][next(iter(u["devices"]))]
        if not 0 <= now_ms - u["log_ms"] < LTE_UNKNOWN_LOG_MS:
            u["log_ms"], u["log_n"] = now_ms, 0      # 로그 한도 창을 새로
        if (rec["said_ms"] is None or not 0 <= now_ms - rec["said_ms"] < LTE_UNKNOWN_LOG_MS) and u["log_n"] < LTE_UNKNOWN_LOG_MAX:
            rec["said_ms"] = now_ms
            u["log_n"] += 1
            _say(f"LTE(HTTPS) 모르는 기기 {eui} 의 줄을 버림 (이 기기 {rec['n']}줄째 · 모르는 기기 모두 {u['total']}줄) — 받으려면 LOCAL_NAMES 에 올리거나"
                 " UDP 키를 만듦 · 이 기기는 1시간에 한 번만 찍음")
        t = _mono()
        if t >= _lte_unknown_next:
            _lte_unknown_next = t + 10
            try:
                os.makedirs(LOG_DIR, exist_ok=True)
                tmp = os.path.join(LOG_DIR, "lte_unknown.json.tmp")
                with open(tmp, "w", encoding="utf-8") as f:
                    json.dump({"updated_ms": now_ms, "total": u["total"], "devices": u["devices"]}, f)
                os.replace(tmp, os.path.join(LOG_DIR, "lte_unknown.json"))
            except OSError:
                pass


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
            _, lines = handle_lte("".join(f"{eui.hex()},{p},{b.hex()}\n" for p, b in items), now_ms, bad=bad, signed=True)   # 잠금은 handle_event 안에서 잡음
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
        if res == "reset":
            _tfix_reset(dev)                  # 순번을 다시 셈 — 시각 고치기가 기다리던 옛 순번은 버림 (12/17)
        rtc1 = dec1 is not None and isinstance(dec1.get("unix_s"), int) and ACK_RTC_MIN <= dec1["unix_s"] <= now_ms // 1000 + 86400
        if dec1 is not None and hit is None and res == "dup" and rtc1:
            # recent(4시간) 밖의 옛 기록 — 같은 순번이 다른 시각으로 recent 에 있으면(이상한 경우) 새 기록으로 둠.
            # 시계가 안 맞은 보고는 옛것인지 순번이 되감긴 새것인지 못 가리므로 버리지 않고 저장 (12/3 검수 14번 — 전엔 바이트도 안 남음)
            old_dup = not any(r.get("port") == 1 and r.get("seq") == dec1["seq"] for r in dev["recent"])
        fresh = hit is None and not old_dup
        newest = dec1 is not None and fresh and _min_newer(dec1, dev.get("last"), res == "reset")
        try:
            if port != 1 or dec1 is not None:    # 못 푼 1분 보고는 전처럼 추적에도 안 넣음
                ct = contact_of(dev, now_ms)      # 이번 도착 앞의 연락 상태 (12/17 — 기기마다 다른 '끊김' 한도)
                _track(dev, via, now_ms, port, dec1, fresh=fresh, newest=newest, ct=ct)
                _contact_note(dev, via, now_ms)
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
                _sens_quiet(dev, now_ms)   # 센서 상태(종류 8 · 9): '풀림' 기록 없이 사라졌을 때 풀기 (12/17)
            dev["recent"].append(row)
            del dev["recent"][:-RECENT_MAX]
            _tfix_row(dev, eui, name, row, now_ms)   # 안 맞춘 시계로 만든 기록의 시각 고치기 (12/17 — CSV 줄은 원래 값 그대로)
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
            prev_cal = dev.get("cal")
            dev["cal"] = dict(report_decode.decode_cal(raw), rx_ms=now_ms)
            what = f"{name} 교정값 보고"
            note = {}
            done = _cal_seen(dev, eui, now_ms, note)
            _cal_hist_report(dev, eui, name, prev_cal, done, via, now_ms, note.get("parts"))   # 교정 이력 (12/17): 처음 · 들어감 · 바뀜
            if done:                             # 교정 명령 (12/17) — 보내던 값이 들어감
                what += " — 페이지에서 보낸 것 들어감"
                if via == "lte":
                    print(time.strftime("%H:%M:%S"), what, flush=True)   # LTE 쪽은 돌려준 글을 안 찍음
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
