# SUM 펌웨어 (nRF Connect SDK v3.4.3)
#   DK 시제품(가짜 온도 + RAM 플래시): ./sum/build_dk.sh
#   SUM v0.1 실제 보드(sum_v01.conf + sum_v01.overlay): ./sum/build_sum.sh
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(sum_app)

set(SUM_CORE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
set(GM_CORE ${CMAKE_CURRENT_SOURCE_DIR}/../../Core)   # 가스 계량기와 같은 SPI NOR 명령 코드(w25q.c)를 같이 씀

target_sources(app PRIVATE
  src/main.c
  src/ble.c
  ${SUM_CORE}/sumrec.c
  ${SUM_CORE}/sumlog.c
  ${SUM_CORE}/sumproto.c
  ${SUM_CORE}/tc_k.c
  ${SUM_CORE}/summeas.c
  ${SUM_CORE}/ads1118.c
  ${GM_CORE}/Src/w25q.c
)
target_include_directories(app PRIVATE src ${SUM_CORE})
# w25q.h 하나만 쓰므로 Core/Inc 전체 대신 그 파일만 보이게 함(같은 이름 헤더가 섞이지 않게)
set(GM_INC ${CMAKE_CURRENT_BINARY_DIR}/gm_inc)
file(MAKE_DIRECTORY ${GM_INC})
configure_file(${GM_CORE}/Inc/w25q.h ${GM_INC}/w25q.h COPYONLY)
target_include_directories(app PRIVATE ${GM_INC})
if(CONFIG_SUM_HW_V01)
  target_sources(app PRIVATE src/hw_sum.c)
else()
  target_sources(app PRIVATE src/hw_dk.c src/ram_flash.c)
endif()
