// Force-included into every CORE-MATH file (cmake/XbeRecomp.cmake). The x86-64 builds target CPUs without FMA
// (-march=x86-64-v2), where clang turns __builtin_fma into a call to the C runtime's fma: route it to the SDK's own,
// which is exact on every CPU (runtime/cpu/det_fma.c). arm64 always has FMA, so the builtin stays an instruction there.
#pragma once
#if defined(__x86_64__) && !defined(__FMA__)
double xbe_fma(double a, double b, double c);
#define __builtin_fma xbe_fma
#endif
