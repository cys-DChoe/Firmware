// ChirpStack v4 기기 프로필 → Codec → JavaScript 에 붙여 넣는 풀이 코드
// 1분 보고 형식 v3(34 B, Core/Inc/report.h) · 옛 v2(28 B) · v1(24 B) · 횟수 보고(19 B) 를 사람이 읽는 값으로 바꿈
//   포트 1 = 보드(RAK3172, app.h APP_LORA_PORT) 1분 보고 · 포트 8 = Nucleo 벤치 0.2 이하(Wio-E5 기본 포트) · 포트 9 = Nucleo 벤치 0.3(11/25, SDP810 대기압 보정함)
//   포트 3 = 보드 횟수 보고(APP_CNT_PORT) · 포트 4 = 교정값 보고(APP_CAL_PORT, 설정 05 뒤 · 11/24)
//   포트 9 = 보드 이벤트 기록(20 B, 12/1 유섭님) — 같은 포트의 Nucleo 벤치 0.3 1분 보고(28 B)와는 길이로 가름
// 서버 참고 구현 tools/report_decode.py 와 같은 눈금 · 같은 거부 규칙(버전과 길이가 짝이 맞아야 함)
// 11/24 v2: 24 · 26 번에 SDP810 차압 1분 평균(0.02 Pa) · DS18B20 온도(0.01 °C), 부호 있는 16비트, 0x8000 = 없음
// 12/1 v3: 28 번 함체 안 온도(기압계 칩, 0.01 °C, 0x8000 = 없음) · 30 번 누적 실제 부피(0.1 L, 32비트)

var FLAGS = ["FLOWING", "VENTING", "DEPLETED", "LEAK_B", "OUT_OF_RANGE", "BATT_WARN", "BATT_QUALITY",
             "ZERO_UNSET", "TIME_UNSYNCED", "RESENT", "CLIPPED", "INCOMPLETE", "BOOT", "FAULT_RESET",
             "BATT_OFF", "BARO_HELD"];
var REPORT_PORTS = [1, 8, 9];
var COUNTS_PORT = 3;
var CAL_PORT = 4;
var EVENT_PORT = 9;
var EVENT_KINDS = { 1: "조리", 2: "고갈", 3: "방출", 4: "계량기 뒤 누설", 5: "배터리 없음 의심", 6: "배터리 돌아옴", 7: "셀 문턱",
                    8: "두 차압 센서 어긋남", 9: "차압 센서 둘 다 나쁨", 10: "영점", 11: "교정값 바뀜",   // 5 · 6 은 12/2, 7 은 12/3, 8–11 은 12/17 (report.h)
                    12: "시계 맞춤", 13: "켜짐", 14: "LTE 연결 요약" };                               // 12–14 도 12/17 (둘째 묶음)
var CAL_NAMES = ["c_re_a", "c_re_b", "c_re_min", "throat_mm", "inlet_mm", "visc_upas", "visc_s_k", "molar_gmol",
                 "sdp_c_re_a", "sdp_c_re_b", "sdp_c_re_min", "q_start_m3h", "flow_src", "zero_mode"];   // 뒤 6개는 12/17 칸 09–0E (형식 2 에만)

function u16(b, i) { return (b[i] << 8) | b[i + 1]; }
function s16(b, i) { var v = u16(b, i); return v >= 0x8000 ? v - 0x10000 : v; }
function u32(b, i) { return ((b[i] << 24) >>> 0) + (b[i + 1] << 16) + (b[i + 2] << 8) + b[i + 3]; }
function opt16(b, i, k) { var v = s16(b, i); return v === -32768 ? null : v / k; }
// float32 큰 쪽 먼저 (DataView 없이 — ChirpStack JS 엔진에서도 되게)
function f32(b, i) {
  var u = u32(b, i);
  var sign = (u >>> 31) ? -1 : 1, e = (u >>> 23) & 0xFF, m = u & 0x7FFFFF;
  if (e === 0) { return sign * m * Math.pow(2, -149); }
  if (e === 255) { return m ? NaN : sign * Infinity; }
  return sign * (1 + m / 8388608) * Math.pow(2, e - 127);
}

// 포트 8 만: 11/23 Nucleo 벤치 옛 형식(버전 1 + 꼬리 4 B = 28 B)도 받음 — 꼬리는 v2 24 · 26 번과 같은 자리 · 같은 눈금.
// 벤치를 v2 로 다시 굽기 전까지 ChirpStack 화면에서 값이 계속 보이게 하려는 것 (서버 풀이 tools/report_decode.py 는 거부)
function decodeReport(b, port) {
  var benchTail = port === 8 && b.length === 28 && b[0] === 1;
  var v3 = b.length === 34 && b[0] === 3;
  var v2 = (b.length === 28 && b[0] === 2) || benchTail || v3;
  var v1 = b.length === 24 && b[0] === 1;
  if (!v2 && !v1) {
    return { errors: ["형식 버전 " + b[0] + " 과 길이 " + b.length + " B 가 안 맞음 (v3 = 34 B · v2 = 28 B · v1 = 24 B)"] };
  }
  var flags = u16(b, 22);
  var names = [];
  for (var k = 0; k < 16; k++) { if (flags & (1 << k)) { names.push(FLAGS[k]); } }
  return { data: {
    version: b[0],
    seq: u16(b, 1),
    unix_s: u32(b, 3),
    total_nm3: u32(b, 7) / 10000,
    flow_nm3h: u16(b, 11) / 1000,
    static_pa: s16(b, 13),            // 정압 (ABP2)
    dp_pa: s16(b, 15) / 20,           // 차압 1분 평균 (HSC)
    gas_temp_c: s16(b, 17) / 10,      // 가스 온도 (DS18B20 이 있으면 그 값)
    patm_pa: u16(b, 19) + 50000,      // 대기압
    batt_v: (b[21] * 10 + 2500) / 1000,
    flags: names,
    sdp810_pa: v2 ? opt16(b, 24, 50) : null,    // SDP810 차압 1분 평균 (v1 · 센서 없음 = null)
    ds18b20_c: v2 ? opt16(b, 26, 100) : null,   // DS18B20 가스관 온도 (v1 · 센서 없음 = null)
    box_c: v3 ? opt16(b, 28, 100) : null,       // 함체 안 온도 = 기압계 칩 (v3 · 12/1, 기압계 없는 판 = null)
    total_m3: v3 ? u32(b, 30) / 10000 : null,   // 누적 실제 부피 (v3 · 12/1)
    // SDP810 값을 966 hPa 기준 대기압 보정했는지: 보드(포트 1) · Nucleo 벤치 0.3(포트 9) 함 · 옛 벤치(포트 8) 안 함 — 같은 칸이라도 뜻이 다름
    sdp810_pressure_corrected: port !== 8
  } };
}

function decodeCounts(b) {
  if (b.length !== 19 || b[0] !== 1) {
    return { errors: ["횟수 보고 형식 버전 " + b[0] + " · 길이 " + b.length + " B 가 안 맞음 (19 B · 버전 1)"] };
  }
  return { data: {           // 모두 누적값 — 앞 보고와의 차이로 셈
    seq: u16(b, 1),
    cooking: u32(b, 3),
    depletions: u32(b, 7),
    vent_minutes: u32(b, 11),
    leaks: u32(b, 15)
  } };
}

// 교정값 보고 (포트 4, Core/Inc/app.h APP_CFG_CAL) — tools/report_decode.py decode_cal 과 같음
//   형식 1 (34 B, 12/17 앞 펌웨어): 형식 · 넣은 칸 표시 1 B · 지금 쓰는 값 8개 float32 → 새 칸 · 영점은 null
//   형식 2 (51 B, 12/17): 형식 · 넣은 칸 표시 2 B · float32 10개(칸 01–0A) · 칸 0B Re 최소 u16 · 칸 0C 흐름 시작 문턱 u16 (0.0001 m³/h) ·
//     1 B (아래 4비트 칸 0D 유량에 쓸 센서 0 평균 · 1 HSC · 2 SDP810, 위 4비트 영점 출처 0 없음 · 1 켤 때 HSC 만(임시) · 2 버튼 HSC 만 · 3 SDP810 기준 · 4 원격) ·
//     칸 0E 영점 방식 비트 1 B (0 켤 때 · 1 SDP810 따라가기 · 2 버튼 · 3 원격) · 지금 HSC 영점 s16 (0.01 Pa, 0x8000 = 없음)
function decodeCal(b) {
  var v2 = b.length === 51 && b[0] === 2;
  if (!v2 && !(b.length === 34 && b[0] === 1)) {
    return { errors: ["교정값 보고 형식 버전 " + b[0] + " · 길이 " + b.length + " B 가 안 맞음 (34 B · 버전 1, 51 B · 버전 2)"] };
  }
  var d = { format: b[0], set_fields: [] };
  var has = v2 ? u16(b, 1) : b[1], at = v2 ? 3 : 2, nf = v2 ? 10 : 8;
  for (var k = 0; k < CAL_NAMES.length; k++) {
    d[CAL_NAMES[k]] = k < nf ? Math.round(f32(b, at + 4 * k) * 1e6) / 1e6 : null;
    if (has & (1 << k)) { d.set_fields.push(CAL_NAMES[k]); }   // 넣은 칸 (나머지는 펌웨어 기본값)
  }
  d.zero_pa = null;
  d.zero_src = null;
  if (v2) {
    d.sdp_c_re_min = u16(b, 43);
    d.q_start_m3h = u16(b, 45) / 10000;
    d.flow_src = b[47] & 0x0F;
    d.zero_src = b[47] >> 4;
    d.zero_mode = b[48];
    d.zero_pa = opt16(b, 49, 100);
  }
  return { data: d };
}

// 이벤트 기록 (포트 9, 20 B, 12/1): 형식 1 · 종류 · 이벤트 순번 2 · 시작 Unix 초 4 · 길이 초 4 · 표준 부피 0.1 L 4 · 실제 부피 0.1 L 4
// 끝 = 시작 + 길이. 부피 0xFFFFFFFF = 넘침 → null. 모르는 종류는 '모름' (tools/report_decode.py decode_event 와 같음)
// 12/17 종류 8–11 은 8–19 바이트를 달리 씀 (report.h 표) — 부피 null, 값은 sens · zero · cal 묶음으로:
//   8 어긋남 · 9 둘 다 나쁨: 길이 4 · HSC 평균 s16 0.01 Pa · SDP810 평균 s16 (0x8000 없음) · 8: 쓰는 센서 / 9: 까닭 비트 · 단계(0 선 때 · 1 이어짐 · 2 풀림) · FF FF
//   10 영점: 앞 영점 · 지금 영점 s16 0.01 Pa · 방법 · 결과(0 = 잡음) · SDP810 평균 s16 · 잰 값 s16 · 흔들림 u8 0.1 Pa (255 없음) · 누가(1 켤 때 · 2 버튼 · 3 원격)
//   11 교정값 바뀜: 바뀐 칸 표시 u16 · 가장 낮은 바뀐 칸 번호 · 온 길(1 LoRa · 2 LTE) · 앞 값 f32 · 새 값 f32 (칸 0 이면 null)
function decodeEvent(b) {
  if (b.length !== 20 || b[0] !== 1) {
    return { errors: ["이벤트 기록 형식 버전 " + b[0] + " · 길이 " + b.length + " B 가 안 맞음 (20 B · 버전 1)"] };
  }
  var start = u32(b, 4), dur = u32(b, 8), std = u32(b, 12), act = u32(b, 16);
  if (b[1] === 7) {   // 셀 문턱 (12/3): 8–19 = 멈춤 · 다시 · LTE 최소 mV 2 B 씩 · 넣은 칸 비트 · FF × 5
    return { data: { kind: 7, kind_name: EVENT_KINDS[7], event_seq: u16(b, 2), start_unix: start, dur_s: 0, end_unix: start,
                     std_l: null, act_l: null, batt_missing: null,
                     thr: { off_mv: u16(b, 8), on_mv: u16(b, 10), lte_mv: u16(b, 12), set: [!!(b[14] & 1), !!(b[14] & 2), !!(b[14] & 4)] } } };
  }
  if (b[1] >= 8 && b[1] <= 11) {   // 12/17
    var x = { kind: b[1], kind_name: EVENT_KINDS[b[1]], event_seq: u16(b, 2), start_unix: start, dur_s: 0, end_unix: start,
              std_l: null, act_l: null, batt_missing: null };
    if (b[1] <= 9) {
      x.dur_s = dur;
      x.end_unix = start + dur;
      x.sens = { dp_hsc_pa: opt16(b, 12, 100), dp_sdp_pa: opt16(b, 14, 100), phase: b[17] };
      if (b[1] === 8) { x.sens.used = b[16]; } else { x.sens.why = b[16]; }
    } else if (b[1] === 10) {
      x.zero = { old_pa: opt16(b, 8, 100), new_pa: opt16(b, 10, 100), method: b[12], result: b[13], ok: b[13] === 0,
                 sdp_pa: opt16(b, 14, 100), meas_pa: opt16(b, 16, 100), spread_pa: b[18] === 255 ? null : b[18] / 10, by: b[19] };
    } else {
      var none = b[10] === 0, fields = [];
      for (var k = 0; k < CAL_NAMES.length; k++) { if (u16(b, 8) & (1 << k)) { fields.push(CAL_NAMES[k]); } }
      x.cal = { changed: u16(b, 8), changed_fields: fields, field: b[10], field_name: none ? null : (CAL_NAMES[b[10] - 1] || null),
                via: b[11], old: none ? null : f32(b, 12), "new": none ? null : f32(b, 16) };
    }
    return { data: x };
  }
  if (b[1] >= 12 && b[1] <= 14) {   // 12/17 둘째 묶음 (report.h 표 · tools/report_decode.py decode_event 와 같은 열쇠)
    var y = { kind: b[1], kind_name: EVENT_KINDS[b[1]], event_seq: u16(b, 2), start_unix: start, dur_s: 0, end_unix: start,
              std_l: null, act_l: null, batt_missing: null };
    if (b[1] === 12) {          // 시계 맞춤: 앞 Unix 초 · 새 Unix 초 · 비트 0 앞 시계가 안 맞춘 시계 · 온 길(1 LoRa · 2 LTE) · FF FF
      y.clock = { old_unix: u32(b, 8), new_unix: u32(b, 12), step_s: u32(b, 12) - u32(b, 8), unsynced_before: !!(b[16] & 1), via: b[17] };
    } else if (b[1] === 13) {   // 켜짐: 까닭(아래 4비트, 6 = 주기) + 켠 까닭(위 4비트) · 오류 코드 · 이어진 이상 재시작 · 표시 · 오류 주소 · 판 번호
      y.boot = { reason: b[8] & 15, boot_cause: b[8] >> 4, periodic: (b[8] & 15) === 6, fault_code: b[9], abnormal_streak: b[10],
                 lte_mark: !!(b[11] & 1), lte_mark_counted: !!(b[11] & 2), ring_dead: !!(b[11] & 4), ota_trial: !!(b[11] & 8),
                 lte_mark_run: b[11] >> 4, fault_pc: u32(b, 12), fw_version: u32(b, 16) };
    } else {                    // LTE 연결 요약: 실패 수 · 이어진 실패 · 단계 + 표시 · 마지막 실패(결과 · 데이터 · 오류, FF = 없음) · 신호 · FF · 켜 둔 초
      var nofail = b[12] === 0xFF;
      y.lte = { fails: u16(b, 8), streak: b[10], backoff_step: b[11] & 15, backoff_h: [1, 2, 4, 6][b[11] & 15] || null,
                periodic: !!(b[11] & 0x10), backoff_on: !!(b[11] & 0x20), udp: !!(b[11] & 0x40),
                last_code: nofail ? null : b[12], last_data: nofail ? null : b[13], last_err: nofail ? null : u16(b, 14),
                csq: b[16], dbm: b[16] > 31 ? null : -113 + 2 * b[16], on_s: u16(b, 18) };
    }
    return { data: y };
  }
  return { data: {
    kind: b[1],
    kind_name: EVENT_KINDS[b[1]] || "모름",
    event_seq: u16(b, 2),
    start_unix: start,
    dur_s: dur,
    end_unix: start + dur,
    std_l: std === 0xFFFFFFFF ? null : std / 10,   // 표준상태 L (Nm³ × 1000)
    act_l: act === 0xFFFFFFFF ? null : act / 10,    // 실제 L
    batt_missing: b[1] === 5 ? true : (b[1] === 6 ? false : null)   // 배터리 없음 의심(5) · 돌아옴(6) — 다른 종류는 null (12/2)
  } };
}

function decodeUplink(input) {
  var b = input.bytes;
  if (input.fPort === EVENT_PORT && b.length === 20) { return decodeEvent(b); }
  if (REPORT_PORTS.indexOf(input.fPort) >= 0) { return decodeReport(b, input.fPort); }
  if (input.fPort === COUNTS_PORT) { return decodeCounts(b); }
  if (input.fPort === CAL_PORT) { return decodeCal(b); }
  return { errors: ["모르는 포트 " + input.fPort + " (" + b.length + " B)"] };
}
