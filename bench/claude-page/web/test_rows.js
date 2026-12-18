#!/usr/bin/env node
/* 페이지 줄 합치기 · 묶음 판정 시험 (12/1 검수 c-5 · enBatch) — meter.tpl.html 에서 그 함수만 떼어 돌림.
 *   node bench/claude-page/web/test_rows.js
 * ① 한 POST 로 온 LTE 묶음 6줄(같은 rx_ms)이 한 줄로 뭉치지 않음 ② 같은 보고가 다른 길로 오면 한 줄 · 도착 시각이 붙은 판으로
 * ③ 시간당 LTE 1줄뿐이어도 묶음 빌드로 봄 (수신기 track.lte.hourly · 없으면 가진 1분 보고로) ④ 켜 둔 채 매분이면 아님
 * ⑤-2 기록 시각 고르기 (12/17): 믿는 줄은 unix_s, 시각 안 맞춤 표시 · 앞선 시각 · 너무 옛 시각 · 시각 없는 줄은 도착 시각 · 늦게 온 옛 묶음도 기록 순으로
 * ⑤-3 받는 간격 판정 (12/17): 한 시간 묶음 판은 75분까지 '멈춤' 아님 · 매분 판은 2분 30초 · 줄이 모자라면 수신기 track 으로
 * ⑤-4 판 설정: PCB3_3 은 lora: false — LTE 전용 판에서 바꿔 쓰는 글(data-lte)에 LoRa 말이 없음
 * ⑤-5 시각 고침 (12/17 둘째 묶음): 서버가 고친 기록 시각 unix_fix_s 를 그 줄의 기록 시각으로 (시각 안 맞춤 표시가 있어도) · 나중에 고쳐진 줄은 새 판으로
 * ⑤-6 서버가 준 예상 간격 expect_gap_s 로 '다음 묶음 기다림' · 멈춤 판정 · 연락 상태 contact (늦음 · 끊김)이 이김 ⑤-7 '할 일' 탭에서는 판 밖의 칸을 숨김 */
"use strict";
const fs = require("fs"), path = require("path"), assert = require("assert");
const src = fs.readFileSync(path.join(__dirname, "meter.tpl.html"), "utf8");
const cut = (a, b) => { const i = src.indexOf(a), j = src.indexOf(b, i); assert(i >= 0 && j > i, "못 찾음: " + a); return src.slice(i, j); };
const merge = cut("  const rowKey", "  /* 서버 · 공유 문서의");
const batch = cut("  const EN_BATCH_GAP_MS", "  const fmtDT");
const state = { dev: null };
const { mergeRows, enBatch, recOk, rowT, byRec, seqMiss, rxPlan, recFixed, recS, rxState, RX_PILL, RX_WORD, rxNext } = new Function("state", merge + batch + "\nreturn { mergeRows, enBatch, recOk, rowT, byRec, seqMiss, rxPlan, recFixed, recS, rxState, RX_PILL, RX_WORD, rxNext };")(state);

const T = 1_800_000_000_000, MIN = 60000;
const row = (seq, rx, via, extra) => Object.assign({ rx_ms: rx, seq, unix_s: Math.floor((T + seq * MIN) / 1000), via, [via + "_ms"]: rx }, extra);

/* ① 묶음 6줄 · 같은 rx_ms */
const post = T + 200 * MIN;
let min = mergeRows([], [101, 102, 103, 104, 105, 106].map((s) => row(s, post, "lte")), 240);
assert.deepStrictEqual(min.map((r) => r.seq), [101, 102, 103, 104, 105, 106]);
/* 다음 읽기에 같은 줄이 또 와도 그대로 */
min = mergeRows(min, [row(103, post, "lte")], 240);
assert.strictEqual(min.length, 6);
/* ② LoRa 로 먼저 온 #100 이 한 시간 뒤 LTE 묶음에 또 실림 → 수신기가 같은 줄에 lte_ms 만 보탬 (rx_ms 는 그대로) */
min = mergeRows(min, [row(100, T + 100 * MIN, "lora")], 240);
min = mergeRows(min, [row(100, T + 100 * MIN, "lora", { lte_ms: post })], 240);
assert.strictEqual(min.filter((r) => r.seq === 100).length, 1);
assert.strictEqual(min[0].seq, 100);
assert.strictEqual(min[0].lte_ms, post);
/* 순번이 같아도 보고 시각이 다르면 다른 기록 (순번 다시 셈) */
min = mergeRows(min, [Object.assign(row(101, post + MIN, "lora"), { unix_s: 1 })], 240);
assert.strictEqual(min.filter((r) => r.seq === 101).length, 2);
/* 빠른 보고: 순번 + 받은 시각 */
let live = mergeRows([], [{ rx_ms: T, live_seq: 7, lora_ms: T }, { rx_ms: T + 5000, live_seq: 8, lora_ms: T + 5000 }], 720);
live = mergeRows(live, [{ rx_ms: T, live_seq: 7, lora_ms: T, lte_ms: T + 900 }], 720);
assert.strictEqual(live.length, 2);
assert.strictEqual(live[0].lte_ms, T + 900);

/* ③ 묶음 판정 */
state.dev = { min: [], track: { paths: { lte: { hourly: true } } } };
assert.strictEqual(enBatch(), true);
state.dev = { min: [], track: { paths: { lte: { hourly: false } } } };
assert.strictEqual(enBatch(), false);
/* 옛 수신기 (hourly 없음): 4시간 동안 한 시간에 LTE 1줄 — 옛 판정(10 s 안 3줄)은 거짓이었음 */
const hourly = [];
for (let k = 0; k < 240; k++) hourly.push(row(k, T + k * MIN, "lora", k % 60 === 5 ? { lte_ms: T + (k + 60) * MIN } : {}));
state.dev = { min: hourly, track: { paths: { lte: { n: 4 } } } };
assert.strictEqual(enBatch(), true);
/* ④ 켜 둔 채(LTE_MINUTE): 매분 LTE */
state.dev = { min: hourly.map((r) => Object.assign({}, r, { lte_ms: r.rx_ms + 3000 })) };
assert.strictEqual(enBatch(), false);
/* ⑤ 한 묶음에 시계가 맞은 밀린 줄(41–46)과 2000년 시각 새 줄(47–69)이 섞임 (12/16 PCB3_3) → 마지막은 순번 69 */
const mix = T + 500 * MIN;
const mixed = [];
for (let s = 41; s <= 46; s++) mixed.push({ rx_ms: mix, seq: s, unix_s: 1797404000 + s * 60, via: "lte" });
for (let s = 47; s <= 69; s++) mixed.push({ rx_ms: mix, seq: s, unix_s: 946684800 + s * 60, via: "lte" });
const m2 = mergeRows([], mixed.slice().reverse(), 240);
assert.strictEqual(m2[m2.length - 1].seq, 69);
/* 16비트 순번이 돌아감: 65535 뒤 0 */
const m3 = mergeRows([], [{ rx_ms: mix, seq: 0, unix_s: 5, via: "lte" }, { rx_ms: mix, seq: 65535, unix_s: 4, via: "lte" }], 240);
assert.deepStrictEqual(m3.map((r) => r.seq), [65535, 0]);

/* ⑤-2 기록 시각 고르기 — rx 는 도착, unix_s 는 계량기가 그 줄에 적은 시각 */
const S = 1000, HOUR = 60 * MIN, DAY = 24 * HOUR, RX = T + 9000 * MIN;
const rec = (dMs, extra) => Object.assign({ rx_ms: RX, seq: 1, unix_s: Math.floor((RX + dMs) / 1000), via: "lte", flag_names: [] }, extra);
assert.strictEqual(rowT(rec(-40 * MIN)), RX - 40 * MIN);                                   /* 믿는 줄: 40분 전 기록이 묶음으로 옴 */
assert.strictEqual(recOk(rec(-40 * MIN)), true);
assert.strictEqual(rowT(rec(-40 * MIN, { flag_names: ["BOOT", "TIME_UNSYNCED"] })), RX);  /* 시각 안 맞춤 표시 → 도착 시각 */
assert.strictEqual(rowT({ rx_ms: RX, seq: 5, unix_s: 946684800 + 300, via: "lte", flag_names: [] }), RX);   /* 표시가 없어도 2000년 시각은 안 믿음 */
assert.strictEqual(rowT(rec(2 * MIN)), RX + 2 * MIN);                                       /* 2분 앞섬까지는 믿음 (맥 · 계량기 시계 차) */
assert.strictEqual(rowT(rec(2 * MIN + S)), RX);                                             /* 그보다 앞서면 도착 시각 */
assert.strictEqual(rowT(rec(-7 * DAY)), RX - 7 * DAY);                                      /* 7일 안의 밀린 기록 */
assert.strictEqual(rowT(rec(-8 * DAY)), RX - 8 * DAY);
assert.strictEqual(rowT(rec(-8 * DAY - S)), RX);                                            /* 8일 넘게 옛것 */
assert.strictEqual(rowT({ rx_ms: RX, live_seq: 9, dp_pa: 1 }), RX);                         /* 빠른 보고: 기록 시각이 없음 */
assert.strictEqual(rowT({ rx_ms: RX, seq: 1, unix_s: null }), RX);
assert.strictEqual(rowT({ rx_ms: RX, seq: 1, unix_s: NaN }), RX);
assert.strictEqual(rowT(rec(-MIN, { flag_names: undefined })), RX - MIN);                   /* 표시 칸이 없는 옛 줄 */
/* 한 시간 묶음 60줄 (같은 rx) → 가로 값이 60개로 펴짐 · 1분 간격 */
const batchAt = (rx, seq0, n, endAgoMin) => { const out = []; for (let i = 0; i < n; i++) out.push({ rx_ms: rx + Math.floor(i / 20) * 3 * S, seq: seq0 + i, unix_s: Math.floor((rx - (endAgoMin + n - 1 - i) * MIN) / 1000), via: "lte", lte_ms: rx, flag_names: [] }); return out; };
const b1 = batchAt(RX, 100, 60, 1), p1 = byRec(mergeRows([], b1, 240));
assert.strictEqual(new Set(p1.map((x) => x.t)).size, 60);
assert(p1.every((x, i) => x.rec && (i === 0 || x.t - p1[i - 1].t === MIN)));
assert.strictEqual(p1[59].t, Math.floor((RX - MIN) / 1000) * 1000);
/* 옛 묶음(순번 40–99)이 새 묶음(100–159) 뒤에 늦게 옴: 합친 줄은 받은 차례 그대로 (열쇠 · 중복 판정은 안 바뀜), 그래프는 기록 순 */
const late = batchAt(RX + 5 * MIN, 40, 60, 66);
let both2 = mergeRows(mergeRows([], b1, 240), late, 240);
both2 = mergeRows(both2, late.slice(10, 20).concat(b1.slice(0, 5)), 240);                    /* 같은 줄이 또 와도 그대로 */
assert.strictEqual(both2.length, 120);
assert.deepStrictEqual([both2[0].seq, both2[59].seq, both2[60].seq, both2[119].seq], [100, 159, 40, 99]);
const p2 = byRec(both2);
assert.deepStrictEqual(p2.map((x) => x.r.seq), Array.from({ length: 120 }, (_, i) => 40 + i));
assert(p2.every((x, i) => i === 0 || x.t > p2[i - 1].t));
assert.strictEqual(p2[119].r.seq, 159);                                                      /* '지금 값'은 늦게 온 옛 줄이 아니라 기록이 가장 늦은 줄 */
/* 빠진 보고 수는 기록 순으로: 늦게 온 묶음이 칸을 메웠으면 0 (받은 차례로 세면 앞 묶음 뒤의 뜀이 남음) · 정말 빠진 칸은 셈 */
const preRows = batchAt(RX - HOUR, 30, 10, 127);                                              /* 순번 30–39 가 먼저 와 있었음 */
const all3 = mergeRows(mergeRows(mergeRows([], preRows, 240), b1, 240), late, 240);
assert.strictEqual(seqMiss(byRec(all3)), 0);
assert.strictEqual(seqMiss(all3.map((r) => ({ r }))), 60);                                   /* 받은 차례: 39 → 100 의 뜀 */
assert.strictEqual(seqMiss(byRec(all3.filter((r) => r.seq < 50 || r.seq > 54))), 5);
assert.strictEqual(seqMiss(byRec(mergeRows([], [rec(-3 * MIN, { seq: 65535 }), rec(-2 * MIN, { seq: 0 }), rec(-MIN, { seq: 1 })], 240))), 0);   /* 순번이 돌아감 */
assert(src.includes("const miss = seqMiss(rec);"));
/* 시계가 맞은 밀린 줄(41–46)과 안 맞은 새 줄(47–69)이 한 묶음에: 안 맞은 줄은 도착 시각에 받은 차례로 → 마지막은 69 */
const mixR = [];
for (let q = 41; q <= 46; q++) mixR.push({ rx_ms: RX, seq: q, unix_s: Math.floor((RX - (50 - q) * HOUR) / 1000), via: "lte", flag_names: ["RESENT"] });
for (let q = 47; q <= 69; q++) mixR.push({ rx_ms: RX, seq: q, unix_s: 946684800 + q * 60, via: "lte", flag_names: ["TIME_UNSYNCED"] });
const p3 = byRec(mergeRows([], mixR.slice().reverse(), 240));
assert.deepStrictEqual(p3.map((x) => x.r.seq), Array.from({ length: 29 }, (_, i) => 41 + i));
assert.deepStrictEqual([p3[0].rec, p3[5].rec, p3[6].rec, p3[28].rec, p3[6].t, p3[28].t], [true, true, false, false, RX, RX]);
/* 그래프 · 계량기 칸이 이 함수들을 씀 */
assert(src.includes("out.push({ t: p.t, v: x, r: p.r, rec: p.rec });"));
assert(src.includes("livePts = live ? v.live.map((r) => ({ r, t: r.rx_ms, rec: false })) : null, minPts = byRec(v.min)"));
assert(src.includes("const rec = v && v.min.length ? byRec(v.min) : null, Lm = rec ? rec[rec.length - 1].r : null;"));

/* ⑤-3 받는 간격 판정 — 멈춤 = 마지막 도착 뒤 limit 넘게 안 옴 */
const stalled = (plan, now) => now - plan.last > plan.limit;
/* 매분 오는 판 (4시간) */
const minute = []; for (let k = 0; k < 240; k++) minute.push({ rx_ms: RX + k * MIN, seq: k });
let plan = rxPlan(minute, null);
assert.deepStrictEqual([plan.hourly, plan.limit, plan.last, plan.next], [false, 150000, RX + 239 * MIN, 0]);
assert.strictEqual(stalled(plan, plan.last + 2 * MIN), false);
assert.strictEqual(stalled(plan, plan.last + 3 * MIN), true);
/* 한 시간 묶음 판: 3,600초마다 60줄 (한 묶음이 몇 초에 걸쳐 옴) */
const hourlyRows = []; for (let h = 0; h < 4; h++) hourlyRows.push(...batchAt(RX + h * HOUR + h * 2 * S, h * 60, 60, 1));
plan = rxPlan(hourlyRows, null);
const lastStart = RX + 3 * HOUR + 6 * S;
assert.strictEqual(plan.hourly, true);
assert.strictEqual(plan.gap, HOUR + 2 * S);
assert.strictEqual(plan.limit, Math.round((HOUR + 2 * S) * 1.25));
assert.deepStrictEqual([plan.last, plan.next], [lastStart + 6 * S, lastStart + HOUR + 2 * S]);
assert.strictEqual(stalled(plan, plan.last + 36 * MIN), false);                               /* 36분 지남 — 옛 규칙(2분 30초)으로는 '멈춤'이었음 */
assert.strictEqual(stalled(plan, plan.last + 74 * MIN), false);
assert.strictEqual(stalled(plan, plan.last + 76 * MIN), true);                                /* 약 75분 */
assert.deepStrictEqual(rxPlan(hourlyRows.slice().reverse(), null), plan);                      /* 줄 차례와 상관없음 */
assert.deepStrictEqual(rxPlan(mergeRows(hourlyRows.slice(60), hourlyRows.slice(0, 60), 240), null), plan);   /* 첫 묶음이 나중에 합쳐져도 */
/* 공유 화면: 마지막 묶음 60줄만 가짐 → 10분 안에 20줄 넘게 온 것으로 묶음 */
plan = rxPlan(hourlyRows.slice(-60), null);
assert.deepStrictEqual([plan.hourly, plan.gap, plan.limit, plan.next], [true, HOUR, 75 * MIN, lastStart + HOUR]);
/* 묶음이 1–2줄뿐인 판 (한 시간에 한 줄씩 4번) */
plan = rxPlan([0, 1, 2, 3].map((h) => ({ rx_ms: RX + h * HOUR, seq: h })), null);
assert.deepStrictEqual([plan.hourly, plan.limit], [true, 75 * MIN]);
/* 이제 막 매분 오기 시작한 판 (5줄) · 줄 없음 → 묶음 아님 */
assert.strictEqual(rxPlan(minute.slice(0, 5), null).hourly, false);
assert.deepStrictEqual(rxPlan([], null), { hourly: false, gap: MIN, limit: 150000, last: 0, next: 0 });
assert.strictEqual(rxPlan(null, undefined).hourly, false);
/* 줄이 모자라면 수신기 track: LTE 가 묶음이고 LoRa 가 없음 → 묶음. 간격은 60분보다 짧게 재졌어도 60분으로 (12/17 PCB3_3: 47분) */
const few = [{ rx_ms: RX, seq: 1 }, { rx_ms: RX + 2 * S, seq: 2 }];
plan = rxPlan(few, { paths: { mcu: {}, lte: { hourly: true, burst_gap_ms: 3605759, last_ms: RX + 2 * S } } });
assert.deepStrictEqual([plan.hourly, plan.gap, plan.limit, plan.next], [true, 3605759, Math.round(3605759 * 1.25), RX + 3605759]);
plan = rxPlan(few, { paths: { lte: { hourly: true, burst_gap_ms: 2817016, last_ms: RX + 2 * S } } });
assert.deepStrictEqual([plan.hourly, plan.gap, plan.limit], [true, HOUR, 75 * MIN]);
assert.strictEqual(rxPlan(few, { paths: { lte: { hourly: true, burst_gap_ms: 9 * HOUR } } }).limit, 150 * MIN);   /* 간격은 2시간까지만 */
assert.strictEqual(rxPlan([], { paths: { lte: { hourly: true } } }).next, 0);                 /* 줄이 없으면 다음 묶음 시각은 모름 */
/* LoRa 가 살아 있는 판(LTE 묶음 + LoRa 매분)은 track 만으로 묶음이라 하지 않음 · LoRa 가 한 시간 넘게 앞에서 멈췄으면 묶음 */
assert.strictEqual(rxPlan(few, { paths: { lora: { last_ms: RX }, lte: { hourly: true, last_ms: RX + 2 * S } } }).hourly, false);
assert.strictEqual(rxPlan(few, { paths: { lora: { last_ms: RX - 3 * HOUR }, lte: { hourly: true, last_ms: RX + 2 * S } } }).hourly, true);
assert.strictEqual(rxPlan(few, { paths: { lte: { hourly: false } } }).hourly, false);
/* track 이 묶음이라 해도 줄이 매분 오고 있으면 매분 (LoRa 매분 + LTE 한 시간 묶음이던 PCB3_2) */
assert.strictEqual(rxPlan(minute, { paths: { lte: { hourly: true, burst_gap_ms: HOUR } } }).hourly, false);
/* 묶음 판을 매분 빌드로 바꿔 구움: 묶음 3번 뒤 15분째 매분 → 매분 */
const switched = hourlyRows.slice(0, 180).concat(Array.from({ length: 16 }, (_, k) => ({ rx_ms: RX + 3 * HOUR + k * MIN, seq: 500 + k })));
assert.strictEqual(rxPlan(switched, null).hourly, false);
/* 매분 판이 40분씩 두 번 끊겼다 막 다시 옴 (긴 덩이 둘 + 새 줄 둘) → 묶음 아님 */
const gappy = [];
for (let k = 0; k < 50; k++) gappy.push({ rx_ms: RX + k * MIN, seq: k });
for (let k = 0; k < 50; k++) gappy.push({ rx_ms: RX + (90 + k) * MIN, seq: 100 + k });
gappy.push({ rx_ms: RX + 180 * MIN, seq: 200 }, { rx_ms: RX + 181 * MIN, seq: 201 });
assert.strictEqual(rxPlan(gappy, null).hourly, false);
/* 위 띠 · 계량기 칸이 이 판정을 씀 (멈춤은 도착 시각 기준) */
assert(src.includes("const age = refNow() - t, lim = state.liveMode ? 30000 : plan.limit;"));
assert(src.includes("rs = rxState(plan, v.contact, refNow(), lastRx);"));
assert(src.includes("rxState(plan, v.contact, refNow(), t);"));
assert.strictEqual([...src.matchAll(/rxPlan\((?:v|state\.dev)\.min, (?:v|state\.dev)\.track, (?:v|state\.dev)\.expect_gap_s\)/g)].length, 3);   /* 위 띠 · 계량기 칸 · 장시간 시험 표가 다 서버 간격을 씀 */
assert(src.includes('"다음 묶음 기다림 · "'));

/* ⑤-4 판 설정: PCB3_3 은 LTE 전용 (lora: false), PCB3_2 는 그대로 · 바꿔 쓰는 글에 LoRa 말 없음 · 숨길 칸 표시 */
{
  const bs = new Function(cut("  const BOARDS = [", "  const VIEWER_CODES") + "\nreturn BOARDS;")();
  const b33 = bs.find((b) => b.key === "pcb3_3"), b32 = bs.find((b) => b.key === "pcb3_2");
  assert.strictEqual(b33.lora, false);
  assert.strictEqual("lora" in b32, false);
  assert(!/ChirpStack|게이트웨이/.test(b33.note));
  const alt = [...src.matchAll(/ data-lte="([^"]*)"/g)].map((m) => m[1]);
  assert.strictEqual(alt.length, 9);
  for (const a of alt) assert(a.length > 0 && !/LoRa|ChirpStack|게이트웨이|Queue|두 길|SNR/.test(a), "LTE 전용 글에 LoRa 말: " + a);
  assert.strictEqual([...src.matchAll(/<(?:div class="tile"|p class="ts num"|th) data-lora>/g)].length, 8);   /* 신호 줄 1 · 두 길 칸 4 · 표 머리 3 */
  assert(src.includes("const LORA = cfg.lora !== false;"));
  assert(src.includes('LORA ? [["mcu", "MCU (어느 길이든)"], ["lora", "LoRa (RAK3172)"], ["lte", "LTE (EG915U)"]] : [["mcu", "MCU"], ["lte", "LTE (EG915U)"]]'));
}

/* ⑤-5 시각 고침 — 계량기 시계가 안 맞던 동안(2000년 시각 · TIME_UNSYNCED)의 기록을 서버가 '시계 맞춤' 기록으로 고쳐 unix_fix_s · time_fixed 를 붙임 */
{
  const base = { rx_ms: RX, seq: 7, unix_s: 946684800 + 420, via: "lte", flag_names: ["BOOT", "TIME_UNSYNCED"] };
  const fixS = Math.floor((RX - 50 * MIN) / 1000), fixed = Object.assign({}, base, { unix_fix_s: fixS, time_fixed: true });
  assert.deepStrictEqual([recOk(base), rowT(base), recFixed(base), recS(base)], [false, RX, false, base.unix_s]);
  assert.deepStrictEqual([recOk(fixed), rowT(fixed), recFixed(fixed), recS(fixed)], [true, fixS * 1000, true, fixS]);       /* 표시가 있어도 고친 시각은 믿음 */
  for (const x of [{ unix_fix_s: null, time_fixed: true }, { time_fixed: true }, { unix_fix_s: "1797000000", time_fixed: true }, { unix_fix_s: NaN, time_fixed: true }, { unix_fix_s: fixS, time_fixed: false }])
    assert.deepStrictEqual([rowT(Object.assign({}, base, x)), recFixed(Object.assign({}, base, x))], [RX, false], JSON.stringify(x));   /* 열쇠가 없거나 수가 아니면 안 고친 줄 */
  assert.strictEqual(rowT(Object.assign({}, base, { unix_fix_s: fixS })), fixS * 1000);                                      /* time_fixed 가 빠져도 고친 시각이 있으면 씀 */
  assert.strictEqual(rowT(Object.assign({}, fixed, { unix_fix_s: Math.floor((RX + 3 * MIN) / 1000) })), RX);                 /* 고친 시각도 앞섬 · 뒤짐 한도 밖이면 도착 시각 */
  assert.strictEqual(rowT(Object.assign({}, fixed, { unix_fix_s: Math.floor((RX - 9 * DAY) / 1000) })), RX);
  const drift = rec(-10 * MIN, { time_fixed: true }); drift.unix_fix_s = drift.unix_s - 37;                                   /* 맞춰져 있던 시계가 37초 흐른 줄 */
  assert.deepStrictEqual([rowT(drift), recOk(drift)], [drift.unix_s * 1000 - 37 * S, true]);
  /* 묶음 30줄이 2000년 시각으로 옴 → 한 점에 겹침. 서버가 고친 판이 나중에 오면 같은 줄이 새 판으로 바뀌고 (열쇠 = 순번 + 계량기가 적은 unix_s 그대로) 기록 순으로 펴짐 */
  const rowsU = Array.from({ length: 30 }, (_, i) => ({ rx_ms: RX, seq: 200 + i, unix_s: 946684800 + i * 60, via: "lte", flag_names: ["TIME_UNSYNCED"] }));
  const haveU = mergeRows([], rowsU, 240);
  assert(byRec(haveU).every((x) => !x.rec && x.t === RX));
  const rowsF = rowsU.map((r, i) => Object.assign({}, r, { unix_fix_s: Math.floor(RX / 1000) - (30 - i) * 60, time_fixed: true }));
  const haveF = mergeRows(haveU, rowsF.slice().reverse(), 240), ptsF = byRec(haveF);
  assert.strictEqual(haveF.length, 30);
  assert(haveF.every((r) => r.time_fixed === true && r.unix_s < 950000000));
  assert(ptsF.every((x, i) => x.rec && x.r.seq === 200 + i && x.t === (Math.floor(RX / 1000) - (30 - i) * 60) * 1000));
  assert.strictEqual(seqMiss(ptsF), 0);
  const again = mergeRows(haveF, rowsF.map((r) => Object.assign({}, r)), 240);                                               /* 같은 고침이 또 와도 그대로 */
  assert(again.every((r, i) => r === haveF[i]));
  const moved = mergeRows(again, [Object.assign({}, rowsF[3], { unix_fix_s: rowsF[3].unix_fix_s + 2 })], 240);               /* 서버가 다시 고치면 그 값으로 */
  assert.strictEqual(moved.find((r) => r.seq === 203).unix_fix_s, rowsF[3].unix_fix_s + 2);
  /* 그래프 도움말 · 위 값 줄 · 표의 받은 시각 칸이 고친 줄을 알림 */
  assert(src.includes('fmtClock(pt.t) + (pt.rec && recFixed(r) ? " · 시각 고침" : "")'));
  assert(src.includes('(p.rec && recFixed(r) ? " · 시각 고침" : "")'));
  assert(src.includes('"기록 시각 " + fmtDT(recS(r) * 1000) + (recFixed(r) ? " · 시각 고침'));
}

/* ⑤-6 서버가 준 예상 간격 · 연락 상태 */
{
  /* 한 묶음(5줄)만 가진 한 시간 묶음 판: 도착 간격으로는 매분 판으로 보여 3분 뒤 '멈춤' — 서버 간격(3,600 s)을 쓰면 '다음 묶음 기다림' */
  const one = batchAt(RX, 100, 5, 1), guess = rxPlan(one, null), p1h = rxPlan(one, null, 3600), last = one[4].rx_ms;
  assert.strictEqual(guess.hourly, false);
  assert.deepStrictEqual(p1h, { hourly: true, gap: HOUR, limit: 75 * MIN, last, next: one[0].rx_ms + HOUR, server: true });
  assert.deepStrictEqual([rxState(guess, undefined, last + 3 * MIN), rxState(p1h, undefined, last + 3 * MIN)], ["stale", "wait"]);
  assert.deepStrictEqual([1, 30, 74, 76].map((m) => rxState(p1h, undefined, last + m * MIN)), ["ok", "wait", "wait", "stale"]);
  /* 실패가 이어져 6시간으로 늘린 판: 2시간 한도 없이 그 간격 · 7시간 30분까지 기다림 */
  const p6h = rxPlan(hourlyRows, null, 21600);
  assert.deepStrictEqual([p6h.hourly, p6h.gap, p6h.limit, p6h.next, p6h.server], [true, 6 * HOUR, 450 * MIN, lastStart + 6 * HOUR, true]);
  assert.deepStrictEqual([rxState(p6h, undefined, p6h.last + 5 * HOUR), rxState(p6h, undefined, p6h.last + 8 * HOUR)], ["wait", "stale"]);
  assert.strictEqual(rxState(rxPlan(hourlyRows, null), undefined, p6h.last + 5 * HOUR), "stale");                              /* 서버 간격이 없던 때는 75분에 '멈춤'이었음 */
  /* 매분 판 */
  const pm = rxPlan(minute, null, 60);
  assert.deepStrictEqual(pm, { hourly: false, gap: MIN, limit: 150000, last: RX + 239 * MIN, next: 0, server: true });
  assert.strictEqual(rxPlan(minute, null, 120).limit, 300000);
  assert.deepStrictEqual([rxState(pm, undefined, pm.last + 2 * MIN), rxState(pm, undefined, pm.last + 3 * MIN)], ["ok", "stale"]);
  assert.strictEqual(rxPlan(minute, { paths: { lte: { hourly: true, burst_gap_ms: HOUR } } }, 3600).hourly, true);             /* 서버 간격이 수신기 track · 도착 간격 어림을 이김 */
  /* 값이 없거나 틀리면 어림 그대로 (server 열쇠도 없음) */
  for (const bad of [undefined, null, 0, -5, "3600", NaN, Infinity]) assert.deepStrictEqual(rxPlan(hourlyRows, null, bad), rxPlan(hourlyRows, null), String(bad));
  assert.strictEqual("server" in rxPlan(hourlyRows, null), false);
  assert.strictEqual(rxPlan([], null, 3600).next, 0);                                                                         /* 줄이 없으면 다음 묶음 시각은 모름 */
  /* 서버의 연락 상태가 있으면 그것이 이김: ok 면 한도를 넘겨도 멈춤이라 안 함 · late 늦음 · lost 끊김 */
  assert.deepStrictEqual([rxState(p1h, "ok", last + 75 * MIN + 30000), rxState(p1h, "ok", last + MIN), rxState(p1h, "late", last + 10 * MIN), rxState(p1h, "lost", last + 10 * MIN)], ["wait", "ok", "late", "lost"]);   /* 서버 ok 는 한도(75분) + 1분까지 — 그 뒤는 아래 '낡은 ok' */
  assert.deepStrictEqual([rxState(pm, "ok", pm.last + 3 * MIN), rxState(pm, "late", pm.last), rxState(guess, "lost", last)], ["ok", "late", "lost"]);   /* 매분 판: 서버는 3분까지 ok (페이지 한도 2분 30초보다 김) */
  assert.deepStrictEqual([rxState(p1h, "이상한 값", last + 76 * MIN), rxState(p1h, null, last + 76 * MIN), rxState(p1h, 1, last + 10 * MIN)], ["stale", "stale", "wait"]);
  assert.strictEqual(rxState(p1h, undefined, last + 80 * MIN, last + 10 * MIN), "wait");                                       /* 마지막 도착을 따로 줌 (위 띠: 가장 새 값) */
  assert.deepStrictEqual([RX_PILL.ok, RX_PILL.wait, RX_PILL.late, RX_PILL.stale, RX_PILL.lost], ["live", "live", "stale", "stale", "error"]);
  assert.deepStrictEqual([RX_WORD.late, RX_WORD.lost, RX_WORD.stale, RX_WORD.ok, RX_WORD.wait], ["늦음", "끊김", "멈춤", undefined, undefined]);
  assert(src.includes('setConn(RX_PILL[rs], RX_WORD[rs] + (nx ? " · 다음 " + fmtClock(nx).slice(0, 5) + "쯤" : "") + " · 마지막 " + fmtTime(t));'));
  assert(src.includes('(RX_WORD[rs] ? RX_WORD[rs] + (nx ? " · 다음 " + fmtClock(nx).slice(0, 5) + "쯤" : "") + " · 마지막 " : "받는 중 · ") + fmtTime(lastRx);'));
  /* 서버의 실제 판정 (lora_rx.py contact_state): 매분 판 = 60 s · 3분 넘으면 lost / 한 시간 묶음 = 3,600 s · 75분 넘으면 lost / 간격 늘리기 판 = 3,600 → 21,600 s · late → 7시간 넘으면 lost */
  assert.deepStrictEqual([rxState(rxPlan(minute, null, 60), "lost", pm.last + 4 * MIN), rxState(p1h, "lost", last + 80 * MIN), rxState(rxPlan(one, null, 7200), "late", last + 130 * MIN), rxState(rxPlan(one, null, 21600), "lost", last + 8 * HOUR)], ["lost", "lost", "late", "lost"]);
  /* 서버의 "ok" 가 낡았을 때 (공유 화면 · 서버 못 읽음): 한도 + 1분 뒤에는 멈춤 — 매분 판은 서버 한도 3분까지 ok 를 믿음 */
  { const pmS = rxPlan(minute, null, 60);
    assert.deepStrictEqual([rxState(pmS, "ok", pmS.last + 170000), rxState(pmS, "ok", pmS.last + 215000), rxState(p1h, "ok", last + 75 * MIN), rxState(p1h, "ok", last + 77 * MIN)], ["ok", "stale", "wait", "stale"]); }
  /* '늦음'에 붙이는 다음 연락 예정 (contact_st.next_ms): 앞으로 남았을 때만 */
  assert.deepStrictEqual([rxNext({ ms: last, mode: "backoff", age_s: 7800, missed: 2, next_ms: last + 4 * HOUR }, last + 130 * MIN), rxNext({ next_ms: last + HOUR }, last + 2 * HOUR), rxNext({ next_ms: null }, last), rxNext(null, last), rxNext({ next_ms: "x" }, 0)], [last + 4 * HOUR, 0, 0, 0, 0]);
}

/* ⑤-7 '할 일' 탭: 판 칸 밖의 같이 쓰는 칸(주기 정리 · LoRa 사양 · 바닥 글)을 숨김. 판 탭에서는 전과 같음 (12/18: 브레드보드 탭은 없어짐 — 옛 이름 'bb' 는 첫 탭으로) */
{
  const els = {}, mk = (id) => (els[id] = { id, hidden: false, style: {}, dataset: {}, attrs: {}, textContent: "", setAttribute(k, v) { this.attrs[k] = v; } });
  const bs = new Function(cut("  const BOARDS = [", "  const VIEWER_CODES") + "\nreturn BOARDS;")();
  const tabs = bs.map((b) => ({ key: b.key })).concat([{ key: "logs" }, { key: "todo" }]);
  for (const t of tabs) { mk("pane-" + t.key); mk("tab-" + t.key); }
  for (const id of ["cadence", "lspec", "foot-path", "foot-line"]) mk(id);
  els["foot-path"].textContent = "LoRa 길"; els["foot-path"].dataset.lte = "LTE 길";
  const showTab = new Function("$g", "BOARDS", "TABS", "apps", "localStorage", "let bbStarted = true, curTab = null;\n" + cut("  function showTab(key, keep) {", "  for (const t of TABS) {\n    const b = document.createElement") + "\nreturn showTab;")((id) => els[id] || null, bs, tabs, {}, { setItem() {} });
  const seen = () => [els.cadence.style.display || "", els.lspec.style.display || "", els["foot-line"].style.display || "", els["foot-path"].textContent];
  showTab("pcb3_2"); assert.deepStrictEqual(seen(), ["", "", "", "LoRa 길"]);
  showTab("todo"); assert.deepStrictEqual(seen(), ["none", "none", "none", "LoRa 길"]);
  assert.deepStrictEqual([els["pane-todo"].hidden, els["pane-pcb3_2"].hidden, els["tab-todo"].attrs["aria-selected"]], [false, true, "true"]);
  showTab("pcb3_3"); assert.deepStrictEqual(seen(), ["", "none", "", "LTE 길"]);                 /* LTE 전용 판: LoRa 사양 표만 숨김 · 바닥 글은 LTE 길 */
  showTab("todo"); assert.deepStrictEqual(seen(), ["none", "none", "none", "LoRa 길"]);
  showTab("bb"); assert.deepStrictEqual([seen(), els["pane-pcb3_2"].hidden, els["pane-todo"].hidden], [["", "", "", "LoRa 길"], false, true]);   /* 없어진 탭 이름 → 첫 탭 */
  showTab("없는 탭"); assert.strictEqual(els["pane-pcb3_2"].hidden, false);
  assert(/<p id="foot-line">PCB 탭: <span id="foot-path"/.test(src) && /<section class="hist cadence" id="lspec"/.test(src) && /<section class="hist cadence" id="cadence"/.test(src));
}
console.log("모두 통과 (줄 합치기 · 묶음 판정 · 기록 시각 · 시각 고침 · 받는 간격 · 서버 간격 · 연락 상태 · LTE 전용 판 · 할 일 탭)");

/* ── 유량 식 · SDP810 적산 · CSV · 교정 맞춤 (12/17) — 템플릿의 '유량 식' 덩어리(순수 함수)만 떼어 돌림 ──
 * ⑥ 펌웨어 식과 같은 값 (기준 벡터 5개) ⑦ SDP810 적산 = 보드 적산 × Σq_sdp ÷ Σq_hsc · 값이 빠진 줄이 있으면 없음
 * ⑧ CSV 글 (고정 줄 3개 — 0.90 계량기_2026-12-17_1653-1658.csv 의 첫 세 줄) ⑨ 맞춤: C = 0.95 − 150 ÷ Re 를 되찾음
 * ⑩ 다른 가스 설정의 점은 맞춤에서 빠짐 ⑪ 타이머의 줄마다 더하기 (나눠 넣어도 한 번에 넣은 것과 같음) ⑫ PCB3_3 탭에는 DS18B20 채널 없음 */
const fxSrc = cut("  /* ── 유량 식 · SDP810 적산", "  /* ── 유량 식 끝 ── */");
const FX = new Function(fxSrc + "\nreturn { FX_GAS, FX_DEF, FX_SDP, fxCfg, fxCo, fxGeo, fxSameGas, fxGasKind, fxFlow, fxPatm, fxNew, fxAdd, fxSum, fxKst, fxCsv, fxModelC, fxU, fxTrueC, fxRes, fxUsable, fxFit, fxRms };")();
const near = (got, want, tol, what) => assert(Math.abs(got - want) <= tol, what + ": " + got + " (기대 " + want + " ± " + tol + ")");
const dflt = FX.fxCfg(null), HSC = FX.fxCo(dflt), BIO = FX.fxGeo(dflt), AIR = Object.assign({}, BIO, FX.FX_GAS.air), SDP = FX.FX_SDP;
assert.strictEqual(dflt.known, false);
assert.deepStrictEqual(HSC, { a: 0.97739, b: -158.91, re_min: 1725 });
assert.deepStrictEqual([BIO.throat_mm, BIO.inlet_mm, BIO.visc_upas, BIO.visc_s_k, BIO.molar_gmol], [4, 16, 13.18, 220, 27.228]);

/* ⑥ 기준 벡터: [차압, 정압, 온도, 대기압, 식, 가스] → Q 실제 m³/h · Re(끝 값 전) · C · 표준 환산 몫 */
for (const [dp, pg, t, patm, co, g, q, re, c, nf] of [
  [92.9, 1105, 26.2, 102157, HSC, BIO, 0.54612, 4191.4, 0.93948, 0.92992],
  [88.11, 1105, 26.2, 102157, SDP, BIO, 0.51163, 4081.9, 0.90375, 0.92992],
  [92.9, 1105, 26.2, 102157, HSC, AIR, 0.52245, 3152.4, 0.92698, 0.92992],
  [3.65, 1080, 25.7, 102243, HSC, BIO, 0.10189, 833.0, 0.88527, null],      /* Re 833 → 끝 값 1725 로 C */
  [269.76, 1094, 26.0, 102258, SDP, AIR, 0.87492, 5378.7, 0.91169, null]]) {
  const r = FX.fxFlow(dp, pg, t, patm, co, g);
  near(r.q, q, 0.0002, "Q " + dp); near(r.re, re, 0.5, "Re " + dp); near(r.c, c, 0.0001, "C " + dp);
  if (nf !== null) near(r.nf, nf, 0.00002, "nf " + dp);
  near(r.qn, r.q * r.nf, 1e-12, "Qn " + dp);
}
/* 차압 ≤ 0 → 흐름 0 · 값이 빠진 줄 → null · 대기압이 없으면 101,325 · a = 0 (C(Re) 끔) → 고정 C 0.97 */
assert.strictEqual(FX.fxFlow(0, 1100, 26, 102000, HSC, BIO).q, 0);
assert.strictEqual(FX.fxFlow(-3, 1100, 26, 102000, HSC, BIO).qn, 0);
assert.strictEqual(FX.fxFlow(null, 1100, 26, 102000, HSC, BIO), null);
assert.strictEqual(FX.fxFlow(90, 1100, undefined, 102000, HSC, BIO), null);
assert.strictEqual(FX.fxFlow(90, 1100, 26, null, HSC, BIO).q, FX.fxFlow(90, 1100, 26, 101325, HSC, BIO).q);
assert.strictEqual(FX.fxFlow(90, 1100, 26, 102000, { a: 0, b: 0, re_min: 0 }, BIO).c, 0.97);
assert.strictEqual(FX.fxFlow(90, 1100, 26, 102000, { a: 2, b: 0, re_min: 1000 }, BIO).c, 0.97);   /* 0.5–1.05 밖 → 고정 C */
/* 보드 교정값 보고(float32) → 설정 · 가스 종류 */
const f32 = (x) => new Float32Array([x])[0];
const calAir = { c_re_a: f32(0.95), c_re_b: f32(-150), c_re_min: f32(1800), throat_mm: 4, inlet_mm: 16, visc_upas: f32(18.133), visc_s_k: f32(110.4), molar_gmol: f32(28.965), set_fields: [], rx_ms: T };
assert.strictEqual(FX.fxCfg(calAir).known, true);
assert.strictEqual(FX.fxGasKind(FX.fxCfg(calAir)), "air");
assert.strictEqual(FX.fxGasKind(dflt), "bio");
assert.strictEqual(FX.fxGasKind(Object.assign({}, BIO, { visc_upas: 12 })), "custom");
assert.strictEqual(FX.fxCfg({ c_re_a: 0.95 }).known, false);          /* 칸이 빠진 보고 → 나머지는 기본값 · 가정 */
assert.strictEqual(FX.fxCfg({ c_re_a: 0.95 }).c_re_a, 0.95);
/* 가장 가까운 1분 보고의 대기압 */
assert.strictEqual(FX.fxPatm([{ rx_ms: T, patm_pa: 102000 }, { rx_ms: T + MIN, patm_pa: 102100 }, { rx_ms: T + 2 * MIN }], T + 40000), 102100);
assert.strictEqual(FX.fxPatm([], T), 101325);

/* ⑦ SDP810 적산 */
const frow = (i, dp, sdp, extra) => Object.assign({ rx_ms: T + i * 2000, live_seq: 100 + i, dp_pa: dp, pg_pa: 1100, t_c: 26, sdp810_pa: sdp }, extra);
const win = [frow(0, 90, 85), frow(1, 95, 91), frow(2, 20, 18.5), frow(3, 3, 2.9)];
let acc = FX.fxNew(), qh = 0, qs = 0, qha = 0, qsa = 0;
for (const r of win) {
  FX.fxAdd(acc, r, 102000, HSC, SDP, BIO);
  qh += FX.fxFlow(r.dp_pa, 1100, 26, 102000, HSC, BIO).q; qs += FX.fxFlow(r.sdp810_pa, 1100, 26, 102000, SDP, BIO).q;
  qha += FX.fxFlow(r.dp_pa, 1100, 26, 102000, HSC, AIR).q; qsa += FX.fxFlow(r.sdp810_pa, 1100, 26, 102000, SDP, AIR).q;
}
let sum = FX.fxSum(acc, 50);
near(sum.sdpL, 50 * qs / qh, 1e-9, "SDP810 적산"); near(sum.hscAirL, 50 * qha / qh, 1e-9, "HSC 공기"); near(sum.sdpAirL, 50 * qsa / qh, 1e-9, "SDP810 공기");
assert.strictEqual(sum.hscL, 50);
near(sum.sdpDp, (85 + 91 + 18.5 + 2.9) / 4, 1e-9, "SDP810 평균 차압"); near(sum.dpRatio, (85 + 91 + 18.5 + 2.9) / (90 + 95 + 20 + 3), 1e-9, "차압 비");
assert(sum.sdpL < 50 && sum.hscAirL < 50 && sum.sdpAirL < sum.sdpL);
near(sum.hsc.cu, win.reduce((s2, r) => { const x = FX.fxFlow(r.dp_pa, 1100, 26, 102000, HSC, BIO); return s2 + x.c * x.q; }, 0) / qh, 1e-9, "HSC 평균 C");
near(sum.sdp.re, win.reduce((s2, r) => { const x = FX.fxFlow(r.sdp810_pa, 1100, 26, 102000, SDP, BIO); return s2 + x.re * x.q; }, 0) / qs, 1e-6, "SDP810 평균 Re");
/* 보드 가스 설정이 이미 공기면 '공기 물성' 값 = 그냥 값 */
const accA = FX.fxNew(); for (const r of win) FX.fxAdd(accA, r, 102000, HSC, SDP, AIR);
near(FX.fxSum(accA, 50).hscAirL, 50, 1e-9, "공기 설정의 HSC 공기"); near(FX.fxSum(accA, 50).sdpAirL, FX.fxSum(accA, 50).sdpL, 1e-9, "공기 설정의 SDP810 공기");
/* SDP810 값이 한 줄이라도 빠지면 SDP810 쪽은 없음 (HSC 쪽은 그대로) · 보드 실제 부피가 없으면 적산 없음 */
acc = FX.fxNew(); for (const r of [win[0], frow(1, 95, null), win[2]]) FX.fxAdd(acc, r, 102000, HSC, SDP, BIO);
sum = FX.fxSum(acc, 50);
assert.deepStrictEqual([acc.n, acc.ns, sum.sdpL, sum.sdpAirL, sum.sdpDp, sum.dpRatio, sum.sdp], [3, 2, null, null, null, null, null]);
assert(sum.hscAirL > 0 && sum.hsc.cu > 0.9);
assert.strictEqual(FX.fxSum(FX.fxAdd(FX.fxNew(), win[0], 102000, HSC, SDP, BIO), null).sdpL, null);
assert.strictEqual(FX.fxSum(null, 50).sdpL, null);

/* ⑧ CSV 글 — 줄은 12/17 16:53 시험 CSV 의 첫 세 줄 (SDP810 유량 0.845 · 0.848 · 0.847 이 그 파일과 같아야 함).
 * 요약 값은 템플릿과 따로 짠 같은 식으로 확인한 수 (SDP810 1.03 L · −1.62 % · 공기 1.06 L +0.81 % · 0.99 L −5.26 %) */
const K0 = Date.UTC(2026, 11, 17, 7, 53, 2);
const crow = (dt, seq, dp, pg, fl, nl, l, t, sdp) => ({ rx_ms: K0 + dt, live_seq: seq, dp_pa: dp, pg_pa: pg, flow_nm3h: fl, total_nm3: nl / 1000, total_m3: l / 1000, t_c: t, sdp810_pa: sdp });
const crows = [crow(0, 51674, 282.85, 1089, 0.902, 1005.4, 1080.6, 25.9, 268.86), crow(2000, 51675, 280.85, 1093, 0.899, 1005.9, 1081.1, 25.9, 270.74), crow(4000, 51676, 283.70, 1090, 0.904, 1006.4, 1081.7, 26.0, 270.46)];
const cacc = FX.fxNew(); for (const r of crows) FX.fxAdd(cacc, r, 102258, HSC, SDP, BIO);
const csvOf = (o) => FX.fxCsv(Object.assign({ rows: crows, patm: () => 102258, s: SDP, g: BIO, t0: K0, t1: K0 + 4000, dn: 1.0, dm: 1.1, meterL: 1.05, sum: FX.fxSum(cacc, 1.1), sdpFit: false, known: true }, o));
const GOLD = [
  "Datetime (Asia/Seoul),Report no,Differential pressure (Pa),Static pressure (Pa),Flow (Nm3/h),Total normal (NL),Total actual (L),Temperature (C),SDP810 differential pressure (Pa),SDP810 flow (Nm3/h)",
  "2026-12-17T16:53:02+09:00,51674,282.85,1089,0.902,1005.4,1080.6,25.9,268.86,0.845",
  "2026-12-17T16:53:04+09:00,51675,280.85,1093,0.899,1005.9,1081.1,25.9,270.74,0.848",
  "2026-12-17T16:53:06+09:00,51676,283.70,1090,0.904,1006.4,1081.7,26.0,270.46,0.847",
  "",
  "Summary,2026-12-17T16:53:02+09:00,2026-12-17T16:53:06+09:00",
  "Meter total normal (NL),1.00",
  "Meter total actual (L),1.10",
  "Gas meter actual (L),1.05",
  "Error (%),4.76",
  "SDP810 mean differential pressure (Pa),270.02",
  "SDP810 / HSC differential pressure,0.956",
  "SDP810 total actual (L),1.03",
  "SDP810 error (%),-1.62",
  "HSC total actual with air properties (L),1.06",
  "HSC error with air properties (%),0.81",
  "SDP810 total actual with air properties (L),0.99",
  "SDP810 error with air properties (%),-5.26",
  "Note,SDP810 flow is calculated afterwards from the logged SDP810 pressure with the bench SDP810 coefficients (a 0.93671 b -134.55 Re min 1774). The board itself calculates flow from HSC only. Meter totals above use the firmware gas setting (biogas).",
  ""].join("\r\n");
assert.strictEqual(csvOf({}), GOLD);
/* 가스 설정 · SDP810 식에 따라 끝 줄이 바뀜. 공기 설정이면 '공기 물성' 줄 = 그냥 값 */
const caccA = FX.fxNew(); for (const r of crows) FX.fxAdd(caccA, r, 102258, HSC, SDP, AIR);
const csvA = csvOf({ g: AIR, sum: FX.fxSum(caccA, 1.1) }).split("\r\n");
assert(csvA[csvA.length - 2].endsWith("Meter totals above use the firmware gas setting (air)."));
assert.strictEqual(csvA[14], "HSC total actual with air properties (L),1.10");
assert.strictEqual(csvA[15], "HSC error with air properties (%),4.76");
assert.strictEqual(csvA[16].split(",")[1], csvA[12].split(",")[1]);
assert.strictEqual(csvA[17].split(",")[1], csvA[13].split(",")[1]);
assert(csvOf({ known: false }).includes("gas setting (biogas - assumed because the board has not reported its calibration)."));
assert(csvOf({ s: { a: 0.95, b: -150, re_min: 1800 }, sdpFit: true }).includes("with the SDP810 coefficients fitted on the monitor page (a 0.95000 b -150.00 Re min 1800). The board"));
assert(csvOf({ g: Object.assign({}, BIO, { molar_gmol: 30, visc_upas: 12.5, visc_s_k: 200 }) }).includes("gas setting (custom: molar 30 g/mol - viscosity 12.5 uPa.s - Sutherland 200 K)."));
/* SDP810 이 없는 판 · 1분 보고 타이머 (합 없음): 칸 수 · 줄 이름은 그대로, 값만 빔 */
const csvN = FX.fxCsv({ rows: crows.map((r) => Object.assign({}, r, { sdp810_pa: null, live_seq: undefined, seq: 7 })), patm: () => 101325, s: SDP, g: BIO, t0: K0, t1: K0 + 4000, dn: 1.0, dm: null, meterL: null, sum: null, sdpFit: false, known: true }).split("\r\n");
assert.strictEqual(csvN[1], "2026-12-17T16:53:02+09:00,7,282.85,1089,0.902,1005.4,1080.6,25.9,,");
assert.deepStrictEqual(csvN.slice(6, 18), ["Meter total normal (NL),1.00", "Meter total actual (L),", "Gas meter actual (L),", "Error (%),", "SDP810 mean differential pressure (Pa),", "SDP810 / HSC differential pressure,",
  "SDP810 total actual (L),", "SDP810 error (%),", "HSC total actual with air properties (L),", "HSC error with air properties (%),", "SDP810 total actual with air properties (L),", "SDP810 error with air properties (%),"]);
for (const ln of GOLD.split("\r\n").slice(1, 4)) assert.strictEqual(ln.split(",").length, 10);

/* ⑨ 맞춤: 참 C = 0.95 − 150 ÷ Re 인 점들 (쓴 C 는 아무 값 — 센서 적산이 그만큼 어긋나 있음) */
const GASB = FX.FX_GAS.bio, GASA = FX.FX_GAS.air;
const pt = (id, re, meterL, cu, ctrue, extra) => Object.assign({ id, t0: T, t1: T + 5 * MIN, meterL, q: re / 8000, use: true, gas: Object.assign({}, GASB),
  hsc: { l: cu * meterL / ctrue, re, cu }, sdp: { l: (cu - 0.03) * meterL / (ctrue - 0.02), re: re * 0.97, cu: cu - 0.03 } }, extra);
const truth = (re) => 0.95 - 150 / re;
const pts = [1900, 2600, 3400, 4300, 5200, 6100].map((re, i) => pt("p" + i, re, 20 + 12 * i, 0.9 + 0.004 * i, truth(re)));
let fit = FX.fxFit(pts, "hsc", GASB);
assert(!fit.err, fit.err);
near(fit.a, 0.95, 1e-4, "맞춘 a"); near(fit.b, -150, 0.05, "맞춘 b");
assert.deepStrictEqual([fit.re_min, fit.re_hi, fit.n], [1900, 6100, 6]);
for (const x of pts) near(FX.fxRes(fit, x, "hsc"), 0, 0.01, "새 식 오차 " + x.id);
near(FX.fxRms(fit, pts, "hsc", GASB), 0, 0.01, "새 식 제곱평균");
assert(FX.fxRms({ a: 0.97739, b: -158.91, re_min: 1725 }, pts, "hsc", GASB) > 1);        /* 지금 식(기본값)은 3 % 쯤 어긋남 */
near(FX.fxRes({ a: 0.97739, b: -158.91, re_min: 1725 }, pts[2], "hsc"), ((0.97739 - 158.91 / 3400) / truth(3400) - 1) * 100, 1e-9, "지금 식 오차");
/* SDP810 은 따로 맞춤: 참 C = (0.95 − 150 ÷ Re) − 0.02, Re 는 0.97배 */
const fitS = FX.fxFit(pts, "sdp", GASB);
assert(!fitS.err && fitS.re_min === Math.round(1900 * 0.97));
for (const x of pts) near(FX.fxModelC(fitS, x.sdp.re), truth(x.hsc.re) - 0.02, 2e-4, "SDP810 새 식 " + x.id);
/* Re 최소 아래는 끝 값 */
near(FX.fxModelC(fit, 500), fit.a + fit.b / 1900, 1e-12, "끝 값");
/* 가중: 기준 한계가 큰(짧게 잰) 점 하나가 5 % 틀려도 거의 안 끌려감 */
const wild = pt("w", 3000, 2, 0.9, truth(3000) * 1.05);
near(FX.fxFit(pts.concat([wild]), "hsc", GASB).a, 0.95, 2e-3, "가중 맞춤");
assert(FX.fxU(wild) > 5 * FX.fxU(pts[3]));
/* 점 수 · 범위 규칙 */
assert(/3개부터/.test(FX.fxFit(pts.slice(0, 2), "hsc", GASB).err));
assert(/범위가 좁음/.test(FX.fxFit([pt("a", 3000, 30, 0.9, 0.9), pt("b", 3200, 30, 0.9, 0.9), pt("c", 3400, 30, 0.9, 0.9)], "hsc", GASB).err));
assert(/이상함/.test(FX.fxFit(pts.map((x) => Object.assign({}, x, { meterL: x.meterL * 1.3 })), "hsc", GASB).err));
/* 쓰기를 끈 점은 빠짐 */
const offPts = pts.map((x, i) => (i === 5 ? Object.assign({}, x, { use: false }) : x)).concat([Object.assign(pt("bad", 4000, 30, 0.9, 0.8), { use: false })]);
fit = FX.fxFit(offPts, "hsc", GASB);
assert.deepStrictEqual([fit.n, fit.re_hi], [5, 5200]); near(fit.a, 0.95, 1e-4, "끈 점 뺀 a");

/* ⑩ 다른 가스 설정에서 잰 점은 맞춤 · 제곱평균에서 빠짐 */
const airPts = [2100, 3000, 4100, 5000].map((re, i) => pt("air" + i, re, 40, 0.9, 0.80, { gas: Object.assign({}, GASA) }));
const both = pts.concat(airPts);
fit = FX.fxFit(both, "hsc", GASB);
assert.strictEqual(fit.n, 6); near(fit.a, 0.95, 1e-4, "공기 점 섞였을 때 a"); near(fit.b, -150, 0.05, "공기 점 섞였을 때 b");
assert.strictEqual(FX.fxUsable(airPts[0], GASB), false);
assert.strictEqual(FX.fxUsable(airPts[0], GASA), true);
assert.strictEqual(FX.fxUsable(pts[0], { molar_gmol: f32(27.228), visc_upas: f32(13.18), visc_s_k: f32(220) }), true);   /* 보드가 알린 float32 값과도 같은 설정 */
assert.strictEqual(FX.fxUsable(Object.assign({}, pts[0], { gas: undefined }), GASB), false);
near(FX.fxRms(fit, both, "hsc", GASB), 0, 0.01, "바이오가스 점만의 제곱평균");
/* 보드를 공기로 바꾸면 거꾸로: 공기 점 4개만 (참 C 0.80 고정) */
const fitA = FX.fxFit(both, "hsc", GASA);
assert.strictEqual(fitA.n, 4); near(fitA.a, 0.80, 1e-4, "공기 점 a"); near(fitA.b, 0, 0.05, "공기 점 b");
assert(/0개/.test(FX.fxFit(pts, "hsc", GASA).err));

/* ⑪ 타이머의 줄마다 더하기 (tmFx) — 나눠 넣어도 · 같은 줄이 또 와도 · 옛 줄이 버퍼에서 밀려나도 한 번씩만 */
const fxApp = cut("  function fxSetup()", "  /* 타이머의 센서별 결과");
const mkTm = (env) => new Function("state", "tm", "rowKey", "sdpCo", "sdpFit", "calLoaded", fxSrc + fxApp + "\nreturn tmFx;")(env.state, env.tm, (r) => "l" + r.live_seq + "@" + r.rx_ms, () => env.sdp, () => null, true);
const fastRows = []; for (let i = 0; i < 40; i++) fastRows.push(frow(i, 80 + (i % 7), 76 + (i % 5)));
fastRows[11] = Object.assign({}, fastRows[10], { live_seq: 999 });                     /* 같은 때 받은 다른 줄 */
const mins = [{ rx_ms: T, patm_pa: 102200 }, { rx_ms: T + MIN, patm_pa: 102300 }];
const whole = FX.fxNew(); for (const r of fastRows.slice(3, 31)) FX.fxAdd(whole, r, FX.fxPatm(mins, r.rx_ms), HSC, SDP, BIO);
const env = { state: { dev: { cal: null, min: mins } }, tm: { src: "live", a: { t: fastRows[3].rx_ms } }, sdp: Object.assign({}, SDP) };
const tmFx = mkTm(env);
tmFx(fastRows.slice(0, 9), Infinity); tmFx(fastRows.slice(0, 12), Infinity); tmFx(fastRows.slice(5, 25), Infinity);   /* 겹쳐서 · 앞줄이 밀려난 채 */
tmFx(fastRows.slice(20), fastRows[30].rx_ms);                                           /* 끝 줄까지만 */
for (const k of ["n", "ns", "qh", "qs", "qha", "qsa", "ch", "rh", "cs", "rs", "dph", "dps"]) near(env.tm.fx[k], whole[k], 1e-9 * Math.max(1, Math.abs(whole[k])), "합 " + k);
assert.strictEqual(env.tm.fx.n, 28);
assert.strictEqual(env.tm.fx.mixed, false);
assert.deepStrictEqual([env.tm.fx.cfg.known, env.tm.fx.cfg.sdpFit, env.tm.fx.cfg.h.a, env.tm.fx.cfg.g.molar_gmol], [false, false, 0.97739, 27.228]);
/* 시험 도중 보드 교정값이 바뀌면 표시 (그 시험은 교정 점으로 안 씀). 값이 같은 보고가 처음 오면 '가정'만 풀림 */
env.state.dev.cal = Object.assign({}, calAir, { c_re_a: f32(0.97739), c_re_b: f32(-158.91), c_re_min: 1725, visc_upas: f32(13.18), visc_s_k: 220, molar_gmol: f32(27.228) });
tmFx([], Infinity);
assert.deepStrictEqual([env.tm.fx.mixed, env.tm.fx.cfg.known], [false, true]);
env.state.dev.cal = calAir; tmFx([], Infinity);
assert.strictEqual(env.tm.fx.mixed, true);
/* 1분 보고 타이머는 합을 안 만듦 */
const envM = { state: { dev: { cal: null, min: mins } }, tm: { src: "min", a: { t: T } }, sdp: SDP };
mkTm(envM)(fastRows, Infinity);
assert.strictEqual(envM.tm.fx, undefined);

/* ⑫ 판 설정: PCB3_3 탭에는 DS18B20 채널이 없음 (PCB3_2 는 그대로) · 판마다 교정 문서가 따로 */
const boards = new Function(cut("  const BOARDS = [", "  const VIEWER_CODES") + "\nreturn BOARDS;")();
const b33 = boards.find((b) => b.key === "pcb3_3"), b32 = boards.find((b) => b.key === "pcb3_2");
assert(b33.hide.includes("probe") && !b33.always.includes("probe") && !/DS18B20 관 속 온도 ·/.test(b33.note));
assert(!b32.hide && b32.cal !== b33.cal && /^live\//.test(b32.cal) && /^live\//.test(b33.cal));
assert(src.includes("for (const k of cfg.hide || []) delete CH[k];"));
console.log("모두 통과 (유량 식 · SDP810 적산 · CSV · 교정 맞춤)");

/* ── 두 센서 펌웨어 (12/17 저녁): 보드가 두 차압 센서 유량의 평균으로 셈 ──
 * ⑬ 줄마다 세 유량 (HSC · SDP810 · 보드가 쓴 것): 평균 / HSC 만 / SDP810 만 / SDP810 값이 없거나 ±480 Pa 밖이면 HSC 로 / 옛 펌웨어(형식 1 · 모름)는 HSC 만
 * ⑭ 센서 적산 = 보드 적산 × Σq_센서 ÷ Σq_보드 · HSC 만 쓰는 판은 12/17 낮과 같은 수 · 옛 시험의 합(qb 없음)도 이어 감
 * ⑮ CSV: HSC 만 쓰는 판(옛 펌웨어 · flow_src 1)은 글자 하나 안 다름 (위 GOLD) · 평균 판은 줄 3개가 더 붙고 끝 줄이 바뀜 (GOLD2 — 수는 템플릿과 따로 짠 식으로 확인)
 * ⑯ 교정 이력 한 줄 글 (종류마다) · 이벤트 기록 종류 8–11 글 ⑰ 고르기 → set_cal 인자 (보내던 칸과 합치기 · 기본값은 reset_fields · 영점 방식 비트 뒤집기 · 누가 · 왜)
 * ⑱ 타이머 합에 보드 방식이 실림 (도중에 바뀌면 섞임 · 센서 상태 적어 둠) · 교정 점에 flow_src 와 센서별 적산
 * ⑲ 서버가 실제로 만드는 꼴 (lora_rx.py · meter_server.py): 적어 둔 파일의 null = 기본값으로 → reset_fields 로 다시 보냄 · 6칸 넘는 명령 나누기 · 나눈 명령 진행 글
 *    · 이력 종류 14가지의 글 (글에 undefined · null 없음) · 한 상태가 한 줄인 종류 8 · 9
 * ⑳ 둘째 묶음: 이벤트 종류 12 시계 맞춤 · 13 켜짐 · 14 LTE 요약의 글 · 켜짐 줄의 경고 판정 · LTE 요약 줄을 보일 때 */
const X = new Function(fxSrc + "\nreturn { FX_NEW_DEF, FX_SET, FX_SRC, FX_SDP_RANGE, fxBoard, fxEff, fxPick, fxRow, fxPend, fxCalChange, fxCmdArgs, fxCalArgs, fxValTxt, fxFieldsTxt, fxChangesTxt, fxZeroTxt, fxEvCalTxt, fxHistText, fxEvText, fxFileParts, fxSplit, fxPartsOf, fxSetTxt, fxBootInfo, fxClockTxt, fxLteSum, fxEvLine, fxEvTone, fxFwTxt, fxSecs, FX_EVK };")();
const cal2 = (extra) => Object.assign({ format: 2, c_re_a: f32(0.97739), c_re_b: f32(-158.91), c_re_min: 1725, throat_mm: 4, inlet_mm: 16, visc_upas: f32(13.18), visc_s_k: 220, molar_gmol: f32(27.228),
  sdp_c_re_a: f32(0.93671), sdp_c_re_b: f32(-134.55), sdp_c_re_min: 1774, q_start_m3h: 0, flow_src: 0, zero_mode: 15, zero_pa: -0.52, zero_src: 3, set_fields: [], rx_ms: T }, extra);
const AVG = { two: true, src: 0 }, ONLYH = { two: true, src: 1 }, ONLYS = { two: true, src: 2 }, OLD = { two: false, src: 1 };

/* ⑬ 보드 방식 읽기 */
let bd = X.fxBoard(cal2());
assert.deepStrictEqual([bd.two, bd.src, bd.qStart, bd.zeroMode, bd.zeroPa, bd.zeroSrc], [true, 0, 0, 15, -0.52, 3]);
near(bd.s.a, 0.93671, 1e-6, "보드 SDP810 a"); near(bd.s.b, -134.55, 1e-4, "보드 SDP810 b"); assert.strictEqual(bd.s.re_min, 1774);
bd = X.fxBoard(cal2({ flow_src: 2, q_start_m3h: 0.2, zero_mode: 13, zero_pa: null, zero_src: 0 }));
assert.deepStrictEqual([bd.src, bd.qStart, bd.zeroMode, bd.zeroPa, bd.zeroSrc], [2, 0.2, 13, null, 0]);
/* 옛 펌웨어: 형식 1 (새 열쇠 null) · 형식 칸이 없는 옛 수신기 · 아직 알림 없음 → HSC 만, 새 값은 모름 */
for (const c of [cal2({ format: 1, sdp_c_re_a: null, sdp_c_re_b: null, sdp_c_re_min: null, q_start_m3h: null, flow_src: null, zero_mode: null, zero_pa: null, zero_src: null }), calAir, null, undefined, {}]) {
  const o = X.fxBoard(c);
  assert.deepStrictEqual([o.two, o.src, o.s, o.qStart, o.zeroMode, o.zeroPa, o.zeroSrc], [false, 1, null, null, null, null, null]);
  assert.strictEqual(X.fxEff(o), 1);
}
/* 형식 2 인데 칸이 빠졌으면 펌웨어 기본값으로 (평균 · 문턱 끔 · 자동), 엉뚱한 번호도 */
bd = X.fxBoard({ format: 2 });
assert.deepStrictEqual([bd.two, bd.src, bd.s, bd.qStart, bd.zeroMode], [true, 0, null, 0, 15]);
assert.strictEqual(X.fxBoard(cal2({ flow_src: 7 })).src, 0);
assert.deepStrictEqual([X.fxEff(AVG), X.fxEff(ONLYH), X.fxEff(ONLYS), X.fxEff(OLD), X.fxEff(null), X.fxEff(undefined), X.fxEff({ two: false, src: 0 })], [0, 1, 2, 1, 1, 1, 1]);
/* 그 줄에 보드가 쓴 센서 */
assert.deepStrictEqual([X.fxPick(AVG, 85), X.fxPick(ONLYH, 85), X.fxPick(ONLYS, 85), X.fxPick(OLD, 85), X.fxPick(null, 85)], ["avg", "hsc", "sdp", "hsc", "hsc"]);
assert.deepStrictEqual([X.fxPick(AVG, null), X.fxPick(AVG, undefined), X.fxPick(ONLYS, null), X.fxPick(AVG, NaN)], ["hsc", "hsc", "hsc", "hsc"]);         /* SDP810 값 없음 → 남은 쪽 */
assert.deepStrictEqual([X.fxPick(AVG, 480), X.fxPick(AVG, 480.01), X.fxPick(AVG, -480.01), X.fxPick(ONLYS, 495), X.fxPick(ONLYS, -480)], ["avg", "hsc", "hsc", "hsc", "sdp"]);   /* ±480 Pa 까지만 믿음 */
assert.strictEqual(X.FX_SDP_RANGE, 480);
/* 줄 하나의 세 유량 */
const r0 = frow(0, 90, 85), qH0 = FX.fxFlow(90, 1100, 26, 102000, HSC, BIO).q, qS0 = FX.fxFlow(85, 1100, 26, 102000, SDP, BIO).q;
let rw = X.fxRow(r0, 102000, HSC, SDP, BIO, AVG);
assert.deepStrictEqual([rw.fh.q, rw.fs.q, rw.use, rw.fb], [qH0, qS0, "avg", false]); near(rw.qb, (qH0 + qS0) / 2, 1e-15, "평균");
rw = X.fxRow(r0, 102000, HSC, SDP, BIO, ONLYH); assert.deepStrictEqual([rw.qb, rw.use, rw.fb, rw.fs.q], [qH0, "hsc", false, qS0]);
rw = X.fxRow(r0, 102000, HSC, SDP, BIO, ONLYS); assert.deepStrictEqual([rw.qb, rw.use, rw.fb], [qS0, "sdp", false]);
for (const md of [OLD, undefined, null]) { rw = X.fxRow(r0, 102000, HSC, SDP, BIO, md); assert.deepStrictEqual([rw.qb, rw.use, rw.fb], [qH0, "hsc", false]); }
rw = X.fxRow(frow(0, 90, null), 102000, HSC, SDP, BIO, AVG); assert.deepStrictEqual([rw.qb, rw.use, rw.fb, rw.fs], [qH0, "hsc", true, null]);       /* 빠진 줄: HSC 로 넘어감 */
rw = X.fxRow(frow(0, 90, null), 102000, HSC, SDP, BIO, ONLYS); assert.deepStrictEqual([rw.qb, rw.use, rw.fb], [qH0, "hsc", true]);
rw = X.fxRow(frow(0, 90, 495), 102000, HSC, SDP, BIO, AVG); assert.deepStrictEqual([rw.qb, rw.use, rw.fb], [qH0, "hsc", true]);                     /* 범위 밖: 값은 있어도 안 씀 */
assert(rw.fs.q > qH0);                                                                                                                               /* (센서별 유량은 그대로 셈) */
rw = X.fxRow(frow(0, 90, 495), 102000, HSC, SDP, BIO, ONLYH); assert.strictEqual(rw.fb, false);                                                     /* HSC 로 고정한 판은 넘어간 게 아님 */
assert.strictEqual(X.fxRow(frow(0, null, 85), 102000, HSC, SDP, BIO, AVG), null);                                                                   /* HSC 값이 빠진 줄은 전처럼 뺌 */
/* 센서마다 제 식: SDP810 식을 바꾸면 SDP810 유량 · 평균만 바뀜 */
const SDP9 = { a: 0.95, b: -150, re_min: 1800 };
rw = X.fxRow(r0, 102000, HSC, SDP9, BIO, AVG);
assert.strictEqual(rw.fh.q, qH0); assert.strictEqual(rw.fs.q, FX.fxFlow(85, 1100, 26, 102000, SDP9, BIO).q); assert(rw.fs.q !== qS0);
near(rw.qb, (qH0 + rw.fs.q) / 2, 1e-15, "새 식 평균");

/* ⑭ 센서 적산 */
const sumOf = (rows, md, L) => { const a = FX.fxNew(); for (const r of rows) FX.fxAdd(a, r, 102000, HSC, SDP, BIO, md); return [a, FX.fxSum(a, L)]; };
const qOf = (rows) => rows.reduce((o, r) => { o.h += FX.fxFlow(r.dp_pa, 1100, 26, 102000, HSC, BIO).q; if (r.sdp810_pa !== null) o.s += FX.fxFlow(r.sdp810_pa, 1100, 26, 102000, SDP, BIO).q; return o; }, { h: 0, s: 0 });
const qw = qOf(win);
let [aA, sA] = sumOf(win, AVG, 50);
near(aA.qb, (qw.h + qw.s) / 2, 1e-12, "Σ보드 (평균)"); assert.strictEqual(aA.nf, 0);
near(sA.hscL, 50 * qw.h / ((qw.h + qw.s) / 2), 1e-9, "HSC 적산 (평균 판)"); near(sA.sdpL, 50 * qw.s / ((qw.h + qw.s) / 2), 1e-9, "SDP810 적산 (평균 판)");
near((sA.hscL + sA.sdpL) / 2, 50, 1e-9, "두 센서 적산의 평균 = 보드 적산"); assert(sA.hscL > 50 && sA.sdpL < 50);
assert.deepStrictEqual([sA.boardL, sA.fb, sA.rows], [50, 0, 4]);
near(sA.hscAirL / sA.hscL, sum0Air(), 1e-9, "공기 물성 비는 방식과 무관");
function sum0Air() { const [, s0] = sumOf(win, OLD, 50); return s0.hscAirL / s0.hscL; }
/* 교정 점에 쓸 평균 C · Re 는 센서별 유량에서 → 보드 방식과 무관 */
const [, sH] = sumOf(win, ONLYH, 50), [, sO] = sumOf(win, OLD, 50), [, sU] = sumOf(win, undefined, 50), [aS, sS] = sumOf(win, ONLYS, 50);
for (const s2 of [sH, sO, sU, sS]) { assert.deepStrictEqual(s2.hsc, sA.hsc); assert.deepStrictEqual(s2.sdp, sA.sdp); }
/* HSC 만 쓰는 판 (flow_src 1 · 옛 펌웨어 · 방식 안 줌): HSC 적산 = 보드 적산 그대로, 나머지는 12/17 낮의 식 (÷ Σq_hsc) 과 글자까지 같음 */
for (const s2 of [sH, sO, sU]) {
  assert.strictEqual(s2.hscL, 50); assert.strictEqual(s2.sdpL, 50 * qw.s / qw.h); assert.deepStrictEqual([s2.fb, s2.rows], [0, 4]);
  assert.deepStrictEqual(s2, sO);
}
/* SDP810 만: SDP810 적산 ≈ 보드 적산, HSC 적산 = × Σq_hsc ÷ Σq_sdp */
near(aS.qb, qw.s, 1e-12, "Σ보드 (SDP810 만)"); near(sS.sdpL, 50, 1e-9, "SDP810 적산 (SDP810 판)"); near(sS.hscL, 50 * qw.h / qw.s, 1e-9, "HSC 적산 (SDP810 판)");
/* 넘어간 줄이 섞임: 한 줄은 SDP810 없음, 한 줄은 범위 밖 → 그 줄들은 Σ보드에 HSC 유량. SDP810 값이 빠진 줄이 있으면 SDP810 적산은 없음, HSC 적산은 남 */
const mixW = [win[0], frow(1, 95, null), win[2], frow(3, 60, 495)];
let [aM, sM] = sumOf(mixW, AVG, 50);
const qM = [FX.fxFlow(90, 1100, 26, 102000, HSC, BIO).q, FX.fxFlow(95, 1100, 26, 102000, HSC, BIO).q, FX.fxFlow(20, 1100, 26, 102000, HSC, BIO).q, FX.fxFlow(60, 1100, 26, 102000, HSC, BIO).q];
const qMs = [FX.fxFlow(85, 1100, 26, 102000, SDP, BIO).q, FX.fxFlow(18.5, 1100, 26, 102000, SDP, BIO).q];
near(aM.qb, (qM[0] + qMs[0]) / 2 + qM[1] + (qM[2] + qMs[1]) / 2 + qM[3], 1e-12, "Σ보드 (넘어간 줄 섞임)");
assert.deepStrictEqual([aM.n, aM.ns, aM.nf, sM.fb, sM.rows, sM.sdpL], [4, 3, 2, 2, 4, null]);
near(sM.hscL, 50 * (qM[0] + qM[1] + qM[2] + qM[3]) / aM.qb, 1e-9, "HSC 적산 (넘어간 줄 섞임)");
[aM, sM] = sumOf([win[0], frow(3, 60, 495)], AVG, 50);                                                                                                /* 범위 밖 줄만: SDP810 값은 있어 SDP810 적산도 나옴 */
assert.deepStrictEqual([aM.ns, aM.nf], [2, 1]); assert(sM.sdpL > 0 && sM.fb === 1);
/* 12/17 낮에 시작해 둔 합 (qb · nf 없음) 에 줄을 이어 더해도 됨 — 그때까지는 HSC 만 */
const oldAcc = { n: 0, ns: 0, qh: 0, qs: 0, qha: 0, qsa: 0, ch: 0, rh: 0, cs: 0, rs: 0, dph: 0, dps: 0 };
FX.fxAdd(oldAcc, win[0], 102000, HSC, SDP, BIO); delete oldAcc.qb; delete oldAcc.nf;
assert.strictEqual(FX.fxSum(oldAcc, 50).hscL, 50);                                                                                                    /* 옛 합 그대로도 읽힘 */
FX.fxAdd(oldAcc, win[1], 102000, HSC, SDP, BIO, AVG);
near(oldAcc.qb, FX.fxFlow(90, 1100, 26, 102000, HSC, BIO).q + (FX.fxFlow(95, 1100, 26, 102000, HSC, BIO).q + FX.fxFlow(91, 1100, 26, 102000, SDP, BIO).q) / 2, 1e-12, "옛 합에 이어 더함");
assert.strictEqual(FX.fxSum(null, 50).hscL, null); assert.strictEqual(FX.fxSum(FX.fxNew(), 50).hscL, null);
assert.strictEqual(sumOf(win, AVG, null)[1].hscL, null);

/* ⑮ CSV — HSC 만 쓰는 판은 위 GOLD 와 글자 하나 안 다름 (방식을 안 줌 = 12/17 낮 · 옛 펌웨어 · 두 센서 펌웨어의 flow_src 1 · 보드가 알린 SDP810 식이 기본값) */
const sumMd = (md, g) => { const a = FX.fxNew(); for (const r of crows) FX.fxAdd(a, r, 102258, HSC, SDP, g || BIO, md); return FX.fxSum(a, 1.1); };
assert.strictEqual(csvOf({ mode: OLD, sum: sumMd(OLD) }), GOLD);
assert.strictEqual(csvOf({ mode: ONLYH, sum: sumMd(ONLYH) }), GOLD);
assert.strictEqual(csvOf({ mode: ONLYH, sum: sumMd(ONLYH), sdpFrom: "board", sens: "mismatch" }), GOLD);
assert.strictEqual(csvOf({ mode: null, sum: sumMd(null), sdpFrom: "bench", sens: null }), GOLD);
/* 평균 판: 'Error' 줄 아래 보드가 쓴 센서 · HSC 적산 · HSC 오차, 끝 줄이 바뀜. HSC 1.13 L +8.05 % · SDP810 1.07 L +1.47 % · 공기 1.09 L +3.98 % · 1.03 L −2.28 % (따로 짠 식) */
const GOLD2 = [
  "Datetime (Asia/Seoul),Report no,Differential pressure (Pa),Static pressure (Pa),Flow (Nm3/h),Total normal (NL),Total actual (L),Temperature (C),SDP810 differential pressure (Pa),SDP810 flow (Nm3/h)",
  "2026-12-17T16:53:02+09:00,51674,282.85,1089,0.902,1005.4,1080.6,25.9,268.86,0.845",
  "2026-12-17T16:53:04+09:00,51675,280.85,1093,0.899,1005.9,1081.1,25.9,270.74,0.848",
  "2026-12-17T16:53:06+09:00,51676,283.70,1090,0.904,1006.4,1081.7,26.0,270.46,0.847",
  "",
  "Summary,2026-12-17T16:53:02+09:00,2026-12-17T16:53:06+09:00",
  "Meter total normal (NL),1.00",
  "Meter total actual (L),1.10",
  "Gas meter actual (L),1.05",
  "Error (%),4.76",
  "Board flow source,average of HSC and SDP810",
  "HSC total actual (L),1.13",
  "HSC error (%),8.05",
  "SDP810 mean differential pressure (Pa),270.02",
  "SDP810 / HSC differential pressure,0.956",
  "SDP810 total actual (L),1.07",
  "SDP810 error (%),1.47",
  "HSC total actual with air properties (L),1.09",
  "HSC error with air properties (%),3.98",
  "SDP810 total actual with air properties (L),1.03",
  "SDP810 error with air properties (%),-2.28",
  "Note,The board itself calculates flow from the average of the HSC and SDP810 flows and falls back to the remaining sensor when one is missing or out of range. The HSC and SDP810 totals are calculated afterwards from the logged pressures - HSC with the board HSC coefficients and SDP810 with the bench SDP810 coefficients (a 0.93671 b -134.55 Re min 1774) - and scaled to the meter total by the ratio of the flow sums. Meter totals above use the firmware gas setting (biogas).",
  ""].join("\r\n");
assert.strictEqual(csvOf({ mode: AVG, sum: sumMd(AVG), sdpFrom: "board" }), GOLD2);
/* 줄마다의 칸 · 옛 요약 줄 이름과 차례는 그대로 (새 줄 3개만 끼어듦) */
const g1 = GOLD.split("\r\n"), g2 = GOLD2.split("\r\n");
assert.deepStrictEqual(g2.slice(0, 10), g1.slice(0, 10));
assert.deepStrictEqual(g2.slice(13, 21).map((l) => l.split(",")[0]), g1.slice(10, 18).map((l) => l.split(",")[0]));
assert.deepStrictEqual(g2.slice(10, 13).map((l) => l.split(",")[0]), ["Board flow source", "HSC total actual (L)", "HSC error (%)"]);
for (const ln of g2.slice(5, 21)) assert(ln.split(",").length <= 3, ln);
assert.strictEqual(g2[21].split(",").length, 2);                                                                                                      /* Note 줄에 쉼표 없음 */
/* SDP810 만 · 넘어간 줄 · 보드에 넣은 식 · 센서 상태 */
const csvS = csvOf({ mode: ONLYS, sum: sumMd(ONLYS) }).split("\r\n");
assert.deepStrictEqual(csvS.slice(10, 13), ["Board flow source,SDP810 only", "HSC total actual (L),1.17", "HSC error (%),11.56"]);
assert.deepStrictEqual(csvS.slice(15, 17), ["SDP810 total actual (L),1.10", "SDP810 error (%),4.76"]);
assert(csvS[21].startsWith("Note,The board itself calculates flow from SDP810 only and falls back"));
const crows2 = crows.map((r, i) => (i === 1 ? Object.assign({}, r, { sdp810_pa: 495 }) : r)), acc2 = FX.fxNew();
for (const r of crows2) FX.fxAdd(acc2, r, 102258, HSC, SDP, BIO, AVG);
const csvF = csvOf({ rows: crows2, mode: AVG, sum: FX.fxSum(acc2, 1.1), sdpFit: false }).split("\r\n");
assert.deepStrictEqual(csvF.slice(10, 13), ["Board flow source,average of HSC and SDP810 - 1 of 3 rows fell back to HSC only", "HSC total actual (L),1.12", "HSC error (%),7.01"]);
assert.deepStrictEqual(csvF.slice(15, 17), ["SDP810 total actual (L),1.18", "SDP810 error (%),12.54"]);
assert(csvOf({ mode: AVG, sum: sumMd(AVG), s: SDP9, sdpFrom: "board" }).includes("SDP810 with the SDP810 coefficients set on the board (a 0.95000 b -150.00 Re min 1800) - and scaled"));
assert(csvOf({ mode: AVG, sum: sumMd(AVG), s: SDP9, sdpFit: true, sdpFrom: "page" }).includes("SDP810 with the SDP810 coefficients fitted on the monitor page (a 0.95000"));
assert(csvOf({ mode: AVG, sum: sumMd(AVG), sens: "mismatch" }).includes("flow sums. The board reported a sensor mismatch during this test so the per-sensor totals are approximate. Meter totals above"));
assert(csvOf({ mode: AVG, sum: sumMd(AVG), sens: "both_bad" }).includes("The board reported both sensors bad during this test"));
assert(csvOf({ mode: AVG, sum: sumMd(AVG), known: false }).endsWith("gas setting (biogas - assumed because the board has not reported its calibration).\r\n"));
/* 평균 판 · 합이 없는 시험 (1분 보고): 새 줄 이름은 나오고 값은 빔 */
assert.deepStrictEqual(csvOf({ mode: AVG, sum: null }).split("\r\n").slice(10, 13), ["Board flow source,average of HSC and SDP810", "HSC total actual (L),", "HSC error (%),"]);

/* ⑯ 교정 이력 한 줄 글 */
const hl = (o) => X.fxHistText(o).line;
assert.strictEqual(hl({ kind: "applied", ms: T, changes: { c_re_b: { old: f32(-158.91), new: f32(43.09) }, c_re_a: { old: f32(0.97739), new: f32(0.94078) } }, who: "페이지", why: "12/17 공기 5점" }), "들어감: a 0.97739 → 0.94078 · b −158.91 → 43.09");
assert.strictEqual(X.fxHistText({ kind: "applied", changes: {}, who: "페이지", why: "12/17 공기 5점" }).note, "페이지 · 12/17 공기 5점");
assert.strictEqual(hl({ kind: "applied", changes: {}, fields: { flow_src: 0 } }), "들어감: 유량에 쓸 센서 두 센서 평균 · 값은 그대로");
assert.strictEqual(hl({ kind: "zero", ok: true, old_pa: -0.52, new_pa: -0.61, method_name: "SDP810 기준", result_name: "잡음", by_name: "원격", sdp_pa: 0.1 }), "영점 잡음: −0.52 → −0.61 Pa · SDP810 기준 · 원격");
assert.strictEqual(hl({ kind: "zero", ok: false, old_pa: -1, new_pa: -1, method_name: "원격 명령", result_name: "흐름 있음", by_name: "원격", sdp_pa: 12.5 }), "영점 거절: 흐름 있음 · 원격 · SDP810 12.50 Pa · 영점 그대로 −1.00 Pa");
assert.strictEqual(X.fxHistText({ kind: "zero", ok: false, result_name: "흐름 있음" }).bad, true);
assert.strictEqual(hl({ kind: "zero", old_pa: null, new_pa: 3.55, method: 3, result: 0, by: 1 }), "영점 잡음: 없음 → 3.55 Pa · SDP810 기준 · 켤 때");                /* 이름 글이 없으면 번호로 */
assert.strictEqual(hl({ kind: "zero", old_pa: null, new_pa: null, method: 0, result: 6, by: 3 }), "영점 거절: 영점 방식 설정이 막음 · 원격 · 영점 그대로 없음");
assert.strictEqual(hl({ kind: "zero", ok: false, old_pa: 1, new_pa: 1.2, method: 4, result: 8, by: 3 }).split(":")[0], "영점 저장 실패");
assert.strictEqual(hl({ kind: "command_set", fields: { sdp_c_re_min: 1900, sdp_c_re_a: 0.94078, sdp_c_re_b: 43.09 }, set_ms: T, who: "페이지" }), "명령 적음: SDP810 a 0.94078 · SDP810 b 43.09 · SDP810 Re 최소 1,900");
assert.strictEqual(hl({ kind: "command_set", fields: { q_start_m3h: null, flow_src: 2, zero_mode: 13 } }), "명령 적음: 유량에 쓸 센서 SDP810 · 영점 방식 켤 때 영점 + 버튼 영점 + 원격 영점 만 · 기본값으로 흐름 시작 문턱");   /* 파일 · 이력의 null = 그 칸만 기본값으로 */
assert.strictEqual(hl({ kind: "command_set", report: true }), "명령 적음: 지금 값 물어보기");
assert.strictEqual(hl({ kind: "command_set", reset: true }), "명령 적음: 모두 기본값으로");
assert.strictEqual(hl({ kind: "command_sent", sent_n: 3, path: "udp", cmd: "050C3E4CCCCD", fields: { q_start_m3h: 0.2 } }), "보냄: 3번째 · LTE · 흐름 시작 문턱 0.20 m³/h");
assert.strictEqual(hl({ kind: "changed", changes: { zero_mode: { old: 15, new: 0 }, q_start_m3h: { old: 0, new: 0.125 } }, pending_set_ms: T }), "값 바뀜: 흐름 시작 문턱 끔 → 0.125 m³/h · 영점 방식 자동 → 모두 끔 · 명령 없이 바뀜 · 걸려 있던 명령 있음");
assert.strictEqual(hl({ kind: "cancelled", reason: "replaced", fields: { c_re_a: 0.95 } }), "취소: 새 명령으로 바뀜 · a 0.95000");
assert.deepStrictEqual([X.fxHistText({ kind: "cancelled", reason: "invalid" }).bad, X.fxHistText({ kind: "cancelled", reason: "removed" }).bad, hl({ kind: "cancelled", reason: "removed" })], [true, false, "취소: 지움"]);
assert.strictEqual(hl({ kind: "first_report", values: { c_re_a: f32(0.97739), c_re_b: f32(-158.91), c_re_min: 1725, throat_mm: 4, inlet_mm: 16, visc_upas: f32(13.18), visc_s_k: 220, molar_gmol: f32(27.228) }, set_fields: [] }),
  "처음 알림: a 0.97739 · b −158.91 · Re 최소 1,725 · 점성 13.18 · S 220 · 몰질량 27.228 · 목 지름 4 · 입구 지름 16");
assert.strictEqual(hl({ kind: "cal_event", cal: { changed_fields: ["c_re_a", "q_start_m3h"], field_name: "c_re_a", via_name: "LTE", old: 0.5, new: 1 } }), "보드 기록: 교정값 바뀜 · a 0.50000 → 1.00000 · 바뀐 칸 2개 (a · 흐름 시작 문턱) · LTE 로 받음");
assert.strictEqual(hl({ kind: "cal_event", event_seq: 505, start_unix: 1764577152, changed: 0, changed_fields: [], field: 0, field_name: null, cmd_via: 1, cmd_via_name: "LoRa", old: null, new: null, via: "lte" }), "보드 기록: 교정값 바뀜 · 바뀐 칸 없음 (같은 값) · LoRa 로 받음");   /* 이력 줄: 명령이 온 길 = cmd_via_name (via 는 기록이 온 길) */
assert.deepStrictEqual([hl({ kind: "뭔가" }), hl({}), hl(null), X.fxHistText({ kind: "applied" }).note], ["뭔가", "모름", "모름", ""]);
/* 값 글 */
assert.deepStrictEqual([X.fxValTxt("q_start_m3h", 0), X.fxValTxt("q_start_m3h", 0.2), X.fxValTxt("q_start_m3h", 1), X.fxValTxt("q_start_m3h", 0.1234), X.fxValTxt("flow_src", 1), X.fxValTxt("zero_mode", 15), X.fxValTxt("zero_mode", 2), X.fxValTxt("zero_src", 4), X.fxValTxt("zero_pa", -0.5), X.fxValTxt("c_re_b", null)],
  ["끔", "0.20 m³/h", "1.00 m³/h", "0.1234 m³/h", "HSC", "자동", "SDP810 따라가기 만", "원격 · SDP810 기준", "−0.50 Pa", "없음"]);
/* 이벤트 기록 종류 8–11 (수신기가 글을 안 줬을 때) — proto_A 의 시험 벡터를 푼 꼴 */
assert.strictEqual(X.fxEvText({ kind: 8, sens: { dp_hsc_pa: 40, dp_sdp_pa: 30, used: 3, phase: 1 } }), "이어지는 중 · HSC 40.00 Pa · SDP810 30.00 Pa · 쓰는 센서 둘 중 작은 쪽");
assert.strictEqual(X.fxEvText({ kind: 9, sens: { dp_hsc_pa: null, dp_sdp_pa: null, why: 5, phase: 0 } }), "선 때 · HSC 없음 · SDP810 없음 · 까닭 HSC 못 읽음 + SDP810 못 읽음 · 없음");
assert.strictEqual(X.fxEvText({ kind: 9, sens: { dp_hsc_pa: 1, dp_sdp_pa: 2, why_names: ["가", "나"], phase_name: "풀림" } }), "풀림 · HSC 1.00 Pa · SDP810 2.00 Pa · 까닭 가 + 나");
assert.strictEqual(X.fxEvText({ kind: 10, zero: { old_pa: null, new_pa: 3.55, method: 3, result: 0, sdp_pa: -0.2, meas_pa: 3.55, spread_pa: 0.4, by: 1 } }), "영점 잡음: 없음 → 3.55 Pa · SDP810 기준 · 켤 때 · 흔들림 0.4 Pa");
assert.strictEqual(X.fxEvText({ kind: 10, zero: { old_pa: -1, new_pa: -1, method: 4, result: 2, sdp_pa: 12.5, meas_pa: null, spread_pa: null, by: 3 } }), "영점 거절: 흐름 있음 (SDP810 이 ±1 Pa 밖) · 원격 · SDP810 12.50 Pa · 영점 그대로 −1.00 Pa");
assert.strictEqual(X.fxEvText({ kind: 11, cal: { changed: 0x0801, changed_fields: ["c_re_a", "q_start_m3h"], field: 1, field_name: "c_re_a", via: 2, old: 0.5, new: 1 } }), "a 0.50000 → 1.00000 · 바뀐 칸 2개 (a · 흐름 시작 문턱) · LTE 로 받음");
assert.strictEqual(X.fxEvText({ kind: 11, cal: { changed: 0, changed_fields: [], field: 0, via: 1, old: null, new: null } }), "바뀐 칸 없음 (같은 값) · LoRa 로 받음");
assert.deepStrictEqual([X.fxEvText({ kind: 1 }), X.fxEvText({ kind: 7 }), X.fxEvText(null)], [null, null, null]);
assert(typeof X.fxEvText({ kind: 8 }) === "string" && typeof X.fxEvText({ kind: 10 }) === "string" && typeof X.fxEvText({ kind: 11 }) === "string");   /* 칸이 다 빠져도 안 죽음 */

/* ⑰ 고르기 → set_cal 인자 */
const WHO = "페이지";
/* 기본값과 같은 값은 '기본값으로' (reset_fields), 아니면 값 */
assert.deepStrictEqual([X.fxCalChange("flow_src", 0), X.fxCalChange("flow_src", 1), X.fxCalChange("flow_src", 2)], [{ reset: ["flow_src"] }, { fields: { flow_src: 1 } }, { fields: { flow_src: 2 } }]);
assert.deepStrictEqual([X.fxCalChange("q_start_m3h", 0), X.fxCalChange("q_start_m3h", 0.2), X.fxCalChange("zero_mode", 15), X.fxCalChange("zero_mode", 13)], [{ reset: ["q_start_m3h"] }, { fields: { q_start_m3h: 0.2 } }, { reset: ["zero_mode"] }, { fields: { zero_mode: 13 } }]);
/* 걸린 것이 없을 때: 유량에 쓸 센서 세 단추 · 문턱 · 영점 방식 */
assert.deepStrictEqual(X.fxCalArgs(null, X.fxCalChange("flow_src", 2)), { flow_src: 2, who: WHO });
assert.deepStrictEqual(X.fxCalArgs(null, X.fxCalChange("flow_src", 1), "  HSC 만 비교  "), { flow_src: 1, who: WHO, why: "HSC 만 비교" });
assert.deepStrictEqual(X.fxCalArgs(undefined, X.fxCalChange("flow_src", 0), ""), { reset_fields: ["flow_src"], who: WHO });
assert.deepStrictEqual(X.fxCalArgs({ report: true, set_ms: T }, X.fxCalChange("q_start_m3h", 0.2), "   "), { q_start_m3h: 0.2, who: WHO });               /* 물어보기만 걸려 있었음 → 새 것만 */
assert.deepStrictEqual(X.fxCalArgs(null, X.fxCalChange("q_start_m3h", 0.35)), { q_start_m3h: 0.35, who: WHO });
assert.deepStrictEqual(X.fxCalArgs(null, X.fxCalChange("zero_mode", 15)), { reset_fields: ["zero_mode"], who: WHO });
assert.strictEqual(X.fxCalArgs(null, { fields: { flow_src: 2 } }, "가".repeat(300)).why.length, 200);
/* 보내던 칸과 합침: HSC 식을 보내는 중에 센서를 바꿈 → 식 3칸 + 새 칸 */
const pendH = { fields: { c_re_a: 0.94078, c_re_b: 43.09, c_re_min: 1900 }, set_ms: T, who: "페이지", why: "옛 까닭" };
assert.deepStrictEqual(X.fxCalArgs(pendH, X.fxCalChange("flow_src", 2), "새 까닭"), { c_re_a: 0.94078, c_re_b: 43.09, c_re_min: 1900, flow_src: 2, who: WHO, why: "새 까닭" });
assert.deepStrictEqual(X.fxCalArgs(pendH, { fields: { sdp_c_re_a: 0.95, sdp_c_re_b: -150, sdp_c_re_min: 1800 } }), { c_re_a: 0.94078, c_re_b: 43.09, c_re_min: 1900, sdp_c_re_a: 0.95, sdp_c_re_b: -150, sdp_c_re_min: 1800, who: WHO });
/* 같은 칸은 이번 것이 이김: 값 → 다른 값 · 값 → 기본값으로 · 기본값으로 → 값 */
const pendS = { fields: { q_start_m3h: 0.2, flow_src: 2, zero_mode: null }, set_ms: T };   /* 서버가 적는 꼴: null = 그 칸만 기본값으로 (reset_fields 열쇠는 파일에 없음) */
assert.deepStrictEqual(X.fxCalArgs(pendS, X.fxCalChange("flow_src", 1)), { q_start_m3h: 0.2, flow_src: 1, reset_fields: ["zero_mode"], who: WHO });
assert.deepStrictEqual(X.fxCalArgs(pendS, X.fxCalChange("flow_src", 0)), { q_start_m3h: 0.2, reset_fields: ["flow_src", "zero_mode"], who: WHO });
assert.deepStrictEqual(X.fxCalArgs(pendS, X.fxCalChange("zero_mode", 7)), { q_start_m3h: 0.2, flow_src: 2, zero_mode: 7, who: WHO });
assert.deepStrictEqual(X.fxCalArgs(pendS, { reset: ["sdp_c_re_a", "sdp_c_re_b", "sdp_c_re_min"] }), { q_start_m3h: 0.2, flow_src: 2, reset_fields: ["sdp_c_re_a", "sdp_c_re_b", "sdp_c_re_min", "zero_mode"], who: WHO });
/* 적어 둔 파일의 다른 열쇠(set_ms · who · why · 모르는 칸)는 인자로 안 샘, 목 · 입구 지름은 여기서 못 넣음 */
assert.deepStrictEqual(Object.keys(X.fxCalArgs({ fields: { c_re_a: 0.95, throat_mm: 4.1, junk: 1 }, set_ms: T, who: "남", why: "옛" }, { fields: { flow_src: 2 } })), ["c_re_a", "flow_src", "who"]);
for (const k of Object.keys(X.fxCalArgs(pendS, X.fxCalChange("zero_mode", 7), "왜"))) assert(X.FX_SET.concat(["reset_fields", "who", "why"]).includes(k), k);
/* 걸려 있는 값 읽기 */
assert.deepStrictEqual([X.fxPend(pendS, "flow_src"), X.fxPend(pendS, "zero_mode"), X.fxPend(pendS, "sdp_c_re_a"), X.fxPend(null, "flow_src"), X.fxPend({ reset: true }, "zero_mode"), X.fxPend({ reset: true }, "c_re_a"), X.fxPend({ report: true }, "flow_src")],
  [2, 15, undefined, undefined, 15, 0.97739, undefined]);
/* 영점 방식 칸 뒤집기: 보드 값(또는 보내는 중인 값) 위에서 한 비트 — 자동(15)에서 'SDP810 따라가기'를 끄면 13, 다시 켜면 기본값으로 */
const zmToggle = (file, boardMode, bit) => { const p = X.fxPend(file, "zero_mode"), base = p !== undefined ? p : boardMode; return X.fxCalArgs(file, X.fxCalChange("zero_mode", base ^ (1 << bit))); };
assert.deepStrictEqual(zmToggle(null, 15, 1), { zero_mode: 13, who: WHO });
assert.deepStrictEqual(zmToggle(null, 13, 1), { reset_fields: ["zero_mode"], who: WHO });
assert.deepStrictEqual(zmToggle(null, 15, 0), { zero_mode: 14, who: WHO });
assert.deepStrictEqual(zmToggle(null, 15, 3), { zero_mode: 7, who: WHO });
assert.deepStrictEqual(zmToggle(null, 0, 2), { zero_mode: 4, who: WHO });
assert.deepStrictEqual(zmToggle({ fields: { zero_mode: 13 }, set_ms: T }, 15, 3), { zero_mode: 5, who: WHO });                                        /* 13 을 보내는 중에 '원격'도 끔 → 5 */
assert.deepStrictEqual(zmToggle({ fields: { zero_mode: 13, flow_src: 2 }, set_ms: T }, 15, 1), { flow_src: 2, reset_fields: ["zero_mode"], who: WHO });    /* 다시 켜면 기본값으로 · 다른 칸은 그대로 */
assert.deepStrictEqual(zmToggle({ fields: { zero_mode: null }, set_ms: T }, 5, 2), { zero_mode: 11, who: WHO });                                      /* 기본값(15)으로 되돌리는 중에 '버튼'을 끔 */
/* 다른 명령 (물어보기 · 취소 · 영점) 에도 누가 · 왜 */
assert.deepStrictEqual(X.fxCmdArgs({ report: true }, ""), { report: true, who: WHO });
assert.deepStrictEqual(X.fxCmdArgs({ cancel: true }, "잘못 눌림"), { cancel: true, who: WHO, why: "잘못 눌림" });
assert.deepStrictEqual(X.fxCmdArgs({}, undefined), { who: WHO });
assert.deepStrictEqual(X.fxCmdArgs({ flow_src: 2, who: "다른 이" }, null), { flow_src: 2, who: WHO });


/* ⑲ 서버가 실제로 만드는 꼴 — bench/server/test_cal14.py (test_split · test_blocked · test_page_tool) · test_zero.py 의 예 */
{
  const hasBad = (t) => /undefined|null|NaN|\[object/.test(t);
  /* 적어 둔 파일: null = 그 칸만 기본값으로 */
  const realFile = { fields: { c_re_a: 0.95, q_start_m3h: null, flow_src: 2 }, set_ms: T, who: "페이지", why: "시험" };
  assert.deepStrictEqual(X.fxFileParts(realFile), { vals: { c_re_a: 0.95, flow_src: 2 }, resets: ["q_start_m3h"] });
  assert.deepStrictEqual(["q_start_m3h", "flow_src", "c_re_a", "zero_mode"].map((k) => X.fxPend(realFile, k)), [0, 2, 0.95, undefined]);   /* 되돌리는 중인 칸은 기본값이 걸린 것 */
  assert.deepStrictEqual([X.fxPend({ fields: { zero_mode: null } }, "zero_mode"), X.fxPend({ fields: { sdp_c_re_a: null } }, "sdp_c_re_a"), X.fxPend({ fields: { c_re_a: null } }, "c_re_a")], [15, 0.93671, 0.97739]);
  /* 합치기: 걸려 있던 null 은 reset_fields 로 다시 보냄 · 같은 칸은 이번 것이 이김 */
  assert.deepStrictEqual(X.fxCalArgs(realFile, X.fxCalChange("zero_mode", 13), "왜"), { c_re_a: 0.95, flow_src: 2, zero_mode: 13, reset_fields: ["q_start_m3h"], who: WHO, why: "왜" });
  assert.deepStrictEqual(X.fxCalArgs(realFile, X.fxCalChange("q_start_m3h", 0.2)), { c_re_a: 0.95, q_start_m3h: 0.2, flow_src: 2, who: WHO });
  assert.deepStrictEqual(X.fxCalArgs(realFile, X.fxCalChange("flow_src", 0)), { c_re_a: 0.95, reset_fields: ["q_start_m3h", "flow_src"], who: WHO });
  assert.deepStrictEqual(X.fxCalArgs({ fields: { sdp_c_re_a: null, sdp_c_re_b: null, sdp_c_re_min: null }, set_ms: T }, X.fxCalChange("flow_src", 2)), { flow_src: 2, reset_fields: ["sdp_c_re_a", "sdp_c_re_b", "sdp_c_re_min"], who: WHO });
  for (const a of [X.fxCalArgs(realFile, {}), X.fxCalArgs(realFile, X.fxCalChange("flow_src", 1)), X.fxCalArgs({ fields: { zero_mode: null } }, { reset: ["flow_src"] })]) {
    for (const [k, v] of Object.entries(a)) assert(v !== null && v !== undefined && k !== "fields" && k !== "reset", k);   /* 인자에 null · 파일 열쇠가 안 샘 */
    for (const k of a.reset_fields || []) assert(!(k in a), k + " 에 값도 넣고 기본값으로도");                              /* 서버가 거절하는 꼴 */
  }
  /* flow_src · zero_mode 는 정수로 (서버가 소수를 거절) */
  const ai = X.fxCalArgs({ fields: { flow_src: 2.0000001, zero_mode: 12.9999999 } }, { fields: { q_start_m3h: 0.2 } });
  assert.deepStrictEqual([ai.flow_src, ai.zero_mode, ai.q_start_m3h], [2, 13, 0.2]);
  /* 깨진 파일 */
  for (const bad of [null, undefined, 5, "x", {}, { fields: null }, { fields: [1, 2] }, { fields: { c_re_a: "0.95", x: NaN } }, { report: true }]) assert.deepStrictEqual(X.fxFileParts(bad), { vals: {}, resets: [] });
  /* 명령 나누기 (수신기 cal_parts): 6칸까지 한 명령 · 넘으면 옛 칸 · 새 칸 */
  const p1 = { c_re_a: 0.95, c_re_b: -150, c_re_min: 1800, visc_upas: 18 }, p2 = { sdp_c_re_a: 0.94, sdp_c_re_b: -140, sdp_c_re_min: 1774, q_start_m3h: 0.2, flow_src: 2 }, f9 = Object.assign({}, p2, p1);
  assert.deepStrictEqual(X.fxSplit(f9), [Object.keys(p1), Object.keys(p2)]);
  assert.deepStrictEqual(X.fxSplit(p2), [Object.keys(p2)]);
  assert.deepStrictEqual(X.fxSplit({ c_re_a: 1, c_re_b: 1, c_re_min: 1, visc_upas: 1, visc_s_k: 1, molar_gmol: 1 }).length, 1);
  assert.deepStrictEqual(X.fxSplit({ c_re_a: 1, c_re_b: 1, c_re_min: 1, visc_upas: 1, visc_s_k: 1, molar_gmol: 1, zero_mode: null }), [["c_re_a", "c_re_b", "c_re_min", "visc_upas", "visc_s_k", "molar_gmol"], ["zero_mode"]]);   /* null 칸도 한 칸 */
  assert.deepStrictEqual([X.fxSplit(null), X.fxSplit({})], [[[]], [[]]]);
  /* 나눈 명령의 진행 (cal_want.parts · part) — test_split 의 차례 */
  const part = (f, n, ms, done) => ({ fields: f, sent_n: n, sent_ms: ms, done_ms: done });
  const want = (pt, a, b, extra) => Object.assign({ fields: f9, set_ms: T, who: "유섭", why: "두 식 다시 맞춤", sent_n: a.sent_n + b.sent_n, sent_ms: b.sent_ms || a.sent_ms, part: pt, parts: [a, b] }, extra);
  const st0 = want(1, part(p1, 0, null, null), part(p2, 0, null, null)), st1 = want(1, part(p1, 2, T + 140 * S, null), part(p2, 0, null, null)), st2 = want(2, part(p1, 2, T + 140 * S, T + 150 * S), part(p2, 1, T + 150 * S, null));
  assert.strictEqual(X.fxPartsOf(st0).text, "2개로 나눠 보냄 · 0/2 들어감 · 1번째 명령 보낼 차례");
  assert.deepStrictEqual([X.fxPartsOf(st1).text, X.fxPartsOf(st1).ms], ["2개로 나눠 보냄 · 0/2 들어감 · 1번째 명령 보내는 중 (2번째)", T + 140 * S]);
  assert.deepStrictEqual(X.fxPartsOf(st2), { n: 2, done: 1, part: 2, sent: 1, ms: T + 150 * S, text: "2개로 나눠 보냄 · 1/2 들어감 · 2번째 명령 보내는 중 (1번째)" });
  const dn = { fields: f9, set_ms: T, done_ms: T + 260 * S, sent_n: 3, parts: [part(p1, 2, T + 140 * S, T + 150 * S), part(p2, 1, T + 150 * S, T + 260 * S)] };   /* cal_done */
  assert.deepStrictEqual([X.fxPartsOf(dn).text, X.fxPartsOf(dn).done], ["2개로 나눠 보냄 · 2/2 들어감", 2]);
  assert.strictEqual(X.fxPartsOf(Object.assign({}, st2, { part: undefined })).part, 2);                                       /* part 가 빠지면 아직 안 들어간 첫 명령 */
  assert.strictEqual(X.fxPartsOf(Object.assign({}, st2, { part: 9 })).part, 2);
  assert.strictEqual(X.fxPartsOf(want(1, part(p1, 1, T, null), part(p2, 0, null, T + 9 * S))).text, "2개로 나눠 보냄 · 1/2 들어감 · 1번째 명령 보내는 중 (1번째)");   /* 둘째만 들어가 있던 꼴 (test_split_edge) */
  for (const none of [null, undefined, {}, { fields: p2, set_ms: T, sent_n: 2, sent_ms: T }, { parts: [part(p1, 1, T, null)] }, { parts: "x" }]) assert.strictEqual(X.fxPartsOf(none), null);   /* 안 나뉜 명령 */
  assert(!hasBad(X.fxPartsOf({ parts: [{}, {}] }).text));

  /* 이력: 수신기가 적는 종류마다 한 줄 */
  const names = [Object.keys(p1), Object.keys(p2)], head = (kind, x) => Object.assign({ ms: T, time: "2026-12-17 20:00:00 +0900", eui: "aaaaaaaaaaaaaa33", name: "gm-pcb3-3", kind }, x);
  const cmdL = { fields: f9, set_ms: T, who: "유섭", why: "두 식 다시 맞춤", parts: names };
  const oldFw = "계량기 펌웨어가 옛 판(교정값 보고 형식 1)이라 새 칸(flow_src)을 못 받음 — 안 보냄. 펌웨어를 올려 형식 2 보고가 오면 보냄";
  const oldFwZ = "계량기 펌웨어가 옛 판(교정값 보고 형식 1)이라 원격 영점(명령 0A)을 모름 — 안 보냄. 펌웨어를 올려 형식 2 보고가 오면 보냄";
  const zev = (x) => head("zero", Object.assign({ event_seq: 33, start_unix: 1797400000, start: "2026-12-17T20:00:00", old_pa: 3.55, new_pa: 5.2, method: 4, method_name: "원격 명령(SDP810 기준)", result: 0, result_name: "잡음", ok: true,
    sdp_pa: 0.1, meas_pa: 5.2, spread_pa: 0.4, by: 3, by_name: "원격 명령", text: "영점 잡음 · 원격 명령 · 원격 명령(SDP810 기준) · 3.55 Pa → 5.20 Pa", via: "lte" }, x));
  const L = {
    command_set: head("command_set", cmdL),
    sent1: head("command_sent", Object.assign({ sent_n: 1, path: "udp", cmd: "05013F733333", part: 1, part_sent_n: 1, part_fields: p1 }, cmdL)),
    part_applied: head("part_applied", Object.assign({ part: 1, part_fields: p1, changes: { c_re_a: { old: f32(0.97739), new: f32(0.95) }, c_re_b: { old: f32(-158.91), new: -150 }, c_re_min: { old: 1725, new: 1800 }, visc_upas: { old: f32(13.18), new: 18 } }, via: "lte" }, cmdL)),
    sent3: head("command_sent", Object.assign({ sent_n: 3, path: "udp", cmd: "0509", part: 2, part_sent_n: 1, part_fields: p2 }, cmdL)),
    applied: head("applied", Object.assign({ changes: { c_re_a: { old: f32(0.95), new: f32(0.95) }, flow_src: { old: 0, new: 2 }, q_start_m3h: { old: 0, new: 0.2 } }, set_fields: { old: ["c_re_a"], new: ["c_re_a", "flow_src"] }, via: "lte", sent_n: 3 }, cmdL)),
    sentPlain: head("command_sent", { sent_n: 2, path: "udp", cmd: "058C00000000", fields: { q_start_m3h: null }, set_ms: T, who: "", why: "" }),
    changedFmt: head("changed", { changes: { flow_src: { old: null, new: 0 }, zero_mode: { old: null, new: 15 } }, format: { old: 1, new: 2 }, via: "lte" }),
    changedSet: head("changed", { changes: {}, set_fields: { old: ["flow_src"], new: [] }, via: "lte" }),
    cancelled: head("cancelled", Object.assign({ reason: "removed", sent_n: 1 }, cmdL)),
    cancelled0: head("cancelled", { reason: "replaced", sent_n: 0, fields: { flow_src: null }, set_ms: T, who: "", why: "" }),
    blocked: head("blocked", { reason: oldFw, fields: { flow_src: 1 }, set_ms: T, who: "유섭", why: "" }),
    first2: head("first_report", { values: { c_re_a: f32(0.97739), c_re_b: f32(-158.91), c_re_min: 1725, throat_mm: 4, inlet_mm: 16, visc_upas: f32(13.18), visc_s_k: 220, molar_gmol: f32(27.228), sdp_c_re_a: f32(0.93671), sdp_c_re_b: f32(-134.55), sdp_c_re_min: 1774, q_start_m3h: 0, flow_src: 0, zero_mode: 15 },
      set_fields: [], zero_pa: 1, zero_src_name: "원격 명령", via: "lte" }),
    first2none: head("first_report", { values: { c_re_a: f32(0.97739) }, set_fields: [], zero_pa: null, zero_src_name: "없음", via: "lte" }),
    zeroCmd: zev({ command: { set_ms: T, who: "유섭", why: "설치 뒤 영점", sent_n: 2 } }),
    zeroRej: zev({ old_pa: -1, new_pa: -1, result: 2, result_name: "흐름 있음", ok: false, sdp_pa: 12.5, meas_pa: null, spread_pa: null, command: { set_ms: T, who: "", why: "", sent_n: 1 } }),
    zeroBoot: zev({ old_pa: null, new_pa: 3.55, method: 3, method_name: "SDP810 기준", by: 1, by_name: "켤 때" }),
    cal_event: head("cal_event", { event_seq: 504, start_unix: 1797400000, start: "2026-12-17T20:00:00", changed: 0x0801, changed_fields: ["c_re_a", "q_start_m3h"], field: 1, field_name: "c_re_a", cmd_via: 2, cmd_via_name: "LTE", old: 0.5, new: 1, text: "교정값 바뀜 · LTE 명령 · 바뀐 칸 c_re_a, q_start_m3h · c_re_a 0.5 → 1", via: "lte" }),
    zero_set: head("zero_set", { set_ms: T, who: "유섭", why: "설치 뒤 영점" }),
    zero_sent: head("zero_sent", { sent_n: 2, path: "udp", cmd: "0A", set_ms: T, who: "유섭", why: "설치 뒤 영점" }),
    zero_cancelled: head("zero_cancelled", { reason: "removed", sent_n: 1, set_ms: T, who: "", why: "" }),
    zero_blocked: head("zero_blocked", { reason: oldFwZ, set_ms: T, who: "페이지", why: "" }),
  };
  const want2 = {
    command_set: "명령 적음: a 0.95000 · b −150.00 · Re 최소 1,800 · SDP810 a 0.94000 · SDP810 b −140.00 · SDP810 Re 최소 1,774 · 점성 18 · 흐름 시작 문턱 0.20 m³/h · 유량에 쓸 센서 SDP810 · 명령 2개로 나눠 보냄",
    sent1: "보냄: 1번째 · LTE · 나눈 명령 1/2 (1번째) · a 0.95000 · b −150.00 · Re 최소 1,800 · 점성 18",
    part_applied: "일부 들어감: 나눈 명령 1/2 · a 0.97739 → 0.95000 · b −158.91 → −150.00 · Re 최소 1,725 → 1,800 · 점성 13.18 → 18",
    sent3: "보냄: 3번째 · LTE · 나눈 명령 2/2 (1번째) · SDP810 a 0.94000 · SDP810 b −140.00 · SDP810 Re 최소 1,774 · 흐름 시작 문턱 0.20 m³/h · 유량에 쓸 센서 SDP810",
    applied: "들어감: a 0.95000 → 0.95000 · 흐름 시작 문턱 끔 → 0.20 m³/h · 유량에 쓸 센서 두 센서 평균 → SDP810 · 명령 2개로 나눠 보냄",
    sentPlain: "보냄: 2번째 · LTE · 기본값으로 흐름 시작 문턱",
    changedFmt: "값 바뀜: 유량에 쓸 센서 없음 → 두 센서 평균 · 영점 방식 없음 → 자동 · 보고 형식 1 → 2 (펌웨어가 바뀜) · 명령 없이 바뀜",
    changedSet: "값 바뀜: 넣은 칸 표시만 바뀜 · 명령 없이 바뀜",
    cancelled: "취소: 지움 · 1번 보낸 뒤 · a 0.95000 · b −150.00 · Re 최소 1,800 · SDP810 a 0.94000 · SDP810 b −140.00 · SDP810 Re 최소 1,774 · 점성 18 · 흐름 시작 문턱 0.20 m³/h · 유량에 쓸 센서 SDP810",
    cancelled0: "취소: 새 명령으로 바뀜 · 기본값으로 유량에 쓸 센서",
    blocked: "막힘: " + oldFw + " · 유량에 쓸 센서 HSC",
    first2: "처음 알림: a 0.97739 · b −158.91 · Re 최소 1,725 · SDP810 a 0.93671 · SDP810 b −134.55 · SDP810 Re 최소 1,774 · 점성 13.18 · S 220 · 몰질량 27.228 · 목 지름 4 · 입구 지름 16 · 흐름 시작 문턱 끔 · 유량에 쓸 센서 두 센서 평균 · 영점 방식 자동 · 영점 1.00 Pa (원격 명령)",
    first2none: "처음 알림: a 0.97739 · 영점 없음",
    zeroCmd: "영점 잡음: 3.55 → 5.20 Pa · 원격 명령(SDP810 기준) · 원격 영점 명령의 결과 (2번 보냄)",
    zeroRej: "영점 거절: 흐름 있음 · 원격 명령 · SDP810 12.50 Pa · 영점 그대로 −1.00 Pa · 원격 영점 명령의 결과",
    zeroBoot: "영점 잡음: 없음 → 3.55 Pa · SDP810 기준 · 켤 때",
    cal_event: "보드 기록: 교정값 바뀜 · a 0.50000 → 1.00000 · 바뀐 칸 2개 (a · 흐름 시작 문턱) · LTE 로 받음",
    zero_set: "영점 명령 적음: 지금 영점 잡기 (명령 0A)",
    zero_sent: "영점 명령 보냄: 2번째 · LTE",
    zero_cancelled: "영점 명령 취소: 지움 · 1번 보낸 뒤",
    zero_blocked: "영점 명령 막힘: " + oldFwZ,
  };
  for (const k of Object.keys(L)) { const h = X.fxHistText(L[k]); assert.strictEqual(h.line, want2[k], k); assert(!hasBad(h.line + "|" + h.note + "|" + h.what), k + ": " + h.line); }
  assert.deepStrictEqual(Object.keys(L).sort(), Object.keys(want2).sort());
  /* 수신기가 적는 종류 14가지가 다 이름을 가짐 (모르는 종류는 종류 글 그대로 — 수신기가 준 text 가 있으면 그것) */
  const kinds = ["command_set", "command_sent", "applied", "part_applied", "changed", "cancelled", "blocked", "first_report", "zero", "cal_event", "zero_set", "zero_sent", "zero_cancelled", "zero_blocked"];
  for (const k of kinds) { const h = X.fxHistText({ kind: k }); assert(h.what && h.what !== k && !/[a-z_]{4,}/.test(h.what) && !hasBad(h.line), k + ": " + h.line); }   /* 칸이 다 빠져도 안 죽고 글이 깨끗함 */
  assert.deepStrictEqual(kinds.filter((k) => X.fxHistText({ kind: k }).bad), ["blocked", "zero", "zero_blocked"]);
  assert.strictEqual(hl({ kind: "ota_note", text: "갱신 중 교정값 보고" }), "ota_note: 갱신 중 교정값 보고");
  /* 누가 · 왜: 줄의 who · why, 원격 영점의 결과 줄은 command 안의 것. 빈 글은 뺌 */
  assert.deepStrictEqual([L.command_set, L.zeroCmd, L.zeroRej, L.blocked, L.zero_cancelled, L.cal_event].map((l) => X.fxHistText(l).note), ["유섭 · 두 식 다시 맞춤", "유섭 · 설치 뒤 영점", "", "유섭", "", ""]);
  assert.deepStrictEqual([L.zeroRej, L.blocked, L.zero_blocked, L.cancelled, L.applied].map((l) => X.fxHistText(l).bad), [true, true, true, false, false]);
  assert.strictEqual(X.fxHistText(head("cancelled", { reason: "invalid", sent_n: 0, fields: { flow_src: 1 }, who: "", why: "" })).bad, true);
  assert.strictEqual(X.fxHistText(head("zero_cancelled", { reason: "invalid", sent_n: 0 })).line, "영점 명령 취소: 틀린 명령이라 버림");
  /* 영점 결과 (zero_done · zero_last — 서버 이름 그대로): 방법 글에 든 '누가'는 한 번만 */
  const zdOk = { set_ms: T, who: "유섭", why: "", sent_n: 2, done_ms: T + 9 * S, ok: true, result: 0, result_name: "잡음", old_pa: 3.55, new_pa: 5.2, method: 4, method_name: "원격 명령(SDP810 기준)", sdp_pa: 0.1, meas_pa: 5.2, spread_pa: 0.4, by_name: "원격 명령", start_unix: 1797400000, event_seq: 33, via: "lte", text: "…" };
  assert.deepStrictEqual(X.fxZeroTxt(zdOk), { ok: true, what: "영점 잡음", text: "3.55 → 5.20 Pa · 원격 명령(SDP810 기준)" });
  assert.strictEqual(X.fxZeroTxt(Object.assign({}, zdOk, { ok: false, result: 3, result_name: "값이 흔들림", new_pa: 3.55, spread_pa: 4 })).text, "값이 흔들림 · 원격 명령 · SDP810 0.10 Pa · 영점 그대로 3.55 Pa");

  /* 이벤트 종류 8 · 9: 한 상태가 한 줄 (수신기가 단계 · 길이 · 글을 고쳐 씀 — test_zero.py). 글 머리의 종류 이름은 뗌 (표 첫 칸에 있음) */
  const ev8 = { rx_ms: T, kind: 8, kind_name: "두 차압 센서 어긋남", event_seq: 13, start_unix: 1797400000, end_unix: 1797409000, dur_s: 9000, std_l: null, act_l: null, via: "lte", lte_ms: T, lora_ms: null, thr: null, repeats: 3, seen_ms: T,
    text: "두 차압 센서 어긋남 · 풀림 2.5시간 · HSC 12.00 Pa · SDP810 11.80 Pa · 유량에 쓰는 센서: 두 센서 평균", sens: { dp_hsc_pa: 12, dp_sdp_pa: 11.8, phase: 2, phase_name: "풀림", used: 0, used_name: "두 센서 평균" }, zero: null, cal: null };
  assert.strictEqual(X.fxEvLine(ev8), "풀림 2.5시간 · HSC 12.00 Pa · SDP810 11.80 Pa · 유량에 쓰는 센서: 두 센서 평균");
  assert.strictEqual(X.fxEvLine(Object.assign({}, ev8, { text: null })), "풀림 2.5시간 · HSC 12.00 Pa · SDP810 11.80 Pa · 쓰는 센서 두 센서 평균");   /* 글이 없으면 페이지가 만듦 — 길이도 */
  const ev8on = Object.assign({}, ev8, { dur_s: 3600, end_unix: 1797403600, repeats: 1, text: null, sens: { dp_hsc_pa: 40, dp_sdp_pa: 30, phase: 1, phase_name: "이어지는 중", used: 3, used_name: "둘 중 작은 쪽" } });
  assert.strictEqual(X.fxEvLine(ev8on), "이어지는 중 60.0분 · HSC 40.00 Pa · SDP810 30.00 Pa · 쓰는 센서 둘 중 작은 쪽");
  const ev9 = { kind: 9, kind_name: "차압 센서 둘 다 나쁨", event_seq: 14, start_unix: 1797400000, dur_s: 0, text: null, sens: { dp_hsc_pa: null, dp_sdp_pa: null, phase: 0, phase_name: "선 때", why: 5, why_names: ["HSC 못 읽음", "SDP810 못 읽음 · 없음"] } };
  assert.strictEqual(X.fxEvLine(ev9), "선 때 · HSC 없음 · SDP810 없음 · 까닭 HSC 못 읽음 + SDP810 못 읽음 · 없음");
  assert.deepStrictEqual([X.fxEvTone(ev8), X.fxEvTone(ev8on), X.fxEvTone(ev9), X.fxEvTone(Object.assign({}, ev9, { sens: { phase: 2 } })), X.fxEvTone({ kind: 8 })], ["", "warn", "bad", "", "warn"]);   /* 풀린 줄은 색 없음 */
  /* 종류 10 · 11: 수신기 글이 이김 · '영점 잡음 …' 은 종류 이름('영점')으로 시작해도 안 잘림 */
  const ev10 = { kind: 10, kind_name: "영점", event_seq: 20, start_unix: 1797400000, dur_s: 0, text: "영점 잡음 · 켤 때 · SDP810 기준 · 없음 → 3.55 Pa · 잰 값 3.55 Pa · SDP810 -0.20 Pa · 흔들림 0.4 Pa", zero: { old_pa: null, new_pa: 3.55, method: 3, result: 0, ok: true, by: 1 } };
  assert.strictEqual(X.fxEvLine(ev10), ev10.text);
  assert.deepStrictEqual([X.fxEvTone(ev10), X.fxEvTone({ kind: 10, zero: { ok: false, result: 2 } }), X.fxEvTone({ kind: 11 }), X.fxEvTone({ kind: 1 })], ["", "warn", "", ""]);
  assert.strictEqual(X.fxEvLine({ kind: 11, kind_name: "교정값 바뀜", text: "교정값 바뀜 · LTE 명령 · 바뀐 칸 c_re_a", cal: {} }), "LTE 명령 · 바뀐 칸 c_re_a");
  assert.deepStrictEqual([X.fxEvLine({ kind: 1, kind_name: "조리", text: "글" }), X.fxEvLine({ kind: 7 }), X.fxEvLine({ kind: 15, kind_name: "모름" }), X.fxEvLine({ kind: 15, kind_name: "모름", text: "새 종류의 글" }), X.fxEvLine(null)], [null, null, null, "새 종류의 글", null]);
  for (const k of [8, 9, 10, 11, 12, 13, 14]) { const t = X.fxEvLine({ kind: k, kind_name: "모름", text: null, sens: null, zero: null, cal: null }); assert(typeof t === "string" && !hasBad(t), k + ": " + t); assert(typeof X.FX_EVK[k] === "string"); }
}

/* ⑳ 둘째 묶음 — 이벤트 종류 12 · 13 · 14 (proto_B 의 시험 벡터를 푼 꼴 = tools/report_decode.py EVENT_VECTORS) · 기기 칸 fw · boot · lte_sum */
{
  const hasBad = (t) => /undefined|null|NaN|\[object/.test(t), ev = (kind, name, key, d, extra) => Object.assign({ rx_ms: T, kind, kind_name: name, event_seq: 510, start_unix: 0x692D4F80, end_unix: 0x692D4F80, dur_s: 0, std_l: null, act_l: null, text: null, sens: null, zero: null, cal: null, [key]: d }, extra);
  /* 12 시계 맞춤 */
  const c1 = { old_unix: 946685100, new_unix: 0x692D4F80, step_s: 0x692D4F80 - 946685100, unsynced_before: true, via: 2, via_name: "LTE" }, c2 = { old_unix: 0x692D4FA5, new_unix: 0x692D4F80, step_s: -37, unsynced_before: false, via: 1, via_name: "LoRa" };
  assert.strictEqual(X.fxEvText(ev(12, "시계 맞춤", "clock", c1)), "안 맞춘 시계를 맞춤 (전원이 나갔다 온 뒤 처음) · LTE 시각으로");
  assert.strictEqual(X.fxEvText(ev(12, "시계 맞춤", "clock", c2)), "시계를 37초 뒤로 고침 · LoRa 시각으로");
  assert.strictEqual(X.fxClockTxt({ old_unix: 1000, new_unix: 1200, via: 2 }), "시계를 3.3분 앞으로 고침 · LTE 시각으로");               /* JS 코덱: 이름 글 · step_s 없이 */
  assert.deepStrictEqual([X.fxClockTxt({}), X.fxClockTxt(null), X.fxClockTxt({ step_s: 5, via_name: "모름" })], ["시계를 고침", "시계를 고침", "시계를 5초 앞으로 고침"]);
  assert.strictEqual(X.fxEvLine(ev(12, "시계 맞춤", "clock", c2, { text: "시계 맞춤 · 37 s 뒤로 · LoRa" })), "37 s 뒤로 · LoRa");            /* 수신기 글이 있으면 그것 (종류 이름은 뗌) */
  assert.strictEqual(X.fxEvLine(ev(12, "모름", "clock", c2)), "시계를 37초 뒤로 고침 · LoRa 시각으로");                                  /* 옛 수신기: 이름 '모름' · 글 없음 */
  /* 수신기 글 (lora_rx.py _text_clock · _text_boot · _text_lte): 머리의 종류 이름은 표 첫 칸에 있어 뗌 — 'LTE 요약 · …' 의 종류 이름은 'LTE 연결 요약' */
  assert.strictEqual(X.fxEvLine({ kind: 12, kind_name: "시계 맞춤", text: "시계 맞춤 · 안 맞춘 시계였음(켜진 지 5분) · LTE" }), "안 맞춘 시계였음(켜진 지 5분) · LTE");
  assert.strictEqual(X.fxEvLine({ kind: 13, kind_name: "켜짐", text: "켜짐 · 워치독 · 이어진 이상 재시작 2번 · LTE 표식 남음(실패로 셈 · 이어서 1번) · 판 6941F2A0" }), "워치독 · 이어진 이상 재시작 2번 · LTE 표식 남음(실패로 셈 · 이어서 1번) · 판 6941F2A0");
  assert.strictEqual(X.fxEvLine({ kind: 13, kind_name: "켜짐", text: "켜져 있음(주기) · 켠 까닭 오류(HardFault) · 주소 0x0800C1A4 · 링 못 씀 · 판 6941F2A0" }), "켜져 있음(주기) · 켠 까닭 오류(HardFault) · 주소 0x0800C1A4 · 링 못 씀 · 판 6941F2A0");
  assert.strictEqual(X.fxEvLine({ kind: 14, kind_name: "LTE 연결 요약", text: "LTE 요약 · 실패 5번 · 마지막 연결 끊김(오류 3) · 신호 17 · 간격 6시간 · 켜 둔 19분" }), "실패 5번 · 마지막 연결 끊김(오류 3) · 신호 17 · 간격 6시간 · 켜 둔 19분");
  assert.strictEqual(X.fxEvLine({ kind: 14, kind_name: "LTE 연결 요약", text: "LTE 요약(주기) · 실패 없음 · 신호 모름 · 켜 둔 48분" }), "LTE 요약(주기) · 실패 없음 · 신호 모름 · 켜 둔 48분");
  /* 수신기의 fw = {ver: "6941F2A0"(16진 8글자 글), since_ms, prev: 글 | null} · boot 의 판 번호 칸은 fw_version (수) */
  assert.deepStrictEqual([X.fxFwTxt("6941F2A0"), X.fxFwTxt(0x6941F2A0), X.fxFwTxt(null), X.fxFwTxt(undefined), X.fxFwTxt("")], ["6941F2A0", "6941F2A0", "", "", ""]);
  /* 13 켜짐 */
  const b1 = { reason: 2, reason_name: "워치독", boot_cause: 2, boot_cause_name: "워치독", periodic: false, fault_code: 0, abnormal_streak: 2, lte_mark: true, lte_mark_counted: true, ring_dead: false, ota_trial: false, lte_mark_run: 1, fault_pc: 0, fw_version: 0x6941F2A0 };
  const b2 = { reason: 6, reason_name: "주기", boot_cause: 3, boot_cause_name: "오류", periodic: true, fault_code: 2, abnormal_streak: 1, lte_mark: false, lte_mark_counted: false, ring_dead: true, ota_trial: false, lte_mark_run: 0, fault_pc: 0x0800C1A4, fw_version: 0x6941F2A0 };
  const b3 = { reason: 0, reason_name: "전원", boot_cause: 0, boot_cause_name: "전원", periodic: false, fault_code: 0, abnormal_streak: 0, lte_mark: false, lte_mark_counted: false, ring_dead: false, ota_trial: false, lte_mark_run: 0, fault_pc: 0, fw_version: 0x6941F2A0 };
  assert.strictEqual(X.fxEvText(ev(13, "켜짐", "boot", b1)), "켠 까닭 워치독 · 이상 재시작 2번 이어짐 · LTE 켜는 중 꺼졌다 켜짐 (실패로 셈) · 판 6941F2A0");
  assert.strictEqual(X.fxEvText(ev(13, "켜짐", "boot", b2)), "주기 알림 (24시간마다) · 켠 까닭 오류 · 오류 코드 2 HardFault · 주소 0x0800C1A4 · 외부 플래시 못 씀 · 판 6941F2A0");
  assert.strictEqual(X.fxEvText(ev(13, "켜짐", "boot", b3)), "켠 까닭 전원 · 판 6941F2A0");
  assert.strictEqual(X.fxEvText(ev(13, "켜짐", "boot", { reason: 4, boot_cause: 4, fault_code: 0, abnormal_streak: 0, lte_mark: true, lte_mark_counted: false, ota_trial: true, lte_mark_run: 0, fault_pc: 0, fw_version: 0x6941F2A0 })),
    "켠 까닭 소프트웨어 · LTE 표식 남음 (안 셈) · 원격 갱신 시험 중 · 판 6941F2A0");                                                    /* 이름 글 없이 번호만 (JS 코덱) · 원격 갱신 뒤 첫 켜짐 */
  /* 경고 판정: 워치독 · 오류로 켜짐 / 실패로 센 LTE 표식 / 외부 플래시 못 씀. 리셋 핀 · 소프트웨어 · 전원은 아님 */
  const bad = (b) => X.fxBootInfo(b).bad;
  assert.deepStrictEqual([b1, b2, b3].map(bad), [true, true, false]);
  assert.deepStrictEqual([{ reason: 2 }, { reason: 3 }, { reason: 0 }, { reason: 1 }, { reason: 4 }, { reason: 5 }, { reason_name: "워치독" }, { reason_name: "오류" }, { reason_name: "리셋 핀" }].map(bad), [true, true, false, false, false, false, true, true, false]);
  assert.deepStrictEqual([{ reason: 6, boot_cause: 2 }, { reason: 6, boot_cause: 0 }, { reason_name: "주기", periodic: true, boot_cause_name: "오류" }, { reason_name: "주기", boot_cause_name: "전원" }].map(bad), [true, false, true, false]);   /* 주기 기록: 그 켜짐의 까닭으로 */
  assert.deepStrictEqual([{ reason: 0, lte_mark: true, lte_mark_counted: true }, { reason: 4, lte_mark: true, lte_mark_counted: false }, { reason: 0, lte_mark: true }, { reason: 0, ring_dead: true }, {}, null].map(bad), [true, false, true, true, false, false]);
  assert.deepStrictEqual([X.fxBootInfo(b2).per, X.fxBootInfo(b2).why, X.fxBootInfo(b1).per, X.fxBootInfo({}).why, X.fxBootInfo({ reason_name: "주기", boot_cause_name: "모름" }).why], [true, "오류", false, "모름", "모름"]);
  assert.deepStrictEqual([X.fxEvTone(ev(13, "켜짐", "boot", b1)), X.fxEvTone(ev(13, "켜짐", "boot", b3)), X.fxEvTone({ kind: 13 }), X.fxEvTone(ev(12, "시계 맞춤", "clock", c1))], ["warn", "", "", ""]);
  /* 판 번호 글 */
  assert.deepStrictEqual([X.fxFwTxt(0x6941F2A0), X.fxFwTxt(0x1234), X.fxFwTxt("6941F2A0"), X.fxFwTxt(null), X.fxFwTxt(undefined), X.fxFwTxt(-1), X.fxFwTxt({})], ["6941F2A0", "00001234", "6941F2A0", "", "", "", ""]);
  assert.strictEqual(X.fxEvText(ev(13, "켜짐", "boot", { reason: 0, fw_ver: "6941F2A0" })), "켠 까닭 전원 · 판 6941F2A0");
  /* 14 LTE 연결 요약 */
  const l1 = { fails: 5, streak: 5, backoff_step: 3, backoff_h: 6, periodic: false, backoff_on: true, udp: true, last_code: 0, last_code_name: "망 등록됨", last_data: 9, last_data_name: "연결 끊김", last_err: 3, csq: 17, dbm: -79, on_s: 1140 };
  const l2 = { fails: 0, streak: 0, backoff_step: 0, backoff_h: 1, periodic: true, backoff_on: false, udp: true, last_code: null, last_code_name: null, last_data: null, last_data_name: null, last_err: null, csq: 99, dbm: null, on_s: 2880 };
  const l3 = { fails: 1, streak: 2, backoff_step: 1, backoff_h: 2, periodic: false, backoff_on: true, udp: false, last_code: 0xF0, last_code_name: "LTE 중 재시작(표식)", last_data: 0, last_data_name: "전원", last_err: 0, csq: 22, dbm: -69, on_s: 95 };
  assert.strictEqual(X.fxEvText(ev(14, "LTE 연결 요약", "lte", l1)), "실패 5번 (이어서 5번) · 마지막 까닭 연결 끊김 (오류 3) · 신호 −79 dBm · 묶음 간격 6시간 · 켜 둔 19.0분");
  assert.strictEqual(X.fxEvText(ev(14, "LTE 연결 요약", "lte", l2)), "주기 알림 · 실패 없음 · 신호 모름 · 묶음 간격 1시간 · 켜 둔 48.0분");
  assert.strictEqual(X.fxEvText(ev(14, "LTE 연결 요약", "lte", l3)), "실패 1번 (이어서 2번) · 마지막 까닭 LTE 중 재시작(표식) · 전원 · 신호 −69 dBm · 묶음 간격 2시간 · 켜 둔 95초");
  assert.deepStrictEqual([l1, l2, l3].map((l) => X.fxLteSum(l).show), [true, false, true]);
  assert.deepStrictEqual([X.fxEvTone(ev(14, "LTE 연결 요약", "lte", l1)), X.fxEvTone(ev(14, "LTE 연결 요약", "lte", l2)), X.fxEvTone({ kind: 14 })], ["warn", "", ""]);
  /* 기기 칸 lte_sum (이름 글 · 번호가 일부만): 실패가 없어도 간격을 늘린 중이면 보임 · 신호는 CSQ 로 · 이름이 없으면 번호로 */
  assert.deepStrictEqual(X.fxLteSum({ fails: 0, streak: 0, backoff_step: 2, backoff_h: 4, last_code_name: null, csq: 17, on_s: 300, start_unix: 1797400000, rx_ms: T, text: "…" }), { show: true, fails: 0, text: "실패 없음 · 신호 −79 dBm · 묶음 간격 4시간 · 켜 둔 5.0분" });
  assert.strictEqual(X.fxLteSum({ fails: 3, backoff_step: 2, last_code: 5, csq: 99 }).text, "실패 3번 · 마지막 까닭 망 등록 안 됨 · 신호 모름 · 묶음 간격 4시간");
  assert.strictEqual(X.fxLteSum({ fails: 2, last_code_name: "AT 대답 없음" }).text, "실패 2번 · 마지막 까닭 AT 대답 없음");
  assert.deepStrictEqual([X.fxLteSum(null), X.fxLteSum({}), X.fxLteSum({ fails: "3", backoff_step: null })].map((x) => [x.show, x.text]), [[false, "실패 없음"], [false, "실패 없음"], [false, "실패 없음"]]);
  for (const d of [l1, l2, l3, b1, b2, b3, c1, c2, {}]) for (const k of [12, 13, 14]) assert(!hasBad(X.fxEvText({ kind: k, clock: d, boot: d, lte: d })), k + " " + JSON.stringify(d));
  assert.deepStrictEqual([X.fxSecs(0), X.fxSecs(119), X.fxSecs(-37), X.fxSecs(3600), X.fxSecs(9000), X.fxSecs(200000)], ["0초", "119초", "37초", "60.0분", "2.5시간", "2.3일"]);
  /* 화면이 이 글들을 씀: 이벤트 표 · 계량기 칸의 켜짐 줄 · LTE 칸의 요약 줄 · 공유 문서 · 받아 오기 */
  assert(src.includes("const xt = fxEvLine(r), tone = xt === null ? \"\" : fxEvTone(r);"));
  assert(src.includes('<p class="thr-msg num" id="lo-boot" hidden></p>') && src.includes('<p class="thr-msg num warn" id="lte-sum" hidden></p>'));
  assert(src.includes('el.className = "thr-msg num" + (bad ? " warn" : "")') && src.includes("if (sm && sm.show) {"));
  for (const k of ["fw", "boot", "lte_sum", "expect_gap_s", "contact", "contact_st", "zero_file_blocked"]) { assert(src.includes(k + ": v." + k + " || null"), "공유 문서에 " + k); }
  assert(src.includes('"zero_last", "fw", "boot", "lte_sum", "contact_st"])') && src.includes('for (const k of ["cal_file_blocked", "zero_file_blocked"])') && src.includes('if ("expect_gap_s" in d)') && src.includes('if ("contact" in d)'));
}

/* ⑱ 타이머 합: 시작할 때의 보드 방식으로 줄마다 Σ보드를 쌓음. 도중에 유량에 쓸 센서가 바뀌면 섞임 · 센서 상태가 나빴으면 적어 둠 */
const env2 = { state: { dev: { cal: cal2(), min: mins } }, tm: { src: "live", a: { t: fastRows[3].rx_ms } }, sdp: { a: 0.9, b: -100, re_min: 1500 } };   /* 페이지에 둔 옛 식은 안 씀 (보드가 알린 식이 이김) */
const tmFx2 = mkTm(env2);
tmFx2(fastRows.slice(0, 20), Infinity); tmFx2(fastRows.slice(10), fastRows[30].rx_ms);
const cf2 = env2.tm.fx.cfg;
assert.deepStrictEqual([cf2.mode, cf2.sdpFrom, cf2.sdpFit, cf2.known, env2.tm.fx.mixed, env2.tm.fx.n, env2.tm.fx.nf, env2.tm.fx.sens], [{ two: true, src: 0 }, "board", false, true, false, 28, 0, undefined]);
near(cf2.s.a, 0.93671, 1e-6, "보드가 알린 SDP810 식");
const whole2 = FX.fxNew(); for (const r of fastRows.slice(3, 31)) FX.fxAdd(whole2, r, FX.fxPatm(mins, r.rx_ms), cf2.h, cf2.s, cf2.g, AVG);
for (const k of ["n", "ns", "qh", "qs", "qb", "nf"]) near(env2.tm.fx[k], whole2[k], 1e-9 * Math.max(1, Math.abs(whole2[k])), "합 " + k);
near(env2.tm.fx.qb, (env2.tm.fx.qh + env2.tm.fx.qs) / 2, 1e-12, "Σ보드 = 두 합의 평균");
/* 영점 · 문턱 · 영점 방식만 바뀐 보고는 섞임이 아님 (유량 식은 그대로) */
env2.state.dev.cal = cal2({ zero_pa: -0.61, zero_src: 4, zero_mode: 13, q_start_m3h: 0 }); tmFx2([], Infinity);
assert.strictEqual(env2.tm.fx.mixed, false);
/* 센서 상태: 어긋남 → 적어 둠, 풀려도 남음, 둘 다 나쁨이 더 셈 */
env2.state.dev.sens = { state: "mismatch" }; tmFx2([], Infinity); assert.strictEqual(env2.tm.fx.sens, "mismatch");
env2.state.dev.sens = { state: "ok" }; tmFx2([], Infinity); assert.strictEqual(env2.tm.fx.sens, "mismatch");
env2.state.dev.sens = { state: "both_bad" }; tmFx2([], Infinity); env2.state.dev.sens = { state: "mismatch" }; tmFx2([], Infinity); assert.strictEqual(env2.tm.fx.sens, "both_bad");
assert.strictEqual(env2.tm.fx.mixed, false);
/* 유량에 쓸 센서가 바뀜 → 섞임 */
env2.state.dev.cal = cal2({ flow_src: 2 }); tmFx2([], Infinity);
assert.strictEqual(env2.tm.fx.mixed, true);
/* 옛 펌웨어 보고에서 HSC 만 쓰는 두 센서 펌웨어로 (flow_src 1): 쓰는 센서는 같아 섞임이 아님. 평균(0)으로 바뀌면 섞임 */
const env3 = { state: { dev: { cal: cal2({ format: 1, flow_src: null, sdp_c_re_a: null, sdp_c_re_b: null, sdp_c_re_min: null }), min: mins } }, tm: { src: "live", a: { t: fastRows[3].rx_ms } }, sdp: Object.assign({}, SDP) };
const tmFx3 = mkTm(env3); tmFx3(fastRows.slice(0, 10), Infinity);
assert.deepStrictEqual([env3.tm.fx.cfg.mode, env3.tm.fx.cfg.sdpFrom, env3.tm.fx.qb === env3.tm.fx.qh], [{ two: false, src: 1 }, "bench", true]);
env3.state.dev.cal = cal2({ flow_src: 1 }); tmFx3([], Infinity); assert.strictEqual(env3.tm.fx.mixed, false);
env3.state.dev.cal = cal2({ flow_src: 0 }); tmFx3([], Infinity); assert.strictEqual(env3.tm.fx.mixed, true);
/* 12/17 낮에 시작한 시험 (cfg 에 방식이 없음): HSC 만으로 이어 감 */
const env4 = { state: { dev: { cal: null, min: mins } }, tm: { src: "live", a: { t: fastRows[3].rx_ms }, fx: Object.assign({ n: 0, ns: 0, qh: 0, qs: 0, qha: 0, qsa: 0, ch: 0, rh: 0, cs: 0, rs: 0, dph: 0, dps: 0 }, { lastT: 0, lastK: [], mixed: false, cfg: { h: HSC, s: Object.assign({}, SDP), g: BIO, known: false, sdpFit: false } }) }, sdp: Object.assign({}, SDP) };
mkTm(env4)(fastRows.slice(0, 12), Infinity);
assert.deepStrictEqual([env4.tm.fx.mixed, env4.tm.fx.qb === env4.tm.fx.qh, env4.tm.fx.nf], [false, true, 0]);

/* 교정 점: 센서별 적산 · 평균 Re · C 는 센서별 유량에서 (보드가 어느 센서로 셌든 같은 점), 그 시험 때의 flow_src 를 적어 둠. 가스 규칙은 그대로 */
const calPointSrc = cut("  function calPoint() {", "  function calPut(part)");
const gasOf = (g) => ({ molar_gmol: Number(g.molar_gmol.toFixed(4)), visc_upas: Number(g.visc_upas.toFixed(4)), visc_s_k: Number(g.visc_s_k.toFixed(3)) });
const mkPoint = (tm) => new Function("tm", "gasOf", fxSrc + calPointSrc + "\nreturn calPoint();")(tm, gasOf);
const ptRows = []; for (let i = 0; i < 150; i++) ptRows.push(frow(i, 250 + (i % 9), 238 + (i % 7)));
const tmOf = (md, boardL, extra) => { const fx = Object.assign(FX.fxNew(), { lastT: 0, lastK: [], mixed: false, cfg: { h: HSC, s: Object.assign({}, SDP), g: BIO, known: true, sdpFit: false, sdpFrom: "board", mode: md } });
  for (const r of ptRows) FX.fxAdd(fx, r, 102000, HSC, SDP, BIO, md);
  return Object.assign({ startT: T, done: true, meterL: 30, reboots: 0, src: "live", a: { t: T, m3: 1 }, b: { t: T + 300000, m3: 1 + boardL / 1000 }, fx, miss: 0 }, extra); };
const qP = ptRows.reduce((o, r) => { o.h += FX.fxFlow(r.dp_pa, 1100, 26, 102000, HSC, BIO).q; o.s += FX.fxFlow(r.sdp810_pa, 1100, 26, 102000, SDP, BIO).q; return o; }, { h: 0, s: 0 });
/* 같은 흐름을 세 방식의 보드가 셈: 보드 적산은 방식마다 다름 (HSC 31 L 일 때 평균 · SDP810 판은 그 비만큼) → 점의 센서별 값은 같아야 함 */
const pH = mkPoint(tmOf(ONLYH, 31)), pA = mkPoint(tmOf(AVG, 31 * (qP.h + qP.s) / 2 / qP.h)), pS = mkPoint(tmOf(ONLYS, 31 * qP.s / qP.h)), pO = mkPoint(tmOf(undefined, 31));
assert.deepStrictEqual([pH.flow_src, pA.flow_src, pS.flow_src, pO.flow_src], [1, 0, 2, 1]);
assert.strictEqual(pH.hsc.l, 31); near(pH.sdp.l, 31 * qP.s / qP.h, 6e-4, "SDP810 적산 (HSC 판)");
for (const p of [pA, pS, pO]) { near(p.hsc.l, pH.hsc.l, 1.1e-3, "점의 HSC 적산"); near(p.sdp.l, pH.sdp.l, 1.1e-3, "점의 SDP810 적산"); assert.deepStrictEqual([p.hsc.re, p.hsc.cu, p.sdp.re, p.sdp.cu], [pH.hsc.re, pH.hsc.cu, pH.sdp.re, pH.sdp.cu]); assert.deepStrictEqual(p.gas, pH.gas); }
/* flow_src 가 다른 점들을 섞어 맞춰도 됨 (가스가 같으면 쓰는 점) · 다른 가스의 점은 전처럼 빠짐 */
assert.deepStrictEqual([pH, pA, pS].map((p) => FX.fxUsable(p, GASB)), [true, true, true]);
assert.strictEqual(FX.fxUsable(Object.assign({}, pA, { gas: Object.assign({}, GASA) }), GASB), false);
near(FX.fxTrueC(pA, "hsc"), FX.fxTrueC(pH, "hsc"), 1e-4, "참 C 는 방식과 무관");
/* 센서 상태가 나빴던 시험: 평균 판은 점으로 못 씀, 센서를 고정한 판의 어긋남은 됨, 둘 다 나쁨은 늘 못 씀 · 섞인 시험 · 재시작 · 계량기 값 없음은 전처럼 못 씀 */
const withSens = (md, s2) => { const t2 = tmOf(md, 31); t2.fx.sens = s2; return mkPoint(t2); };
assert.deepStrictEqual([withSens(AVG, "mismatch"), withSens(AVG, "both_bad"), withSens(ONLYH, "both_bad"), withSens(ONLYS, "both_bad")], [null, null, null, null]);
assert.strictEqual(withSens(ONLYH, "mismatch").flow_src, 1); assert.strictEqual(withSens(ONLYS, "mismatch").flow_src, 2);
assert.deepStrictEqual([mkPoint(tmOf(AVG, 31, { meterL: null })), mkPoint(tmOf(AVG, 31, { reboots: 1 })), mkPoint(tmOf(AVG, 31, { src: "min" })), mkPoint(null)], [null, null, null, null]);
{ const t2 = tmOf(AVG, 31); t2.fx.mixed = true; assert.strictEqual(mkPoint(t2), null); }
console.log("모두 통과 (두 센서 평균 · 센서 적산 · CSV 두 벌 · 교정 이력 글 · set_cal 인자 · 서버 꼴(null · 나눈 명령 · 이력 14종 · 종류 8–14) · 교정 점)");

/* ── 판 3개 · 탭 · 로그 탭 (12/18): PCB3_3 2호 탭이 생김 · 브레드보드 탭을 뺌 · 로그 탭(계량기 서버 get_logs) ──
 * ㉑ 판 설정: 탭 3개 · 기기 하나는 탭 하나에만 (번호 DevEUI 가 먼저 · 이름은 예비 — boardOwns) · 타이머 CSV 에 판 한 줄 · 1호 · 2호는 공유 문서 · 저장 이름이 안 겹침 · 둘 다 LTE 전용 · 셀 1호 3,100 · 2호 5,100 mAh (PCB3_2 는 cap 없음 → 5,100)
 * ㉒ 탭: pcb3_2 · pcb3_3 · pcb3_3_2 · logs · todo (bb 없음) · 탭마다 pane-<key> 가 틀에 하나 · 로그 탭도 '할 일' 탭처럼 같이 쓰는 칸을 숨김
 * ㉓ logsTerms · logsMarks: 빈 글 · 여러 낱말 · 대소문자 · 겹침 · 맞닿음 합치기 · 한글 · 없는 낱말
 * ㉔ logsApp (가짜 화면 + 가짜 mcp): 처음 열 때 {} 한 번 + 조건 한 번 · 고르면 첫 쪽으로 · 다음 · 앞 · 처음 · Enter 로 찾기 · 오류는 한 줄로 · mcp 없음 · 기기 목록 · 칸은 textContent 로
 *    · 읽는 중에 조건을 바꾸면 새 요청이 이김 (앞 대답은 버림) · '앞'은 지나온 쪽 그대로 · 날짜 목록은 대답마다 새로
 * ㉕ 원본 내려받기: logsFile (CSV 따옴표 · 줄 그대로) · logsFileName · save() — 여러 쪽 이어 받기 · 칸 합치기 · 0줄 · 너무 많음 · 저장 취소 · 저장 못 하는 화면 · 보통 찾기는 full 을 안 보냄 */
const mkBoardFns = () => new Function(cut("  const BOARDS = [", "  const VIEWER_CODES") + "\nreturn { BOARDS, boardOwns };")();
const mkBoards = () => mkBoardFns().BOARDS;

/* ㉑ 판 설정 */
{
  const { BOARDS: bs, boardOwns } = mkBoardFns(), by = (k) => bs.find((b) => b.key === k), p32 = by("pcb3_2"), p1 = by("pcb3_3"), p2 = by("pcb3_3_2");
  assert.deepStrictEqual(bs.map((b) => [b.key, b.label]), [["pcb3_2", "PCB3_2"], ["pcb3_3", "PCB3_3 1호"], ["pcb3_3_2", "PCB3_3 2호"]]);
  /* 기기 → 그 기기가 나타나는 탭. 탭마다 takeDevices 가 boardOwns(cfg, 번호, 이름) 으로 고름 (12/18 검수): 번호(DevEUI)가 먼저 · 이름 규칙은 번호가 어느 탭에도 안 적힌 기기에만.
     두 탭에 걸리면 같은 기기가 두 탭에 보이고 교정 · 영점 명령이 엉뚱한 보드로 갈 수 있음 */
  assert(src.includes("if (!d || !boardOwns(cfg, eui, d.name)) continue;"));
  assert.deepStrictEqual(bs.map((b) => b.eui), ["8992a03278a79d8b", "5f6d85a430cfc92a", "8d8c4436300e3ae7"]);
  for (const b of bs) { assert(/^[0-9a-f]{16}$/.test(b.eui), b.key); assert.strictEqual(b.match.flags, "i", b.key); }
  const tabsOf = (eui, name) => bs.filter((b) => boardOwns(b, eui, name)).map((b) => b.key);
  /* 아는 번호: 이름이 무엇이든 제 탭 하나에만 (2호 번호에 '…-02 (2호)' · 'x' → 2호 탭 · 1호 번호에 '…-02' → 1호 탭) */
  for (const b of bs) for (const name of ["gasmeter-pcb3-2-01", "gasmeter-pcb3-2", "gasmeter-pcb3-3", "gasmeter-pcb3-3-01", "gasmeter-pcb3-3-02", "gasmeter-pcb3-3-02 (2호)", "gasmeter-pcb3-3-03", "x", "", " ", null, undefined, 7]) {
    assert.deepStrictEqual(tabsOf(b.eui, name), [b.key], b.key + " · " + name);
    assert.deepStrictEqual(tabsOf(b.eui.toUpperCase(), name), [b.key], b.key + " (대문자 번호) · " + name);
    assert.deepStrictEqual(tabsOf(b.eui, name), [b.key], b.key + " · " + name + " (두 번째 물음)");   /* 정규식에 g · y 가 없어 물을 때마다 같음 */
  }
  assert.deepStrictEqual([tabsOf(p2.eui, "gasmeter-pcb3-3-02 (2호)"), tabsOf(p2.eui, "x"), tabsOf(p1.eui, "gasmeter-pcb3-3-02"), tabsOf(p32.eui, "gasmeter-pcb3-3-01")], [["pcb3_3_2"], ["pcb3_3_2"], ["pcb3_3"], ["pcb3_2"]]);
  /* 모르는 번호(어느 탭에도 안 적힘 · 없음 · 한 글자 모자람): 이름으로 — 끝이 맞아야 함 (…-03 · …-10 · 뒤에 글자가 붙은 이름은 어느 탭에도 안 나타남). 앞뒤 빈칸은 뗌 */
  for (const eui of ["70b3d57ed0061a2b", "", null, undefined, p2.eui.slice(0, 15), p1.eui + "0"]) for (const [name, key] of [
    ["gasmeter-pcb3-3", "pcb3_3"], ["gasmeter-pcb3-3-01", "pcb3_3"], ["gasmeter-pcb3-3-1", "pcb3_3"], ["gasmeter-pcb3-3-02", "pcb3_3_2"], ["gasmeter-pcb3-3-2", "pcb3_3_2"],
    ["gasmeter-pcb3-3-03", null], ["gasmeter-pcb3-3-10", null], ["gasmeter-pcb3-3-012", null], ["gasmeter-pcb3-3-02-lte", null], ["gasmeter-pcb3-3-02 (2호)", null], ["gasmeter-pcb3-3-01x", null],
    ["gasmeter-pcb3-3-02 ", "pcb3_3_2"], ["  gasmeter-pcb3-3-01\n", "pcb3_3"], ["\tgasmeter-pcb3-3 ", "pcb3_3"],
    ["gasmeter-pcb3-2-01", "pcb3_2"], ["gasmeter-pcb3-2", "pcb3_2"], ["gasmeter-pcb3-2-1", "pcb3_2"], ["gasmeter-pcb3-2-02", null], ["gasmeter-pcb3-2-03", null],
    ["GASMETER-PCB3-3-02", "pcb3_3_2"], ["gasmeter_pcb3_3_02", "pcb3_3_2"], ["GasMeter PCB3 3 01", "pcb3_3"], ["GASMETER_PCB3_2", "pcb3_2"],
    ["x", null], ["", null], [" ", null], [null, null], [undefined, null], ["gasmeter-nucleo", null], ["pcb3", null], ["gasmeter-pcb2-3-02", null]]) {
    assert.deepStrictEqual(tabsOf(eui, name), key ? [key] : [], JSON.stringify([eui, name]));
    assert.deepStrictEqual(tabsOf(eui, name), key ? [key] : [], JSON.stringify([eui, name]) + " (두 번째 물음)");
  }
  for (let n = 2; n <= 9; n++) assert.strictEqual(p1.match.test("gasmeter-pcb3-3-0" + n), false, "1호 이름 규칙이 -0" + n + " 을 받음");
  /* 공유 문서 넷(값 · 타이머 · 타이머 명령 · 교정)과 저장 이름: 판마다 따로 */
  const DOCS = ["shared", "timer", "cmd", "cal"];
  assert.deepStrictEqual(DOCS.map((k) => p32[k]), ["live/lora", "live/timer2", "live/timer2-cmd", "live/cal2"]);                                     /* 11/30 부터 쓰던 이름 그대로 */
  assert.deepStrictEqual(DOCS.map((k) => p1[k]), ["live/lora-pcb3_3", "live/timer2-pcb3_3", "live/timer2-cmd-pcb3_3", "live/cal2-pcb3_3"]);
  assert.deepStrictEqual(DOCS.map((k) => p2[k]), ["live/lora-pcb3_3-2", "live/timer2-pcb3_3-2", "live/timer2-cmd-pcb3_3-2", "live/cal2-pcb3_3-2"]);
  const paths = bs.flatMap((b) => DOCS.map((k) => b[k]));
  assert(paths.every((p) => /^live\/[a-z0-9_-]+$/.test(p)));
  assert.strictEqual(new Set(paths).size, 12);
  assert(!paths.includes("live/todo"));                                                           /* '할 일' 체크 문서와도 안 겹침 */
  for (const k of DOCS) assert.notStrictEqual(p1[k], p2[k], k);
  assert(src.includes("const SHARED_DOC = cfg.shared, TIMER_DOC = cfg.timer, CMD_DOC = cfg.cmd, CAL_DOC = cfg.cal;"));
  assert.deepStrictEqual(bs.map((b) => b.ls), ["meter", "meter.pcb3_3", "meter.pcb3_3_2"]);
  const sfx = [...new Set([...src.matchAll(/cfg\.ls \+ "([^"]+)"/g)].map((m) => m[1]))];           /* 페이지가 저장 이름 뒤에 붙이는 글 (.cap2 · .sel · .timer · .timer.min) */
  for (const s of [".cap2", ".sel", ".timer", ".timer.min"]) assert(sfx.includes(s), s);
  const keys = bs.flatMap((b) => sfx.map((s) => b.ls + s)).concat(["meter.tab"]);                 /* meter.tab = 마지막에 본 탭 */
  assert.strictEqual(new Set(keys).size, keys.length);
  /* 1호 · 2호: LTE 전용 · 같은 센서 구성 · 셀은 1호 3,100 mAh · 2호 5,100 mAh (12/18: 2호에 5,100 mAh 셀을 닮). PCB3_2 는 cap · lora 열쇠가 없음 → 5,100 mAh · LoRa 칸 그대로 */
  for (const b of [p1, p2]) assert.strictEqual(b.lora, false, b.key);
  assert.deepStrictEqual([p1.cap, p2.cap], [3100, 5100]);
  assert.strictEqual("cap" in p32, false); assert.strictEqual("lora" in p32, false);
  assert(src.includes("let capMah = cfg.cap || 5100, capBound = false;"));
  assert.deepStrictEqual(bs.map((b) => b.cap || 5100), [5100, 3100, 5100]);
  assert.deepStrictEqual([p2.always, p2.hide], [p1.always, p1.hide]);
  assert(/^PCB3_3 1호:/.test(p1.note) && /^PCB3_3 2호:/.test(p2.note) && !/ChirpStack|게이트웨이/.test(p2.note) && !/DS18B20 관 속 온도 ·/.test(p2.note));
  for (const b of [p1, p2]) assert(b.note.includes("DevEUI 끝 " + b.eui.slice(-4)), b.key);
  assert(src.includes('"이 판의 계량기 보고가 아직 없음 (기기 번호 끝 " + (cfg.eui ? cfg.eui.slice(-4) : "?") + ")"'));   /* 값이 없을 때의 안내 글 */
  /* 타이머 CSV (12/18): 판 정보를 주면 끝에 Device 한 줄 (쉼표 · 따옴표 · 줄바꿈은 빈칸으로) · 안 주면 전과 글자째 같음. 파일 이름 끝에 판 이름 (빈칸 → -) */
  for (const dev of [undefined, null, false, 0, ""]) assert.strictEqual(csvOf({ dev }), GOLD, String(dev));
  assert.strictEqual(csvOf({ dev: { label: "PCB3_3 2호", name: "gasmeter-pcb3-3-02", eui: "8d8c4436300e3ae7" } }), GOLD + "Device,PCB3_3 2호,gasmeter-pcb3-3-02,8d8c4436300e3ae7\r\n");
  assert.strictEqual(csvOf({ dev: { label: "A,B", name: ",n,1,,2", eui: "e" } }), GOLD + "Device,A B, n 1 2,e\r\n");                 /* 쉼표 · 따옴표 · 줄바꿈이 이어지면 빈칸 하나로 */
  assert.strictEqual(csvOf({ dev: { label: "줄\r\n바꿈", name: "a\nb\"c\",\r\n\"d", eui: "8d8c,44\n36" } }), GOLD + "Device,줄 바꿈,a b c d,8d8c 44 36\r\n");
  { const tail = csvOf({ dev: { label: "\"L\"", name: "\n", eui: "\r" } }).slice(GOLD.length); assert.strictEqual(tail, "Device, L , , \r\n"); }   /* 한 줄 · 네 칸을 안 깸 */
  assert.strictEqual(csvOf({ dev: {} }), GOLD + "Device,,,\r\n");
  assert.strictEqual(csvOf({ dev: { label: p1.label, name: null, eui: undefined } }), GOLD + "Device,PCB3_3 1호,,\r\n");
  assert.strictEqual(csvOf({ mode: AVG, sum: sumMd(AVG), dev: { label: p32.label, name: "gasmeter-pcb3-2-01", eui: p32.eui } }), csvOf({ mode: AVG, sum: sumMd(AVG) }) + "Device,PCB3_2,gasmeter-pcb3-2-01,8992a03278a79d8b\r\n");
  assert(src.includes('dev: { label: cfg.label, name: state.dev ? state.dev.name : "", eui: state.dev ? state.dev.eui : "" } });'));
  assert(src.includes('"계량기_" + a.slice(0, 10) + "_" + hm(a) + "-" + hm(b) + "_" + cfg.label.replace(/\\s+/g, "-") + ".csv"'));
  assert.deepStrictEqual(bs.map((b) => b.label.replace(/\s+/g, "-")), ["PCB3_2", "PCB3_3-1호", "PCB3_3-2호"]);
}

/* ㉒ 탭 */
{
  const bs = mkBoards();
  const tabs = new Function("BOARDS", cut("  const TABS = ", "  const apps = {};") + "\nreturn TABS;")(bs);
  assert.deepStrictEqual(tabs.map((t) => t.key), ["pcb3_2", "pcb3_3", "pcb3_3_2", "logs", "todo"]);
  assert.deepStrictEqual(tabs.map((t) => t.label), ["PCB3_2", "PCB3_3 1호", "PCB3_3 2호", "로그", "할 일"]);
  assert(!tabs.some((t) => t.key === "bb"));                                                      /* 브레드보드 탭은 뺌 */
  /* 탭마다 칸(pane-<key>)이 틀에 하나씩 · 처음엔 첫 탭만 보임. 탭이 없는 칸(pane-bb: 남겨 둔 조각)은 숨겨 둔 채여야 함 */
  const panes = [...src.matchAll(/<div class="pane[^"]*" id="pane-([a-z0-9_]+)" role="tabpanel"( hidden)?>/g)].map((m) => ({ key: m[1], hidden: !!m[2] }));
  assert.strictEqual(panes.length, [...src.matchAll(/ id="pane-/g)].length);
  for (const t of tabs) {
    const mine = panes.filter((p) => p.key === t.key);
    assert.strictEqual(mine.length, 1, "pane-" + t.key);
    assert.strictEqual(mine[0].hidden, t !== tabs[0], "pane-" + t.key + " hidden");
  }
  for (const p of panes) assert(tabs.some((t) => t.key === p.key) || p.hidden, "탭 없는 칸이 보임: pane-" + p.key);
  assert(src.includes('for (const b of BOARDS) { mount("tpl-meter", "pane-" + b.key, b.key + "-"); apps[b.key] = meterApp(b.key + "-", b); }'));
  assert(src.includes("const logs = logsApp(); apps.logs = logs;"));
  /* 뺀 탭을 가리키는 글이 주기 정리 표 · 바닥 글에 안 남음 · 탭이 5개라 좁은 화면에서 띠가 줄어들 수 있게 (min-width: 0) */
  { const i = src.indexOf('<section class="hist cadence" id="cadence"'), cad = src.slice(i, src.indexOf("</section>", i)), foot = src.match(/<p id="foot-line">.*?<\/p>/s)[0];
    assert(i > 0 && cad.length > 500 && !/브레드보드|NUCLEO|nucleo/.test(cad + foot));
    assert(/\n  \.top \{ min-width: 0;/.test(src) && /\n  \.tabs \{[^}]*min-width: 0;[^}]*overflow-x: auto;/.test(src)); }
  /* showTab — 틀의 TABS 그대로 */
  const els = {}, mk = (id) => (els[id] = { id, hidden: false, style: {}, dataset: {}, attrs: {}, textContent: "", setAttribute(k, v) { this.attrs[k] = v; } });
  for (const t of tabs) { mk("pane-" + t.key); mk("tab-" + t.key); }
  mk("pane-bb").hidden = true;
  for (const id of ["cadence", "lspec", "foot-path", "foot-line"]) mk(id);
  els["foot-path"].textContent = "LoRa 길"; els["foot-path"].dataset.lte = "LTE 길";
  const shows = [], store = {};
  const apps = { logs: { show() { shows.push("logs"); } }, pcb3_2: { show() { shows.push("pcb3_2"); } } };
  const showTab = new Function("$g", "BOARDS", "TABS", "apps", "localStorage", "let bbStarted = false, curTab = null;\n" + cut("  function showTab(key, keep) {", "  for (const t of TABS) {\n    const b = document.createElement") + "\nreturn showTab;")((id) => els[id] || null, bs, tabs, apps, { setItem(k, v) { store[k] = v; } });
  const seen = () => [els.cadence.style.display || "", els.lspec.style.display || "", els["foot-line"].style.display || "", els["foot-path"].textContent];
  const open = () => tabs.filter((t) => !els["pane-" + t.key].hidden).map((t) => t.key), picked = () => tabs.filter((t) => els["tab-" + t.key].attrs["aria-selected"] === "true").map((t) => t.key);
  showTab("pcb3_2"); const boardSeen = seen(); assert.deepStrictEqual(boardSeen, ["", "", "", "LoRa 길"]);
  showTab("todo"); const todoSeen = seen(); assert.deepStrictEqual(todoSeen, ["none", "none", "none", "LoRa 길"]);
  showTab("logs"); assert.deepStrictEqual(seen(), todoSeen);                                       /* 로그 탭: '할 일' 탭과 같은 칸을 숨김 */
  assert.deepStrictEqual([open(), picked(), els.cadence.hidden], [["logs"], ["logs"], false]);
  assert.deepStrictEqual(shows, ["pcb3_2", "logs"]);                                               /* 탭을 열면 그 탭의 show() — 로그는 이때 처음 읽음 */
  for (const k of ["pcb3_3", "pcb3_3_2"]) {                                                        /* LTE 전용 판 ↔ 로그: 바닥 글이 LTE 길로 남지 않음 */
    showTab(k); assert.deepStrictEqual([seen(), open(), picked()], [["", "none", "", "LTE 길"], [k], [k]]);
    showTab("logs"); assert.deepStrictEqual([seen(), open()], [todoSeen, ["logs"]]);
  }
  showTab("pcb3_2"); assert.deepStrictEqual([seen(), open()], [boardSeen, ["pcb3_2"]]);
  showTab("logs", true); assert.deepStrictEqual(store, { "meter.tab": "logs" });                   /* 탭을 눌러 열면 마지막 탭으로 적어 둠 */
  showTab("todo"); assert.deepStrictEqual(store, { "meter.tab": "logs" });
  showTab("bb"); assert.deepStrictEqual([open(), picked(), seen(), els["pane-bb"].hidden], [["pcb3_2"], ["pcb3_2"], boardSeen, true]);   /* 옛 주소(#bb) · 옛 저장값 'bb' → 첫 탭 */
  assert.strictEqual(shows.filter((k) => k === "logs").length, 4);
}

/* ㉓ 찾을 글 나누기 · 강조할 자리 */
const logsSrc = cut("  const LOG_TOOL = ", "  function todoApp() {");
{
  const { LOG_TOOL, logsTerms, logsMarks } = new Function(logsSrc + "\nreturn { LOG_TOOL, logsTerms, logsMarks };")();
  assert.strictEqual(LOG_TOOL, "get_logs");
  for (const q of ["", "   ", " \t\n ", null, undefined, 0, false]) assert.deepStrictEqual(logsTerms(q), [], JSON.stringify(q));
  assert.deepStrictEqual(logsTerms("BOOT"), ["boot"]);
  assert.deepStrictEqual(logsTerms("  BOOT   시계\t맞춤\n6B23CC0B "), ["boot", "시계", "맞춤", "6b23cc0b"]);   /* 서버(get_logs)와 같게: 빈칸으로 나눔 · 소문자로 */
  assert.deepStrictEqual(logsTerms("시계\u3000맞춤"), ["시계", "맞춤"]);                               /* 한글 자판의 넓은 빈칸 */
  assert.deepStrictEqual(logsTerms(12), ["12"]);
  const M = (text, q) => logsMarks(text, logsTerms(q));
  /* 빈 찾을 글 · 빈 글 */
  assert.deepStrictEqual(M("BOOT ok", ""), []);
  assert.deepStrictEqual(logsMarks("BOOT ok", []), []);
  assert.deepStrictEqual(M("", "boot"), []);
  assert.deepStrictEqual(logsMarks("abc", [""]), []);                                               /* 빈 낱말이 섞여도 끝없이 돌지 않음 */
  /* 여러 번 · 여러 낱말 · 대소문자 */
  assert.deepStrictEqual(M("BOOT ok boot", "boot"), [[0, 4], [8, 12]]);
  assert.deepStrictEqual(M("Boot BOOT bOOt", "BoOt"), [[0, 4], [5, 9], [10, 14]]);
  assert.deepStrictEqual(M("seq 12 BOOT TIME_UNSYNCED", "time boot"), [[7, 11], [12, 16]]);         /* 낱말 차례와 상관없이 자리 순 · 한 칸 떨어진 것은 안 합침 */
  assert.deepStrictEqual(M("6B23CC0B", "6b23"), [[0, 4]]);
  /* 겹침 · 맞닿음 · 품음 → 한 자리로 */
  assert.deepStrictEqual(M("abcde", "abc cde"), [[0, 5]]);
  assert.deepStrictEqual(M("abcd", "ab cd"), [[0, 4]]);
  assert.deepStrictEqual(M("abcd", "cd ab"), [[0, 4]]);
  assert.deepStrictEqual(M("abcdef", "cd abcdef"), [[0, 6]]);
  assert.deepStrictEqual(M("abcde", "ab abcde"), [[0, 5]]);                                         /* 시작이 같은 두 자리 */
  assert.deepStrictEqual(M("abcdefg", "abc cde efg"), [[0, 7]]);
  assert.deepStrictEqual(M("aaaa", "aa"), [[0, 4]]);                                                /* 같은 낱말이 맞닿아 거듭 */
  assert.deepStrictEqual(M("aaa", "aa"), [[0, 2]]);
  assert.deepStrictEqual(M("aaa", "a"), [[0, 3]]);
  assert.deepStrictEqual(M("ab--cd", "cd ab"), [[0, 2], [4, 6]]);
  assert.deepStrictEqual(M("xxabcxx abc", "abc b"), [[2, 5], [8, 11]]);
  assert.deepStrictEqual(M("boot boot", "boot boot BOOT"), M("boot boot", "boot"));                 /* 같은 낱말을 거듭 적어도 같음 */
  /* 한글 */
  assert.deepStrictEqual(M("시계 맞춤 12:00 시계", "시계"), [[0, 2], [12, 14]]);
  assert.deepStrictEqual(M("12/18 시계 맞춤 · stepped", "맞춤 STEPPED"), [[9, 11], [14, 21]]);
  assert.deepStrictEqual(M("시계맞춤", "시계 맞춤"), [[0, 4]]);
  assert.deepStrictEqual(M("켜짐 이력", "켜짐이력"), []);                                             /* 낱말 안의 빈칸은 안 건너뜀 */
  /* 소문자로 바꾸면 길이가 달라지는 드문 글자(İ): 자리가 한 칸씩 밀리므로 그 글은 강조를 안 함 (12/18 검수) */
  assert.deepStrictEqual(["İstanbul abc".length, "İstanbul abc".toLowerCase().length], [12, 13]);
  assert.deepStrictEqual([M("İstanbul abc", "abc"), M("İ", "i"), M("istanbul abc", "abc")], [[], [], [[9, 12]]]);
  /* 없는 낱말 */
  assert.deepStrictEqual(M("BOOT ok", "없는낱말"), []);
  assert.deepStrictEqual(M("BOOT ok", "boot 없는낱말"), [[0, 4]]);                                   /* 칸마다 따로 봄: 그 칸에 있는 낱말만 */
  /* 글이 아닌 값 · 받은 것을 안 바꿈 · 자리로 자른 글 = 찾은 낱말 */
  assert.deepStrictEqual(logsMarks(1234, ["23"]), [[1, 3]]);
  const terms = Object.freeze(["boot", "ot o"]);
  assert.deepStrictEqual(logsMarks("BOOT ok", terms), [[0, 6]]);
  for (const [text, q] of [["BOOT · TIME_UNSYNCED · RESENT", "time resent boot"], ["2026-12-18 10:02:11 시계 맞춤 stepped=37", "시계 37 2026-12"], ["aXbXcXd", "x"], ["<img src=x onerror=alert(1)>", "IMG onerror"]]) {
    const ms = M(text, q), ts = logsTerms(q);
    for (let i = 0; i < ms.length; i++) {
      const [a, b] = ms[i];
      assert(Number.isInteger(a) && Number.isInteger(b) && a >= 0 && a < b && b <= text.length, text);
      assert(i === 0 || a > ms[i - 1][1], text + " — 자리가 겹치거나 맞닿음");
      assert(ts.some((t) => text.slice(a, b).toLowerCase().includes(t)), text);
    }
    for (const t of ts) { const i = text.toLowerCase().indexOf(t); assert(i < 0 || ms.some(([a, b]) => a <= i && i + t.length <= b), text + " — 빠진 낱말 " + t); }
  }
}

/* ㉕-1 내려받을 파일의 글 · 이름 (순수 함수) */
const LF = new Function(logsSrc + "\nreturn { LOGS_SAVE_MAX, logsFile, logsFileName };")();
/* RFC 4180 읽기 (시험용): 따옴표 칸 · "" = 따옴표 하나 · 칸 안의 쉼표 · 줄바꿈 */
const csvParse = (t) => { const rows = []; let row = [], cur = "", q = false, i = 0;
  while (i < t.length) { const c = t[i];
    if (q) { if (c === '"' && t[i + 1] === '"') { cur += '"'; i += 2; } else if (c === '"') { q = false; i++; } else { cur += c; i++; } }
    else if (c === '"' && cur === "") { q = true; i++; }
    else if (c === ",") { row.push(cur); cur = ""; i++; }
    else if (c === "\r" && t[i + 1] === "\n") { row.push(cur); rows.push(row); row = []; cur = ""; i += 2; }
    else { cur += c; i++; } }
  assert(!q && cur === "" && row.length === 0, "CSV 끝이 줄바꿈이 아님"); return rows; };
{
  const { LOGS_SAVE_MAX, logsFile, logsFileName } = LF, BOM = "\ufeff";
  assert.strictEqual(LOGS_SAVE_MAX, 300000);
  /* csv: BOM(엑셀이 한글을 읽게) + 머리 + 줄 · CRLF · 없는 칸은 빈 칸 · cols 에 없는 열쇠는 안 씀 */
  assert.strictEqual(logsFile("csv", ["a", "b"], [{ a: "1", b: "x" }, { a: "2" }, { b: "y", c: "버림" }]), BOM + "a,b\r\n1,x\r\n2,\r\n,y\r\n");
  assert.strictEqual(logsFile("csv", ["time", "내용"], []), BOM + "time,내용\r\n");
  assert.strictEqual(logsFile("csv", ["a", "b", "c", "d", "e"], [{ a: null, b: undefined, c: 0, d: false, e: -1.5 }]), BOM + "a,b,c,d,e\r\n,,0,false,-1.5\r\n");
  /* 쉼표 · 따옴표 · 줄바꿈이 든 칸만 따옴표로 감쌈 · 따옴표는 두 번 */
  assert.strictEqual(logsFile("csv", ["x"], [{ x: "a,b" }, { x: 'he said "hi"' }, { x: "두\n줄" }, { x: "cr\rlf" }, { x: "끝\r\n" }, { x: '"' }, { x: " 빈칸 그대로 " }, { x: "시계 맞춤; 탭\t=1+1" }]),
    BOM + ["x", '"a,b"', '"he said ""hi"""', '"두\n줄"', '"cr\rlf"', '"끝\r\n"', '""""', " 빈칸 그대로 ", "시계 맞춤; 탭\t=1+1"].join("\r\n") + "\r\n");
  assert.strictEqual(logsFile("csv", ["a,1", 'b"2', "c"], [{ "a,1": "v1", 'b"2': "v2", c: "v3" }]), BOM + '"a,1","b""2",c\r\nv1,v2,v3\r\n');   /* 머리 칸도 같은 규칙 */
  { /* 읽어 들이면 원래 칸 그대로 */
    const cols = ["time", "dev_eui", "flag_names", "내용", "+1"], vals = ["", "plain", "a,b", '"', '""', 'x"y', "줄\n바꿈", "\r\n", ",", " , ", "한글 · 가운뎃점", "{\"a\":1,\"b\":\"c,d\"}", "끝에 따옴표\""];
    const recs = vals.map((v, i) => Object.fromEntries(cols.map((c, k) => [c, vals[(i + k) % vals.length]])));
    const text = logsFile("csv", cols, recs);
    assert(text.startsWith(BOM) && text.endsWith("\r\n"));
    assert.deepStrictEqual(csvParse(text.slice(1)), [cols].concat(recs.map((o) => cols.map((c) => o[c]))));
  }
  /* jsonl · 글 로그: '줄' 칸을 원래 줄 그대로 한 줄씩 (BOM · 따옴표 없음) · 끝에 줄바꿈 */
  for (const form of ["jsonl", "text", undefined, "모르는 꼴"]) {
    assert.strictEqual(logsFile(form, ["줄"], [{ "줄": '{"time":"2026-12-18","a":"x,y"}' }, { "줄": "12/18 10:00 [lte] \"묶음\" 60줄" }, { "줄": null }, {}, { "줄": 7 }]), '{"time":"2026-12-18","a":"x,y"}\n12/18 10:00 [lte] "묶음" 60줄\n\n\n7\n', String(form));
    assert.strictEqual(logsFile(form, ["줄", "다른 칸"], [{ "줄": "a", "다른 칸": "b" }]), "a\n");
  }
  /* 파일 이름: 로그_<종류>_<날짜|전체>[_<기기 번호 끝 4>][_<찾을 글>]_<시분>.<꼴> */
  const at = (h, m) => new Date(2026, 11, 18, h, m, 59), Q = (o) => Object.assign({ kind: "min_lte", date: "", q: "", dev_eui: "", newest_first: true }, o);
  assert.strictEqual(logsFileName(Q(), "csv", at(9, 5)), "로그_min_lte_전체_0905.csv");
  assert.strictEqual(logsFileName(Q({ kind: "events", date: "2026-12-18" }), "csv", at(23, 59)), "로그_events_2026-12-18_2359.csv");
  assert.strictEqual(logsFileName(Q({ dev_eui: "8d8c4436300e3ae7" }), "csv", at(0, 0)), "로그_min_lte_전체_3ae7_0000.csv");
  assert.strictEqual(logsFileName(Q({ kind: "boot", q: "BOOT 시계/맞춤" }), "jsonl", at(10, 34)), "로그_boot_전체_BOOT-시계-맞춤_1034.jsonl");
  assert.strictEqual(logsFileName(Q({ kind: "rx", date: "2026-12-17", dev_eui: "5f6d85a430cfc92a", q: "  [lte]  묶음 " }), "text", at(10, 34)), "로그_rx_2026-12-17_c92a_lte-묶음_1034.log");
  assert.strictEqual(logsFileName(Q({ kind: "rxerr" }), "모르는 꼴", at(10, 34)), "로그_rxerr_전체_1034.log");
  assert.strictEqual(logsFileName({ kind: "cal" }, "jsonl", at(1, 2)), "로그_cal_전체_0102.jsonl");                        /* 열쇠가 빠져도 */
  for (const q of ["///", " * ? ", "\"<>|", "\\", "\n"]) assert.strictEqual(logsFileName(Q({ q }), "csv", at(9, 5)), "로그_min_lte_전체_0905.csv", JSON.stringify(q));   /* 이름에 못 쓰는 글자뿐이면 뺌 */
  assert.strictEqual(logsFileName(Q({ q: "6B23CC0B v1.2_a-b" }), "csv", at(9, 5)), "로그_min_lte_전체_6B23CC0B-v1.2_a-b_0905.csv");
  for (const q of ["../../etc/passwd", "a/b\\c:d*e?f\"g<h>i|j", "줄\n바꿈\t탭", "x".repeat(200), "가".repeat(200), "a b ".repeat(50), "😀 boot 😀"]) {
    const name = logsFileName(Q({ q }), "csv", at(9, 5)), mid = name.slice("로그_min_lte_전체_".length, -"_0905.csv".length);
    assert(!/[\/\\:*?"<>|\s\u0000-\u001f]/.test(name), name);                                                      /* 길 · 못 쓰는 글자 없음 */
    assert(mid.length > 0 && mid.length <= 30 && !mid.startsWith("-") && !mid.endsWith("-"), name);
  }
  /* 30자로 자른 끝이 '-' 면 뗌 (12/18 검수: 전엔 …aaa-_0905 처럼 남음) */
  assert.strictEqual(logsFileName(Q({ kind: "rx", q: "a".repeat(29) + " b" }), "text", at(9, 5)), "로그_rx_전체_" + "a".repeat(29) + "_0905.log");
  assert.strictEqual(logsFileName(Q({ q: "가".repeat(29) + " / 나다라" }), "csv", at(9, 5)), "로그_min_lte_전체_" + "가".repeat(29) + "_0905.csv");
  assert.strictEqual(logsFileName(Q({ q: "가".repeat(28) + " / 나다라" }), "csv", at(9, 5)), "로그_min_lte_전체_" + "가".repeat(28) + "-나_0905.csv");
  assert.strictEqual(logsFileName(Q({ q: "///" + "x".repeat(40) }), "csv", at(9, 5)), "로그_min_lte_전체_" + "x".repeat(29) + "_0905.csv");
}

/* ㉔ logsApp — 화면 조각(id 15개)과 mcp 를 가짜로 세워 돌림. 가짜 화면: textContent · append · replaceChildren · addEventListener 만 흉내 (innerHTML 류는 쓰면 적어 둠) */
const LOG_TAGS = { "logs-kind": "select", "logs-date": "select", "logs-dev": "select", "logs-order": "select", "logs-limit": "select", "logs-q": "input", "logs-go": "button", "logs-clear": "button",
  "logs-first": "button", "logs-prev": "button", "logs-next": "button", "logs-head": "thead", "logs-body": "tbody", "logs-count": "span", "logs-state": "span", "logs-save": "button", "logs-save-msg": "span" };
const LOG_SERVER = (src.match(/const SERVER = "([^"]+)"/) || [])[1];
const EUI1 = "70b3d57ed0061a2b", EUI2 = "70b3d57ed0061a2c", EUI3 = "70b3d57ed0061a2d";
const LOG_KINDS = () => ({ ok: true, kinds: [
  { kind: "min_lte", label: "1분 기록 (LTE)", form: "csv", dates: ["2026-12-18", "2026-12-17"], files: 2, bytes: 90000 },
  { kind: "events", label: "이벤트", form: "csv", dates: ["2026-12-18", "2026-12-17"], files: 2, bytes: 900 },
  { kind: "boot", label: "켜짐 이력", form: "jsonl", dates: [], files: 0, bytes: 0 },
  { kind: "rx", label: "수신기 로그", form: "text", dates: [], files: 1, bytes: 5000 }] });
const LOG_COLS = ["time", "dev_eui", "seq", "dp_pa", "flag_names"];
/* 서버 get_logs 가 돌려주는 꼴 (meter_server.py): 조건에 맞는 total 줄 가운데 offset 부터 limit 줄 */
const logPage = (a, o) => { const total = o && o.total !== undefined ? o.total : 450, off = Math.max(0, a.offset), n = Math.max(0, Math.min(o && o.cut || a.limit, total - off));
  return Object.assign({ ok: true, kind: a.kind, label: "1분 기록 (LTE)", form: "csv", columns: LOG_COLS, rows: Array.from({ length: n }, (_, i) => ["2026-12-18 10:00:00", EUI1, String(off + i), (i / 2).toFixed(1), i % 50 === 0 ? "BOOT" : ""]),
    total, offset: off, limit: a.limit, truncated: !!(o && o.cut), dates: (LOG_KINDS().kinds.find((k) => k.kind === a.kind) || { dates: [] }).dates, files: 2 }, o && o.more); };
const LOG_ALL_CALLS = [];
const logsEnv = (o) => {
  const made = [], html = [];
  class El {
    constructor(tag) { this.tagName = tag; this.kids = []; this.dataset = {}; this.style = {}; this.className = ""; this.disabled = false; this.value = ""; this.on = {}; }
    get textContent() { return this.kids.map((k) => (typeof k === "string" ? k : k.textContent)).join(""); }
    set textContent(v) { this.kids = v === "" || v === null || v === undefined ? [] : [String(v)]; }
    append(...xs) { for (const x of xs) { if (x instanceof El && x.tagName === "#frag") this.kids.push(...x.kids); else this.kids.push(x instanceof El ? x : String(x)); } }
    replaceChildren(...xs) { this.kids = []; this.append(...xs); }
    addEventListener(type, fn) { (this.on[type] = this.on[type] || []).push(fn); }
    fire(type, ev) { for (const fn of this.on[type] || []) fn(Object.assign({ target: this }, ev)); }
    set innerHTML(v) { html.push(["innerHTML", v]); }
    set outerHTML(v) { html.push(["outerHTML", v]); }
    insertAdjacentHTML(pos, v) { html.push(["insertAdjacentHTML", v]); }
    all(tag) { const out = []; for (const k of this.kids) if (k instanceof El) { if (k.tagName === tag) out.push(k); out.push(...k.all(tag)); } return out; }
  }
  const els = {}; for (const id in LOG_TAGS) if (!(o && ((o.noSave && /^logs-save/.test(id)) || (o.noMsg && id === "logs-save-msg")))) els[id] = new El(LOG_TAGS[id]);   /* noSave = 내려받기 단추 · 알림 칸이 없는 화면 · noMsg = 알림 칸만 없음 */
  { const o = new El("option"); o.value = ""; o.textContent = "모든 기기"; els["logs-dev"].append(o); }               /* 틀에 처음부터 있는 것 */
  { const tr = new El("tr"), td = new El("td"); td.className = "empty"; td.textContent = "기록을 읽는 중"; tr.append(td); els["logs-body"].append(tr); els["logs-state"].textContent = "—"; els["logs-count"].textContent = "—"; }
  const doc = { getElementById: (id) => els[id] || null, createElement: (tag) => { const e = new El(tag); made.push(e); return e; }, createDocumentFragment: () => new El("#frag"), write(v) { html.push(["write", v]); } };
  const env = { els, made, html, calls: [], held: null, reply: (a) => ({ payload: a.kind ? logPage(a) : LOG_KINDS() }) };
  /* 가짜 mcp: reply(인자) 가 돌려준 것이 응답 · 던지면 거절. held = [] 로 두면 응답을 붙잡아 둠 (읽는 중 상태 보기) */
  /* 가짜 window.claude: use("downloads") → dl (null 이면 그 기능 없음) · dl.save 가 받은 것을 saved 에 */
  env.uses = []; env.saved = []; env.saveFail = null;
  env.dl = { save: async (f) => { if (env.saveFail) throw env.saveFail; env.saved.push(f); } };
  env.win = { claude: { use: async (cap) => { env.uses.push(cap); return cap === "downloads" ? env.dl : null; } } };
  env.mcp = { callTool(server, tool, args, opts) { env.calls.push({ server, tool, args, opts }); LOG_ALL_CALLS.push(args);
    return new Promise((res, rej) => { const done = () => { try { res(env.reply(args)); } catch (e) { rej(e); } }; if (env.held) env.held.push(done); else done(); }); } };
  env.app = new Function("document", "SERVER", "window", logsSrc + "\nreturn logsApp();")(doc, LOG_SERVER, env.win);
  env.smsg = () => [els["logs-save-msg"].textContent, els["logs-save-msg"].dataset.tone];
  env.fulls = () => env.calls.filter((c) => "full" in c.args).map((c) => c.args);
  env.flush = async () => { for (let i = 0; i < 3; i++) await new Promise((r) => setImmediate(r)); };
  env.open = async () => { env.app.init({ mcp: env.mcp, why: null }); env.app.show(); await env.flush(); };
  env.pick = async (id, v) => { els[id].value = v; els[id].fire("change"); await env.flush(); };
  env.click = async (id) => { els[id].fire("click"); await env.flush(); };
  env.key = async (key) => { els["logs-q"].fire("keydown", { key }); await env.flush(); };
  env.args = () => env.calls[env.calls.length - 1].args;
  env.kindCalls = () => env.calls.filter((c) => Object.keys(c.args).length === 0).length;
  env.rows = () => els["logs-body"].kids.map((tr) => tr.kids.map((td) => td.textContent));
  env.opts = (id) => els[id].kids.map((o) => [o.value, o.textContent]);
  env.pill = () => [els["logs-state"].textContent, els["logs-state"].dataset.state];
  env.nav = () => ["logs-go", "logs-first", "logs-prev", "logs-next"].map((id) => els[id].disabled);
  env.count = () => els["logs-count"].textContent;
  env.errRow = () => { const b = els["logs-body"]; assert.strictEqual(b.kids.length, 1); assert.strictEqual(b.kids[0].kids.length, 1); assert.strictEqual(b.kids[0].kids[0].className, "empty"); return b.kids[0].kids[0].textContent; };
  return env;
};
const LOG_Q0 = { kind: "min_lte", date: "", q: "", dev_eui: "", offset: 0, limit: 200, newest_first: true };
let logRejects = 0; process.on("unhandledRejection", (e) => { logRejects++; console.error("안 잡힌 거절:", e); process.exitCode = 1; });

(async () => {
  /* 틀: logsApp 이 찾는 id 가 모두 틀에 하나씩 · 맞는 꼴로. 처음 고른 값(200줄 · 새 줄부터)이 처음 보내는 조건과 같음 · 줄 수는 서버 상한 500 까지 · 찾을 글은 서버 상한 120자 */
  assert.strictEqual(LOG_SERVER, "host:gasmeter-lora");
  const used = [...new Set([...logsSrc.matchAll(/\$l\("([^"]+)"\)/g)].map((m) => m[1]))].sort();
  assert.deepStrictEqual(used, Object.keys(LOG_TAGS).sort());
  for (const id in LOG_TAGS) { const m = [...src.matchAll(new RegExp("<([a-z]+)[^>]* id=\"" + id + "\"", "g"))]; assert.strictEqual(m.length, 1, id); assert.strictEqual(m[0][1], LOG_TAGS[id], id); }
  const optsOf = (id) => [...src.match(new RegExp('<select id="' + id + '"[^>]*>(.*?)</select>'))[1].matchAll(/<option value="([^"]*)"( selected)?>/g)].map((m) => [m[1], !!m[2]]);
  assert.deepStrictEqual(optsOf("logs-limit"), [["100", false], ["200", true], ["500", false]]);
  assert.deepStrictEqual(optsOf("logs-order"), [["new", false], ["old", false]]);
  assert.deepStrictEqual(optsOf("logs-dev"), [["", false]]);
  assert(/<input type="search" id="logs-q"[^>]* maxlength="120"/.test(src));
  assert(/<button type="button" class="btn" id="logs-save"[^>]*>원본 내려받기<\/button>\s*<span class="logs-savemsg" id="logs-save-msg"><\/span>/.test(src));
  assert(!/innerHTML|outerHTML|insertAdjacentHTML|document\.write/.test(logsSrc));

  /* (가) 처음 열기: 만들기 · init 만으로는 안 부름 → 탭을 처음 열 때 종류 목록({}) 한 번 + 조건 한 번 */
  {
    const e = logsEnv();
    assert.strictEqual(e.calls.length, 0);
    e.app.init({ mcp: e.mcp, why: null }); await e.flush();
    assert.strictEqual(e.calls.length, 0);
    assert.deepStrictEqual(e.rows(), [["기록을 읽는 중"]]);
    e.app.show();
    assert.deepStrictEqual([e.pill(), e.nav()], [["읽는 중", "stale"], [false, true, true, true]]);     /* 읽는 중: 쪽 단추는 꺼짐 · '찾기'는 켜 둠 (조건을 바꿔 다시 찾을 수 있게) */
    await e.flush();
    assert.deepStrictEqual(e.calls.map((c) => [c.server, c.tool]), [["host:gasmeter-lora", "get_logs"], ["host:gasmeter-lora", "get_logs"]]);
    assert.deepStrictEqual(e.calls[0].args, {});
    assert.deepStrictEqual(e.calls[1].args, LOG_Q0);
    for (const c of e.calls) assert.deepStrictEqual(c.opts, { cache: { refresh: true } });           /* 찾기 = 새로 읽기 */
    assert.deepStrictEqual(e.opts("logs-kind"), [["min_lte", "1분 기록 (LTE)"], ["events", "이벤트"], ["boot", "켜짐 이력 (없음)"], ["rx", "수신기 로그"]]);
    assert.deepStrictEqual(e.opts("logs-date"), [["", "모든 날짜 (2일)"], ["2026-12-18", "2026-12-18"], ["2026-12-17", "2026-12-17"]]);
    assert.deepStrictEqual([e.els["logs-kind"].value, e.els["logs-date"].value], ["min_lte", ""]);
    assert.deepStrictEqual(e.els["logs-head"].kids.length, 1);
    assert.deepStrictEqual(e.els["logs-head"].kids[0].kids.map((th) => [th.tagName, th.textContent]), LOG_COLS.map((c) => ["th", c]));
    const rows = e.rows();
    assert.strictEqual(rows.length, 200);
    assert.deepStrictEqual([rows[0], rows[199]], [["2026-12-18 10:00:00", EUI1, "0", "0.0", "BOOT"], ["2026-12-18 10:00:00", EUI1, "199", "99.5", ""]]);
    assert.strictEqual(e.count(), "1분 기록 (LTE) · 조건에 맞는 것 450줄 · 지금 1–200번째 · 파일 2개");
    assert.strictEqual(e.els["logs-count"].all("b")[0].textContent, "450줄");
    assert(/ 읽음$/.test(e.pill()[0]) && e.pill()[1] === "live");
    assert.deepStrictEqual(e.nav(), [false, true, true, false]);                                     /* 찾기 켜짐 · 처음 · 앞 꺼짐 (첫 쪽) · 다음 켜짐 */
    assert.strictEqual(e.els["logs-body"].all("mark").length, 0);
    /* 탭을 다시 열어도 또 읽지 않음 (자동 갱신 없음) */
    e.app.show(); e.app.show(); await e.flush();
    assert.strictEqual(e.calls.length, 2);
    /* 칸 꼴: 숫자 칸은 오른쪽 (EUI · 순번 칸은 아님) */
    assert.deepStrictEqual(e.els["logs-body"].kids[1].kids.map((td) => td.className), ["", "", "", "num", ""]);
  }

  /* (나) 종류 · 날짜 · 기기 · 순서 · 줄 수를 바꾸면 첫 쪽(offset 0)부터 · 바꾼 값은 다음 조건에도 남음 · 종류 목록은 다시 안 받음 */
  {
    const e = logsEnv(); await e.open();
    e.app.onPayload({ devices: { [EUI1]: { name: "gasmeter-pcb3-3-01" } } });
    for (const [id, v, k, want] of [["logs-kind", "events", "kind", "events"], ["logs-date", "2026-12-17", "date", "2026-12-17"], ["logs-dev", EUI1, "dev_eui", EUI1], ["logs-order", "old", "newest_first", false], ["logs-limit", "100", "limit", 100]]) {
      await e.click("logs-next");
      assert(e.args().offset > 0, id + " 앞: 다음 쪽");
      const n = e.calls.length;
      await e.pick(id, v);
      assert.strictEqual(e.calls.length, n + 1, id);
      assert.strictEqual(e.args().offset, 0, id);
      assert.strictEqual(e.args()[k], want, id);
    }
    assert.deepStrictEqual(e.args(), { kind: "events", date: "2026-12-17", q: "", dev_eui: EUI1, offset: 0, limit: 100, newest_first: false });
    await e.pick("logs-order", "new"); assert.strictEqual(e.args().newest_first, true);
    await e.pick("logs-limit", "500"); assert.strictEqual(e.args().limit, 500);
    await e.pick("logs-limit", "이상한 값"); assert.strictEqual(e.args().limit, 200);                 /* 수가 아니면 200줄 */
    await e.pick("logs-dev", ""); assert.strictEqual(e.args().dev_eui, "");
    /* 종류를 바꾸면 날짜 목록이 그 종류 것으로 · 그 종류에 없는 날짜는 '모든 날짜'로 돌아감 */
    assert.strictEqual(e.args().date, "2026-12-17");
    await e.pick("logs-kind", "min_lte");
    assert.deepStrictEqual([e.args().kind, e.args().date, e.els["logs-date"].value], ["min_lte", "2026-12-17", "2026-12-17"]);   /* 새 종류에도 있는 날짜는 그대로 */
    await e.pick("logs-kind", "rx");
    assert.deepStrictEqual([e.args().kind, e.args().date, e.args().offset], ["rx", "", 0]);
    assert.deepStrictEqual([e.opts("logs-date"), e.els["logs-date"].value], [[["", "모든 날짜"]], ""]);
    assert.strictEqual(e.kindCalls(), 1);
    assert.strictEqual(e.calls.length, 1 + 1 + 5 + 5 + 4 + 2);
  }

  /* (다) 쪽 넘기기: 450줄 · 200줄씩 → 0 · 200 · 400 */
  {
    const e = logsEnv(); await e.open();
    const step = async (id) => { await e.click(id); return [e.args().offset, e.rows().length, e.nav().slice(1)]; };
    assert.deepStrictEqual(await step("logs-next"), [200, 200, [false, false, false]]);
    assert.strictEqual(e.count(), "1분 기록 (LTE) · 조건에 맞는 것 450줄 · 지금 201–400번째 · 파일 2개");
    assert.deepStrictEqual(await step("logs-next"), [400, 50, [false, false, true]]);                /* 끝 쪽: 다음 꺼짐 */
    assert(e.count().includes("지금 401–450번째"));
    assert.deepStrictEqual(await step("logs-prev"), [200, 200, [false, false, false]]);
    assert.deepStrictEqual(await step("logs-prev"), [0, 200, [true, true, false]]);
    assert.deepStrictEqual(await step("logs-prev"), [0, 200, [true, true, false]]);                  /* 첫 쪽에서 '앞': 0 아래로 안 감 */
    await step("logs-next"); await step("logs-next");
    assert.deepStrictEqual(await step("logs-first"), [0, 200, [true, true, false]]);                 /* 처음 */
    /* 조건은 쪽을 넘겨도 그대로 */
    await e.pick("logs-date", "2026-12-18"); await e.pick("logs-limit", "100");
    assert.deepStrictEqual(await step("logs-next"), [100, 100, [false, false, false]]);
    assert.deepStrictEqual(e.args(), Object.assign({}, LOG_Q0, { date: "2026-12-18", limit: 100, offset: 100 }));
    assert.deepStrictEqual(await step("logs-prev"), [0, 100, [true, true, false]]);
    /* 응답이 커서 서버가 덜 준 쪽(truncated): 다음 쪽은 받은 줄 수만큼만 나아감 (줄을 안 건너뜀) */
    await e.pick("logs-limit", "200");
    e.reply = (a) => ({ payload: logPage(a, { cut: 120 }) });
    await e.click("logs-first");
    assert.deepStrictEqual([e.rows().length, e.nav().slice(1)], [120, [true, true, false]]);
    assert(e.count().endsWith(" · 파일 2개 · 응답이 커서 덜 가져옴 (줄 수를 줄이거나 찾을 글을 넣을 것)") && e.count().includes("지금 1–120번째"));
    assert.deepStrictEqual(await step("logs-next"), [120, 120, [false, false, false]]);
    /* '앞'은 지나온 쪽의 시작으로 정확히 (12/18 검수: 전엔 줄 수만큼 빼서 240 → 40 이 됨) */
    assert.deepStrictEqual(await step("logs-next"), [240, 120, [false, false, false]]);
    assert.deepStrictEqual(await step("logs-prev"), [120, 120, [false, false, false]]);
    assert.deepStrictEqual(await step("logs-prev"), [0, 120, [true, true, false]]);
    /* 쪽마다 받은 줄 수가 달라도: 0 (120줄) → 120 (200줄) → 320 → 앞 120 → 앞 0 → 다음 120 */
    e.reply = (a) => ({ payload: logPage(a, a.offset === 0 ? { cut: 120 } : undefined) });
    await e.click("logs-first");
    assert.deepStrictEqual([await step("logs-next"), await step("logs-next")], [[120, 200, [false, false, false]], [320, 130, [false, false, true]]]);
    assert.deepStrictEqual([await step("logs-prev"), await step("logs-prev"), await step("logs-next")], [[120, 200, [false, false, false]], [0, 120, [true, true, false]], [120, 200, [false, false, false]]]);
    /* 조건을 바꾸거나 다시 찾으면 지나온 쪽 기록을 버림: 그 뒤의 '앞'이 옛 자리로 안 감 */
    await step("logs-next");
    await e.pick("logs-order", "old");
    assert.deepStrictEqual([e.args().offset, await step("logs-next"), await step("logs-prev")], [0, [120, 200, [false, false, false]], [0, 120, [true, true, false]]]);
    await step("logs-next"); await step("logs-next"); await e.click("logs-go");
    assert.deepStrictEqual([e.args().offset, await step("logs-next"), await step("logs-prev"), await step("logs-prev")], [0, [120, 200, [false, false, false]], [0, 120, [true, true, false]], [0, 120, [true, true, false]]]);
    /* 줄 수가 쪽에 딱 맞음 (400줄 · 200줄씩): 둘째 쪽이 끝 */
    e.reply = (a) => ({ payload: logPage(a, { total: 400 }) });
    await e.click("logs-first");
    assert.deepStrictEqual(await step("logs-next"), [200, 200, [false, false, true]]);
    assert.strictEqual(e.kindCalls(), 1);
  }

  /* (라) 찾기: Enter · '찾기' 단추 · '지우기' — 찾을 글은 앞뒤 빈칸을 떼어 보냄 · 첫 쪽부터 · 찾은 낱말은 <mark> 로 */
  {
    const e = logsEnv(); await e.open();
    e.reply = (a) => ({ payload: a.kind ? logPage(a, { more: { columns: ["time", "flag_names", "내용"], rows: [["2026-12-18 10:00:00", "BOOT · TIME_UNSYNCED", "boot 뒤 시계 맞춤"], ["2026-12-18 10:01:00", "", "아무 일 없음"]], total: 2 } }) : LOG_KINDS() });
    await e.click("logs-next");
    let n = e.calls.length;
    e.els["logs-q"].value = "  BOOT 시계 ";
    for (const k of ["a", "Shift", "Escape", "Tab"]) await e.key(k);
    assert.strictEqual(e.calls.length, n);                                                           /* 다른 글쇠로는 안 찾음 */
    await e.key("Enter");
    assert.strictEqual(e.calls.length, n + 1);
    assert.deepStrictEqual(e.args(), Object.assign({}, LOG_Q0, { q: "BOOT 시계" }));
    const tds = e.els["logs-body"].kids[0].kids, parts = (td) => td.kids.map((k) => (typeof k === "string" ? k : [k.tagName, k.textContent]));
    assert.deepStrictEqual(parts(tds[0]), ["2026-12-18 10:00:00"]);
    assert.deepStrictEqual(parts(tds[1]), [["mark", "BOOT"], " · TIME_UNSYNCED"]);                    /* 강조한 글은 원래 대소문자 그대로 */
    assert.deepStrictEqual(parts(tds[2]), [["mark", "boot"], " 뒤 ", ["mark", "시계"], " 맞춤"]);
    assert.deepStrictEqual(tds.map((td) => td.textContent), ["2026-12-18 10:00:00", "BOOT · TIME_UNSYNCED", "boot 뒤 시계 맞춤"]);
    assert.strictEqual(e.els["logs-body"].kids[1].all("mark").length, 0);
    assert.strictEqual(e.els["logs-head"].all("mark").length, 0);
    assert.strictEqual(tds[2].className, "wrap");                                                    /* '내용' 칸은 줄 바꿈 */
    /* '찾기' 단추 */
    await e.click("logs-next"); n = e.calls.length;
    e.els["logs-q"].value = "\n 시계\t맞춤  ";
    await e.click("logs-go");
    assert.strictEqual(e.calls.length, n + 1);
    assert.deepStrictEqual([e.args().q, e.args().offset], ["시계\t맞춤", 0]);
    assert.deepStrictEqual(parts(e.els["logs-body"].kids[0].kids[2]), ["boot 뒤 ", ["mark", "시계"], " ", ["mark", "맞춤"]]);   /* 빈칸 하나를 사이에 둔 두 낱말은 따로 */
    /* '지우기' */
    await e.click("logs-next"); n = e.calls.length;
    await e.click("logs-clear");
    assert.deepStrictEqual([e.calls.length, e.args().q, e.args().offset, e.els["logs-q"].value], [n + 1, "", 0, ""]);
    assert.strictEqual(e.els["logs-body"].all("mark").length, 0);
    /* 빈칸뿐인 글 = 찾을 글 없음 */
    e.els["logs-q"].value = "   "; await e.key("Enter");
    assert.strictEqual(e.args().q, "");
    assert.strictEqual(e.kindCalls(), 1);
  }

  /* (마) 오류: 서버가 거절(ok: false)하거나 호출이 던져도 표에 한 줄로 알리고 멈추지 않음 · 그 뒤 다시 찾으면 됨 */
  {
    const e = logsEnv();
    e.reply = (a) => ({ payload: a.kind ? { ok: false, error: "날짜는 YYYY-MM-DD" } : LOG_KINDS() });
    await e.open();
    assert.strictEqual(e.errRow(), "기록을 못 읽음 — 날짜는 YYYY-MM-DD");
    assert.deepStrictEqual([e.pill(), e.count(), e.els["logs-head"].kids.length, e.nav()], [["오류", "error"], "—", 0, [false, true, true, true]]);
    assert.strictEqual(e.calls.length, 2);
    e.reply = (a) => ({ payload: logPage(a) });                                                      /* 다시 찾기 → 종류 목록은 이미 받았으니 조건만 */
    await e.click("logs-go");
    assert.deepStrictEqual([e.calls.length, e.kindCalls(), e.rows().length, e.pill()[1], e.nav()], [3, 1, 200, "live", [false, true, true, false]]);
    /* 둘째 쪽에서 오류 → 쪽 단추는 다 꺼지고, 찾기로 첫 쪽부터 */
    await e.click("logs-next");
    e.reply = () => ({ payload: { ok: false } });
    await e.click("logs-next");
    assert.strictEqual(e.errRow(), "기록을 못 읽음 — 거절됨");                                         /* 까닭이 없는 거절 */
    assert.deepStrictEqual([e.nav(), e.count(), e.pill(), e.els["logs-head"].kids.length], [[false, true, true, true], "—", ["오류", "error"], 0]);   /* 앞 쪽의 줄 수 · 머리도 지움 */
    e.reply = (a) => ({ payload: logPage(a) });
    await e.click("logs-go");
    assert.deepStrictEqual([e.args().offset, e.rows().length], [0, 200]);
    /* 오류 뒤에도 조건은 남음 */
    await e.pick("logs-kind", "events");
    e.reply = () => { throw new Error("boom"); };
    await e.click("logs-go");
    assert.strictEqual(e.errRow(), "기록을 못 읽음 — boom");
    e.reply = (a) => ({ payload: logPage(a) });
    await e.click("logs-go");
    assert.strictEqual(e.args().kind, "events");
  }
  {
    /* 앱을 다시 켜기 전: 서버에 get_logs 가 아직 없음 (첫 호출 {} 에서 던짐) → 안내 한 줄 · 조건 호출은 안 함 · 다시 찾으면 종류 목록부터 다시 */
    const e = logsEnv();
    e.reply = () => { throw { code: "tool_not_found" }; };
    await e.open();
    assert.strictEqual(e.errRow(), "계량기 서버에 기록 도구(get_logs)가 아직 없음 — Claude 앱을 다시 켜야 새 도구가 뜸");
    assert.deepStrictEqual([e.calls.length, e.calls[0].args, e.pill(), e.count(), e.nav()], [1, {}, ["오류", "error"], "—", [false, true, true, true]]);
    assert.deepStrictEqual([e.opts("logs-kind"), e.opts("logs-date")], [[], []]);
    await e.click("logs-go");
    assert.deepStrictEqual([e.calls.length, e.kindCalls()], [2, 2]);
    e.reply = (a) => ({ payload: a.kind ? logPage(a) : LOG_KINDS() });
    await e.click("logs-go");
    assert.deepStrictEqual([e.calls.length, e.kindCalls(), e.args(), e.rows().length, e.opts("logs-kind").length], [4, 3, LOG_Q0, 200, 4]);
  }
  for (const [thrown, want] of [
    [{ code: "tool_not_found", message: "x" }, /get_logs\)가 아직 없음/], [{ code: "not_in_manifest" }, /get_logs\)가 아직 없음/], [{ code: "upstream_error", message: "Unknown tool: get_logs" }, /get_logs\)가 아직 없음/], [new Error("Tool not found: get_logs"), /get_logs\)가 아직 없음/],
    [new Error("tool get_logs not found"), /^기록을 못 읽음 — tool get_logs not found$/], [{ code: "upstream_error", message: "file not found" }, /^기록을 못 읽음 — file not found$/], [{ code: "not found" }, /^기록을 못 읽음 — not found$/],   /* '앱을 다시 켜야'는 도구가 없을 때만 (12/18 검수) */
    [{ code: "not_granted" }, /^계량기 서버 호출이 허용되지 않음$/], [{ code: "server_not_connected" }, /^이 기기에서는 계량기 서버\(gasmeter-lora\)에 닿지 않음$/],
    [{ code: "timeout" }, /^기록을 못 읽음 — timeout$/], [new Error("x".repeat(500)), /^기록을 못 읽음 — x{120}$/], [undefined, /^기록을 못 읽음$/], [null, /^기록을 못 읽음$/], ["글만 던짐", /^기록을 못 읽음$/]]) {
    const e = logsEnv();
    e.reply = () => { throw thrown; };
    await e.open();
    assert(want.test(e.errRow()), JSON.stringify(thrown) + " → " + e.errRow());
    assert.deepStrictEqual([e.calls.length, e.pill()], [1, ["오류", "error"]]);
  }
  {
    const e = logsEnv();                                                                             /* 서버가 거절하며 적은 까닭에 not found 가 있어도 그 까닭 그대로 */
    e.reply = (a) => ({ payload: a.kind ? { ok: false, error: "lte-2026-12-18.csv not found" } : LOG_KINDS() });
    await e.open();
    assert.strictEqual(e.errRow(), "기록을 못 읽음 — lte-2026-12-18.csv not found");
  }
  for (const resp of [undefined, null, {}, { payload: null }, { payload: "글" }, { payload: 7 }]) {       /* 응답 꼴이 다름 */
    const e = logsEnv();
    e.reply = () => resp;
    await e.open();
    assert.strictEqual(e.errRow(), "기록을 못 읽음 — 응답 형식이 예상과 다름", JSON.stringify(resp));
  }
  for (const bad of [{ ok: true }, { ok: true, columns: LOG_COLS, total: 3 }, { ok: true, rows: [["a"]], total: 1 }, { ok: true, columns: ["a"], rows: [null], total: 1, label: "x", files: 1, offset: 0 }]) {   /* 칸이 빠진 응답: 멈추지 않고 오류 한 줄 */
    const e = logsEnv();
    e.reply = (a) => ({ payload: a.kind ? bad : LOG_KINDS() });
    await e.open();
    assert(/^기록을 못 읽음 — /.test(e.errRow()), JSON.stringify(bad));
    assert.deepStrictEqual([e.pill(), e.nav()], [["오류", "error"], [false, true, true, true]]);
  }
  {
    /* 종류 목록 응답에 kinds 가 없거나 비었음: 멈추지 않음 */
    const e = logsEnv();
    e.reply = (a) => ({ payload: a.kind === undefined ? { ok: true } : logPage(a, { total: 0 }) });
    await e.open();
    assert.deepStrictEqual([e.calls.length, e.args().kind, e.opts("logs-kind"), e.opts("logs-date"), e.rows()], [2, "", [], [["", "모든 날짜"]], [["기록이 없음"]]]);
  }

  /* (바) mcp 없음 (공유받은 화면 · 뷰어 밖): 까닭을 보여 주고 도구는 한 번도 안 부름 */
  {
    const WHY = "기록 찾아보기는 페이지 주인의 맥에서만 됨 (기록 파일이 그 맥에 있음).";
    const e = logsEnv();
    e.app.init({ mcp: null, why: WHY });
    assert.deepStrictEqual([e.rows(), e.pill(), e.nav()[0]], [[[WHY]], ["못 읽음", "offline"], true]);
    assert.strictEqual(e.errRow(), WHY);
    e.app.show(); e.app.show();
    e.els["logs-q"].value = "BOOT";
    for (const id of ["logs-go", "logs-clear", "logs-first", "logs-prev", "logs-next"]) await e.click(id);
    await e.key("Enter");
    for (const [id, v] of [["logs-kind", "events"], ["logs-date", "2026-12-18"], ["logs-dev", EUI1], ["logs-order", "old"], ["logs-limit", "500"]]) await e.pick(id, v);
    e.app.onPayload({ devices: { [EUI1]: { name: "gasmeter-pcb3-3-01" } } });
    await e.pick("logs-dev", EUI1);
    e.app.onPayload({ devices: {} });                                                                /* 고른 기기가 사라져 다시 읽으려 해도 mcp 가 없으면 안 부름 */
    await e.flush();
    assert.deepStrictEqual([e.calls.length, e.rows(), e.pill(), e.nav()], [0, [[WHY]], ["못 읽음", "offline"], [true, true, true, true]]);
    /* 까닭이 없으면 기본 글 */
    const e2 = logsEnv(); e2.app.init({ mcp: null });
    assert.deepStrictEqual([e2.rows(), e2.pill()], [[["기록을 읽을 수 없음"]], ["못 읽음", "offline"]]);
    /* 탭을 먼저 열고(#logs 로 들어옴) init 이 나중에 옴: 그 사이엔 '읽는 중' 글 · init 이 오면 읽음 */
    const e3 = logsEnv(); e3.app.show(); await e3.flush();
    assert.deepStrictEqual([e3.calls.length, e3.rows(), e3.pill()], [0, [["기록을 읽는 중"]], ["못 읽음", "offline"]]);
    e3.app.init({ mcp: e3.mcp, why: null }); await e3.flush();
    assert.deepStrictEqual([e3.calls.map((c) => c.args), e3.rows().length], [[{}, LOG_Q0], 200]);
    /* 탭을 먼저 열고 mcp 없는 init */
    const e4 = logsEnv(); e4.app.show(); e4.app.init({ mcp: null, why: WHY }); await e4.flush();
    assert.deepStrictEqual([e4.calls.length, e4.rows()], [0, [[WHY]]]);
  }

  /* (사) 기기 고르기 칸: get_meter 응답의 기기 목록(이름 · DevEUI)이 바뀔 때만 다시 그림 · 도구는 안 부름 */
  {
    const e = logsEnv(); await e.open();
    const sel = e.els["logs-dev"], kids = () => sel.kids.slice(), same = (a, b) => a.length === b.length && a.every((x, i) => x === b[i]);
    const n0 = e.calls.length, k0 = kids();
    for (const p of [{ devices: {} }, {}, null, undefined, { devices: null }, { devices: "글" }]) e.app.onPayload(p);
    assert(same(kids(), k0));                                                                        /* 기기가 없음 → 틀의 '모든 기기' 그대로 */
    e.app.onPayload({ now_ms: 1, devices: { [EUI2]: { name: "gasmeter-pcb3-3-02", last: { rx_ms: 1 } }, [EUI1]: { name: "gasmeter-pcb3-3-01" } } });
    assert.deepStrictEqual(e.opts("logs-dev"), [["", "모든 기기"], [EUI1, "gasmeter-pcb3-3-01 · …1a2b"], [EUI2, "gasmeter-pcb3-3-02 · …1a2c"]]);   /* DevEUI 순 */
    assert.strictEqual(sel.value, "");
    const k1 = kids();
    for (let i = 2; i < 6; i++) e.app.onPayload({ now_ms: i, devices: { [EUI1]: { name: "gasmeter-pcb3-3-01", last: { rx_ms: i } }, [EUI2]: { name: "gasmeter-pcb3-3-02", last: { rx_ms: i }, live: [{ rx_ms: i }] } } });
    assert(same(kids(), k1));                                                                        /* 1초마다 오는 같은 목록: 안 건드림 (열어 둔 고르기 칸이 안 닫힘) */
    await e.pick("logs-dev", EUI2);
    assert.strictEqual(e.args().dev_eui, EUI2);
    e.app.onPayload({ devices: { [EUI1]: { name: "gasmeter-pcb3-3-01" }, [EUI2]: { name: "gasmeter-pcb3-3-02" } } });
    assert(same(kids(), k1) && sel.value === EUI2);
    e.app.onPayload({ devices: { [EUI1]: { name: "gasmeter-pcb3-3-01" }, [EUI2]: { name: "2호" } } });   /* 이름이 바뀜 → 다시 그림 · 고른 기기는 그대로 */
    assert(!same(kids(), k1));
    assert.deepStrictEqual([e.opts("logs-dev")[2], sel.value], [[EUI2, "2호 · …1a2c"], EUI2]);
    e.app.onPayload({ devices: { [EUI1]: { name: "gasmeter-pcb3-3-01" }, [EUI2]: { name: "2호" }, [EUI3]: {} } });   /* 기기가 늘어남 · 이름 없는 기기는 DevEUI 로 */
    assert.deepStrictEqual([e.opts("logs-dev").length, e.opts("logs-dev")[3], sel.value], [4, [EUI3, EUI3 + " · …1a2d"], EUI2]);
    assert.strictEqual(e.calls.length, n0 + 1);                                                      /* 여기까지 onPayload 는 도구를 안 부름 (위의 고르기 한 번뿐) */
    await e.click("logs-next");
    assert.deepStrictEqual([e.args().dev_eui, e.args().offset], [EUI2, 200]);
    const gone = { devices: { [EUI3]: null, [EUI1]: { name: "gasmeter-pcb3-3-01" } } };
    e.app.onPayload(gone); await e.flush();                                                          /* 고른 기기가 목록에서 빠짐 → '모든 기기'로 · 그 조건으로 첫 쪽부터 다시 읽음 (12/18 검수: 전엔 표에 옛 기기 줄이 남음) */
    assert.deepStrictEqual([e.opts("logs-dev").map((o) => o[0]), sel.value], [["", EUI1, EUI3], ""]);
    assert.deepStrictEqual([e.calls.length, e.args().dev_eui, e.args().offset, e.count().includes("지금 1–200번째")], [n0 + 3, "", 0, true]);
    e.app.onPayload(gone); e.app.onPayload({ devices: { [EUI1]: { name: "gasmeter-pcb3-3-01" } } }); await e.flush();   /* 안 고른 기기가 빠지는 건 다시 안 읽음 */
    assert.strictEqual(e.calls.length, n0 + 3);
    await e.click("logs-prev");
    assert.strictEqual(e.args().offset, 0);                                                          /* 다시 읽으며 지나온 쪽 기록도 버림 */
    e.app.onPayload({});                                                                             /* 목록이 비면 '모든 기기'만 */
    assert.deepStrictEqual(e.opts("logs-dev"), [["", "모든 기기"]]);
  }

  /* (아) 칸 · 머리 · 글은 모두 textContent 로: 꺾쇠가 든 값이 요소가 되지 않음 (만드는 요소는 tr · td · th · option · mark · b 뿐) */
  {
    const X = "<img src=x onerror=alert(1)>", S = "<script>alert(2)</script>";
    const e = logsEnv();
    const xpage = (a) => logPage(a, { more: { label: "라벨 " + X, columns: [X, "내용", "<b>seq</b>"], rows: [[X, "앞 " + X + " 뒤 " + S, "<i>7</i>"], ["&lt;b&gt;", "&amp; \" ' ` ${1}", ""]], total: 2, dates: ["2026-12-18", X] } });
    e.reply = (a) => ({ payload: a.kind ? xpage(a) : { ok: true, kinds: [{ kind: "min_lte", label: "종류 " + X, form: "csv", dates: ["2026-12-18", X], files: 1, bytes: 1 }] } });
    await e.open();
    const check = (what) => {
      assert.deepStrictEqual(e.html, [], what);
      assert.deepStrictEqual([...new Set(e.made.map((x) => x.tagName))].filter((t) => !["tr", "td", "th", "option", "mark", "b"].includes(t)), [], what);
      for (const id in e.els) for (const t of ["img", "script", "i"]) assert.strictEqual(e.els[id].all(t).length, 0, what + " " + id);
    };
    check("처음");
    assert.deepStrictEqual(e.rows(), [[X, "앞 " + X + " 뒤 " + S, "<i>7</i>"], ["&lt;b&gt;", "&amp; \" ' ` ${1}", ""]]);                      /* 받은 글 그대로 (풀지도 · 바꾸지도 않음) */
    assert.deepStrictEqual(e.els["logs-head"].kids[0].kids.map((th) => th.textContent), [X, "내용", "<b>seq</b>"]);
    assert.strictEqual(e.count(), "라벨 " + X + " · 조건에 맞는 것 2줄 · 지금 1–2번째 · 파일 2개");
    assert.deepStrictEqual(e.opts("logs-kind"), [["min_lte", "종류 " + X]]);
    assert.deepStrictEqual(e.opts("logs-date")[2], [X, X]);
    /* 찾은 낱말이 꺾쇠 글 안에 있을 때: <mark> 사이의 조각도 글 그대로 */
    e.els["logs-q"].value = "IMG onerror <";
    await e.key("Enter");
    check("찾은 뒤");
    const td = e.els["logs-body"].kids[0].kids[0];
    assert.deepStrictEqual(td.kids.map((k) => (typeof k === "string" ? k : [k.tagName, k.textContent])), [["mark", "<img"], " src=x ", ["mark", "onerror"], "=alert(1)>"]);
    assert.deepStrictEqual(e.rows()[0], [X, "앞 " + X + " 뒤 " + S, "<i>7</i>"]);
    assert.strictEqual(e.els["logs-body"].kids[0].kids[1].all("mark").length, 4);                    /* <img · onerror · <script · </script 의 < */
    /* 기기 이름 · 오류 글 · 까닭 글 */
    e.app.onPayload({ devices: { [EUI1]: { name: X } } });
    assert.deepStrictEqual(e.opts("logs-dev")[1], [EUI1, X + " · …1a2b"]);
    e.reply = () => ({ payload: { ok: false, error: X } });
    await e.click("logs-go");
    assert.strictEqual(e.errRow(), "기록을 못 읽음 — " + X);
    check("오류 뒤");
    const e2 = logsEnv(); e2.app.init({ mcp: null, why: X });
    assert.strictEqual(e2.errRow(), X);
    assert.deepStrictEqual([e2.html, e2.made.map((x) => x.tagName)], [[], ["tr", "td"]]);
  }

  /* (자) 줄이 없을 때의 글 · 칸 꼴 (종류의 꼴 csv · jsonl · text 마다) */
  {
    const e = logsEnv(); await e.open();
    e.reply = (a) => ({ payload: logPage(a, { total: 0 }) });
    await e.click("logs-go");
    assert.deepStrictEqual([e.rows(), e.nav(), e.pill()[1]], [[["기록이 없음"]], [false, true, true, true], "live"]);
    assert.strictEqual(e.count(), "1분 기록 (LTE) · 조건에 맞는 것 0줄 · 파일 2개");
    assert.deepStrictEqual(e.els["logs-head"].kids.length, 0);                                       /* 빈 줄을 그리며 머리도 비움 */
    for (const [id, v, isKey] of [["logs-date", "2026-12-18"], ["logs-dev", EUI1], ["logs-q", "없는낱말", true]]) {
      const e2 = logsEnv(); await e2.open();
      e2.reply = (a) => ({ payload: logPage(a, { total: 0 }) });
      if (isKey) { e2.els[id].value = v; await e2.key("Enter"); } else await e2.pick(id, v);
      assert.deepStrictEqual(e2.rows(), [["조건에 맞는 줄이 없음"]], id);
    }
    e.reply = (a) => ({ payload: logPage(a, { total: 450 }) });
    await e.click("logs-go"); await e.click("logs-next"); await e.click("logs-next");
    e.reply = (a) => ({ payload: logPage(a, { total: 300 }) });                                      /* 그 사이 줄이 줄어 이 쪽이 빔 */
    await e.click("logs-order");                                                                     /* (가짜 화면: click 은 안 듣는 칸 — 아무 일 없음) */
    const n = e.calls.length;
    e.els["logs-next"].fire("click"); await e.flush();
    assert.deepStrictEqual([e.calls.length, e.args().offset, e.rows(), e.nav().slice(1)], [n + 1, 450, [["이 쪽에는 줄이 없음"]], [false, false, true]]);
    await e.click("logs-next");                                                                      /* 빈 쪽에서 '다음': 아무 일 없음 */
    assert.deepStrictEqual([e.calls.length, e.args().offset], [n + 1, 450]);
    await e.click("logs-prev");
    assert.deepStrictEqual([e.args().offset, e.rows()], [400, [["이 쪽에는 줄이 없음"]]]);              /* '앞' = 지나온 쪽 그대로 (450 → 400 → 200) */
    await e.click("logs-prev");
    assert.deepStrictEqual([e.args().offset, e.rows().length, e.nav().slice(1)], [200, 100, [false, false, true]]);
    /* 칸 꼴 */
    const cls = async (form, columns, row) => { e.reply = (a) => ({ payload: logPage(a, { more: { form, columns, rows: [row], total: 1 } }) }); await e.click("logs-go"); return e.els["logs-body"].kids[0].kids.map((td) => td.className); };
    assert.deepStrictEqual(await cls("csv", ["time", "dev_eui", "seq", "unix_s", "fcnt", "dp_pa", "t_c", "hex", "text", "v"], ["2026-12-18 10:00:00", "1234567890123456", "12", "1797400000", "3", "-1.5", "26", "0a1b", "글", "1e3"]),
      ["", "", "", "", "", "num", "num", "mono", "wrap", ""]);
    assert.deepStrictEqual(await cls("jsonl", ["time", "eui", "name", "kind", "내용"], ["2026-12-18", EUI1, "이름", "13", "{\"a\":1}"]), ["", "", "", "num", "wrap"]);
    assert.deepStrictEqual(await cls("text", ["줄"], ["12/18 10:00 [lte] 묶음 60줄"]), ["wrap mono"]);
    /* 값이 없는 칸(null · undefined) · 수 · 참거짓: 글로 */
    e.reply = (a) => ({ payload: logPage(a, { more: { columns: ["a", "b", "c", "d", "e"], rows: [[null, undefined, 0, false, 12.5], ["짧은 줄"]], total: 2 } }) });
    await e.click("logs-go");
    assert.deepStrictEqual(e.rows(), [["", "", "0", "false", "12.5"], ["짧은 줄"]]);
  }

  /* (차) 읽는 동안: 쪽 단추는 꺼지고 '찾기'는 켜 둠 · 종류 목록을 받은 뒤 조건을 보냄 */
  {
    const e = logsEnv(); e.held = [];
    e.app.init({ mcp: e.mcp, why: null }); e.app.show(); await e.flush();
    assert.deepStrictEqual([e.calls.map((c) => c.args), e.held.length, e.nav(), e.pill()], [[{}], 1, [false, true, true, true], ["읽는 중", "stale"]]);
    e.held.shift()(); await e.flush();
    assert.deepStrictEqual([e.calls.map((c) => c.args), e.held.length, e.nav(), e.pill(), e.opts("logs-kind").length], [[{}, LOG_Q0], 1, [false, true, true, true], ["읽는 중", "stale"], 4]);
    assert.deepStrictEqual(e.rows(), [["기록을 읽는 중"]]);
    e.held.shift()(); await e.flush();
    assert.deepStrictEqual([e.rows().length, e.nav(), e.pill()[1]], [200, [false, true, true, false], "live"]);
    e.els["logs-next"].fire("click"); await e.flush();
    assert.deepStrictEqual([e.held.length, e.nav(), e.rows().length], [1, [false, true, true, true], 200]);   /* 다음 쪽을 읽는 동안: 앞 쪽 줄은 그대로 보임 */
    e.held.shift()(); await e.flush();
    assert.deepStrictEqual([e.args().offset, e.nav()], [200, [false, false, false, false]]);
    assert.strictEqual(e.held.length, 0);
  }

  /* (카) 읽는 중에 조건을 바꿈 (12/18 검수 재현 A — 전엔 바꾼 조건이 조용히 버려지고 표에는 옛 조건의 줄이 새 낱말 강조와 함께 남음):
     바꿀 때마다 새 조건을 보내고, 가장 새 요청의 대답만 그림. 앞 요청의 대답 · 오류는 버림 */
  const tagged = (a) => ({ payload: logPage(a, { more: { label: [a.kind, a.date, a.q, a.offset, a.limit, a.newest_first ? "새" : "옛"].join("|") } }) });
  {
    const e = logsEnv(); await e.open();
    const first = e.count();
    e.reply = tagged; e.held = [];
    const fire = async (id, type, v, ev) => { if (v !== undefined) e.els[id].value = v; e.els[id].fire(type, ev); await e.flush(); };
    await fire("logs-kind", "change", "events");                                                     /* 느린 읽기 시작 */
    await fire("logs-date", "change", "2026-12-17");                                                 /* 그 사이 날짜를 바꾸고 */
    await fire("logs-q", "keydown", "boot", { key: "Enter" });                                       /* 찾을 글을 넣고 Enter */
    const want = Object.assign({}, LOG_Q0, { kind: "events" });
    assert.deepStrictEqual(e.calls.slice(2).map((c) => c.args), [want, Object.assign({}, want, { date: "2026-12-17" }), Object.assign({}, want, { date: "2026-12-17", q: "boot" })]);
    assert.deepStrictEqual([e.held.length, e.count(), e.rows().length, e.pill(), e.nav(), e.els["logs-body"].all("mark").length], [3, first, 200, ["읽는 중", "stale"], [false, true, true, true], 0]);
    for (let i = 0; i < 2; i++) {                                                                    /* 앞 두 요청의 대답이 옴: 안 그림 · 아직 읽는 중 */
      e.held.shift()(); await e.flush();
      assert.deepStrictEqual([e.count(), e.pill(), e.nav(), e.els["logs-body"].all("mark").length], [first, ["읽는 중", "stale"], [false, true, true, true], 0], "앞 대답 " + i);
    }
    e.held.shift()(); await e.flush();                                                               /* 가장 새 요청의 대답 */
    assert(e.count().startsWith("events|2026-12-17|boot|0|200|새 · 조건에 맞는 것 "), e.count());
    assert.deepStrictEqual([e.pill()[1], e.nav(), e.els["logs-body"].all("mark").length, e.calls.length, e.kindCalls()], ["live", [false, true, true, false], 4, 5, 1]);
    assert.deepStrictEqual([e.els["logs-kind"].value, e.els["logs-date"].value, e.els["logs-q"].value], ["events", "2026-12-17", "boot"]);   /* 표 = 고른 조건 */
    /* 대답이 뒤바뀌어 옴: 새 요청의 대답이 먼저 → 그림 · 늦게 온 앞 요청의 대답(성공이든 오류든)은 버림 */
    e.held = [];
    await fire("logs-limit", "change", "100"); await fire("logs-order", "change", "old");
    e.held.pop()(); await e.flush();
    const shownNow = e.count();
    assert(shownNow.startsWith("events|2026-12-17|boot|0|100|옛 · "), shownNow);
    assert.deepStrictEqual([e.pill()[1], e.nav(), e.rows().length], ["live", [false, true, true, false], 100]);
    e.held.shift()(); await e.flush();
    assert.deepStrictEqual([e.count(), e.pill()[1], e.nav(), e.rows().length], [shownNow, "live", [false, true, true, false], 100]);
    e.held = [];
    await fire("logs-go", "click"); await fire("logs-go", "click");
    e.held.pop()(); await e.flush();
    e.reply = () => { throw new Error("늦게 온 오류"); };
    e.held.shift()(); await e.flush();
    assert.deepStrictEqual([e.count(), e.pill()[1], e.nav(), e.rows().length], [shownNow, "live", [false, true, true, false], 100]);
    /* 거꾸로: 새 요청이 오류 → 오류 한 줄 · 늦게 온 앞 요청의 성공 대답이 그것을 덮지 않음 */
    e.held = [];
    await fire("logs-go", "click"); await fire("logs-go", "click");
    e.reply = () => ({ payload: { ok: false, error: "새 요청의 오류" } });
    e.held.pop()(); await e.flush();
    assert.deepStrictEqual([e.errRow(), e.pill(), e.nav()], ["기록을 못 읽음 — 새 요청의 오류", ["오류", "error"], [false, true, true, true]]);
    e.reply = tagged;
    e.held.shift()(); await e.flush();
    assert.deepStrictEqual([e.errRow(), e.pill(), e.count()], ["기록을 못 읽음 — 새 요청의 오류", ["오류", "error"], "—"]);
    assert.strictEqual(e.held.length, 0);
  }
  {
    /* 재현 B: 셋째 쪽(400)을 읽는 중에 순서를 바꿈 — 전엔 표는 401–450번째인데 처음 · 앞이 꺼지고 '다음'이 50번째부터(옛 순서로) 보냄 */
    const e = logsEnv(); await e.open();
    e.reply = tagged;
    await e.click("logs-next");
    e.held = [];
    e.els["logs-next"].fire("click"); await e.flush();
    assert.deepStrictEqual([e.args().offset, e.held.length], [400, 1]);
    e.els["logs-order"].value = "old"; e.els["logs-order"].fire("change"); await e.flush();
    assert.deepStrictEqual([e.args(), e.held.length], [Object.assign({}, LOG_Q0, { newest_first: false }), 2]);   /* 바꾼 순서로 첫 쪽부터 */
    e.held.shift()(); await e.flush();                                                               /* 셋째 쪽의 대답: 버림 */
    assert(e.count().startsWith("min_lte|||200|200|새 · ") && e.pill()[0] === "읽는 중", e.count());
    e.held.shift()(); await e.flush();
    assert.strictEqual(e.count(), "min_lte|||0|200|옛 · 조건에 맞는 것 450줄 · 지금 1–200번째 · 파일 2개");
    assert.deepStrictEqual(e.nav(), [false, true, true, false]);                                     /* 첫 쪽: 처음 · 앞 꺼짐 · 다음 켜짐 */
    e.held = null;
    await e.click("logs-next");
    assert.deepStrictEqual(e.args(), Object.assign({}, LOG_Q0, { newest_first: false, offset: 200 }));   /* 다음 = 201번째부터 (50번째가 아님) */
    await e.click("logs-prev");
    assert.deepStrictEqual([e.args().offset, e.nav()], [0, [false, true, true, false]]);             /* 앞 = 첫 쪽 (옛 순서 때의 200 · 400 으로 안 감) */
    /* 거꾸로 온 경우도: 셋째 쪽을 읽는 중에 '찾기' → 찾기의 대답이 먼저, 셋째 쪽의 대답이 나중 */
    await e.click("logs-next"); e.held = [];
    e.els["logs-next"].fire("click"); await e.flush();
    e.els["logs-go"].fire("click"); await e.flush();
    e.held.pop()(); await e.flush(); e.held.shift()(); await e.flush();
    assert(e.count().includes("지금 1–200번째"));
    assert.deepStrictEqual(e.nav(), [false, true, true, false]);
    e.held = null; await e.click("logs-next");
    assert.strictEqual(e.args().offset, 200);
  }
  {
    /* 처음 여는 중(종류 목록을 기다림)에 '찾기': 목록을 받은 뒤 새 조건 하나만 보냄 */
    const e = logsEnv(); e.held = [];
    e.app.init({ mcp: e.mcp, why: null }); e.app.show(); await e.flush();
    e.els["logs-q"].value = "boot"; e.els["logs-go"].fire("click"); await e.flush();
    assert.deepStrictEqual([e.calls.map((c) => c.args), e.held.length], [[{}, {}], 2]);
    e.held.shift()(); await e.flush();
    assert.deepStrictEqual([e.opts("logs-kind").length, e.calls.length, e.pill()[0]], [4, 2, "읽는 중"]);
    e.held.shift()(); await e.flush();
    assert.deepStrictEqual([e.calls.length, e.args(), e.held.length], [3, Object.assign({}, LOG_Q0, { q: "boot" }), 1]);
    e.held.shift()(); await e.flush();
    assert.deepStrictEqual([e.rows().length, e.nav(), e.calls.length, e.opts("logs-kind").length], [200, [false, true, true, false], 3, 4]);
  }

  /* (타) 날짜 목록은 대답마다 새로 (자정을 넘기면 새 날 파일이 생김): 달라졌을 때만 다시 그림 · 고른 날짜는 그대로 */
  {
    const e = logsEnv(); await e.open();
    const dsel = e.els["logs-date"], same = (a, b) => a.length === b.length && a.every((x, i) => x === b[i]);
    const k0 = dsel.kids.slice();
    await e.click("logs-go"); await e.click("logs-next");
    assert(same(dsel.kids, k0));                                                                     /* 같은 목록: 안 건드림 */
    await e.pick("logs-date", "2026-12-17");
    const D3 = ["2026-12-19", "2026-12-18", "2026-12-17"];
    e.reply = (a) => ({ payload: logPage(a, { more: { dates: D3 } }) });
    await e.click("logs-go");
    assert.deepStrictEqual([e.opts("logs-date"), dsel.value, e.args().date], [[["", "모든 날짜 (3일)"]].concat(D3.map((d) => [d, d])), "2026-12-17", "2026-12-17"]);
    const k1 = dsel.kids.slice();
    await e.click("logs-go");
    assert(same(dsel.kids, k1));
    for (const dates of [undefined, null, "2026-12-20", 7]) {                                        /* 목록이 없는 대답: 그대로 둠 */
      e.reply = (a) => ({ payload: logPage(a, { more: { dates } }) });
      await e.click("logs-go");
      assert(same(dsel.kids, k1) && e.rows().length === 200, String(dates));
    }
    /* 다른 종류의 대답에 실린 날짜는 그 종류 것만 바꿈 (지금 고른 종류의 칸은 그대로) → 그 종류로 바꾸면 보임 · 거기 없는 날짜를 골라 뒀으면 '모든 날짜'로 */
    e.reply = (a) => ({ payload: logPage(a, { more: { kind: "events", dates: ["2026-12-19"] } }) });
    await e.click("logs-go");
    assert(same(dsel.kids, k1));
    e.held = [];
    e.els["logs-kind"].value = "events"; e.els["logs-kind"].fire("change"); await e.flush();
    assert.deepStrictEqual([e.opts("logs-date"), dsel.value, e.args().date], [[["", "모든 날짜 (1일)"], ["2026-12-19", "2026-12-19"]], "", ""]);
    e.held.shift()(); await e.flush(); e.held = null;
    /* 고른 날짜의 파일이 사라짐: 다음 조건부터 '모든 날짜' */
    await e.pick("logs-date", "2026-12-19");
    e.reply = (a) => ({ payload: logPage(a, { total: 0, more: { dates: ["2026-12-18"] } }) });
    await e.click("logs-go");
    assert.deepStrictEqual([e.opts("logs-date"), dsel.value], [[["", "모든 날짜 (1일)"], ["2026-12-18", "2026-12-18"]], ""]);
    await e.click("logs-go");
    assert.strictEqual(e.args().date, "");
  }

  /* ㉕-2 원본 내려받기 save() — 지금 고른 조건(찾은 글 · 날짜 · 기기 · 순서)에 맞는 줄 전부를 get_logs(full, 2000줄씩)로 이어 받아 한 파일로.
     fullReply = 서버 흉내: all = 조건에 맞는 줄 전부 ({칸: 값}), cut[offset] = 그 쪽에서 응답이 커서 덜 주는 줄 수(truncated), total = 서버가 말하는 줄 수 */
  const fullReply = (all, o) => (a) => {
    if (!a.kind) return { payload: LOG_KINDS() };
    if (!a.full) return { payload: logPage(a) };
    const lim = Math.min(a.limit, 2000), n = Math.min(lim, (o && o.cut && o.cut[a.offset]) || lim), part = all.slice(a.offset, a.offset + n), columns = (o && o.base ? o.base : ["time", "dev_eui", "seq", "내용"]).slice();
    for (const r of part) for (const k in r) if (!columns.includes(k)) columns.push(k);
    return { payload: { ok: true, kind: a.kind, label: "L", form: (o && o.form) || "csv", columns, rows: part.map((r) => columns.map((c) => (r[c] === undefined ? "" : r[c]))), total: o && o.total !== undefined ? o.total : all.length,
      offset: a.offset, limit: lim, truncated: part.length < Math.min(lim, all.length - a.offset), dates: logPage(a).dates, files: 1, full: true } };
  };
  const FULL0 = { limit: 2000, full: true, kind: "min_lte", date: "", q: "", dev_eui: "", newest_first: false };   /* 순서 칸과 상관없이 늘 옛 줄부터 (받는 사이 새 줄이 붙어도 번호가 안 밀리게) */
  const big = Array.from({ length: 4500 }, (_, i) => Object.assign({ time: "2026-12-18 10:00:00", dev_eui: EUI1, seq: String(i), "내용": i === 7 ? "쉼표, \"따옴표\"\n줄바꿈" : "값 " + i }, i >= 3500 ? { "+1": "덤 " + i } : {}));
  {
    /* 여러 쪽: 0 (2000줄) → 2000 (응답이 커서 1500줄만) → 3500 (1000줄 · 칸 하나가 더 있음 '+1') → 끝. 칸은 쪽들의 합집합 · 앞 쪽 줄의 없는 칸은 빈 칸 */
    const e = logsEnv(); await e.open();
    e.reply = fullReply(big, { cut: { 2000: 1500 } });
    await e.click("logs-next");
    const before = [e.rows(), e.count(), e.nav(), e.pill()[1]];
    assert.deepStrictEqual([e.els["logs-save"].disabled, e.smsg(), e.fulls()], [false, ["", undefined], []]);
    e.els["logs-q"].value = "치기만 하고 안 찾은 글";                                                    /* 찾기 칸에 쳐 두기만 한 글은 조건이 아님 */
    await e.click("logs-save");
    assert.deepStrictEqual(e.fulls(), [0, 2000, 3500].map((offset) => Object.assign({ offset }, FULL0)));   /* 보던 쪽(200번째부터 200줄)과 상관없이 처음부터 전부 */
    for (const c of e.calls.slice(-3)) assert.deepStrictEqual([c.server, c.tool, c.opts], ["host:gasmeter-lora", "get_logs", { cache: { refresh: true } }]);
    assert.deepStrictEqual([e.uses, e.saved.length, Object.keys(e.saved[0]).sort()], [["downloads"], 1, ["data", "filename"]]);
    assert(/^로그_min_lte_전체_\d{4}\.csv$/.test(e.saved[0].filename), e.saved[0].filename);
    const data = e.saved[0].data, cols5 = ["time", "dev_eui", "seq", "내용", "+1"], table = csvParse(data.slice(1));
    assert.strictEqual(data[0], "\ufeff");
    assert.deepStrictEqual([table.length, table[0]], [4501, cols5]);
    assert.deepStrictEqual(table.slice(1).map((r) => r[2]), big.map((r) => r.seq));                    /* 받은 차례 그대로 · 겹치거나 빠진 줄 없음 (덜 받은 쪽 뒤는 받은 줄 수만큼만 나아감) */
    assert.deepStrictEqual([table[1], table[8], table[3500], table[3501], table[4500]], [
      ["2026-12-18 10:00:00", EUI1, "0", "값 0", ""], ["2026-12-18 10:00:00", EUI1, "7", "쉼표, \"따옴표\"\n줄바꿈", ""], ["2026-12-18 10:00:00", EUI1, "3499", "값 3499", ""],
      ["2026-12-18 10:00:00", EUI1, "3500", "값 3500", "덤 3500"], ["2026-12-18 10:00:00", EUI1, "4499", "값 4499", "덤 4499"]]);
    assert.strictEqual(data, LF.logsFile("csv", cols5, big));
    assert.deepStrictEqual([e.smsg(), e.els["logs-save"].disabled], [["4,500줄 저장함 (옛 줄부터)", undefined], false]);
    assert.deepStrictEqual([e.rows(), e.count(), e.nav(), e.pill()[1]], before);                       /* 표 · 쪽은 안 건드림 */
    /* 그 뒤의 보통 찾기 · 쪽 넘기기는 full 을 안 보냄 */
    e.els["logs-q"].value = "";
    const n = e.calls.length;
    await e.click("logs-go"); await e.click("logs-next"); await e.pick("logs-limit", "500"); await e.click("logs-prev");
    assert.deepStrictEqual(e.calls.slice(n).map((c) => ["full" in c.args, c.args.limit]), [[false, 200], [false, 200], [false, 500], [false, 500]]);
    /* 고른 조건 그대로: 종류 · 날짜 · 기기 · 찾은 글 (보던 쪽 · 한 번에 볼 줄 수 · 순서는 안 따름) → 파일 이름에도 */
    e.app.onPayload({ devices: { [EUI1]: { name: "gasmeter-pcb3-3-01" } } });
    await e.pick("logs-kind", "events"); await e.pick("logs-date", "2026-12-17"); await e.pick("logs-dev", EUI1); await e.pick("logs-limit", "100");
    e.els["logs-q"].value = " BOOT 시계 "; await e.key("Enter"); await e.click("logs-next");
    assert.strictEqual(e.args().newest_first, true);                                                  /* 표는 새 줄부터 보는 중 */
    e.reply = fullReply(big.slice(0, 3));
    await e.click("logs-save");
    assert.deepStrictEqual(e.fulls().slice(3), [{ offset: 0, limit: 2000, full: true, kind: "events", date: "2026-12-17", q: "BOOT 시계", dev_eui: EUI1, newest_first: false }]);
    assert(/^로그_events_2026-12-17_1a2b_BOOT-시계_\d{4}\.csv$/.test(e.saved[1].filename), e.saved[1].filename);
    assert.deepStrictEqual([e.saved.length, csvParse(e.saved[1].data.slice(1)).length, e.smsg()], [2, 4, ["3줄 저장함 (옛 줄부터)", undefined]]);
  }
  {
    /* 0줄: 저장 안 함 · 알림 */
    const e = logsEnv(); await e.open();
    e.reply = fullReply([]);
    await e.click("logs-save");
    assert.deepStrictEqual([e.fulls(), e.saved, e.smsg(), e.els["logs-save"].disabled], [[Object.assign({ offset: 0 }, FULL0)], [], ["조건에 맞는 줄이 없음", "bad"], false]);
    e.reply = fullReply(big.slice(0, 2));                                                             /* 다시 받으면 알림 색이 풀림 */
    await e.click("logs-save");
    assert.deepStrictEqual([e.saved.length, e.smsg()], [1, ["2줄 저장함 (옛 줄부터)", undefined]]);
    /* 줄이 너무 많음(상한 300,000 넘음): 첫 쪽에서 멈춤 · 저장 안 함 */
    e.reply = fullReply(big.slice(0, 2000), { total: LF.LOGS_SAVE_MAX + 1 });
    let n = e.fulls().length;
    await e.click("logs-save");
    assert.deepStrictEqual([e.fulls().length - n, e.saved.length, e.smsg(), e.els["logs-save"].disabled], [1, 1, ["줄이 너무 많음 (300,001줄) — 날짜나 찾을 글로 줄일 것", "bad"], false]);
    /* 딱 상한(300,000)은 받음 · 서버가 빈 쪽을 주면 거기서 끝 (끝없이 안 돎) — 받은 데까지만 저장하고 일부라고 알림 */
    e.reply = fullReply(big.slice(0, 2000), { total: LF.LOGS_SAVE_MAX });
    n = e.fulls().length;
    await e.click("logs-save");
    assert.deepStrictEqual([e.fulls().slice(n).map((a) => a.offset), e.saved.length, csvParse(e.saved[1].data.slice(1)).length, e.smsg()], [[0, 2000], 2, 2001, ["2,000줄 저장함 (옛 줄부터) — 조건에 맞는 300,000줄 가운데 일부만 받음", "bad"]]);   /* 다 못 받았으면 그렇게 알림 */
  }
  {
    /* 저장 창에서 취소(declined): 조용히 · 그 밖의 저장 오류는 알림 */
    const e = logsEnv(); await e.open();
    e.reply = fullReply(big.slice(0, 5));
    e.saveFail = { code: "declined" };
    await e.click("logs-save");
    assert.deepStrictEqual([e.saved, e.smsg(), e.els["logs-save"].disabled, e.fulls().length], [[], ["", undefined], false, 1]);
    e.saveFail = new Error("디스크가 꽉 참");
    await e.click("logs-save");
    assert.deepStrictEqual([e.saved, e.smsg(), e.els["logs-save"].disabled], [[], ["디스크가 꽉 참", "bad"], false]);
    e.saveFail = { code: "declined", message: "사용자가 취소" };
    await e.click("logs-save");
    assert.deepStrictEqual(e.smsg(), ["", undefined]);
    e.saveFail = null;
    await e.click("logs-save");
    assert.deepStrictEqual([e.saved.length, e.smsg()], [1, ["5줄 저장함 (옛 줄부터)", undefined]]);
    /* 저장을 못 하는 화면 (downloads 기능 없음 · window.claude 없음): 서버를 안 부르고 알림 */
    const n = e.calls.length;
    for (const breakIt of [() => { e.dl = null; }, () => { e.win.claude = { use: "함수 아님" }; }, () => { e.win.claude = undefined; }]) {
      breakIt();
      await e.click("logs-save");
      assert.deepStrictEqual([e.calls.length, e.saved.length, e.smsg(), e.els["logs-save"].disabled], [n, 1, ["이 화면에서는 파일 저장을 못 함", "bad"], false]);
    }
    assert.deepStrictEqual([e.rows().length, e.pill()[1]], [200, "live"]);                             /* 내려받기 오류는 표를 안 건드림 */
  }
  {
    /* 받다가 서버 오류: 저장 안 함 · 까닭을 알림 · 표는 그대로 */
    const e = logsEnv(); await e.open();
    const ok = fullReply(big);
    e.reply = (a) => (a.full && a.offset === 2000 ? { payload: { ok: false, error: "읽다가 오류" } } : ok(a));
    await e.click("logs-save");
    assert.deepStrictEqual([e.fulls().map((a) => a.offset), e.saved, e.smsg(), e.els["logs-save"].disabled, e.rows().length, e.pill()[1]], [[0, 2000], [], ["읽다가 오류", "bad"], false, 200, "live"]);
    e.reply = (a) => { if (a.full) throw { code: "tool_not_found" }; return ok(a); };
    await e.click("logs-save");
    assert.deepStrictEqual([e.saved, e.smsg()], [[], ["계량기 서버에 기록 도구(get_logs)가 아직 없음 — Claude 앱을 다시 켜야 새 도구가 뜸", "bad"]]);
    e.reply = (a) => (a.full ? { payload: "글" } : ok(a));
    await e.click("logs-save");
    assert.deepStrictEqual([e.saved, e.smsg()], [[], ["응답 형식이 예상과 다름", "bad"]]);
  }
  {
    /* 받는 동안: 단추가 꺼짐 · 또 눌러도 한 벌만 · 진행 글 · 그 사이 보통 찾기는 그대로 됨 (full 없이) */
    const e = logsEnv(); await e.open();
    e.reply = fullReply(big); e.held = [];
    e.els["logs-save"].fire("click"); await e.flush();
    assert.deepStrictEqual([e.held.length, e.els["logs-save"].disabled, e.nav(), e.fulls().length], [1, true, [false, true, true, false], 1]);
    e.els["logs-save"].fire("click"); e.els["logs-save"].fire("click"); await e.flush();
    assert.deepStrictEqual([e.held.length, e.fulls().length, e.uses], [1, 1, ["downloads"]]);
    e.held.shift()(); await e.flush();
    assert.deepStrictEqual([e.smsg(), e.held.length, e.fulls().map((a) => a.offset)], [["받는 중 2,000 / 4,500줄", undefined], 1, [0, 2000]]);
    e.els["logs-go"].fire("click"); await e.flush();
    assert.deepStrictEqual([e.held.length, e.args()], [2, LOG_Q0]);
    e.held.shift()(); await e.flush();                                                               /* 내려받기 둘째 쪽 */
    e.held.shift()(); await e.flush();                                                               /* 찾기의 대답 */
    assert.deepStrictEqual([e.smsg()[0], e.rows().length, e.nav(), e.els["logs-save"].disabled, e.saved.length], ["받는 중 4,000 / 4,500줄", 200, [false, true, true, false], true, 0]);
    e.held.shift()(); await e.flush();
    assert.deepStrictEqual([e.held.length, e.saved.length, e.smsg(), e.els["logs-save"].disabled], [0, 1, ["4,500줄 저장함 (옛 줄부터)", undefined], false]);
    assert.strictEqual(e.saved[0].data, LF.logsFile("csv", ["time", "dev_eui", "seq", "내용", "+1"], big));
  }
  {
    /* 받는 사이 기록이 늘어남 (12/18 검수: 새 줄부터 받으면 쪽 사이에 줄이 겹치고 맨 새 줄이 빠짐) — 순서 칸이 무엇이든 옛 줄부터 받으므로 번호가 안 밀림: 겹침 · 빠짐 없이 새 줄까지.
       서버 흉내: 부를 때마다 그때의 기록에서, newest_first 면 뒤집어 offset 을 셈 */
    for (const order of ["new", "old"]) {
      const store = Array.from({ length: 4000 }, (_, i) => ({ time: "2026-12-18 10:00:00", dev_eui: EUI1, seq: String(i), "내용": "값 " + i }));
      const add = (n) => { for (let k = 0; k < n; k++) store.push({ time: "2026-12-18 11:00:00", dev_eui: EUI1, seq: String(store.length), "내용": "새 줄" }); };
      const e = logsEnv(); await e.open();
      await e.pick("logs-order", order);
      let nth = 0;
      e.reply = (a) => { if (!a.full) return fullReply([])(a); nth++; if (nth === 2) add(3); if (nth === 3) add(2); return fullReply(a.newest_first ? store.slice().reverse() : store)(a); };
      await e.click("logs-save");
      assert.deepStrictEqual(e.fulls().map((a) => [a.offset, a.newest_first]), [[0, false], [2000, false], [4000, false]], order);
      const seqs = csvParse(e.saved[0].data.slice(1)).slice(1).map((r) => r[2]);
      assert.deepStrictEqual([seqs.length, new Set(seqs).size, store.length], [4005, 4005, 4005], order);
      assert.deepStrictEqual(seqs, store.map((r) => r.seq), order);                                    /* 시간 순 · 받는 사이 붙은 5줄까지 */
      assert.deepStrictEqual(e.smsg(), ["4,005줄 저장함 (옛 줄부터)", undefined], order);
    }
  }
  {
    /* jsonl · 글 로그: 서버가 full 일 때 '줄' 한 칸(원래 줄)으로 줌 → 그 줄 그대로 · 이름 끝은 .jsonl · .log */
    const lines = ['{"time":"2026-12-18 10:00:00","eui":"' + EUI1 + '","kind":13,"text":"켜짐, \\"전원\\""}', '{"time":"2026-12-18 11:00:00","kind":12}', "깨진 줄"].map((t) => ({ "줄": t }));
    for (const [kind, form, ext] of [["boot", "jsonl", "jsonl"], ["rx", "text", "log"]]) {
      const e = logsEnv(); await e.open();
      await e.pick("logs-kind", kind);
      e.reply = fullReply(lines, { form, base: ["줄"] });
      await e.click("logs-save");
      assert.deepStrictEqual(e.fulls(), [Object.assign({ offset: 0 }, FULL0, { kind })]);
      assert(new RegExp("^로그_" + kind + "_전체_\\d{4}\\." + ext + "$").test(e.saved[0].filename), e.saved[0].filename);
      assert.strictEqual(e.saved[0].data, lines.map((o) => o["줄"]).join("\n") + "\n");
      assert.deepStrictEqual(e.smsg(), ["3줄 저장함 (옛 줄부터)", undefined]);
    }
  }
  {
    /* mcp 없음: 단추가 꺼지고 눌러도 아무 일 없음 */
    const e = logsEnv(); e.app.init({ mcp: null, why: "공유받은 화면" }); e.app.show();
    assert.strictEqual(e.els["logs-save"].disabled, true);
    await e.click("logs-save");
    assert.deepStrictEqual([e.calls.length, e.uses, e.saved, e.smsg()], [0, [], [], ["", undefined]]);
    /* 내려받기 단추 · 알림 칸이 없는 화면(옛 틀): 나머지는 그대로 돎 */
    const e2 = logsEnv({ noSave: true }); await e2.open();
    await e2.click("logs-next"); await e2.pick("logs-order", "old");
    e2.els["logs-q"].value = "boot"; await e2.key("Enter");
    assert.deepStrictEqual([e2.rows().length, e2.args(), e2.pill()[1], e2.nav()], [200, Object.assign({}, LOG_Q0, { q: "boot", newest_first: false }), "live", [false, true, true, false]]);
    const e3 = logsEnv({ noSave: true }); e3.app.init({ mcp: null, why: "까닭" });
    assert.deepStrictEqual(e3.rows(), [["까닭"]]);
    /* 알림 칸만 없는 화면: 내려받기는 됨 (0줄 · 오류 때도 안 멈춤) */
    const e4 = logsEnv({ noMsg: true }); await e4.open();
    e4.reply = fullReply(big.slice(0, 3)); await e4.click("logs-save");
    e4.reply = fullReply([]); await e4.click("logs-save");
    e4.saveFail = new Error("x"); e4.reply = fullReply(big.slice(0, 3)); await e4.click("logs-save");
    assert.deepStrictEqual([e4.saved.length, e4.fulls().length, e4.els["logs-save"].disabled], [1, 3, false]);
  }
  /* 이 파일의 모든 호출: full 은 내려받기에서만 (2000줄씩) · 보통 찾기는 full 열쇠 없이 500줄까지 */
  assert(LOG_ALL_CALLS.length > 150 && LOG_ALL_CALLS.some((a) => a.full) && LOG_ALL_CALLS.some((a) => a.kind && !("full" in a)));
  for (const a of LOG_ALL_CALLS) {
    if ("full" in a) assert.deepStrictEqual([a.full, a.limit, Object.keys(a).sort()], [true, 2000, ["date", "dev_eui", "full", "kind", "limit", "newest_first", "offset", "q"]]);
    else if (Object.keys(a).length) assert.deepStrictEqual([a.limit <= 500, Object.keys(a).sort()], [true, ["date", "dev_eui", "kind", "limit", "newest_first", "offset", "q"]]);
  }
})().then(() => { assert.strictEqual(logRejects, 0); console.log("모두 통과 (판 3개 · 탭 · 찾을 글 강조 · 로그 탭 · 원본 내려받기)"); }, (e) => { console.error(e); process.exitCode = 1; });
