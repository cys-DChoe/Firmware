"""sum.tpl.html → sum.html (아티팩트 'SUM 모니터'로 올리는 파일).

글꼴(Pretendard GOV, 쓰인 글자만) · 샘튼 로고를 가스 계량기 페이지와 같은 방식으로 넣음 — bench/claude-page/web/build_page.py 의 함수를 그대로 씀.
실행:  ~/bench/pagebuild-venv/bin/python sum/web/build_page.py
"""
import importlib.util
import os

HERE = os.path.dirname(os.path.abspath(__file__))
BENCH = os.path.join(HERE, "..", "..", "bench", "claude-page", "web", "build_page.py")
TPL, OUT = os.path.join(HERE, "sum.tpl.html"), os.path.join(HERE, "sum.html")
EXTRA = [os.path.join(HERE, "..", "bridge", n) for n in ("sum_bridge.py", "sum_mcp.py")]   # 수집기가 보내는 사건 문구의 글자


VIEW = os.path.join(HERE, "sum_view.html")
SHIM = """<script>
/* 읽기 전용 판 — Claude 밖의 일반 웹 페이지. 수집기의 읽기 전용 창구(같은 주소 아래)만 부름 */
(() => {
  window.SUM_READONLY = true;
  const get = async (path, q) => { const u = new URLSearchParams(); for (const k in q || {}) u.set(k, q[k]); const r = await fetch(path + "?" + u, { cache: "no-store" }); if (!r.ok) throw { code: "upstream_error", message: "수집기 응답 " + r.status }; return { payload: await r.json() }; };
  const mcp = { callTool: async (s, t, i) => {
    if (t === "get_sum") return get("state", i);
    if (t === "get_sum_days") return get("days", {});
    if (t === "get_sum_day") return get("day", i);
    throw { code: "blocked_by_policy", message: "읽기 전용 화면" };
  } };
  const downloads = { save: async (o) => { const a = document.createElement("a"); a.href = URL.createObjectURL(new Blob(["\ufeff" + o.data], { type: "text/csv" })); a.download = o.filename; document.body.append(a); a.click(); a.remove(); setTimeout(() => URL.revokeObjectURL(a.href), 5000); } };
  window.claude = { use: async (n) => (n === "mcp" ? mcp : n === "user" ? { isOwner: async () => true } : n === "downloads" ? downloads : null) };
})();
</script>"""


def main():
    spec = importlib.util.spec_from_file_location("bench_build", BENCH)
    bb = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(bb)
    tpl = open(TPL, encoding="utf-8").read()
    text = tpl + "".join(open(p, encoding="utf-8").read() for p in EXTRA)
    mark, word = bb.logo_paths()
    b64, size, n = bb.font_b64(text)
    html = tpl.replace("__FONT__", b64).replace("__MARK__", mark).replace("__WORD__", word)
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write(html)
    # 밖에서 보는 읽기 전용 판: 가짜 window.claude 가 같은 주소 아래 state · days · day 를 부름 (수집기 8094 창구가 내줌)
    main_tag = "<script>\n(() => {"
    assert html.count(main_tag) == 1
    with open(VIEW, "w", encoding="utf-8", newline="\n") as f:
        f.write(html.replace(main_tag, SHIM + "\n" + main_tag))
    print(f"글자 {n}개, 글꼴 {size / 1024:.0f} KB, 페이지 {len(html.encode('utf-8')) / 1024:.0f} KB → {OUT}")


if __name__ == "__main__":
    main()
