/* The math functions the PC build of the game gets from Microsoft's x86
 * ucrtbase.dll, reproduced bit for bit. See README.md in this directory. */
#ifndef ISAAC_LIBM_H
#define ISAAC_LIBM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Intel's SSE2 routines (intel_*.c), as called by _libm_sse2_*_precise */
double isaac_intel_sin(double x);
double isaac_intel_cos(double x);
double isaac_intel_tan(double x);
double isaac_intel_asin(double x);
double isaac_intel_acos(double x);
double isaac_intel_atan(double x);
double isaac_intel_exp(double x);
double isaac_intel_log(double x);
double isaac_intel_log10(double x);
double isaac_intel_pow(double x, double y);
/* RCPSS as Intel CPUs compute it, normal positive input and result only */
uint32_t isaac_intel_rcpss(uint32_t bits);

/* x87 instructions, result rounded to 64 bits and then stored as a double */
double isaac_x87_sin(double x);            /* FSIN  */
double isaac_x87_cos(double x);            /* FCOS  */
double isaac_x87_tan(double x);            /* FPTAN */
double isaac_x87_atan2(double y, double x);/* FPATAN */
double isaac_x87_scale(double lo, double hi, double pow2);  /* (hi*lo+hi)*pow2 */

double isaac_fmod(double x, double y);     /* FPREM loop: exact */

/* ucrtbase's exports */
double isaac_crt_sin(double x);
double isaac_crt_cos(double x);
double isaac_crt_tan(double x);
double isaac_crt_asin(double x);
double isaac_crt_acos(double x);
double isaac_crt_atan(double x);
double isaac_crt_exp(double x);
double isaac_crt_log(double x);
double isaac_crt_log10(double x);
double isaac_crt_pow(double x, double y);
double isaac_crt_sqrt(double x);
double isaac_crt_floor(double x);
double isaac_crt_ceil(double x);
float  isaac_crt_roundf(float x);
double isaac_crt_modf(double x, double *ip);
double isaac_crt_ldexp(double x, int n);
double isaac_crt_frexp(double x, int *e);
float  isaac_crt_copysignf(float a, float b);
float  isaac_crt_fminf(float a, float b);
float  isaac_crt_nextafterf(float a, float b);
int    isaac_crt_fdclass(float x);

#ifdef __cplusplus
}
#endif
#endif
