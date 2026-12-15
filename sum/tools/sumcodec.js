// SUM 블루투스 규약 · 기록 풀기 — 수집 웹 페이지용 (펌웨어 sum/core/sumrec.h · sumproto.h 와 같은 형식)
// 브라우저(Web Bluetooth 의 DataView)와 node 둘 다에서 씀. 명령 만들기도 여기 있음.

export const SUM_SERVICE = "5a6d0001-8f3c-4b8e-9a51-53554d000000";
export const SUM_STATUS = "5a6d0002-8f3c-4b8e-9a51-53554d000000";
export const SUM_COMMAND = "5a6d0003-8f3c-4b8e-9a51-53554d000000";
export const SUM_DATA = "5a6d0004-8f3c-4b8e-9a51-53554d000000";
const TC_FAIL = 32767;

const dv = (b) => (b instanceof DataView ? b : new DataView(b.buffer ?? b, b.byteOffset ?? 0, b.byteLength));

export function decodeRec(b, off = 0) {
  const v = dv(b);
  const st = v.getUint8(off + 7);
  if (st & 0x80) return null;
  const tc = v.getInt16(off + 4, true);
  return {
    time_s: v.getUint32(off, true),
    tc_c: tc === TC_FAIL ? null : tc / 10,
    tc_raw: tc,
    board_c: v.getInt8(off + 6),
    batt_mv: 2000 + (st & 0x1f) * 50,
    tc_open: !!(st & 0x20),
    time_unset: !!(st & 0x40),
  };
}

export function decodeStatus(b) {
  const v = dv(b);
  if (v.byteLength !== 36) throw new Error("상태는 36 B");
  const fw = v.getUint16(2, true);
  let dev = "";
  for (let i = 4; i < 12; i++) dev += v.getUint8(i).toString(16).padStart(2, "0");
  const flags = v.getUint8(34);
  return {
    proto: v.getUint8(0), format: v.getUint8(1), fw: `${fw >> 8}.${fw & 0xff}`, device_id: dev,
    log_id: v.getUint32(12, true), device_time: v.getUint32(16, true), oldest_seq: v.getUint32(20, true),
    next_seq: v.getUint32(24, true), ack_next: v.getUint32(28, true), batt_mv: v.getUint16(32, true),
    time_unset: !!(flags & 1), sending: !!(flags & 2),
  };
}

// 묶음 → [{seq, rec}] (rec = null 이면 없는 번호)
export function decodeChunk(b) {
  const v = dv(b);
  if (v.byteLength < 4 || (v.byteLength - 4) % 8) throw new Error("묶음 = 4 B + 8 B × n");
  const first = v.getUint32(0, true);
  const out = [];
  for (let i = 0; i * 8 + 4 < v.byteLength; i++) out.push({ seq: first + i, rec: decodeRec(v, 4 + i * 8) });
  return out;
}

const u32 = (v, x) => { v[0] = x & 0xff; v[1] = (x >>> 8) & 0xff; v[2] = (x >>> 16) & 0xff; v[3] = (x >>> 24) & 0xff; };
export function cmdSetTime(unix) { const b = new Uint8Array(5); b[0] = 1; u32(b.subarray(1), unix); return b; }
export function cmdRange(first, count) { const b = new Uint8Array(9); b[0] = 2; u32(b.subarray(1), first); u32(b.subarray(5), count); return b; }
export function cmdAck(next) { const b = new Uint8Array(5); b[0] = 3; u32(b.subarray(1), next); return b; }
export function cmdBeep(n) { return new Uint8Array([4, n]); }
export function cmdStop() { return new Uint8Array([5]); }
