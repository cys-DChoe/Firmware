/* K형 열전대 환산 — NIST ITS-90 (NIST Monograph 175) 다항식
 *   정방향: 온도(°C) → 기전력(mV), −270–1372 °C
 *   역방향: 기전력(mV) → 온도(°C), −200–1372 °C (−5.891–54.886 mV), 오차 ±0.05 °C 안
 * 냉접점 보상: 잰 전압은 E(뜨거운 쪽) − E(보드 쪽) 이므로, 보드 온도의 기전력을 더한 뒤 역방향으로 품.
 * 계수는 맥 시험(tests/host/test_tc.c)이 표준 표 값 30점과 맞대 봄.
 */
#pragma once

#include <stdbool.h>

#define TC_K_MV_MIN  (-5.891)
#define TC_K_MV_MAX  54.886

double tc_k_mv_from_c(double t_c);
/* 범위 밖이면 false (out 은 끝 값으로 잘라 넣음) */
bool tc_k_c_from_mv(double mv, double *out_c);
/* 잰 전압(µV) + 보드(냉접점) 온도 → 뜨거운 쪽 온도 */
bool tc_k_hot_c(double measured_uv, double cold_c, double *out_c);
