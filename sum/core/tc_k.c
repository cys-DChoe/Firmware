#include <math.h>
#include "tc_k.h"

static double poly(const double *c, int n, double x)
{
    double y = 0.0;
    for (int i = n - 1; i >= 0; i--) {
        y = y * x + c[i];
    }
    return y;
}

double tc_k_mv_from_c(double t)
{
    static const double neg[] = {            /* −270–0 °C */
        0.000000000000E+00, 0.394501280250E-01, 0.236223735980E-04, -0.328589067840E-06,
        -0.499048287770E-08, -0.675090591730E-10, -0.574103274280E-12, -0.310888728940E-14,
        -0.104516093650E-16, -0.198892668780E-19, -0.163226974860E-22,
    };
    static const double pos[] = {            /* 0–1372 °C, + a0·exp(a1·(t − a2)²) */
        -0.176004136860E-01, 0.389212049750E-01, 0.185587700320E-04, -0.994575928740E-07,
        0.318409457190E-09, -0.560728448890E-12, 0.560750590590E-15, -0.320207200030E-18,
        0.971511471520E-22, -0.121047212750E-25,
    };
    if (t < 0.0) {
        return poly(neg, 11, t);
    }
    const double d = t - 0.126968600000E+03;
    return poly(pos, 10, t) + 0.118597600000E+00 * exp(-0.118343200000E-03 * d * d);
}

bool tc_k_c_from_mv(double mv, double *out_c)
{
    static const double a[] = {              /* −5.891–0 mV (−200–0 °C) */
        0.0000000E+00, 2.5173462E+01, -1.1662878E+00, -1.0833638E+00, -8.9773540E-01,
        -3.7342377E-01, -8.6632643E-02, -1.0450598E-02, -5.1920577E-04,
    };
    static const double b[] = {              /* 0–20.644 mV (0–500 °C) */
        0.000000E+00, 2.508355E+01, 7.860106E-02, -2.503131E-01, 8.315270E-02,
        -1.228034E-02, 9.804036E-04, -4.413030E-05, 1.057734E-06, -1.052755E-08,
    };
    static const double c[] = {              /* 20.644–54.886 mV (500–1372 °C) */
        -1.318058E+02, 4.830222E+01, -1.646031E+00, 5.464731E-02, -9.650715E-04,
        8.802193E-06, -3.110810E-08,
    };
    bool in_range = true;
    if (!(mv == mv)) {
        *out_c = 0.0;
        return false;
    }
    if (mv < TC_K_MV_MIN) {
        mv = TC_K_MV_MIN;
        in_range = false;
    } else if (mv > TC_K_MV_MAX) {
        mv = TC_K_MV_MAX;
        in_range = false;
    }
    if (mv < 0.0) {
        *out_c = poly(a, 9, mv);
    } else if (mv < 20.644) {
        *out_c = poly(b, 10, mv);
    } else {
        *out_c = poly(c, 7, mv);
    }
    return in_range;
}

bool tc_k_hot_c(double measured_uv, double cold_c, double *out_c)
{
    return tc_k_c_from_mv(measured_uv / 1000.0 + tc_k_mv_from_c(cold_c), out_c);
}
