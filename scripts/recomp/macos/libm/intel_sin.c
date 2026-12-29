/*
Copyright (c) 2014, Intel Corporation
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

    * Redistributions of source code must retain the above copyright notice,
    * this list of conditions and the following disclaimer.

    * Redistributions in binary form must reproduce the above copyright notice,
    * this list of conditions and the following disclaimer in the documentation
    * and/or other materials provided with the distribution.

    * Neither the name of Intel Corporation nor the names of its contributors
    * may be used to endorse or promote products derived from this software
    * without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

/******************************************************************************/
//                     ALGORITHM DESCRIPTION
//                     ---------------------
//
//     1. RANGE REDUCTION
//
//     We perform an initial range reduction from X to r with
//
//          X =~= N * pi/32 + r
//
//     so that |r| <= pi/64 + epsilon. We restrict inputs to those
//     where |N| <= 932560. Beyond this, the range reduction is
//     insufficiently accurate. For extremely small inputs, 
//     denormalization can occur internally, impacting performance.
//     This means that the main path is actually only taken for
//     2^-252 <= |X| < 90112.
//
//     To avoid branches, we perform the range reduction to full
//     accuracy each time.
//
//          X - N * (P_1 + P_2 + P_3)
//
//     where P_1 and P_2 are 32-bit numbers (so multiplication by N
//     is exact) and P_3 is a 53-bit number. Together, these
//     approximate pi well enough for all cases in the restricted
//     range.
//
//     The main reduction sequence is:
//
//             y = 32/pi * x
//             N = integer(y)
//     (computed by adding and subtracting off SHIFTER)
//
//             m_1 = N * P_1
//             m_2 = N * P_2
//             r_1 = x - m_1
//             r = r_1 - m_2
//     (this r can be used for most of the calculation)
//
//             c_1 = r_1 - r
//             m_3 = N * P_3
//             c_2 = c_1 - m_2
//             c = c_2 - m_3
//
//     2. MAIN ALGORITHM
//
//     The algorithm uses a table lookup based on B = M * pi / 32
//     where M = N mod 64. The stored values are:
//       sigma             closest power of 2 to cos(B)
//       C_hl              53-bit cos(B) - sigma
//       S_hi + S_lo       2 * 53-bit sin(B)
//
//     The computation is organized as follows:
//
//          sin(B + r + c) = [sin(B) + sigma * r] +
//                           r * (cos(B) - sigma) +
//                           sin(B) * [cos(r + c) - 1] +
//                           cos(B) * [sin(r + c) - r]
//
//     which is approximately:
//
//          [S_hi + sigma * r] +
//          C_hl * r +
//          S_lo + S_hi * [(cos(r) - 1) - r * c] +
//          (C_hl + sigma) * [(sin(r) - r) + c]
//
//     and this is what is actually computed. We separate this sum
//     into four parts:
//
//          hi + med + pols + corr
//
//     where
//
//          hi       = S_hi + sigma r
//          med      = C_hl * r
//          pols     = S_hi * (cos(r) - 1) + (C_hl + sigma) * (sin(r) - r)
//          corr     = S_lo + c * ((C_hl + sigma) - S_hi * r)
//
//     3. POLYNOMIAL
//
//     The polynomial S_hi * (cos(r) - 1) + (C_hl + sigma) *
//     (sin(r) - r) can be rearranged freely, since it is quite
//     small, so we exploit parallelism to the fullest.
//
//          psc4       =   SC_4 * r_1
//          msc4       =   psc4 * r
//          r2         =   r * r
//          msc2       =   SC_2 * r2
//          r4         =   r2 * r2
//          psc3       =   SC_3 + msc4
//          psc1       =   SC_1 + msc2
//          msc3       =   r4 * psc3
//          sincospols =   psc1 + msc3
//          pols       =   sincospols *
//                         <S_hi * r^2 | (C_hl + sigma) * r^3>
//
//     4. CORRECTION TERM
//
//     This is where the "c" component of the range reduction is
//     taken into account; recall that just "r" is used for most of
//     the calculation.
//
//          -c   = m_3 - c_2
//          -d   = S_hi * r - (C_hl + sigma)
//          corr = -c * -d + S_lo
//
//     5. COMPENSATED SUMMATIONS
//
//     The two successive compensated summations add up the high
//     and medium parts, leaving just the low parts to add up at
//     the end.
//
//          rs        =  sigma * r
//          res_int   =  S_hi + rs
//          k_0       =  S_hi - res_int
//          k_2       =  k_0 + rs
//          med       =  C_hl * r
//          res_hi    =  res_int + med
//          k_1       =  res_int - res_hi
//          k_3       =  k_1 + med
//
//     6. FINAL SUMMATION
//
//     We now add up all the small parts:
//
//          res_lo = pols(hi) + pols(lo) + corr + k_1 + k_3
//
//     Now the overall result is just:
//
//          res_hi + res_lo
//
//     7. SMALL ARGUMENTS
//
//     If |x| < SNN (SNN meaning the smallest normal number), we
//     simply perform 0.1111111 cdots 1111 * x. For SNN <= |x|, we
//     do 2^-55 * (2^55 * x - x).
//
// Special cases:
//  sin(NaN) = quiet NaN, and raise invalid exception
//  sin(INF) = NaN and raise invalid exception
//  sin(+/-0) = +/-0
//
/******************************************************************************/

/* Transcribed from bionic android-9.0.0_r1 libm/x86/s_sin.S by
 * import_intel.py; edit that script, not this file. */
#include "intel_sse2.h"

static const uint32_t T[572] __attribute__((aligned(16))) = {
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
    0x00000000u, 0x3ff00000u, 0x176d6d31u, 0xbf73b92eu, 0xbc29b42cu, 0x3fb917a6u,
    0xe0000000u, 0xbc3e2718u, 0x00000000u, 0x3ff00000u, 0x011469fbu, 0xbf93ad06u,
    0x3c69a60bu, 0x3fc8f8b8u, 0xc0000000u, 0xbc626d19u, 0x00000000u, 0x3ff00000u,
    0x939d225au, 0xbfa60beau, 0x2ed59f06u, 0x3fd29406u, 0xa0000000u, 0xbc75d28du,
    0x00000000u, 0x3ff00000u, 0x866b95cfu, 0xbfb37ca1u, 0xa6aea963u, 0x3fd87de2u,
    0xe0000000u, 0xbc672cedu, 0x00000000u, 0x3ff00000u, 0x73fa1279u, 0xbfbe3a68u,
    0x3806f63bu, 0x3fde2b5du, 0x20000000u, 0x3c5e0d89u, 0x00000000u, 0x3ff00000u,
    0x5bc57974u, 0xbfc59267u, 0x39ae68c8u, 0x3fe1c73bu, 0x20000000u, 0x3c8b25ddu,
    0x00000000u, 0x3ff00000u, 0x53aba2fdu, 0xbfcd0dfeu, 0x25091dd6u, 0x3fe44cf3u,
    0x20000000u, 0x3c68076au, 0x00000000u, 0x3ff00000u, 0x99fcef32u, 0x3fca8279u,
    0x667f3bcdu, 0x3fe6a09eu, 0x20000000u, 0xbc8bdd34u, 0x00000000u, 0x3fe00000u,
    0x94247758u, 0x3fc133ccu, 0x6b151741u, 0x3fe8bc80u, 0x20000000u, 0xbc82c5e1u,
    0x00000000u, 0x3fe00000u, 0x9ae68c87u, 0x3fac73b3u, 0x290ea1a3u, 0x3fea9b66u,
    0xe0000000u, 0x3c39f630u, 0x00000000u, 0x3fe00000u, 0x7f909c4eu, 0xbf9d4a2cu,
    0xf180bdb1u, 0x3fec38b2u, 0x80000000u, 0xbc76e0b1u, 0x00000000u, 0x3fe00000u,
    0x65455a75u, 0xbfbe0875u, 0xcf328d46u, 0x3fed906bu, 0x20000000u, 0x3c7457e6u,
    0x00000000u, 0x3fe00000u, 0x76acf82du, 0x3fa4a031u, 0x56c62ddau, 0x3fee9f41u,
    0xe0000000u, 0x3c8760b1u, 0x00000000u, 0x3fd00000u, 0x0e5967d5u, 0xbfac1d1fu,
    0xcff75cb0u, 0x3fef6297u, 0x20000000u, 0x3c756217u, 0x00000000u, 0x3fd00000u,
    0x0f592f50u, 0xbf9ba165u, 0xa3d12526u, 0x3fefd88du, 0x40000000u, 0xbc887df6u,
    0x00000000u, 0x3fc00000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x3ff00000u,
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x0f592f50u, 0x3f9ba165u,
    0xa3d12526u, 0x3fefd88du, 0x40000000u, 0xbc887df6u, 0x00000000u, 0xbfc00000u,
    0x0e5967d5u, 0x3fac1d1fu, 0xcff75cb0u, 0x3fef6297u, 0x20000000u, 0x3c756217u,
    0x00000000u, 0xbfd00000u, 0x76acf82du, 0xbfa4a031u, 0x56c62ddau, 0x3fee9f41u,
    0xe0000000u, 0x3c8760b1u, 0x00000000u, 0xbfd00000u, 0x65455a75u, 0x3fbe0875u,
    0xcf328d46u, 0x3fed906bu, 0x20000000u, 0x3c7457e6u, 0x00000000u, 0xbfe00000u,
    0x7f909c4eu, 0x3f9d4a2cu, 0xf180bdb1u, 0x3fec38b2u, 0x80000000u, 0xbc76e0b1u,
    0x00000000u, 0xbfe00000u, 0x9ae68c87u, 0xbfac73b3u, 0x290ea1a3u, 0x3fea9b66u,
    0xe0000000u, 0x3c39f630u, 0x00000000u, 0xbfe00000u, 0x94247758u, 0xbfc133ccu,
    0x6b151741u, 0x3fe8bc80u, 0x20000000u, 0xbc82c5e1u, 0x00000000u, 0xbfe00000u,
    0x99fcef32u, 0xbfca8279u, 0x667f3bcdu, 0x3fe6a09eu, 0x20000000u, 0xbc8bdd34u,
    0x00000000u, 0xbfe00000u, 0x53aba2fdu, 0x3fcd0dfeu, 0x25091dd6u, 0x3fe44cf3u,
    0x20000000u, 0x3c68076au, 0x00000000u, 0xbff00000u, 0x5bc57974u, 0x3fc59267u,
    0x39ae68c8u, 0x3fe1c73bu, 0x20000000u, 0x3c8b25ddu, 0x00000000u, 0xbff00000u,
    0x73fa1279u, 0x3fbe3a68u, 0x3806f63bu, 0x3fde2b5du, 0x20000000u, 0x3c5e0d89u,
    0x00000000u, 0xbff00000u, 0x866b95cfu, 0x3fb37ca1u, 0xa6aea963u, 0x3fd87de2u,
    0xe0000000u, 0xbc672cedu, 0x00000000u, 0xbff00000u, 0x939d225au, 0x3fa60beau,
    0x2ed59f06u, 0x3fd29406u, 0xa0000000u, 0xbc75d28du, 0x00000000u, 0xbff00000u,
    0x011469fbu, 0x3f93ad06u, 0x3c69a60bu, 0x3fc8f8b8u, 0xc0000000u, 0xbc626d19u,
    0x00000000u, 0xbff00000u, 0x176d6d31u, 0x3f73b92eu, 0xbc29b42cu, 0x3fb917a6u,
    0xe0000000u, 0xbc3e2718u, 0x00000000u, 0xbff00000u, 0x00000000u, 0x00000000u,
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0xbff00000u,
    0x176d6d31u, 0x3f73b92eu, 0xbc29b42cu, 0xbfb917a6u, 0xe0000000u, 0x3c3e2718u,
    0x00000000u, 0xbff00000u, 0x011469fbu, 0x3f93ad06u, 0x3c69a60bu, 0xbfc8f8b8u,
    0xc0000000u, 0x3c626d19u, 0x00000000u, 0xbff00000u, 0x939d225au, 0x3fa60beau,
    0x2ed59f06u, 0xbfd29406u, 0xa0000000u, 0x3c75d28du, 0x00000000u, 0xbff00000u,
    0x866b95cfu, 0x3fb37ca1u, 0xa6aea963u, 0xbfd87de2u, 0xe0000000u, 0x3c672cedu,
    0x00000000u, 0xbff00000u, 0x73fa1279u, 0x3fbe3a68u, 0x3806f63bu, 0xbfde2b5du,
    0x20000000u, 0xbc5e0d89u, 0x00000000u, 0xbff00000u, 0x5bc57974u, 0x3fc59267u,
    0x39ae68c8u, 0xbfe1c73bu, 0x20000000u, 0xbc8b25ddu, 0x00000000u, 0xbff00000u,
    0x53aba2fdu, 0x3fcd0dfeu, 0x25091dd6u, 0xbfe44cf3u, 0x20000000u, 0xbc68076au,
    0x00000000u, 0xbff00000u, 0x99fcef32u, 0xbfca8279u, 0x667f3bcdu, 0xbfe6a09eu,
    0x20000000u, 0x3c8bdd34u, 0x00000000u, 0xbfe00000u, 0x94247758u, 0xbfc133ccu,
    0x6b151741u, 0xbfe8bc80u, 0x20000000u, 0x3c82c5e1u, 0x00000000u, 0xbfe00000u,
    0x9ae68c87u, 0xbfac73b3u, 0x290ea1a3u, 0xbfea9b66u, 0xe0000000u, 0xbc39f630u,
    0x00000000u, 0xbfe00000u, 0x7f909c4eu, 0x3f9d4a2cu, 0xf180bdb1u, 0xbfec38b2u,
    0x80000000u, 0x3c76e0b1u, 0x00000000u, 0xbfe00000u, 0x65455a75u, 0x3fbe0875u,
    0xcf328d46u, 0xbfed906bu, 0x20000000u, 0xbc7457e6u, 0x00000000u, 0xbfe00000u,
    0x76acf82du, 0xbfa4a031u, 0x56c62ddau, 0xbfee9f41u, 0xe0000000u, 0xbc8760b1u,
    0x00000000u, 0xbfd00000u, 0x0e5967d5u, 0x3fac1d1fu, 0xcff75cb0u, 0xbfef6297u,
    0x20000000u, 0xbc756217u, 0x00000000u, 0xbfd00000u, 0x0f592f50u, 0x3f9ba165u,
    0xa3d12526u, 0xbfefd88du, 0x40000000u, 0x3c887df6u, 0x00000000u, 0xbfc00000u,
    0x00000000u, 0x00000000u, 0x00000000u, 0xbff00000u, 0x00000000u, 0x00000000u,
    0x00000000u, 0x00000000u, 0x0f592f50u, 0xbf9ba165u, 0xa3d12526u, 0xbfefd88du,
    0x40000000u, 0x3c887df6u, 0x00000000u, 0x3fc00000u, 0x0e5967d5u, 0xbfac1d1fu,
    0xcff75cb0u, 0xbfef6297u, 0x20000000u, 0xbc756217u, 0x00000000u, 0x3fd00000u,
    0x76acf82du, 0x3fa4a031u, 0x56c62ddau, 0xbfee9f41u, 0xe0000000u, 0xbc8760b1u,
    0x00000000u, 0x3fd00000u, 0x65455a75u, 0xbfbe0875u, 0xcf328d46u, 0xbfed906bu,
    0x20000000u, 0xbc7457e6u, 0x00000000u, 0x3fe00000u, 0x7f909c4eu, 0xbf9d4a2cu,
    0xf180bdb1u, 0xbfec38b2u, 0x80000000u, 0x3c76e0b1u, 0x00000000u, 0x3fe00000u,
    0x9ae68c87u, 0x3fac73b3u, 0x290ea1a3u, 0xbfea9b66u, 0xe0000000u, 0xbc39f630u,
    0x00000000u, 0x3fe00000u, 0x94247758u, 0x3fc133ccu, 0x6b151741u, 0xbfe8bc80u,
    0x20000000u, 0x3c82c5e1u, 0x00000000u, 0x3fe00000u, 0x99fcef32u, 0x3fca8279u,
    0x667f3bcdu, 0xbfe6a09eu, 0x20000000u, 0x3c8bdd34u, 0x00000000u, 0x3fe00000u,
    0x53aba2fdu, 0xbfcd0dfeu, 0x25091dd6u, 0xbfe44cf3u, 0x20000000u, 0xbc68076au,
    0x00000000u, 0x3ff00000u, 0x5bc57974u, 0xbfc59267u, 0x39ae68c8u, 0xbfe1c73bu,
    0x20000000u, 0xbc8b25ddu, 0x00000000u, 0x3ff00000u, 0x73fa1279u, 0xbfbe3a68u,
    0x3806f63bu, 0xbfde2b5du, 0x20000000u, 0xbc5e0d89u, 0x00000000u, 0x3ff00000u,
    0x866b95cfu, 0xbfb37ca1u, 0xa6aea963u, 0xbfd87de2u, 0xe0000000u, 0x3c672cedu,
    0x00000000u, 0x3ff00000u, 0x939d225au, 0xbfa60beau, 0x2ed59f06u, 0xbfd29406u,
    0xa0000000u, 0x3c75d28du, 0x00000000u, 0x3ff00000u, 0x011469fbu, 0xbf93ad06u,
    0x3c69a60bu, 0xbfc8f8b8u, 0xc0000000u, 0x3c626d19u, 0x00000000u, 0x3ff00000u,
    0x176d6d31u, 0xbf73b92eu, 0xbc29b42cu, 0xbfb917a6u, 0xe0000000u, 0x3c3e2718u,
    0x00000000u, 0x3ff00000u, 0x55555555u, 0xbfc55555u, 0x00000000u, 0xbfe00000u,
    0x11111111u, 0x3f811111u, 0x55555555u, 0x3fa55555u, 0x1a01a01au, 0xbf2a01a0u,
    0x16c16c17u, 0xbf56c16cu, 0xa556c734u, 0x3ec71de3u, 0x1a01a01au, 0x3efa01a0u,
    0x1a600000u, 0x3d90b461u, 0x1a600000u, 0x3d90b461u, 0x54400000u, 0x3fb921fbu,
    0x00000000u, 0x00000000u, 0x2e037073u, 0x3b63198au, 0x00000000u, 0x00000000u,
    0x6dc9c883u, 0x40245f30u, 0x00000000u, 0x00000000u, 0x00000000u, 0x43380000u,
    0x00000000u, 0x00000000u, 0x00000000u, 0x43600000u, 0x00000000u, 0x00000000u,
    0x00000000u, 0x3c800000u, 0x00000000u, 0x00000000u, 0xffffffffu, 0x3fefffffu,
    0x00000000u, 0x00000000u, 0x00000000u, 0x80000000u, 0x00000000u, 0x00000000u,
    0x00000000u, 0x80000000u, 0x00000000u, 0x80000000u, 0x00000000u, 0x3fe00000u,
    0x00000000u, 0x3fe00000u,
};

double isaac_intel_sin(double x) {
    uint8_t S[152] __attribute__((aligned(16)));
    uint32_t fa = 0, fb = 0, eax = 0, edx = 0;
    v2d xmm0 = {0, 0}, xmm1 = {0, 0}, xmm2 = {0, 0}, xmm3 = {0, 0}, xmm4 = {0, 0}, xmm5 = {0, 0}, xmm6 = {0, 0}, xmm7 = {0, 0};
    double st0 = 0;
    std_(S, 128, x);
    xmm0 = lowd(ldd(S, 128));
    eax = ((v8u)xmm0)[3];
    eax = eax & 0x7fffu; fa = eax; fb = 0u;
    fa = eax; fb = 0x3030u; eax = fa - fb;
    fa = eax; fb = 0x10c5u;
    if (fa > fb) goto L0;
    xmm1 = lowd(ldd(T, 2160));
    xmm1[0] = xmm1[0] * xmm0[0];
    xmm5 = lowd(ldd(T, 2272));
    xmm4 = ld16(T, 2256);
    xmm4 = (v2d)((v2u)xmm4 & (v2u)xmm0);
    xmm5 = (v2d)((v2u)xmm5 | (v2u)xmm4);
    xmm3 = lowd(ldd(T, 2128));
    xmm2 = ld16(T, 2112);
    xmm1 = xmm1 + xmm5;
    edx = (uint32_t)(int32_t)xmm1[0];
    xmm1[0] = (double)(int32_t)edx;
    xmm3[0] = xmm3[0] * xmm1[0];
    xmm1[1] = xmm1[0];
    edx = edx + 0x1c7600u; fa = edx; fb = 0u;
    xmm4 = xmm0;
    edx = edx & 0x3fu; fa = edx; fb = 0u;
    xmm5 = ld16(T, 2096);
    eax = 0;
    edx = edx << 5;
    eax = eax + edx; fa = eax; fb = 0u;
    xmm2 = xmm2 * xmm1;
    xmm0[0] = xmm0[0] - xmm3[0];
    xmm1[0] = xmm1[0] * ldd(T, 2144);
    xmm4[0] = xmm4[0] - xmm3[0];
    xmm7 = lowd(ldd(T, eax + 8));
    xmm0[1] = xmm0[0];
    xmm3 = xmm4;
    xmm4[0] = xmm4[0] - xmm2[0];
    xmm5 = xmm5 * xmm0;
    xmm0 = xmm0 - xmm2;
    xmm6 = ld16(T, 2064);
    xmm7[0] = xmm7[0] * xmm4[0];
    xmm3[0] = xmm3[0] - xmm4[0];
    xmm5 = xmm5 * xmm0;
    xmm0 = xmm0 * xmm0;
    xmm3[0] = xmm3[0] - xmm2[0];
    xmm2 = ld16(T, eax + 0);
    xmm1[0] = xmm1[0] - xmm3[0];
    xmm3 = lowd(ldd(T, eax + 24));
    xmm2[0] = xmm2[0] + xmm3[0];
    xmm7[0] = xmm7[0] - xmm2[0];
    xmm2[0] = xmm2[0] * xmm4[0];
    xmm6 = xmm6 * xmm0;
    xmm3[0] = xmm3[0] * xmm4[0];
    xmm2 = xmm2 * xmm0;
    xmm0 = xmm0 * xmm0;
    xmm5 = xmm5 + ld16(T, 2080);
    xmm4[0] = xmm4[0] * ldd(T, eax + 0);
    xmm6 = xmm6 + ld16(T, 2048);
    xmm5 = xmm5 * xmm0;
    xmm0 = xmm3;
    xmm3[0] = xmm3[0] + ldd(T, eax + 8);
    xmm1 = xmm1 * xmm7;
    xmm7 = xmm4;
    xmm4[0] = xmm4[0] + xmm3[0];
    xmm6 = xmm6 + xmm5;
    xmm5 = lowd(ldd(T, eax + 8));
    xmm5[0] = xmm5[0] - xmm3[0];
    xmm3[0] = xmm3[0] - xmm4[0];
    xmm1[0] = xmm1[0] + ldd(T, eax + 16);
    xmm6 = xmm6 * xmm2;
    xmm5[0] = xmm5[0] + xmm0[0];
    xmm3[0] = xmm3[0] + xmm7[0];
    xmm1[0] = xmm1[0] + xmm5[0];
    xmm1[0] = xmm1[0] + xmm3[0];
    xmm1[0] = xmm1[0] + xmm6[0];
    xmm6 = (v2d){xmm6[1], xmm6[1]};
    xmm1[0] = xmm1[0] + xmm6[0];
    xmm4[0] = xmm4[0] + xmm1[0];
    std_(S, 0, xmm4[0]);
    st0 = ldd(S, 0);
    goto L1;
L0:;
    if ((int32_t)fa > (int32_t)fb) goto L2;
    eax = eax >> 4;
    fa = eax; fb = 0xffffcfdu;
    if (fa != fb) goto L3;
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L1;
L3:;
    xmm3 = lowd(ldd(T, 2192));
    xmm3[0] = xmm3[0] * xmm0[0];
    xmm3[0] = xmm3[0] - xmm0[0];
    xmm3[0] = xmm3[0] * ldd(T, 2208);
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L1;
L2:;
    eax = ld4(S, 132);
    eax = eax & 0x7ff00000u; fa = eax; fb = 0u;
    fa = eax; fb = 0x7ff00000u;
    if (fa == fb) goto L4;
    return isaac_x87_sin(x);
L4:;
    st0 = ldd(S, 128);
    st0 = st0 * ldd(T, 2240);
L1:;
    return st0;
}
