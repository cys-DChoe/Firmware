// ChirpStack 코덱(bench/nucleo_lora/chirpstack_codec.js)을 맥 시험 벡터와 맞대 봄 — tests/host/run.sh 가 node 가 있으면 돌림
// node tools/codec_selftest.js <코덱 js> <cal_vectors.txt> [report_vectors.txt]
//   (11/24 포트 4 교정값 보고 · 11/25 포트별 SDP810 보정 표시 · 12/1 1분 보고 v3 · 12/17 교정값 보고 형식 2 · 이벤트 종류 8–14)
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
    if (/^[SZL]:/.test(line)) {   // 12/17 이벤트 종류 8–11 (test_report.c): 값은 C 에 넣은 그대로 · 없음 = nan
      var q = line.slice(2).split("|"), rz = decodeUplink({ fPort: 9, bytes: hexBytes(q[0]) });
      n++;
      if (rz.errors) { bad++; console.log("  FAIL 코덱 이벤트 오류 " + rz.errors + " (" + q[0] + ")"); return; }
      var f = q.slice(1).map(parseFloat), z = rz.data, cl = function (v) { return Math.max(-327.67, Math.min(327.67, v)); }, cs;
      if (line[0] === "S") {        // 종류|순번|시작|길이|HSC|SDP810|쓰는 센서 · 까닭|단계
        cs = [[z.kind, f[0], 0], [z.event_seq, f[1], 0], [z.start_unix, f[2], 0], [z.dur_s, f[3], 0], [z.sens.dp_hsc_pa, cl(f[4]), 0.005],
              [z.sens.dp_sdp_pa, cl(f[5]), 0.005], [f[0] === 8 ? z.sens.used : z.sens.why, f[6], 0], [z.sens.phase, f[7], 0]];
      } else if (line[0] === "Z") { // 순번|시각|앞|지금|방법|결과|SDP810|잰 값|흔들림|누가
        cs = [[z.kind, 10, 0], [z.event_seq, f[0], 0], [z.start_unix, f[1], 0], [z.zero.old_pa, cl(f[2]), 0.005], [z.zero.new_pa, cl(f[3]), 0.005],
              [z.zero.method, f[4], 0], [z.zero.result, f[5], 0], [z.zero.sdp_pa, cl(f[6]), 0.005], [z.zero.meas_pa, cl(f[7]), 0.005],
              [z.zero.spread_pa, Math.min(25.4, f[8]), 0.05], [z.zero.by, f[9], 0]];
      } else {                      // 순번|시각|바뀐 칸|칸|온 길|앞 값|새 값
        cs = [[z.kind, 11, 0], [z.event_seq, f[0], 0], [z.start_unix, f[1], 0], [z.cal.changed, f[2], 0], [z.cal.field, f[3], 0],
              [z.cal.via, f[4], 0], [z.cal.old, f[5], 1e-6], [z.cal["new"], f[6], 1e-6]];
      }
      cs.forEach(function (c, k) {
        n++;
        if (!near(c[0], c[1], c[2])) { bad++; console.log("  FAIL 코덱 이벤트 " + line[0] + " 칸 " + k + ": " + c[0] + " / C " + c[1] + " (" + q[0] + ")"); }
      });
      return;
    }
    if (/^[TBN]:/.test(line)) {   // 12/17 이벤트 종류 12–14 (test_report.c): 정수 값은 C 에 넣은 그대로
      var q2 = line.slice(2).split("|"), r2 = decodeUplink({ fPort: 9, bytes: hexBytes(q2[0]) });
      n++;
      if (r2.errors) { bad++; console.log("  FAIL 코덱 이벤트 오류 " + r2.errors + " (" + q2[0] + ")"); return; }
      var g = q2.slice(1).map(Number), w = r2.data, c2;
      if (line[0] === "T") {        // 순번|앞|새|안 맞춘 시계|온 길
        c2 = [[w.kind, 12], [w.event_seq, g[0]], [w.start_unix, g[2]], [w.dur_s, 0], [w.clock.old_unix, g[1]], [w.clock.new_unix, g[2]],
              [w.clock.step_s, g[2] - g[1]], [w.clock.unsynced_before, !!g[3]], [w.clock.via, g[4]]];
      } else if (line[0] === "B") { // 순번|시각|까닭|켠 까닭|코드|이어진 수|표시 비트|표식 이어진 수|주소|판
        c2 = [[w.kind, 13], [w.event_seq, g[0]], [w.start_unix, g[1]], [w.boot.reason, g[2]], [w.boot.boot_cause, g[3]], [w.boot.periodic, g[2] === 6],
              [w.boot.fault_code, g[4]], [w.boot.abnormal_streak, Math.min(g[5], 255)], [w.boot.lte_mark, !!(g[6] & 1)],
              [w.boot.lte_mark_counted, !!(g[6] & 2)], [w.boot.ring_dead, !!(g[6] & 4)], [w.boot.ota_trial, !!(g[6] & 8)],
              [w.boot.lte_mark_run, Math.min(g[7], 15)], [w.boot.fault_pc, g[8]], [w.boot.fw_version, g[9]]];
      } else {                      // 순번|시각|실패|이어진 실패|단계|표시|결과|데이터|오류|신호|켜 둔 초
        var nf = g[6] === 255;
        c2 = [[w.kind, 14], [w.event_seq, g[0]], [w.start_unix, g[1]], [w.lte.fails, Math.min(g[2], 65535)], [w.lte.streak, Math.min(g[3], 255)],
              [w.lte.backoff_step, g[4]], [w.lte.periodic, !!(g[5] & 0x10)], [w.lte.backoff_on, !!(g[5] & 0x20)], [w.lte.udp, !!(g[5] & 0x40)],
              [w.lte.last_code, nf ? null : g[6]], [w.lte.last_data, nf ? null : g[7]], [w.lte.last_err, nf ? null : g[8]], [w.lte.csq, g[9]],
              [w.lte.on_s, Math.min(g[10], 65535)]];
      }
      c2.forEach(function (c, k) {
        n++;
        if (c[0] !== c[1]) { bad++; console.log("  FAIL 코덱 이벤트 " + line[0] + " 칸 " + k + ": " + c[0] + " / C " + c[1] + " (" + q2[0] + ")"); }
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
  // 12/17 형식 2: 16진|넣은 칸|칸 01–0E 값 14개|지금 영점(없으면 nan)|영점 출처
  var has = parseInt(parts[1], 10), set = 0;
  CAL_NAMES.forEach(function (name, k) { if (r.data.set_fields.indexOf(name) >= 0) { set |= 1 << k; } });
  if (set !== has || r.data.format !== 2) { bad++; console.log("  FAIL 코덱 넣은 칸 " + set + " · 형식 " + r.data.format + " / C " + has + " · 2"); }
  CAL_NAMES.forEach(function (name, k) {
    n++;
    var want = parseFloat(parts[2 + k]), got = r.data[name];
    var tol = name === "sdp_c_re_min" ? 0.5 : name === "q_start_m3h" ? 0.00005 : 1e-6 * Math.max(1, Math.abs(want)) + 1e-6;
    if (got === null || Math.abs(got - want) > tol) {
      bad++;
      console.log("  FAIL 코덱 " + name + ": " + got + " / C " + want);
    }
  });
  n += 2;
  if (!near(r.data.zero_pa, parseFloat(parts[2 + CAL_NAMES.length]), 0.005)) { bad++; console.log("  FAIL 코덱 영점 " + r.data.zero_pa + " / C " + parts[2 + CAL_NAMES.length]); }
  if (r.data.zero_src !== parseInt(parts[3 + CAL_NAMES.length], 10)) { bad++; console.log("  FAIL 코덱 영점 출처 " + r.data.zero_src + " / C " + parts[3 + CAL_NAMES.length]); }
});
// 교정값 보고 손으로 만든 16진 (12/17) — tools/report_decode.py CAL_VECTORS 와 같은 값: 옛 형식 1 (34 B) 도 그대로 풀림 · 형식 2 (51 B)
var CAL8 = "3F733333C316000044E1000040833333418000004152E148435C000041D9D2F2";
[["0109" + CAL8, { format: 1, c_re_a: 0.95, c_re_b: -150, c_re_min: 1800, throat_mm: 4.1, molar_gmol: 27.228, sdp_c_re_a: null, q_start_m3h: null,
                    flow_src: null, zero_mode: null, zero_pa: null, zero_src: null }, ["c_re_a", "throat_mm"]],
 ["023009" + CAL8 + "3F6FCC3AC3068CCD06EE07D0320D0163", { format: 2, c_re_a: 0.95, throat_mm: 4.1, sdp_c_re_a: 0.93671, sdp_c_re_b: -134.55, sdp_c_re_min: 1774,
                    q_start_m3h: 0.2, flow_src: 2, zero_mode: 13, zero_pa: 3.55, zero_src: 3 }, ["c_re_a", "throat_mm", "flow_src", "zero_mode"]],
 ["020000" + CAL8 + "3F6FCC3AC3068CCD06EE0000000F8000", { format: 2, q_start_m3h: 0, flow_src: 0, zero_mode: 15, zero_pa: null, zero_src: 0 }, []]
].forEach(function (v) {
  var r = decodeUplink({ fPort: 4, bytes: hexBytes(v[0]) });
  n++;
  if (r.errors) { bad++; console.log("  FAIL 코덱 교정값 오류 " + r.errors + " (" + v[0] + ")"); return; }
  Object.keys(v[1]).forEach(function (k) {
    n++;
    var g = r.data[k], w = v[1][k];
    if (g !== w && !(typeof w === "number" && g !== null && Math.abs(g - w) < 1e-5)) { bad++; console.log("  FAIL 코덱 교정값 " + k + ": " + g + " / 표 " + w); }
  });
  n++;
  if (r.data.set_fields.join() !== v[2].join()) { bad++; console.log("  FAIL 코덱 교정값 넣은 칸 " + r.data.set_fields + " / 표 " + v[2]); }
});
["0209" + CAL8, "013009" + CAL8 + "3F6FCC3AC3068CCD06EE07D0320D0163", "023009" + CAL8 + "3F6FCC3AC3068CCD06EE07D0320D01"].forEach(function (h) {
  n++;
  if (!decodeUplink({ fPort: 4, bytes: hexBytes(h) }).errors) { bad++; console.log("  FAIL 코덱 교정값 거부 안 함 (" + h.length / 2 + " B · 형식 " + h.substr(0, 2) + ")"); }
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
 ["0163000100000001000000010000000100000001", { kind: 99, kind_name: "모름", batt_missing: null, dur_s: 1 }],   // 12/17: 종류 9 는 이제 '차압 센서 둘 다 나쁨' → 모르는 종류는 99 로
 // 12/17 종류 8–11 (tools/report_decode.py EVENT_VECTORS 와 같은 16진)
 ["010801F4692D4F8000000E100FA00BB80301FFFF", { kind: 8, kind_name: "두 차압 센서 어긋남", event_seq: 500, dur_s: 3600, end_unix: 0x692D4F80 + 3600, std_l: null, act_l: null,
                                                "sens.dp_hsc_pa": 40, "sens.dp_sdp_pa": 30, "sens.used": 3, "sens.phase": 1 }],
 ["010901F5692D4F8000000000800080000500FFFF", { kind: 9, kind_name: "차압 센서 둘 다 나쁨", dur_s: 0, std_l: null, "sens.dp_hsc_pa": null, "sens.dp_sdp_pa": null, "sens.why": 5, "sens.phase": 0 }],
 ["010A01F6692D4F80800001630300FFEC01630401", { kind: 10, kind_name: "영점", event_seq: 502, dur_s: 0, end_unix: 0x692D4F80, std_l: null, "zero.old_pa": null, "zero.new_pa": 3.55,
                                                "zero.method": 3, "zero.result": 0, "zero.ok": true, "zero.sdp_pa": -0.2, "zero.meas_pa": 3.55, "zero.spread_pa": 0.4, "zero.by": 1 }],
 ["010A01F7692D4F80FF9CFF9C040204E28000FF03", { kind: 10, "zero.old_pa": -1, "zero.new_pa": -1, "zero.method": 4, "zero.result": 2, "zero.ok": false, "zero.sdp_pa": 12.5,
                                                "zero.meas_pa": null, "zero.spread_pa": null, "zero.by": 3 }],
 ["010B01F8692D4F80080101023F0000003F800000", { kind: 11, kind_name: "교정값 바뀜", dur_s: 0, std_l: null, "cal.changed": 0x0801, "cal.field": 1, "cal.field_name": "c_re_a", "cal.via": 2,
                                                "cal.old": 0.5, "cal.new": 1 }],
 ["010B01F9692D4F8000000001FFFFFFFFFFFFFFFF", { kind: 11, "cal.changed": 0, "cal.field": 0, "cal.field_name": null, "cal.via": 1, "cal.old": null, "cal.new": null }],
 // 12/17 종류 12–14 (tools/report_decode.py EVENT_VECTORS 와 같은 16진)
 ["010C01FE692D4F80386D44AC692D4F800102FFFF", { kind: 12, kind_name: "시계 맞춤", event_seq: 510, start_unix: 0x692D4F80, dur_s: 0, end_unix: 0x692D4F80, std_l: null, act_l: null,
                                                "clock.old_unix": 946685100, "clock.new_unix": 0x692D4F80, "clock.step_s": 817892052, "clock.unsynced_before": true, "clock.via": 2 }],
 ["010C01FF692D4F80692D4FA5692D4F800001FFFF", { kind: 12, "clock.old_unix": 0x692D4FA5, "clock.new_unix": 0x692D4F80, "clock.step_s": -37, "clock.unsynced_before": false, "clock.via": 1 }],
 ["010D0200692D4F8022000213000000006941F2A0", { kind: 13, kind_name: "켜짐", event_seq: 512, dur_s: 0, std_l: null, "boot.reason": 2, "boot.boot_cause": 2, "boot.periodic": false,
                                                "boot.fault_code": 0, "boot.abnormal_streak": 2, "boot.lte_mark": true, "boot.lte_mark_counted": true, "boot.ring_dead": false,
                                                "boot.ota_trial": false, "boot.lte_mark_run": 1, "boot.fault_pc": 0, "boot.fw_version": 0x6941F2A0 }],
 ["010D0201692D4F80360201040800C1A46941F2A0", { kind: 13, "boot.reason": 6, "boot.boot_cause": 3, "boot.periodic": true, "boot.fault_code": 2, "boot.abnormal_streak": 1,
                                                "boot.lte_mark": false, "boot.ring_dead": true, "boot.lte_mark_run": 0, "boot.fault_pc": 0x0800C1A4, "boot.fw_version": 0x6941F2A0 }],
 ["010E0202692D4F800005056300090003" + "11FF0474", { kind: 14, kind_name: "LTE 연결 요약", event_seq: 514, dur_s: 0, std_l: null, "lte.fails": 5, "lte.streak": 5, "lte.backoff_step": 3,
                                                "lte.backoff_h": 6, "lte.periodic": false, "lte.backoff_on": true, "lte.udp": true, "lte.last_code": 0, "lte.last_data": 9,
                                                "lte.last_err": 3, "lte.csq": 17, "lte.dbm": -79, "lte.on_s": 1140 }],
 ["010E0203692D4F8000000050FFFFFFFF" + "63FF0B40", { kind: 14, "lte.fails": 0, "lte.streak": 0, "lte.backoff_step": 0, "lte.backoff_h": 1, "lte.periodic": true, "lte.backoff_on": false,
                                                "lte.udp": true, "lte.last_code": null, "lte.last_data": null, "lte.last_err": null, "lte.csq": 99, "lte.dbm": null, "lte.on_s": 2880 }],
 ["010E0204692D4F8000010221F0000000" + "16FF005F", { kind: 14, "lte.fails": 1, "lte.streak": 2, "lte.backoff_step": 1, "lte.backoff_h": 2, "lte.backoff_on": true, "lte.udp": false,
                                                "lte.last_code": 0xF0, "lte.last_data": 0, "lte.last_err": 0, "lte.csq": 22, "lte.dbm": -69, "lte.on_s": 95 }],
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
    var kk = k.split("."), g = kk.length === 2 ? (r.data[kk[0]] || {})[kk[1]] : r.data[k], w = v[1][k];   // "sens.phase" 꼴은 묶음 안 값 (12/17)
    if (g !== w && !(typeof w === "number" && g !== null && g !== undefined && Math.abs(g - w) < 1e-6)) { bad++; console.log("  FAIL 코덱 이벤트 " + k + ": " + g + " / 표 " + w); }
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
