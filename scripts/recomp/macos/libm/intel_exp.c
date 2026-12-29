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
// Description:
//  Let K = 64 (table size).
//        x    x/log(2)     n
//       e  = 2          = 2 * T[j] * (1 + P(y))
//  where
//       x = m*log(2)/K + y,    y in [-log(2)/K..log(2)/K]
//       m = n*K + j,           m,n,j - signed integer, j in [-K/2..K/2]
//                  j/K
//       values of 2   are tabulated as T[j] = T_hi[j] ( 1 + T_lo[j]).
//
//       P(y) is a minimax polynomial approximation of exp(x)-1
//       on small interval [-log(2)/K..log(2)/K] (were calculated by Maple V).
//
//  To avoid problems with arithmetic overflow and underflow,
//            n                        n1  n2
//  value of 2  is safely computed as 2 * 2 where n1 in [-BIAS/2..BIAS/2]
//  where BIAS is a value of exponent bias.
//
// Special cases:
//  exp(NaN) = NaN
//  exp(+INF) = +INF
//  exp(-INF) = 0
//  exp(x) = 1 for subnormals
//  for finite argument, only exp(0)=1 is exact
//  For IEEE double
//    if x >  709.782712893383973096 then exp(x) overflow
//    if x < -745.133219101941108420 then exp(x) underflow
//
/******************************************************************************/

/* Transcribed from bionic android-9.0.0_r1 libm/x86/e_exp.S by
 * import_intel.py; edit that script, not this file. */
#include "intel_sse2.h"

static const uint32_t T[306] __attribute__((aligned(16))) = {
    0x00000000u, 0xfff00000u, 0x00000000u, 0xfff00000u, 0xffffffc0u, 0x00000000u,
    0xffffffc0u, 0x00000000u, 0x0000ffc0u, 0x00000000u, 0x0000ffc0u, 0x00000000u,
    0x00000000u, 0x43380000u, 0x00000000u, 0x43380000u, 0x652b82feu, 0x40571547u,
    0x652b82feu, 0x40571547u, 0xfefa0000u, 0x3f862e42u, 0xfefa0000u, 0x3f862e42u,
    0xbc9e3b3au, 0x3d1cf79au, 0xbc9e3b3au, 0x3d1cf79au, 0xfffffffeu, 0x3fdfffffu,
    0xfffffffeu, 0x3fdfffffu, 0xe3289860u, 0x3f56c15cu, 0x555b9e25u, 0x3fa55555u,
    0xc090cf0fu, 0x3f811115u, 0x55548ba1u, 0x3fc55555u, 0x00000000u, 0x00000000u,
    0x00000000u, 0x00000000u, 0x0e03754du, 0x3cad7bbfu, 0x3e778060u, 0x00002c9au,
    0x3567f613u, 0x3c8cd252u, 0xd3158574u, 0x000059b0u, 0x61e6c861u, 0x3c60f74eu,
    0x18759bc8u, 0x00008745u, 0x5d837b6cu, 0x3c979aa6u, 0x6cf9890fu, 0x0000b558u,
    0x702f9cd1u, 0x3c3ebe3du, 0x32d3d1a2u, 0x0000e3ecu, 0x1e63bcd8u, 0x3ca3516eu,
    0xd0125b50u, 0x00011301u, 0x26f0387bu, 0x3ca4c554u, 0xaea92ddfu, 0x0001429au,
    0x62523fb6u, 0x3ca95153u, 0x3c7d517au, 0x000172b8u, 0x3f1353bfu, 0x3c8b898cu,
    0xeb6fcb75u, 0x0001a35bu, 0x3e3a2f5fu, 0x3c9aecf7u, 0x3168b9aau, 0x0001d487u,
    0x44a6c38du, 0x3c8a6f41u, 0x88628cd6u, 0x0002063bu, 0xe3a8a894u, 0x3c968efdu,
    0x6e756238u, 0x0002387au, 0x981fe7f2u, 0x3c80472bu, 0x65e27cddu, 0x00026b45u,
    0x6d09ab31u, 0x3c82f7e1u, 0xf51fdee1u, 0x00029e9du, 0x720c0ab3u, 0x3c8b3782u,
    0xa6e4030bu, 0x0002d285u, 0x4db0abb6u, 0x3c834d75u, 0x0a31b715u, 0x000306feu,
    0x5dd3f84au, 0x3c8fdd39u, 0xb26416ffu, 0x00033c08u, 0xcc187d29u, 0x3ca12f8cu,
    0x373aa9cau, 0x000371a7u, 0x738b5e8bu, 0x3ca7d229u, 0x34e59ff6u, 0x0003a7dbu,
    0xa72a4c6du, 0x3c859f48u, 0x4c123422u, 0x0003dea6u, 0x259d9205u, 0x3ca8b846u,
    0x21f72e29u, 0x0004160au, 0x60c2ac12u, 0x3c4363edu, 0x6061892du, 0x00044e08u,
    0xdaa10379u, 0x3c6ecce1u, 0xb5c13cd0u, 0x000486a2u, 0xbb7aafb0u, 0x3c7690ceu,
    0xd5362a27u, 0x0004bfdau, 0x9b282a09u, 0x3ca083ccu, 0x769d2ca6u, 0x0004f9b2u,
    0xc1aae707u, 0x3ca509b0u, 0x569d4f81u, 0x0005342bu, 0x18fdd78eu, 0x3c933505u,
    0x36b527dau, 0x00056f47u, 0xe21c5409u, 0x3c9063e1u, 0xdd485429u, 0x0005ab07u,
    0x2b64c035u, 0x3c9432e6u, 0x15ad2148u, 0x0005e76fu, 0x99f08c0au, 0x3ca01284u,
    0xb03a5584u, 0x0006247eu, 0x0073dc06u, 0x3c99f087u, 0x82552224u, 0x00066238u,
    0x0da05571u, 0x3c998d4du, 0x667f3bccu, 0x0006a09eu, 0x86ce4786u, 0x3ca52bb9u,
    0x3c651a2eu, 0x0006dfb2u, 0x206f0dabu, 0x3ca32092u, 0xe8ec5f73u, 0x00071f75u,
    0x8e17a7a6u, 0x3ca06122u, 0x564267c8u, 0x00075febu, 0x461e9f86u, 0x3ca244acu,
    0x73eb0186u, 0x0007a114u, 0xabd66c55u, 0x3c65ebe1u, 0x36cf4e62u, 0x0007e2f3u,
    0xbbff67d0u, 0x3c96fe9fu, 0x994cce12u, 0x00082589u, 0x14c801dfu, 0x3c951f14u,
    0x9b4492ecu, 0x000868d9u, 0xc1f0eab4u, 0x3c8db72fu, 0x422aa0dbu, 0x0008ace5u,
    0x59f35f44u, 0x3c7bf683u, 0x99157736u, 0x0008f1aeu, 0x9c06283cu, 0x3ca360bau,
    0xb0cdc5e4u, 0x00093737u, 0x20f962aau, 0x3c95e8d1u, 0x9fde4e4fu, 0x00097d82u,
    0x2b91ce27u, 0x3c71affcu, 0x82a3f090u, 0x0009c491u, 0x589a2ebdu, 0x3c9b6d34u,
    0x7b5de564u, 0x000a0c66u, 0x9ab89880u, 0x3c95277cu, 0xb23e255cu, 0x000a5503u,
    0x6e735ab3u, 0x3c846984u, 0x5579fdbfu, 0x000a9e6bu, 0x92cb3387u, 0x3c8c1a77u,
    0x995ad3adu, 0x000ae89fu, 0xdc2d1d96u, 0x3ca22466u, 0xb84f15fau, 0x000b33a2u,
    0xb19505aeu, 0x3ca1112eu, 0xf2fb5e46u, 0x000b7f76u, 0x0a5fddcdu, 0x3c74ffd7u,
    0x904bc1d2u, 0x000bcc1eu, 0x30af0cb3u, 0x3c736eaeu, 0xdd85529cu, 0x000c199bu,
    0xd10959acu, 0x3c84e08fu, 0x2e57d14bu, 0x000c67f1u, 0x6c921968u, 0x3c676b2cu,
    0xdcef9069u, 0x000cb720u, 0x36df99b3u, 0x3c937009u, 0x4a07897bu, 0x000d072du,
    0xa63d07a7u, 0x3c74a385u, 0xdcfba487u, 0x000d5818u, 0xd5c192acu, 0x3c8e5a50u,
    0x03db3285u, 0x000da9e6u, 0x1c4a9792u, 0x3c98bb73u, 0x337b9b5eu, 0x000dfc97u,
    0x603a88d3u, 0x3c74b604u, 0xe78b3ff6u, 0x000e502eu, 0x92094926u, 0x3c916f27u,
    0xa2a490d9u, 0x000ea4afu, 0x41aa2008u, 0x3c8ec3bcu, 0xee615a27u, 0x000efa1bu,
    0x31d185eeu, 0x3c8a64a9u, 0x5b6e4540u, 0x000f5076u, 0x4d91cd9du, 0x3c77893bu,
    0x819e90d8u, 0x000fa7c1u, 0x00000000u, 0x3ff00000u, 0x00000000u, 0x7ff00000u,
    0x00000000u, 0x00000000u, 0xffffffffu, 0x7fefffffu, 0x00000000u, 0x00100000u,
};

double isaac_intel_exp(double x) {
    uint8_t S[152] __attribute__((aligned(16)));
    uint32_t fa = 0, fb = 0, eax = 0, ecx = 0, edx = 0;
    v2d xmm0 = {0, 0}, xmm1 = {0, 0}, xmm2 = {0, 0}, xmm3 = {0, 0}, xmm4 = {0, 0}, xmm5 = {0, 0}, xmm6 = {0, 0}, xmm7 = {0, 0};
    double st0 = 0;
    std_(S, 128, x);
    xmm0 = lowd(ldd(S, 128));
    xmm0[1] = xmm0[0];
    xmm1 = ld16(T, 64);
    xmm6 = ld16(T, 48);
    xmm2 = ld16(T, 80);
    xmm3 = ld16(T, 96);
    eax = ((v8u)xmm0)[3];
    eax = eax & 0x7fffu; fa = eax; fb = 0u;
    edx = 0x408fu;
    fa = edx; fb = eax; edx = fa - fb;
    fa = eax; fb = 0x3c90u; eax = fa - fb;
    edx = edx | eax; fa = edx; fb = 0u;
    fa = edx; fb = 0x80000000u;
    if (fa >= fb) goto L0;
    xmm1 = xmm1 * xmm0;
    xmm1 = xmm1 + xmm6;
    xmm7 = xmm1;
    xmm1 = xmm1 - xmm6;
    xmm2 = xmm2 * xmm1;
    xmm4 = ld16(T, 128);
    xmm3 = xmm3 * xmm1;
    xmm5 = ld16(T, 144);
    xmm0 = xmm0 - xmm2;
    eax = ((v4u)xmm7)[0];
    ecx = eax;
    ecx = ecx & 0x3fu; fa = ecx; fb = 0u;
    ecx = ecx << 4;
    eax = (uint32_t)((int32_t)eax >> 6);
    edx = eax;
    xmm6 = ld16(T, 16);
    xmm7 = (v2d)((v2u)xmm7 & (v2u)xmm6);
    xmm6 = ld16(T, 32);
    xmm7 = (v2d)((v2u)xmm7 + (v2u)xmm6);
    xmm7 = (v2d)((v2u)xmm7 << 46);
    xmm0 = xmm0 - xmm3;
    xmm2 = ld16(T, 160 + ecx * 1u);
    xmm4 = xmm4 * xmm0;
    xmm6 = xmm0;
    xmm1 = xmm0;
    xmm6 = xmm6 * xmm6;
    xmm0 = xmm0 * xmm6;
    xmm5 = xmm5 + xmm4;
    xmm0[0] = xmm0[0] * xmm6[0];
    xmm6 = xmm6 * ld16(T, 112);
    xmm1[0] = xmm1[0] + xmm2[0];
    xmm2 = (v2d){xmm2[1], xmm2[1]};
    xmm0 = xmm0 * xmm5;
    xmm1[0] = xmm1[0] + xmm0[0];
    xmm2 = (v2d)((v2u)xmm2 | (v2u)xmm7);
    xmm0 = (v2d){xmm0[1], xmm0[1]};
    xmm0[0] = xmm0[0] + xmm1[0];
    xmm0[0] = xmm0[0] + xmm6[0];
    edx = edx + 0x37eu; fa = edx; fb = 0u;
    fa = edx; fb = 0x77cu;
    if (fa > fb) goto L1;
    xmm0[0] = xmm0[0] * xmm2[0];
    xmm0[0] = xmm0[0] + xmm2[0];
    goto L2;
L1:;
    edx = eax;
    eax = (uint32_t)((int32_t)eax >> 1);
    fa = edx; fb = eax; edx = fa - fb;
    xmm6 = ld16(T, 0);
    xmm6 = (v2d)(~(v2u)xmm6 & (v2u)xmm2);
    eax = eax + 0x3ffu; fa = eax; fb = 0u;
    xmm3 = (v2d)(v4u){eax, 0, 0, 0};
    xmm3 = (v2d)((v2u)xmm3 << 52);
    xmm6 = (v2d)((v2u)xmm6 | (v2u)xmm3);
    edx = edx + 0x3ffu; fa = edx; fb = 0u;
    xmm4 = (v2d)(v4u){edx, 0, 0, 0};
    xmm4 = (v2d)((v2u)xmm4 << 52);
    xmm0 = lowd(isaac_x87_scale(xmm0[0], xmm6[0], xmm4[0]));
    ecx = ((v8u)xmm0)[3];
    ecx = ecx & 0x7ff0u; fa = ecx; fb = 0u;
    fa = ecx; fb = 0x7ff0u;
    if (fa >= fb) goto L3;
    fa = ecx; fb = 0x0u;
    if (fa == fb) goto L4;
    goto L2;
    fa = ecx; fb = 0x80000000u;
    if (fa < fb) goto L3;
    fa = ecx; fb = 0xc086232bu;
    if (fa < fb) goto L2;
    if (fa > fb) goto L4;
    edx = ld4(S, 128);
    fa = edx; fb = 0xfefa39efu;
    if (fa < fb) goto L2;
    goto L4;
L3:;
    edx = 0xeu;
    goto L5;
L4:;
    edx = 0xfu;
L5:;
    std_(S, 0, xmm0[0]);
    xmm0 = lowd(ldd(S, 128));
    st0 = ldd(S, 0);
    goto L6;
L7:;
    fa = eax; fb = 0x7ff00000u;
    if (fa >= fb) goto L8;
    eax = ld4(S, 132);
    fa = eax; fb = 0x80000000u;
    if (fa >= fb) goto L9;
    xmm0 = lowd(ldd(T, 1208));
    xmm0[0] = xmm0[0] * xmm0[0];
    edx = 0xeu;
    goto L5;
L9:;
    xmm0 = lowd(ldd(T, 1216));
    xmm0[0] = xmm0[0] * xmm0[0];
    edx = 0xfu;
    goto L5;
L8:;
    edx = ld4(S, 128);
    fa = eax; fb = 0x7ff00000u;
    if (fa > fb) goto L10;
    fa = edx; fb = 0x0u;
    if (fa != fb) goto L10;
    eax = ld4(S, 132);
    fa = eax; fb = 0x7ff00000u;
    if (fa != fb) goto L11;
    xmm0 = lowd(ldd(T, 1192));
    goto L2;
L11:;
    xmm0 = lowd(ldd(T, 1200));
    goto L2;
L10:;
    xmm0 = lowd(ldd(S, 128));
    xmm0[0] = xmm0[0] + xmm0[0];
    goto L2;
L0:;
    eax = ld4(S, 132);
    eax = eax & 0x7fffffffu; fa = eax; fb = 0u;
    fa = eax; fb = 0x40900000u;
    if (fa >= fb) goto L7;
    xmm0 = lowd(ldd(S, 128));
    xmm0[0] = xmm0[0] + ldd(T, 1184);
    goto L2;
L2:;
    std_(S, 48, xmm0[0]);
    st0 = ldd(S, 48);
L6:;
    return st0;
}
