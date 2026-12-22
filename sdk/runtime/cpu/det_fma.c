// fma(a, b, c) = a * b + c rounded once (to nearest, ties to even), for CORE-MATH on x86-64 builds without FMA
// instructions (external/core-math/xbe_cm_config.h). Uses the CPU's FMA when it has one (and the OS saves the AVX
// registers), else computes the exact sum in 128-bit integers. Both give the same, correctly rounded, result.
#include <stdint.h>
#include <string.h>

#if defined(__x86_64__)
#include <cpuid.h>
#include <immintrin.h>

typedef unsigned __int128 u128;

static int clz128(u128 v) {
    uint64_t hi = (uint64_t)(v >> 64);
    return hi ? __builtin_clzll(hi) : 64 + __builtin_clzll((uint64_t)v);
}

// a finite non-zero double as sign, 53-bit integer mantissa and the exponent of its lowest bit
static void split(double d, int* sign, uint64_t* m, int* e) {
    uint64_t b;
    memcpy(&b, &d, 8);
    *sign = (int)(b >> 63);
    int be = (int)((b >> 52) & 0x7FF);
    *m = b & ((1ull << 52) - 1);
    if (be) *m |= 1ull << 52;
    else be = 1;
    *e = be - 1075;
}

// value = m * 2^e, m < 2^53 (exact), with the sign
static double make(int sign, uint64_t m, int e) {
    double v = __builtin_ldexp((double)m, e);
    return sign ? -v : v;
}

static u128 shift_right_sticky(u128 v, int s) {
    if (s <= 0) return v;
    if (s >= 127) return v != 0;
    u128 lost = v & (((u128)1 << s) - 1);
    return (v >> s) | (lost != 0);
}

double xbe_fma_soft(double a, double b, double c) {
    // an infinite or NaN factor, a NaN addend or a zero factor: the plain expression gives the fused result
    if (!__builtin_isfinite(a) || !__builtin_isfinite(b) || __builtin_isnan(c) || a == 0 || b == 0) return a * b + c;
    // finite a and b: their exact product is finite, so an infinite c is the answer (a * b could have overflowed)
    if (__builtin_isinf(c)) return c;
    // c zero: the exact product rounded once, keeping its sign even when it underflows to zero
    if (c == 0) return a * b;
    int sa, sb, sc, ea, eb, ec;
    uint64_t ma, mb, mc;
    split(a, &sa, &ma, &ea);
    split(b, &sb, &mb, &eb);
    split(c, &sc, &mc, &ec);
    int sp = sa ^ sb;
    // both terms with their top bit at bit 125: the product's 106 bits and c's 53 lose nothing, and 72 or more bits
    // under the final 53 hold the rest (a sticky bit is enough once one term has been shifted right past them)
    u128 p = (u128)ma * mb;
    int ep = ea + eb;
    int sh = clz128(p) - 2;
    p <<= sh;
    ep -= sh;
    u128 z = mc;
    int ez = ec;
    sh = clz128(z) - 2;
    z <<= sh;
    ez -= sh;
    int e;
    if (ep >= ez) {
        z = shift_right_sticky(z, ep - ez);
        e = ep;
    } else {
        p = shift_right_sticky(p, ez - ep);
        e = ez;
    }
    u128 m;
    int sign;
    if (sp == sc) {
        m = p + z;
        sign = sp;
    } else if (p >= z) {
        m = p - z;
        sign = sp;
    } else {
        m = z - p;
        sign = sc;
    }
    if (m == 0) return 0.0;  // an exact zero sum rounds to +0
    // round m * 2^e to 53 bits, or fewer where the result is subnormal (lowest bit 2^-1074)
    int top = 127 - clz128(m);
    int drop = top - 52;
    if (e + drop < -1074) drop = -1074 - e;
    if (drop <= 0) return make(sign, (uint64_t)m, e);
    if (drop > 127) return sign ? -0.0 : 0.0;
    u128 q = m >> drop;
    u128 rem = m & (((u128)1 << drop) - 1);
    u128 half = (u128)1 << (drop - 1);
    if (rem > half || (rem == half && (q & 1))) q++;
    return make(sign, (uint64_t)q, e + drop);  // q <= 2^53; ldexp gives infinity on overflow
}

__attribute__((target("fma"))) static double fma_hw(double a, double b, double c) {
    return _mm_cvtsd_f64(_mm_fmadd_sd(_mm_set_sd(a), _mm_set_sd(b), _mm_set_sd(c)));
}

static int has_fma(void) {
    unsigned eax, ebx, ecx, edx;
    if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx)) return 0;
    if (!(ecx & (1u << 12)) || !(ecx & (1u << 27)) || !(ecx & (1u << 28))) return 0;  // FMA, OSXSAVE, AVX
    unsigned lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    return (lo & 6) == 6;  // the OS saves the XMM and YMM registers
}

static volatile int g_fma = -1;

double xbe_fma(double a, double b, double c) {
    int f = g_fma;
    if (f < 0) g_fma = f = has_fma();
    return f ? fma_hw(a, b, c) : xbe_fma_soft(a, b, c);
}
#endif
