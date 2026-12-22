# CORE-MATH (subset)

Correctly rounded double-precision maths from INRIA's CORE-MATH project, MIT licence (see LICENSE).

- Source: https://gitlab.inria.fr/core-math/core-math, commit 441f0ee772d5643ff21b223ebdaf320505302694 (2026-12-22)
- Copied unchanged: `src/binary64/<fn>/<fn>.c` and the headers they include, for sin, cos, tan, asin, acos, atan,
  atan2, exp2, log, log2, log10 and pow. Each defines `cr_<fn>`.

Why: online play is lockstep, so every PC has to compute the game bit for bit the same. Each platform's C library
(Microsoft's UCRT, glibc, Android's bionic) rounds these functions slightly differently. A correctly rounded result is
the one nearest the true value, so it is the same everywhere by definition. The game code (`cpu/freestanding/cmath`),
the CRT maths hooks (`xdk/crt_math.cpp`) and the game hooks call these through `cpu/det_math.h`.

Built by `cmake/XbeRecomp.cmake` as `xbe_core_math`, with `-ffp-contract=off` and `xbe_cm_config.h` force-included:
on x86-64 builds without FMA instructions, `__builtin_fma` becomes `xbe_fma` (`runtime/cpu/det_fma.c`), which uses the
CPU's FMA when it has one and an exact software version otherwise. Both give the one correctly rounded answer.
