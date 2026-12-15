// node sum/tools/sumcodec_selftest.mjs build.nosync/sum/vectors.txt — C 가 묶은 바이트를 JS 로 풀어 맞대 봄
import { readFileSync } from "node:fs";
import * as c from "./sumcodec.js";

const hex = (h) => Uint8Array.from(h.match(/../g).map((x) => parseInt(x, 16)));
const eq = (a, b, m) => { if (a !== b) throw new Error(`${m}: ${a} ≠ ${b}`); };
let n = 0;
for (const ln of readFileSync(process.argv[2], "utf8").trim().split("\n")) {
  const [k, h, ...w] = ln.split(/\s+/);
  const b = hex(h);
  if (k === "rec") {
    const r = c.decodeRec(b);
    const [t, tc, board, batt, opn, unset] = w.map(Number);
    eq(r.time_s, t, "시각"); eq(r.tc_raw, tc, "열전대"); eq(r.board_c, board, "보드"); eq(r.batt_mv, batt, "전지");
    eq(r.tc_open, !!opn, "끊김"); eq(r.time_unset, !!unset, "시각 미확정");
  } else if (k === "status") {
    const s = c.decodeStatus(b);
    eq(s.next_seq, 2104, "다음 번호"); eq(s.ack_next, 2000, "확인"); eq(s.log_id, 0x1234abcd, "log_id");
    eq(s.device_id, "0102030405060708", "device_id"); eq(s.batt_mv, 2987, "전지"); eq(s.time_unset, true, "표시");
  } else if (k === "chunk") {
    const ch = c.decodeChunk(b);
    eq(ch.length, 4, "건수"); eq(ch[3].rec, null, "없는 번호"); eq(ch[1].rec.time_s, 1060, "시각");
  }
  n++;
}
eq(Array.from(c.cmdRange(510, 16)).join(","), "2,254,1,0,0,16,0,0,0", "범위 명령");   // C 시험의 바이트와 같음
eq(Array.from(c.cmdSetTime(0x6b1b5a80)).join(","), "1,128,90,27,107", "시각 명령");
console.log(`  JS 풀기 대조: ${n}개 + 명령 2개 통과`);
