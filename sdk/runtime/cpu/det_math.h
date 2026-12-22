#pragma once
// The maths that can change the game's state, the same on every platform: CORE-MATH's correctly rounded functions
// (external/core-math). Online play is lockstep, so Windows, Linux and Android must compute the game bit for bit
// alike, and each platform's C library rounds sin, pow and the rest a little differently. Square roots, floor and
// the like are exact everywhere already and stay the compiler's. Float versions round the double result.
extern "C" {
double cr_sin(double);
double cr_cos(double);
double cr_tan(double);
double cr_asin(double);
double cr_acos(double);
double cr_atan(double);
double cr_atan2(double, double);
double cr_exp2(double);
double cr_log(double);
double cr_log2(double);
double cr_log10(double);
double cr_pow(double, double);
}

namespace detm {
#define DETM_1(name)                                                   \
    inline double name(double v) { return cr_##name(v); }              \
    inline float name(float v) { return float(cr_##name(double(v))); }
#define DETM_2(name)                                                                        \
    inline double name(double a, double b) { return cr_##name(a, b); }                      \
    inline float name(float a, float b) { return float(cr_##name(double(a), double(b))); }
DETM_1(sin)
DETM_1(cos)
DETM_1(tan)
DETM_1(asin)
DETM_1(acos)
DETM_1(atan)
DETM_1(exp2)
DETM_1(log)
DETM_1(log2)
DETM_1(log10)
DETM_2(atan2)
DETM_2(pow)
#undef DETM_1
#undef DETM_2
}  // namespace detm
