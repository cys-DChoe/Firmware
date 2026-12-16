"""SUM 수집기(sum_bridge.py)를 Claude 아티팩트 'SUM 모니터'로 넘기는 MCP 서버.

길: SUM ─블루투스→ 수집기(launchd, 127.0.0.1:8093) ─HTTP→ 이 서버(get_sum · sum_cmd) ─→ 페이지
이 서버는 블루투스를 직접 안 씀 (Claude 앱이 띄운 프로그램은 맥 블루투스 권한이 없음). 수집기가 안 돌면 bridge.ok = false.

Claude 데스크톱 앱 claude_desktop_config.json 의 mcpServers 에 'sum-ble' 로 등록. 고치면 앱을 완전히 껐다 켜야 함.
환경변수: SUM_PORT (기본 8093)
"""

import json
import os
import urllib.error
import urllib.parse
import urllib.request

from mcp.server.fastmcp import FastMCP
from mcp.types import ToolAnnotations

BASE = f"http://127.0.0.1:{int(os.environ.get('SUM_PORT', '8093'))}"
OPS = ("beep", "set_time", "ack", "stop", "speedtest", "connect", "disconnect", "mark")

mcp = FastMCP("sum-ble")


def _http(path, body=None, timeout=8):
    data = None if body is None else json.dumps(body).encode()
    req = urllib.request.Request(BASE + path, data=data, headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return json.loads(r.read().decode())
    except (urllib.error.URLError, OSError, ValueError) as e:
        return {"bridge": {"ok": False, "error": f"수집기에 닿지 않음 ({getattr(e, 'reason', e)})"}}


@mcp.tool(annotations=ToolAnnotations(readOnlyHint=True))
def get_sum(since_seq: int = -1, since_event: int = 0, limit: int = 400, before_seq: int = -1) -> dict:
    """SUM 기기 상태와 기록. since_seq 보다 큰 번호의 기록을 최근 limit 건(최대 2000)까지, since_event 보다 뒤의 사건을 돌려줌.
    before_seq ≥ 0 이면 그 번호보다 앞의 기록 limit 건(지난 기록 더 보기).
    bridge = {ok}: 맥 수집기가 도는지. dev = {conn(scanning · connecting · connected · paused), name, rssi, mtu, status{펌웨어 ·
    기기 번호 · log_id · 기기 시각 · 가장 오래된/다음/확인 번호 · 전지 mV · 시각 미확정}, status_ms, saved, missing, fetch, speed, file}.
    recs = [[seq, t_ms(추정 못 하면 null), time_s, tc_raw(0.1 °C, 32767 = 실패), board_c, st(상태 바이트)]…], events = [{id, ms, kind, msg}]."""
    q = {"since_seq": int(since_seq), "since_event": max(0, int(since_event)), "limit": max(1, min(int(limit), 2000))}
    if before_seq >= 0:
        q["before_seq"] = int(before_seq)
    return _http("/state?" + urllib.parse.urlencode(q))


@mcp.tool(annotations=ToolAnnotations(readOnlyHint=True))
def get_sum_days() -> dict:
    """맥에 날짜(한국 시각)별로 저장된 SUM 기록 요약. days = [{date(YYYY-MM-DD 또는 '시각모름'), n(건수), first_ms, last_ms,
    tc_max, tc_min(열전대 °C)}] 새 날짜부터. 저장 폴더 = <dir>/<날짜>/<기기>_<log_id>.csv"""
    return _http("/days")


@mcp.tool(annotations=ToolAnnotations(readOnlyHint=True))
def get_sum_day(date: str, after_seq: int = -1, limit: int = 3000) -> dict:
    """그날(한국 시각) 기록을 번호 순으로 limit 건(최대 5000)씩. after_seq 다음 번호부터, more = 더 있음, next_after = 다음 부를 after_seq.
    recs = [[seq, t_ms, time_s, tc_raw(0.1 °C, 32767 = 실패), board_c, st]…], events = 그날 사건(첫 장에만)."""
    return _http("/day?" + urllib.parse.urlencode({"date": str(date)[:10], "after_seq": int(after_seq), "limit": max(1, min(int(limit), 5000))}), timeout=20)


@mcp.tool()
def sum_cmd(op: str, value: int = 0, text: str = "") -> dict:
    """SUM 에 명령. op: beep(부저 value 번) · set_time(맥 시각으로 맞춤) · ack(확인: value = 받은 다음 번호, 0 이면 받아 둔 데까지) ·
    stop(보내기 멈춤) · speedtest(전부 다시 받아 속도 재기, 저장 안 함) · connect / disconnect(수집기의 블루투스 연결 켬/끔) ·
    mark(text 를 사건 기록에 표시로 남김 — 기기에는 안 감). 돌려줌: {ok, error?, …}"""
    if op not in OPS:
        return {"ok": False, "error": f"op 는 {' · '.join(OPS)} 중 하나"}
    r = _http("/cmd", {"op": op, "value": int(value), "text": str(text)[:80]}, timeout=130 if op == "speedtest" else 20)
    if "bridge" in r and not r["bridge"].get("ok", True):
        return {"ok": False, "error": r["bridge"]["error"]}
    return r


if __name__ == "__main__":
    mcp.run()
