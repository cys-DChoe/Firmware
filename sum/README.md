# SUM 펌웨어

화덕 온도 기록계 SUM(Samton SUM v0.1, nRF52832)의 펌웨어. 가스 계량기 펌웨어와 같은 저장소에 두고, SPI 플래시 명령 코드(`Core/Src/w25q.c`)와 맥 시험용 가짜 플래시를 같이 씀.

- 데이터 수집 설계(기기 · 웹 · 서버): https://claude.ai/artifact/Ea8F8soTTtrePFgxPsuYqt
- 보드는 동인님 설계(EasyEDA Samton_SUM_v0.1). 이 폴더는 펌웨어만 다룸.

## 폴더

| 폴더 | 내용 |
|---|---|
| `core/` | 보드와 무관한 코드. 맥에서 시험함 |
| `app/` | nRF Connect SDK 앱 (지금은 nRF52 DK 시제품) |
| `tools/` | 기록 · 규약 풀기 코드: 서버용 파이썬, 수집 웹 페이지용 JS |
| `tests/host/` | 맥 시험 |
| `bridge/` | 맥 블루투스 수집기 + Claude 아티팩트용 MCP 서버 |
| `web/` | 아티팩트 'SUM 모니터' 원본 (`sum.tpl.html` → `build_page.py` → `sum.html`) |

## core

| 파일 | 하는 일 |
|---|---|
| `sumrec` | 기록 한 건 8 B 묶기 · 풀기 (시각 4 · 열전대 0.1 °C 2 · 보드 온도 1 · 상태 1) |
| `tc_k` | K형 열전대 환산 (NIST ITS-90 다항식) + 냉접점 보상 |
| `ads1118` | 변환기 설정 값 · 원값 환산 · 한 번 재기 |
| `summeas` | 변환기 원값 2개 → 기록 한 건 (끊김 · 실패 판정) |
| `sumlog` | SPI 플래시(P25Q64SH 8 MB)에 기록을 차례로 저장. 섹터 = 머리 16 B + 510건, 다 차면 오래된 섹터부터 덮어씀, 쓰다 끊긴 칸은 건너뜀, 확인 번호 저장 |
| `sumproto` | 블루투스 규약: 상태 36 B · 명령 5가지 · 데이터 묶음 |

## 시험 · 빌드

```bash
./sum/tests/host/run.sh      # 맥 시험 49개 + 파이썬 · JS 풀기 대조
./sum/build_dk.sh            # nRF52 DK 빌드 (~/toolchains/nrf.sh 필요)
./sum/build_dk.sh flash      # 빌드 + 굽기 (DK 를 USB 로 연결)
```

## DK 시제품 (`app/`)

실제 보드와 같은 것: 기록 형식 · 저장 규칙 · 블루투스 규약. 다른 것: 온도는 가짜(10분 주기 25 ↔ 325 °C), 저장은 RAM(2,040건, 끄면 사라짐), 1초마다 기록, 부저 대신 LED1.
광고 이름 `SUM-xxxx`(기기 번호 끝 4자리). 수집 웹 페이지 개발과 내려받기 속도 실측용.

## 아직 안 한 것

- SUM 보드 판 정의(핀: SPI P0.11–13 · 플래시 CS P0.14 · 변환기 CS P0.15 · 센서 전원 P0.16 · 부저 P0.25 · 리셋 P0.21), 실제 변환기 · 플래시 연결
- 잠 · 광고 주기(전류 예산 평균 23 µA), 32건 모아 쓰기, 전지 전압 재기
- 블루투스 접근 제한, 무선 업데이트

## SUM v0.1 실제 보드 (12/15)

- 빌드 · 굽기: `./sum/build_sum.sh flash [기록 간격 초, 기본 60]` — DK Debug out(P20) ↔ SUM J1, 건전지 빼고 DK 전원.
- 로그: `python3 sum/tools/rtt_dump.py` (RTT, 굽는 선 그대로. `all` 이면 고리 전체).
- 전류 재기용: `./sum/build_sum.sh flash 60 nolog` (로그 · RTT 끔). 광고 간격은 `CONFIG_SUM_ADV_INTERVAL_MS`(실제 보드 1000 ms).
- SWD 가 안 붙을 때: `./sum/tools/swd_wake.sh [reset]` — 잠든 보드를 두드려 깨움(5번까지 다시 시도). DK 자기 칩(…DEE0)에 붙으면 VTG 에 전압이 없는 것. 읽기 · 굽기 직전마다 돌림.
- DK USB 는 맥 본체 포트에 바로(허브에 꽂으면 SUM 전원까지 대다가 끊김). VTG 는 DK 아래 헤더 VDD 나 위쪽 VDD_nRF 어느 쪽으로 이어도 됨.
- 보드마다 다른 부분은 `app/src/sum_hw.h` 뒤: `hw_dk.c`(DK 시제품) · `hw_sum.c`(실제 보드, `sum_v01.conf` + `sum_v01.overlay`).
- 12/15 실측: 전원 3.06 V · ADS1118 응답 · 칩 온도 26.5 °C · 광고 SUM-275F · 기록이 껐다 켜도 남음.
  - **V_SW(TC_PWR_EN) 를 끄면 플래시 JEDEC 이 80 00 02 로 깨짐, 켜면 85 60 17** → 플래시 쓸 때 V_SW 를 잠깐 켜게 처리. 회로 확인 필요(U3 전원이 V_SW 인지, 꺼진 U2 가 MISO 를 끌어내리는지).
  - 열전대(Geocene 에서 뺀 K형, 빨강 = +): 촛불 42 → 52 °C, 끈 뒤 내려감. 실온에서 보드보다 약 +2 °C(70–78 µV), 흔들림 ±0.2 °C. 원인 미확인(선을 구멍에 걸쳐만 둔 상태).
  - 열전대를 안 꽂으면 꽉 찬 값이 아니라 +140 mV 로 뜸 → K형 범위 밖 전압도 끊김으로 판정.

## SUM 모니터 (아티팩트, 12/16)

- 페이지: https://claude.ai/artifact/2eDhWcEUaPHFWrmMq1g8e3 — 열전대 · 보드 온도 그래프, 시험 명령(부저 · 시각 맞춤 · 확인 · 전부 다시 받기), 기록 원본 표, 사건 기록, CSV 저장.
- 길: SUM ─블루투스→ `bridge/sum_bridge.py`(맥, launchd, 127.0.0.1:8093) ─HTTP→ `bridge/sum_mcp.py`(MCP 서버 `sum-ble`) ─→ 페이지.
  - 아티팩트 화면 안에서는 웹 블루투스가 막혀 있음(프레임 allow 에 bluetooth 없음). Claude 앱이 띄운 프로그램도 맥 블루투스 권한이 없어, 수집기는 launchd 로 따로 띄움.
- 수집기 올리기: `./sum/bridge/deploy_mac.sh` (실행본 · 기록은 `~/bench/sum`).
- 저장(12/16~): 한국 시각 날짜 폴더 `~/bench/sum/logs/<YYYY-MM-DD>/<기기>_<log_id>.csv` + 그날 사건 `events.jsonl`. 시각을 모르는 기록은 `logs/시각모름/`. 옛 한 파일은 `logs/_old/`. 페이지 그래프 위 날짜 칸에서 지난 날을 하루 단위로 봄(도구 get_sum_days · get_sum_day).
- MCP 서버 등록: Claude 앱 `claude_desktop_config.json` 의 mcpServers 에 `sum-ble` = `~/bench/mcp/.venv/bin/python sum/bridge/sum_mcp.py`. 등록 뒤 앱을 완전히 껐다 켬.
- 페이지 고치기: `sum.tpl.html` 고침 → `~/bench/pagebuild-venv/bin/python sum/web/build_page.py` → `sum.html` 을 같은 아티팩트에 다시 올림.
- 페이지만 시험: `sum.html` 앞에 가짜 `window.claude`(수집기 HTTP 를 바로 부름)를 붙여 localhost 로 띄움. 수집기는 localhost 에서 온 요청만 브라우저에 허용함.
- 다른 기기(폰 · 동인님): 맥 화면(주인 + 서버 닿음)이 받은 값을 공유 문서 `live/sum`(최근 360건 · 사건 60개)에 5초–1분마다 올리고, 다른 화면은 그걸 읽음. 맥에서 페이지가 열려 있는 동안만 갱신, 시험 버튼은 맥 화면에서만.
- **밖에서 보기(12/16, 권장):** 수집기가 읽기 전용 창구(127.0.0.1:8094, `/v/<토큰>/`)로 같은 화면(`web/sum_view.html`)을 직접 내주고, cloudflared 빠른 터널(launchd `com.samton.sum.tunnel`)로 내보냄. 주소 확인 `./sum/bridge/view_url.sh` — 터널이 다시 뜨면(맥 재부팅 등) 주소가 바뀜. 명령(/cmd)은 이 창구에 없고 토큰이 틀리면 404. 토큰 `~/bench/sum/view_token.txt`(지우고 수집기를 다시 띄우면 새 토큰).
  - 아티팩트의 공유 값(live/sum)은 맥에서 그 화면이 보이는 동안만 올라감(가려지면 로컬 서버 호출이 `server_unavailable` 로 막힘) → 밖에서 계속 보려면 이 주소를 씀.
- 수집기는 연결을 계속 잡고 있음 → 그동안 폰(nRF Connect)은 못 붙고, 기기 전지를 더 씀. 페이지의 '연결 끊기'로 놓아 줌.
- 12/16 이 도구로 찾은 것: 기록을 내려받는 동안 잰 값이 깨짐(953 °C · 보드 38 °C) → `hw_sum.c` 의 V_SW 켬 · 끔을 SPI 잠금 안으로(아직 안 구움). 번호 194–319 는 기기에 없음(원인 미확인).
