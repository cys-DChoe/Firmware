// ChirpStack 코덱(bench/nucleo_lora/chirpstack_codec.js)을 맥 시험 벡터와 맞대 봄 — tests/host/run.sh 가 node 가 있으면 돌림
// node tools/codec_selftest.js <코덱 js> <cal_vectors.txt> [report_vectors.txt]
//   (11/24 포트 4 교정값 보고 · 11/25 포트별 SDP810 보정 표시 · 12/1 1분 보고 v3)
var fs = require("fs");
eval(fs.readFileSync(process.argv[2], "utf8"));
var bad = 0, n = 0;
function hexBytes(hex) { var o = []; for (var i = 0; i < hex.length; i += 2) { o.push(parseInt(hex.substr(i, 2), 16)); } return o; }
function near(got, want, tol) { return (want !== want) ? got === null : (got !== null && Math.abs(got - want) <= tol + 1e-9); }
if (process.argv[4]) {
  // test_report.c 벡터: 1분 보고 (16진|순번|시각|누적|유량|정압|차압|온도|대기압|셀|비트|SDP|DS18B20|함체|실제 부피)
  fs.readFileSync(process.argv[4], "utf8").split("\n").forEach(function (line) {
    if (!line || line.indexOf("C:") === 0) { return; }
    if (line.indexOf("E:") === 0) {   // 이벤트 기록 (12/1): 16진|종류|순번|시작|길이|표준 원값|실제 원값 (0.1 L, 4294967295 = 넘침)
      var e = line.slice(2).split("|"), re = decodeUplink({ fPort: 9, bytes: hexBytes(e[0]) });
      n++;
      if (re.errors) { bad++; console.log("  FAIL 코덱 이벤트 오류 " + re.errors + " (" + e[0] + ")"); return; }
      var ov = function (v) { return +v === 4294967295 ? null : +v / 10; };
      [[re.data.kind, +e[1]], [re.data.event_seq, +e[2]], [re.data.start_unix, +e[3]], [re.data.dur_s, +e[4]],
       [re.data.std_l, ov(e[5])], [re.data.act_l, ov(e[6])]].forEach(function (c, k) {
        n++;
        if (c[0] !== c[1] && !(c[0] !== null && c[1] !== null && Math.abs(c[0] - c[1]) < 1e-6)) {
          bad++; console.log("  FAIL 코덱 이벤트 칸 " + k + ": " + c[0] + " / C " + c[1]);
        }
      });
      return;
    }
    var p = line.split("|"), b = hexBytes(p[0]);
    var r = decodeUplink({ fPort: 1, bytes: b });
    n++;
    if (r.errors) { bad++; console.log("  FAIL 코덱 오류 " + r.errors + " (" + p[0] + ")"); return; }
    var d = r.data;
    var fl = 0;   // 비트 이름 → 숫자로 되돌려 C 값과 맞댐 (12/1 검수: 유량 · 온도 · 대기압 · 셀 · 비트도 대조)
    d.flags.forEach(function (name) { fl |= 1 << FLAGS.indexOf(name); });
    [[d.seq, +p[1], 0], [d.unix_s, +p[2], 0], [d.total_nm3, +p[3], 0.00005], [d.flow_nm3h, +p[4], 0.0005],
     [d.static_pa, +p[5], 0.5], [d.dp_pa, +p[6], 0.025], [d.gas_temp_c, +p[7], 0.05], [d.patm_pa, +p[8], 0.5],
     [d.batt_v * 1000, +p[9], 5], [fl, +p[10], 0], [d.version, b.length === 28 ? 2 : 3, 0],
     [d.sdp810_pa, parseFloat(p[11]), 0.01], [d.ds18b20_c, parseFloat(p[12]), 0.005],
     [d.box_c, parseFloat(p[13]), 0.005], [d.total_m3, parseFloat(p[14]), 0.00005]].forEach(function (c, k) {
      n++;
      if (!near(c[0], c[1], c[2])) { bad++; console.log("  FAIL 코덱 1분 보고 칸 " + k + ": " + c[0] + " / C " + c[1]); }
    });
  });
}
fs.readFileSync(process.argv[3], "utf8").split("\n").forEach(function (line) {
  if (line.indexOf("K:") !== 0) { return; }
  var parts = line.slice(2).split("|");
  var hex = parts[0], bytes = [];
  for (var i = 0; i < hex.length; i += 2) { bytes.push(parseInt(hex.substr(i, 2), 16)); }
  var r = decodeUplink({ fPort: 4, bytes: bytes });
  n++;
  if (r.errors) { bad++; console.log("  FAIL 코덱 오류 " + r.errors); return; }
  var has = parseInt(parts[1], 10), set = 0;
  CAL_NAMES.forEach(function (name, k) { if (r.data.set_fields.indexOf(name) >= 0) { set |= 1 << k; } });
  if (set !== has) { bad++; console.log("  FAIL 코덱 넣은 칸 " + set + " / C " + has); }
  CAL_NAMES.forEach(function (name, k) {
    n++;
    var want = parseFloat(parts[2 + k]), got = r.data[name];
    if (Math.abs(got - want) > 1e-6 * Math.max(1, Math.abs(want)) + 1e-6) {
      bad++;
      console.log("  FAIL 코덱 " + name + ": " + got + " / C " + want);
    }
  });
});
// 1분 보고 포트별 SDP810 보정 표시 (11/25: 보드 1 · 벤치 0.3 = 9 는 보정함, 옛 벤치 8 은 안 함)
var rep = [2, 0, 1, 106, 250, 184, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 200, 125, 170, 0, 0, 128, 0, 128, 0];
[[1, true], [8, false], [9, true]].forEach(function (pc) {
  n++;
  var r = decodeUplink({ fPort: pc[0], bytes: rep });
  if (r.errors || r.data.sdp810_pressure_corrected !== pc[1]) {
    bad++;
    console.log("  FAIL 코덱 포트 " + pc[0] + " 보정 표시 " + (r.errors ? r.errors : r.data.sdp810_pressure_corrected));
  }
});
// 이벤트 기록 포트 9 (12/1): 표(COMMON 약속)를 보고 손으로 만든 16진 — tools/report_decode.py EVENT_VECTORS 와 같은 값
[["01010102692D4F800000012C00000BB800000C1C", { kind: 1, kind_name: "조리", event_seq: 258, start_unix: 0x692D4F80, dur_s: 300, end_unix: 0x692D4F80 + 300, std_l: 300, act_l: 310 }],
 ["0104FFFF692D4F8000015180FFFFFFFFFFFFFFFF", { kind: 4, kind_name: "계량기 뒤 누설", event_seq: 65535, dur_s: 86400, std_l: null, act_l: null }],
 ["0102000000000000000000000000000000000000", { kind: 2, kind_name: "고갈", event_seq: 0, start_unix: 0, dur_s: 0, end_unix: 0, std_l: 0, act_l: 0 }],
 ["01038000FFFFFFF00000000F00000001FFFFFFFE", { kind: 3, kind_name: "방출", event_seq: 32768, start_unix: 0xFFFFFFF0, dur_s: 15, end_unix: 0xFFFFFFFF, std_l: 0.1, act_l: 429496729.4 }],
 ["0109000100000001000000010000000100000001", { kind: 9, kind_name: "모름", batt_missing: null }],
 // 배터리 없음 의심 · 돌아옴 (12/2)
 ["0105012C692D4F8000000258FFFFFFFFFFFFFFFF", { kind: 5, kind_name: "배터리 없음 의심", event_seq: 300, start_unix: 0x692D4F80, dur_s: 600, end_unix: 0x692D4F80 + 600, std_l: null, act_l: null, batt_missing: true }],
 ["0107012E692D4F800BB80C800CE403FFFFFFFFFF", { kind: 7, kind_name: "셀 문턱", event_seq: 302, start_unix: 0x692D4F80, dur_s: 0, end_unix: 0x692D4F80, std_l: null, act_l: null, batt_missing: null }],
 ["0106012D692D4F80000010A4FFFFFFFFFFFFFFFF", { kind: 6, kind_name: "배터리 돌아옴", event_seq: 301, start_unix: 0x692D4F80, dur_s: 4260, end_unix: 0x692D4F80 + 4260, std_l: null, act_l: null, batt_missing: false }]
].forEach(function (v) {
  var b = hexBytes(v[0]);
  var r = decodeUplink({ fPort: 9, bytes: b });
  n++;
  if (r.errors) { bad++; console.log("  FAIL 코덱 이벤트 오류 " + r.errors + " (" + v[0] + ")"); return; }
  Object.keys(v[1]).forEach(function (k) {
    n++;
    var g = r.data[k], w = v[1][k];
    if (g !== w && !(typeof w === "number" && g !== null && Math.abs(g - w) < 1e-6)) { bad++; console.log("  FAIL 코덱 이벤트 " + k + ": " + g + " / 표 " + w); }
  });
});
// 포트 9 거부 · 다른 길이는 벤치 0.3 1분 보고로 (19 B · 21 B · 형식 2 20 B)
[[19, 1, true], [21, 1, true], [20, 2, true]].forEach(function (c) {
  var b = []; for (var i = 0; i < c[0]; i++) { b.push(0); } b[0] = c[1];
  var r = decodeUplink({ fPort: 9, bytes: b });
  n++;
  if (!r.errors) { bad++; console.log("  FAIL 코덱 포트 9 " + c[0] + " B 형식 " + c[1] + " 를 거부 안 함"); }
});
// 포트 8 (Nucleo 벤치 기본) 은 20 B 도 이벤트로 안 풂 — 1분 보고로 보고 거부
n++;
if (!decodeUplink({ fPort: 8, bytes: hexBytes("01010102692D4F800000012C00000BB800000C1C") }).errors) { bad++; console.log("  FAIL 코덱 포트 8 이 20 B 를 받음"); }
console.log("  코덱 풀기 대조: " + (n - bad) + " / " + n + " 통과");
process.exit(bad ? 1 : 0);
