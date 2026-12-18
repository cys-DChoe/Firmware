#!/usr/bin/env python3
"""기록 찾아보기 도구 get_logs (12/18) 시험 — 페이지 MCP 서버 bench/claude-page/meter_server.py 의 읽기 전용 도구.

    python3 bench/server/test_logs.py          # 그냥 돌리면 됨 (pytest 없이, assert 만)

보는 것:
  · 종류 목록 (kind 를 비움): 종류 12개 · 날짜는 새 날짜부터 · 파일 수 · 바이트 수 · 기록 폴더가 없어도 ok
  · 틀린 값: 모르는 종류 · 날짜 꼴 · DevEUI 꼴 · 정수가 아닌 offset · limit · 너무 긴 찾을 글 · 글이 아닌 kind(0 · False · [] 도) · date · dev_eui
  · CSV: 첫 줄(칸 이름)의 BOM 을 뗌 · 머리 앞 빈 줄 · 빈 줄 건너뜀 · 따옴표 칸 · 종류마다 제 파일만 (lte- 와 live-lte- 가 안 섞임)
    머리보다 칸이 많은 줄은 '+1' · '+2' 칸에 · 겹친 · 빈 칸 이름은 a_2 · 칸6 · 머리의 '+1' 은 '칸+1' · 칸 이름도 가리고 40글자에서 자름
    columns = 읽은 파일들의 머리 칸 + 가장 넓은 줄만큼의 '+n' (줄이 0개여도 · 쪽마다 같음) · timefix · lte-summary 의 -cN 파일도 읽음
  · 날짜 거르기: 날짜별 파일은 그 날 파일만, jsonl 은 줄에 그 날짜 글이 있는 것만, 글 로그(rx · rxerr)는 날짜를 안 봄
  · 찾을 글: 낱말 여러 개 = 모두 든 줄 (대소문자 안 가림) — 가린 뒤의 글에서 찾음 (가려진 토큰 조각 · CSV 비밀 칸 · jsonl 비밀 필드는 0줄,
    보고 hex 는 찾아짐)
  · 기기 거르기: CSV · jsonl 은 DevEUI, 글 로그는 latest.json 의 기기 이름으로도 (latest.json 이 어떤 모양이어도 예외 없음)
  · 차례: 새 줄부터 / 옛 줄부터 — 두 날짜 파일 사이 · 한 파일 안 · 같은 날 두 파일은 고친 시각(mtime) 차례 · offset · limit (total 은 늘 맞는 줄 수) · limit 1–500
  · 시계 맞춤: 칸 이름이 다른 두 파일(10칸 · 13칸) → columns 는 합친 것, 줄은 거기에 맞춤
  · jsonl: 칸은 늘 time · eui · name · kind · 내용 (text 가 내용 맨 앞 · time null = 빈 글 · text 0 도 남음) · 깨진 줄도 그대로 돌려줌
  · 줄 나눔은 "\\n" 만 (끝의 "\\r" 하나는 뗌) — 줄 안의 "\\r" · U+2028 · \\x0c · \\x85 로는 안 나뉨
  · 긴 칸은 잘라 … · 응답이 크면 거기서 끊고 truncated · 상한보다 큰 한 줄은 쪽의 첫 줄일 때 잘라서 줌 (이어 받기가 멈추지 않게)
  · 가림: 주소(scheme://) · /lte/<토큰> · 터널 주소 · Bearer · 이름=값(token · key · password · secret · authorization · host, 따옴표 · JSON 꼴) ·
    집 폴더 · IPv4 · 긴 16진 · CSV 의 비밀 칸(겹친 이름도) · jsonl 의 비밀 필드(안쪽까지) — 평범한 글 · 보고 hex · 32자 cmd · localhost 는 그대로
  · 표에 없는 파일 · 링크(symlink) · 이름 끝에 줄바꿈이 붙은 파일은 어느 종류에도 안 나옴 · 도구는 읽기만 함
  · full=True (내려받기용): 칸 · 줄을 안 자름 · limit 1–2000 · jsonl 은 가린 JSON 한 줄을 '줄' 한 칸에 · 가림은 같음 · truncated 쪽을 이어 받으면
    모든 줄이 한 번씩 · 보통 모드는 그대로 · 결과에 full 열쇠

test_zero.py 처럼 meter_server.py 를 임시 폴더로 복사해 거기서 불러옴. 기록도 임시 폴더에만 만듦 (진짜 기록 폴더는 안 읽음).
"""
import csv
import importlib.util
import json
import os
import shutil
import sys
import tempfile
import types

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
TMP = tempfile.mkdtemp(prefix="logs_test_")
SRV = os.path.join(TMP, "srv")
LOGS = os.path.join(TMP, "logs")          # 처음에는 안 만듦 — '기록 폴더 없음'부터 봄
LORA = os.path.join(LOGS, "lora")
OUTSIDE = os.path.join(TMP, "outside")    # 기록 폴더 밖 (링크가 가리키는 곳)

os.makedirs(SRV)
shutil.copy(os.path.join(HERE, "..", "claude-page", "meter_server.py"), SRV)
os.environ["METER_LOG_DIR"] = LOGS
sys.path[:] = [p for p in sys.path if os.path.abspath(p or ".") != HERE]
sys.path.insert(0, SRV)


def _load(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(SRV, name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


def _fake_mcp():
    """meter_server.py 가 부르는 mcp 패키지 자리 (이 시험은 도구 함수를 바로 부름)"""
    class FastMCP:
        def __init__(self, name):
            self.name = name

        def tool(self, **_kw):
            return lambda fn: fn

        def run(self):
            pass

    fm = types.ModuleType("mcp.server.fastmcp")
    fm.FastMCP = FastMCP
    ty = types.ModuleType("mcp.types")
    ty.ToolAnnotations = lambda **kw: kw
    sys.modules.update({"mcp": types.ModuleType("mcp"), "mcp.server": types.ModuleType("mcp.server"),
                        "mcp.server.fastmcp": fm, "mcp.types": ty})


_fake_mcp()
ms = _load("meter_server")
G = ms.get_logs

KINDS = ("min_lte", "min_lora", "events", "live_lte", "live_lora", "timesync", "timefix", "lte_sum", "boot", "cal", "rx", "rxerr")
CSV_KINDS = KINDS[:8]
JCOLS = ["time", "eui", "name", "kind", "내용"]
D16, D17 = "2026-12-16", "2026-12-17"
EA, EB, EC, ED, EN = ("70b3d57ed00f000%d" % i for i in range(1, 6))   # EC = latest.json 에 없는 기기 · ED = 이름 없는 기기 · EN = 기기 칸이 null
NA, NB = "Meter-A", "Meter-B"
T0 = 1797500000                                                       # 파일 고친 시각(mtime)의 기준 — 같은 날 두 파일의 차례를 정하려고 직접 줌
H32 = "0123456789abcdef" * 2                                          # 32자 16진 (교정 명령 cmd 꼴)
H32B = "fedcba9876543210" * 2                                         # CSV 의 hex 가 아닌 칸에 통째로 든 32자 16진 — 가려짐
HEX48, HEX56 = "0103" + "5a" * 22, "0c" * 28                          # 보고 16진 (60자 안쪽)
PLAIN1 = "10:12:14 gasmeter-pcb3-3-01 이벤트 #11 켜짐 · 전원 · 판 6B23CC0B (LTE)"   # 가릴 것이 없는 평범한 글
PLAIN2 = "v1.2.3 12.5 Pa"

# 1분 기록 (LTE) — 두 날짜 파일, 순번 1–3 은 16일 · 4–7 은 17일
MIN_HEAD = ["rx_time", "dev_eui", "name", "fcnt", "seq", "pg_pa", "flags", "flag_names", "hex"]
MIN_16 = [[D16 + "T23:57:00.100", EA, NA, "", 1, 2001, 0, "", "0101"],
          [D16 + "T23:58:00.100", EB, NB, "", 2, 1999, 2, "LOW_BATT", "0102"],
          [D16 + "T23:59:00.100", EA, NA, "", 3, 2002, 6, "LOW_BATT, TIME_UNSYNCED", "0103"]]   # 쉼표가 든 칸 (따옴표로 쌈)
MIN_17 = [[D17 + "T00:00:00.100", EA, NA, "", 4, 2003, 0, "", "0104"],
          [D17 + "T00:01:00.100", EB, NB, "", 5, 1998, 4, "TIME_UNSYNCED", "0105"],
          [D17 + "T00:02:00.100", EA, NA, "", 6, 2004, 2, "LOW_BATT", "0106"],
          [D17 + "T00:03:00.100", EA, NA, "", 7, 2005, 0, "", "0107"]]

# 가려야 하는 글 (줄 · 칸 어디에 있어도 응답에 나오면 안 됨)
TOK = "AbCdEf123456_-xyzQ"
SECRETS = (TOK, "blue-sky-demo", "trycloudflare", "some-name", "ply.gg", "ZZTOKEN12345", "10.20.30.40", "hunter2xyz", "Kk99887766",
           "Ss55443322", "ZZJSON888", "ZZREPR999", "ZZAPI222", "ZZQUOT111", "ZZBEAR777", "somebody", "pi9", "user9", "pw9",
           "broker.example", "192.168.77.41", "9f9f9f9f", "ZZODD333", "0.0.0.0", "ZZJTOK5", "ZZJHOST6", "cdcdcdcd", "ZZCOLTOK1",
           "ZZCOLKEY2", "ZZCOLHOST3", "ZZHEADTOK9", "ZZCOLHOST4", "ZZCOLTOK5", "ZZCOLHOST6", "ZZNEST7", "ZZDEEP8", "fedcba98")
SEC_TEXT = f"token=ZZTOKEN12345 host=10.20.30.40 /lte/{TOK} 끝"
SEC_SHOWN = "token=(가림) host=(가림) /lte/… 끝"

# 1분 기록 (LoRa) — 가릴 글 · 긴 칸 · 보고 16진 · 평범한 글
LORA_HEAD = ["rx_time", "dev_eui", "name", "seq", "hex", "text"]
LORA_17 = [[D17 + "T03:00:00.000", EA, NA, 1, "0a" * 200, SEC_TEXT],
           [D17 + "T03:01:00.000", EA, NA, 2, "0b" * 80, "some-name.gl.at.ply.gg:25565"],
           [D17 + "T03:02:00.000", EA, NA, 3, HEX48, PLAIN2],
           [D17 + "T03:03:00.000", EB, NB, 4, HEX56, PLAIN1]]

# 빠른 보고 (LoRa) — 머리(4칸)보다 칸이 많은 줄 (수신기가 칸을 늘린 날의 옛 파일이 이렇게 됨)
LIVE4 = ["rx_time", "dev_eui", "name", "live_seq"]
LIVE_16 = [[D16 + "T12:00:00.000", EA, NA, 1],
           [D16 + "T12:00:05.000", EA, NA, 2, "X1", "X2"],
           [D16 + "T12:00:10.000", EB, NB, 3, "Y1"]]

# 시계 맞춤 — 칸을 늘린 날(17일)은 옛 10칸 파일과 13칸 파일(-c13)이 같이 있음 (lora_rx.py _csv_day_path). -c13 이 나중에 쓴 파일
TS13 = ["time", "dev_eui", "name", "kind", "reason", "path", "sent_unix", "old_unix", "new_unix", "diff_s",
        "unsynced_before", "set_via", "event_seq"]
TS10 = TS13[:10]
TS_16 = [[D16 + "T10:00:00.000", EA, NA, "sent", "periodic", "udp", 1797382800, "", "", ""],
         [D16 + "T22:00:00.000", EB, NB, "sent", "unsynced", "https", 1797426000, "", "", ""]]
TS_17 = [[D17 + "T01:00:00.000", EA, NA, "sent", "periodic", "udp", 1797436800, "", "", ""],
         [D17 + "T02:00:00.000", EB, NB, "sent", "periodic", "udp", 1797440400, "", "", ""]]
TS_17C = [[D17 + "T15:00:00.000", EA, NA, "stepped", "drift", "lte", "", 1797487190, 1797487200, 10, 0, "lte", 41],
          [D17 + "T16:00:00.000", EB, NB, "stepped", "unsynced", "lora", "", 100, 1797490800, 1797490700, 1, "lora", 42]]

# 시각 고침 — 칸을 늘린 날의 -c9 파일도 (수신기 _csv_day_path 가 timefix · lte-summary 에도 이렇게 씀). -c9 가 나중에 쓴 파일
TF_HEAD = ["time", "dev_eui", "name", "seq", "unix_s", "unix_fix_s", "diff_s", "event_seq"]
TF9 = TF_HEAD + ["note"]
TF_17 = [[D17 + "T15:00:01.000", EA, NA, 11, 120, 1797487201, 1797487081, 41],
         [D17 + "T15:00:01.001", EA, NA, 12, 180, 1797487261, 1797487081, 41]]
TF_17C = [[D17 + "T18:00:00.000", EB, NB, 13, 240, 1797498000, 1797497760, 42, "늘린 칸"]]

# LTE 연결 요약 — 머리 앞에 빈 줄 · 겹친 · 빈 · 긴 칸 이름 · 비밀 칸(겹친 host · token · 빈칸 붙은 Host) · 가릴 칸 이름 · '+1' 이라는 칸 이름
# (진짜 파일은 이렇지 않음 — 머리 다듬기를 보려는 것). 16일에는 -c4 파일 하나
LS_HEAD_RAW = ["time", "dev_eui", "name", "a", "a", "", "a", "h" * 50, "token", "udp_key", "host", "note", "cmd", "hex", "/lte/ZZHEADTOK9",
               "host", "token", " Host ", "+1"]
LS_HEAD = ["time", "dev_eui", "name", "a", "a_2", "칸6", "a_3", "h" * 40 + "…", "token", "udp_key", "host", "note", "cmd", "hex", "/lte/…",
           "host_2", "token_2", "Host", "칸+1"]
LS_ODD = "a\u2028b\x0cc"                                               # 줄바꿈이 아닌 글자 — 한 줄 그대로
LS_17 = [[D17 + "T05:00:00.000", EA, NA, 1, 2, 3, 4, 5, "ZZCOLTOK1", "ZZCOLKEY2", "ZZCOLHOST3", PLAIN2, H32B, H32, "끝1",
          "ZZCOLHOST4", "ZZCOLTOK5", "ZZCOLHOST6", "p1"],
         [D17 + "T06:00:00.000", EB, NB, 6, 7, 8, 9, 10, "", "", "", LS_ODD, "0a40ba", "", "끝2", "", "", "", "p2"]]
LS_SHOWN = [[D17 + "T05:00:00.000", EA, NA, "1", "2", "3", "4", "5", "(가림)", "(가림)", "(가림)", PLAIN2, "(가림)", H32, "끝1",
             "(가림)", "(가림)", "(가림)", "p1"],
            [D17 + "T06:00:00.000", EB, NB, "6", "7", "8", "9", "10", "", "", "", LS_ODD, "0a40ba", "", "끝2", "", "", "", "p2"]]
LS4 = ["time", "dev_eui", "name", "fails"]
LS_16C = [[D16 + "T07:00:00.000", EA, NA, 2]]

# 수신기 로그 (글) — (파일의 줄, 돌려주는 줄 — None 이면 그대로). 줄은 "HH:MM:SS 글", 기기는 이름으로 찍힘
RX_PAIRS = [
    ("LoRa 보고 수신 대기 0.0.0.0:8090", "LoRa 보고 수신 대기 (IP 가림)"),
    (f"09:00:01 {NA} 1분 보고 seq 1 pg 2001 Pa", None),
    (f"09:00:02 {NB} 1분 보고 seq 2 pg 1999 Pa", None),
    ("09:00:03 영점 명령: METER-A 에 보냄 (1번째) — 0a40ba", None),          # 이름의 대소문자가 다름
    (f"09:00:04 버림: up {EA} ValueError 짧음", None),                       # 이름 없이 DevEUI 만
    (f"09:00:05 {D17} 날짜가 든 줄 {NB}", None),
    ("", None),                                                              # 빈 줄 — 안 셈
    (f"09:00:06 {D16} 어제 날짜가 든 줄", None),
    (f"09:00:07 이름 없는 기기 {ED} 보고", None),
    (f"09:00:08 POST /lte/{TOK} 200", "09:00:08 POST /lte/… 200"),
    ("09:00:09 터널 https://blue-sky-demo.trycloudflare.com 열림", "09:00:09 터널 (주소 가림) 열림"),
    ("09:00:10 터널 some-name.gl.at.ply.gg:25565 열림", "09:00:10 터널 (주소 가림) 열림"),           # 포트까지 가림
    ("09:00:11 연결 token=ZZTOKEN12345 됨", "09:00:11 연결 token=(가림) 됨"),
    ("09:00:12 서버 host=10.20.30.40 포트 8443", "09:00:12 서버 host=(가림) 포트 8443"),
    ("09:00:13 Password: hunter2xyz, KEY = Kk99887766, secret:Ss55443322; 끝", "09:00:13 Password=(가림), KEY=(가림), secret=(가림); 끝"),
    ("09:00:14 긴 줄 " + "가" * 700, None),
    ("09:00:15 딱 맞는 줄 " + "나" * (600 - len("09:00:15 딱 맞는 줄 ")), None),
    ('09:00:16 대답 {"lte_token":"ZZJSON888","n":1}', '09:00:16 대답 {lte_token=(가림),"n":1}'),     # JSON 꼴 · 앞에 붙은 이름(lte_)
    ("09:00:17 설정 {'udp_key': 'ZZREPR999'} api_key: ZZAPI222 X-Token=\"ZZQUOT111\"",
     "09:00:17 설정 {udp_key=(가림)} api_key=(가림) X-Token=(가림)"),                                # 따옴표 꼴
    ("09:00:18 보냄 Bearer ZZBEAR777 끝", "09:00:18 보냄 Bearer (가림) 끝"),
    ("09:00:19 기록 폴더 /Users/somebody/bench/server/logs · /home/pi9/x.log", "09:00:19 기록 폴더 ~/bench/server/logs · ~/x.log"),
    ("09:00:20 브로커 mqtt://user9:pw9@broker.example.org:1883/topic 연결", "09:00:20 브로커 (주소 가림) 연결"),
    ("09:00:21 게이트웨이 192.168.77.41:8080 응답", "09:00:21 게이트웨이 (IP 가림) 응답"),
    ("09:00:22 읽음 " + "9f" * 32 + " 끝", "09:00:22 읽음 (16진 가림) 끝"),                           # 60자 넘는 16진 덩이
    ("09:00:23 보고 " + HEX56 + " 받음", None),                                                      # 보고 16진(56자)은 그대로
    ("09:00:24 받는 길 /lte/ab%2Dcd.ef~ZZODD333 끝", "09:00:24 받는 길 /lte/… 끝"),
    ("09:00:25 Host: blue-sky-demo.trycloudflare.com", "09:00:25 Host: (주소 가림)"),
    (PLAIN1, None),
    ("10:12:15 fw " + PLAIN2 + " a\u2028b\x0cc\x85d\re", None),                                      # 줄바꿈이 아닌 글자(줄 안의 \r 도) — 한 줄 그대로
]
RX = [p[0] for p in RX_PAIRS]
RXF = [p[1] or p[0] for p in RX_PAIRS if p[0].strip()]                 # 안 자른 모습 (full) — 옛 줄부터
RXS = [t if len(t) <= 600 else t[:600] + "…" for t in RXF]             # 보통 모드 (600글자에서 자름)
RXMAP = dict(zip([ln for ln in RX if ln.strip()], RXS))
BULK = ["%02d:%02d:%02d 묶음 줄 %04d" % (i // 3600, i // 60 % 60, i % 60, i) for i in range(2100)]   # 수신기 오류 로그 — 쪽 넘김 · 상한용
NBULK = len(BULK)

# 교정 이력 (jsonl) — 옛 줄부터
_J = dict(ensure_ascii=False, separators=(",", ":"))
CAL = ['[1,2,3]',                                                                                  # JSON 이지만 묶음(dict)이 아님
       json.dumps({"ms": 1, "time": D16 + " 10:00:00 +0900", "eui": EA, "name": NA, "kind": "want", "who": "유섭", "why": "시험",
                   "set": {"c_re_a": 0.98}}, **_J),
       json.dumps({"ms": 2, "time": D17 + " 09:00:00 +0900", "eui": EB, "name": NB, "kind": "zero", "text": "영점 잡음 +3 Pa", "off_pa": 3}, **_J),
       '{"ms":3,"time":"' + D17 + ' 09:30:00 +0900","eui":"70b3',                                   # 쓰다 끊긴 줄
       json.dumps({"ms": 4, "time": D17 + " 10:00:00 +0900", "eui": EA, "name": "N" * 400, "kind": "applied", "long": "x" * 1000}, **_J),
       json.dumps({"ms": 7, "time": None, "eui": EB, "name": None, "kind": "note", "text": 0, "v": 1}, **_J),
       json.dumps({"ms": 8, "time": D17 + " 11:00:00 +0900", "eui": EA, "name": NA, "kind": "sent", "cmd": H32, "token": "ZZJTOK5",
                   "host": "ZZJHOST6", "udp_key": {"a": "ZZNEST7"}, "deep": [{"api_token": ["ZZDEEP8"], "n": 1}], "note": PLAIN2}, **_J)]
CAL6_REST = '{"cmd":"' + H32 + '","token":"(가림)","host":"(가림)","udp_key":"(가림)","deep":[{"api_token":"(가림)","n":1}],"note":"' + PLAIN2 + '"}'
CAL_KINDS = ["sent", "note", "applied", "", "zero", "want", ""]                                    # 새 줄부터
BOOT = [json.dumps({"ms": 5, "time": D17 + " 08:00:00 +0900", "eui": EA, "name": NA, "kind": "boot", "fw": "1.2.3", "reset": "POR"}, **_J),
        json.dumps({"ms": 6, "time": D17 + " 08:10:00 +0900", "eui": EB, "name": "blue-sky-demo.trycloudflare.com", "kind": "boot",
                    "why": SEC_TEXT}, **_J),
        json.dumps({"ms": 9, "time": D17 + " 08:20:00 +0900", "eui": EA, "name": NA, "kind": "boot", "raw": "cd" * 32}, **_J)]

# 표(LOG_KINDS)에 없는 파일 — 어느 종류로 읽어도 이 글이 나오면 안 됨
MARK = "ZZNOTLISTED"
SNAP = {}        # 기록을 만든 직후의 파일 모습 (make_logs 가 채움)
NOT_LISTED = ("tunnel.log", "credentials.txt", "lte_token.txt", "lora_rx.out.log.1", "lora_rx.log", "2026-12-17.csv", "boot-history.jsonl",
              "lora/udp_keys.json", "lora/udp_stat.json", "lora/lte_src.json", "lora/cmd/x.json", "lora/cmd/2026-12-17.csv",
              "lora/cmd/cal-history.jsonl", "lora/lte-summary.csv", "lora/timefix-2026-12-17.csv.bak", "lora/2026-12-17.csv.bak",
              "lora/x2026-12-17.csv", "lora/lte-2026-12-17.csv~", "lora/lora_rx.out.log", "lora/lora_rx.err.log",
              "lora/timesync-2026-12-17-x.csv", "lora/cal-history.jsonl.bak", "lora/LTE-2026-12-17.CSV.txt", "lora/summary-2026-12-17.csv",
              "lora/lte-2026-12-17-c9.csv", "lora/timefix-2026-12-17-cx.csv", "lora/lte-summary-2026-12-17-c.csv")
NEWLINE_NAMES = ("lora_rx.out.log\n", "lora/lte-2026-12-17.csv\n", "lora/cal-history.jsonl\n")   # 이름 끝에 줄바꿈 — 정규식 $ 에 속지 않아야 함
LINKS = (("events-2026-12-14.csv", os.path.join(LOGS, "tunnel.log")),                 # 링크 — 기록 폴더 안의 다른 파일
         ("events-2026-12-13.csv", os.path.join(OUTSIDE, "ev.csv")),                  # 링크 — 기록 폴더 밖
         ("events-2026-12-12.csv", os.path.join(LORA, f"lte-{D16}.csv")),             # 링크 — 같은 폴더의 다른 종류 파일
         (f"lte-2026-12-11.csv", os.path.join(OUTSIDE, "ev.csv")))


def _write_csv(name, head, rows, blank_after=None, lead=""):
    """수신기처럼 씀: 새 파일은 BOM(utf-8-sig) + 칸 이름 한 줄, 줄 끝은 CRLF. lead = 머리 앞에 넣을 글 (빈 줄)"""
    with open(os.path.join(LORA, name), "w", encoding="utf-8-sig", newline="") as f:
        f.write(lead)
        w = csv.writer(f)
        if head is not None:
            w.writerow(head)
        for i, r in enumerate(rows):
            w.writerow(r)
            if blank_after == i:
                f.write("\r\n")


def _write_text(path, lines, crlf_even=False):
    """한 줄씩 씀. crlf_even = 짝수째 줄은 줄 끝을 CRLF 로 (\\r 을 떼는지 보려고)"""
    with open(path, "w", encoding="utf-8", newline="") as f:
        f.write("".join(ln + ("\r\n" if crlf_even and i % 2 == 0 else "\n") for i, ln in enumerate(lines)))


def _mtime(name, t):
    os.utime(os.path.join(LORA, name), (t, t))


def make_logs():
    os.makedirs(os.path.join(LORA, "cmd"))
    os.makedirs(OUTSIDE)
    with open(os.path.join(LORA, "latest.json"), "w", encoding="utf-8") as f:
        json.dump({"devices": {EA: {"name": NA}, EB: {"name": NB}, ED: {}, EN: None}}, f)
    _write_csv(f"lte-{D16}.csv", MIN_HEAD, MIN_16)
    _write_csv(f"lte-{D17}.csv", MIN_HEAD, MIN_17, blank_after=1)                      # 가운데 빈 줄 하나
    _write_csv(f"{D17}.csv", LORA_HEAD, LORA_17)
    os.makedirs(os.path.join(LORA, "events-2026-12-15.csv"))                           # 이름만 맞는 폴더 — 파일이 아니라 안 셈
    _write_csv(f"live-lte-{D17}.csv", LIVE4, [])                                       # 칸 이름만 있는 파일
    open(os.path.join(LORA, f"live-{D17}.csv"), "w").close()                           # 빈 파일
    _write_csv(f"live-{D16}.csv", LIVE4, LIVE_16)
    _write_csv(f"timesync-{D16}.csv", TS10, TS_16)
    _write_csv(f"timesync-{D17}.csv", TS10, TS_17)
    _write_csv(f"timesync-{D17}-c13.csv", TS13, TS_17C)
    _mtime(f"timesync-{D17}.csv", T0)                                                  # 옛 10칸 파일이 먼저,
    _mtime(f"timesync-{D17}-c13.csv", T0 + 3600)                                       # -c13 이 나중 (같은 날의 새 파일)
    _mtime(f"timesync-{D16}.csv", T0 + 7200)                                           # 고친 시각이 더 새것이어도 날짜가 먼저
    _write_csv(f"timefix-{D17}.csv", TF_HEAD, TF_17)
    _write_csv(f"timefix-{D17}-c9.csv", TF9, TF_17C)
    _mtime(f"timefix-{D17}.csv", T0)
    _mtime(f"timefix-{D17}-c9.csv", T0 + 3600)
    _write_csv(f"lte-summary-{D17}.csv", LS_HEAD_RAW, LS_17, lead="\r\n  \r\n")        # 머리 앞에 빈 줄 둘
    _write_csv(f"lte-summary-{D16}-c4.csv", LS4, LS_16C)
    _write_text(os.path.join(LORA, "cal-history.jsonl"), CAL)
    _write_text(os.path.join(LORA, "boot-history.jsonl"), BOOT)
    _write_text(os.path.join(LOGS, "lora_rx.out.log"), RX)
    _write_text(os.path.join(LOGS, "lora_rx.err.log"), BULK, crlf_even=True)
    body = ["time,dev_eui,name", f"{D17}T00:00:00.000,{EA},{MARK}{{}} {NA}"]
    for i, rel in enumerate(NOT_LISTED + NEWLINE_NAMES):
        _write_text(os.path.join(LOGS, *rel.split("/")), [body[0], body[1].format(i)])
    _write_text(os.path.join(OUTSIDE, "ev.csv"), [body[0], body[1].format(99)])
    for name, target in LINKS:
        os.symlink(target, os.path.join(LORA, name))
    SNAP.update(_snapshot())


def _snapshot():
    """기록 폴더의 파일마다 (크기, 고친 시각) — 도구가 읽기만 하는지 보려고"""
    out = {}
    for d, _ds, fs in os.walk(LOGS):
        for f in fs:
            st = os.lstat(os.path.join(d, f))
            out[os.path.join(d, f)[len(LOGS):]] = (st.st_size, st.st_mtime_ns)
    return out


def _col(r, name):
    """응답 r 의 줄마다 칸 name 의 글"""
    i = r["columns"].index(name)
    return [row[i] for row in r["rows"]]


def _seqs(r):
    return [int(x) for x in _col(r, "seq")]


def _lines(r):
    """한 칸짜리 응답(글 로그 · full jsonl)의 줄들"""
    assert r["columns"] == ["줄"], r["columns"]
    return [row[0] for row in r["rows"]]


def _all(kind, **kw):
    """그 종류를 끝까지 읽음 (limit 500 씩 넘기며) → (칸 이름, 줄들, total)"""
    rows, off, cols, total = [], 0, [], 0
    while True:
        r = G(kind, offset=off, limit=500, **kw)
        assert r["ok"] and not r["truncated"], r
        cols, total = r["columns"] or cols, r["total"]
        rows += r["rows"]
        off += len(r["rows"])
        if not r["rows"] or off >= total:
            return cols, rows, total


def _form_cols(kind):
    return [] if kind in CSV_KINDS else JCOLS if kind in ("boot", "cal") else ["줄"]


def test_missing_dir():
    """기록 폴더가 아예 없음 → 목록 · 읽기 모두 ok, 빈 결과 (예외 없음)"""
    assert ms.LOG_DIR == LOGS and not os.path.exists(LOGS)          # 진짜 기록 폴더가 아닌 임시 폴더를 봄
    r = G()
    assert r["ok"] and [k["kind"] for k in r["kinds"]] == list(KINDS)
    assert all(k["files"] == 0 and k["bytes"] == 0 and k["dates"] == [] for k in r["kinds"])
    for k in KINDS:
        for kw in ({}, {"date": D17}, {"q": "아무 글"}, {"dev_eui": EA}, {"newest_first": False}):
            r = G(k, **kw)
            assert r["ok"] and r["kind"] == k and r["rows"] == [] and r["total"] == 0, (k, kw, r)
            assert r["columns"] == _form_cols(k), (k, r["columns"])   # jsonl · 글 로그의 칸은 늘 같음, csv 는 읽은 파일이 없어 빔
            assert r["files"] == 0 and r["dates"] == [] and r["truncated"] is False and r["offset"] == 0 and r["limit"] == 200
        r = G(k, full=True)
        assert r["ok"] and r["rows"] == [] and r["full"] is True and r["columns"] == ([] if k in CSV_KINDS else ["줄"])


def test_kind_list():
    r = G()
    assert set(r) == {"ok", "kinds"} and r["ok"]
    assert [(k["kind"], k["label"], k["form"]) for k in r["kinds"]] == [(k[0], k[1], k[2]) for k in ms.LOG_KINDS]
    assert [k["kind"] for k in r["kinds"]] == list(KINDS) and len(KINDS) == 12
    by = {k["kind"]: k for k in r["kinds"]}
    assert {k: by[k]["form"] for k in KINDS} == dict({k: "csv" for k in CSV_KINDS}, boot="jsonl", cal="jsonl", rx="text", rxerr="text")
    assert (by["timefix"]["label"], by["lte_sum"]["label"]) == ("시각 고침", "LTE 연결 요약")

    def size(*names):
        return sum(os.path.getsize(os.path.join(LOGS, *n.split("/"))) for n in names)

    want = {"min_lte": ([D17, D16], 2, size(f"lora/lte-{D16}.csv", f"lora/lte-{D17}.csv")),   # 링크 lte-2026-12-11.csv 는 안 셈
            "min_lora": ([D17], 1, size(f"lora/{D17}.csv")),
            "events": ([], 0, 0),                                            # 이름만 맞는 폴더 · 링크 셋 — 파일로 안 침
            "live_lte": ([D17], 1, size(f"lora/live-lte-{D17}.csv")),
            "live_lora": ([D17, D16], 2, size(f"lora/live-{D16}.csv")),      # 빈 파일도 파일 하나
            "timesync": ([D17, D16], 3, size(f"lora/timesync-{D16}.csv", f"lora/timesync-{D17}.csv", f"lora/timesync-{D17}-c13.csv")),
            "timefix": ([D17], 2, size(f"lora/timefix-{D17}.csv", f"lora/timefix-{D17}-c9.csv")),          # -cN 파일도 셈
            "lte_sum": ([D17, D16], 2, size(f"lora/lte-summary-{D17}.csv", f"lora/lte-summary-{D16}-c4.csv")),
            "boot": ([], 1, size("lora/boot-history.jsonl")),
            "cal": ([], 1, size("lora/cal-history.jsonl")),
            "rx": ([], 1, size("lora_rx.out.log")),
            "rxerr": ([], 1, size("lora_rx.err.log"))}
    for k in KINDS:
        assert (by[k]["dates"], by[k]["files"], by[k]["bytes"]) == want[k], (k, by[k], want[k])
    assert G("") == r and G(kind=None) == r                                  # 빈 글 · None 도 목록


def test_errors():
    def bad(msg, *a, **kw):
        r = G(*a, **kw)
        assert r.get("ok") is False and msg in r.get("error", "") and "rows" not in r, (a, kw, r)

    for k in ("nope", "RX", "rx ", "lora/udp_keys.json", "../tunnel.log", "tunnel.log", "cmd", "x" * 500):
        bad("모르는 종류", k)
    for k in (5, 1.5, True, ["rx"], ("rx",), {"rx": 1}, b"rx", 0, 0.0, False, [], {}, (), b""):   # 글이 아닌 kind (빈 값 꼴도) — 예외 없이 error
        bad("모르는 종류", k)
        bad("모르는 종류", kind=k, full=True)
    assert len(G("x" * 500)["error"]) < 80                                   # 틀린 종류 이름을 통째로 되돌려주지 않음
    for d in ("2026-12-7", "20261217", "2026/12/17", "어제", "2026-12-17T00", "26-12-17", "2026-12-17 x"):
        bad("YYYY-MM-DD", "min_lte", date=d)
    assert G("min_lte", date=f"  {D17} ")["total"] == 4                      # 앞뒤 빈칸은 뗌
    for e in (EA[:15], EA + "0", "g" + EA[1:], "70b3d57e d00f0001", "xyz"):
        bad("DevEUI", "min_lte", dev_eui=e)
    assert G("min_lte", dev_eui=f" {EA.upper()} ")["total"] == 5             # 대문자 · 앞뒤 빈칸은 받음
    for k in ("min_lte", "cal", "rx"):                                       # 글이 아닌 date · dev_eui — 예외 없이 error
        for v in (20261217, 1.5, None, True, [D17], b"x"):
            bad("글", k, date=v)
            bad("글", k, dev_eui=v)
    for v in ("0", "3", 1.0, 2.5, None, True, False, [1]):
        bad("정수", "min_lte", offset=v)
        bad("정수", "min_lte", limit=v)
        bad("정수", "rx", limit=v, full=True)
    bad("120", "min_lte", q="가" * 121)
    bad("120", "min_lte", q=None)
    bad("120", "min_lte", q=5)
    assert G("min_lte", q="가" * 120)["ok"] and G("min_lte", q="가" * 120)["total"] == 0
    for k in KINDS:                                                          # 틀린 값은 종류가 달라도 같은 대답 (날짜를 안 보는 글 로그도)
        bad("YYYY-MM-DD", k, date="12/17")
        bad("DevEUI", k, dev_eui="123")


def test_csv():
    r = G("min_lte")
    assert r["ok"] and (r["kind"], r["label"], r["form"]) == ("min_lte", "1분 기록 (LTE)", "csv")
    assert set(r) == {"ok", "kind", "label", "form", "columns", "rows", "total", "offset", "limit", "truncated", "dates", "files", "full"}
    assert r["full"] is False
    assert r["columns"] == MIN_HEAD and r["columns"][0] == "rx_time"         # 첫 칸 이름에 BOM(\ufeff)이 안 붙음
    assert not any("\ufeff" in c or "\r" in c for row in r["rows"] for c in row)
    assert (r["total"], r["files"], r["offset"], r["limit"], r["truncated"]) == (7, 2, 0, 200, False)   # 칸 이름 줄 · 빈 줄은 안 셈
    assert r["dates"] == [D17, D16]
    assert _seqs(r) == [7, 6, 5, 4, 3, 2, 1]                                 # 새 날짜 파일부터 · 파일 안에서는 끝 줄부터
    assert r["rows"] == [[str(c) for c in row] for row in (MIN_16 + MIN_17)[::-1]]
    assert all(isinstance(c, str) for row in r["rows"] for c in row) and all(len(row) == len(MIN_HEAD) for row in r["rows"])
    assert _col(r, "flag_names")[4] == "LOW_BATT, TIME_UNSYNCED"             # 쉼표가 든 따옴표 칸은 한 칸
    r = G("min_lte", newest_first=False)
    assert _seqs(r) == [1, 2, 3, 4, 5, 6, 7] and r["total"] == 7 and r["columns"] == MIN_HEAD
    # 종류마다 제 파일만: 1분 LoRa(날짜.csv)는 lte- · live- · timesync- 파일을 안 집음, 빠른 보고 LoRa(live-날짜)는 live-lte- 를 안 집음
    r = G("min_lora")
    assert (r["total"], r["files"], r["dates"], r["columns"]) == (4, 1, [D17], LORA_HEAD) and _seqs(r) == [4, 3, 2, 1]
    r = G("timefix")                                                         # 같은 날의 -c9 파일(나중에 쓴 것)이 먼저 · 칸은 두 머리를 합친 것
    assert (r["label"], r["total"], r["files"], r["dates"], r["columns"]) == ("시각 고침", 3, 2, [D17], TF9)
    assert r["rows"] == [[str(c) for c in TF_17C[0]]] + [[str(c) for c in row] + [""] for row in TF_17[::-1]]
    assert G("timefix", newest_first=False)["rows"] == r["rows"][::-1] and G("timefix", newest_first=False)["columns"] == TF9
    # columns = 읽은 파일들의 머리 칸 — 줄이 0개여도 · 어느 쪽이어도 같음
    r = G("live_lte")                                                        # 칸 이름 줄만 있는 파일
    assert r["ok"] and (r["total"], r["rows"], r["files"], r["dates"], r["columns"]) == (0, [], 1, [D17], LIVE4)
    for kw in ({"offset": 99}, {"q": "없는말"}, {"dev_eui": EC}, {"offset": 3, "limit": 1}, {"limit": 1}):
        assert G("min_lte", **kw)["columns"] == MIN_HEAD and G("timesync", **kw)["columns"] == TS13, kw
    r = G("live_lora", date=D17)                                             # 빈 파일 — 머리가 없어 칸도 없음
    assert r["ok"] and (r["total"], r["rows"], r["files"], r["columns"]) == (0, [], 1, [])
    r = G("events")                                                          # 파일 없음 (이름만 맞는 폴더 · 링크)
    assert r["ok"] and (r["total"], r["rows"], r["files"], r["dates"], r["columns"]) == (0, [], 0, [], [])


def test_csv_wide_and_head():
    """머리보다 칸이 많은 줄은 '+1' · '+2' 칸에 (버리지 않음) · 겹친 · 빈 칸 이름 · 칸 이름 가림 · 40글자 · 머리 앞 빈 줄"""
    r = G("live_lora")
    assert (r["total"], r["files"], r["dates"]) == (3, 2, [D17, D16])
    assert r["columns"] == LIVE4 + ["+1", "+2"]                              # 머리 4칸 + 가장 넓은 줄(6칸)만큼
    assert r["rows"] == [[D16 + "T12:00:10.000", EB, NB, "3", "Y1", ""],
                         [D16 + "T12:00:05.000", EA, NA, "2", "X1", "X2"],
                         [D16 + "T12:00:00.000", EA, NA, "1", "", ""]]
    assert G("live_lora", q="x2")["total"] == 1 and G("live_lora", q="y1")["total"] == 1      # 넘친 칸도 찾아짐
    for kw in ({"offset": 0}, {"offset": 1}, {"offset": 2}, {"offset": 3}, {"q": "없는말"}, {"dev_eui": EB}, {"q": "12:00:00"}):
        r = G("live_lora", limit=1, newest_first=False, **kw)                # 어느 쪽 · 어떻게 걸러도 칸은 같음 (넓은 줄이 그 쪽에 없어도 '+n')
        assert r["columns"] == LIVE4 + ["+1", "+2"] and all(len(row) == 6 for row in r["rows"]), (kw, r["columns"])
    r = G("lte_sum", date=D17, newest_first=False)
    assert (r["label"], r["total"], r["files"], r["dates"]) == ("LTE 연결 요약", 2, 1, [D17, D16])   # 머리 앞 빈 줄 둘은 건너뜀
    assert r["columns"] == LS_HEAD and len(set(r["columns"])) == len(LS_HEAD)   # a · a_2 · 칸6 · a_3 · 40글자 + … · /lte/… · host_2 · token_2 · 칸+1
    assert r["rows"] == LS_SHOWN                                             # U+2028 · \x0c 가 든 칸도 한 줄 그대로 · 겹친 host · token 칸도 가림
    assert G("lte_sum", date=D17, offset=5)["columns"] == LS_HEAD
    r = G("lte_sum")                                                         # 16일의 -c4 파일도 읽음 — 칸은 두 머리를 합친 것
    assert (r["total"], r["files"], r["columns"]) == (3, 2, LS_HEAD + ["fails"]) and r["rows"][2][:3] + r["rows"][2][-1:] == [D16 + "T07:00:00.000", EA, NA, "2"]


def test_date():
    # 날짜별 파일: 그 날 파일만 읽음 (dates 는 거르기 전 전체)
    r = G("min_lte", date=D16)
    assert (_seqs(r), r["total"], r["files"], r["dates"]) == ([3, 2, 1], 3, 1, [D17, D16])
    r = G("min_lte", date=D17, newest_first=False)
    assert (_seqs(r), r["total"], r["files"]) == ([4, 5, 6, 7], 4, 1)
    r = G("min_lte", date="2026-12-01")                                      # 그 날 파일 없음
    assert r["ok"] and (r["rows"], r["total"], r["files"], r["dates"], r["columns"]) == ([], 0, 0, [D17, D16], [])
    r = G("min_lte", date="2026-99-99")                                      # 꼴만 맞는 날짜 — 틀렸다 하지 않고 빈 결과
    assert r["ok"] and r["total"] == 0
    r = G("timesync", date=D16)
    assert (r["total"], r["files"], r["columns"]) == (2, 1, TS10)            # 그 날 파일의 머리만
    # 글 로그: 줄에 날짜가 안 찍힘 → 날짜를 안 봄 (준 날짜는 꼴만 봄)
    for d in (D17, D16, "2026-12-15"):
        r = G("rx", date=d)
        assert (r["total"], r["files"], r["dates"], r["columns"]) == (len(RXS), 1, [], ["줄"]) and r["rows"] == G("rx")["rows"], d
        assert G("rxerr", date=d, limit=1)["total"] == NBULK
    # jsonl: 줄에 그 날짜 글이 있는 것만 (깨진 줄도 그 날짜 글이 있으면 나옴 · time 이 null 인 줄은 빠짐)
    r = G("cal", date=D17)
    assert r["total"] == 4 and _col(r, "kind") == ["sent", "applied", "", "zero"]
    r = G("cal", date=D16)
    assert r["total"] == 1 and _col(r, "kind") == ["want"]
    assert G("cal")["total"] == len(CAL) and G("cal", date="2026-12-15")["total"] == 0
    assert G("boot", date=D17)["total"] == 3 and G("boot", date=D16)["total"] == 0


def test_q():
    def seqs(q, **kw):
        r = G("min_lte", q=q, **kw)
        assert r["ok"] and r["total"] == len(r["rows"]), r
        return _seqs(r) if r["rows"] else []

    assert seqs("low_batt") == [6, 3, 2]                                     # 파일에는 대문자 LOW_BATT
    assert seqs("LOW_BATT") == seqs("Low_Batt") == [6, 3, 2]
    assert seqs("low_batt meter-a") == [6, 3]                                # 낱말 둘 = 둘 다 든 줄 (칸이 달라도 됨)
    assert seqs("METER-A low_batt") == seqs("  meter-a \t  LOW_batt  ") == [6, 3]   # 낱말 차례 · 빈칸 수는 상관없음
    assert seqs("low_batt time_unsynced") == [3]
    assert seqs("time_unsynced") == [5, 3]
    assert seqs("low_batt time_unsynced meter-a 0103 2002") == [3]
    assert seqs("low_batt 없는말") == [] and seqs("meter-c") == []
    assert seqs("0105") == [5] and seqs("   ") == seqs("") == [7, 6, 5, 4, 3, 2, 1]   # 빈칸만 = 전부
    assert seqs("low_batt", date=D16) == [3, 2] and seqs("low_batt", date=D17, dev_eui=EA) == [6]
    assert seqs("rx_time") == [] and seqs("flag_names") == []                # 칸 이름 줄은 찾는 대상이 아님
    # 글 로그 · jsonl 도 같은 식
    r = G("rx", q="1분 보고")
    assert r["total"] == 2 and r["rows"] == [[RX[2]], [RX[1]]]
    r = G("rx", q="보고 METER-B PA")
    assert r["rows"] == [[RX[2]]]
    assert G("rx", q="영점 meter-a")["rows"] == [[RX[3]]] and G("rx", q="영점 meter-b")["total"] == 0
    r = G("cal", q="ZERO 영점")
    assert r["total"] == 1 and _col(r, "kind") == ["zero"]
    assert G("cal", q="유섭 want")["total"] == 1 and G("cal", q="유섭 zero")["total"] == 0


def test_q_after_redact():
    """찾기 · 세기는 가린 뒤의 글로 — 가려진 글의 조각을 찾아도 0줄 (total 로 한 글자씩 맞혀 보지 못함). 보고 hex 는 찾아짐"""
    for q in (TOK, TOK[:6], "/lte/a", "/lte/ab", "blue-sky", "trycloudflare", "some-name", "zztoken12345", "zztoken", "10.20.30", "hunter2",
              "kk9988", "zzjson888", "zzrepr999", "zzapi222", "zzquot111", "zzbear777", "somebody", "broker.example", "192.168.77", "9f9f9f",
              "zzodd333", "0.0.0.0", "https://", "mqtt"):
        for k in ("rx", "min_lora", "boot"):
            r = G(k, q=q)
            assert r["ok"] and r["total"] == 0 and r["rows"] == [], (k, q, r["total"])
    for q in ("zzjtok5", "zzjhost6", "zznest7", "zzdeep8"):                  # jsonl 의 비밀 이름 필드 — 값이 묶음 · 목록이어도, 안쪽이어도
        assert G("cal", q=q)["total"] == 0 and G("cal", q=q, full=True)["total"] == 0, q
    for q in ("zzcoltok1", "zzcolkey2", "zzcolhost3", "zzcolhost4", "zzcoltok5", "zzcolhost6", "zzcol", H32B, H32B[:12], "zzheadtok9"):
        for kw in ({}, {"full": True}, {"date": D17}, {"dev_eui": EA}):      # CSV 의 '(가림)' 칸에 든 값은 못 찾음
            assert G("lte_sum", q=q, **kw)["total"] == 0, (q, kw)
    assert G("lte_sum", q=H32[:12])["total"] == 1 and G("lte_sum", q="(가림) p1")["total"] == 1   # hex 칸의 값 · 가린 표시로는 찾아짐
    assert G("lte_sum", q="끝2 p2 0a40ba")["total"] == 1 and G("lte_sum", dev_eui=EB)["total"] == 1
    assert G("boot", q="cdcdcd")["total"] == 0                               # jsonl 의 긴 16진 덩이
    # 가린 뒤의 글로는 찾아짐
    assert G("rx", q="/lte/")["total"] == 2 and G("rx", q="(IP 가림)")["total"] == 2 and G("rx", q="bearer")["total"] == 1
    assert _lines(G("rx", q="host:")) == ["09:00:25 Host: (주소 가림)"]
    assert G("boot", q="(주소")["total"] == 1 and G("min_lora", q="/lte/…")["total"] == 1
    # 평범한 글 · 보고 hex · 교정 명령 16진은 그대로 찾아짐
    assert _seqs(G("min_lora", q=HEX48)) == [3] and _seqs(G("min_lora", q="5a5a5a5a")) == [3] and _seqs(G("min_lora", q=HEX56.upper())) == [4]
    assert _seqs(G("min_lora", q="0a0a0a0a0a0a")) == [1]                     # CSV 는 긴 16진도 찾는 글에서 안 가림
    assert _seqs(G("min_lora", q="6b23cc0b 켜짐")) == [4] and _seqs(G("min_lora", q="v1.2.3 12.5")) == [3]
    assert _col(G("cal", q=H32), "kind") == ["sent"] and G("rx", q=HEX56)["total"] == 1
    assert G("rx", q="gasmeter-pcb3-3-01 #11")["rows"] == [[PLAIN1]]


def test_dev_eui():
    # CSV: dev_eui 칸
    assert _seqs(G("min_lte", dev_eui=EA)) == [7, 6, 4, 3, 1] and G("min_lte", dev_eui=EA)["total"] == 5
    assert _seqs(G("min_lte", dev_eui=EB.upper(), newest_first=False)) == [2, 5]
    assert _seqs(G("min_lte", dev_eui=EA, date=D17)) == [7, 6, 4]
    assert _seqs(G("min_lte", dev_eui=EA, q="low_batt")) == [6, 3]
    r = G("min_lte", dev_eui=EC)
    assert r["ok"] and (r["total"], r["rows"], r["files"], r["columns"]) == (0, [], 2, MIN_HEAD)
    assert set(_col(G("timesync", dev_eui=EB), "dev_eui")) == {EB} and G("timesync", dev_eui=EB)["total"] == 3
    # 글 로그: 줄에는 이름이 찍힘 → lora/latest.json 의 devices[eui].name 으로도 찾음 (대소문자 안 가림), DevEUI 가 찍힌 줄도
    r = G("rx", dev_eui=EA)
    assert r["total"] == 3 and r["rows"] == [[RX[4]], [RX[3]], [RX[1]]], r
    r = G("rx", dev_eui=EB, newest_first=False)
    assert r["rows"] == [[RX[2]], [RX[5]]] and r["total"] == 2
    assert G("rx", dev_eui=EA, q="영점")["rows"] == [[RX[3]]]
    assert G("rx", dev_eui=EB, date=D17)["total"] == 2 and G("rx", dev_eui=EA, date=D17)["total"] == 3   # 글 로그는 날짜를 안 봄
    assert G("rx", dev_eui=ED)["rows"] == [[RX[8]]]                          # 이름 없는 기기 — DevEUI 가 찍힌 줄만
    for e in (EC, EN):                                                       # latest.json 에 없는 기기 · 기기 칸이 null — 예외 없이 0줄
        r = G("rx", dev_eui=e)
        assert r["ok"] and r["total"] == 0 and r["rows"] == [], e
    assert G("rxerr", dev_eui=EA)["total"] == 0
    # jsonl: eui 칸
    r = G("cal", dev_eui=EA)
    assert r["total"] == 3 and _col(r, "kind") == ["sent", "applied", "want"] and set(_col(r, "eui")) == {EA}
    r = G("cal", dev_eui=EB)
    assert r["total"] == 2 and _col(r, "name") == ["", NB]
    assert _col(G("boot", dev_eui=EA), "name") == [NA, NA]


def test_order_and_paging():
    full = [7, 6, 5, 4, 3, 2, 1]
    for nf, want in ((True, full), (False, full[::-1])):
        got = []
        for off in range(0, 9, 3):                                           # 3줄씩 — 둘째 쪽이 두 날짜 파일에 걸침
            r = G("min_lte", offset=off, limit=3, newest_first=nf)
            assert (r["total"], r["offset"], r["limit"], r["files"]) == (7, off, 3, 2) and r["columns"] == MIN_HEAD, (nf, off, r)
            assert [int(row[4]) for row in r["rows"]] == want[off:off + 3]
            got += [int(row[4]) for row in r["rows"]]
        assert got == want
        for off in range(8):                                                 # 한 줄씩
            r = G("min_lte", offset=off, limit=1, newest_first=nf)
            assert r["total"] == 7 and [int(row[4]) for row in r["rows"]] == want[off:off + 1] and r["columns"] == MIN_HEAD
    r = G("min_lte", offset=7)                                               # 끝을 넘김 — 빈 줄 · total 은 그대로
    assert r["ok"] and (r["rows"], r["total"], r["offset"]) == ([], 7, 7)
    assert G("min_lte", offset=10 ** 9)["total"] == 7
    r = G("min_lte", offset=-3, limit=2)                                     # 음수 offset = 0
    assert r["offset"] == 0 and _seqs(r) == [7, 6]
    # 거른 뒤의 쪽 넘김: total = 조건에 맞는 줄 수 (돌려준 줄 수가 아님)
    r = G("min_lte", dev_eui=EA, offset=1, limit=2)
    assert (_seqs(r), r["total"]) == ([6, 4], 5)
    r = G("min_lte", q="low_batt", offset=2, limit=5, newest_first=False)
    assert (_seqs(r), r["total"]) == ([6], 3)
    r = G("min_lte", date=D16, offset=1, limit=1)
    assert (_seqs(r), r["total"]) == ([2], 3)
    # limit 은 1–500 으로 맞춤 (보통 모드)
    for lim, want_lim in ((0, 1), (-9, 1), (1, 1), (500, 500), (501, 500), (2000, 500), (10 ** 9, 500)):
        r = G("rxerr", limit=lim)
        assert r["ok"] and r["limit"] == want_lim and len(r["rows"]) == want_lim and r["total"] == NBULK, (lim, r["limit"], len(r["rows"]))
    # 글 로그: 한 파일 안의 차례 · 끝까지 넘기면 빠짐 · 겹침 없이 전부 (줄 끝의 \r 은 뗌 — 파일의 짝수째 줄은 CRLF)
    r = G("rxerr", limit=500)
    assert _lines(r) == BULK[::-1][:500] and not r["truncated"]
    r = G("rxerr", limit=500, offset=500)
    assert _lines(r) == BULK[::-1][500:1000] and (r["total"], r["offset"]) == (NBULK, 500)
    r = G("rxerr", newest_first=False, offset=NBULK - 3, limit=50)
    assert _lines(r) == BULK[-3:]
    cols, rows, total = _all("rxerr", newest_first=False)
    assert cols == ["줄"] and [row[0] for row in rows] == BULK and total == NBULK
    want = [ln for ln in BULK if "061" in ln][::-1]                          # 0061 · 0610–0619 · 1061 · 2061
    r = G("rxerr", q="묶음 061", limit=3)
    assert r["total"] == len(want) == 13 and _lines(r) == want[:3]
    assert _lines(G("rx", newest_first=False)) == RXS and _lines(G("rx")) == RXS[::-1]         # 빈 줄은 안 셈 · U+2028 · \x0c · \x85 로 안 나뉨
    assert G("rx")["total"] == len(RXS) == len(RX) - 1


def test_timesync():
    """칸 이름이 다른 파일 둘(옛 10칸 · -c13 의 13칸) → columns 는 합친 것, 줄은 거기에 맞춰 빈 칸을 채움.
    같은 날의 두 파일은 고친 시각(mtime) 차례 — 나중에 쓴 -c13 이 새것"""
    old, new = [r[0] for r in TS_17], [r[0] for r in TS_17C]                # 01:00 · 02:00 / 15:00 · 16:00
    for nf in (True, False):
        r = G("timesync", date=D17, newest_first=nf)
        assert r["ok"] and (r["total"], r["files"], r["dates"]) == (4, 2, [D17, D16])
        assert r["columns"] == TS13 and set(r["columns"]) == set(TS10) | set(TS13) and len(set(r["columns"])) == 13
        assert all(len(row) == 13 for row in r["rows"])
        by = {row[0]: row for row in r["rows"]}
        for src in TS_17:                                                    # 10칸 파일의 줄 — 뒤 세 칸은 빈 글
            assert by[src[0]] == [str(c) for c in src] + ["", "", ""], (nf, by[src[0]])
        for src in TS_17C:                                                   # 13칸 파일의 줄
            assert by[src[0]] == [str(c) for c in src]
        assert _col(r, "time") == ((new[::-1] + old[::-1]) if nf else (old + new)), (nf, _col(r, "time"))
    # 차례를 정하는 것은 이름이 아니라 고친 시각: 두 파일의 시각을 맞바꾸면 차례도 바뀜
    pa, pb = (os.path.join(LORA, n) for n in (f"timesync-{D17}.csv", f"timesync-{D17}-c13.csv"))
    sa, sb = os.stat(pa), os.stat(pb)
    try:
        os.utime(pa, ns=(sb.st_atime_ns, sb.st_mtime_ns))
        os.utime(pb, ns=(sa.st_atime_ns, sa.st_mtime_ns))
        assert _col(G("timesync", date=D17), "time") == old[::-1] + new[::-1]
        assert _col(G("timesync", date=D17, newest_first=False), "time") == new + old
        os.utime(pb, ns=(sb.st_atime_ns, sb.st_mtime_ns))                    # 시각이 같을 때 — 두 방향이 서로 거꾸로이기만 하면 됨
        a, b = _col(G("timesync", date=D17), "time"), _col(G("timesync", date=D17, newest_first=False), "time")
        assert a == b[::-1] and sorted(a) == sorted(old + new)
    finally:
        os.utime(pa, ns=(sa.st_atime_ns, sa.st_mtime_ns))
        os.utime(pb, ns=(sb.st_atime_ns, sb.st_mtime_ns))
    r = G("timesync")                                                        # 날짜를 안 주면 세 파일 — 날짜가 먼저 (16일 파일의 고친 시각이 가장 새것이어도 뒤)
    assert (r["total"], r["files"], r["columns"]) == (6, 3, TS13)
    assert _col(r, "time") == new[::-1] + old[::-1] + [TS_16[1][0], TS_16[0][0]]
    r = G("timesync", newest_first=False)
    assert _col(r, "time") == [TS_16[0][0], TS_16[1][0]] + old + new and r["columns"] == TS13
    assert r["rows"][0] == [str(c) for c in TS_16[0]] + ["", "", ""]
    r = G("timesync", q="stepped")                                           # 13칸 파일의 줄만 걸림
    assert r["total"] == 2 and r["columns"] == TS13 and _col(r, "event_seq") == ["42", "41"]
    r = G("timesync", dev_eui=EA, q="sent", newest_first=False)              # 10칸 파일의 줄만 걸려도 칸은 읽은 파일 전부의 것
    assert _col(r, "time") == [TS_16[0][0], TS_17[0][0]] and r["total"] == 2 and r["columns"] == TS13
    assert G("timesync", limit=1)["columns"] == G("timesync", offset=5, limit=1)["columns"] == TS13


def test_jsonl():
    r = G("cal")
    assert r["ok"] and (r["kind"], r["label"], r["form"], r["dates"], r["files"]) == ("cal", "교정 · 영점 이력", "jsonl", [], 1)
    assert r["columns"] == JCOLS and r["total"] == 7 and _col(r, "kind") == CAL_KINDS
    sent, note, applied, broken, zero, want, plain = r["rows"]               # 새 줄부터
    assert zero == [D17 + " 09:00:00 +0900", EB, NB, "zero", '영점 잡음 +3 Pa · {"off_pa":3}']     # text 가 내용 맨 앞 · ms · text 는 뒤에 안 겹침
    assert want == [D16 + " 10:00:00 +0900", EA, NA, "want", '{"who":"유섭","why":"시험","set":{"c_re_a":0.98}}']   # 한글 그대로
    assert broken == ["", "", "", "", CAL[3]]                                # 깨진 줄 — 통째로 내용 칸에
    assert plain == ["", "", "", "", "[1,2,3]"]                              # 묶음이 아닌 JSON 도 그대로
    assert note == ["", EB, "", "note", '0 · {"v":1}']                       # time · name 이 null → 빈 글 ("None" 아님) · text 0 도 남음
    assert applied[:2] == [D17 + " 10:00:00 +0900", EA] and applied[3] == "applied"
    assert applied[2] == "N" * ms.LOG_CELL_MAX + "…"                         # 긴 칸
    assert applied[4] == ('{"long":"' + "x" * 1000)[:ms.LOG_TEXT_MAX] + "…" and len(applied[4]) == ms.LOG_TEXT_MAX + 1
    # 비밀 이름의 필드(token · host)는 가리고, 32자 cmd · 평범한 글은 그대로
    assert sent[:4] == [D17 + " 11:00:00 +0900", EA, NA, "sent"]
    assert sent[4] == CAL6_REST                                              # 값이 묶음 · 목록이어도 · 안쪽 필드도 "(가림)"
    # 칸은 늘 같음 — 쪽의 첫 줄이 깨진 줄이어도, 줄이 없어도
    r = G("cal", offset=3, limit=1)
    assert r["columns"] == JCOLS and r["rows"] == [broken]
    assert G("cal", offset=99)["columns"] == JCOLS and G("cal", q="없는말")["columns"] == JCOLS
    r = G("cal", newest_first=False, offset=1, limit=2)
    assert _col(r, "kind") == ["want", "zero"] and r["total"] == 7 and r["columns"] == JCOLS
    r = G("boot")
    assert (r["label"], r["form"], r["total"]) == ("켜짐 이력", "jsonl", 3) and r["columns"] == JCOLS
    assert r["rows"][2] == [D17 + " 08:00:00 +0900", EA, NA, "boot", '{"fw":"1.2.3","reset":"POR"}']
    assert _col(G("boot"), "kind") == ["boot"] * 3 and G("cal", q="boot")["total"] == 0        # 두 이력이 안 섞임


def test_cut():
    """긴 칸은 잘라 … — CSV 칸 · jsonl 앞 네 칸은 LOG_CELL_MAX, 글 줄 · jsonl 내용은 LOG_TEXT_MAX. 딱 맞으면 그대로"""
    assert (ms.LOG_CELL_MAX, ms.LOG_TEXT_MAX) == (160, 600)
    r = G("min_lora", newest_first=False)
    h = _col(r, "hex")
    assert h[0] == ("0a" * 200)[:160] + "…" and len(h[0]) == 161             # 400글자 → 160 + … (hex 칸의 16진은 안 가림)
    assert h[1] == "0b" * 80 and len(h[1]) == 160                            # 딱 160글자 — 안 자름
    assert h[2:] == [HEX48, HEX56]
    r = G("rx", q="긴 줄")
    assert r["total"] == 1 and r["rows"][0][0] == RX[15][:600] + "…" and len(r["rows"][0][0]) == 601
    r = G("rx", q="딱 맞는")
    assert len(RX[16]) == 600 and r["rows"] == [[RX[16]]]
    for k in KINDS:                                                          # 어느 종류든 칸은 상한 + 1 글자를 안 넘음
        cols, rows, _t = _all(k)
        assert all(len(c) <= ms.LOG_TEXT_MAX + 1 for row in rows for c in row), k
        if k in CSV_KINDS:
            assert all(len(c) <= ms.LOG_CELL_MAX + 1 for row in rows for c in row), k
            assert all(len(c) <= 41 for c in cols), k                        # 칸 이름은 40글자 + …


def test_truncated():
    """응답 크기 상한(LOG_RESP_MAX)을 넘으면 거기서 끊고 truncated — total 은 그대로, 이어서 offset 으로 받을 수 있음"""
    full = _lines(G("rxerr", limit=500))
    assert ms.LOG_RESP_MAX == 300 * 1024 and len(full) == 500
    was = ms.LOG_RESP_MAX
    try:
        ms.LOG_RESP_MAX = 1000
        r = G("rxerr", limit=500)
        n = len(r["rows"])
        assert r["ok"] and r["truncated"] is True and 0 < n < 500, r
        assert (r["total"], r["limit"], r["offset"]) == (NBULK, 500, 0)      # 덜 줘도 total 은 조건에 맞는 줄 수
        assert _lines(r) == full[:n]                                         # 앞에서부터 차례대로
        assert sum(len(c) + 4 for row in r["rows"] for c in row) <= 1000 < sum(len(c) + 4 for c in full[:n + 1])
        r2 = G("rxerr", limit=500, offset=n)                                 # 끊긴 데부터 이어 받기
        assert r2["truncated"] is True and r2["rows"][0] == [full[n]] and r2["total"] == NBULK
        r3 = G("rxerr", limit=5)                                             # 상한 안이면 truncated 아님
        assert r3["truncated"] is False and len(r3["rows"]) == 5
        ms.LOG_RESP_MAX = 450
        r4 = G("min_lte", newest_first=False)                                # CSV 도 — 여러 파일에 걸쳐 셈 (한 줄 ≈ 100)
        assert r4["truncated"] is True and r4["total"] == 7 and 0 < len(r4["rows"]) < 7
        assert _seqs(r4) == [1, 2, 3, 4, 5, 6, 7][:len(r4["rows"])] and r4["columns"] == MIN_HEAD
        ms.LOG_RESP_MAX = 100
        r6 = G("live_lora", newest_first=False)                              # 둘째 줄(칸이 많은 줄)에서 넘침 — 칸은 그래도 쪽마다 같음
        assert r6["truncated"] is True and r6["columns"] == LIVE4 + ["+1", "+2"] and r6["total"] == 3
        assert r6["rows"] == [[str(c) for c in LIVE_16[0]] + ["", ""]]
        ms.LOG_RESP_MAX = 1
        r5 = G("cal")                                                        # 말이 안 되게 작은 상한 — 예외 없이 truncated (칸 · total 은 그대로)
        assert r5["ok"] and r5["truncated"] is True and r5["total"] == 7 and r5["columns"] == JCOLS and len(r5["rows"]) <= 1
    finally:
        ms.LOG_RESP_MAX = was
    r = G("rxerr", limit=500)
    assert r["truncated"] is False and len(r["rows"]) == 500
    assert G("live_lora", newest_first=False)["columns"] == LIVE4 + ["+1", "+2"]


def test_redact():
    """주소 · 토큰 꼴의 글은 가려서 줌 — 글 줄 · CSV 칸 · CSV 비밀 칸 · jsonl 칸 · jsonl 비밀 필드. 평범한 글은 그대로"""
    assert _lines(G("rx", newest_first=False)) == RXS                        # 줄마다 RX_PAIRS 에 적은 모습 그대로 (안 가리는 줄 포함)
    for raw, shown in ((RX[1], RX[1]), (PLAIN1, PLAIN1), (RX[24], RX[24]), (RX[9], "09:00:08 POST /lte/… 200"),
                       (RX[26], "09:00:25 Host: (주소 가림)")):               # 이미 가려진 값( "(" 로 시작 )은 다시 안 건드림
        assert RXMAP[raw] == shown
    # CSV 칸 · jsonl 칸 (앞 네 칸 · 내용) 도
    m = G("min_lora", newest_first=False)
    assert _col(m, "text") == [SEC_SHOWN, "(주소 가림)", PLAIN2, PLAIN1]      # 평범한 글 두 줄은 그대로
    b = G("boot")["rows"]
    assert b[1][2] == "(주소 가림)" and b[1][4] == '{"why":"' + SEC_SHOWN + '"}', b[1]
    assert b[0][4] == '{"raw":"(16진 가림)"}'                                # jsonl 의 60자 넘는 16진 덩이
    # CSV: 비밀 칸(token · udp_key · host)은 통째로, hex 칸이 아닌데 통째로 32자 넘는 16진인 칸도 — 빈 칸 · hex 칸 · 짧은 16진은 그대로
    assert G("lte_sum", date=D17, newest_first=False)["rows"] == LS_SHOWN
    # 어느 종류를 어떻게 읽어도 가릴 글이 응답에 없음 (full 도)
    for k in KINDS:
        for kw in ({}, {"newest_first": False}, {"date": D17}, {"q": "token"}, {"q": "lte"}, {"dev_eui": EA}, {"dev_eui": EB},
                   {"full": True}, {"full": True, "newest_first": False}, {"full": True, "q": "가림"}):
            out = json.dumps(G(k, limit=2000, **kw), ensure_ascii=False)
            assert not [s for s in SECRETS if s in out], (k, kw, [s for s in SECRETS if s in out])
    assert not [s for s in SECRETS if s in json.dumps(G(), ensure_ascii=False)]
    # 가림 규칙 하나씩 (_log_redact) — 가려야 하는 꼴
    for raw, shown in (("see https://x.example/y?z=1, ok", "see (주소 가림), ok"), ("mqtt://u:p@h.example:1883/t", "(주소 가림)"),
                       ("GET /lte/ZZ.a%2Db~c HTTP/1.1", "GET /lte/… HTTP/1.1"), ("a.b.ply.gg:1 x", "(주소 가림) x"),
                       ("Host: x.trycloudflare.com", "Host: (주소 가림)"), ("X Bearer ZZ1 y", "X Bearer (가림) y"),
                       ('{"token":"ZZ1"}', "{token=(가림)}"), ("{'udp_key': 'ZZ1'}", "{udp_key=(가림)}"), ('lte_token="ZZ1"', "lte_token=(가림)"),
                       ("api_key: ZZ1", "api_key=(가림)"), ("PASSWORD = ZZ1;", "PASSWORD=(가림);"), ("passwd:ZZ1", "passwd=(가림)"),
                       ("my_secret=ZZ1", "my_secret=(가림)"), ("host=gw.example.org x", "host=(가림) x"),
                       ("/Users/zzname/bench/x.log", "~/bench/x.log"), ("/home/zzname/x", "~/x"),
                       ("gw 192.168.0.41 ok", "gw (IP 가림) ok"), ("gw 192.168.0.41:8080 ok", "gw (IP 가림) ok"),
                       ("k " + "ab" * 30 + " z", "k (16진 가림) z"),
                       ("password=ab(cd x", "password=(가림) x"), ("password=(sec) x", "password=(가림) x"),       # 값에 "(" 가 있어도
                       ('"token":["ZZL","b"] x', "token=(가림) x"), ('"udp_key": {"a": "ZZN"} x', "udp_key=(가림) x"),   # 값이 목록 · 묶음
                       ("x host: gw9 y", "x host=(가림) y"), ("token= ZZ1", "token=(가림)")):
        assert ms._log_redact(raw) == shown, (raw, ms._log_redact(raw))
    assert ms._log_redact("k " + "ab" * 30 + " z", False) == "k " + "ab" * 30 + " z"           # CSV 줄 · hex 칸은 긴 16진을 안 가림
    # 평범한 글은 안 건드림
    for t in (PLAIN1, PLAIN2, "그냥 글 12:34 pg=2001 Pa", RX[3], "보고 " + HEX48, "보고 " + HEX56, '{"cmd":"' + H32 + '"}',
              f"{D17}T00:00:00.100,{EA},Meter-A,,4,2003,0,,0104", "셀 문턱: 3.0 · 3.2 · 3.0 V", "flow 0.125 Nm3/h dp 12.5 Pa t 23.4 C",
              "fw 1.2.3 (6B23CC0B) rssi -97 snr 8.5", "kind: boot", CAL[1], CAL[2], BOOT[0],
              "localhost:8090 열림", "myhost=3", "ghost: 3",                  # host 는 낱말일 때만
              "Host: (주소 가림)", "token=(가림)", 'token="(가림)"', '"host":"(IP 가림)"', "key: (16진 가림)"):   # 이미 가린 표시는 다시 안 건드림
        assert ms._log_redact(t) == t, (t, ms._log_redact(t))


def test_full():
    """full=True (내려받기용): 칸 · 줄을 안 자름 · limit 1–2000 · jsonl 은 가린 JSON 한 줄을 '줄' 한 칸에 · 가림은 같음. 보통 모드는 그대로"""
    assert ms.LOG_FULL_LIMIT_MAX == 2000 and ms.LOG_LIMIT_MAX == 500
    # 글자 그대로 True 일 때만 켜짐 — 그 밖의 값은 보통 모드와 똑같음 (결과에 full 열쇠)
    for k in KINDS:
        base = G(k)
        assert base["full"] is False and G(k, full=False) == base, k
        for v in ("yes", "true", 1, 0, None, [True]):
            assert G(k, full=v) == base, (k, v)
        r = G(k, full=True)
        assert r["ok"] and r["full"] is True and (r["total"], r["files"], r["dates"], r["form"], r["label"]) == \
            (base["total"], base["files"], base["dates"], base["form"], base["label"]), k
        assert set(r) == set(base)
        if k in CSV_KINDS:                                                   # csv: 칸은 보통 모드와 같음
            assert r["columns"] == base["columns"], k
        else:                                                                # jsonl · 글 로그: '줄' 한 칸
            assert r["columns"] == ["줄"], k
    # 글 로그: 줄을 안 자름 (700글자 넘는 줄 통째로), 가림은 같음
    r = G("rx", full=True, newest_first=False)
    assert _lines(r) == RXF and not any(ln.endswith("…") and len(ln) == 601 for ln in RXF)
    assert max(len(ln) for ln in _lines(r)) == len(RX[15]) > 700
    # jsonl: 비밀 이름 필드를 가린 JSON 을 한 줄로 다시 적어 '줄' 한 칸에 (칸 차례 · ms 그대로, 쉼표 뒤 빈칸 없음) — 깨진 줄은 그대로,
    # 1400글자 넘는 줄도 통째로. 돌려준 줄은 다시 JSON 으로 읽힘
    r = G("cal", full=True, newest_first=False)
    got = _lines(r)
    assert r["total"] == 7 and got[:6] == CAL[:6] and len(got[4]) == len(CAL[4]) > 1400
    o6 = dict(json.loads(CAL[6]), token="(가림)", host="(가림)", udp_key="(가림)", deep=[{"api_token": "(가림)", "n": 1}])
    assert got[6] == json.dumps(o6, **_J) and json.loads(got[6]) == o6 and list(json.loads(got[6])) == list(json.loads(CAL[6]))
    assert got[6].endswith(CAL6_REST[1:]) and '"ms":8' in got[6]
    for i in (0, 1, 2, 4, 5, 6):                                             # 깨진 줄(3)만 빼고 모두 JSON
        json.loads(got[i])
    assert json.loads(got[1])["why"] == "시험" and json.loads(got[5]) == json.loads(CAL[5])
    r = G("boot", full=True, newest_first=False)
    assert _lines(r) == [BOOT[0], BOOT[1].replace("blue-sky-demo.trycloudflare.com", "(주소 가림)").replace(SEC_TEXT, SEC_SHOWN),
                         BOOT[2].replace("cd" * 32, "(16진 가림)")]
    assert [json.loads(ln)["kind"] for ln in _lines(r)] == ["boot"] * 3 and json.loads(_lines(r)[1])["why"] == SEC_SHOWN
    # csv: 칸을 안 자름 · 가림 · 넘친 칸 · 머리 다듬기는 보통 모드와 같음
    r = G("min_lora", full=True, newest_first=False)
    assert r["columns"] == LORA_HEAD and _col(r, "hex") == ["0a" * 200, "0b" * 80, HEX48, HEX56]
    assert _col(r, "text") == [SEC_SHOWN, "(주소 가림)", PLAIN2, PLAIN1]
    assert G("lte_sum", full=True, date=D17, newest_first=False)["rows"] == LS_SHOWN and G("lte_sum", full=True, date=D17)["columns"] == LS_HEAD
    assert G("live_lora", full=True)["rows"] == G("live_lora")["rows"] and G("live_lora", full=True)["columns"] == LIVE4 + ["+1", "+2"]
    assert G("timesync", full=True)["rows"] == G("timesync")["rows"] and G("min_lte", full=True)["rows"] == G("min_lte")["rows"]
    # 거르기 · 찾기 · 차례 · offset 은 보통 모드와 같음
    assert _lines(G("rx", full=True, dev_eui=EA)) == [RX[4], RX[3], RX[1]] and G("rx", full=True, q=TOK)["total"] == 0
    assert G("cal", full=True, date=D16)["rows"] == [[CAL[1]]] and G("cal", full=True, dev_eui=EB)["total"] == 2
    assert _lines(G("rxerr", full=True, q="묶음 061", limit=3)) == [ln for ln in BULK if "061" in ln][::-1][:3]
    r = G("rxerr", full=True, offset=NBULK - 2, limit=50, newest_first=False)
    assert _lines(r) == BULK[-2:] and (r["total"], r["offset"], r["limit"]) == (NBULK, NBULK - 2, 50)
    # limit 은 1–2000 (보통 모드는 1–500 그대로)
    for lim, want_lim in ((0, 1), (-9, 1), (1, 1), (500, 500), (501, 501), (2000, 2000), (2001, 2000), (10 ** 9, 2000)):
        r = G("rxerr", limit=lim, full=True)
        assert r["ok"] and r["limit"] == want_lim and len(r["rows"]) == want_lim and r["total"] == NBULK and not r["truncated"], (lim, r["limit"])
    r = G("rxerr", limit=2000, full=True)
    assert _lines(r) == BULK[::-1][:2000]
    assert _lines(G("rxerr", limit=2000, offset=2000, full=True)) == BULK[::-1][2000:]
    assert G("rxerr", limit=2000)["limit"] == 500 and len(G("rxerr", limit=2000)["rows"]) == 500


def test_full_truncated_paging():
    """full=True + 응답 크기 상한: truncated 로 끊긴 쪽을 offset + 받은 줄 수로 이어 받으면 모든 줄이 한 번씩, 차례대로"""
    was = ms.LOG_RESP_MAX
    seen_trunc = set()
    try:
        for k in KINDS:
            for nf in (True, False):
                for kw in ({}, {"dev_eui": EA}, {"q": "1"}):
                    ms.LOG_RESP_MAX = was
                    ref, off = [], 0                                         # 기준: 상한 걱정 없이 다 받은 것
                    while True:
                        r = G(k, full=True, limit=2000, offset=off, newest_first=nf, **kw)
                        assert r["ok"] and not r["truncated"]
                        ref += r["rows"]
                        off += len(r["rows"])
                        if off >= r["total"]:
                            break
                    cols, total = r["columns"], r["total"]
                    assert len(ref) == total
                    # 상한을 낮춤 (가장 큰 한 줄보다는 크게, 전체의 1/6 쯤) → 쪽마다 한 줄 이상은 들어가고, 여러 줄이면 끊김
                    sizes = [sum(len(c) + 4 for c in row) for row in ref] + [1]
                    ms.LOG_RESP_MAX = max(max(sizes) + 40, sum(sizes) // 6)
                    got, off, pages = [], 0, 0
                    while True:
                        r = G(k, full=True, limit=2000, offset=off, newest_first=nf, **kw)
                        assert r["ok"] and r["full"] is True and (r["total"], r["offset"], r["limit"]) == (total, off, 2000), (k, off)
                        assert sum(len(c) + 4 for row in r["rows"] for c in row) <= ms.LOG_RESP_MAX
                        if r["truncated"]:
                            seen_trunc.add(k)
                            assert r["rows"], (k, off)                       # 끊겨도 한 줄 이상은 줌 — 이어 받기가 멈추지 않음
                        got += [dict(zip(r["columns"], row)) for row in r["rows"]]
                        off += len(r["rows"])
                        pages += 1
                        if not r["truncated"]:
                            break
                    assert off == total and pages <= total + 1, (k, off, total)
                    assert all(set(d) <= set(cols) for d in got), (k, nf, kw)
                    assert [[d.get(h, "") for h in cols] for d in got] == ref, (k, nf, kw)   # 빠짐 · 겹침 없이, 차례도 같음 ('+n' 칸은 쪽마다 있거나 없음)
    finally:
        ms.LOG_RESP_MAX = was
    assert {"min_lte", "min_lora", "timesync", "cal", "boot", "rx", "rxerr"} <= seen_trunc, seen_trunc
    # 보통 모드는 그대로: 상한이 제자리로 돌아온 뒤 한 번에 500줄, 자른 칸
    r = G("rxerr", limit=2000)
    assert (r["limit"], len(r["rows"]), r["truncated"], r["full"]) == (500, 500, False, False)
    assert _lines(G("rx", newest_first=False)) == RXS


def test_big_row_paging():
    """상한(LOG_RESP_MAX)보다 큰 한 줄은 쪽의 첫 줄일 때 잘라(…) 줌 → truncated 쪽을 이어 받아도 멈추지 않고 모든 줄이 한 번씩"""
    was = ms.LOG_RESP_MAX
    cut_seen = 0
    try:
        for k, nf in (("rx", False), ("rx", True), ("cal", False), ("cal", True), ("min_lora", True)):
            ms.LOG_RESP_MAX = was
            ref = G(k, full=True, limit=2000, newest_first=nf)
            cols, ref = ref["columns"], ref["rows"]
            cap = 300                                                        # 가장 큰 줄(600 · 700 · 1400글자)보다 작게
            while any(sum(map(len, row)) <= cap < sum(map(len, row)) + 4 * len(row) for row in ref):
                cap += 1                                                     # 상한에 딱 걸치는 길이의 줄은 피함 (이 시험이 보는 것이 아님)
            assert any(sum(map(len, row)) > cap for row in ref), k
            ms.LOG_RESP_MAX = cap
            got, off = [], 0
            while off < len(ref):
                r = G(k, full=True, limit=2000, offset=off, newest_first=nf)
                assert r["ok"] and r["rows"] and r["columns"] == cols and r["total"] == len(ref), (k, off, r["truncated"])   # 쪽마다 한 줄 이상
                assert sum(len(c) + 4 for row in r["rows"] for c in row) <= cap
                assert r["truncated"] is (off + len(r["rows"]) < len(ref))
                got += r["rows"]
                off += len(r["rows"])
            assert len(got) == len(ref)
            for a, b in zip(got, ref):                                       # 작은 줄은 그대로, 큰 줄은 칸마다 앞부분 + …
                if sum(map(len, b)) <= cap:
                    assert a == b, (k, a)
                else:
                    cut_seen += 1
                    assert len(a) == len(b) and any(x != y for x, y in zip(a, b))
                    assert all(x == y or (x.endswith("…") and y.startswith(x[:-1]) and len(x) > 8) for x, y in zip(a, b)), (k, a)
        ms.LOG_RESP_MAX = 300                                                # 보통 모드도 같은 식 (600글자 줄 → 첫 줄일 때 잘림)
        r = G("rx", q="딱 맞는")
        assert r["total"] == 1 and len(r["rows"]) == 1 and r["rows"][0][0].endswith("…") and RX[16].startswith(r["rows"][0][0][:-1])
    finally:
        ms.LOG_RESP_MAX = was
    assert cut_seen >= 5
    assert _lines(G("rx", full=True, newest_first=False)) == RXF             # 상한이 제자리면 안 잘림


def test_whitelist():
    """표(LOG_KINDS)에 없는 파일 — 터널 로그 · 키 · 명령 폴더 · 비슷한 이름 · 자리가 다른 파일 · 링크 · 이름 끝 줄바꿈 — 은 어느 종류에도 안 나옴"""
    for rel in NOT_LISTED + NEWLINE_NAMES:
        assert os.path.isfile(os.path.join(LOGS, *rel.split("/"))), rel
    for name, target in LINKS:
        assert os.path.islink(os.path.join(LORA, name)) and os.path.isfile(target), name
    counts = {"min_lte": 7, "min_lora": 4, "events": 0, "live_lte": 0, "live_lora": 3, "timesync": 6, "timefix": 3, "lte_sum": 3,
              "boot": 3, "cal": 7, "rx": len(RXS), "rxerr": NBULK}
    nfiles = {"min_lte": 2, "min_lora": 1, "events": 0, "live_lte": 1, "live_lora": 2, "timesync": 3, "timefix": 2, "lte_sum": 2,
              "boot": 1, "cal": 1, "rx": 1, "rxerr": 1}
    for k in KINDS:
        cols, rows, total = _all(k)
        assert total == counts[k] == len(rows), (k, total)                   # 줄 수가 내가 만든 파일의 줄 수와 같음 = 다른 파일을 안 읽음
        assert MARK not in json.dumps([cols, rows], ensure_ascii=False), k
        for nf in (True, False):
            for full in (False, True):
                r = G(k, q=MARK.lower(), newest_first=nf, full=full)
                assert r["ok"] and r["total"] == 0 and r["rows"] == [] and r["files"] == nfiles[k], (k, r)
        assert G(k, date=D17, q=MARK)["total"] == 0 and G(k, dev_eui=EA, q=MARK)["total"] == 0
    kinds = G()["kinds"]
    out = json.dumps(kinds, ensure_ascii=False)
    assert MARK not in out and "tunnel" not in out and "udp_keys" not in out and "cmd" not in out
    assert {k["kind"]: k["files"] for k in kinds} == nfiles
    assert not any(d in out for d in ("2026-12-11", "2026-12-12", "2026-12-13", "2026-12-14", "2026-12-15"))   # 링크 · 폴더의 날짜는 목록에 없음
    # 파일 이름은 밖에서 못 줌 — kind 에 경로를 넣어도 '모르는 종류'
    for k in ("tunnel.log", "lora/udp_keys.json", "lora/cmd/x.json", "../logs/tunnel.log", os.path.join(LOGS, "tunnel.log"), "rx\n", "min_lte\n",
              ["tunnel.log"], 0):
        r = G(k)
        assert r["ok"] is False and "rows" not in r and MARK not in json.dumps(r, ensure_ascii=False)
    # 읽기만 함: 도구를 이만큼 불러도 기록 폴더의 파일이 그대로
    assert _snapshot() == SNAP


def test_symlinked_log():
    """제 이름을 가진 파일이 링크면 안 읽음 (기록 폴더 밖을 가리킬 수 있음) — 맨 끝에 함: 수신기 오류 로그를 링크로 바꿔 봄"""
    p = os.path.join(LOGS, "lora_rx.err.log")
    assert G("rxerr")["files"] == 1
    os.remove(p)
    os.symlink(os.path.join(OUTSIDE, "ev.csv"), p)
    for full in (False, True):
        r = G("rxerr", full=full)
        assert r["ok"] and (r["files"], r["total"], r["rows"]) == (0, 0, [])
    k = [x for x in G()["kinds"] if x["kind"] == "rxerr"][0]
    assert (k["files"], k["bytes"]) == (0, 0)
    os.remove(p)
    os.symlink(os.path.join(LOGS, "lora_rx.out.log"), p)                     # 기록 폴더 안의 다른 기록을 가리켜도 안 읽음
    assert G("rxerr")["files"] == 0 and G("rx")["total"] == len(RXS)


def test_latest_shapes():
    """lora/latest.json 이 어떤 모양이어도 (목록 · 글 · 수 · null · 깨짐 · 기기 칸이 글) 예외 없이 — 이름을 못 얻으면 DevEUI 가 찍힌 줄만. 맨 끝에 함"""
    p = os.path.join(LORA, "latest.json")
    assert G("rx", dev_eui=EA)["total"] == 3
    shapes = ('{"devices": ["x"]}', '["x"]', '"x"', "5", "null", "{", "", '{"devices": {"%s": "s"}}' % EA, '{"devices": {"%s": ["n"]}}' % EA,
              '{"devices": {"%s": {"name": null}}}' % EA, '{"devices": "x"}', '{"devices": 7}')
    for i, body in enumerate(shapes):
        with open(p, "w", encoding="utf-8") as f:
            f.write(body)
        os.utime(p, (T0 + 100 + i, T0 + 100 + i))                            # 고친 시각이 바뀌어야 다시 읽음
        for full in (False, True):
            r = G("rx", dev_eui=EA, full=full)
            assert r["ok"] and r["total"] in (1, 3) and [RX[4]] in r["rows"], (body, r["total"])   # 깨진 파일이면 앞서 읽은 이름을 그대로 씀
        assert G("rxerr", dev_eui=EA)["ok"] and G("cal", dev_eui=EA)["total"] == 3 and G("min_lte", dev_eui=EA)["total"] == 5
    with open(p, "w", encoding="utf-8") as f:
        json.dump({"devices": {EA: {"name": 5}}}, f)                         # 이름이 글이 아니어도
    os.utime(p, (T0 + 900, T0 + 900))
    assert G("rx", dev_eui=EA)["ok"]


def main():
    steps = []
    try:
        for label, fn in (("기록 폴더가 없어도 ok — 목록 · 읽기 모두 빈 결과", test_missing_dir),
                          ("기록 만들기 (임시 폴더)", make_logs),
                          ("종류 목록: 종류 12개 · 새 날짜부터 · 파일 수 · 바이트 수", test_kind_list),
                          ("틀린 값: 종류 · 날짜 · DevEUI · offset · limit · 긴 찾을 글 · 글이 아닌 값", test_errors),
                          ("CSV: BOM 칸 이름 · 빈 줄 · 따옴표 칸 · 종류마다 제 파일만 · 줄이 없어도 칸 이름", test_csv),
                          ("CSV: 머리보다 칸이 많은 줄 '+n' · 겹친 · 빈 · 긴 칸 이름 · 머리 앞 빈 줄", test_csv_wide_and_head),
                          ("날짜 거르기: 날짜별 파일 · jsonl 은 줄의 날짜 · 글 로그는 안 봄", test_date),
                          ("찾을 글: 낱말 모두 · 대소문자 안 가림", test_q),
                          ("찾기 · 세기는 가린 뒤의 글로 (가려진 조각은 0줄 · 보고 hex 는 찾아짐)", test_q_after_redact),
                          ("기기 거르기: CSV · jsonl 은 DevEUI, 글 로그는 기기 이름으로도", test_dev_eui),
                          ("차례(새 줄 · 옛 줄부터) · offset · limit 쪽 넘김 · total · limit 1–500", test_order_and_paging),
                          ("시계 맞춤: 칸이 다른 두 파일 → columns 합침 · 줄 맞춤 · 같은 날은 고친 시각 차례", test_timesync),
                          ("jsonl: time · eui · name · kind · 내용 (늘 같음) · text 먼저 · 깨진 줄 · null", test_jsonl),
                          ("긴 칸 자르기 (LOG_CELL_MAX · LOG_TEXT_MAX)", test_cut),
                          ("응답 크기 상한 → truncated (칸은 그대로 · total 은 맞는 줄 수)", test_truncated),
                          ("주소 · 토큰 꼴 가림 · 평범한 글은 그대로", test_redact),
                          ("full: 안 자름 · limit 1–2000 · jsonl 은 가린 JSON 한 줄 · 보통 모드는 그대로", test_full),
                          ("full + truncated 쪽 이어 받기 — 모든 줄이 한 번씩", test_full_truncated_paging),
                          ("상한보다 큰 한 줄은 잘라서 줌 — 이어 받기가 멈추지 않음", test_big_row_paging),
                          ("표에 없는 파일 · 링크 · 줄바꿈 이름은 어느 종류에도 안 나옴 · 읽기만 함", test_whitelist),
                          ("제 이름의 파일이 링크면 안 읽음", test_symlinked_log),
                          ("latest.json 이 어떤 모양이어도 예외 없음", test_latest_shapes)):
            fn()
            steps.append(label)
            print("통과:", label, flush=True)
    finally:
        shutil.rmtree(TMP, ignore_errors=True)
    print(f"모두 통과 ({len(steps)}묶음)")


if __name__ == "__main__":
    main()
