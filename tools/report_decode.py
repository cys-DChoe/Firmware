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
    python3 tools/report_decode.py --cal 02...     # 포트 4 교정값 보고 풀기 (11/24 형식 1 34 B · 12/17 형식 2 51 B)
    python3 tools/report_decode.py --live 01...    # 포트 5 빠른 보고 풀기 (11/30, 벤치 빌드)
    python3 tools/report_decode.py --lte 01...     # 포트 2 LTE 시험 결과 풀기
    python3 tools/report_decode.py --event 01...   # 포트 9 이벤트 기록 풀기 (12/1 · 12/2 배터리 없음 의심 종류 5 · 6 · 12/17 종류 8–11)
    python3 tools/report_decode.py --event-selftest  # 이벤트 기록 손으로 만든 벡터 대조 (12/1)
    python3 tools/report_decode.py --cal-selftest    # 교정값 보고 형식 1 · 2 손으로 만든 벡터 대조 (12/17)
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
LIVE_LEN3 = LIVE_LEN2 + 2                  # 형식 3 = 21 B + SDP810 차압 0.02 Pa(부호) 2, 0x8000 = 없음 (12/17)


def decode_live(buf: bytes) -> dict:
    """포트 5 빠른 보고 (벤치 빌드 옵션 LIVE_REPORT_S — Core/Inc/app.h APP_LIVE_PORT).
    N 초 동안 읽은 값의 평균 + 그때 누적. 링에 안 남고 다시 안 보냄.
    형식 1 = 17 B, 형식 2 = 21 B (끝에 실제 부피 누적 — 가스계량기 눈금과 맞대는 용, 11/30),
    형식 3 = 23 B (끝에 SDP810 차압 평균 — 두 차압 센서를 빠른 보고 간격으로 맞대는 용, 12/17. 없으면 None)."""
    if len(buf) not in (LIVE_LEN, LIVE_LEN2, LIVE_LEN3):
        raise ValueError(f"길이가 {len(buf)} 바이트임 ({LIVE_LEN} · {LIVE_LEN2} · {LIVE_LEN3} 여야 함)")
    ver, seq, dp, pg, flow, total, t, st, n = struct.unpack(LIVE_FMT, buf[:LIVE_LEN])
    if (ver, len(buf)) not in ((1, LIVE_LEN), (2, LIVE_LEN2), (3, LIVE_LEN3)):
        raise ValueError(f"형식 버전 {ver} 과 길이 {len(buf)} 가 안 맞음")
    total_m3 = struct.unpack(">I", buf[LIVE_LEN:LIVE_LEN2])[0] / 10000.0 if ver >= 2 else None
    sdp = struct.unpack(">h", buf[LIVE_LEN2:])[0] if ver >= 3 else -32768
    return {"live_seq": seq, "sdp810_pa": None if sdp == -32768 else sdp / 50.0, "dp_pa": dp / 20.0, "pg_pa": float(pg), "flow_nm3h": flow / 1000.0,
            "total_nm3": total / 10000.0, "total_m3": total_m3, "t_c": t / 10.0, "state": st, "flowing": bool(st & 1),
            "zero_unset": bool(st & 2), "read_miss": bool(st & 4), "n": n}


CAL_LEN = 34           # 형식 1 (12/17 앞 펌웨어)
CAL_LEN2 = 51          # 형식 2 (12/17)
CAL_NAMES = ["c_re_a", "c_re_b", "c_re_min", "throat_mm", "inlet_mm", "visc_upas", "visc_s_k", "molar_gmol"]   # 칸 01–08 (이 목록은 그대로 둠 — 수신기 · 페이지가 8칸으로 씀)
CAL_NAMES_NEW = ["sdp_c_re_a", "sdp_c_re_b", "sdp_c_re_min", "q_start_m3h", "flow_src", "zero_mode"]             # 12/17 칸 09–0E
CAL_NAMES_ALL = CAL_NAMES + CAL_NAMES_NEW                                                                        # 칸 번호 = 차례 + 1 (01–0E)
CAL_N1 = 8             # 형식 1 에 든 칸 수
FLOW_SRC = {0: "두 센서 평균", 1: "HSC 만", 2: "SDP810 만"}
ZERO_SRC = {0: "없음", 1: "켤 때 HSC 만(임시)", 2: "버튼 HSC 만", 3: "SDP810 기준", 4: "원격 명령"}
ZERO_MODE_BITS = ["boot", "track", "button", "remote"]    # 비트 0 켤 때 영점 · 1 SDP810 따라가기 · 2 버튼 영점 · 3 원격 영점


def decode_cal(buf: bytes) -> dict:
    """포트 4 교정값 보고. 펌웨어 Core/Inc/app.h APP_CFG_CAL · 설정 명령 05 를 받을 때마다 · 영점이 바뀔 때 · 하루 한 번 옴.
    넣지 않은 칸은 펌웨어 기본값.
    형식 1 (34 B, 12/17 앞 펌웨어): 형식 1 · 넣은 칸 표시 1 B(비트 k = 칸 k+1) · 지금 쓰는 값 8개 float32 큰 쪽 먼저.
      → 새 칸(sdp_c_re_a … zero_mode) · 영점 칸은 None.
    형식 2 (51 B, 12/17): 형식 2 · 넣은 칸 표시 2 B · 칸 01–08 float32 × 8 · 칸 09 · 0A float32 · 칸 0B Re 최소 u16 ·
      칸 0C 흐름 시작 문턱 u16 (0.0001 m³/h) · 1 B (아래 4비트 = 칸 0D 유량에 쓸 센서, 위 4비트 = 영점 출처) ·
      칸 0E 영점 방식 비트 1 B · 지금 HSC 영점 s16 (0.01 Pa, 0x8000 = 없음).
    옛 열쇠 이름(c_re_a … molar_gmol · set_fields · has)은 두 형식에서 같음."""
    if not buf or (len(buf), buf[0]) not in ((CAL_LEN, 1), (CAL_LEN2, 2)):
        raise ValueError(f"길이 {len(buf)} · 형식 {buf[0] if buf else '-'} 가 안 맞음 (34 B 형식 1 · 51 B 형식 2)")
    d = {"format": buf[0]}
    if buf[0] == 1:
        has = buf[1]
        d.update(zip(CAL_NAMES, struct.unpack(">8f", buf[2:])))
        d.update({n: None for n in CAL_NAMES_NEW})
        d.update(zero_pa=None, zero_src=None, zero_src_name=None, flow_src_name=None, zero_mode_on=None)
    else:
        has = (buf[1] << 8) | buf[2]
        d.update(zip(CAL_NAMES_ALL[:10], struct.unpack(">10f", buf[3:43])))
        re_min, q_start, b47, zmode, zero = struct.unpack(">HHBBh", buf[43:51])
        d.update(sdp_c_re_min=float(re_min), q_start_m3h=q_start / 10000.0, flow_src=b47 & 0x0F, zero_mode=zmode,
                 zero_pa=None if zero == -32768 else zero / 100.0, zero_src=b47 >> 4)
        d.update(zero_src_name=ZERO_SRC.get(d["zero_src"], "모름"), flow_src_name=FLOW_SRC.get(d["flow_src"], "모름"),
                 zero_mode_on=[n for k, n in enumerate(ZERO_MODE_BITS) if zmode & (1 << k)])
    d["set_fields"] = [n for k, n in enumerate(CAL_NAMES_ALL) if has & (1 << k)]
    d["has"] = has
    return d


EVENT_PORT = 9          # 이벤트 기록 (12/1 유섭님) — 포트 8 은 Nucleo 벤치 기본 포트라 피함
EVENT_FMT = ">BBHIIII"  # 형식 · 종류 · 이벤트 순번 · 시작 Unix 초 · 길이 초 · 표준 부피 0.1 L · 실제 부피 0.1 L
EVENT_LEN = struct.calcsize(EVENT_FMT)     # 20 B
EVENT_KINDS = {1: "조리", 2: "고갈", 3: "방출", 4: "계량기 뒤 누설", 5: "배터리 없음 의심", 6: "배터리 돌아옴", 7: "셀 문턱",
               8: "두 차압 센서 어긋남", 9: "차압 센서 둘 다 나쁨", 10: "영점", 11: "교정값 바뀜",   # 8–11 은 12/17
               12: "시계 맞춤", 13: "켜짐", 14: "LTE 연결 요약"}                                   # 12–14 도 12/17 (둘째 묶음)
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
# 12/17 유섭님 (펌웨어 report.h 표) — 8–19 바이트를 종류마다 달리 씀. 부피 두 칸은 뜻 없음 → None
#   종류 8 두 차압 센서(HSC · SDP810) 어긋남 · 9 둘 다 나쁨: 상태가 선 때 하나 · 한 시간마다 하나 · 풀릴 때 하나 (시작은 셋 다 '선 때')
#     길이 4 · HSC 평균 차압 s16 0.01 Pa · SDP810 평균 차압 s16 0.01 Pa (0x8000 = 없음) · 1 B (8: 쓰는 센서, 9: 까닭 비트) · 단계 1 B · FF FF
#     → "sens": {"dp_hsc_pa", "dp_sdp_pa", "phase", "phase_name", 8: "used", "used_name" / 9: "why", "why_names"}
#   종류 10 영점 (잡음 · 버튼/원격 거절): 앞 영점 s16 · 지금 영점 s16 · 방법 · 결과 · SDP810 평균 s16 · 잰 값 s16 · 흔들림 u8 (0.1 Pa, 255 = 없음) · 누가
#     → "zero": {"old_pa", "new_pa", "method", "method_name", "result", "result_name", "ok", "sdp_pa", "meas_pa", "spread_pa", "by", "by_name"}
#   종류 11 교정값 바뀜 (명령 05 를 받아들일 때마다): 바뀐 칸 표시 u16 · 가장 낮은 바뀐 칸 번호 · 온 길 · 앞 값 f32 · 새 값 f32
#     → "cal": {"changed", "changed_fields", "field", "field_name", "via", "via_name", "old", "new"}
EV_SENS_MISMATCH = 8
EV_SENS_BAD = 9
EV_ZERO = 10
EV_CAL = 11
NONE16 = -32768
SENS_PHASE = {0: "선 때", 1: "이어지는 중", 2: "풀림"}
SENS_USED = {0: "두 센서 평균", 1: "HSC", 2: "SDP810", 3: "둘 중 작은 쪽", 4: "없음"}
SENS_WHY = ["HSC 못 읽음", "HSC 범위 밖", "SDP810 못 읽음 · 없음", "SDP810 범위 밖"]
ZERO_METHOD = {0: "안 해 봄", 1: "켤 때 HSC 만(임시)", 2: "버튼 HSC 만", 3: "SDP810 기준", 4: "원격 명령(SDP810 기준)"}
ZERO_RESULT = {0: "잡음", 1: "SDP810 값이 없음", 2: "흐름 있음", 3: "값이 흔들림", 4: "두 센서 차이가 ±20 Pa 넘음", 5: "읽은 값이 모자람",
               6: "영점 방식 설정이 막음", 7: "HSC 평균이 ±50 Pa 넘음", 8: "잡았지만 저장 실패"}
ZERO_BY = {1: "켤 때", 2: "버튼", 3: "원격 명령"}
CAL_VIA = {0: "모름", 1: "LoRa", 2: "LTE"}
# 12/17 둘째 묶음 (펌웨어 report.h 표) — 8–19 바이트:
#   종류 12 시계 맞춤 (RTC 를 망 · 서버 시각으로 고칠 때 — 2 s 넘게 어긋났거나 앞 시계가 안 맞춘 시계였을 때): 앞 Unix 초 u32 · 새 Unix 초 u32 ·
#     비트 0 = 앞 시계가 안 맞춘 시계 · 온 길(1 LoRa · 2 LTE) · FF FF. 시작 = 새 시각. 서버는 step_s 만큼 그 앞 기록 시각을 고침
#     → "clock": {"old_unix", "new_unix", "step_s", "unsynced_before", "via", "via_name"}
#   종류 13 켜짐 (켤 때마다 + 24시간마다 '주기'): 까닭(아래 4비트, 6 = 주기) + 이번 켜짐의 까닭(위 4비트) · 오류 코드 · 이어진 이상 재시작 수 ·
#     표시(비트 0 LTE 표식 남음 · 1 LTE 실패로 셈 · 2 링 못 씀 · 3 원격 갱신 시험 중 · 위 4비트 표식이 남은 채 이어서 켜진 수) · 오류 주소 u32 · 판 번호 u32
#     → "boot": {"reason", "reason_name", "boot_cause", "boot_cause_name", "periodic", "fault_code", "abnormal_streak", "lte_mark",
#                "lte_mark_counted", "ring_dead", "ota_trial", "lte_mark_run", "fault_pc", "fw_version"}
#   종류 14 LTE 연결 요약 (실패 뒤 처음 대답을 받은 연결에서 · 실패가 없어도 24시간마다): 실패 수 u16 · 이어진 실패 수 u8 ·
#     간격 단계(아래 4비트) + 표시(비트 4 주기 · 5 간격 늘리기 켠 빌드 · 6 UDP 길) · 마지막 실패 결과 · 데이터 결과 · 오류 번호 u16 · 신호 +CSQ · FF · 켜 둔 초 u16
#     → "lte": {"fails", "streak", "backoff_step", "backoff_h", "periodic", "backoff_on", "udp", "last_code", "last_code_name", "last_data",
#               "last_data_name", "last_err", "csq", "dbm", "on_s"}   (실패가 없으면 last_* 는 None)
EV_CLOCK = 12
EV_BOOT = 13
EV_LTE = 14
CLOCK_VIA = {1: "LoRa", 2: "LTE"}
BOOT_REASON = {0: "전원", 1: "리셋 핀", 2: "워치독", 3: "오류", 4: "소프트웨어", 5: "모름", 6: "주기"}
BOOT_PERIODIC = 6
LTE_BACKOFF_H = [1, 2, 4, 6]
LTE_CODE_MARK = 0xF0     # 마지막 실패 = 켤 때 LTE 표식이 남아 있었음 (LTE 를 켜는 · 쓰는 중에 재시작) — 데이터 결과 칸 = 켠 까닭


def _pa16(v: int):
    return None if v == NONE16 else v / 100.0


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
    base = {"kind": kind, "kind_name": EVENT_KINDS.get(kind, "모름"), "event_seq": eseq, "start_unix": start, "dur_s": 0,
            "end_unix": start, "std_l": None, "act_l": None, "batt_missing": None}
    if kind in (EV_SENS_MISMATCH, EV_SENS_BAD):
        h, sd, info, phase = struct.unpack(">hhBB", buf[12:18])
        sens = {"dp_hsc_pa": _pa16(h), "dp_sdp_pa": _pa16(sd), "phase": phase, "phase_name": SENS_PHASE.get(phase, "모름")}
        if kind == EV_SENS_MISMATCH:
            sens.update(used=info, used_name=SENS_USED.get(info, "모름"))
        else:
            sens.update(why=info, why_names=[n for k, n in enumerate(SENS_WHY) if info & (1 << k)])
        base.update(dur_s=dur, end_unix=start + dur, sens=sens)
        return base
    if kind == EV_ZERO:
        old, new, method, result, sdp, meas, spread, by = struct.unpack(">hhBBhhBB", buf[8:20])
        base["zero"] = {"old_pa": _pa16(old), "new_pa": _pa16(new), "method": method, "method_name": ZERO_METHOD.get(method, "모름"),
                        "result": result, "result_name": ZERO_RESULT.get(result, "모름"), "ok": result == 0,
                        "sdp_pa": _pa16(sdp), "meas_pa": _pa16(meas), "spread_pa": None if spread == 255 else spread / 10.0,
                        "by": by, "by_name": ZERO_BY.get(by, "모름")}
        return base
    if kind == EV_CAL:
        changed, field, via = struct.unpack(">HBB", buf[8:12])
        none = field == 0 or buf[12:20] == b"\xff" * 8
        old_v, new_v = struct.unpack(">ff", buf[12:20])
        base["cal"] = {"changed": changed, "changed_fields": [n for k, n in enumerate(CAL_NAMES_ALL) if changed & (1 << k)],
                       "field": field, "field_name": CAL_NAMES_ALL[field - 1] if 1 <= field <= len(CAL_NAMES_ALL) else None,
                       "via": via, "via_name": CAL_VIA.get(via, "모름"), "old": None if none else old_v, "new": None if none else new_v}
        return base
    if kind == EV_CLOCK:
        old_s, new_s, fl, via = struct.unpack(">IIBB", buf[8:18])
        base["clock"] = {"old_unix": old_s, "new_unix": new_s, "step_s": new_s - old_s, "unsynced_before": bool(fl & 1),
                         "via": via, "via_name": CLOCK_VIA.get(via, "모름")}
        return base
    if kind == EV_BOOT:
        rb, code, streak, fl, pc, fw = struct.unpack(">BBBBII", buf[8:20])
        reason, cause = rb & 0x0F, rb >> 4
        base["boot"] = {"reason": reason, "reason_name": BOOT_REASON.get(reason, "모름"), "boot_cause": cause,
                        "boot_cause_name": BOOT_REASON.get(cause, "모름") if cause != BOOT_PERIODIC else "모름",
                        "periodic": reason == BOOT_PERIODIC, "fault_code": code, "abnormal_streak": streak,
                        "lte_mark": bool(fl & 1), "lte_mark_counted": bool(fl & 2), "ring_dead": bool(fl & 4), "ota_trial": bool(fl & 8),
                        "lte_mark_run": fl >> 4, "fault_pc": pc, "fw_version": fw}
        return base
    if kind == EV_LTE:
        fails, streak, sf, code, data, err, csq, _r, on_s = struct.unpack(">HBBBBHBBH", buf[8:20])
        none = code == 0xFF
        mark = code == LTE_CODE_MARK
        base["lte"] = {"fails": fails, "streak": streak, "backoff_step": sf & 0x0F,
                       "backoff_h": LTE_BACKOFF_H[sf & 0x0F] if (sf & 0x0F) < len(LTE_BACKOFF_H) else None,
                       "periodic": bool(sf & 0x10), "backoff_on": bool(sf & 0x20), "udp": bool(sf & 0x40),
                       "last_code": None if none else code,
                       "last_code_name": None if none else "LTE 중 재시작(표식)" if mark else LTE_CODES[code] if code < len(LTE_CODES) else "모름",
                       "last_data": None if none else data,
                       "last_data_name": None if none else BOOT_REASON.get(data, "모름") if mark else LTE_DATA[data] if data < len(LTE_DATA) else "모름",
                       "last_err": None if none else err,
                       "csq": csq, "dbm": None if csq > 31 else -113 + 2 * csq, "on_s": on_s}
        return base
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
    # 모르는 종류 99 (0x63) — 받되 '모름' (12/17: 종류 9 는 이제 '차압 센서 둘 다 나쁨')
    ("0163" "0001" "00000001" "00000001" "00000001" "00000001", {"kind": 99, "kind_name": "모름", "batt_missing": None, "dur_s": 1}),
    # 12/17 두 센서 어긋남 · 순번 500 · 선 지 3600 s · HSC 40.00 Pa (4000 = 0FA0) · SDP810 30.00 (0BB8) · 작은 쪽(3) · 이어지는 중(1)
    ("0108" "01F4" "692D4F80" "00000E10" "0FA0" "0BB8" "03" "01" "FFFF",
     {"kind": 8, "kind_name": "두 차압 센서 어긋남", "event_seq": 500, "start_unix": 0x692D4F80, "dur_s": 3600,
      "end_unix": 0x692D4F80 + 3600, "std_l": None, "act_l": None, "batt_missing": None,
      "sens": {"dp_hsc_pa": 40.0, "dp_sdp_pa": 30.0, "phase": 1, "phase_name": "이어지는 중", "used": 3, "used_name": "둘 중 작은 쪽"}}),
    # 12/17 둘 다 나쁨 · 선 때(0) · 값 없음 둘 · 까닭 05 = HSC 못 읽음 + SDP810 못 읽음
    ("0109" "01F5" "692D4F80" "00000000" "8000" "8000" "05" "00" "FFFF",
     {"kind": 9, "kind_name": "차압 센서 둘 다 나쁨", "dur_s": 0, "end_unix": 0x692D4F80, "std_l": None,
      "sens": {"dp_hsc_pa": None, "dp_sdp_pa": None, "phase": 0, "phase_name": "선 때", "why": 5,
               "why_names": ["HSC 못 읽음", "SDP810 못 읽음 · 없음"]}}),
    # 12/17 영점 · 앞 없음 → 3.55 Pa (0163) · SDP810 기준(3) · 잡음(0) · SDP810 −0.20 (FFEC) · 잰 값 3.55 · 흔들림 0.4 Pa (04) · 켤 때(1)
    ("010A" "01F6" "692D4F80" "8000" "0163" "03" "00" "FFEC" "0163" "04" "01",
     {"kind": 10, "kind_name": "영점", "event_seq": 502, "dur_s": 0, "end_unix": 0x692D4F80, "std_l": None, "act_l": None,
      "zero": {"old_pa": None, "new_pa": 3.55, "method": 3, "method_name": "SDP810 기준", "result": 0, "result_name": "잡음", "ok": True,
               "sdp_pa": -0.2, "meas_pa": 3.55, "spread_pa": 0.4, "by": 1, "by_name": "켤 때"}}),
    # 12/17 영점 거절 · 원격(4) · 흐름 있음(2) · 영점 그대로 −1.00 (FF9C) · SDP810 12.50 (04E2) · 잰 값 없음 · 흔들림 없음(FF) · 원격(3)
    ("010A" "01F7" "692D4F80" "FF9C" "FF9C" "04" "02" "04E2" "8000" "FF" "03",
     {"kind": 10,
      "zero": {"old_pa": -1.0, "new_pa": -1.0, "method": 4, "method_name": "원격 명령(SDP810 기준)", "result": 2, "result_name": "흐름 있음",
               "ok": False, "sdp_pa": 12.5, "meas_pa": None, "spread_pa": None, "by": 3, "by_name": "원격 명령"}}),
    # 12/17 교정값 바뀜 · 바뀐 칸 0801 (칸 1 · 12) · 가장 낮은 칸 1 · LTE(2) · 0.5 (3F000000) → 1.0 (3F800000)
    ("010B" "01F8" "692D4F80" "0801" "01" "02" "3F000000" "3F800000",
     {"kind": 11, "kind_name": "교정값 바뀜", "dur_s": 0, "std_l": None,
      "cal": {"changed": 0x0801, "changed_fields": ["c_re_a", "q_start_m3h"], "field": 1, "field_name": "c_re_a", "via": 2,
              "via_name": "LTE", "old": 0.5, "new": 1.0}}),
    # 12/17 교정값 같은 값 · 바뀐 칸 없음 · LoRa(1) · 값 칸 FF × 8
    ("010B" "01F9" "692D4F80" "0000" "00" "01" "FFFFFFFF" "FFFFFFFF",
     {"kind": 11, "cal": {"changed": 0, "changed_fields": [], "field": 0, "field_name": None, "via": 1, "via_name": "LoRa",
                          "old": None, "new": None}}),
    # 12/17 시계 맞춤 · 순번 510 · 앞 2000-01-01 00:05:00 (386D44AC = 946685100) → 새 692D4F80 · 안 맞춘 시계였음(01) · LTE(02)
    ("010C" "01FE" "692D4F80" "386D44AC" "692D4F80" "01" "02" "FFFF",
     {"kind": 12, "kind_name": "시계 맞춤", "event_seq": 510, "start_unix": 0x692D4F80, "dur_s": 0, "end_unix": 0x692D4F80,
      "std_l": None, "act_l": None, "batt_missing": None,
      "clock": {"old_unix": 946685100, "new_unix": 0x692D4F80, "step_s": 0x692D4F80 - 946685100, "unsynced_before": True,
                "via": 2, "via_name": "LTE"}}),
    # 12/17 시계 맞춤 · 37 s 뒤로 (앞 692D4FA5 → 새 692D4F80) · 맞춘 시계였음(00) · LoRa(01)
    ("010C" "01FF" "692D4F80" "692D4FA5" "692D4F80" "00" "01" "FFFF",
     {"kind": 12, "clock": {"old_unix": 0x692D4FA5, "new_unix": 0x692D4F80, "step_s": -37, "unsynced_before": False, "via": 1,
                            "via_name": "LoRa"}}),
    # 12/17 켜짐 · 순번 512 · 까닭 워치독(2, 켠 까닭도 2 → 22) · 오류 코드 0 · 이어서 2번 · 표시 13 (표식 남음 + 실패로 셈, 이어서 1번) ·
    #   오류 주소 0 · 판 6941F2A0
    ("010D" "0200" "692D4F80" "22" "00" "02" "13" "00000000" "6941F2A0",
     {"kind": 13, "kind_name": "켜짐", "event_seq": 512, "dur_s": 0, "end_unix": 0x692D4F80, "std_l": None, "act_l": None,
      "boot": {"reason": 2, "reason_name": "워치독", "boot_cause": 2, "boot_cause_name": "워치독", "periodic": False, "fault_code": 0,
               "abnormal_streak": 2, "lte_mark": True, "lte_mark_counted": True, "ring_dead": False, "ota_trial": False,
               "lte_mark_run": 1, "fault_pc": 0, "fw_version": 0x6941F2A0}}),
    # 12/17 켜짐 · 주기(6) · 켠 까닭은 오류(3 → 36) · 코드 2(HardFault) · 이어서 1번 · 표시 04 (링 못 씀) · 주소 0800C1A4 · 판 6941F2A0
    ("010D" "0201" "692D4F80" "36" "02" "01" "04" "0800C1A4" "6941F2A0",
     {"kind": 13,
      "boot": {"reason": 6, "reason_name": "주기", "boot_cause": 3, "boot_cause_name": "오류", "periodic": True, "fault_code": 2,
               "abnormal_streak": 1, "lte_mark": False, "lte_mark_counted": False, "ring_dead": True, "ota_trial": False,
               "lte_mark_run": 0, "fault_pc": 0x0800C1A4, "fw_version": 0x6941F2A0}}),
    # 12/17 LTE 연결 요약 · 순번 514 · 실패 5 · 이어서 5 · 단계 3(6 h) + 간격 늘리기 켬(20) + UDP(40) = 63 ·
    #   마지막 실패: 결과 0(망 등록됨) · 데이터 9(연결 끊김) · 오류 3 · 신호 17 (−79 dBm) · FF · 켜 둔 1140 s (0474)
    ("010E" "0202" "692D4F80" "0005" "05" "63" "00" "09" "0003" "11" "FF" "0474",
     {"kind": 14, "kind_name": "LTE 연결 요약", "event_seq": 514, "dur_s": 0, "end_unix": 0x692D4F80, "std_l": None, "act_l": None,
      "lte": {"fails": 5, "streak": 5, "backoff_step": 3, "backoff_h": 6, "periodic": False, "backoff_on": True, "udp": True,
              "last_code": 0, "last_code_name": "망 등록됨", "last_data": 9, "last_data_name": "연결 끊김", "last_err": 3,
              "csq": 17, "dbm": -79, "on_s": 1140}}),
    # 12/17 LTE 연결 요약 · 주기(10) + UDP(40) = 50 · 실패 없음 (FF FF FFFF) · 신호 모름(99 = 63) · 켜 둔 2880 s (0B40)
    ("010E" "0203" "692D4F80" "0000" "00" "50" "FF" "FF" "FFFF" "63" "FF" "0B40",
     {"kind": 14,
      "lte": {"fails": 0, "streak": 0, "backoff_step": 0, "backoff_h": 1, "periodic": True, "backoff_on": False, "udp": True,
              "last_code": None, "last_code_name": None, "last_data": None, "last_data_name": None, "last_err": None,
              "csq": 99, "dbm": None, "on_s": 2880}}),
    # 12/17 LTE 연결 요약 · 실패 1 · 이어서 2 · 단계 1(2 h) + 간격 늘리기(20) = 21 · 마지막 실패 = 표식(F0) · 켠 까닭 전원(00) · 오류 0 · 신호 22 · 95 s
    ("010E" "0204" "692D4F80" "0001" "02" "21" "F0" "00" "0000" "16" "FF" "005F",
     {"kind": 14,
      "lte": {"fails": 1, "streak": 2, "backoff_step": 1, "backoff_h": 2, "periodic": False, "backoff_on": True, "udp": False,
              "last_code": 0xF0, "last_code_name": "LTE 중 재시작(표식)", "last_data": 0, "last_data_name": "전원", "last_err": 0,
              "csq": 22, "dbm": -69, "on_s": 95}}),
]
EVENT_BAD = [
    "0101" "0102" "692D4F80" "0000012C" "00000BB8" "000C1C",        # 19 B
    "0101" "0102" "692D4F80" "0000012C" "00000BB8" "00000C1C00",    # 21 B
    "0201" "0102" "692D4F80" "0000012C" "00000BB8" "00000C1C",      # 형식 2
    "",
]


def _same(g, v) -> bool:
    """값 맞대기: 없음 · 실수(1e-6 안) · 묶음(열쇠마다) · 그 밖(같음)"""
    if v is None:
        return g is None
    if isinstance(v, dict):
        return isinstance(g, dict) and set(g) == set(v) and all(_same(g[k], x) for k, x in v.items())
    if isinstance(v, float):
        return g is not None and abs(g - v) < 1e-6
    return g == v


def selftest_event() -> int:
    bad = n = 0
    for hexs, want in EVENT_VECTORS:
        got = decode_event(bytes.fromhex(hexs))
        for k, v in want.items():
            n += 1
            ok = _same(got.get(k), v)
            if not ok:
                bad += 1
                print(f"  FAIL 이벤트 {k}: {got.get(k)} / 표 {v}  ({hexs})")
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


# 포트 4 교정값 보고 — 표(app.h APP_CAL_LEN)를 보고 손으로 만든 16진 (12/17: 옛 형식 1 도 그대로 풀리는지 · 형식 2)
_CAL8 = "3F733333" "C3160000" "44E10000" "40833333" "41800000" "4152E148" "435C0000" "41D9D2F2"   # 0.95 · −150 · 1800 · 4.1 · 16 · 13.18 · 220 · 27.228
_CAL8_WANT = {"c_re_a": 0.95, "c_re_b": -150.0, "c_re_min": 1800.0, "throat_mm": 4.1, "inlet_mm": 16.0, "visc_upas": 13.18,
              "visc_s_k": 220.0, "molar_gmol": 27.228}
CAL_VECTORS = [
    # 형식 1 (34 B): 넣은 칸 09 = 칸 1 · 4
    ("01" "09" + _CAL8,
     dict(_CAL8_WANT, format=1, has=0x09, set_fields=["c_re_a", "throat_mm"], sdp_c_re_a=None, sdp_c_re_b=None, sdp_c_re_min=None,
          q_start_m3h=None, flow_src=None, zero_mode=None, zero_pa=None, zero_src=None)),
    # 형식 2 (51 B): 넣은 칸 3009 = 칸 1 · 4 · 13 · 14 · SDP810 a 0.93671 · b −134.55 · Re 1774 (06EE) · 문턱 0.2 (07D0) ·
    #   32 = 센서 2 + 영점 출처 3 · 영점 방식 0D · 영점 3.55 Pa (0163)
    ("02" "3009" + _CAL8 + "3F6FCC3A" "C3068CCD" "06EE" "07D0" "32" "0D" "0163",
     dict(_CAL8_WANT, format=2, has=0x3009, set_fields=["c_re_a", "throat_mm", "flow_src", "zero_mode"], sdp_c_re_a=0.93671,
          sdp_c_re_b=-134.55, sdp_c_re_min=1774.0, q_start_m3h=0.2, flow_src=2, flow_src_name="SDP810 만", zero_mode=13,
          zero_mode_on=["boot", "button", "remote"], zero_pa=3.55, zero_src=3, zero_src_name="SDP810 기준")),
    # 형식 2: 넣은 칸 없음 · 기본값 · 영점 없음 (8000) · 출처 0 · 영점 방식 0F
    ("02" "0000" + _CAL8 + "3F6FCC3A" "C3068CCD" "06EE" "0000" "00" "0F" "8000",
     {"format": 2, "has": 0, "set_fields": [], "q_start_m3h": 0.0, "flow_src": 0, "flow_src_name": "두 센서 평균", "zero_mode": 15,
      "zero_mode_on": ["boot", "track", "button", "remote"], "zero_pa": None, "zero_src": 0, "zero_src_name": "없음"}),
]
CAL_BAD = [
    "02" "09" + _CAL8,                                                          # 34 B 인데 형식 2
    "01" "3009" + _CAL8 + "3F6FCC3A" "C3068CCD" "06EE" "07D0" "32" "0D" "0163",   # 51 B 인데 형식 1
    "02" "3009" + _CAL8 + "3F6FCC3A" "C3068CCD" "06EE" "07D0" "32" "0D" "01",     # 50 B
    "",
]


def selftest_cal() -> int:
    bad = n = 0
    for hexs, want in CAL_VECTORS:
        got = decode_cal(bytes.fromhex(hexs))
        for k, v in want.items():
            n += 1
            ok = _same(got.get(k), v) if not isinstance(v, float) else got.get(k) is not None and abs(got[k] - v) <= 1e-6 * max(1.0, abs(v))
            if not ok:
                bad += 1
                print(f"  FAIL 교정값 {k}: {got.get(k)} / 표 {v}  ({hexs[:12]}…)")
    for hexs in CAL_BAD:
        n += 1
        try:
            decode_cal(bytes.fromhex(hexs))
            bad += 1
            print(f"  FAIL 교정값 거부 안 함 ({hexs[:12] or '빈 것'}…)")
        except ValueError:
            pass
    print(f"  교정값 보고 풀기 대조(형식 1 · 2): {n - bad} / {n} 통과")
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
            # 12/17 형식 2: 16진|넣은 칸|칸 01–0E 값 14개|지금 영점(없으면 nan)|영점 출처
            hexs, has, *vals = line[2:].split("|")
            got = decode_cal(bytes.fromhex(hexs))
            n += 1
            if got["has"] != int(has) or got["format"] != 2:
                bad += 1
                print(f"  FAIL 교정값 넣은 칸 · 형식: 파이썬 {got['has']} · {got['format']} / C {has} · 2")
            tol = {"sdp_c_re_min": 0.5, "q_start_m3h": 0.00005}          # 정수 · 0.0001 눈금으로 보냄
            for k, v in zip(CAL_NAMES_ALL, map(float, vals[:len(CAL_NAMES_ALL)])):
                n += 1
                if abs(got[k] - v) > tol.get(k, 1e-6 * max(1.0, abs(v))):     # float32 로 보냄
                    bad += 1
                    print(f"  FAIL 교정값 {k}: 파이썬 {got[k]} / C {v}  ({hexs})")
            zero, zsrc = float(vals[len(CAL_NAMES_ALL)]), int(vals[len(CAL_NAMES_ALL) + 1])
            n += 2
            if not (got["zero_pa"] is None if zero != zero else got["zero_pa"] is not None and abs(got["zero_pa"] - zero) <= 0.005 + 1e-9):
                bad += 1
                print(f"  FAIL 교정값 영점: 파이썬 {got['zero_pa']} / C {zero}  ({hexs})")
            if got["zero_src"] != zsrc:
                bad += 1
                print(f"  FAIL 교정값 영점 출처: 파이썬 {got['zero_src']} / C {zsrc}  ({hexs})")
            continue
        if line[:2] in ("S:", "Z:", "L:"):     # 12/17 이벤트 기록 종류 8–11 (test_report.c): 값은 C 에 넣은 그대로, 없음 = nan
            hexs, *vals = line[2:].split("|")
            got = decode_event(bytes.fromhex(hexs))
            f = [float(v) for v in vals]
            opt = lambda v, lim=327.67: None if v != v else max(-lim, min(lim, v))     # nan → 없음 · ±327.67 Pa 로 잘림
            if line[0] == "S":      # 종류|순번|시작|길이|HSC|SDP810|쓰는 센서 · 까닭|단계
                want = [("kind", f[0]), ("event_seq", f[1]), ("start_unix", f[2]), ("dur_s", f[3]), ("end_unix", f[2] + f[3])]
                sub, key = got["sens"], "used" if f[0] == 8 else "why"
                wsub = [("dp_hsc_pa", opt(f[4])), ("dp_sdp_pa", opt(f[5])), (key, f[6]), ("phase", f[7])]
            elif line[0] == "Z":    # 순번|시각|앞|지금|방법|결과|SDP810|잰 값|흔들림|누가
                want = [("kind", 10), ("event_seq", f[0]), ("start_unix", f[1]), ("dur_s", 0)]
                sub = got["zero"]
                wsub = [("old_pa", opt(f[2])), ("new_pa", opt(f[3])), ("method", f[4]), ("result", f[5]), ("sdp_pa", opt(f[6])),
                        ("meas_pa", opt(f[7])), ("spread_pa", opt(f[8], 25.4)), ("by", f[9])]
            else:                   # 순번|시각|바뀐 칸|칸|온 길|앞 값|새 값
                want = [("kind", 11), ("event_seq", f[0]), ("start_unix", f[1]), ("dur_s", 0)]
                sub = got["cal"]
                wsub = [("changed", f[2]), ("field", f[3]), ("via", f[4]), ("old", opt(f[5], 1e30)), ("new", opt(f[6], 1e30))]
            for (k, v), src in [(x, got) for x in want] + [(x, sub) for x in wsub]:
                n += 1
                g = src[k]
                tolv = 0.05 + 1e-9 if k == "spread_pa" else 0.005 + 1e-9 if k.endswith("_pa") else 1e-6
                if not (g is None if v is None else g is not None and abs(g - v) <= tolv):
                    bad += 1
                    print(f"  FAIL 이벤트 {line[0]} {k}: 파이썬 {g} / C {v}  ({hexs})")
            continue
        if line[:2] in ("T:", "B:", "N:"):     # 12/17 이벤트 기록 종류 12–14 (test_report.c): 정수 값은 C 에 넣은 그대로
            hexs, *vals = line[2:].split("|")
            got = decode_event(bytes.fromhex(hexs))
            f = [int(v) for v in vals]
            if line[0] == "T":      # 순번|앞|새|안 맞춘 시계|온 길
                want = [("kind", 12), ("event_seq", f[0]), ("start_unix", f[2]), ("dur_s", 0)]
                sub = got["clock"]
                wsub = [("old_unix", f[1]), ("new_unix", f[2]), ("step_s", f[2] - f[1]), ("unsynced_before", bool(f[3])), ("via", f[4])]
            elif line[0] == "B":    # 순번|시각|까닭|켠 까닭|코드|이어진 수|표시 비트|표식 이어진 수|주소|판
                want = [("kind", 13), ("event_seq", f[0]), ("start_unix", f[1]), ("dur_s", 0)]
                sub = got["boot"]
                wsub = [("reason", f[2]), ("boot_cause", f[3]), ("periodic", f[2] == 6), ("fault_code", f[4]), ("abnormal_streak", min(f[5], 255)),
                        ("lte_mark", bool(f[6] & 1)), ("lte_mark_counted", bool(f[6] & 2)), ("ring_dead", bool(f[6] & 4)),
                        ("ota_trial", bool(f[6] & 8)), ("lte_mark_run", min(f[7], 15)), ("fault_pc", f[8]), ("fw_version", f[9])]
            else:                   # 순번|시각|실패|이어진 실패|단계|표시|결과|데이터|오류|신호|켜 둔 초
                want = [("kind", 14), ("event_seq", f[0]), ("start_unix", f[1]), ("dur_s", 0)]
                sub = got["lte"]
                none = f[6] == 0xFF
                wsub = [("fails", min(f[2], 65535)), ("streak", min(f[3], 255)), ("backoff_step", f[4]), ("periodic", bool(f[5] & 0x10)),
                        ("backoff_on", bool(f[5] & 0x20)), ("udp", bool(f[5] & 0x40)), ("last_code", None if none else f[6]),
                        ("last_data", None if none else f[7]), ("last_err", None if none else f[8]), ("csq", f[9]),
                        ("on_s", min(f[10], 65535))]
            for (k, v), src in [(x, got) for x in want] + [(x, sub) for x in wsub]:
                n += 1
                if src[k] != v:
                    bad += 1
                    print(f"  FAIL 이벤트 {line[0]} {k}: 파이썬 {src[k]} / C {v}  ({hexs})")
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
    if len(sys.argv) == 2 and sys.argv[1] == "--cal-selftest":
        sys.exit(selftest_cal())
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
