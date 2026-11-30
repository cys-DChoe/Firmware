/* 브레드보드(NUCLEO-H563ZI 벤치) 탭 — 옛 벤투리 벤치 모니터 그대로. P = 이 탭 요소 id 앞에 붙는 글자 */
function bbApp(P) {
  const SERVER = "host:nucleo-h563zi-breadboard";
  const TOOL = "get_sensors";
  const HIST_TOOL = "get_history";
  const MIN_GAP_MS = 1000;
  const HIST_ROWS = 120, SERIES_MAX = 3600, FIRST_FETCH = 1800, PUB_SERIES = 200, PUB_RECENT = 30;
  let liveGapMs = MIN_GAP_MS;
  const TIMING_RE = /\[period\s+(\d+)\s+ms,\s+read\s+(\d+)\s+us\]/;
  const $ = (id) => document.getElementById(P + id);
  const gapLabel = () => "실시간 " + (liveGapMs % 1000 === 0 ? liveGapMs / 1000 : (liveGapMs / 1000).toFixed(1)) + "초";

  /* 채널 일곱 개: 압력 센서 셋, 그 차압으로 구한 유량 둘, 밀도 계산에 쓰는 대기압(BME280) · 가스 온도(DS18B20).
     f = 그 센서 줄에서 읽을 값(기본 pa), env = 1초마다 읽는 환경 센서, group = 천 단위 쉼표 */
  const CH = {
    abp2: { title: "ABP2 정압", name: "ABP2", kind: "정압", eyebrow: "ABP2 · 정압 · I2C4 0x28 · 0–6000 Pa", src: "abp2", unit: "Pa", d: 1, minSpan: 1 },
    hsc: { title: "HSC 차압", name: "HSC", kind: "차압", eyebrow: "HSC · 차압 · I2C1 0x28 · 벤투리 B/C 탭", src: "hsc", unit: "Pa", d: 2, minSpan: 1 },
    sdp: { title: "SDP810 차압", name: "SDP810", kind: "차압", eyebrow: "SDP810 · 차압 · I2C1 0x25 · ±500 Pa", src: "sdp", unit: "Pa", d: 2, minSpan: 1 },
    fhsc: { title: "유량 · HSC", name: "유량 · HSC", kind: "벤투리", eyebrow: "유량 · HSC 차압으로 계산 · 공기", src: "hsc", unit: "m³/h", d: 3, flow: true, minSpan: 0.02 },
    fsdp: { title: "유량 · SDP810", name: "유량 · SDP810", kind: "벤투리", eyebrow: "유량 · SDP810 차압으로 계산 · 공기", src: "sdp", unit: "m³/h", d: 3, flow: true, minSpan: 0.02 },
    patm: { title: "BME280 대기압", name: "BME280", kind: "대기압", eyebrow: "BME280 · 대기압 · I2C4 0x76 · 1초마다 읽음", src: "bme", f: "pa", unit: "Pa", d: 0, env: true, group: true, minSpan: 20 },
    tgas: { title: "DS18B20 가스 온도", name: "DS18B20", kind: "가스 온도", eyebrow: "DS18B20 · 가스 온도 · 1-Wire D2 (PG14) · 1초마다 읽음", src: "ds", f: "c", unit: "°C", d: 2, env: true, minSpan: 0.5 },
  };
  const KEYS = Object.keys(CH);
  const emptySeries = () => Object.fromEntries(KEYS.map((k) => [k, []]));

  let savedSel = "hsc";
  try { const v = localStorage.getItem("bench.sel"); if (v && CH[v]) savedSel = v; } catch (e) { /* 저장소 없음 */ }

  const state = { mcp: null, last: null, seenSeq: null, busy: false, live: true, timer: null, hist: [], series: emptySeries(), unsub: null, denied: false,
    db: null, feeding: false, viewer: false, shared: null, sharedSeen: false, canWrite: true, pubBusy: false, lastPub: 0, pubGap: 5000, pubQueue: [], lastPubOk: 0,
    mode: "history", histOk: false, lastId: 0, viewLastT: 0, totals: null, logger: null, firstFetch: FIRST_FETCH,
    sel: savedSel, view: { follow: true, span: 60000 }, hover: null, drag: null, geo: null, bgeo: null };
  const SHARED_DOC = "live/latest";
  const VIEWER_CODES = ["server_not_connected", "not_granted", "capability_disabled", "capability_removed", "blocked_by_policy"];

  const z2 = (v, n = 2) => String(v).padStart(n, "0");
  const fmtTime = (ms) => new Date(ms).toLocaleTimeString("ko-KR", { hour12: false });
  const fmtClock = (ms) => { const d = new Date(ms); return z2(d.getHours()) + ":" + z2(d.getMinutes()) + ":" + z2(d.getSeconds()); };
  const fmtMs = (ms) => fmtClock(ms) + "." + z2(new Date(ms).getMilliseconds(), 3);
  const num = (v, d) => (typeof v === "number" ? v.toFixed(d) : "—");
  const fx = (v, d, u) => (typeof v === "number" && isFinite(v) ? v.toFixed(d) + (u ? " " + u : "") : "—");
  const sgn = (v, d, u) => { if (typeof v !== "number" || !isFinite(v)) return "—"; const r = Number(v.toFixed(d)); return (r > 0 ? "+" : r < 0 ? "−" : "") + Math.abs(r).toFixed(d) + (u ? " " + u : ""); };
  const dur = (ms) => { const s = ms / 1000; return s < 90 ? s.toFixed(s < 10 ? 1 : 0) + "초" : (s / 60).toFixed(1) + "분"; };

  function setConn(s, label) { $("conn").dataset.state = s; $("conn").textContent = label; }

  function applyTiming(p) {
    let period = typeof p.period_ms === "number" ? p.period_ms : null;
    let readUs = typeof p.read_us === "number" ? p.read_us : null;
    if (period === null && typeof p.raw === "string") {
      const m = TIMING_RE.exec(p.raw);
      if (m) { period = Number(m[1]); readUs = Number(m[2]); }
    }
    if (period === null) { $("timing").textContent = "보드 측정 주기 —"; return; }
    /* 기록 방식은 서버가 줄을 다 쌓아 두니 1초마다 받아 오면 됨. 예전 방식은 측정 주기보다 자주 읽을 필요 없음 */
    liveGapMs = state.mode === "history" ? MIN_GAP_MS : Math.max(MIN_GAP_MS, period);
    let txt = "보드 측정 주기 " + period.toLocaleString("en-US") + " ms";
    if (readUs !== null) txt += " · 한 번 읽는 데 " + (readUs / 1000).toFixed(1) + " ms (" + (readUs / 10 / period).toFixed(1) + "% 가동)";
    txt += " · 화면 갱신 " + (liveGapMs / 1000) + "초";
    $("timing").textContent = txt;
    state.period = period; state.readUs = readUs;
    if (state.live) $("live").textContent = gapLabel();
  }

  /* 한 줄(r)에서 채널 값 하나 */
  function chVal(k, r) {
    if (!r) return null;
    const c = CH[k];
    if (c.flow) { const q = r.flow && r.flow[c.src]; return q && typeof q.m3h === "number" ? q.m3h : null; }
    const s = r[c.src], f = c.f || "pa";
    return s && typeof s[f] === "number" ? s[f] : null;
  }
  /* 채널 값 글자. 대기압처럼 큰 수는 천 단위 쉼표 */
  function chFmt(c, v, d) {
    if (typeof v !== "number" || !isFinite(v)) return "—";
    const n = d === undefined ? c.d : d;
    return c.group ? v.toLocaleString("en-US", { minimumFractionDigits: n, maximumFractionDigits: n }) : v.toFixed(n);
  }
  function chState(k) {
    const p = state.last, c = CH[k];
    if (!p) return { tone: "", text: "기다리는 중" };
    if (c.flow) {
      const fl = p.flow, q = fl && fl[c.src];
      if (!fl) return { tone: "warn", text: "서버 계산 없음" };
      if (!q || q.m3h === null) return { tone: "warn", text: "값 없음" };
      return q.m3h > 0 ? { tone: "ok", text: "흐름 있음" } : { tone: "", text: "흐름 없음" };
    }
    const s = p[c.src];
    if (!s) return { tone: "bad", text: "안 읽음" };
    return { tone: s.ok ? "ok" : "bad", text: String(s.state) };
  }

  /* ---- 그리기 도구 ---- */
  function tokens() {
    const s = getComputedStyle(document.documentElement), g = (n) => s.getPropertyValue(n).trim();
    return { bg: g("--bg"), panel: g("--panel"), panel2: g("--panel-2"), line: g("--line"), fg: g("--fg"), muted: g("--muted"), accent: g("--accent"), ink: g("--accent-ink"), sans: g("--sans") };
  }
  function hexA(hex, a) {
    const m = /^#([0-9a-f]{6})$/i.exec(hex);
    if (!m) return hex;
    const n = parseInt(m[1], 16);
    return "rgba(" + ((n >> 16) & 255) + "," + ((n >> 8) & 255) + "," + (n & 255) + "," + a + ")";
  }
  function setupCanvas(cv) {
    const dpr = window.devicePixelRatio || 1, w = cv.clientWidth, h = cv.clientHeight;
    const W = Math.max(1, Math.round(w * dpr)), H = Math.max(1, Math.round(h * dpr));
    if (cv.width !== W || cv.height !== H) { cv.width = W; cv.height = H; }
    const g = cv.getContext("2d");
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, w, h);
    return { g, w, h };
  }
  function lowerBound(pts, t) { let a = 0, b = pts.length; while (a < b) { const m = (a + b) >> 1; if (pts[m].t < t) a = m + 1; else b = m; } return a; }
  function upperBound(pts, t) { let a = 0, b = pts.length; while (a < b) { const m = (a + b) >> 1; if (pts[m].t <= t) a = m + 1; else b = m; } return a; }
  function niceStep(range, count) {
    const raw = range / Math.max(1, count), p = Math.pow(10, Math.floor(Math.log10(raw))), m = raw / p;
    return (m < 1.5 ? 1 : m < 3 ? 2 : m < 7 ? 5 : 10) * p;
  }
  /* 화면 폭보다 점이 많으면 한 픽셀 칸마다 최저 · 최고만 남김 (뾰족한 값이 사라지지 않게) */
  function decimate(pts, X, Y, width) {
    const out = [];
    if (pts.length <= width * 2) { for (const p of pts) out.push([X(p.t), Y(p.v)]); return out; }
    let col = null, mn = 0, mx = 0, mnT = 0, mxT = 0;
    const flush = () => { if (col === null) return; if (mnT <= mxT) out.push([col, Y(mn)], [col, Y(mx)]); else out.push([col, Y(mx)], [col, Y(mn)]); };
    for (const p of pts) {
      const c = Math.round(X(p.t));
      if (c !== col) { flush(); col = c; mn = mx = p.v; mnT = mxT = p.t; }
      else { if (p.v < mn) { mn = p.v; mnT = p.t; } if (p.v > mx) { mx = p.v; mxT = p.t; } }
    }
    flush();
    return out;
  }
  function pill(g, x, y, text, fill, ink, align, T) {
    g.font = "600 11px " + T.sans;
    const w = g.measureText(text).width + 12, h = 20;
    const left = align === "center" ? x - w / 2 : x;
    g.fillStyle = fill;
    g.beginPath();
    if (g.roundRect) g.roundRect(left, y - h / 2, w, h, 5); else g.rect(left, y - h / 2, w, h);
    g.fill();
    g.fillStyle = ink; g.textAlign = "center"; g.textBaseline = "middle";
    g.fillText(text, left + w / 2, y + 0.5);
  }

  /* 보는 구간: 최신을 따라가는 폭(span) 이거나, 끌어서 고정한 [t0, t1] */
  function viewRange(pts) {
    if (!pts.length) return null;
    const first = pts[0].t, last = pts[pts.length - 1].t, v = state.view;
    if (v.follow) {
      const t0 = v.span === Infinity ? first : Math.max(first, last - v.span);
      return [t0, Math.max(last, t0 + 1)];
    }
    let t0 = Math.max(first, v.t0), t1 = Math.min(last, v.t1);
    if (t1 - t0 < 500) { state.view = { follow: true, span: Math.max(10000, v.t1 - v.t0) }; return viewRange(pts); }
    return [t0, t1];
  }

  /* ---- 큰 그래프 ---- */
  const tipEl = document.createElement("div");
  tipEl.className = "tip"; tipEl.hidden = true; tipEl.setAttribute("role", "tooltip");
  document.body.append(tipEl);

  function drawChart() {
    const cv = $("chart"), { g, w, h } = setupCanvas(cv), T = tokens();
    const k = state.sel, c = CH[k], pts = state.series[k];
    state.geo = null;
    const rng = viewRange(pts);
    if (!rng) {
      g.fillStyle = T.muted; g.font = "500 13px " + T.sans; g.textAlign = "center"; g.textBaseline = "middle";
      g.fillText("측정값을 기다리는 중", w / 2, h / 2);
      tipEl.hidden = true;
      return null;
    }
    const [t0, t1] = rng;
    const vis = pts.slice(lowerBound(pts, t0), upperBound(pts, t1));
    const L = 4, R = 66, TP = 12, B = 28, pw = w - L - R, ph = h - TP - B;
    let lo = Infinity, hi = -Infinity;
    for (const p of vis) { if (p.v < lo) lo = p.v; if (p.v > hi) hi = p.v; }
    if (hi - lo < c.minSpan) { const m = (hi + lo) / 2; lo = m - c.minSpan / 2; hi = m + c.minSpan / 2; }
    const pad = (hi - lo) * 0.1; lo -= pad; hi += pad;
    const X = (t) => L + (t - t0) / (t1 - t0) * pw;
    const Y = (v) => TP + (1 - (v - lo) / (hi - lo)) * ph;

    /* 가로 눈금 + 오른쪽 값 */
    const step = niceStep(hi - lo, Math.max(3, Math.floor(ph / 64)));
    const dec = Math.max(0, -Math.floor(Math.log10(step) + 1e-9));
    g.font = "500 11px " + T.sans; g.textBaseline = "middle"; g.textAlign = "left"; g.lineWidth = 1;
    for (let v = Math.ceil(lo / step) * step; v <= hi + 1e-9; v += step) {
      const y = Math.round(Y(v)) + 0.5;
      g.strokeStyle = Math.abs(v) < step / 1e6 ? T.muted : T.line;
      g.setLineDash(Math.abs(v) < step / 1e6 ? [3, 3] : []);
      g.beginPath(); g.moveTo(L, y); g.lineTo(L + pw, y); g.stroke();
      g.fillStyle = T.muted; g.fillText(chFmt(c, Math.abs(v) < step / 1e6 ? 0 : v, dec), L + pw + 10, y);
    }
    g.setLineDash([]);
    /* 시각 눈금 */
    const xs = [1, 2, 5, 10, 15, 30, 60, 120, 300, 600].map((s) => s * 1000).find((s) => (t1 - t0) / s <= Math.max(2, Math.floor(pw / 92))) || 600000;
    g.textAlign = "center"; g.textBaseline = "top";
    for (let t = Math.ceil(t0 / xs) * xs; t <= t1; t += xs) {
      const x = Math.round(X(t)) + 0.5;
      g.strokeStyle = T.line; g.beginPath(); g.moveTo(x, TP + ph); g.lineTo(x, TP + ph + 5); g.stroke();
      g.fillStyle = T.muted; g.fillText(fmtClock(t), x, TP + ph + 9);
    }

    /* 선 + 면 */
    const line = decimate(vis, X, Y, pw);
    g.save();
    g.beginPath(); g.rect(L, TP - 4, pw, ph + 8); g.clip();
    if (line.length > 1) {
      const grad = g.createLinearGradient(0, TP, 0, TP + ph);
      grad.addColorStop(0, hexA(T.accent, 0.3)); grad.addColorStop(1, hexA(T.accent, 0));
      g.beginPath(); g.moveTo(line[0][0], line[0][1]);
      for (const [x, y] of line) g.lineTo(x, y);
      g.lineTo(line[line.length - 1][0], TP + ph); g.lineTo(line[0][0], TP + ph); g.closePath();
      g.fillStyle = grad; g.fill();
      g.beginPath(); g.moveTo(line[0][0], line[0][1]);
      for (const [x, y] of line) g.lineTo(x, y);
      g.strokeStyle = T.accent; g.lineWidth = 1.75; g.lineJoin = "round"; g.stroke();
    }
    g.restore();

    const geo = { vis, X, Y, L, R, TP, B, pw, ph, t0, t1, w, h };
    state.geo = geo;
    const lastP = vis[vis.length - 1];
    if (!state.hover && lastP) {
      const lx = X(lastP.t), ly = Y(lastP.v);
      if (state.view.follow) {
        g.fillStyle = hexA(T.accent, 0.25); g.beginPath(); g.arc(lx, ly, 8, 0, Math.PI * 2); g.fill();
      }
      g.fillStyle = T.accent; g.beginPath(); g.arc(lx, ly, 3.5, 0, Math.PI * 2); g.fill();
      pill(g, L + pw + 4, ly, chFmt(c, lastP.v), T.accent, T.ink, "left", T);
    }
    if (state.hover && vis.length) drawHover(g, geo, T);
    else tipEl.hidden = true;
    return geo;
  }

  function drawHover(g, geo, T) {
    const { vis, X, Y, L, TP, pw, ph, t0, t1 } = geo, c = CH[state.sel];
    const t = t0 + state.hover.f * (t1 - t0);
    let i = Math.min(vis.length - 1, lowerBound(vis, t));
    if (i > 0 && Math.abs(vis[i - 1].t - t) < Math.abs(vis[i].t - t)) i--;
    const px = X(vis[i].t), py = Y(vis[i].v);
    g.strokeStyle = T.muted; g.lineWidth = 1; g.setLineDash([3, 3]);
    g.beginPath(); g.moveTo(Math.round(px) + 0.5, TP); g.lineTo(Math.round(px) + 0.5, TP + ph); g.stroke();
    g.beginPath(); g.moveTo(L, Math.round(py) + 0.5); g.lineTo(L + pw, Math.round(py) + 0.5); g.stroke();
    g.setLineDash([]);
    g.fillStyle = T.panel; g.beginPath(); g.arc(px, py, 6, 0, Math.PI * 2); g.fill();
    g.fillStyle = T.accent; g.beginPath(); g.arc(px, py, 4, 0, Math.PI * 2); g.fill();
    pill(g, L + pw + 4, py, chFmt(c, vis[i].v), T.accent, T.ink, "left", T);
    pill(g, Math.min(L + pw - 34, Math.max(L + 34, px)), TP + ph + 15, fmtClock(vis[i].t), T.fg, T.bg, "center", T);

    /* 말풍선 */
    tipEl.textContent = "";
    const h3 = document.createElement("h3"); h3.textContent = c.title;
    const sp = document.createElement("span"); sp.textContent = (i + 1) + " / " + vis.length; h3.append(sp); tipEl.append(h3);
    const dl = document.createElement("dl");
    for (const row of tipRows(state.sel, vis, i)) {
      if (!row) { dl.append(document.createElement("hr")); continue; }
      const dt = document.createElement("dt"); dt.textContent = row[0];
      const dd = document.createElement("dd"); dd.textContent = row[1]; if (row[2]) dd.className = "em";
      dl.append(dt, dd);
    }
    tipEl.append(dl);
    tipEl.hidden = false;
    const rc = $("chart").getBoundingClientRect(), tw = tipEl.offsetWidth, th = tipEl.offsetHeight;
    const ax = rc.left + px + window.scrollX, ay = rc.top + py + window.scrollY;
    let left = ax + 18;
    if (left + tw > window.scrollX + document.documentElement.clientWidth - 8) left = ax - tw - 18;
    left = Math.max(window.scrollX + 8, left);
    let top = ay - th / 2;
    top = Math.max(window.scrollY + 8, Math.min(top, rc.bottom + window.scrollY - th));
    tipEl.style.left = left + "px"; tipEl.style.top = top + "px";
  }

  function sampleAt(pt) { return pt.r || state.hist.find((h) => h.t === pt.t) || null; }
  function tipRows(key, pts, i) {
    const cfg = CH[key], pt = pts[i], r = sampleAt(pt), s = r && r[cfg.src];
    const rows = [];
    const add = (k, v, big) => rows.push([k, v, big]);
    const sep = () => rows.push(null);
    const ago = Math.max(0, (Date.now() - pt.t) / 1000);
    add("시각", fmtMs(pt.t));
    add("지금부터", ago < 90 ? ago.toFixed(1) + "초 전" : (ago / 60).toFixed(1) + "분 전");
    if (r && r.seq != null) add("측정 번호", "#" + r.seq);
    sep();
    if (cfg.flow) {
      const f = r && r.flow && r.flow[cfg.src];
      add("유량", fx(pt.v, 3, "m³/h"), true);
      add("분당", fx(pt.v * 1000 / 60, 2, "L/min"));
      add("표준상태 (0 °C · 1기압)", fx(f && f.nm3h, 3, "Nm³/h"));
      add("계산에 쓴 차압", fx(s && s.pa, 2, "Pa"));
      add("가스 밀도", fx(r && r.flow && r.flow.rho, 3, "kg/m³"));
      const fa = r && r.flow && r.flow.p_atm, ft = r && r.flow && r.flow.t;
      if (fa) add("대기압 (" + (fa.src === "bme" ? "BME280" : "고정값") + ")", fx(fa.pa, 0, "Pa"));
      add("정압 (ABP2)", fx(r && r.abp2 && r.abp2.pa, 1, "Pa"));
      if (ft && typeof ft.c === "number") add("가스 온도 (" + (T_SRC[ft.src] || "?") + ")", fx(ft.c, ft.src === "ds" ? 2 : 1, "°C"));
      else add("가스 온도 (SDP810)", fx(r && r.sdp && r.sdp.c, 1, "°C"));
      const other = r && r.flow && r.flow[cfg.src === "hsc" ? "sdp" : "hsc"];
      add(cfg.src === "hsc" ? "같은 때 SDP810 유량" : "같은 때 HSC 유량", fx(other && other.m3h, 3, "m³/h"));
    } else if (cfg.env) {
      const fl = r && r.flow, pg = r && r.abp2 && typeof r.abp2.pa === "number" ? r.abp2.pa : null;
      add(cfg.title, chFmt(cfg, pt.v, key === "patm" ? 1 : cfg.d) + " " + cfg.unit, true);
      if (key === "patm") {
        add("정압 (ABP2)", fx(pg, 1, "Pa"));
        add("관 속 절대압 (대기압 + 정압)", pg === null ? "—" : chFmt(cfg, pt.v + pg, 0) + " Pa");
        add("주변 온도", fx(s && s.c, 2, "°C"));
        add("습도", fx(s && s.rh, 1, "%"));
      } else {
        add("주변 온도 (BME280)", fx(r && r.bme && r.bme.c, 2, "°C"));
        add("SDP810 칩 온도", fx(r && r.sdp && r.sdp.c, 1, "°C"));
      }
      add("상태", s ? String(s.state) : "—");
      add("가스 밀도", fx(fl && fl.rho, 3, "kg/m³"));
      const used = key === "patm" ? fl && fl.p_atm && fl.p_atm.src === "bme" : fl && fl.t && fl.t.src === "ds";
      if (fl) add("유량 계산에", used ? "이 값을 씀" : "대체값을 씀");
    } else {
      add(cfg.title, fx(pt.v, cfg.d, "Pa"), true);
      add("온도", fx(s && s.c, key === "abp2" ? 2 : 1, "°C"));
      add("상태", s ? String(s.state) + (s.status ? " (" + s.status + ")" : "") : "—");
      if (key !== "abp2" && r && r.flow && r.flow[cfg.src]) add("이 차압의 유량", fx(r.flow[cfg.src].m3h, 3, "m³/h"));
      if (key === "hsc") add("같은 때 SDP810", fx(r && r.sdp && r.sdp.pa, 2, "Pa"));
      if (key === "sdp") add("같은 때 HSC", fx(r && r.hsc && r.hsc.pa, 2, "Pa"));
    }
    if (i > 0) add("직전 측정과 차이", sgn(pt.v - pts[i - 1].v, cfg.d, cfg.unit));
    return rows;
  }

  /* ---- 구간 선택 막대 ---- */
  function drawBrush() {
    const cv = $("brush"), { g, w, h } = setupCanvas(cv), T = tokens(), pts = state.series[state.sel];
    state.bgeo = null;
    if (pts.length < 2) { $("brush-lbl").textContent = "—"; return; }
    const b0 = pts[0].t, b1 = pts[pts.length - 1].t;
    if (b1 <= b0) return;
    let lo = Infinity, hi = -Infinity;
    for (const p of pts) { if (p.v < lo) lo = p.v; if (p.v > hi) hi = p.v; }
    if (hi - lo < CH[state.sel].minSpan) { const m = (hi + lo) / 2; lo = m - CH[state.sel].minSpan / 2; hi = m + CH[state.sel].minSpan / 2; }
    const X = (t) => (t - b0) / (b1 - b0) * w, Y = (v) => 7 + (1 - (v - lo) / (hi - lo)) * (h - 14);
    const line = decimate(pts, X, Y, w);
    g.beginPath(); g.moveTo(line[0][0], line[0][1]);
    for (const [x, y] of line) g.lineTo(x, y);
    g.lineTo(w, h); g.lineTo(0, h); g.closePath();
    g.fillStyle = hexA(T.accent, 0.16); g.fill();
    g.beginPath(); g.moveTo(line[0][0], line[0][1]);
    for (const [x, y] of line) g.lineTo(x, y);
    g.strokeStyle = hexA(T.accent, 0.7); g.lineWidth = 1; g.stroke();
    const rng = viewRange(pts);
    if (!rng) return;
    const x0 = Math.max(0, X(rng[0])), x1 = Math.max(x0 + 4, Math.min(w, X(rng[1])));
    g.fillStyle = hexA(T.bg, 0.62);
    g.fillRect(0, 0, x0, h); g.fillRect(x1, 0, w - x1, h);
    g.strokeStyle = T.accent; g.lineWidth = 1.5;
    g.strokeRect(x0 + 0.75, 0.75, x1 - x0 - 1.5, h - 1.5);
    g.fillStyle = T.accent;
    for (const x of [x0, x1]) { g.beginPath(); if (g.roundRect) g.roundRect(x - 3, h / 2 - 10, 6, 20, 3); else g.rect(x - 3, h / 2 - 10, 6, 20); g.fill(); }
    state.bgeo = { b0, b1, w, x0, x1 };
    $("brush-lbl").textContent = fmtClock(rng[0]) + " – " + fmtClock(rng[1]) + " · " + dur(rng[1] - rng[0]) + (state.view.follow ? " · 최신 따라감" : " · 고정 (범위 버튼을 누르면 최신으로)");
  }

  function hookBrush() {
    const cv = $("brush");
    const localX = (e) => e.clientX - cv.getBoundingClientRect().left;
    const toT = (x) => { const b = state.bgeo; return b.b0 + Math.min(1, Math.max(0, x / b.w)) * (b.b1 - b.b0); };
    const MIN = 2000;
    cv.addEventListener("pointerdown", (e) => {
      const b = state.bgeo; if (!b) return;
      const x = localX(e), rng = viewRange(state.series[state.sel]); if (!rng) return;
      /* 창이 거의 전체면 안을 끌어도 새로 고르기 (옮길 자리가 없으니) */
      const full = b.x1 - b.x0 > b.w * 0.92;
      const mode = !full && Math.abs(x - b.x0) < 9 ? "l" : !full && Math.abs(x - b.x1) < 9 ? "r" : !full && x > b.x0 && x < b.x1 ? "move" : "new";
      state.drag = { mode, x, t0: rng[0], t1: rng[1], anchor: toT(x), moved: false };
      try { cv.setPointerCapture(e.pointerId); } catch (err) { /* 캡처 못 해도 됨 */ }
      e.preventDefault();
    });
    cv.addEventListener("pointermove", (e) => {
      const b = state.bgeo; if (!b) return;
      const x = localX(e), d = state.drag;
      if (!d) { cv.style.cursor = b.x1 - b.x0 > b.w * 0.92 ? "crosshair" : Math.abs(x - b.x0) < 9 || Math.abs(x - b.x1) < 9 ? "ew-resize" : x > b.x0 && x < b.x1 ? "grab" : "crosshair"; return; }
      if (Math.abs(x - d.x) > 3) d.moved = true;
      const dt = (x - d.x) / b.w * (b.b1 - b.b0);
      let t0 = d.t0, t1 = d.t1;
      if (d.mode === "move") { const span = t1 - t0; t0 = Math.min(Math.max(b.b0, t0 + dt), b.b1 - span); t1 = t0 + span; }
      else if (d.mode === "l") t0 = Math.max(b.b0, Math.min(t0 + dt, t1 - MIN));
      else if (d.mode === "r") t1 = Math.min(b.b1, Math.max(t1 + dt, t0 + MIN));
      else { const tx = toT(x); t0 = Math.min(d.anchor, tx); t1 = Math.max(d.anchor, tx); if (t1 - t0 < MIN) t1 = Math.min(b.b1, t0 + MIN); }
      state.view = { follow: false, t0, t1 };
      redraw();
    });
    const end = () => {
      const d = state.drag, b = state.bgeo; state.drag = null;
      if (!d || !b) return;
      if (d.mode === "new" && !d.moved) { /* 그냥 누르면 지금 폭 그대로 그 자리로 */
        const span = d.t1 - d.t0; let t0 = Math.max(b.b0, d.anchor - span / 2); const t1 = Math.min(b.b1, t0 + span); t0 = Math.max(b.b0, t1 - span);
        state.view = { follow: false, t0, t1 };
      }
      const v = state.view;
      if (!v.follow && v.t1 >= b.b1 - Math.max(1000, (b.b1 - b.b0) * 0.03)) state.view = { follow: true, span: v.t1 - v.t0 };
      redraw(); renderFocusHead();
    };
    cv.addEventListener("pointerup", end);
    cv.addEventListener("pointercancel", end);
  }

  function hookChart() {
    const cv = $("chart");
    const at = (e) => {
      const g = state.geo; if (!g) return;
      const x = e.clientX - cv.getBoundingClientRect().left;
      state.hover = { f: Math.min(1, Math.max(0, (x - g.L) / g.pw)) };
      drawChart();
    };
    cv.addEventListener("pointermove", at);
    cv.addEventListener("pointerdown", at);
    cv.addEventListener("pointerleave", (e) => {
      if (e.pointerType === "touch") return; /* 터치는 다른 곳을 누를 때까지 남김 */
      state.hover = null; tipEl.hidden = true; drawChart();
    });
    document.addEventListener("pointerdown", (e) => {
      if (state.hover && e.target !== cv) { state.hover = null; tipEl.hidden = true; drawChart(); }
    });
  }

  function redraw() { drawChart(); drawBrush(); }

  /* ---- 화면 나머지 ---- */
  function railSpark(k) {
    const pts = state.series[k], el = $("r-" + k + "-sp");
    if (pts.length < 2) { el.setAttribute("d", ""); return; }
    const t1 = pts[pts.length - 1].t, t0 = t1 - 30000;
    const vis = pts.slice(lowerBound(pts, t0));
    if (vis.length < 2) { el.setAttribute("d", ""); return; }
    let lo = Infinity, hi = -Infinity;
    for (const p of vis) { if (p.v < lo) lo = p.v; if (p.v > hi) hi = p.v; }
    if (hi - lo < CH[k].minSpan) { const m = (hi + lo) / 2; lo = m - CH[k].minSpan / 2; hi = m + CH[k].minSpan / 2; }
    const a = vis[0].t, span = Math.max(1, vis[vis.length - 1].t - a);
    const line = decimate(vis, (t) => (t - a) / span * 68, (v) => 18 - (v - lo) / (hi - lo) * 16, 34);
    el.setAttribute("d", line.map((p, i) => (i ? "L" : "M") + p[0].toFixed(1) + " " + p[1].toFixed(1)).join(""));
  }

  function renderRail() {
    for (const k of KEYS) {
      const c = CH[k], v = chVal(k, state.last), st = chState(k);
      const ve = $("r-" + k + "-v"); ve.textContent = chFmt(c, v);
      const u = document.createElement("small"); u.textContent = c.unit; ve.append(u);
      $("r-" + k + "-dot").dataset.tone = st.tone;
      $("r-" + k + "-sb").textContent = c.kind + " · " + st.text;
      $("ch-" + k).setAttribute("aria-pressed", k === state.sel ? "true" : "false");
      railSpark(k);
    }
  }

  function renderFocusHead() {
    const k = state.sel, c = CH[k], p = state.last, pts = state.series[k];
    $("f-eyebrow").textContent = c.eyebrow;
    $("f-val").textContent = chFmt(c, chVal(k, p));
    $("f-unit").textContent = c.unit;
    const sub = $("f-sub"); sub.textContent = "";
    const part = (label, val) => { if (sub.childNodes.length) sub.append(" · "); sub.append(label + " "); const b = document.createElement("b"); b.textContent = val; sub.append(b); };
    if (!p) sub.textContent = "측정값을 기다리는 중";
    else if (c.flow) {
      const q = p.flow && p.flow[c.src], s = p[c.src];
      part("표준상태", fx(q && q.nm3h, 3, "Nm³/h"));
      part("분당", fx(q && typeof q.m3h === "number" ? q.m3h * 1000 / 60 : null, 2, "L/min"));
      part("차압", fx(s && s.pa, 2, "Pa"));
    } else {
      const s = p[c.src];
      if (!s) sub.textContent = k === "sdp" ? "펌웨어가 아직 SDP810 을 안 읽음" : "이 센서 값 없음";
      else {
        if (k === "patm") { part("주변 온도", fx(s.c, 2, "°C")); part("습도", fx(s.rh, 1, "%")); }
        else if (k === "tgas") part("주변 온도 (BME280)", fx(p.bme && p.bme.c, 2, "°C"));
        else part("온도", fx(s.c, k === "abp2" ? 2 : 1, "°C"));
        part("상태", String(s.state) + (s.status ? " (" + s.status + ")" : ""));
        if (p.seq != null) part("측정", "#" + p.seq);
        if (!s.ok) sub.append(" · 배선 · 전원 확인");
      }
    }
    /* 구간 통계 */
    const rng = viewRange(pts);
    const vis = rng ? pts.slice(lowerBound(pts, rng[0]), upperBound(pts, rng[1])) : [];
    const chg = $("f-chg");
    if (vis.length) {
      const vals = vis.map((q) => q.v), n = vals.length;
      const mean = vals.reduce((a, b) => a + b, 0) / n;
      const sd = Math.sqrt(vals.reduce((a, b) => a + (b - mean) * (b - mean), 0) / n);
      $("s-open").textContent = chFmt(c, vals[0]);
      $("s-low").textContent = chFmt(c, Math.min(...vals));
      $("s-high").textContent = chFmt(c, Math.max(...vals));
      $("s-mean").textContent = chFmt(c, mean, c.env ? c.d + 1 : c.d);
      $("s-sd").textContent = chFmt(c, sd, c.d + 1);
      if (c.flow) {
        let m3 = 0;
        for (let i = 1; i < n; i++) m3 += (vis[i].v + vis[i - 1].v) / 2 * (vis[i].t - vis[i - 1].t) / 3600000;
        $("s-x-k").textContent = "구간 동안 흐른 양"; $("s-x").textContent = fx(m3 * 1000, 2, "L");
      } else { $("s-x-k").textContent = "표본"; $("s-x").textContent = n.toLocaleString("en-US") + "개"; }
      chg.hidden = false; chg.textContent = sgn(vals[n - 1] - vals[0], c.d, c.unit) + " · " + dur(vis[n - 1].t - vis[0].t);
    } else {
      for (const id of ["s-open", "s-low", "s-high", "s-mean", "s-sd", "s-x"]) $(id).textContent = "—";
      $("s-x-k").textContent = c.flow ? "구간 동안 흐른 양" : "표본";
      chg.hidden = true;
    }
    for (const b of $("view-ranges").querySelectorAll("button")) {
      const span = Number(b.dataset.span);
      b.setAttribute("aria-pressed", state.view.follow && state.view.span === span ? "true" : "false");
    }
  }

  const T_SRC = { ds: "DS18B20", sdp: "SDP810", hsc: "HSC", abp2: "ABP2" }; /* 가스 온도 출처 이름 */
  const vol = (m3) => (typeof m3 !== "number" ? "—" : m3 < 1 ? (m3 * 1000).toFixed(2) + " L" : m3.toFixed(4) + " m³");
  const nvol = (m3) => vol(m3).replace("m³", "Nm³").replace(" L", " NL");
  function renderSummary() {
    const p = state.last, tot = state.totals, fl = p && p.flow;
    for (const src of ["hsc", "sdp"]) {
      $("t-" + src).textContent = tot && tot[src] ? vol(tot[src].m3) : (state.logger && state.logger.text) || "수집기 꺼짐";
      $("t-" + src + "-day").textContent = tot && tot.today && tot.today[src] ? vol(tot.today[src].m3) : "—";
      $("t-" + src + "-n").textContent = tot && tot[src] ? nvol(tot[src].nm3) : "—";
    }
    $("tot-since").textContent = tot && tot.since ? tot.since.replace("T", " ") : "—";
    $("g-rho").textContent = fl ? fx(fl.rho, 3) : "—";
    /* 계산에 실제로 쓴 대기압 · 가스 온도 (서버가 flow.p_atm · flow.t 로 알려 줌). 센서 대신 다른 값을 썼으면 괄호로 표시 */
    const fa = fl && fl.p_atm, ft = fl && fl.t, bme = p && p.bme;
    $("g-pa").textContent = fa && typeof fa.pa === "number" ? Math.round(fa.pa).toLocaleString("en-US") + (fa.src === "bme" ? "" : " (고정값)") : "—";
    $("g-pg").textContent = p && p.abp2 ? fx(p.abp2.pa, 1) : "—";
    $("g-t").textContent = ft && typeof ft.c === "number" ? ft.c.toFixed(1) + (ft.src === "ds" ? "" : " (" + (T_SRC[ft.src] || "?") + " 칩)") : p && p.sdp ? fx(p.sdp.c, 1) : "—";
    $("g-ta").textContent = bme && bme.ok ? fx(bme.c, 1) : "—";
    $("g-rh").textContent = bme && bme.ok && typeof bme.rh === "number" ? fx(bme.rh, 0) : "—";
    $("b-seq").textContent = p && p.seq != null ? "#" + p.seq : "—";
    $("b-sub").textContent = p ? "마지막 줄 " + fmtMs(p.t || Date.now()) + (state.period ? " · 주기 " + state.period + " ms" : "") : "측정 번호 · 마지막 줄 기준";
  }

  function renderHist() {
    const tb = $("hist");
    tb.textContent = "";
    if (state.hist.length === 0) {
      const tr = document.createElement("tr"); const td = document.createElement("td");
      td.className = "empty"; td.colSpan = 9; td.textContent = "아직 읽은 값 없음"; tr.append(td); tb.append(tr); return;
    }
    for (const r of state.hist) {
      const tr = document.createElement("tr");
      const q = r.flow && r.flow.hsc ? r.flow.hsc.m3h : null;
      const cells = [[fmtTime(r.t), ""], [String(r.seq), ""], [num(r.abp2.pa, 1), "pv"], [num(r.abp2.c, 2), ""], [num(r.hsc.pa, 2), "pv"], [num(r.hsc.c, 1), ""], [num(r.sdp && r.sdp.pa, 2), "pv"], [num(r.sdp && r.sdp.c, 1), ""], [num(q, 3), "pv"]];
      for (const [txt, cls] of cells) { const td = document.createElement("td"); td.textContent = txt; if (cls) td.className = cls; tr.append(td); }
      tb.append(tr);
    }
  }

  function renderAll() {
    const p = state.last;
    renderRail();
    renderFocusHead();
    redraw();
    renderSummary();
    const raw = $("raw"); raw.textContent = "";
    if (p && p.raw) { const b = document.createElement("b"); b.textContent = p.raw; raw.append(b); }
    else raw.textContent = "보드 원본 줄이 여기 표시됨";
    renderHist();
    $("refresh").disabled = !state.mcp || state.busy;
    $("live").disabled = !state.mcp;
    $("live").setAttribute("aria-pressed", state.live ? "true" : "false");
    $("refresh").hidden = state.viewer;
    $("live").hidden = state.viewer;
    renderShare();
  }

  function renderShare() {
    const el = $("share");
    if (state.viewer) el.textContent = "공유 값을 보는 중. 보드가 꽂힌 PC에서 이 페이지가 열려 있는 동안 값이 올라옴.";
    else if (!state.db) el.textContent = "공유 저장소를 못 써서 이 화면에서만 보임.";
    else if (!state.canWrite) el.textContent = "이 계정은 공유 값을 올릴 권한이 없어 이 화면에서만 보임.";
    else if (state.lastPubOk) el.textContent = "공유 중 · 마지막으로 올린 시각 " + fmtTime(state.lastPubOk) + " (약 " + state.pubGap / 1000 + "초마다)";
    else el.textContent = state.feeding ? "공유 준비 중" : "";
  }

  /* 보드 PC 쪽: 새 측정값을 공유 저장소 문서 하나에 올림 (5초에 한 번 이하, 한 번에 하나씩).
     그 사이 쌓인 초단위 줄(recent)과, 그래프용으로 솎은 기록(series)을 같이 올림 */
  const slimSensor = (s) => (!s ? null : { ok: !!s.ok, state: String(s.state), pa: s.pa ?? null, c: s.c ?? null, status: s.status ?? null });
  const slimEnv = (s) => (!s ? null : { ok: !!s.ok, state: String(s.state), pa: s.pa ?? null, c: s.c ?? null, rh: s.rh ?? null }); /* BME280 · DS18B20 */
  async function publishShared(p, t) {
    if (!state.db || !state.canWrite || state.pubBusy || t - state.lastPub < state.pubGap) return;
    state.pubBusy = true; state.lastPub = t;
    const tm = typeof p.raw === "string" ? TIMING_RE.exec(p.raw) : null;
    const period = typeof p.period_ms === "number" ? p.period_ms : tm ? Number(tm[1]) : null;
    const recent = state.pubQueue.splice(0).slice(-PUB_RECENT);
    const ser = (k) => {
      const a = state.series[k], step = Math.max(1, Math.ceil(a.length / (CH[k].env ? PUB_SERIES / 2 : PUB_SERIES))), out = [];
      for (let i = a.length - 1; i >= 0; i -= step) out.push([a[i].t, a[i].v]);
      return out.reverse();
    };
    const body = {
      t, seq: p.seq, period_ms: period, read_us: typeof p.read_us === "number" ? p.read_us : tm ? Number(tm[2]) : null, raw: typeof p.raw === "string" ? p.raw : "",
      abp2: slimSensor(p.abp2), hsc: slimSensor(p.hsc), sdp: slimSensor(p.sdp), bme: slimEnv(p.bme), ds: slimEnv(p.ds), flow: p.flow || null, totals: state.totals || null, logger: state.logger || null, cal: state.cal || null,
      series: Object.fromEntries(KEYS.map((k) => [k, ser(k)])),
      recent: recent.map((r) => ({ t: r.t, seq: r.seq, abp2: slimSensor(r.abp2), hsc: slimSensor(r.hsc), sdp: slimSensor(r.sdp), bme: slimEnv(r.bme), ds: slimEnv(r.ds), flow: r.flow || null })),
    };
    try { await state.db.doc(SHARED_DOC).set(body); state.lastPubOk = t; }
    catch (e) {
      const code = e && e.code;
      if (code === "invalid_argument" || code === "revoked" || code === "not_granted") state.canWrite = false;
      else if (code === "resource_exhausted") state.pubGap = 30000;
    }
    finally { state.pubBusy = false; renderShare(); }
  }

  /* 다른 사람 쪽: 공유 문서를 받아 그대로 그림 */
  function sharedFresh(d) {
    const limit = Math.max(20000, 4 * (typeof d.period_ms === "number" ? d.period_ms : 1000));
    return Date.now() - d.t < limit;
  }
  function renderShared() {
    const d = state.shared;
    if (!state.viewer) return;
    if (!d) {
      setConn("stale", state.sharedSeen ? "올라온 값 없음" : "공유 값 기다리는 중");
      banner({ tone: "info", title: state.sharedSeen ? "아직 올라온 값이 없음" : "공유 값을 불러오는 중", hint: "값은 보드가 꽂힌 PC의 Claude 데스크톱 앱에서 이 페이지를 열어 두는 동안 올라옴." });
      renderAll(); return;
    }
    state.last = d;
    state.totals = d.totals || null;
    state.logger = d.logger || null;
    calSetNow(d.cal || null);
    applyTiming(d);
    const pts = (a) => (Array.isArray(a) ? a.filter((x) => Array.isArray(x) && typeof x[1] === "number").map((x) => ({ t: x[0], v: x[1] })) : []);
    const ss = d.series || {};
    state.series = Object.fromEntries(KEYS.map((k) => [k, pts(ss[k])]));
    const rows = Array.isArray(d.recent) && d.recent.length ? d.recent : [{ t: d.t, seq: d.seq, abp2: d.abp2, hsc: d.hsc, sdp: d.sdp, bme: d.bme, ds: d.ds, flow: d.flow }];
    for (const r of rows) {
      if (typeof r.t !== "number" || r.t <= state.viewLastT || !r.abp2 || !r.hsc) continue;
      state.viewLastT = r.t;
      state.hist.unshift({ t: r.t, seq: r.seq, abp2: r.abp2, hsc: r.hsc, sdp: r.sdp || null, bme: r.bme || null, ds: r.ds || null, flow: r.flow || null });
    }
    if (state.hist.length > HIST_ROWS) state.hist.length = HIST_ROWS;
    if (sharedFresh(d)) { $("banner").hidden = true; setConn("live", "공유 값 " + fmtTime(d.t)); }
    else {
      setConn("stale", "멈춤 · 마지막 " + fmtTime(d.t));
      banner({ tone: "info", title: "보드 PC에서 값이 안 올라오는 중", hint: "마지막 값은 " + new Date(d.t).toLocaleString("ko-KR", { hour12: false }) + " 것임. 보드 PC에서 이 페이지가 닫혔거나 보드가 꺼져 있음." });
    }
    renderAll();
  }
  function enterViewer() {
    if (state.viewer) return;
    state.viewer = true; state.feeding = false; state.denied = true;
    tmApplyRemote(); renderTimer(); /* 다른 기기: 이 브라우저에 남은 타이머 말고 PC 페이지가 올린 것을 봄 */
    stopLive();
    state.last = null; state.seenSeq = null; state.hist = []; state.series = emptySeries(); state.viewLastT = 0;
    if (!state.db) {
      setConn("offline", "오프라인");
      banner({ tone: "bad", title: "값을 받을 길이 없음", hint: "이 화면에서는 보드에도, 공유 저장소에도 닿지 않음. Claude 에 로그인한 상태로 열어야 함." });
      renderAll(); return;
    }
    renderShared();
    setInterval(() => { if (state.viewer && state.shared) renderShared(); }, 5000);
  }
  function subscribeShared() {
    const loading = setTimeout(() => { if (state.viewer && !state.sharedSeen) { state.sharedSeen = true; renderShared(); } }, 10000);
    state.db.doc(SHARED_DOC).onSnapshot((snap) => {
      if (!snap.metadata.fromCache) clearTimeout(loading);
      state.sharedSeen = true;
      const d = snap.exists ? snap.data() : null;
      state.shared = d && typeof d.t === "number" && d.abp2 && d.hsc ? d : null;
      if (state.viewer) renderShared();
    }, () => { clearTimeout(loading); state.sharedSeen = true; state.shared = null; if (state.viewer) renderShared(); });
  }

  function banner(d) {
    const el = $("banner"); el.textContent = ""; el.dataset.tone = d.tone;
    const s = document.createElement("strong"); s.textContent = d.title; el.append(s);
    if (d.hint) { const p = document.createElement("p"); p.textContent = d.hint; el.append(p); }
    if (d.approval && state.mcp) {
      const a = document.createElement("div"); a.className = "actions";
      const b = document.createElement("button"); b.className = "btn primary"; b.type = "button"; b.id = "approve"; b.textContent = "허용하고 읽기";
      b.addEventListener("click", () => { state.denied = false; readOnce(); });
      a.append(b); el.append(a);
    }
    el.hidden = false;
  }

  function describe(err) {
    const code = (err && err.code) || "upstream_error";
    switch (code) {
      case "server_not_connected": return { tone: "bad", conn: "offline", stop: true, title: "센서 서버에 닿지 않음", hint: "이 페이지는 보드가 꽂힌 PC의 Claude 데스크톱 앱에서 열어야 함. 서버를 새로 등록했다면 데스크톱 앱을 완전히 껐다 켜야 함." };
      case "not_in_manifest": return { tone: "bad", conn: "offline", stop: true, title: "이 페이지의 센서 서버 접근이 꺼져 있음", hint: "아티팩트의 권한 메뉴에서 nucleo-h563zi-breadboard 를 허용하면 됨." };
      case "approval_required": return { tone: "warn", conn: "approval", stop: true, approval: true, title: "센서 읽기에 허용이 필요함", hint: "아래 버튼을 누르면 앱이 허용 여부를 물어봄." };
      case "cancelled": return { tone: "warn", conn: "stale", stop: true, approval: true, title: "앱에서 읽기를 취소함", hint: "다시 읽으려면 아래 버튼을 누르고 확인 창에서 허용을 누르면 됨." };
      case "tool_error": return { tone: "bad", conn: "error", title: "보드 값을 못 읽음", hint: (err && err.message) || "" };
      case "server_unavailable": return { tone: "warn", conn: "stale", title: "센서 서버가 잠깐 응답하지 않음", hint: "다음 주기에 다시 읽음." };
      case "not_granted": case "capability_disabled": case "capability_removed": return { tone: "bad", conn: "offline", stop: true, title: "이 화면에서는 센서 서버 호출이 꺼져 있음", hint: "Claude 데스크톱 앱의 아티팩트 패널에서 열어야 함." };
      case "blocked_by_policy": return { tone: "bad", conn: "offline", stop: true, title: "조직 정책이 이 호출을 막음", hint: "" };
      default: return { tone: "warn", conn: "error", title: "읽기 실패 (" + code + ")", hint: (err && err.message) || "" };
    }
  }
  const AUTHZ = ["server_not_connected", "not_in_manifest", "approval_required", "not_granted", "capability_disabled", "capability_removed", "blocked_by_policy", "needs_reauth"];

  function onError(err) {
    const d = describe(err);
    /* 한 번이라도 서버에서 받은 적 있는 화면(보드 PC)은 서버가 잠깐 꺼져도(재시작 등) 5초마다 다시 붙음. 다른 기기는 공유 값 보기로 */
    if (state.mcp && !state.viewer && state.histOk && (err && err.code) === "server_not_connected") {
      banner({ tone: "warn", title: "센서 서버에 다시 붙는 중", hint: "서버가 재시작되면 5초 안에 알아서 이어짐." });
      setConn("stale", state.last ? "마지막 " + fmtTime(state.last.t) : "다시 붙는 중");
      renderAll();
      stopLive();
      state.timer = setTimeout(async () => { await readOnce(); scheduleLive(); }, 5000);
      return;
    }
    if (VIEWER_CODES.includes(err && err.code)) { enterViewer(); return; }
    if (state.viewer) return;
    if (AUTHZ.includes(err && err.code)) { state.last = null; state.denied = true; }
    if (d.stop) { state.denied = true; stopLive(); }
    banner(d);
    setConn(d.conn, state.last ? "마지막 값 유지" : d.conn === "approval" ? "허용 필요" : d.conn === "offline" ? "오프라인" : "오류");
    renderAll();
  }

  function apply(result) {
    const p = result && result.payload;
    if (!p || typeof p !== "object" || !p.abp2 || !p.hsc) { onError({ code: "upstream_error", message: "응답 형식이 예상과 다름" }); return; }
    const t = result.cache ? result.cache.storedAt : (typeof p.read_at_ms === "number" ? p.read_at_ms : Date.now());
    if (state.viewer) return;
    state.feeding = true;
    state.last = Object.assign({ t }, p);
    applyTiming(p);
    if (p.seq !== state.seenSeq) {
      state.seenSeq = p.seq;
      addSample({ t, seq: p.seq, abp2: p.abp2, hsc: p.hsc, sdp: p.sdp || null, bme: p.bme || null, ds: p.ds || null, flow: p.flow || null });
    }
    $("banner").hidden = true;
    const reval = !!(result.cache && result.cache.revalidating);
    setConn(reval ? "stale" : "live", (reval ? "갱신 중 · " : "읽음 ") + fmtTime(t));
    renderAll();
    if (!result.cache) publishShared(p, t);
  }

  /* 한 줄을 그래프 · 표 · 공유 대기열에 넣음 */
  function addSample(r) {
    for (const k of KEYS) {
      const v = chVal(k, r);
      if (typeof v === "number") { state.series[k].push({ t: r.t, v, r }); if (state.series[k].length > SERIES_MAX) state.series[k].shift(); }
    }
    state.hist.unshift(r);
    if (state.hist.length > HIST_ROWS) state.hist.length = HIST_ROWS;
    state.pubQueue.push(r);
    if (state.pubQueue.length > PUB_RECENT) state.pubQueue.shift();
  }

  /* 구간 적산 타이머: 시작 뒤 들어온 측정 줄마다 유량 × 측정 주기를 더함.
     계산은 보드가 꽂힌 PC 의 이 페이지(줄을 다 받는 쪽)가 함. 상태는 공유 저장소 live/timer 에 올려 다른 기기도 같은 타이머를 봄.
     다른 기기에서 시작 · 멈춤 · 지우기를 누르면 live/timer-cmd 에 명령을 쓰고, PC 페이지가 받아서 실행함.
     줄의 t 는 서버(PC)가 받은 시각이라 시작 시각도 PC 시계로 잡음. 끝 시각을 넘긴 줄이 오거나, 끝나고 5초가 지나면 마감. */
  const TM_KEY = "bench.timer", TIMER_DOC = "live/timer", CMD_DOC = "live/timer-cmd";
  let tm = null, tmMin = 5, tmPubAt = 0, tmCmdSeen = null, tmCmdPending = null, tmSentAt = 0, tmSendErr = null, tmPub = 0;
  try { const v = JSON.parse(localStorage.getItem(TM_KEY) || "null"); if (v && typeof v.startT === "number" && v.acc) tm = v; } catch (e) { /* 저장소 없음 */ }
  try { const v = Number(localStorage.getItem("bench.timer.min")); if (v > 0) tmMin = v; } catch (e) { /* 저장소 없음 */ }
  const tmFeeder = () => !state.viewer && !!state.mcp;
  function tmSave(force) {
    if (state.viewer) return;
    try { if (tm) localStorage.setItem(TM_KEY, JSON.stringify(tm)); else localStorage.removeItem(TM_KEY); } catch (e) { /* 저장 안 돼도 됨 */ }
    if (!tmFeeder() || !state.db || !state.canWrite) return;
    const now = Date.now();
    if (!force && now - tmPubAt < 2000) return; /* 재는 동안엔 2초마다 */
    tmPubAt = now;
    state.db.doc(TIMER_DOC).set(tm ? Object.assign({}, tm, { pub: now }) : { none: true, pub: now }).catch(() => { /* 다음에 다시 올림 */ });
  }
  function tmStart(min) {
    const now = Date.now(), durMs = Math.round(min * 60000);
    tm = { startT: now, durMs, endT: now + durMs, done: false, stopped: false, acc: { hsc: { m3: 0, nm3: 0 }, sdp: { m3: 0, nm3: 0 } }, n: 0, spanMs: 0, missing: 0, reboots: 0, lastT: now, lastSeq: null };
    tmSaveMsg = null; tmBins = { startT: tm.startT, m: new Map() }; tmBinsSave(true); tmSave(true); renderTimer();
  }
  function tmFinish() { if (tm && !tm.done) { tm.done = true; tmSave(true); tmBinsSave(true); tmUpAt = 0; setTimeout(tmUpload, 500); } }
  function tmDo(action, min) {
    if (action === "start" && min > 0) tmStart(min);
    else if (action === "stop" && tm && !tm.done) { tm.endT = Math.min(tm.endT, Date.now()); tm.stopped = true; tmSave(true); }
    else if (action === "meter" && tm) { tm.meterL = min > 0 ? Math.round(min * 1000) / 1000 : null; tmSave(true); }
    else if (action === "clear" && !(tm && !tm.done)) { tm = null; tmBins = null; tmBinsSave(true); tmSave(true); }
    renderTimer();
  }
  /* 버튼: PC 페이지면 바로 실행, 다른 기기면 명령을 보냄 */
  function tmPress(action, min) {
    if (!state.viewer) { tmDo(action, min); return; }
    if (!state.db) return;
    tmSendErr = null; tmSentAt = Date.now();
    const id = Date.now().toString(36) + Math.random().toString(36).slice(2, 8);
    state.db.doc(CMD_DOC).set({ id, action, min: min || null, at: Date.now() })
      .catch((e) => { tmSentAt = 0; tmSendErr = e && (e.code === "not_granted" || e.code === "invalid_argument") ? "이 계정은 타이머를 조작할 권한이 없음" : "명령을 못 보냄"; renderTimer(); });
    renderTimer();
  }
  function tmOnCmd(d) {
    if (!d || typeof d.id !== "string" || d.id === tmCmdSeen) return;
    const first = tmCmdSeen === null;
    tmCmdSeen = d.id;
    if (first && !(Math.abs(Date.now() - (d.at || 0)) < 20000)) return; /* 페이지를 열 때 남아 있던 옛 명령은 무시 (보낸 기기 시계가 앞서 있어도) */
    if (!tmFeeder()) { tmCmdPending = d; return; }
    tmDo(d.action, Number(d.min));
  }
  let tmRemote = null;
  function tmApplyRemote() {
    const d = tmRemote;
    tm = d && !d.none && typeof d.startT === "number" && d.acc ? d : null;
    tmPub = d && typeof d.pub === "number" ? d.pub : 0;
  }
  function subscribeTimer() {
    state.db.doc(TIMER_DOC).onSnapshot((snap) => {
      tmRemote = snap.exists ? snap.data() : null;
      if (state.viewer) { tmApplyRemote(); tmSentAt = 0; renderTimer(); }
    }, () => { /* 못 읽으면 그대로 */ });
    state.db.doc(CMD_DOC).onSnapshot((snap) => { if (snap.exists) tmOnCmd(snap.data()); }, () => { /* 무시 */ });
    state.db.doc(TDATA_DOC).onSnapshot((snap) => { const d = snap.exists ? snap.data() : null; tmData = d && Array.isArray(d.rows) ? d : null; renderTimer(); }, () => { /* 무시 */ });
  }
  /* PC 페이지가 보드를 읽기 시작하면: 지금 타이머를 한 번 올리고, 기다리던 명령을 실행 */
  function tmFeederReady() {
    tmSave(true);
    if (tmCmdPending && Math.abs(Date.now() - (tmCmdPending.at || 0)) < 20000) tmDo(tmCmdPending.action, Number(tmCmdPending.min));
    tmCmdPending = null;
    if (tm && tm.done && !tm.uploaded) tmUpload(); /* 마감 뒤 올리기 전에 페이지가 닫혔던 경우 */
  }
  function tmFeed(r) {
    if (!tm || tm.done || typeof r.t !== "number" || r.t <= tm.lastT) return; /* 이미 센 줄 (새로고침 뒤 다시 받은 줄) 은 건너뜀 */
    if (r.t > tm.endT) { tmFinish(); return; }
    const ms = typeof r.period_ms === "number" ? r.period_ms : state.period || 100, h = ms / 3600000;
    for (const src of ["hsc", "sdp"]) {
      const f = r.flow && r.flow[src];
      if (f && typeof f.m3h === "number") tm.acc[src].m3 += f.m3h * h;
      /* 교정 점용: 그 시험에 실제로 쓰인 C 와 Re 의 평균 (흐른 양으로 가중) */
      if (f && typeof f.m3h === "number" && typeof f.C === "number" && typeof f.Re === "number") {
        tm.acc[src].cq = (tm.acc[src].cq || 0) + f.C * f.m3h * h;
        tm.acc[src].rq = (tm.acc[src].rq || 0) + f.Re * f.m3h * h;
        tm.acc[src].vq = (tm.acc[src].vq || 0) + f.m3h * h;
      }
      if (f && typeof f.nm3h === "number") tm.acc[src].nm3 += f.nm3h * h;
    }
    if (typeof r.seq === "number") {
      if (tm.lastSeq !== null) { if (r.seq > tm.lastSeq) tm.missing += r.seq - tm.lastSeq - 1; else tm.reboots += 1; }
      tm.lastSeq = r.seq;
    }
    tm.lastT = r.t; tm.n += 1; tm.spanMs += ms;
    tmBin(r);
  }
  const clock = (ms) => { const s = Math.max(0, Math.ceil(ms / 1000)), hh = Math.floor(s / 3600), mm = Math.floor((s % 3600) / 60), ss = s % 60; return (hh ? hh + ":" + z2(mm) : z2(mm)) + ":" + z2(ss); };
  function renderTimer() {
    const now = Date.now();
    if (!state.viewer && tm && !tm.done && now > tm.endT + 5000) tmFinish(); /* 끝 시각 뒤로 줄이 안 와도 (보드 멈춤 등) 마감 */
    const run = !!tm && !tm.done, sending = state.viewer && tmSentAt && now - tmSentAt < 10000;
    const off = state.viewer && !state.db;
    for (const b of $("tm-presets").querySelectorAll("button")) { b.disabled = run || off; b.setAttribute("aria-pressed", Number(b.dataset.min) === tmMin ? "true" : "false"); }
    $("tm-min").disabled = run || off;
    $("tm-start").hidden = run; $("tm-start").textContent = tm ? "다시" : "시작"; $("tm-start").disabled = off || sending;
    $("tm-stop").hidden = !run || now > tm.endT; $("tm-stop").disabled = sending;
    $("tm-clear").hidden = !tm || run; $("tm-clear").disabled = sending;
    const st = $("tm-state");
    if (!tm) {
      st.textContent = "대기"; st.dataset.tone = "";
      $("tm-time").textContent = clock(tmMin * 60000); $("tm-bar").style.width = "0";
      $("tm-span").textContent = "시작을 누르면 그때부터 0.1초 줄마다 더함";
    } else {
      const wrap = run && now > tm.endT;
      st.textContent = run ? (wrap ? "마무리 중" : "재는 중") : tm.stopped ? "끝 · 중간에 멈춤" : "끝";
      st.dataset.tone = run ? "run" : "end";
      $("tm-time").textContent = run ? clock(tm.endT - now) : clock(Math.round((tm.endT - tm.startT) / 1000) * 1000);
      $("tm-bar").style.width = Math.min(100, Math.max(0, ((run ? now : tm.endT) - tm.startT) / Math.max(1, tm.endT - tm.startT) * 100)) + "%";
      $("tm-span").textContent = fmtClock(tm.startT) + " → " + fmtClock(tm.endT) + (run ? (wrap ? " · 마지막 줄 기다리는 중" : "") : " · " + dur(tm.endT - tm.startT));
    }
    const a = tm && tm.acc, hrs = tm && tm.spanMs > 0 ? tm.spanMs / 3600000 : 0;
    $("tm-hsc").textContent = a ? vol(a.hsc.m3) : "—";
    $("tm-hsc-n").textContent = a ? nvol(a.hsc.nm3) : "—";
    $("tm-sdp").textContent = a ? vol(a.sdp.m3) : "—";
    $("tm-sdp-n").textContent = a ? nvol(a.sdp.nm3) : "—";
    $("tm-qh").textContent = hrs ? (a.hsc.m3 / hrs).toFixed(3) + " m³/h" : "—";
    $("tm-qs").textContent = hrs ? (a.sdp.m3 / hrs).toFixed(3) + " m³/h" : "—";
    $("tm-n").textContent = tm ? tm.n.toLocaleString("en-US") + "줄 · " + dur(tm.spanMs) : "—";
    const miss = $("tm-miss");
    if (!tm) { miss.textContent = "—"; miss.className = ""; }
    else {
      const bad = [];
      if (tm.missing) bad.push("빠짐 " + tm.missing.toLocaleString("en-US") + "줄");
      if (tm.reboots) bad.push("재시작 " + tm.reboots + "번");
      miss.textContent = bad.length ? bad.join(" · ") : tm.n ? "빠진 줄 없음" : "줄 기다리는 중";
      miss.title = bad.length ? "그동안은 못 셈" : "";
      miss.className = bad.length ? "warn" : "";
    }
    /* 다른 기기: 명령 보내는 중 · 실패 · PC 페이지가 안 올림 */
    const note = $("tm-note");
    let msg = null, warn = false;
    if (state.viewer) {
      if (tmSendErr) { msg = tmSendErr; warn = true; }
      else if (sending) msg = "PC 페이지에 보내는 중…";
      else if (tmSentAt) { msg = "PC 페이지가 답이 없음. 보드가 꽂힌 PC에서 이 페이지가 열려 있어야 함."; warn = true; }
      else if (run && now - tmPub > 15000) { msg = "PC 페이지에서 " + dur(now - tmPub) + " 동안 소식 없음. 거기서 페이지가 닫혔으면 그동안은 못 셈."; warn = true; }
    }
    if (!msg && tmSaveMsg) { msg = tmSaveMsg; warn = tmSaveWarn; }
    note.hidden = !msg; note.textContent = msg || ""; note.className = "tmr-note" + (warn ? " warn" : "");
    /* 계량기 실제 적산을 넣으면 오차 = (센서 적산 − 계량기) ÷ 계량기 */
    $("tm-meter-row").hidden = !tm;
    const mIn = $("tm-meter"), meter = tm && typeof tm.meterL === "number" && tm.meterL > 0 ? tm.meterL : null;
    if (document.activeElement !== mIn) mIn.value = meter ? String(meter) : "";
    mIn.disabled = !!state.viewer && !state.db;
    $("tm-err-row").hidden = !tm || !meter;
    if (tm && meter) {
      for (const [k, id] of [["hsc", "tm-eh"], ["sdp", "tm-es"]]) {
        const l = tm.acc[k].m3 * 1000, e = (l - meter) / meter * 100;
        $(id).textContent = (e > 0 ? "+" : e < 0 ? "−" : "") + Math.abs(e).toFixed(2) + " %";
        $(id).className = Math.abs(e) < 0.005 ? "" : e > 0 ? "pos" : "neg";
        $(id + "-d").textContent = "차 " + (l - meter >= 0 ? "+" : "−") + Math.abs(l - meter).toFixed(2) + " L · " + l.toFixed(2) + " L";
      }
    }
    $("tm-save-row").hidden = !tm || (!state.mcp && !state.db);
    $("tm-save").disabled = tmSaving || !tm;
    $("tm-save").textContent = tmSaving ? "모으는 중…" : "CSV 저장 · 1초 간격";
    const canCal = !!tm && tm.done && !!meter && !!state.db && !!calPoint();
    $("tm-cal").hidden = !canCal;
    if (canCal) { const had = calPts().some((x) => x.id === String(tm.startT)); $("tm-cal").textContent = had ? "교정 점 고침" : "교정에 넣기"; }
  }

  /* ---- 교정: 계량기 비교 시험 점들로 유출계수 식을 다시 맞춤 ----
     점 = 타이머 시험 하나. 센서별로 그 시험의 적산(l), 그때 쓰인 평균 C(cu), 평균 Re(re) 를 남김.
     그 시험의 '참 C' = cu × 계량기 ÷ 센서 적산 (계량기와 맞으려면 C 가 얼마였어야 하나).
     식은 C = a + b ÷ Re (Re 가 커지면 a 로 수렴). 점마다 기준 한계 u 의 1/u² 로 가중해 맞춤.
     점 목록은 공유 저장소 live/cal (어느 기기에서나 고침). 적용은 보드 PC 페이지가 MCP 서버 set_c_re 를 불러서 함:
     다른 기기는 live/cal-cmd 에 명령을 쓰고, PC 페이지가 실행한 뒤 live/cal-res 에 결과를 남김. */
  const CAL_DOC = "live/cal", CALCMD_DOC = "live/cal-cmd", CALRES_DOC = "live/cal-res", CAL_TOOL = "set_c_re";
  let calDoc = null, calMsg = null, calWarn = false, calBusy = false, calCmdSeen = null, calSentAt = 0, calNowKey = "";
  const calPts = () => (calDoc && Array.isArray(calDoc.pts) ? calDoc.pts : []);
  const cModel = (m, re) => { if (!m || !(re > 0)) return null; let r = re; if (m.re_min) r = Math.max(r, m.re_min); if (m.re_max) r = Math.min(r, m.re_max); return m.model === "inv" ? m.a + m.b / r : m.a + m.b * Math.log10(r); };
  const calU = (x) => (0.2 + (x.q || 0) * 1000 / 3600 * 2) / x.meterL; /* 기준 한계 (비율) */
  const calTrue = (x, k) => { const c = x[k]; return c && c.l > 0 && c.cu > 0 && c.re > 0 && x.meterL > 0 ? c.cu * x.meterL / c.l : null; };
  const calRes = (m, x, k) => { const t = calTrue(x, k), c = t === null ? null : cModel(m, x[k].re); return c === null ? null : (c / t - 1) * 100; };
  function calSetNow(c) {
    const key = JSON.stringify(c || null);
    if (key === calNowKey) return;
    calNowKey = key; state.cal = c; renderCal();
  }
  /* 지금 끝난 타이머 시험을 교정 점으로 */
  function calPoint() {
    const meter = tm && typeof tm.meterL === "number" && tm.meterL > 0 ? tm.meterL : null;
    if (!tm || !meter || !tm.acc) return null;
    const mk = (k) => { const a = tm.acc[k]; return a && a.m3 > 0 && a.vq > 0 && a.vq > a.m3 * 0.98 ? { l: Math.round(a.m3 * 1e6) / 1000, cu: Math.round(a.cq / a.vq * 1e5) / 1e5, re: Math.round(a.rq / a.vq) } : null; };
    const hsc = mk("hsc"), sdp = mk("sdp"), hrs = tm.spanMs / 3600000, main = hsc ? tm.acc.hsc : sdp ? tm.acc.sdp : null;
    if (!main || !(hrs > 0)) return null;
    return { id: String(tm.startT), t0: tm.startT, t1: tm.endT, meterL: meter, q: Math.round(main.m3 / hrs * 1e4) / 1e4, use: true, hsc, sdp, miss: (tm.missing || 0) + (tm.reboots || 0) };
  }
  /* 유출계수는 고른 시험 한 점의 참 C 를 그대로 고정값으로 씀 (inv 식에 b = 0 으로 보냄).
     고른 점은 점 목록과 같은 문서(live/cal 의 one)에 있어 다른 기기에도 같이 보임 */
  const calOne = () => { const id = calDoc && calDoc.one; return calPts().find((x) => x.id === id) || null; };
  function calFit(k) {
    const x = calOne();
    if (!x) return { err: "아래 표에서 시험을 하나 고를 것" };
    const c = calTrue(x, k);
    if (c === null) return { err: "고른 시험에 이 센서 값이 없음" };
    if (!(c > 0.5 && c < 1.05)) return { err: "값이 이상함 (C " + c.toFixed(3) + "). 시험을 확인할 것" };
    return { model: "inv", a: Math.round(c * 1e5) / 1e5, b: 0, re_min: x[k].re };
  }
  const calRms = (m, k) => { const v = calPts().map((x) => calRes(m, x, k)).filter((e) => e !== null); return v.length ? Math.sqrt(v.reduce((s2, e) => s2 + e * e, 0) / v.length) : null; };
  const calEq = (m) => (!m ? "고정 C" : m.model === "inv" && m.b === 0 ? "C = " + m.a.toFixed(4) + " 고정" : m.model === "inv" ? "C = " + m.a.toFixed(4) + (m.b < 0 ? " − " : " + ") + Math.abs(m.b).toFixed(1) + " ÷ Re" : "C = " + m.a.toFixed(4) + " + " + m.b.toFixed(4) + " × log₁₀Re");
  const calSame = (x, y) => !!x && !!y && x.model === (y.model || "log") && Math.abs(x.a - y.a) < 2e-5 && Math.abs(x.b - y.b) < 0.02 && Math.abs((x.re_min || 0) - (y.re_min || 0)) < 1;
  const pct = (e) => { if (e === null) return "—"; const r = Number(e.toFixed(2)); return (r > 0 ? "+" : r < 0 ? "−" : "") + Math.abs(r).toFixed(2) + " %"; };
  function calWrite(pts) {
    if (!state.db) return;
    calPut({ pts });
  }
  function calPut(part) {
    if (!state.db) return;
    calDoc = Object.assign({}, calDoc || {}, part, { pub: Date.now() }); renderCal();
    state.db.doc(CAL_DOC).set(calDoc).catch((e) => { calMsg = e && (e.code === "not_granted" || e.code === "invalid_argument") ? "이 계정은 교정 점을 고칠 권한이 없음" : "교정 점을 못 올림"; calWarn = true; renderCal(); });
  }
  function calAddFromTimer() {
    const x = calPoint();
    if (!x) return;
    const pts = calPts().filter((y) => y.id !== x.id); pts.push(x);
    const first = !calOne();
    calMsg = first ? "교정 점으로 넣고 이 시험을 고름. 아래 교정 표에서 새 식을 확인하고 적용하면 됨." : "교정 점으로 넣음. 이 시험으로 정하려면 아래 교정 표에서 고르고 적용하면 됨."; calWarn = false;
    calPut(first ? { pts, one: x.id } : { pts }); renderTimer();
  }
  function renderCal() {
    const now = state.cal && state.cal.C_re ? state.cal.C_re : null;
    const el = $("cal-now"); el.textContent = "지금 식  ";
    for (const [k, nm] of [["hsc", "HSC"], ["sdp", "SDP810"]]) {
      const m = now && now[k], b = document.createElement("b");
      b.textContent = nm + " " + calEq(m) + (m && m.re_min ? " (Re " + Math.round(m.re_min).toLocaleString("en-US") + (m.b === 0 ? "에서 맞춤)" : " 아래는 끝 값)") : "");
      el.append(b, k === "hsc" ? "  ·  " : "");
    }
    if (state.cal && state.cal.at) el.append("  ·  " + String(state.cal.at).replace("T", " ") + " 적용");
    const one = calOne();
    const fits = { hsc: calFit("hsc"), sdp: calFit("sdp") };
    const tb = $("cal-rows"); tb.textContent = "";
    const pts = calPts().slice().sort((x, y) => (x.q || 0) - (y.q || 0));
    if (!pts.length) { const tr = document.createElement("tr"), td = document.createElement("td"); td.className = "empty"; td.colSpan = 11; td.textContent = calDoc ? "아직 교정 점이 없음" : state.db ? "교정 점을 불러오는 중" : "이 화면에서는 교정 점을 못 읽음"; tr.append(td); tb.append(tr); }
    for (const x of pts) {
      const tr = document.createElement("tr"), u = calU(x) * 100;
      if (one) tr.className = one.id === x.id ? "pick" : "off";
      const cell = (txt, cls, title) => { const td = document.createElement("td"); td.textContent = txt; if (cls) td.className = cls; if (title) td.title = title; tr.append(td); return td; };
      const c0 = document.createElement("td"), cb = document.createElement("input");
      cb.type = "radio"; cb.name = "cal-one"; cb.checked = !!one && one.id === x.id; cb.disabled = !state.db; cb.setAttribute("aria-label", "이 시험의 값으로 C 를 정함");
      cb.addEventListener("change", () => { if (cb.checked) calPut({ one: x.id }); });
      c0.append(cb); tr.append(c0);
      const d0 = x.t0 ? new Date(x.t0) : null;
      cell(x.label || (d0 ? (d0.getMonth() + 1) + "/" + d0.getDate() + " " + z2(d0.getHours()) + ":" + z2(d0.getMinutes()) + (x.t1 ? "–" + fmtClock(x.t1).slice(0, 5) : "") : "—") + (x.miss ? " · 빠진 줄 있음" : ""), "", x.note || "");
      cell(typeof x.q === "number" ? x.q.toFixed(2) : "—", "pv");
      const re = (x.hsc && x.hsc.re) || (x.sdp && x.sdp.re) || null;
      cell(re ? Math.round(re).toLocaleString("en-US") : "—", "", x.hsc && x.sdp ? "HSC " + x.hsc.re + " · SDP810 " + x.sdp.re : "");
      cell(String(x.meterL));
      cell("±" + u.toFixed(1) + " %");
      for (const k of ["hsc", "sdp"]) {
        const e0 = calRes(now && now[k], x, k), f = fits[k], e1 = f.err ? null : calRes(f, x, k);
        cell(pct(e0), e0 !== null && Math.abs(e0) > Math.max(1.5, 2 * u) ? "bad" : "");
        cell(pct(e1), e1 !== null && Math.abs(e1) > Math.max(1.5, 2 * u) ? "sus" : "", e1 !== null && Math.abs(e1) > Math.max(1.5, 2 * u) ? "기준 한계의 2배를 넘음. 계량기 읽기나 시작 · 끝 맞춤이 어긋났을 수 있음" : "");
      }
      const cx = document.createElement("td"), bx = document.createElement("button");
      bx.type = "button"; bx.className = "x"; bx.textContent = "지움"; bx.disabled = !state.db;
      bx.addEventListener("click", () => { if (bx.dataset.arm !== "1") { bx.dataset.arm = "1"; bx.textContent = "정말 지움"; setTimeout(() => { bx.dataset.arm = ""; bx.textContent = "지움"; }, 4000); return; } calWrite(calPts().filter((y) => y.id !== x.id)); });
      cx.append(bx); tr.append(cx);
      tb.append(tr);
    }
    const ft = $("cal-foot"); ft.textContent = "";
    if (pts.length) {
      const tr = document.createElement("tr");
      const cell = (txt, span) => { const td = document.createElement("td"); td.textContent = txt; if (span) td.colSpan = span; tr.append(td); };
      cell("모든 점의 오차 크기 (제곱평균)", 6);
      for (const k of ["hsc", "sdp"]) { const r0 = calRms(now && now[k], k), r1 = fits[k].err ? null : calRms(fits[k], k); cell(r0 === null ? "—" : r0.toFixed(2) + " %"); cell(r1 === null ? "—" : r1.toFixed(2) + " %"); }
      cell(""); ft.append(tr);
    }
    const nw = $("cal-new"); nw.textContent = "새 식  ";
    let any = false, changed = false;
    for (const [k, nm] of [["hsc", "HSC"], ["sdp", "SDP810"]]) {
      const f = fits[k], b = document.createElement("b");
      b.textContent = nm + " " + (f.err ? f.err : calEq(f) + " (Re " + Math.round(f.re_min).toLocaleString("en-US") + " 시험)");
      b.style.fontWeight = f.err ? "400" : "600";
      nw.append(b, k === "hsc" ? "  ·  " : "");
      if (!f.err) { any = true; if (!calSame(f, now && now[k])) changed = true; }
    }
    const sending = calSentAt && Date.now() - calSentAt < 15000;
    const btn = $("cal-apply");
    btn.disabled = !any || !changed || calBusy || sending || (!state.mcp && !state.db);
    btn.textContent = calBusy || sending ? "적용하는 중…" : any && !changed ? "지금 식과 같음" : "새 식 적용";
    const msg = $("cal-msg"); msg.hidden = !calMsg; msg.textContent = calMsg || ""; msg.className = "tmr-note" + (calWarn ? " warn" : "");
  }
  function calErrText(e) {
    const code = e && e.code;
    if (code === "approval_required" || code === "cancelled" || code === "not_in_manifest" || code === "not_granted") return "보드 PC의 Claude 앱에서 '교정값 바꾸기(set_c_re)' 허용이 필요함. PC에서 이 페이지의 '새 식 적용'을 한 번 누르고 허용하면 그다음부터는 다른 기기에서도 됨.";
    if (code === "server_not_connected" || code === "server_unavailable") return "센서 서버에 닿지 않아 적용 못 함.";
    return "적용 못 함: " + ((e && e.message) || code || "알 수 없는 오류");
  }
  /* 보드 PC 페이지: MCP 서버에 센서별로 식을 써 넣음 */
  async function calDo(fits) {
    if (calBusy) return;
    calBusy = true; calMsg = null; renderCal();
    let res;
    try {
      let last = null;
      for (const k of ["hsc", "sdp"]) {
        const f = fits && fits[k];
        if (!f || f.model !== "inv" || typeof f.a !== "number" || typeof f.b !== "number" || !(f.re_min > 0)) continue;
        const r = await state.mcp.callTool(SERVER, CAL_TOOL, { sensor: k, model: f.model, a: f.a, b: f.b, re_min: f.re_min, re_max: 0, note: "교정 표 한 점 고정" });
        if (r && r.payload && r.payload.C_re) last = r.payload;
      }
      if (last) calSetNow(last);
      res = { ok: true, at: Date.now(), msg: "새 식을 적용함. 지금부터 들어오는 줄은 새 식으로 계산됨 (그 전 기록은 그대로)." };
    } catch (e) { res = { ok: false, at: Date.now(), msg: calErrText(e) }; }
    calBusy = false; calMsg = res.msg; calWarn = !res.ok; renderCal();
    if (state.db && state.canWrite) state.db.doc(CALRES_DOC).set(res).catch(() => { /* 결과 알림을 못 올려도 적용은 된 것 */ });
  }
  function calApply() {
    const fits = {};
    for (const k of ["hsc", "sdp"]) { const f = calFit(k); if (!f.err) fits[k] = f; }
    if (!Object.keys(fits).length) return;
    if (tmFeeder()) { calDo(fits); return; }
    if (!state.db) return;
    calSentAt = Date.now(); calMsg = "보드 PC 페이지에 보내는 중…"; calWarn = false;
    const id = Date.now().toString(36) + Math.random().toString(36).slice(2, 8);
    state.db.doc(CALCMD_DOC).set({ id, at: Date.now(), fits }).catch(() => { calSentAt = 0; calMsg = "명령을 못 보냄"; calWarn = true; renderCal(); });
    setTimeout(() => { if (calSentAt && Date.now() - calSentAt >= 15000) { calSentAt = 0; calMsg = "보드 PC 페이지가 답이 없음. 보드가 꽂힌 PC에서 이 페이지가 열려 있어야 함."; calWarn = true; renderCal(); } }, 15500);
    renderCal();
  }
  function subscribeCal() {
    state.db.doc(CAL_DOC).onSnapshot((snap) => { const d = snap.exists ? snap.data() : null; calDoc = d && Array.isArray(d.pts) ? d : { pts: [] }; renderCal(); renderTimer(); }, () => { renderCal(); });
    state.db.doc(CALCMD_DOC).onSnapshot((snap) => {
      const d = snap.exists ? snap.data() : null;
      if (!d || typeof d.id !== "string" || d.id === calCmdSeen) return;
      const first = calCmdSeen === null;
      calCmdSeen = d.id;
      if (first && !(Math.abs(Date.now() - (d.at || 0)) < 20000)) return; /* 페이지를 열 때 남아 있던 옛 명령은 무시 */
      if (tmFeeder()) calDo(d.fits);
    }, () => { /* 무시 */ });
    state.db.doc(CALRES_DOC).onSnapshot((snap) => {
      const d = snap.exists ? snap.data() : null;
      if (!d || !calSentAt || !(d.at >= calSentAt - 5000)) return;
      calSentAt = 0; calMsg = d.msg || (d.ok ? "적용함" : "적용 못 함"); calWarn = !d.ok; renderCal();
    }, () => { /* 무시 */ });
  }
  /* 타이머 구간 CSV 저장. 형식은 다른 계측기 내보내기(telemetry__….csv)와 같게:
     Datetime (Asia/Seoul), Pressure (Pa)=ABP2 정압, Flow 칸은 센서가 둘이라 Flow HSC (lph) · Flow SDP810 (lph) 로 나눔(L/h), Internal Temperature (C)=가스 온도(DS18B20, 없으면 SDP810 → HSC 칩 온도),
     External Temperature (C)=주변 온도(BME280). 나머지 칸(배터리 · 태양광 · RSSI)은 이 장비에 없어 비움. 최신 줄이 맨 위, 줄바꿈 CRLF.
     값은 PC 페이지가 타이머를 셀 때 받은 0.1초 줄을 1초 칸으로 평균한 것(없으면 MCP 서버 get_range 로 수집기 CSV 에서). 다른 기기는 PC 페이지가 30초마다 · 끝날 때 올리는 live/timer-data 를 씀. */
  const TDATA_DOC = "live/timer-data", RANGE_TOOL = "get_range";
  const CSV_HEAD = ["Datetime (Asia/Seoul)", "Pressure (Pa)", "Flow HSC (lph)", "Flow SDP810 (lph)", "Internal Temperature (C)", "External Temperature (C)", "Battery Voltage (V)", "Battery Amperage (A)", "Solar Voltage (V)", "RSSI (dBm)"];
  let tmData = null, tmSaving = false, tmSaveMsg = null, tmSaveWarn = false;
  /* 서버에서 [startT, endT) 를 step 초 칸으로: [t_ms, n, abp2, temp, fh, fs, 주변 온도] 줄들 */
  async function tmFetchRange(t0, t1, step) {
    const out = [];
    let from = t0;
    for (let guard = 0; guard < 200 && from < t1; guard++) {
      const r = await state.mcp.callTool(SERVER, RANGE_TOOL, { start_ms: from, end_ms: t1, step_s: step }, { cache: { refresh: true } });
      const p = r && r.payload;
      if (!p || !Array.isArray(p.rows)) throw { code: "upstream_error", message: "기록 응답 형식이 예상과 다름" };
      for (const x of p.rows) out.push([x[0], x[1], x[2], x[5], x[6], x[7], typeof x[11] === "number" ? x[11] : null]);
      if (!p.next_ms) break;
      from = p.next_ms;
    }
    return out;
  }
  /* PC 페이지가 타이머를 셀 때 받는 0.1초 줄로 1초 칸을 바로 만듦 (서버 조회 · 수집기 없이도 됨).
     칸: [t_ms, n, abp2 합, abp2 개수, 가스 온도 합, 개수, HSC 유량 합, 개수, SDP810 유량 합, 개수, 주변 온도 합, 개수]. 새로고침해도 이어지게 브라우저에 저장. */
  const TB_KEY = "bench.timer.bins", TB_LEN = 12;
  let tmBins = null; /* { startT, m: Map(sec → 칸) } */
  try { const v = JSON.parse(localStorage.getItem(TB_KEY) || "null"); if (v && tm && v.startT === tm.startT && Array.isArray(v.b)) tmBins = { startT: v.startT, m: new Map(v.b.map((x) => [x[0] / 1000, x])) }; } catch (e) { /* 저장소 없음 */ }
  let tmBinsSavedAt = 0;
  function tmBinsSave(force) {
    const now = Date.now();
    if (!force && now - tmBinsSavedAt < 5000) return;
    tmBinsSavedAt = now;
    try { if (tmBins) localStorage.setItem(TB_KEY, JSON.stringify({ startT: tmBins.startT, b: [...tmBins.m.values()] })); else localStorage.removeItem(TB_KEY); } catch (e) { /* 저장 안 돼도 됨 */ }
  }
  function tmBin(r) {
    if (!tmBins || tmBins.startT !== tm.startT) tmBins = { startT: tm.startT, m: new Map() };
    const s = Math.floor(r.t / 1000);
    let b = tmBins.m.get(s);
    if (!b) tmBins.m.set(s, (b = [s * 1000, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]));
    while (b.length < TB_LEN) b.push(0); /* 주변 온도 칸이 없던 판에서 저장한 칸 */
    b[1] += 1;
    const add = (i, v) => { if (typeof v === "number" && isFinite(v)) { b[i] += v; b[i + 1] += 1; } };
    add(2, r.abp2 && r.abp2.ok ? r.abp2.pa : null);
    const gt = r.flow && r.flow.t; /* 계산에 쓴 가스 온도 (DS18B20, 없으면 서버가 고른 다른 센서) */
    add(4, gt && typeof gt.c === "number" ? gt.c : r.sdp && r.sdp.ok ? r.sdp.c : r.hsc && r.hsc.ok ? r.hsc.c : null);
    add(10, r.bme && r.bme.ok ? r.bme.c : null);
    add(6, r.flow && r.flow.hsc ? r.flow.hsc.m3h : null);
    add(8, r.flow && r.flow.sdp ? r.flow.sdp.m3h : null);
  }
  /* 칸 → 저장용 줄 [t_ms, n, abp2, 가스 온도, fh, fs, 주변 온도] (평균). step 초로 다시 묶을 수 있음 */
  function tmBinRows(step) {
    if (!tmBins || !tm || tmBins.startT !== tm.startT) return null;
    const m = new Map();
    for (const b of tmBins.m.values()) {
      const k = Math.floor(b[0] / 1000 / step) * step * 1000;
      const a = m.get(k);
      if (!a) { const c = b.slice(); while (c.length < TB_LEN) c.push(0); m.set(k, c); }
      else for (let i = 1; i < b.length; i++) a[i] += b[i];
    }
    const r5 = (s, n) => (n ? Math.round((s / n) * 100000) / 100000 : null);
    return [...m.values()].sort((x, y) => x[0] - y[0]).map((a) => [(a[0] = Math.floor(a[0] / 1000 / step) * step * 1000), a[1], r5(a[2], a[3]), r5(a[4], a[5]), r5(a[6], a[7]), r5(a[8], a[9]), r5(a[10], a[11])]);
  }
  /* PC 페이지: 구간 기록을 공유 저장소에 올려 다른 기기도 저장할 수 있게. 재는 동안 30초마다, 끝나면 한 번 더.
     1시간 이하는 1초 칸, 넘으면 1분 칸(문서 크기 때문). 1초 칸이 없으면(이 판 전에 시작한 타이머) 서버 기록 조회로. */
  let tmUpBusy = false, tmUpAt = 0;
  async function tmUpload() {
    if (!tm || tm.uploaded || tmUpBusy || !tmFeeder() || !state.db || !state.canWrite) return;
    const t = tm, step = t.endT - t.startT <= 3600000 ? 1 : 60;
    tmUpBusy = true; tmUpAt = Date.now();
    try {
      let rows = tmBinRows(step);
      if (!rows || !rows.length) rows = t.done ? await tmFetchRange(t.startT, t.endT, step) : [];
      if (!rows.length) return;
      await state.db.doc(TDATA_DOC).set({ startT: t.startT, endT: t.endT, done: !!t.done, step, rows, pub: Date.now() });
      if (tm === t && t.done) { t.uploaded = true; tmSave(true); }
    } catch (e) { /* 30초 뒤 다시 (applyHistory 에서) */ }
    finally { tmUpBusy = false; }
  }  const kst = (ms) => { const d = new Date(ms + 9 * 3600000); return d.getUTCFullYear() + "-" + z2(d.getUTCMonth() + 1) + "-" + z2(d.getUTCDate()) + "T" + z2(d.getUTCHours()) + ":" + z2(d.getUTCMinutes()) + ":" + z2(d.getUTCSeconds()) + "." + z2(d.getUTCMilliseconds(), 3) + "+09:00"; };
  const kstName = (ms) => { const s = kst(ms); return s.slice(0, 10).replace(/-/g, "_") + "_" + s.slice(11, 13) + s.slice(14, 16) + s.slice(17, 19); };
  function tmCsv(rows) {
    const lines = [CSV_HEAD.join(",")], lph = (v) => (typeof v === "number" ? Math.round(v * 1000) : "");
    for (let i = rows.length - 1; i >= 0; i--) {
      const r = rows[i];
      lines.push([kst(r[0]), typeof r[2] === "number" ? Math.round(r[2]) : "", lph(r[4]), lph(r[5]), typeof r[3] === "number" ? r[3].toFixed(3) : "", typeof r[6] === "number" ? r[6].toFixed(3) : "", "", "", "", ""].join(","));
    }
    /* 맨 아래 빈 줄 하나 두고 구간 요약: 센서 적산(타이머가 더한 값) · 계량기 실제 · 차 · 오차. 엑셀에서 안 깨지게 칸 이름은 영어(파일에 BOM 없음) */
    if (tm && tm.acc) {
      const meter = typeof tm.meterL === "number" && tm.meterL > 0 ? tm.meterL : null;
      const hl = tm.acc.hsc.m3 * 1000, sl = tm.acc.sdp.m3 * 1000;
      const sg = (v, d) => (v >= 0 ? "+" : "-") + Math.abs(v).toFixed(d);
      const t1 = tm.done ? tm.endT : Math.min(tm.endT, Date.now());
      lines.push("", ["Summary", kst(tm.startT), kst(t1)].join(","), "Item,HSC,SDP810",
        ["Sensor total (L)", hl.toFixed(2), sl.toFixed(2)].join(","),
        ["Meter actual (L)", meter === null ? "" : meter, meter === null ? "" : meter].join(","),
        ["Difference (L)", meter === null ? "" : sg(hl - meter, 2), meter === null ? "" : sg(sl - meter, 2)].join(","),
        ["Error (%)", meter === null ? "" : sg((hl - meter) / meter * 100, 2), meter === null ? "" : sg((sl - meter) / meter * 100, 2)].join(","));
    }
    return lines.join("\r\n") + "\r\n";
  }
  async function tmSaveCsv() {
    if (!tm || tmSaving) return;
    const step = 1; let coarse = false;
    tmSaving = true; tmSaveMsg = "기록 모으는 중…"; tmSaveWarn = false; renderTimer();
    try {
      const t1 = tm.done ? tm.endT : Math.min(tm.endT, Date.now());
      let rows;
      let partial = false;
      if (state.mcp && !state.viewer) {
        rows = tmBinRows(step);
        if (!rows || !rows.length) rows = await tmFetchRange(tm.startT, t1, step);
      } else {
        const d = tmData;
        if (!d || d.startT !== tm.startT) throw { code: "no_data", message: "PC 페이지가 아직 이 구간을 안 올림 (재는 동안 30초마다 올라옴). 보드가 꽂힌 PC에서 페이지가 열려 있어야 함." };
        rows = d.rows; coarse = d.step > step; partial = !d.done; /* 1시간 넘는 구간은 공유 저장소에 1분 칸으로만 올라감 */
      }
      if (!rows.length) throw { code: "no_data", message: "이 구간의 기록이 없음 (수집기가 꺼져 있었을 수 있음)." };
      const dl = window.claude && typeof window.claude.use === "function" ? await window.claude.use("downloads") : null;
      if (!dl) throw { code: "unavailable", message: "이 화면에서는 파일 저장이 안 됨." };
      const a = kst(tm.startT), b = kst(t1), hm = (s) => s.slice(11, 13) + s.slice(14, 16);
      const name = "벤투리_" + a.slice(0, 10) + "_" + hm(a) + "-" + (b.slice(0, 10) === a.slice(0, 10) ? "" : b.slice(0, 10) + "_") + hm(b) + ".csv"; /* 예: 벤투리_2026-11-20_1215-1220.csv */
      await dl.save({ filename: name, data: tmCsv(rows) });
      tmSaveMsg = rows.length.toLocaleString("en-US") + "줄 저장함" + (partial ? " (재는 중이라 지금까지 올라온 것만)" : "") + (coarse ? " (1시간 넘는 구간이라 다른 기기에서는 1분 간격. 1초 간격은 보드 PC에서 저장)" : ""); tmSaveWarn = false;
    } catch (e) {
      const code = e && e.code;
      tmSaveMsg = code === "declined" ? null : (e && e.message) || "저장 못 함"; tmSaveWarn = code !== "declined";
    } finally { tmSaving = false; renderTimer(); }
  }

  /* 기록 방식: 서버에 쌓인 줄 중 지난번 다음 것만 받아 옴 */
  function applyHistory(result) {
    const h = result && result.payload;
    if (!h || typeof h !== "object" || !Array.isArray(h.samples)) { onError({ code: "upstream_error", message: "기록 응답 형식이 예상과 다름" }); return; }
    if (state.viewer) return;
    state.feeding = true;
    if (typeof h.latest_id === "number" && h.latest_id < state.lastId) { state.lastId = 0; state.series = emptySeries(); } /* 서버가 새로 켜짐 */
    let latest = null;
    for (const s of h.samples) {
      if (!s || typeof s.id !== "number" || s.id <= state.lastId || !s.abp2 || !s.hsc) continue;
      state.lastId = s.id;
      const r = { t: typeof s.t === "number" ? s.t : Date.now(), seq: s.seq, abp2: s.abp2, hsc: s.hsc, sdp: s.sdp || null, bme: s.bme || null, ds: s.ds || null, flow: s.flow || null, period_ms: s.period_ms, read_us: s.read_us };
      addSample(r);
      tmFeed(r);
      latest = r;
    }
    if (tm) { if (!tm.done) { tmSave(); tmBinsSave(); } if (!tm.uploaded && Date.now() - tmUpAt > 30000) tmUpload(); renderTimer(); } /* 끝난 타이머는 마감 때 한 번 올렸으니 다시 안 올림. 구간 기록을 못 올렸으면 30초마다 다시 */
    if ("totals" in h) state.totals = h.totals;
    state.logger = h.logger || null;
    if (h.cal) calSetNow(h.cal);
    if (latest) {
      state.last = Object.assign({}, latest, { raw: typeof h.raw === "string" ? h.raw : "" });
      applyTiming(state.last);
      state.seenSeq = latest.seq;
    }
    if (h.error && !latest) {
      banner({ tone: "warn", title: "보드 줄이 안 들어오는 중", hint: String(h.error) });
      setConn("stale", state.last ? "마지막 " + fmtTime(state.last.t) : "기다리는 중");
    } else if (state.last) {
      $("banner").hidden = true;
      const age = Date.now() - state.last.t;
      const slow = age > Math.max(5000, 3 * (state.last.period_ms || 1000));
      setConn(slow ? "stale" : "live", (slow ? "멈춤 · 마지막 " : "읽음 ") + fmtTime(state.last.t));
    }
    renderAll();
    if (latest) publishShared(state.last, latest.t);
  }

  async function readOnce() {
    if (!state.mcp || state.busy) return;
    state.busy = true; $("refresh").disabled = true;
    try {
      if (state.mode === "legacy" && Date.now() - (state.legacyAt || 0) > 15000) state.mode = "history"; /* 서버가 늦게 떠서 내려왔을 수 있으니 다시 시도 */
      if (state.mode === "history") {
        try {
          /* 평소엔 1초마다 10줄쯤 옴(300이면 넉넉). 창이 가려져 브라우저가 호출을 늦추면 그 사이 줄이 300을 넘으니, 20초 넘게 밀렸으면 크게 받음 */
          const behind = state.lastOkAt && Date.now() - state.lastOkAt > 20000 && !state.catchFail;
          state.catching = !!behind;
          const r = await state.mcp.callTool(SERVER, HIST_TOOL, { after_id: state.lastId, limit: state.lastId ? (behind ? FIRST_FETCH : 300) : state.firstFetch }, { cache: { refresh: true } });
          state.denied = false; state.histOk = true; state.lastOkAt = Date.now(); state.catchFail = false;
          applyHistory(r);
          return;
        } catch (e) {
          if (state.catching) state.catchFail = true; /* 크게 받기가 실패하면 다음엔 평소 크기로 */
          if (state.histOk || AUTHZ.includes(e && e.code)) throw e;
          /* 첫 요청이 너무 커서 실패했을 수 있음 (3000줄이면 앱 다리를 못 넘음): 작게 한 번 더 */
          if (state.firstFetch > 300) { state.firstFetch = 300; return; }
          /* 그래도 안 되면 서버가 예전 판(get_history 없음): 한 번 읽기 방식으로 내려감. 이 방식은 적산을 못 받음 */
          state.mode = "legacy"; state.legacyAt = Date.now();
        }
      }
      const r = await state.mcp.callTool(SERVER, TOOL, undefined, { cache: { refresh: true } });
      state.denied = false;
      apply(r);
    } catch (e) { onError(e); }
    finally { state.busy = false; $("refresh").disabled = !state.mcp; }
  }

  function stopLive() { if (state.timer) { clearTimeout(state.timer); state.timer = null; } }
  function scheduleLive() {
    stopLive();
    if (!state.live || state.denied || !state.mcp) return;
    /* 호출에 걸린 시간을 빼서 호출 시작 간격이 liveGapMs 가 되게 함 */
    state.timer = setTimeout(async () => {
      const t0 = Date.now();
      await readOnce();
      state.callMs = Date.now() - t0;
      scheduleLive();
    }, Math.max(100, liveGapMs - (state.callMs || 0)));
  }

  async function boot() {
    hookChart(); hookBrush();
    for (const k of KEYS) $("ch-" + k).addEventListener("click", () => {
      state.sel = k; state.hover = null; tipEl.hidden = true;
      try { localStorage.setItem("bench.sel", k); } catch (e) { /* 저장 안 돼도 됨 */ }
      renderAll();
    });
    for (const b of $("view-ranges").querySelectorAll("button")) b.addEventListener("click", () => {
      state.view = { follow: true, span: Number(b.dataset.span) }; state.hover = null;
      renderFocusHead(); redraw();
    });
    const setMin = (v) => { if (!(v > 0)) return; tmMin = Math.min(1440, v); try { localStorage.setItem("bench.timer.min", String(tmMin)); } catch (e) { /* 저장 안 돼도 됨 */ } renderTimer(); };
    $("tm-min").value = String(tmMin);
    for (const b of $("tm-presets").querySelectorAll("button")) b.addEventListener("click", () => { $("tm-min").value = b.dataset.min; setMin(Number(b.dataset.min)); });
    $("tm-min").addEventListener("input", () => setMin(Number($("tm-min").value)));
    $("tm-start").addEventListener("click", () => { setMin(Number($("tm-min").value) || tmMin); tmPress("start", tmMin); });
    $("tm-stop").addEventListener("click", () => tmPress("stop"));
    $("tm-clear").addEventListener("click", () => tmPress("clear"));
    $("tm-save").addEventListener("click", tmSaveCsv);
    $("tm-cal").addEventListener("click", calAddFromTimer);
    $("cal-apply").addEventListener("click", calApply);
    $("tm-meter").addEventListener("change", () => { const v = Number($("tm-meter").value); tmPress("meter", v > 0 ? v : 0); });
    $("tm-meter").addEventListener("keydown", (e) => { if (e.key === "Enter") $("tm-meter").blur(); });

    setInterval(renderTimer, 250);
    renderTimer();
    if (window.ResizeObserver) new ResizeObserver(() => redraw()).observe($("chart"));
    else window.addEventListener("resize", redraw);
    const mq = window.matchMedia && window.matchMedia("(prefers-color-scheme: dark)");
    if (mq && mq.addEventListener) mq.addEventListener("change", redraw);
    new MutationObserver(redraw).observe(document.documentElement, { attributes: true, attributeFilter: ["data-theme"] });
    if (document.fonts && document.fonts.ready) document.fonts.ready.then(redraw);
    renderAll();
    $("refresh").addEventListener("click", async () => { state.denied = false; await readOnce(); scheduleLive(); });
    $("live").addEventListener("click", () => {
      state.live = !state.live;
      $("live").textContent = state.live ? gapLabel() : "실시간 꺼짐";
      if (state.live) { state.denied = false; scheduleLive(); } else stopLive();
      renderAll();
    });
    const claude = window.claude;
    if (!claude || typeof claude.use !== "function") {
      setConn("offline", "뷰어 밖");
      banner({ tone: "bad", title: "Claude 뷰어 밖에서 열림", hint: "이 페이지는 Claude 에서 아티팩트로 열어야 값이 보임." });
      return;
    }
    /* 공유 저장소는 누구나 구독함. 보드를 직접 읽는 건 페이지 주인만 시도함(다른 사람에게 허용 창이 뜨지 않게). */
    const [db, user] = await Promise.all([claude.use("db"), claude.use("user")]);
    state.db = db;
    if (db) { subscribeShared(); subscribeTimer(); subscribeCal(); } else renderCal();
    let owner = true;
    if (user) { try { owner = await user.isOwner(); } catch (e) { owner = true; } }
    if (!owner) { enterViewer(); return; }
    const mcp = await claude.use("mcp");
    if (!mcp) { enterViewer(); return; }
    state.mcp = mcp;
    setConn("stale", "읽는 중");
    renderAll();
    await readOnce();
    tmFeederReady();
    scheduleLive();
  }
  boot();
  return { show: () => { try { redraw(); } catch (e) { /* 아직 안 그려짐 */ } } };
}
