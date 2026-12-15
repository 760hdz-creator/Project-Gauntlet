/* Deterministic math for the lifted x87 code (lift.py: fsin fcos fsincos fptan fpatan fyl2x f2xm1).
 *
 * The host C libraries (UCRT on Windows, glibc on Linux) may differ in the last bit of sin, cos, tan, atan2, log2 and
 * exp2. Netplay runs the same game on both and every machine must compute the same frames, so the lifted code calls
 * these gt_* functions instead: musl 1.2.5's implementations (MIT, runtime/src/musl/COPYRIGHT), built from the same
 * source everywhere, using only IEEE double + - * / that every compiler and CPU rounds the same way (no FMA: the
 * fused path in log2.c is turned off, and contraction is off for this file). */
#include <math.h>
#include <stdint.h>
#ifdef __clang__
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif
#undef __FP_FAST_FMA

#define sin gt_sin
#define cos gt_cos
#define tan gt_tan
#define atan gt_atan
#define atan2 gt_atan2
#define log2 gt_log2
#define exp2 gt_exp2
#define __sin gt__sin
#define __cos gt__cos
#define __tan gt__tan
#define __rem_pio2 gt__rem_pio2
#define __rem_pio2_large gt__rem_pio2_large
#define __math_oflow gt__math_oflow
#define __math_uflow gt__math_uflow
#define __math_divzero gt__math_divzero
#define __math_invalid gt__math_invalid
#define __exp_data gt__exp_data
#define __log2_data gt__log2_data

#include "musl/libm.h"
double __math_oflow(uint32_t sign) { double y = 0x1p769; return (sign ? -y : y) * 0x1p769; }
double __math_uflow(uint32_t sign) { double y = 0x1p-767; return (sign ? -y : y) * 0x1p-767; }
double __math_divzero(uint32_t sign) { double y = 0.0; return (sign ? -1.0 : 1.0) / y; }
double __math_invalid(double x) { return (x - x) / (x - x); }

#include "musl/__sin.c"
#include "musl/__cos.c"
#define pio4 tan_pio4
#define pio4lo tan_pio4lo
#include "musl/__tan.c"
#undef pio4
#undef pio4lo
#include "musl/__rem_pio2_large.c"
#include "musl/__rem_pio2.c"
#include "musl/sin.c"
#include "musl/cos.c"
#include "musl/tan.c"
#include "musl/atan.c"
#include "musl/atan2.c"
#include "musl/log2_data.c"
#include "musl/log2.c"
#undef T
#undef N
#undef OFF
#undef A
#undef B
#include "musl/exp_data.c"
#include "musl/exp2.c"
