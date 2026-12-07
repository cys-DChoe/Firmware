#!/usr/bin/env python3
"""1분 보고(형식 v3 34바이트 · 옛 v2 28 · v1 24바이트) 풀기 — 서버 쪽 참고 구현.

v2(11/24) = v1 24바이트 + SDP810 차압 1분 평균(0.02 Pa) + DS18B20 온도(0.01 °C), 둘 다 부호 있는 16비트, 0x8000 = 없음.
v3(12/1) = v2 28바이트 + 함체 안 온도(기압계 칩, 0.01 °C, 부호 있는 16비트, 0x8000 = 없음) + 누적 실제 부피(0.1 L, 32비트).

펌웨어의 Core/Inc/report.h 표와 같은 형식. C 코드와 따로 짰고,
tests/host/run.sh 가 C 가 묶은 값을 이걸로 풀어 맞는지 확인함.

쓰는 법:
    python3 tools/report_decode.py 0101020...      # 16진 문자열 하나 풀기
    python3 tools/report_decode.py --selftest FILE # 시험 벡터 대조
    python3 tools/report_decode.py --counts 01...  # 포트 3 횟수 보고 풀기
    python3 tools/report_decode.py --cal 01...     # 포트 4 교정값 보고 풀기 (11/24)
    python3 tools/report_decode.py --live 01...    # 포트 5 빠른 보고 풀기 (11/30, 벤치 빌드)
    python3 tools/report_decode.py --lte 01...     # 포트 2 LTE 시험 결과 풀기
    python3 tools/report_decode.py --event 01...   # 포트 9 이벤트 기록 풀기 (12/1 · 12/2 배터리 없음 의심 종류 5 · 6)
    python3 tools/report_decode.py --event-selftest  # 이벤트 기록 손으로 만든 벡터 대조 (12/1)
"""
import struct
import sys

LEN = 34       # v3 (12/1)
LEN_V2 = 28
LEN_V1 = 24
FMT = ">BHIIHhhhHBH"   # 버전 · 순번 · 시각 · 누적 · 유량 · 정압 · 차압 · 온도 · 대기압 · 배터리 · 상태 (앞 24 B)
NONE16 = -32768        # 24 · 26 번 "값 없음"

FLAGS = [
    "FLOWING",        # 조리 중
    "VENTING",        # 방출 중
    "DEPLETED",       # 고갈
    "LEAK_B",         # 계량기 뒤 누설
    "OUT_OF_RANGE",   # 센서 만점 95 % 넘음
    "BATT_WARN",      # 셀 3.5 V 아래
    "BATT_QUALITY",   # 셀 3.35 V 아래
    "ZERO_UNSET",     # 영점 안 잡음
    "TIME_UNSYNCED",  # 시각 믿지 말 것
    "RESENT",         # 다시 보낸 기록
    "CLIPPED",        # 범위 넘어 잘린 값 있음
    "INCOMPLETE",     # 측정 시간 54 s 미만
    "BOOT",           # 켠 뒤 첫 기록
    "FAULT_RESET",    # 워치독 · 오류로 재시작한 뒤 첫 기록
    "BATT_OFF",       # 셀이 낮아 이 기록 뒤 송신을 멈춤 (측정 · 기록은 계속 — 12/1 유섭님)
    "BARO_HELD",      # 기압을 못 잰 때가 있음 — 마지막 값(처음엔 해수면 값)으로 계산
]


def decode(buf: bytes) -> dict:
    if len(buf) not in (LEN, LEN_V2, LEN_V1):
        raise ValueError(f"길이가 {len(buf)} 바이트임 (34 · 옛 28 · 24 여야 함)")
    ver, seq, unix_s, total, flow, pg, dp, t, patm, batt, flags = struct.unpack(FMT, buf[:LEN_V1])
    if (ver, len(buf)) not in ((3, LEN), (2, LEN_V2), (1, LEN_V1)):
        raise ValueError(f"형식 버전 {ver} 과 길이 {len(buf)} 가 안 맞음")
    sdp = probe = box = NONE16
    total_m3 = None
    if ver >= 2:
        sdp, probe = struct.unpack(">hh", buf[LEN_V1:LEN_V2])
    if ver >= 3:
        box, tm3 = struct.unpack(">hI", buf[LEN_V2:LEN])
        total_m3 = tm3 / 10000.0
    return {
        "version": ver,
        "seq": seq,
        "unix_s": unix_s,
        "total_nm3": total / 10000.0,
        "flow_nm3h": flow / 1000.0,
        "pg_pa": float(pg),
        "dp_pa": dp / 20.0,
        "t_c": t / 10.0,
        "patm_pa": patm + 50000.0,
        "batt_mv": batt * 10 + 2500,
        "flags": flags,
        "flag_names": [n for i, n in enumerate(FLAGS) if flags & (1 << i)],
        "sdp810_pa": None if sdp == NONE16 else sdp / 50.0,
        "ds18b20_c": None if probe == NONE16 else probe / 100.0,
        "box_c": None if box == NONE16 else box / 100.0,        # 함체 안 온도 (v3, 기압계 칩)
        "total_m3": total_m3,                                    # 누적 실제 부피 (v3)
    }


# 눈금의 절반 = 반올림으로 생길 수 있는 최대 차이
TOL = {"total_nm3": 0.00005, "flow_nm3h": 0.0005, "pg_pa": 0.5, "dp_pa": 0.025,
       "t_c": 0.05, "patm_pa": 0.5, "batt_mv": 5, "sdp810_pa": 0.01, "ds18b20_c": 0.005,
       "box_c": 0.005, "total_m3": 0.00005}


COUNTS_FMT = ">BHIIII"   # 버전 · 1분 보고 순번 · 조리 · 고갈 · 방출 분 · 누설(계량기 뒤)
COUNTS_LEN = struct.calcsize(COUNTS_FMT)


def decode_counts(buf: bytes) -> dict:
    """포트 3 횟수 보고 (19 B). 모두 누적값 — 서버는 앞 보고와의 차이로 셈."""
    if len(buf) != COUNTS_LEN:
        raise ValueError(f"길이가 {len(buf)} 바이트임 ({COUNTS_LEN} 여야 함)")
    ver, seq, cooking, depl, vent, leaks = struct.unpack(COUNTS_FMT, buf)
    if ver != 1:
        raise ValueError(f"모르는 형식 버전 {ver}")
    return {"seq": seq, "cooking": cooking, "depletions": depl, "vent_minutes": vent, "leaks": leaks}


LTE_CODES = ["망 등록됨", "안 켜짐", "1.8 V 안 올라옴", "AT 대답 없음", "유심 없음", "망 등록 안 됨", "중간에 멈춤",
             "켜져 있어서 끔", "셀 낮아 안 함", "도중에 꺼짐", "LTE 만 설정 못 함"]          # Core/Src/lte.c lte_code_name 과 같은 순서
LTE_OFFS = ["켜진 적 없음", "AT+QPOWD 로 꺼짐", "PWRKEY 로 꺼짐", "리셋 뒤 PWRKEY 로 꺼짐", "못 끔 (셀 계속 씀)"]
LTE_REGS = {0: "안 찾음", 1: "집 망", 2: "찾는 중", 3: "거절", 4: "모름", 5: "로밍"}
LTE_DATA = ["안 함", "ping 받음", "APN 거절", "데이터 연결 못 엶", "ping 대답 없음", "ping 명령 안 됨", "중간에 멈춤",
            "보고 연결 열림", "TLS 못 엶", "연결 끊김", "서버가 거절", "보고 연결 닫음"]  # lte_data_name
LTE_D_LINK_UP = 7     # 이 번호부터는 보고 연결 (빠른 보고를 LTE 로 — 11/30): 뒤 3 B 가 오류 번호 2 · 다시 연 횟수


def decode_lte(buf: bytes) -> dict:
    """포트 2 LTE 시험 결과 (Core/Src/lte.c lte_result_encode): 설정 명령 02(포트 10) 나 벤치 빌드 LTE_TEST_AT_BOOT 로 켜 볼 때마다 옴.
    형식 1 = 7 B: 형식 · 결과 · 끈 방법 · 등록 상태 · CSQ · 걸린 초 2.
    형식 2 = 11 B (11/30): 형식 1 + 데이터 결과 · ping 보냄 · ping 받음 · 평균 왕복(10 ms 단위).
    데이터 결과가 0(안 함)이면 뒤 3 B 는 망 거절 사유 2(EMM 사유, 0 = 없음) · 표시(비트 0 = 1번 연결 APN 을 비움, 비트 1 = 망 검색을 LTE 만으로 바꿈 12/3).
    데이터 결과가 7 이상(보고 연결)이면 뒤 3 B 는 오류 번호 2(+QSSLOPEN 오류 · HTTP 상태 · 1 명령 거절 · 2 대답 없음 ·
    3 이번 연결에서 서명 맞는 UDP 대답을 한 번도 못 받음 (키 · 주소 · 수신기 확인)) · 다시 연 횟수.
    UDP 길(12/7, 빌드 옵션 LTE_UDP_HOST)이면 연결 열기 오류 번호는 +QSSLOPEN 대신 +QIOPEN 오류 번호. 푸는 방법은 두 길이 같음."""
    if (len(buf), buf[0] if buf else None) not in ((7, 1), (11, 2)):
        raise ValueError(f"길이 {len(buf)} · 형식 {buf[0] if buf else '-'} 가 안 맞음 (7 B 형식 1 · 11 B 형식 2)")
    code, off, reg, csq = buf[1], buf[2], buf[3], buf[4]
    secs = (buf[5] << 8) | buf[6]
    d = {"code": code, "code_name": LTE_CODES[code] if code < len(LTE_CODES) else "모름", "ok": code == 0,
         "off": off, "off_name": LTE_OFFS[off] if off < len(LTE_OFFS) else "모름",
         "reg": reg, "reg_name": LTE_REGS.get(reg, "모름"), "csq": csq,
         "dbm": None if csq >= 99 or csq > 31 else -113 + 2 * csq, "secs": secs,
         "data": None, "data_name": None, "data_ok": None, "ping_sent": None, "ping_rcvd": None, "ping_ms": None,
         "link": False, "link_err": None, "link_reopens": None, "rej": None, "apn_reset": None, "mode_set": None}
    if buf[0] == 2:
        dc = buf[7]
        d.update(data=dc, data_name=LTE_DATA[dc] if dc < len(LTE_DATA) else "모름")
        if dc == 0:   # 데이터 안 함: 망 거절 사유 2 · APN 비움 표시 (11/30, 옛 펌웨어는 0 0 0)
            d.update(data_ok=False, rej=(buf[8] << 8) | buf[9], apn_reset=bool(buf[10] & 1), mode_set=bool(buf[10] & 2))
        elif dc >= LTE_D_LINK_UP:
            d.update(link=True, data_ok=dc in (LTE_D_LINK_UP, LTE_D_LINK_UP + 4), link_err=(buf[8] << 8) | buf[9], link_reopens=buf[10])
        else:
            d.update(data_ok=dc == 1, ping_sent=buf[8], ping_rcvd=buf[9], ping_ms=None if buf[8] == 0 else buf[10] * 10)
    return d


LIVE_FMT = ">BHhhHIhBB"   # 형식 · 순번 · 차압 0.05 Pa · 정압 1 Pa · 유량 0.001 Nm³/h · 누적 0.1 L(표준) · 온도 0.1 °C · 상태 · 읽은 수
LIVE_LEN = struct.calcsize(LIVE_FMT)       # 형식 1 = 17 B
LIVE_LEN2 = LIVE_LEN + 4                   # 형식 2 = 17 B + 누적 0.1 L(실제 부피) 4


def decode_live(buf: bytes) -> dict:
    """포트 5 빠른 보고 (벤치 빌드 옵션 LIVE_REPORT_S — Core/Inc/app.h APP_LIVE_PORT).
    N 초 동안 읽은 값의 평균 + 그때 누적. 링에 안 남고 다시 안 보냄.
    형식 1 = 17 B, 형식 2 = 21 B (끝에 실제 부피 누적 — 가스계량기 눈금과 맞대는 용, 11/30)."""
    if len(buf) not in (LIVE_LEN, LIVE_LEN2):
        raise ValueError(f"길이가 {len(buf)} 바이트임 ({LIVE_LEN} · {LIVE_LEN2} 여야 함)")
    ver, seq, dp, pg, flow, total, t, st, n = struct.unpack(LIVE_FMT, buf[:LIVE_LEN])
    if (ver, len(buf)) not in ((1, LIVE_LEN), (2, LIVE_LEN2)):
        raise ValueError(f"형식 버전 {ver} 과 길이 {len(buf)} 가 안 맞음")
    total_m3 = struct.unpack(">I", buf[LIVE_LEN:])[0] / 10000.0 if ver == 2 else None
    return {"live_seq": seq, "dp_pa": dp / 20.0, "pg_pa": float(pg), "flow_nm3h": flow / 1000.0,
            "total_nm3": total / 10000.0, "total_m3": total_m3, "t_c": t / 10.0, "state": st, "flowing": bool(st & 1),
            "zero_unset": bool(st & 2), "read_miss": bool(st & 4), "n": n}


CAL_LEN = 34
CAL_NAMES = ["c_re_a", "c_re_b", "c_re_min", "throat_mm", "inlet_mm", "visc_upas", "visc_s_k", "molar_gmol"]


def decode_cal(buf: bytes) -> dict:
    """포트 4 교정값 보고 (34 B): 형식 1 · 넣은 칸 표시(비트 k = 칸 k+1) · 지금 쓰는 값 8개 float32 큰 쪽 먼저.
    펌웨어 Core/Inc/app.h APP_CFG_CAL · 설정 명령 05 를 받을 때마다 옴. 넣지 않은 칸은 펌웨어 기본값."""
    if len(buf) != CAL_LEN:
        raise ValueError(f"길이가 {len(buf)} 바이트임 ({CAL_LEN} 여야 함)")
    if buf[0] != 1:
        raise ValueError(f"모르는 형식 버전 {buf[0]}")
    vals = struct.unpack(">8f", buf[2:])
    d = dict(zip(CAL_NAMES, vals))
    d["set_fields"] = [n for k, n in enumerate(CAL_NAMES) if buf[1] & (1 << k)]
    d["has"] = buf[1]
    return d


EVENT_PORT = 9          # 이벤트 기록 (12/1 유섭님) — 포트 8 은 Nucleo 벤치 기본 포트라 피함
EVENT_FMT = ">BBHIIII"  # 형식 · 종류 · 이벤트 순번 · 시작 Unix 초 · 길이 초 · 표준 부피 0.1 L · 실제 부피 0.1 L
EVENT_LEN = struct.calcsize(EVENT_FMT)     # 20 B
EVENT_KINDS = {1: "조리", 2: "고갈", 3: "방출", 4: "계량기 뒤 누설", 5: "배터리 없음 의심", 6: "배터리 돌아옴", 7: "셀 문턱"}
# 배터리 없음 의심 (12/2 유섭님 — 펌웨어 Core/Inc/app.h APP_BATT_GONE_* · report.h): J_BAT 에 배터리가 없고 태양 · 5 V 만 있을 때
# 충전 칩이 BATT 선을 혼자 흔들어 셀이 4.17 V 로 읽히다 뚝 떨어지는 것을 계량기가 1분 측정의 뜀으로 알아챔.
#   종류 5 = 의심 중: 의심이 선 때 하나 + 풀릴 때까지 10분마다 하나 (시작 = 의심이 선 때 그대로, 길이 = 그때부터 지금까지)
#   종류 6 = 풀림(배터리 돌아옴): 한 번 (시작 = 그 의심이 선 때, 길이 = 의심이 이어진 시간)
# 부피 두 칸은 0xFFFFFFFF (뜻 없음 → None). 1분 보고(포트 1) 34 B · 상태 비트는 안 바뀜.
EV_BATT_GONE = 5
EV_BATT_BACK = 6
# 셀 문턱 (종류 7, 12/3 유섭님 — 펌웨어 app.h APP_CFG_BATT · report.h): 설정 명령 09 를 받을 때마다 · 넣은 값이 있으면 켤 때 한 번.
# 8–19 바이트를 바꿔 씀: 멈춤 mV 2 · 다시 보냄 mV 2 · LTE 켜기 최소 mV 2 (큰 쪽 먼저, 지금 쓰는 값) · 넣은 칸 비트 1 · FF × 5
# → thr = {"off_mv", "on_mv", "lte_mv", "set": [멈춤, 다시, LTE 를 명령으로 넣었나]}, 길이 0 · 부피 None
EV_BATT_THR = 7
EVENT_OVER = 0xFFFFFFFF  # 부피가 넘침


def decode_event(buf: bytes) -> dict:
    """포트 9 이벤트 기록 (20 B, 형식 1): 이벤트가 끝날 때 하나. 끝 = 시작 + 길이.
    부피는 0.1 L 단위 (표준 = Nm³ × 10000, 실제 = m³ × 10000), 넘치면 0xFFFFFFFF → None.
    모르는 종류는 거부하지 않고 '모름' 으로 (펌웨어가 종류를 늘려도 기록은 남게).
    batt_missing: 종류 5(배터리 없음 의심) 면 True · 6(배터리 돌아옴) 이면 False · 다른 종류는 None (12/2)."""
    if len(buf) != EVENT_LEN:
        raise ValueError(f"길이가 {len(buf)} 바이트임 ({EVENT_LEN} 여야 함)")
    ver, kind, eseq, start, dur, std, act = struct.unpack(EVENT_FMT, buf)
    if ver != 1:
        raise ValueError(f"모르는 형식 버전 {ver}")
    if kind == EV_BATT_THR:
        off, on, lte, bits = struct.unpack(">HHHB", buf[8:15])
        return {"kind": kind, "kind_name": EVENT_KINDS[kind], "event_seq": eseq, "start_unix": start, "dur_s": 0,
                "end_unix": start, "std_l": None, "act_l": None, "batt_missing": None,
                "thr": {"off_mv": off, "on_mv": on, "lte_mv": lte, "set": [bool(bits & 1), bool(bits & 2), bool(bits & 4)]}}
    return {"kind": kind, "kind_name": EVENT_KINDS.get(kind, "모름"), "event_seq": eseq,
            "start_unix": start, "dur_s": dur, "end_unix": start + dur,
            "std_l": None if std == EVENT_OVER else std / 10.0,     # 표준상태 L (Nm³ × 1000)
            "act_l": None if act == EVENT_OVER else act / 10.0,     # 실제 L
            "batt_missing": {EV_BATT_GONE: True, EV_BATT_BACK: False}.get(kind)}


# 표 (COMMON.md 이벤트 기록) 를 보고 손으로 만든 16진 — decode_event 와 따로 씀
EVENT_VECTORS = [
    # 조리 · 순번 258 · 시작 0x692D4F80 · 300 s · 표준 3000 (300.0 L) · 실제 3100 (310.0 L)
    ("0101" "0102" "692D4F80" "0000012C" "00000BB8" "00000C1C",
     {"kind": 1, "kind_name": "조리", "event_seq": 258, "start_unix": 0x692D4F80, "dur_s": 300,
      "end_unix": 0x692D4F80 + 300, "std_l": 300.0, "act_l": 310.0, "batt_missing": None}),
    # 배터리 없음 의심 (12/2) · 순번 300 · 의심이 선 지 600 s · 부피 칸 없음
    ("0105" "012C" "692D4F80" "00000258" "FFFFFFFF" "FFFFFFFF",
     {"kind": 5, "kind_name": "배터리 없음 의심", "event_seq": 300, "start_unix": 0x692D4F80, "dur_s": 600,
      "end_unix": 0x692D4F80 + 600, "std_l": None, "act_l": None, "batt_missing": True}),
    # 배터리 돌아옴 (12/2) · 순번 301 · 같은 시작 · 71분 이어졌음
    ("0106" "012D" "692D4F80" "000010A4" "FFFFFFFF" "FFFFFFFF",
     {"kind": 6, "kind_name": "배터리 돌아옴", "event_seq": 301, "start_unix": 0x692D4F80, "dur_s": 4260,
      "end_unix": 0x692D4F80 + 4260, "std_l": None, "act_l": None, "batt_missing": False}),
    # 누설 · 순번 FFFF (마지막) · 하루 · 둘 다 넘침
    ("0104" "FFFF" "692D4F80" "00015180" "FFFFFFFF" "FFFFFFFF",
     {"kind": 4, "kind_name": "계량기 뒤 누설", "event_seq": 65535, "dur_s": 86400, "std_l": None, "act_l": None}),
    # 고갈 · 순번 0 · 시각 0 · 길이 0 · 부피 0
    ("0102" "0000" "00000000" "00000000" "00000000" "00000000",
     {"kind": 2, "kind_name": "고갈", "event_seq": 0, "start_unix": 0, "dur_s": 0, "end_unix": 0, "std_l": 0.0, "act_l": 0.0}),
    # 방출 · 순번 8000 · 실제만 넘침 1 칸 아래 (FFFFFFFE = 429496729.4 L) · 표준 1 (0.1 L)
    ("0103" "8000" "FFFFFFF0" "0000000F" "00000001" "FFFFFFFE",
     {"kind": 3, "kind_name": "방출", "event_seq": 32768, "start_unix": 0xFFFFFFF0, "dur_s": 15,
      "end_unix": 0xFFFFFFFF, "std_l": 0.1, "act_l": 429496729.4}),
    # 셀 문턱 (12/3) · 순번 302 · 멈춤 3000 · 다시 3200 (둘 다 명령) · LTE 3300 (기본값)
    ("0107" "012E" "692D4F80" "0BB8" "0C80" "0CE4" "03" "FFFFFFFFFF",
     {"kind": 7, "kind_name": "셀 문턱", "event_seq": 302, "start_unix": 0x692D4F80, "dur_s": 0, "end_unix": 0x692D4F80,
      "std_l": None, "act_l": None, "batt_missing": None,
      "thr": {"off_mv": 3000, "on_mv": 3200, "lte_mv": 3300, "set": [True, True, False]}}),
    # 모르는 종류 9 — 받되 '모름'
    ("0109" "0001" "00000001" "00000001" "00000001" "00000001", {"kind": 9, "kind_name": "모름", "batt_missing": None}),
]
EVENT_BAD = [
    "0101" "0102" "692D4F80" "0000012C" "00000BB8" "000C1C",        # 19 B
    "0101" "0102" "692D4F80" "0000012C" "00000BB8" "00000C1C00",    # 21 B
    "0201" "0102" "692D4F80" "0000012C" "00000BB8" "00000C1C",      # 형식 2
    "",
]


def selftest_event() -> int:
    bad = n = 0
    for hexs, want in EVENT_VECTORS:
        got = decode_event(bytes.fromhex(hexs))
        for k, v in want.items():
            n += 1
            ok = got[k] is None if v is None else (got[k] is not None and abs(got[k] - v) < 1e-6 if isinstance(v, float) else got[k] == v)
            if not ok:
                bad += 1
                print(f"  FAIL 이벤트 {k}: {got[k]} / 표 {v}  ({hexs})")
    for hexs in EVENT_BAD:
        n += 1
        try:
            decode_event(bytes.fromhex(hexs))
            bad += 1
            print(f"  FAIL 이벤트 거부 안 함 ({hexs or '빈 것'})")
        except ValueError:
            pass
    print(f"  이벤트 기록 풀기 대조: {n - bad} / {n} 통과")
    return 1 if bad else 0


def selftest(path: str) -> int:
    keys = ["seq", "unix_s", "total_nm3", "flow_nm3h", "pg_pa", "dp_pa", "t_c", "patm_pa", "batt_mv", "flags",
            "sdp810_pa", "ds18b20_c", "box_c", "total_m3"]
    bad = n = 0
    for line in open(path, encoding="utf-8"):
        line = line.strip()
        if not line:
            continue
        if line.startswith("K:"):
            hexs, has, *vals = line[2:].split("|")
            got = decode_cal(bytes.fromhex(hexs))
            n += 1
            if got["has"] != int(has):
                bad += 1
                print(f"  FAIL 교정값 넣은 칸: 파이썬 {got['has']} / C {has}")
            for k, v in zip(CAL_NAMES, map(float, vals)):
                n += 1
                if abs(got[k] - v) > 1e-6 * max(1.0, abs(v)):     # float32 로 보냄
                    bad += 1
                    print(f"  FAIL 교정값 {k}: 파이썬 {got[k]} / C {v}  ({hexs})")
            continue
        if line.startswith("E:"):     # 이벤트 기록 (12/1): 16진|종류|순번|시작|길이|표준 원값|실제 원값 (원값 0.1 L, 4294967295 = 넘침)
            hexs, *vals = line[2:].split("|")
            got = decode_event(bytes.fromhex(hexs))
            raw = {"std_l": got["std_l"], "act_l": got["act_l"]}
            for k, v in zip(["kind", "event_seq", "start_unix", "dur_s", "std_l", "act_l"], map(int, vals)):
                n += 1
                if k in raw:
                    ok = raw[k] is None if v == EVENT_OVER else (raw[k] is not None and abs(raw[k] - v / 10.0) < 1e-6)
                else:
                    ok = got[k] == v
                if not ok:
                    bad += 1
                    print(f"  FAIL 이벤트 {k}: 파이썬 {got[k]} / C {v}  ({hexs})")
            continue
        if line.startswith("C:"):
            hexs, *vals = line[2:].split("|")
            got = decode_counts(bytes.fromhex(hexs))
            for k, v in zip(["seq", "cooking", "depletions", "vent_minutes", "leaks"], vals):
                n += 1
                if got[k] != int(v):
                    bad += 1
                    print(f"  FAIL 횟수 {k}: 파이썬 {got[k]} / C 입력 {v}  ({hexs})")
            continue
        hexs, *vals = line.split("|")
        want = dict(zip(keys, map(float, vals)))
        got = decode(bytes.fromhex(hexs))
        for k in keys[:len(vals)]:
            n += 1
            if k == "flags":
                ok = got[k] == int(want[k])
            elif want[k] != want[k]:          # C 쪽 NAN = 없음
                ok = got[k] is None
            elif got[k] is None:
                ok = False
            else:
                ok = abs(got[k] - want[k]) <= TOL.get(k, 0) + 1e-9
            if not ok:
                bad += 1
                print(f"  FAIL {k}: 파이썬 {got[k]} / C 입력 {want[k]}  ({hexs})")
    print(f"  파이썬 풀기 대조: {n - bad} / {n} 통과")
    return 1 if bad else 0


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--selftest":
        sys.exit(selftest(sys.argv[2]))
    if len(sys.argv) == 3 and sys.argv[1] == "--cal":
        for k, v in decode_cal(bytes.fromhex(sys.argv[2])).items():
            print(f"{k:12s} {v}")
        sys.exit(0)
    if len(sys.argv) == 3 and sys.argv[1] == "--lte":
        for k, v in decode_lte(bytes.fromhex(sys.argv[2])).items():
            print(f"{k:12} {v}")
        sys.exit(0)
    if len(sys.argv) == 3 and sys.argv[1] == "--live":
        for k, v in decode_live(bytes.fromhex(sys.argv[2])).items():
            print(f"{k:12} {v}")
        sys.exit(0)
    if len(sys.argv) == 2 and sys.argv[1] == "--event-selftest":
        sys.exit(selftest_event())
    if len(sys.argv) == 3 and sys.argv[1] == "--event":
        for k, v in decode_event(bytes.fromhex(sys.argv[2])).items():
            print(f"{k:12s} {v}")
        sys.exit(0)
    if len(sys.argv) == 3 and sys.argv[1] == "--counts":
        for k, v in decode_counts(bytes.fromhex(sys.argv[2])).items():
            print(f"{k:12s} {v}")
        sys.exit(0)
    if len(sys.argv) == 2:
        for k, v in decode(bytes.fromhex(sys.argv[1])).items():
            print(f"{k:12s} {v}")
        sys.exit(0)
    print(__doc__)
    sys.exit(2)
