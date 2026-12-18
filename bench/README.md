# STM32 센서 벤치 (맥으로 옮김)

> **2026-11-23 맥으로 옮긴 상태.** 아래 원래 안내(윈도우 기준) 중 맥에서 바뀐 것만 먼저 적음.
>
> | 항목 | 맥에서 |
> |---|---|
> | 폴더 | 이 저장소 `bench/` — `firmware/`(Zephyr 앱) · `server/`(수집기) · `mosquitto/` · `claude-page/` · `sample_logs/` |
> | 센서 드라이버 | 저장소 `Core/` 의 hsc · abp2 를 그대로 씀(윈도우 묶음의 것과 줄바꿈만 달랐음) |
> | 비밀값 | `firmware/secrets.conf`, `server/credentials.txt` — git 에 안 올라감(.gitignore) |
> | 브로커 | Homebrew(인텔판)로는 안 깔려서 mosquitto 2.0.23 을 소스에서 arm64 로 빌드, `~/toolchains/mosquitto`. TLS 없이 빌드해서 `etc/passwd` 는 `사용자:비밀번호` 평문(chmod 600). 설정 `~/toolchains/mosquitto/etc/mosquitto.conf`, 기록 `~/toolchains/mosquitto/log/mosquitto.log` |
> | 브로커 켜기 | `nohup ~/toolchains/mosquitto/sbin/mosquitto -c ~/toolchains/mosquitto/etc/mosquitto.conf >/dev/null 2>&1 &` |
> | 수집기 | 상시 실행은 아래 launchd. 손으로 시험할 땐 `cd server && source .venv/bin/activate && python collector.py` (맥에서 시험 58개 통과) |
> | 맥 주소 | `prj.conf` 의 `CONFIG_BENCH_MQTT_BROKER="172.30.1.93"` (맥 Wi-Fi en0). 공유기에서 이 주소를 맥에 고정해야 함 |
> | 빌드 | `~/zephyrproject`(Zephyr f545c1ca45b, 윈도우와 같은 커밋 · 모듈은 cmsis · cmsis_6 · hal_stm32 만) + `~/toolchains/arm-gnu-14.2.rel1` |
>
> ```
> cd ~/zephyrproject && source .venv/bin/activate
> export ZEPHYR_BASE=$HOME/zephyrproject/zephyr ZEPHYR_TOOLCHAIN_VARIANT=gnuarmemb GNUARMEMB_TOOLCHAIN_PATH=$HOME/toolchains/arm-gnu-14.2.rel1
> west build -b nucleo_h563zi -d <저장소>/bench/firmware/build_bench -p always <저장소>/bench/firmware
> ```
>
> 굽기(맥, 11/23 성공 · 4초): STM32CubeProgrammer 대신 probe-rs 로 굽고 리셋함. 구운 뒤 보드가 DHCP 로 주소를 받고 맥 브로커에 붙어 수집기 CSV 가 1초에 10줄씩 쌓이는 것까지 확인.
>
> ```
> probe-rs download --chip STM32H563ZITx --verify <저장소>/bench/firmware/build_bench/zephyr/zephyr.elf
> probe-rs reset --chip STM32H563ZITx
> ```
>
> 옮기기 전 윈도우 판 펌웨어 앞 256 KB 백업: `~/toolchains/backup/nucleo_h563zi_windows_bench_20261123_256k.txt` (probe-rs read 결과, 주소 · 32비트 워드 글자).
>
> 상시 실행(11/23): 로그인 때 launchd 가 둘 다 띄우고, 죽으면 5초 뒤 다시 켬.
> - 브로커 `~/Library/LaunchAgents/com.samton.bench.mosquitto.plist`
> - 수집기 `~/Library/LaunchAgents/com.samton.bench.collector.plist` → **실행본은 `~/bench/server`**, 기록도 `~/bench/server/logs/`. launchd 로 띄운 프로그램은 macOS 보안 때문에 `~/Documents` 를 못 읽어서 저장소에서 돌리지 못함.
> - 저장소의 `server/` 를 고친 뒤엔 `sh server/deploy_mac.sh` 한 번 → 복사하고 수집기를 다시 켬.
> - 상태 `launchctl print gui/$(id -u)/com.samton.bench.collector`, 멈춤 `launchctl bootout gui/$(id -u)/com.samton.bench.collector`, 다시 등록 `launchctl bootstrap gui/$(id -u) ~/Library/LaunchAgents/com.samton.bench.collector.plist` (브로커도 같은 식).
>
> 실시간 페이지(아티팩트 https://claude.ai/artifact/YN7VeeQhmvBifBkXv9NecE): 페이지는 이 맥의 로컬 MCP 서버 `nucleo-h563zi-breadboard`(`claude-page/breadboard_server.py`)에서 값을 받음. 11/23 Claude Code 사용자 범위로 등록 — 파이썬 `~/bench/mcp/.venv`(mcp 1.x, `claude-page/requirements.txt`), 환경변수 BENCH_PORT=/dev/cu.usbmodem21503 · BENCH_LOG_DIR=~/bench/server/logs · BENCH_MQTT_CRED=~/bench/server/credentials.txt · BENCH_VENTURI_DIR=~/bench/server. 확인 `claude mcp get nucleo-h563zi-breadboard`. mcp 2.x 는 FastMCP 이름이 바뀌어 안 뜸.
>
> LoRa 계량기 보고를 실시간 페이지에 보이기(11/30): 계량기(PCB3_2 …) → 게이트웨이 ChirpStack → **HTTP 연동** → 이 맥의 수신기 `server/lora_rx.py`(포트 8091, launchd `com.samton.bench.lora`, 실행본 `~/bench/server`) → `~/bench/server/logs/lora/latest.json` · 날짜별 CSV → 페이지 서버 `get_history` 의 `lora` 칸 → 페이지의 "LoRa 계량기" 칸(다른 기기는 공유 문서 `live/lora`).
> - ChirpStack 쪽: Applications → gasmeter → Integrations → HTTP, Payload encoding JSON, Event endpoint URL `http://<맥 주소>:8091/`. 맥 주소가 바뀌면 여기도 고쳐야 함.
> - 보고 풀기는 `tools/report_decode.py` 를 그대로 씀(`deploy_mac.sh` 가 실행본 옆으로 복사). 살아 있는지 보기 `curl http://127.0.0.1:8091/`.
> - 페이지 고치기: `claude-page/web/breadboard.tpl.html` → `~/bench/pagebuild-venv/bin/python claude-page/web/build_page.py`(fonttools · brotli, 글꼴 원본은 `web/fonts/` 에 받아 둠 · git 에는 안 올림). 템플릿은 11/30 에 올라가 있던 아티팩트 판(11/23 윈도우에서 고친 한 점 고정 교정 표)으로 맞춰 놓았음.
> - 페이지 서버 코드를 고치면 Claude 데스크톱 앱을 완전히 껐다 켜야 새 코드가 돎.
>
> **11/30 벤치 Nucleo 를 걷어냄.** 실시간 페이지는 가스 계량기 LoRa 모니터로 바뀜: `claude-page/meter_server.py`(MCP 서버 `gasmeter-lora`, 수신기 파일만 읽음, 도구 `get_meter`) + `claude-page/web/meter.tpl.html` → `meter.html`. 옛 `breadboard_server.py` · `breadboard.html` 은 지움(git 기록에 있음). 맥의 브로커 · 수집기 launchd 는 끄고 plist 를 `~/bench/disabled/` 로 옮김(Claude 앱 설정 백업도 거기). 위의 Nucleo · 브로커 · 수집기 안내는 옛 기록으로 남김.
>
> **11/30 오후 되돌림 — 페이지 하나에 탭 3개.** 페이지(`meter.html`, 아티팩트 "가스 계량기 모니터")는 탭 PCB3_2 · PCB3_3 · 브레드보드. 브레드보드 탭은 옛 Nucleo 페이지를 `web/bb.css` · `bb.body.html` · `bb.app.js` 로 나눠 `meter.tpl.html` 안에 넣음(`build_page.py` 가 합침). `breadboard_server.py` 도 되살려 Claude 앱 · `claude mcp` 에 다시 등록, 브로커 · 수집기 launchd 도 다시 켬(`deploy_mac.sh` 가 수집기도 다시 켬).
>
> **LTE 길 (11/30): 빠른 보고를 LoRa · LTE 두 길로 보내 맞대 봄.**
> - 계량기 → LTE(유심 Monogoto) → 인터넷 → Cloudflare 빠른 터널(계정 없음, `cloudflared tunnel --url http://127.0.0.1:8091`, launchd `com.samton.bench.tunnel`, 로그 `~/bench/server/logs/tunnel.log`) → 이 맥 수신기 `POST /lte/<토큰>`. 토큰은 수신기가 처음 켤 때 `~/bench/server/lte_token.txt` 에 만듦(git 에 안 올림). 터널을 거친 요청은 이 주소만 받고 나머지는 404.
> - **터널 주소(`*.trycloudflare.com`)는 cloudflared 가 다시 켜질 때마다(맥 재부팅 등) 바뀜** → 바뀌면 펌웨어를 새 주소로 다시 빌드 · 굽기. 지금 주소: `grep -o 'https://[a-z0-9-]*\.trycloudflare\.com' ~/bench/server/logs/tunnel.log | tail -1`. 늘 같은 주소가 필요하면 Cloudflare 계정 · 이름 있는 터널로(로그인은 사람이).
> - 수신기는 LoRa 와 LTE 로 온 같은 바이트를 한 줄로 합쳐 `lora_ms` · `lte_ms`(길마다 도착 시각)를 붙임. LTE 로 온 보고 CSV 는 1분 `logs/lora/lte-YYYY-MM-DD.csv` · 5초 `logs/lora/live-lte-YYYY-MM-DD.csv` (LoRa 파일엔 LoRa 로 온 것만, 전파 칸이 늘 채워짐). 페이지 LTE 칸 아래 "두 길 비교"(최근 10분: 길마다 받은 수 · 둘 다 받은 비율 · 시차).
> - 펌웨어 빌드: `cmake -S . -B build.nosync -DLIVE_REPORT_S=5 -DLTE_POST_HOST=<터널 이름> "-DLTE_POST_PATH=/lte/$(cat ~/bench/server/lte_token.txt)" -DLIVE_PATHS=3` (1 LoRa · 2 LTE · 3 둘 다). 끝나면 `-DLTE_POST_HOST= -DLTE_POST_PATH= -DLIVE_REPORT_S=0` 으로 다시 빌드 — LTE 를 켜 둬서 배터리를 많이 씀.
> - 길 · 간격은 굽지 않고도 ChirpStack Queue(포트 10)로: `06 pp ssss` — `0603003C` 둘 다 1분 · `06030258` 둘 다 10분 · `06030005` 둘 다 5초 · `06010000` LoRa 만 · `06000000` 끔. 다시 켜면 빌드 값으로.
> - 모듈 쪽은 TLS 소켓(`AT+QSSLOPEN` · 인증서 확인 안 함 · SNI 켬)을 열어 두고 HTTP/1.1 POST. SSL AT 문법은 원문(로그인 필요)을 못 보고 같은 계열 문법 · 포럼 글로 짰음 → **보드에서 첫 시험 때 확인**. LTE 가 켜진 동안 MCU 는 Stop 대신 얕은 잠(USART6 가 Stop 에서 글자를 못 받음).
> - 구간 적산 타이머: 계량기 누적의 차(시작 뒤 첫 보고 → 끝 시각 뒤 첫 보고). 5초 빠른 보고(형식 2)엔 실제 부피 누적도 있어 가스계량기 L 과 바로 비교함.
>
> **수신기 12/17 바뀐 것** (`server/lora_rx.py` · `claude-page/meter_server.py` · `tools/ota_pack.py` — 자세한 것은 각 파일 머리 설명. 실행본 `~/bench/server` 에는 `deploy_mac.sh` 를 돌려야 반영됨)
> - **시계 맞춤은 한 시간에 한 번.** 대답의 시각 줄 `T,…` 을 시계가 맞은 계량기에도 50분 간격으로 실음(전엔 하루 한 번) — 매시간 묶음(3599–3609초)마다 한 번. 안 맞은 계량기는 전처럼 10분마다.
> - **시각 맞춤 기록** `logs/lora/timesync-YYYY-MM-DD.csv`: `T` 줄을 실을 때마다 한 줄. 칸 `time, dev_eui, name, kind, reason, path, sent_unix, old_unix, new_unix, diff_s` — `kind` = `sent`(reason `unsynced` · `periodic`, path `udp` · `https`) · `stepped`(계량기가 시계를 고쳤다고 알림 — 아래 셋째 묶음, 칸 3개가 늘었음).
> - **교정 이력** `logs/lora/cal-history.jsonl`: 한 줄에 JSON 하나, 뒤에 보태기만 함. `kind` = `command_set`(바꿀 것을 적음) · `command_sent`(보냄) · `applied`(계량기 보고로 들어간 것 확인, 칸마다 옛 값 → 새 값) · `changed`(명령 없이 값이 바뀜) · `cancelled`(들어가기 전에 없어짐) · `first_report`(처음 본 값). 페이지 도구 `set_cal` 에 `who` · `why` 를 주면 줄마다 남음. 읽기는 `get_cal_history(dev_eui, limit)` · `get_meter` 의 기기마다 `cal_history`(최근 20줄).
> - **갱신 파일은 그 기기 것만.** 기기마다 키 · DevEUI 가 펌웨어에 들어 있어서, 묶을 때 `python3 tools/ota_pack.py --elf … --board 3 --eui <그 기기 DevEUI>` (bin 안에 그 8 바이트가 없으면 안 묶음 · 시험용만 `--no-eui-check`). 수신기도 `offer.json` 에 적힌 파일 안에 그 기기 DevEUI 가 없으면 알리지 않고 로그에 한 줄 남김.
> - **HTTPS 길(`/lte/<토큰>`)은 아는 기기만.** DevEUI 가 `latest.json` 에 이미 있거나 · `lora_rx.py` 의 `LOCAL_NAMES` 에 있거나 · UDP 키가 있을 때만 받음. 모르는 기기의 줄은 버리고 `logs/lora/lte_unknown.json` 에 셈(로그는 기기마다 1시간에 한 줄). LoRa(ChirpStack) · UDP 길은 그대로 — 새 기기는 LoRa 로 한 번 붙거나 `LOCAL_NAMES` · UDP 키에 올리면 됨.
>
> **수신기 12/17 둘째 묶음** (펌웨어 12/17 판의 새 통신 약속 — 교정값 14칸 · 원격 영점 · 이벤트 종류 8–11. 시험: `python3 bench/server/test_cal14.py` · `test_zero.py` · `test_ota_srv.py`)
> - **교정 명령 14칸.** `logs/lora/cmd/<DevEUI>.cal.json` 의 `fields` 에 새 칸 `sdp_c_re_a` · `sdp_c_re_b` · `sdp_c_re_min`(SDP810 식) · `q_start_m3h`(흐름 시작 문턱) · `flow_src`(정수 0 평균 · 1 HSC · 2 SDP810) · `zero_mode`(정수 0–15 영점 방식 비트)도 받음. 값이 `null` 인 칸 = 그 칸만 펌웨어 기본값으로(명령의 칸 번호 | 0x80). 범위 검사는 펌웨어 `cal_command` · `cal_ok` 와 같음(정수만 받는 칸 · 깎기 전 값으로 보기 · HSC 식과 SDP810 식 각각 C 0.5–1.05).
>   - LTE 명령 줄 하나에 6칸까지라, **칸이 6개를 넘으면 명령 둘**: 옛 칸(01–08) 먼저 → 계량기의 교정값 보고로 확인되면 새 칸(09–0E). 대답 하나에 명령 하나. `cal_want` 에 `part`(지금 차례) · `parts[{fields, sent_n, sent_ms, done_ms}]`, 교정 이력에 `parts` · `part` · `part_applied` 줄.
>   - **옛 펌웨어(마지막 교정값 보고가 형식 1)에는 새 칸이 든 명령을 안 보냄**: `cal_want.blocked`(까닭 글) · 로그 한 줄 · 이력 `blocked`. 펌웨어를 올려 형식 2 보고가 오면 알아서 나감. 수신기가 아직 안 본 파일은 `get_meter` 의 `cal_file_blocked`.
>   - 형식 2 보고의 영점(`zero_pa` · `zero_src`)은 기기 칸 `cal` 에 그대로. 영점만 달라진 보고는 이력에 안 적음(따라가며 움직임) — 영점이 바뀐 것은 아래 `zero` 줄로.
> - **원격 영점(명령 0A).** `logs/lora/cmd/<DevEUI>.zero.json` `{"set_ms", "who", "why"}` → 서명되는 UDP 길 대답에만 `C,0A,40BA`, 차례는 맨 끝(갱신 알림 → 셀 문턱 → 교정 → 영점 · 걸려 있는 교정 명령이 끝난 뒤), 2분마다. 계량기가 이벤트 종류 10(누가 = 원격 명령, 시각이 명령을 처음 보낸 뒤)으로 결과를 알리면 끝 — **잡았든 거절됐든 한 번으로 끝**(거절은 다시 안 보냄). 보내는 중 `zero_want`(`sent_n` · `sent_ms` · `blocked` · `waiting`), 결과 `zero_done`(`done_ms, ok, result, result_name, old_pa, new_pa, method_name, sdp_pa, meas_pa, spread_pa` …). 옛 펌웨어(형식 1)에는 안 보냄.
> - **이벤트 종류 8–11.** `events` 줄 · `events-날짜.csv`(끝 칸 `text`)에 읽는 글과 함께 남음. 종류 8(두 차압 센서 어긋남) · 9(둘 다 나쁨) → 기기 칸 `sens` `{state: ok · mismatch · both_bad, since_unix, dp_hsc_pa, dp_sdp_pa, used_name / why_names, phase, rx_ms}` (둘 다 서 있으면 `both_bad` · 한 상태의 기록들은 `events` 한 줄로 이음 · 기록 없이 1분 보고만 180개면 풀린 것으로 봄). 종류 10(영점) → 기기 칸 `zero_last` + 교정 이력 `zero`, 종류 11(교정값 바뀜) → 교정 이력 `cal_event` — 두 길로 · 다시 와도 한 번만. 새 종류는 `lora_rx.py` 의 `EVENT_TEXT` · `EVENT_ACT` 표에 함수를 보태면 됨(모르는 종류는 전처럼 줄만 남김).
> - **페이지 도구**(`claude-page/meter_server.py`): `set_cal` 에 새 칸 6개 + `reset_fields`(그 칸만 기본값으로), 새 도구 `zero_now(dev_eui, cancel, who, why)`, `get_meter` 의 기기마다 `sens` · `zero_last` · `zero_want` · `zero_done` · `zero_file` · `cal_file_blocked` · `zero_file_blocked`, `get_cal_history` 에 새 줄 종류(`part_applied` · `blocked` · `zero` · `cal_event` · `zero_set` · `zero_sent` · `zero_cancelled` · `zero_blocked`).
> - **갱신 파일 이름에 기기 표시.** `tools/ota_pack.py --eui <DevEUI>` 가 만드는 이름 = `gasmeter_pcb3_<보드>-<판>-<DevEUI 끝 4글자>.ota` (예 `gasmeter_pcb3_3-6B239F2B-c92a.ota`) — 같은 판을 두 기기용으로 묶어도 서로 안 덮어씀(파일마다 그 기기의 키가 들어 있음). 옛 이름(`…-<판>.ota`)의 파일도 `offer.json` 에 적힌 대로 전처럼 알림.
>
> **수신기 12/17 셋째 묶음** (펌웨어 둘째 묶음 — 이벤트 종류 12 시계 맞춤 · 13 켜짐 · 14 LTE 연결 요약 · LTE 묶음 간격 늘리기. 시험: `python3 bench/server/test_ev12.py` · `test_contact.py` · `test_time.py`)
> - **종류 12 시계 맞춤.** 처음 온 기록마다 `logs/lora/timesync-YYYY-MM-DD.csv` 에 `stepped` 한 줄 (같은 기록이 두 길로 · 다시 와도 한 번). 칸이 끝에 3개 늘었음: `unsynced_before`(1 = 앞 시계가 안 맞춘 시계) · `set_via`(계량기가 시각을 받은 길 `lora` · `lte`) · `event_seq`. `reason` = `unsynced` · `drift`, `path` = 그 기록이 온 길. **칸을 늘린 날 하루**는 그날 파일이 옛 칸 이름(10칸)으로 시작돼 있으므로 그 파일은 그대로 두고 `timesync-YYYY-MM-DD-c13.csv` 에 씀(다음 날부터 다시 보통 이름). 기기 칸 `clock_last`.
> - **안 맞춘 시계로 만든 1분 보고의 시각 고치기.** 전원이 완전히 나갔다 온 계량기는 시계를 맞출 때까지 2000년 시각 + `TIME_UNSYNCED` 표시로 기록함. 종류 12 가 '앞 시계가 안 맞춘 시계였음'으로 앞(old) → 새(new) 시각을 알리면 그 켜짐의 기록에 `unix_s + (new − old)` 를 닮.
>   - 고치는 범위(조심스럽게): 맞춘 뒤 첫 1분 보고(표시 없음 · 시각이 new 뒤 80초 안)의 순번 − 1 에서 시작해 **순번이 하나씩 이어지는** 표시 있는 기록만 (`unix_s` ≤ old · old − 8일 안 · 뒤로 갈수록 시각이 같거나 작음), **BOOT 표시 기록까지** (그 앞은 다른 켜짐). 순번이 비면 멈추고 그 기록이 늦게 오면 이어서 고침. 맞춘 뒤 첫 보고가 올 때까지는 안 고침(LTE 한 시간 묶음이면 다음 묶음까지 걸릴 수 있음) · 그 보고가 BOOT 면 고칠 것 없음.
>   - 원래 값은 그대로: `날짜.csv` · `lte-날짜.csv` 의 줄과 `unix_s` 는 안 바꿈. `latest.json` 의 `recent` · `last` 줄에 `unix_fix_s`(정수) · `time_fixed: true` 가 붙고, 고친 기록마다 `logs/lora/timefix-YYYY-MM-DD.csv`(날짜 = 고친 날)에 한 줄: `time, dev_eui, name, seq, unix_s, unix_fix_s, diff_s, event_seq` — 밀린 기록이 많아 `recent`(4시간치)에서 밀려난 것도 여기에는 남음. 진행 상태는 기기 칸 `timefix`(`fixes[].state` = `wait` · `open` · `done` · `none`, `end` 에 까닭).
>   - 못 고치는 것: 한 시간에 한 줄만 오는 판(링 못 씀 — 순번이 안 이어짐) · 맞춘 뒤 첫 보고가 안 온 것 · 이벤트 기록(켜짐 등)의 2000년 시각.
> - **종류 13 켜짐 → 켜짐 · 펌웨어 판 이력** `logs/lora/boot-history.jsonl`: 한 줄에 JSON 하나, **뒤에 보태기만 함**(고치거나 지우지 않음). `kind` = `boot` `{ms, time, eui, name, event_seq, start_unix, start, reason, reason_name, boot_cause, boot_cause_name, periodic, fault_code, abnormal_streak, lte_mark, lte_mark_counted, ring_dead, ota_trial, lte_mark_run, fault_pc, fw_version, fw(16진 8글자), text, via}` · `fw_change` `{old, new, event_seq, start_unix, via}`(판이 바뀔 때). 기기 칸 `boot`(가장 새 켜짐 기록 + `start_unix` · `rx_ms` · `text`) · `fw` `{ver, since_ms, prev}`. 워치독 · 오류 · LTE 를 켜다 꺼진 켜짐은 로그에 `이상 재시작: …` 한 줄(추적 사건 `boot_abnormal`).
> - **종류 14 LTE 연결 요약.** 기기 칸 `lte_sum`(풀어 낸 칸 + `start_unix` · `rx_ms` · `text`) · 로그 한 줄 · `logs/lora/lte-summary-YYYY-MM-DD.csv` (`time, dev_eui, name, event_seq, start, fails, streak, backoff_step, backoff_h, periodic, backoff_on, udp, last_code, last_code_name, last_data, last_data_name, last_err, csq, dbm, on_s, via, text` — 예/아니오 칸은 1 · 0).
> - **연락 간격은 기기마다.** LTE 전용 판(간격 늘리기를 켠 빌드 — 종류 14 의 `backoff_on` 으로 앎)은 묶음이 실패할 때마다 다음 묶음을 1 → 1 → 2 → 4 → 6시간으로 늦추므로 조용한 6시간이 정상일 수 있음. 수신기는 기기 칸 `contact_st` `{ms, lora_ms, lte_ms, mode}` 만 남기고, 지금 값은 읽는 쪽이 셈(`lora_rx.contact_state` = `meter_server._contact_state`):
>
>   | `mode` | 어떤 기기 | `expect_gap_s` | `contact` |
>   |---|---|---|---|
>   | `min` | LoRa 가 한 시간 안에 온 기기(PCB3_2) · 묶음이 아닌 LTE | 60 | 3분 넘으면 `lost` (전과 같음) |
>   | `hourly` | LTE 한 시간 묶음만 오고 간격 늘리기 알림이 없음 | 3600 | 75분 넘으면 `lost` (전과 같음) |
>   | `backoff` | 간격 늘리기를 켠 LTE 전용 판(PCB3_3) | 놓친 묶음 수 0 · 1 → 3600, 2 → 7200, 3 → 14400, 4 이상 → 21600 | `ok` · `late`(묶음을 놓쳤지만 7시간 안) · `lost`(7시간 넘음) |
>
>   묶음 예정 = 마지막 연락 뒤 1 · 2 · 4 · 8 · 14 · 20시간 …, 예정 + 15분을 넘기면 하나 놓친 것. 추적 사건도 같이 바뀜: 한 시간 묶음 기기(`hourly` · `backoff`)는 평소 묶음마다 내던 `60분 끊겼었음`을 안 내고, 75분을 넘겨 오면 `늦게 들어옴`(`mcu_late` · `lte_late` — backoff 기기가 7시간 안에) 또는 `끊겼었음`. PCB3_2 는 그대로.
>   - **받은 순번 시계는 안 늘림.** hold(3시간) · 빈 칸 건너뛰기(6시간)가 '연락이 이어졌다'고 보는 한도는 전과 같은 75분(`_ack_contact_ms`) — 간격 늘리기로 조용했던 시간은 계량기가 다시 보낼 기회가 없던 시간이라 세지 않음(돌아온 첫 줄에서 빈 칸을 건너뛰지 않음).
> - **페이지 도구**(`claude-page/meter_server.py`): `get_meter` 의 기기마다 `boot` · `fw` · `lte_sum` · `clock_last` · `expect_gap_s` · `contact` · `contact_st`(+ `age_s` · `missed` · `next_ms`), 1분 보고 줄에 `unix_fix_s` · `time_fixed`(나중에 고쳐진 줄은 `since_ms` 뒤여도 다시 실림), `events` 줄에 `clock` · `boot` · `lte`.

**12/18 바뀐 것 — 기록 찾아보기 도구 · 페이지 탭 · PCB3_3 2호** (`claude-page/meter_server.py` · `claude-page/web/meter.tpl.html` → `meter.html` · 저장소 `CMakeLists.txt`. 페이지 서버는 Claude 앱이 저장소 파일을 그대로 돌리므로 `deploy_mac.sh` 는 필요 없음)
- **새 도구 `get_logs(kind, date, q, dev_eui, offset, limit, newest_first)`** — 수신기가 이 맥에 남기는 기록 파일을 줄 단위로 돌려줌. 읽기만 함. `kind` 를 비우면 종류 목록 `kinds[{kind, label, form, dates, files, bytes}]`, 주면 `{ok, kind, label, form, columns, rows, total, offset, limit, truncated, dates, files}`. 종류는 `LOG_KINDS` 표의 12가지:

  | `kind` | 내용 | 꼴 | 파일 (기록 폴더 `~/bench/server/logs` 아래) |
  |---|---|---|---|
  | `min_lte` · `min_lora` | 1분 기록 (LTE · LoRa) | csv | `lora/lte-날짜.csv` · `lora/날짜.csv` |
  | `events` | 이벤트 | csv | `lora/events-날짜.csv` |
  | `live_lte` · `live_lora` | 빠른 보고 (LTE · LoRa) | csv | `lora/live-lte-날짜.csv` · `lora/live-날짜.csv` |
  | `timesync` | 시계 맞춤 | csv | `lora/timesync-날짜.csv` (`-c13` 처럼 끝이 붙은 것도) |
  | `timefix` · `lte_sum` | 시각 고침 · LTE 연결 요약 | csv | `lora/timefix-날짜.csv` · `lora/lte-summary-날짜.csv` |
  | `boot` · `cal` | 켜짐 이력 · 교정 · 영점 이력 | jsonl | `lora/boot-history.jsonl` · `lora/cal-history.jsonl` |
  | `rx` · `rxerr` | 수신기 로그 · 수신기 오류 로그 | text | `lora_rx.out.log` · `lora_rx.err.log` |

  - `date` = `YYYY-MM-DD` (날짜별 파일은 그 날 파일만 · jsonl 은 줄에 그 날짜 글이 있는 것만 · 글 로그 `rx` · `rxerr` 는 줄에 날짜가 안 찍혀 있어 날짜를 안 봄) · `q` = 찾을 글(빈칸으로 나눈 낱말이 모두 든 줄 · 대소문자 안 가림 · 120글자까지) · `dev_eui` = 그 기기 줄만(글 로그에는 DevEUI 대신 이름이 찍히므로 기기 이름으로도 찾음) · `offset` · `limit` = 조건에 맞는 줄 가운데 몇 번째부터 몇 줄 · `newest_first`(기본 True = 새 줄부터).
  - 한도: 한 번에 500줄(`LOG_LIMIT_MAX`, 기본 200) · 칸 하나 160글자(`LOG_CELL_MAX`) · 글 줄과 jsonl 의 `내용` 칸 600글자(`LOG_TEXT_MAX`) — 넘으면 자르고 `…` · 응답 전체 300 × 1024 글자 어림(`LOG_RESP_MAX`) — 넘으면 거기서 끊고 `truncated: true`. `total` 은 잘린 것과 상관없이 조건에 맞는 줄 수.
  - **파일 이름은 밖에서 받지 않음.** 부르는 쪽은 종류만 고르고, 서버는 표의 정규식에 맞는 파일만 읽음. 터널 주소 · 토큰 · 키가 든 것(`tunnel.log` · `credentials` · `lte_token` · `udp_keys` · `cmd/`)은 일부러 표에 안 넣었음. `latest.json` 도 이 도구로는 못 봄. 링크 파일과 기록 폴더 밖을 가리키는 파일도 안 읽음.
  - **가림**(`_log_redact`): `scheme://…` 주소 · 터널 주소 꼴 → `(주소 가림)` · `/lte/<토큰>` → `/lte/…` · `Bearer …` · 이름에 `token` · `key` · `password` · `passwd` · `secret` · `authorization` 이 든 `이름=값`(따옴표 · JSON 꼴 포함)과 `host=값` → `이름=(가림)` · `/Users/<이름>` → `~` · IPv4(포트 포함) → `(IP 가림)` · 글 로그와 jsonl 의 60자 넘는 16진 덩이 → `(16진 가림)` · CSV 에서 `hex` 칸이 아닌데 통째로 32자 넘는 16진인 칸과, 머리 이름이 비밀 꼴인 칸 → `(가림)`. **찾기 · `total` 도 가린 뒤의 글로 셈** (가려진 글을 찾을 글로 맞혀 보지 못하게). 12/18 기준 실제 기록에서 가려지는 것은 수신기 로그의 집 폴더 경로와 IP 뿐임.
  - `columns` 는 읽은 파일들의 머리 칸을 모은 것이라 쪽마다 같음. 머리보다 칸이 많은 옛 파일의 줄은 `+1` · `+2` … 칸에 나옴 (예: 머리가 생긴 뒤 칸이 늘어난 `live-lte-2026-12-17.csv` 의 SDP810 칸). 같은 날 파일이 둘이면(시계 맞춤의 `-c13`) 나중에 쓴 파일이 새것.
  - 새 도구는 **Claude 데스크톱 앱을 완전히 껐다 켜야** 뜸. 또 아티팩트의 쓰는 도구 선언에 서버 `host:gasmeter-lora` 의 `get_logs` 가 올라 있어야 페이지가 부를 수 있음 — 어느 쪽이 빠져도 로그 탭은 같은 글("기록 도구(get_logs)가 아직 없음")을 보임.
- **페이지 탭 = PCB3_2 · PCB3_3 1호 · PCB3_3 2호 · 로그 · 할 일.**
  - **탭은 기기 번호(DevEUI)로 기기를 고름** (`BOARDS` 의 `eui`, `boardOwns`). 이름 규칙(`match`)은 번호가 어느 탭에도 안 적힌 기기에만 쓰는 예비. 새 보드를 붙이면 `BOARDS` 에 번호를 적어 탭을 만들 것 — 이름만 맞춰서는 다른 탭의 명령(교정 · 영점 · 셀 문턱)과 섞일 수 있음.
  - 로그 탭의 **원본 내려받기**: 지금 고른 조건에 맞는 줄 전부를 `get_logs(full=True, limit=2000)` 로 이어 받아 한 파일로 저장(csv 종류는 BOM 붙은 CSV, jsonl · 글 로그는 원래 줄 그대로, 가림은 화면과 같음). 한 번에 300,000줄까지.
  - 타이머 CSV: 파일 이름 끝에 판 이름(`…_PCB3_3-2호.csv`), 내용 맨 끝에 `Device,<판>,<기기 이름>,<DevEUI>` 한 줄.
  - 브레드보드 탭은 이제 안 보임. 조각 `web/bb.css` · `bb.body.html` · `bb.app.js` 는 `build_page.py` 가 전처럼 `meter.html` 에 넣지만(`tpl-bb` · `bbApp`) 띄우는 곳이 없음.
  - 2호 탭(`pcb3_3_2`)은 기기 이름이 `pcb3-3-02` 로 끝나는 기기를 잡음 (지금 `gasmeter-pcb3-3-02` · DevEUI `8d8c4436300e3ae7`, 이름은 `lora_rx.py` 의 `LOCAL_NAMES`). 1호 탭은 이름에 `pcb3-3` 이 들어가되 `-02`–`-09` 로 끝나지 않는 기기.
  - 2호가 따로 쓰는 것: 공유 문서 `live/lora-pcb3_3-2` · 타이머 `live/timer2-pcb3_3-2` · 타이머 명령 `live/timer2-cmd-pcb3_3-2` · 교정 `live/cal2-pcb3_3-2`, localStorage 이름 앞머리 `meter.pcb3_3_2` (1호는 `live/lora-pcb3_3` · `live/timer2-pcb3_3` · `live/timer2-cmd-pcb3_3` · `live/cal2-pcb3_3` · `meter.pcb3_3`).
  - 셀 용량 기본값(`BOARDS` 의 `cap`): PCB3_3 1호는 3,100 mAh, PCB3_3 2호(12/18 에 5,100 mAh 셀을 끼움)와 PCB3_2 는 5,100 mAh. 화면에서 바꿔 그 브라우저에 저장된 값(`<앞머리>.cap2`)이 있으면 그 값이 이김.
  - 로그 탭은 처음 열 때 종류 목록과 첫 쪽을 한 번 읽고, 그 뒤로는 종류 · 날짜 · 기기 · 순서 · 줄 수를 고르거나 쪽을 넘기거나 **찾기**를 누를 때만 `get_logs` 를 부름 (자동 갱신 없음 — 새 줄을 보려면 찾기). 기록 파일이 이 맥에 있으므로 **페이지 주인이 이 맥에서 연 화면에서만** 됨. 공유받은 화면 · 다른 기기에서는 안내 글만 나옴.
- **PCB3_3 2호 빌드 폴더** (`SECRETS_UNIT=u2` → `boards/pcb3_3/u2/secrets.h` 의 2호 키. 두 폴더의 bin 에 2호 DevEUI 만 들어 있는 것 확인함):

  | 폴더 | 캐시 값 | 무엇 |
  |---|---|---|
  | `build.nosync/lte_hourly_ota_u2` | `OTA_ENABLE=ON` · `LIVE_REPORT_S=0` · `LTE_MINUTE=OFF` · `LIVE_PATHS=2` | 평소 판: 한 시간마다 LTE 묶음 + 원격 갱신 |
  | `build.nosync/lte_live2_u2` | `OTA_ENABLE=ON` · `LIVE_REPORT_S=2` · `LTE_MINUTE=ON` · `LIVE_PATHS=2` | 시험 판: 빠른 보고 + 1분 보고를 LTE 로. LTE 를 켜 둬서 셀을 훨씬 많이 씀 — 끝나면 한 시간 판으로 다시 구울 것 |

  - **`lte_live2_u2` 를 2초로 만들려면 두 가지가 다 필요함.** ① `CMAKE_C_FLAGS` 에 `-DAPP_LIVE_MIN_S=2u` (1호 폴더 `lte_live2` 의 값을 베낌) ② 빌드하는 동안만 `app.h` 의 `#define APP_LIVE_MIN_S 5u` 를 `#ifndef APP_LIVE_MIN_S … #endif` 로 감쌈 — 빌드 뒤 되돌리고 **커밋하지 않음**. 하나라도 빠지면 `app_set_live` 가 2 를 5 로 올려 5초마다 보냄 (12/18 10:24–10:32 의 2호가 그랬음). 10:33 에 둘 다 넣어 다시 구운 뒤로는 2초 간격으로 옴 (`live-lte-2026-12-18.csv`).
  - **`LTE_ONLY` 는 CMake 옵션이 아님.** 캐시의 `CMAKE_C_FLAGS` 끝에 `-DLTE_ONLY` 로 들어가 있어서, 폴더를 새로 만들면 오류 없이 빠짐 → LoRa 를 시작하고 묶음 간격 늘리기(1 · 2 · 4 · 6시간)도 안 켜진 판이 됨. 새 폴더는 있던 폴더의 값을 그대로 베껴 `-DCMAKE_C_FLAGS="…"` 로 줄 것 (보기 `grep '^CMAKE_C_FLAGS:' build.nosync/lte_hourly_ota/CMakeCache.txt`), 만든 뒤 `grep -c DLTE_ONLY <폴더>/build.ninja` 가 0 이 아닌지 봄.
  - 캐시의 `LTE_POST_HOST` · `LTE_POST_PATH` · `LTE_UDP_HOST` · `LTE_UDP_PORT` 값은 비밀(주소 · 토큰)임 — 문서 · 로그 · 채팅에 붙이지 말 것. 캐시를 볼 때도 이 네 줄은 빼고 봄.
- **갱신 파일은 호기마다 따로.** 2호 것은 `_u2` 폴더의 ELF 로 묶음: `python3 tools/ota_pack.py --elf build.nosync/lte_hourly_ota_u2/gasmeter_pcb3_3.elf --board 3 --eui 8d8c4436300e3ae7` → 이름 끝이 `-3ae7.ota`. 1호 파일(`-c92a.ota`)에는 1호의 키 · DevEUI 가 들어 있으므로 **2호에 알리지 말 것**.
- **PCB3_3 3호 (12/18, 공동 작업자 시험용으로 전달).** 키 `boards/pcb3_3/u3/secrets.h`(git 밖 — 이 맥에만 있음), 빌드 폴더 `build.nosync/lte_hourly_ota_u3` (2호 평소 판과 같은 캐시 값 + `SECRETS_UNIT=u3`), DevEUI `49ebd6c9997875c3`, UDP 키는 `udp_keys.json` 에 올림. `LOCAL_NAMES` 와 페이지 탭에는 안 넣음 (LTE 칩 없이 전달해 보고가 안 옴 — 칩을 넣으면 이름 · 탭부터 넣을 것). 새 호기 키 만들기: `u2/secrets.h` 를 베껴 DevEUI · AppKey 를 새로 뽑고 UDP 키 블록을 지운 뒤 `GM_SECRETS_H=boards/pcb3_3/u3/secrets.h python3 bench/server/gm_udp.py newkey <DevEUI>`.
- **2호 교정값 (12/18, 공기 · 2호 전용 · 가스계량기에 맞춘 임시 값).** HSC `c_re_a 0.899 · c_re_b −59.3 · c_re_min 2000`, SDP810 `0.912 · −32.9 · 1950`, 기체 설정 = 공기(점성 18.133 · S 110.4 · 몰 28.965), `zero_mode 13`(SDP810 따라가기 끔). 오전 시험대에 **분당 약 0.7 L 누설**이 있었고(계량기가 벤투리보다 더 셈), 그 자료로 맞춘 13:30 · 14:04 값은 버림 — 지금 값은 누설을 없앤 뒤 2점 + 앞 11점을 누설량과 함께 맞춘 것. **유량 시험 전에는 출구를 막고 계량기가 움직이는지부터 볼 것.** 현장(바이오가스)에 내기 전: 기체 설정 되돌리기 · SDP810 계수는 바이오가스로 따로. 보고서 = Claude Docs '벤투리 유량계 오차 시험 보고서 (3차, 2호 보드)'.
- **페이지 12/18.** 주인 화면의 "계량기 서버를 … 못 읽음" 띠를 없애고 제목 줄 오른쪽 알약에만 적음 (`state.pollErr` · `setConn(s, label, tip)` — 까닭은 알약에 마우스를 올리면). 허용이 필요하다는 띠 · 수신기에 보고가 안 온다는 띠 · 공유 화면의 띠는 그대로. 읽기 간격 `POLL_MS` 는 1000 (시험 동안 500 으로 썼다 되돌림).
- **PCB3_3 첫 켜기 (12/18 벤치에서 잰 대로 — 코드로는 확인할 수 없는 내용).** 배터리를 꽂으면 셀 보호 칩이 잠긴 채라 보드가 안 켜짐 (STLINK 가 읽는 타깃 전압 0.00 V). J_PV 에 5 V 를 한 번 주면 풀리고, 그 뒤로는 5 V 를 빼도 배터리만으로 켜져 있음. J_PV 는 벤치에 놓인 방향으로 아래 핀 = PV_IN(+) · 위 핀 = GND.

---

# (원래 안내) STM32 센서 서버 옮기기 (윈도우 → 맥)

NUCLEO-H563ZI 보드가 압력 센서 3개(HSC · ABP2 · SDP810)를 0.1초마다, 대기압 센서(BME280)와 가스 온도 센서(DS18B20)를 1초마다 읽어 랜선 MQTT 로 보냄. 수집기는 받은 줄을 모아 1초마다 한꺼번에(10줄씩) 파일에 씀.
이 폴더는 그 값을 받는 서버를 다른 PC(맥)로 옮기는 데 필요한 것을 모은 것임.

자세한 설명(센서, 통신 규격, 로그 형식)은 인수인계 문서에 있음:
https://claude.ai/artifact/ShFKYDtXbs58NjoWmxHPkA

배선은 여기:
https://claude.ai/artifact/1Ztv8tLEYPaSRbK39Utyh4

## 폴더 구성

| 폴더 | 내용 |
|---|---|
| `server/` | **수집기** `collector.py`. MQTT 로 받아 CSV 로 남김. 맥에서 돌릴 것은 이것 하나 |
| `mosquitto/` | 맥용 MQTT 브로커 설정 예시 |
| `secrets/` | 지금 쓰는 MQTT 계정 (비밀번호 들어 있음. **남에게 넘길 땐 이 폴더 빼기**) |
| `firmware/` | 보드 펌웨어 소스 (Zephyr). 서버 주소를 바꾸려면 다시 구워야 해서 넣음. BME280(I2C4 0x76) · DS18B20(D2 = PG14, 1-Wire) 읽기 포함 |
| `claude-page/` | Claude 데스크톱 앱에서 보는 실시간 페이지와 그 MCP 서버 (선택) |
| `sample_logs/` | 실제로 쌓인 로그 예시 |

## 맥에서 할 일

1. **맥 주소 고정.** 공유기 설정에서 맥에 항상 같은 주소가 가게 함(예: 172.30.1.10). 보드와 같은 공유기여야 함.

2. **브로커 설치.**
   ```
   brew install mosquitto
   cp mosquitto/mosquitto.conf /opt/homebrew/etc/mosquitto/mosquitto.conf
   mosquitto_passwd -c /opt/homebrew/etc/mosquitto/passwd h563     # 비밀번호는 secrets/credentials.txt 의 것
   brew services start mosquitto
   ```
   맥 방화벽이 켜져 있으면 mosquitto 의 들어오는 연결을 허용해야 함.

3. **수집기 실행.**
   ```
   cd server
   python3 -m venv .venv && source .venv/bin/activate
   pip install -r requirements.txt
   cp ../secrets/credentials.txt credentials.txt
   python collector.py
   ```
   `브로커 127.0.0.1:1883 연결됨` 이 나오면 됨. 기록은 `server/logs/` 에 쌓임.
   다른 폴더에 쌓으려면 `BENCH_LOG_DIR=/원하는/경로 python collector.py`.

4. **보드가 맥을 보게 바꾸기 (윈도우 PC 에서).** 보드 펌웨어에 서버 주소가 박혀 있어서 다시 구워야 함.
   - `firmware/bench/prj.conf` 맨 아래 `CONFIG_BENCH_MQTT_BROKER="172.30.1.1"` 을 맥 주소로 바꿈.
   - `secrets/secrets.conf` 를 `firmware/bench/secrets.conf` 로 복사.
   - 보드 USB 를 윈도우 PC 에 꽂고 빌드 · 굽기 (Git Bash, `C:\Users\solst\zephyrproject`):
     ```
     source .venv/Scripts/activate
     export ZEPHYR_BASE=/c/Users/solst/zephyrproject/zephyr
     west build -b nucleo_h563zi -d build_bench -p always <이 폴더>/firmware/bench
     west flash -d build_bench --runner stm32cubeprogrammer --conn-modifiers=mode=UR
     ```
   - 맥에서는 굽지 말 것. ST-LINK 가 혼자 끊겨서 실패했음.

5. **확인.** 수집기를 켜 둔 채 보드를 켜면 `server/logs/오늘날짜/시.csv` 에 1초마다 10줄씩 늘어남.
   안 늘면 `server/logs/board.log` 와 수집기 화면을 봄.

## 윈도우에서 수집기 켜 두기 (작업 스케줄러)

수집기를 Claude 앱 안에서 띄우면 앱이 꺼지거나 다시 켜질 때 같이 죽음. 그래서 윈도우 PC 에서는 작업 스케줄러가 띄움.

- 등록(한 번만, 관리자 권한 필요 없음): `server/register_collector_task.ps1` 실행 → 작업 이름 `STM bench collector`, 로그온 때 시작.
- 작업은 `server/run_collector.ps1` 을 돌리고, 이 스크립트가 수집기를 켜 둠. 수집기가 죽으면 5초 뒤 다시 켬.
- 로그는 덮어쓰지 않고 덧붙임: `collector.out.log`, `collector.err.log`(죽은 이유), `collector.run.log`(켜고 끈 시각 · 종료 코드). 모두 기록 폴더에 있음.
- 상태 `Get-ScheduledTask 'STM bench collector'`, 멈춤 `server/stop_collector.ps1`, 다시 켬 `Start-ScheduledTask …`, 지움 `Unregister-ScheduledTask … -Confirm:$false`.
- `Stop-ScheduledTask` 만 하면 스크립트만 꺼지고 파이썬 수집기는 남음. 그래서 끌 때는 `stop_collector.ps1` 을 씀. (남아 있어도 다음에 켤 때 `run_collector.ps1` 이 먼저 끄고 시작함)
- 경로(기록 폴더 · 파이썬 · 계정 파일)는 `run_collector.ps1` 맨 위에서 바꿈. 맥에서는 이 두 파일 대신 launchd 나 `nohup` 으로 띄우면 됨.

## 랜선이 빠졌을 때 (USB 시리얼로 대신 받기)

보드는 같은 줄을 랜선(MQTT)과 USB 시리얼 양쪽으로 찍음. 랜선으로 줄이 5초 넘게 안 오면 수집기가 보드 USB 시리얼에서 읽어 그대로 기록함.

- 켜는 법: 환경변수 `BENCH_SERIAL_PORT` 에 포트 이름 (윈도우 `COM3`, 맥 `/dev/tty.usbmodem…`). 비워 두면 안 씀. `run_collector.ps1` 에는 `COM3` 로 들어 있음. `pip install pyserial` 필요.
- 보드 USB 가 수집기가 도는 PC 에 꽂혀 있어야 함. 서버를 맥으로 옮긴 뒤에는 보드 USB 도 맥에 꽂아야 이 기능이 됨.
- CSV 의 `src` 열로 구분: `mqtt` = 랜선, `serial` = USB. 유량 · 적산 계산은 똑같음.
- 랜선으로 30초 동안 다시 잘 오면 포트를 놓고 랜선 줄만 씀. 두 길로 같은 줄이 오면 하나만 남김(줄 번호로 가림).
- COM 포트는 한 프로그램만 열 수 있음. 그래서 포트를 잡은 쪽이 읽은 측정 줄을 브로커의 `h563/bench/usb` 토픽으로 다시 보내고, 못 잡은 쪽이 그걸 받음. 수집기가 잡으면 Claude 페이지 서버가 받고, 페이지 서버가 잡으면 수집기가 받아 적음.
- 시리얼 터미널(보드 셸)을 써야 하면 기록 폴더에 빈 파일 `serial.pause` 를 만듦. 있는 동안은 수집기도 페이지 서버도 포트를 안 잡음(그동안 랜선이 없으면 기록도 멈춤). 끝나면 파일을 지움. 5초쯤 뒤 다시 받음.
- 포트를 잡고 놓은 때는 `board.log` 에 `[수집기] …` 로 남음. 랜선이 없을 때 보드가 10초마다 찍는 "주소 없음" 안내는 10분에 한 번만 남김.
- 줄이 끊긴 뒤 시리얼로 넘어가기까지 약 5초는 기록이 빔.

## 로그

```
<기록 폴더>/
  2026-11-18/
    12.csv      12시대 측정. 첫 줄이 열 이름
    12.jsonl    (기본은 안 남김. BENCH_JSONL=1 로 켜면) 한 줄에 JSON 하나씩, 보드 원문 raw 포함
  board.log     측정 줄이 아닌 보드 안내 (영점, I2C 스캔, 접속 · 끊김)
  latest.json   가장 최근 측정 하나 (웹 페이지가 읽기 쉬우라고 매번 덮어씀)
  totals.json   적산(누적 유량). 수집기를 껐다 켜도 이어지게 1초마다 저장
```

CSV 열(30개): `time, seq, src, period_ms, read_us, hsc_state, hsc_pa, hsc_c, abp2_state, abp2_pa, abp2_c, abp2_status, sdp_state, sdp_pa, sdp_c, bme_state, bme_pa, bme_c, bme_rh, ds_state, ds_c, rho_kgm3, flow_sdp_m3h, flow_sdp_nm3h, flow_hsc_m3h, flow_hsc_nm3h, total_hsc_m3, total_hsc_nm3, total_sdp_m3, total_sdp_nm3`

- 끝의 9 열(밀도 · 유량 4개 · 적산 4개)은 수집기가 계산해 붙이는 값. 아래 "유량", "적산" 절 참고.
- `bme_*` 는 BME280(대기압 Pa · 센서 둘레 온도 °C · 습도 %), `ds_c` 는 DS18B20(관 속 가스 온도 °C). 보드가 1초마다 읽고 그 값을 0.1초 줄마다 다시 붙임. 2026-11-20 21:51 부터 있는 열이고, 그 전 파일(24열)은 `시_old….csv` 로 옆에 남아 있음.

- `time` 은 수집기가 받은 시각(그 PC 의 현지 시각). 보드에는 시계가 없음.
- `seq` 는 보드가 켜질 때마다 1부터 다시 시작함.
- 상태가 `정상` 이 아니면 압력 · 온도 칸이 비어 있을 수 있음.
- 측정 주기는 0.1초(`CONFIG_BENCH_SAMPLE_PERIOD_MS=100`)라 1초에 10줄. 파일은 1초마다 한 번 열어 10줄을 한꺼번에 씀(`BENCH_FLUSH_S`).
- 기록은 CSV 만 남김. 하루 약 86만 줄, 약 170 MB(한 줄 약 195 바이트). 시간별 JSON 은 기본으로 꺼져 있고(`BENCH_JSONL=1` 로 켬, 하루 약 400 MB), 웹 페이지용 `latest.json` 한 파일은 항상 남음.

## 유량 (벤투리)

- 수집기가 줄마다 벤투리 유량을 계산해 CSV 끝 열과 `latest.json` 의 `flow` 에 넣음: `rho_kgm3`, `flow_sdp_m3h`, `flow_sdp_nm3h`, `flow_hsc_m3h`, `flow_hsc_nm3h`.
- 식은 문서 "바이오가스 계량기 계산식" 2 · 3절의 식 (`server/venturi.py`). 밀도는 일반 공기 기준(28.965 g/mol, 건조 공기라 습도는 안 씀). 절대압 = BME280 대기압 + ABP2 정압, 온도 = DS18B20 가스 온도 (2026-11-20 22:01 부터. 그 전에는 대기압 101,325 Pa 고정 · SDP810 칩 온도). BME280 이 안 읽히면 `venturi.json` 의 `p_atm_pa`, DS18B20 이 안 읽히면 SDP810 → HSC → ABP2 칩 온도로 대신함. 실제로 쓴 값과 출처는 `latest.json` 의 `flow.p_atm` · `flow.t`.
- 치수 · 가스 · 대기압은 `server/venturi.json`. 배치도 · 구성 상세 문서(https://claude.ai/artifact/FY1zFy8jA7vNj9TMuxcZ7G) 과 실물 확인으로 입구 16 mm, 목 4 mm(β 0.25, 문서에는 3.5 mm 로 적혀 있지만 실물은 4 mm), 가스는 일반 공기(0.028965 kg/mol). 현장 바이오가스(메탄 60 %, CO₂ 40 %)면 `gas_molar_kg` 를 0.02723 으로. 유출계수 C 는 11/20 가스계량기 비교 시험으로 맞춘 센서별 C(Re) 식(`venturi.json` 의 `C_re`, 시험 범위 Re 약 1,700~5,900 밖은 끝 값으로 고정). 이 계수는 시험 때 조건을 대기압 102,040 Pa · 가스 온도 25.0 °C 로 보고 새 밀도 기준으로 옮긴 값이라(C 약 0.57 % 커짐), 새 센서를 단 채로 계량기 시험을 다시 하면 그 값으로 바꿀 것. `p_atm_pa`(101,325)는 BME280 이 없을 때만 쓰는 대체값. 바꾸면 수집기를 다시 켤 것.
- 저유량 컷오프: 차압 0.5 Pa 미만은 유량 0 (`dp_cutoff_pa`). 0 점 잡음이 적산에 헛으로 쌓이지 않게.

## 교정 (유출계수 다시 맞추기)

유량 오차의 대부분은 유출계수 C 를 맞춘 시험 자료의 품질에서 옴(점이 적고, 한 점이 30~80 L 로 짧음). 그래서 계량기 비교 시험을 쌓아 가며 식을 다시 맞추는 길을 만들어 둠.

- 지금 쓰는 식은 `server/venturi_cal.json` (있으면 `venturi.json` 의 `C_re` 를 센서별로 덮어씀). 2026-11-20 22:20 부터 **C = a + b ÷ Re** (`"model": "inv"`): HSC a 0.97739 · b −158.91 (Re 1,725 아래는 끝 값), SDP810 a 0.93671 · b −134.55 (Re 1,774 아래는 끝 값). 낮 시험 7점 중 6점으로 맞춤(0.5 m³/h 점은 두 센서가 똑같이 −2.5 % 벗어나 계량기 읽기 쪽 문제로 보고 뺌). 남은 6점의 오차는 ±0.3 % 안쪽. 그 전의 log 식(`venturi.json` 에 그대로 있음)은 같은 점에서 ±1.5 %.
- 실시간 페이지 맨 아래쪽 **교정** 표가 이 일을 함: 구간 적산 타이머로 잰 뒤 '계량기 실제'를 넣고 **교정에 넣기** → 점이 표에 쌓임 → 표가 새 식과 점별 오차를 보여 줌 → **새 식 적용**.
  - 점마다 '기준 한계'(계량기 눈금 읽기 ±0.1 L 두 번 + 시작 · 끝 맞춤 ±1초씩)를 계산해, 한계가 작은 점(오래 잰 점)을 무겁게 침. 유량점마다 100 L 넘게 흘리면 한계가 ±0.5 % 아래.
  - 새 식으로도 기준 한계의 2배(최소 1.5 %)를 넘게 벗어나는 점은 색으로 표시됨. '쓰기' 체크를 끄면 그 점을 빼고 다시 맞춤.
  - 점 목록은 페이지의 공유 저장소(`live/cal`)에 있어 어느 기기에서나 보임. 적용은 보드 PC 페이지가 MCP 서버의 `set_c_re` 툴로 `venturi_cal.json` 을 쓰고(이전 값은 파일의 `history` 에 20개까지 남음), 수집기와 MCP 서버가 1초 안에 알아서 다시 읽음. 껐다 켤 필요 없음. `board.log` 에 `[설정] 벤투리 설정 다시 읽음` 줄이 남음.
  - `set_c_re` 는 처음 한 번 보드 PC 의 Claude 앱에서 허용을 눌러 줘야 함.
- 적용한 뒤의 줄만 새 식으로 계산됨. 그 전 CSV 의 유량 · 적산은 그때 식 그대로.
- 되돌리려면 `venturi_cal.json` 의 `history` 값을 다시 적용하거나, 파일을 지우면 `venturi.json` 의 식으로 돌아감.
- 맥에서 페이지 없이 수집기만 돌릴 때는 `venturi_cal.json` 을 손으로 고치면 됨(같은 형식). C 가 0.5~1.05 를 벗어나는 값은 무시됨.

## 적산 (누적 유량)

- 수집기가 줄마다 유량 × 측정 주기(0.1초)를 더함. CSV 끝 4 열 `total_hsc_m3`, `total_hsc_nm3`, `total_sdp_m3`, `total_sdp_nm3` 가 누적 부피(m³). `latest.json` 의 `totals` 에 오늘 누적(`today`)과 시작 시각(`since`)도 있음.
- `<기록 폴더>/totals.json` 에 1초마다 저장되어 껐다 켜도 이어짐. 처음부터 세려면 수집기를 끄고 `totals.json` 을 지움.
- 센서 오류 줄과 보드가 꺼져 있던 시간은 안 더함.
- HSC 는 눈금이 0.15 Pa 로 거칠어서 펌웨어가 세 가지를 함: ① 한 번 측정에 16번 읽어 평균 ② 1초 이동 평균(0.6 Pa 넘는 변화는 바로 따라감) ③ 흐름이 없을 때(SDP810 ±1 Pa 안쪽) 0점을 SDP810 에 천천히 맞춤. 흔들림(표준편차)이 0.24 → 0.03 Pa 로 줄었음. 설정은 `CONFIG_BENCH_HSC_OVERSAMPLE`, `_SMOOTH_TAU_MS`, `_SMOOTH_JUMP_MPA`, `_TRACK_SDP`, `_TRACK_TAU_S`.
- 그래도 0 근처에서는 HSC 유량이 0 ~ 수십 L/h 로 보일 수 있음(작은 흔들림이 제곱근으로 커짐). 낮은 유량은 SDP810 쪽이 기준.

## HSC 보정 (SDP810 기준)

- 펌웨어: `CONFIG_BENCH_HSC_GAIN_PPM`, `CONFIG_BENCH_HSC_OFFSET_MPA` (기본 1.0, 0). 찍는 값 = 기울기 × (읽은 값 − 켜질 때 영점) + 오프셋.
- 계산: 두 센서를 T자 관으로 같은 압력에 물리고 몇 단계 압력에서 기록한 뒤 `python server/hsc_fit.py <csv> --from HH:MM:SS --to HH:MM:SS`. 나온 두 줄을 `firmware/bench/prj.conf` 에 넣고 다시 굽기.
- 이미 보정이 들어간 보드의 로그로 다시 맞출 땐 `--gain-ppm`, `--offset-mpa` 에 그때 값을 넣어야 겹쳐서 계산됨 (부팅 때 board.log 에 찍힘).

## AWS 서버에 올릴 때

- 수집기를 **맥**에서 돌리면 CSV 는 맥의 `logs/` 에 쌓임. AWS 에서 보려면 주기적으로 올려야 함(rsync, S3 등).
- 수집기를 **AWS** 에서 돌리면 CSV 는 AWS 서버의 `logs/` 에 쌓임. 웹 라우트로 파일 목록 · 다운로드를 열거나 SSH 로 내려받아 봄.
- 보드는 암호화 없는 MQTT(1883)로만 보내고 숫자 IP 만 받음. 보드가 AWS 로 직접 보내면 비밀번호와 값이 인터넷에 그대로 노출됨. 권장: 보드 → 맥 브로커 → (TLS) → AWS. 맥 Mosquitto 에 브리지를 걸거나, 맥에서 수집한 CSV 를 올림.
- AWS 서버는 보통 UTC 라 `time` 열과 날짜 폴더가 9시간 늦게 찍힘. `TZ=Asia/Seoul python collector.py` 로 돌리거나 알고 쓸 것.
- 인터넷에 내놓기 전에 MQTT 비밀번호를 새로 바꿀 것. CSV 를 웹으로 열 때는 로그인 뒤에만 보이게 할 것.

## 웹 페이지에 올릴 때

- 가장 쉬운 길: 웹 서버가 `latest.json`(최신 값)과 `날짜/시.csv`(기록)를 읽어서 보여 줌.
- 실시간으로 받고 싶으면 웹 서버가 MQTT 토픽 `h563/bench/line` 을 직접 구독해도 됨. 줄 문법과 정규식은 `collector.py` 의 `parse_line` 그대로 쓰면 됨.
- 화면 디자인은 `claude-page/breadboard.html` 을 기준으로 삼으면 됨. 샘튼 브랜드 가이드(네이비 #081521 · #0c1f3b · #133254, 흰 글자 #fafcfe, 글꼴 Pretendard GOV)를 따른 화면: 왼쪽 채널 목록(ABP2 · HSC · SDP810 · 유량 둘), 오른쪽 큰 그래프(현재값 · 구간 통계 · 마우스 십자선 · 구간 선택 막대), 아래 적산 · 가스 밀도 요약. 밝은 테마 · 폰 화면도 됨.
- 이 화면의 원본은 `claude-page/web/breadboard.tpl.html`, 만드는 스크립트는 `web/build_page.py`(글꼴을 쓰인 글자만 남겨 넣고 샘튼 로고 벡터를 넣음). 글꼴 파일(5.4 MB)은 묶음에 없어서 스크립트가 알려 주는 주소에서 받아 `web/fonts/` 에 두면 됨.

## 아직 확인 안 된 것

- `collector.py` 는 윈도우에서만 돌려 봤음. 맥에서는 아직 안 돌려 봄(잠금 부분만 맥용 코드가 따로 있음).
- 맥용 Mosquitto 설정 경로는 Apple Silicon Homebrew 기준임. 인텔 맥은 `/usr/local/etc/mosquitto/`.
