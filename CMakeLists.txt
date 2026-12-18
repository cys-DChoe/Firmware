cmake_minimum_required(VERSION 3.22)

# 맥: source ~/toolchains/env.sh
#     cmake -S . -B build.nosync -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake
#     cmake --build build.nosync
if(NOT CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_TOOLCHAIN_FILE ${CMAKE_CURRENT_SOURCE_DIR}/cmake/arm-none-eabi.cmake)
endif()
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug)
endif()

project(gasmeter C ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(TP ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
set(DEV ${TP}/cmsis-device-h5)
set(HAL ${TP}/stm32h5xx-hal-driver)

# 쓰는 HAL 모듈만 컴파일 (Core/Inc/stm32h5xx_hal_conf.h 에서 켠 것과 맞춤)
set(HAL_SOURCES
  ${HAL}/Src/stm32h5xx_hal.c
  ${HAL}/Src/stm32h5xx_hal_adc.c
  ${HAL}/Src/stm32h5xx_hal_adc_ex.c
  ${HAL}/Src/stm32h5xx_hal_cortex.c
  ${HAL}/Src/stm32h5xx_hal_dma.c
  ${HAL}/Src/stm32h5xx_hal_dma_ex.c
  ${HAL}/Src/stm32h5xx_hal_exti.c
  ${HAL}/Src/stm32h5xx_hal_flash.c
  ${HAL}/Src/stm32h5xx_hal_flash_ex.c
  ${HAL}/Src/stm32h5xx_hal_gpio.c
  ${HAL}/Src/stm32h5xx_hal_i2c.c
  ${HAL}/Src/stm32h5xx_hal_i2c_ex.c
  ${HAL}/Src/stm32h5xx_hal_icache.c
  ${HAL}/Src/stm32h5xx_hal_pwr.c
  ${HAL}/Src/stm32h5xx_hal_pwr_ex.c
  ${HAL}/Src/stm32h5xx_hal_rcc.c
  ${HAL}/Src/stm32h5xx_hal_rcc_ex.c
  ${HAL}/Src/stm32h5xx_hal_rtc.c
  ${HAL}/Src/stm32h5xx_hal_rtc_ex.c
  ${HAL}/Src/stm32h5xx_hal_spi.c
  ${HAL}/Src/stm32h5xx_hal_spi_ex.c
  ${HAL}/Src/stm32h5xx_hal_uart.c
  ${HAL}/Src/stm32h5xx_hal_uart_ex.c
)
# 원격 갱신(OTA_ENABLE)일 때만 더 들어가는 HAL: 서명 검사용 PKA + 그것이 쓰는 RNG
set(HAL_OTA_SOURCES
  ${HAL}/Src/stm32h5xx_hal_pka.c
  ${HAL}/Src/stm32h5xx_hal_rng.c
  ${HAL}/Src/stm32h5xx_hal_rng_ex.c
)

# ---------- 보드 펌웨어: 판마다 따로 (boards/<판>/board.h · pins.h) ----------
# 공통 코드(Core/)는 하나, 판마다 다른 것(핀 · 있는 센서)만 boards/ 폴더에 둠.
#   gasmeter_pcb3_2.elf — 11/18 주문한 판 (기본, 보드 오면 이것부터)
#   gasmeter_pcb3_3.elf — 다음 판 (SDP810 · DS18B20 헤더, PA9 GND)
# 한 판만: cmake --build build.nosync --target gasmeter_pcb3_3.elf
set(GASMETER_SOURCES
  Core/Src/main.c
  Core/Src/meter.c
  Core/Src/report.c
  Core/Src/hsc.c
  Core/Src/abp2.c
  Core/Src/bmp280.c
  Core/Src/sensors.c
  Core/Src/sdp810.c
  Core/Src/ds18b20.c
  Core/Src/onewire_stm32.c
  Core/Src/i2c_stm32.c
  Core/Src/i2c_timing.c
  Core/Src/rak3172.c
  Core/Src/lora_uart_stm32.c
  Core/Src/w25q.c
  Core/Src/ring.c
  Core/Src/flash_spi_stm32.c
  Core/Src/lowpower.c
  Core/Src/lowpower_stm32.c
  Core/Src/nvlog.c
  Core/Src/persist.c
  Core/Src/nv_w25q.c
  Core/Src/nv_edata.c
  Core/Src/app.c
  Core/Src/batt.c
  Core/Src/wdg_stm32.c
  Core/Src/lte.c
  Core/Src/gmudp.c
  Core/Src/ota.c
  Core/Src/sha256.c
  Core/Src/ota_stm32.c
  Core/Src/lte_uart_stm32.c
  Core/Src/batt_stm32.c
  Core/Src/log.c
  Core/Src/syscalls.c
  Core/Src/stm32h5xx_it.c
  Core/Src/stm32h5xx_hal_msp.c
  ${DEV}/Source/Templates/system_stm32h5xx.c
  ${DEV}/Source/Templates/gcc/startup_stm32h563xx.s
  ${HAL_SOURCES}
)
option(LTE_TEST_AT_BOOT "켤 때 LTE 시험을 한 번 함 (벤치용)" OFF)
option(RESET_TOTALS "켤 때 누적 사용량 · 횟수를 0 으로 (벤치용 — 끝나면 OFF 로 다시 구울 것)" OFF)
option(LORA_DIAG "켤 때 LoRa 모듈과 주고받은 날 글자를 로그에 찍음 (벤치용)" OFF)
set(LIVE_REPORT_S 0 CACHE STRING "빠른 보고 간격 s (0 = 끔, 5 이상, 벤치용 — 늘 1 s 측정이라 배터리를 많이 씀, 끝나면 0 으로)")
set(LTE_POST_HOST "" CACHE STRING "빠른 보고를 LTE 로도 보낼 서버 이름 (https, 비우면 안 보냄 — 벤치용, LTE 를 켜 둬서 배터리를 많이 씀)")
set(LTE_POST_PATH "" CACHE STRING "그 서버의 경로 (예: /lte/<수신기 토큰> — 토큰은 저장소에 올리지 말 것)")
set(LTE_UDP_HOST "" CACHE STRING "LTE 보고를 HTTPS 대신 UDP 로 보낼 서버 이름 · IP (비우면 안 씀 — secrets.h 의 SECRET_UDP_KEY 필요, 12/7)")
set(LTE_UDP_PORT 0 CACHE STRING "그 서버의 UDP 포트 (수신기 기본 8092)")
option(LTE_MINUTE "1분 보고를 LTE 로도: 빠른 보고 없이도 LTE 보고 연결을 늘 열어 둠 (LTE_POST_HOST · LTE_UDP_HOST 필요, 셀을 많이 씀)" OFF)
set(LIVE_PATHS 3 CACHE STRING "빠른 보고를 보내는 길: 1 = LoRa · 2 = LTE · 3 = 둘 다 (LTE_POST_HOST · LTE_UDP_HOST 가 있을 때만 뜻이 있음)")
# UDP 주소만 주고 포트를 빼면(또는 범위 밖이면) 소리 없이 UDP 를 안 쓰던 것 → 설정 때 멈춤 (12/7 검수 작은 것 7)
if(LTE_UDP_HOST AND NOT (LTE_UDP_PORT GREATER 0 AND LTE_UDP_PORT LESS 65536))
  message(FATAL_ERROR "LTE_UDP_HOST 를 주면 LTE_UDP_PORT 도 1–65535 로 줘야 함 (지금 '${LTE_UDP_PORT}')")
endif()
if(LTE_UDP_PORT GREATER 0 AND NOT LTE_UDP_HOST)
  message(FATAL_ERROR "LTE_UDP_PORT 만 있고 LTE_UDP_HOST 가 없음")
endif()
set(BATT_THR_INIT "" CACHE STRING "셀 문턱 처음 값 '멈춤,다시,LTE' mV (예: 3000,3200,3000) — 저장된 문턱이 없을 때만 넣음, 그 뒤는 명령 09 · 페이지로 (12/3)")
set(BATT_CAL_ACTUAL_MV 0 CACHE STRING "셀 보정: 멀티미터로 잰 셀 전압 mV (0 = 안 함, 벤치용 — 끝나면 0 으로)")
set(LDSCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/boards/STM32H563ZGTX_FLASH.ld)   # 두 판 같은 MCU · 같은 링커 스크립트

# ---------- 원격 갱신 (OTA) ----------
# 평소 빌드는 꺼 둠 (한 번 받는 데 LTE 데이터 약 0.4 MB) — 시험할 때만 -DOTA_ENABLE=ON.
# 꺼도 '켤 때 확인 · 확정 · 되돌리기' 와 저장 자리 가져오기는 들어감 (ota_stm32.h · nv_edata.h — 은행을 안 바꾼 보드에선 하는 일 없음).
option(OTA_ENABLE "원격 갱신: LTE 로 새 판을 받아 은행을 바꿈 (시험할 때만 켬)" OFF)
set(OTA_SELFTEST 0 CACHE STRING "원격 갱신 보드 쪽 자체 점검 (벤치용, OTA_ENABLE 필요 — ota_stm32.h): 1 = 켤 때 가정 확인 로그 · 2 = + 이 판을 저쪽 은행에 베껴 은행 바꾸기 시험 · 끝나면 0")
# 판 번호 FW_VERSION (32비트): 비워 두면 cmake 를 돌린(configure) 때의 UTC Unix 초 — 코드만 고치고 다시 빌드하면 번호가 그대로이므로,
# 올릴 판을 만들 때는 cmake 를 다시 돌리거나 -DFW_VERSION=0x… 로 정해 줄 것. 한 번 정해 주면 캐시에 남음 (되돌리기: -DFW_VERSION=).
# 판 안에는 글자 "GMFWVER:XXXXXXXX"(16진 대문자 8자)로도 들어감 — 묶는 도구(tools/ota_pack.py)가 .bin 에서 찾음.
set(FW_VERSION "" CACHE STRING "판 번호 32비트 (비우면 configure 때의 UTC Unix 초, 예: 0x6B0E5000)")
if(FW_VERSION STREQUAL "")
  string(TIMESTAMP FW_VERSION_NUM "%s" UTC)
else()
  set(FW_VERSION_NUM "${FW_VERSION}")
endif()
math(EXPR FW_VERSION_HEX "(${FW_VERSION_NUM}) & 0xFFFFFFFF" OUTPUT_FORMAT HEXADECIMAL)   # 0x6b0e5000
string(SUBSTRING "${FW_VERSION_HEX}" 2 -1 FW_VERSION_HEX)
string(TOUPPER "${FW_VERSION_HEX}" FW_VERSION_HEX)
string(LENGTH "${FW_VERSION_HEX}" FW_VERSION_LEN)
while(FW_VERSION_LEN LESS 8)
  set(FW_VERSION_HEX "0${FW_VERSION_HEX}")
  string(LENGTH "${FW_VERSION_HEX}" FW_VERSION_LEN)
endwhile()
message(STATUS "FW_VERSION = 0x${FW_VERSION_HEX} · OTA_ENABLE = ${OTA_ENABLE}")
# 번호는 main.c 에만 넘김 — 번호가 바뀌어도 그 파일만 다시 컴파일됨
set_property(SOURCE Core/Src/main.c APPEND PROPERTY COMPILE_DEFINITIONS
  FW_VERSION=0x${FW_VERSION_HEX}u "FW_VERSION_TAG=\"GMFWVER:${FW_VERSION_HEX}\"")

# 같은 판 여러 대 (12/17): 대마다 기기 키가 달라야 함 — SECRETS_UNIT=u2 면 boards/<판>/u2/secrets.h 를 먼저 씀 (없는 판은 그대로).
# 키 파일은 저장소에 안 올라감(.gitignore 의 secrets.h). 빈 값 = 1호(boards/<판>/secrets.h)
set(SECRETS_UNIT "" CACHE STRING "같은 판의 몇 호기 키를 쓸지 (빈 값 = 1호, u2 = boards/<판>/u2/secrets.h)")
# BOARD = boards/ 아래 폴더 이름, BOARD_ID = 원격 갱신 파일의 보드 번호 (2 = PCB3_2 · 3 = PCB3_3, ota.h 꼬리 설명)
function(add_gasmeter BOARD BOARD_ID)
  set(T gasmeter_${BOARD}.elf)
  set(B gasmeter_${BOARD})
  add_executable(${T} ${GASMETER_SOURCES})
  target_compile_definitions(${T} PRIVATE STM32H563xx USE_HAL_DRIVER OTA_BOARD_ID=${BOARD_ID})
  # 판마다 다른 기기 키 (12/15): boards/<판>/secrets.h 가 있으면 그 판은 그걸 씀(include 경로가 Core/Inc 보다 앞) — 저장소엔 안 올라감.
  # 정의가 바뀌어 그 판 오브젝트가 다시 컴파일되므로, 옛 Core/Inc/secrets.h 로 만든 오브젝트가 남지 않음
  set(UNIT_DIR "")
  if(NOT SECRETS_UNIT STREQUAL "" AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/boards/${BOARD}/${SECRETS_UNIT}/secrets.h)
    set(UNIT_DIR boards/${BOARD}/${SECRETS_UNIT})
  endif()
  if(UNIT_DIR OR EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/boards/${BOARD}/secrets.h)
    target_compile_definitions(${T} PRIVATE BOARD_OWN_SECRETS=1)
  endif()
  if(OTA_ENABLE)
    target_compile_definitions(${T} PRIVATE OTA_ENABLE)
    target_sources(${T} PRIVATE ${HAL_OTA_SOURCES})
    if(OTA_SELFTEST GREATER 0)
      target_compile_definitions(${T} PRIVATE OTA_SELFTEST=${OTA_SELFTEST})
    endif()
  endif()
  if(LTE_TEST_AT_BOOT)
    target_compile_definitions(${T} PRIVATE LTE_TEST_AT_BOOT)
  endif()
  if(RESET_TOTALS)
    target_compile_definitions(${T} PRIVATE RESET_TOTALS)
  endif()
  if(LORA_DIAG)
    target_compile_definitions(${T} PRIVATE LORA_DIAG)
  endif()
  if(LIVE_REPORT_S GREATER 0)
    target_compile_definitions(${T} PRIVATE LIVE_REPORT_S=${LIVE_REPORT_S})
  endif()
  if(BATT_THR_INIT MATCHES "^[0-9]+,[0-9]+,[0-9]+$")
    target_compile_definitions(${T} PRIVATE BATT_THR_INIT=${BATT_THR_INIT})
  endif()
  if(BATT_CAL_ACTUAL_MV GREATER 0)
    target_compile_definitions(${T} PRIVATE BATT_CAL_ACTUAL_MV=${BATT_CAL_ACTUAL_MV})
  endif()
  if(LTE_POST_HOST AND LTE_POST_PATH)
    target_compile_definitions(${T} PRIVATE "LTE_POST_HOST=\"${LTE_POST_HOST}\"" "LTE_POST_PATH=\"${LTE_POST_PATH}\"")
  endif()
  if(LTE_UDP_HOST AND LTE_UDP_PORT GREATER 0)
    target_compile_definitions(${T} PRIVATE "LTE_UDP_HOST=\"${LTE_UDP_HOST}\"" LTE_UDP_PORT=${LTE_UDP_PORT})
  endif()
  if((LTE_POST_HOST AND LTE_POST_PATH) OR (LTE_UDP_HOST AND LTE_UDP_PORT GREATER 0))
    target_compile_definitions(${T} PRIVATE LIVE_PATHS=${LIVE_PATHS})
    if(LTE_MINUTE)
      target_compile_definitions(${T} PRIVATE LTE_MINUTE)
    endif()
  endif()
  target_include_directories(${T} PRIVATE
    ${UNIT_DIR}
    boards/${BOARD}
    Core/Inc
    ${DEV}/Include
    ${HAL}/Inc
    ${TP}/cmsis_core/Include
  )
  target_compile_options(${T} PRIVATE
    $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Wno-unused-parameter>
    $<$<CONFIG:Debug>:-Og -g3>
    $<$<CONFIG:Release>:-Os -g>
  )
  target_link_libraries(${T} PRIVATE m)
  target_link_options(${T} PRIVATE
    -T${LDSCRIPT}
    -Wl,-Map=${B}.map,--cref
    -Wl,--print-memory-usage
    -u _printf_float          # 로그에 누적량 · 영점 소수 찍기 (newlib-nano 는 기본으로 빠져 있음)
  )
  set_target_properties(${T} PROPERTIES LINK_DEPENDS ${LDSCRIPT})
  add_custom_command(TARGET ${T} POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O ihex $<TARGET_FILE:${T}> ${B}.hex
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${T}> ${B}.bin
    COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${T}>
  )
endfunction()

add_gasmeter(pcb3_2 2)
add_gasmeter(pcb3_3 3)

# ---------- Nucleo-H563ZI 브레드보드 LoRa 벤치 (bench/nucleo_lora/main.c) ----------
# 보드 펌웨어와 따로 만듦: cmake --build build.nosync --target bench_lora.elf
# 넣기: ./tools/flash.sh build.nosync/bench_lora.elf   (Nucleo 원래 Zephyr 벤치는 build.nosync/backup/ 에 백업)
set(BENCH ${CMAKE_CURRENT_SOURCE_DIR}/bench/nucleo_lora)
add_executable(bench_lora.elf EXCLUDE_FROM_ALL
  ${BENCH}/main.c
  ${BENCH}/wioe5.c
  ${BENCH}/bme280.c
  ${BENCH}/sdp810.c
  ${BENCH}/ds18b20.c
  ${BENCH}/it.c
  Core/Src/hsc.c
  Core/Src/abp2.c
  Core/Src/report.c
  Core/Src/i2c_stm32.c
  Core/Src/i2c_timing.c
  Core/Src/lora_uart_stm32.c
  Core/Src/log.c
  Core/Src/syscalls.c
  Core/Src/stm32h5xx_hal_msp.c
  ${DEV}/Source/Templates/system_stm32h5xx.c
  ${DEV}/Source/Templates/gcc/startup_stm32h563xx.s
  ${HAL_SOURCES}
)
target_compile_definitions(bench_lora.elf PRIVATE STM32H563xx USE_HAL_DRIVER)
target_include_directories(bench_lora.elf PRIVATE
  ${BENCH}
  boards/pcb3_2               # stm32h5xx_hal_msp.c 의 로그 · LoRa 핀(Nucleo 와 같은 자리)
  Core/Inc
  ${DEV}/Include
  ${HAL}/Inc
  ${TP}/cmsis_core/Include
)
target_compile_options(bench_lora.elf PRIVATE
  $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Wno-unused-parameter>
  $<$<CONFIG:Debug>:-Og -g3>
  $<$<CONFIG:Release>:-Os -g>
)
target_link_libraries(bench_lora.elf PRIVATE m)
target_link_options(bench_lora.elf PRIVATE
  -T${LDSCRIPT}
  -Wl,-Map=bench_lora.map,--cref
  -Wl,--print-memory-usage
  -u _printf_float
)
set_target_properties(bench_lora.elf PROPERTIES LINK_DEPENDS ${LDSCRIPT})
