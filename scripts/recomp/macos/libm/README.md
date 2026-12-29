# The game's libm

The PC build takes its math from Microsoft's x86 `ucrtbase.dll`. Online play
compares a CRC over the raw bits of every entity's position and velocity, so the
port computes the same bits instead of calling the host's libm.

| Files | What | Origin |
| --- | --- | --- |
| `intel_*.c` | sin cos tan asin acos atan exp log log10 pow | Intel's IA-32 SSE2 libm, 3-clause BSD, from bionic `android-9.0.0_r1` `libm/x86`; transcribed by `import_intel.py`, licence kept in each file |
| `intel_sse2.h` | the SSE2 subset those use, as portable vector C | this repository |
| `isaac_x87.c` | FPATAN, FPREM, FSIN/FCOS/FPTAN, RCPSS as Intel CPUs do them | this repository |
| `crt_math.c` | ucrtbase's NaN and error results; floor, ldexp, roundf, ... | this repository |

Nothing here comes from Microsoft. Compile with `-ffp-contract=off -fno-builtin`:
a fused multiply-add changes results.

## Where results can differ from a Windows PC

Measured against ucrtbase 10.0.19041 and 10.0.26100, which agree with each other
on every sampled argument, with `tests/test_numerics_crt.py` (200,000 arguments per range). No
result ever differed once rounded to `float`, and no difference exceeded one
unit in the last place of a `double`.

| Function | doubles that differ |
| --- | --- |
| sin cos tan (SSE2 range), acos, sqrt, fmod, floor, ceil, roundf, fminf, copysignf, nextafterf | none |
| asin | 0.006 % |
| pow | 0.1 %; none for integer to integer |
| exp | 0.6 % |
| atan | 0.2 to 0.8 % |
| log, log10 | 1.0 and 1.3 % within 1 % of 1; at most 0.015 % elsewhere |

ucrtbase carries another revision of these last five, with other polynomials.

- `atan2`, and sin/cos above 90112 and tan above 12800, are x87 instructions in
  ucrtbase. The models match Rosetta 2 on every special pair and all but 3 of
  120,000 random arguments, and match exact arithmetic rounded to 64 and then 53
  bits. Intel allows its CPUs one unit in the 64th bit, and AMD's reduce by a
  longer pi, so PCs can differ among themselves here.
- `ldexp` into the subnormal range rounds half to even like 10.0.26100; 10.0.19041
  truncates.
- Wine and Proton (Steam Deck) have their own math code, derived from musl. A
  Steam Deck therefore already differs from Windows in the last bit; how often
  was not measured.
