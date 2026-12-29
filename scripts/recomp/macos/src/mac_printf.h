/* The UCRT's printf over guest memory (mac_printf.c). */
#ifndef ISAAC_MAC_PRINTF_H
#define ISAAC_MAC_PRINTF_H

#include <stddef.h>
#include <stdint.h>

/* the `options` word of __stdio_common_v*printf */
#define ISAAC_PRINTF_LEGACY_VSNPRINTF   0x01u
#define ISAAC_PRINTF_STANDARD_SNPRINTF  0x02u
#define ISAAC_PRINTF_STANDARD_ROUNDING  0x20u

/* One conversion: spec is "%[flags]conv", conv one of fFeEgGaA; width and prec
 * are resolved by the caller, prec -1 when absent. Returns the full length. */
int isaac_x86_fmt_double(char *out, size_t cap, const char *spec, int width, int prec, unsigned options, double v);

/* Host buffer, guest format and va_list: returns the full length, -1 on error. */
int isaac_x86_vsnprintf(char *out, size_t cap, uint64_t options, uint32_t fmt, uint32_t ap, uint32_t caller);

/* The bodies of __stdio_common_vsprintf, _vsprintf_s and _vsnprintf_s. */
int isaac_guest_vsprintf(uint64_t options, uint32_t buf, uint32_t n, uint32_t fmt, uint32_t ap, uint32_t caller);
int isaac_guest_vsprintf_s(uint64_t options, uint32_t buf, uint32_t n, uint32_t fmt, uint32_t ap, uint32_t caller);
int isaac_guest_vsnprintf_s(uint64_t options, uint32_t buf, uint32_t n, uint32_t count, uint32_t fmt, uint32_t ap,
                            uint32_t caller);
#endif
