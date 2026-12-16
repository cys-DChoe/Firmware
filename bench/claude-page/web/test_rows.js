#!/usr/bin/env node
/* 페이지 줄 합치기 · 묶음 판정 시험 (12/1 검수 c-5 · enBatch) — meter.tpl.html 에서 그 함수만 떼어 돌림.
 *   node bench/claude-page/web/test_rows.js
 * ① 한 POST 로 온 LTE 묶음 6줄(같은 rx_ms)이 한 줄로 뭉치지 않음 ② 같은 보고가 다른 길로 오면 한 줄 · 도착 시각이 붙은 판으로
 * ③ 시간당 LTE 1줄뿐이어도 묶음 빌드로 봄 (수신기 track.lte.hourly · 없으면 가진 1분 보고로) ④ 켜 둔 채 매분이면 아님 */
"use strict";
const fs = require("fs"), path = require("path"), assert = require("assert");
const src = fs.readFileSync(path.join(__dirname, "meter.tpl.html"), "utf8");
const cut = (a, b) => { const i = src.indexOf(a), j = src.indexOf(b, i); assert(i >= 0 && j > i, "못 찾음: " + a); return src.slice(i, j); };
const merge = cut("  const rowKey", "  /* 서버 · 공유 문서의");
const batch = cut("  const EN_BATCH_GAP_MS", "  const fmtDT");
const state = { dev: null };
const { mergeRows, enBatch } = new Function("state", merge + batch + "\nreturn { mergeRows, enBatch };")(state);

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
console.log("모두 통과 (줄 합치기 · 묶음 판정)");
