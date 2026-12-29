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
//    Let x=2^k * mx, mx in [1,2)
//
//    Get B~1/mx based on the output of rcpss instruction (B0)
//    B = int((B0*LH*2^7+0.5))/2^7
//    LH is a short approximation for log10(e)
//
//    Reduced argument: r=B*mx-LH (computed accurately in high and low parts)
//
//    Result:  k*log10(2) - log(B) + p(r)
//             p(r) is a degree 7 polynomial
//             -log(B) read from data table (high, low parts)
//             Result is formed from high and low parts
//
// Special cases:
//  log10(0) = -INF with divide-by-zero exception raised                                           
//  log10(1) = +0
//  log10(x) = NaN with invalid exception raised if x < -0, including -INF
//  log10(+INF) = +INF
//
/******************************************************************************/

/* Transcribed from bionic android-9.0.0_r1 libm/x86/e_log10.S by
 * import_intel.py; edit that script, not this file. */
#include "intel_sse2.h"

static const uint32_t T[540] __attribute__((aligned(16))) = {
    0x509f7800u, 0x3fd34413u, 0x1f12b358u, 0x3d1fef31u, 0x80333400u, 0x3fd32418u,
    0xc671d9d0u, 0xbcf542bfu, 0x51195000u, 0x3fd30442u, 0x78a4b0c3u, 0x3d18216au,
    0x6fc79400u, 0x3fd2e490u, 0x80fa389du, 0xbc902869u, 0x89d04000u, 0x3fd2c502u,
    0x75c2f564u, 0x3d040754u, 0x4ddd1c00u, 0x3fd2a598u, 0xd219b2c3u, 0xbcfa1d84u,
    0x6baa7c00u, 0x3fd28651u, 0xfd9abec1u, 0x3d1be6d3u, 0x94028800u, 0x3fd2672du,
    0xe289a455u, 0xbd1ede5eu, 0x78b86400u, 0x3fd2482cu, 0x6734d179u, 0x3d1fe79bu,
    0xcca3c800u, 0x3fd2294du, 0x981a40b8u, 0xbced34eau, 0x439c5000u, 0x3fd20a91u,
    0xcc392737u, 0xbd1a9cc3u, 0x92752c00u, 0x3fd1ebf6u, 0x03c9afe7u, 0x3d1e98f8u,
    0x6ef8dc00u, 0x3fd1cd7du, 0x71dae7f4u, 0x3d08a86cu, 0x8fe4dc00u, 0x3fd1af25u,
    0xee9185a1u, 0xbcff3412u, 0xace59400u, 0x3fd190eeu, 0xc2cab353u, 0x3cf17ed9u,
    0x7e925000u, 0x3fd172d8u, 0x6952c1b2u, 0x3cf1521cu, 0xbe694400u, 0x3fd154e2u,
    0xcacb79cau, 0xbd0bdc78u, 0x26cbac00u, 0x3fd1370du, 0xf71f4de1u, 0xbd01f8beu,
    0x72fa0800u, 0x3fd11957u, 0x55bf910bu, 0x3c946e2bu, 0x5f106000u, 0x3fd0fbc1u,
    0x39e639c1u, 0x3d14a84bu, 0xa802a800u, 0x3fd0de4au, 0xd3f31d5du, 0xbd178385u,
    0x0b992000u, 0x3fd0c0f3u, 0x3843106fu, 0xbd1f602fu, 0x486ce800u, 0x3fd0a3bau,
    0x8819497cu, 0x3cef987au, 0x1de49400u, 0x3fd086a0u, 0x1caa0467u, 0x3d0faec7u,
    0x4c30cc00u, 0x3fd069a4u, 0xa4424372u, 0xbd1618fcu, 0x94490000u, 0x3fd04cc6u,
    0x946517d2u, 0xbd18384bu, 0xb7e84000u, 0x3fd03006u, 0xe0109c37u, 0xbd19a6acu,
    0x798a0c00u, 0x3fd01364u, 0x5121e864u, 0xbd164cf7u, 0x38ce8000u, 0x3fcfedbfu,
    0x46214d1au, 0xbcbbc402u, 0xc8e62000u, 0x3fcfb4efu, 0xdab93203u, 0x3d1e0176u,
    0x2cb02800u, 0x3fcf7c5au, 0x2a2ea8e4u, 0xbcfec86au, 0xeeeaa000u, 0x3fcf43fdu,
    0xc18e49a4u, 0x3cf110a8u, 0x9bb6e800u, 0x3fcf0bdau, 0x923cc9c0u, 0xbd15ce99u,
    0xc093f000u, 0x3fced3efu, 0x4d4b51e9u, 0x3d1a04c7u, 0xec58f800u, 0x3fce9c3cu,
    0x163cad59u, 0x3cac8260u, 0x9a907000u, 0x3fce2d7du, 0x3fa93646u, 0x3ce4a1c0u,
    0x37311000u, 0x3fcdbf99u, 0x32abd1fdu, 0x3d07ea9du, 0x6744b800u, 0x3fcd528cu,
    0x4dcbdfd4u, 0xbd1b08e2u, 0xe36de800u, 0x3fcce653u, 0x0b7b7f7fu, 0xbd1b8f03u,
    0x77506800u, 0x3fcc7aecu, 0xa821c9fbu, 0x3d13c163u, 0x00ff8800u, 0x3fcc1053u,
    0x536bca76u, 0xbd074ee5u, 0x70719800u, 0x3fcba684u, 0xd7da9b6bu, 0xbd1fbf16u,
    0xc6f8d800u, 0x3fcb3d7du, 0xe2220bb3u, 0x3d1a295du, 0x16c15800u, 0x3fcad53cu,
    0xe724911eu, 0xbcf55822u, 0x82533800u, 0x3fca6dbcu, 0x6d982371u, 0x3cac567cu,
    0x3c19e800u, 0x3fca06fcu, 0x84d17d80u, 0x3d1da204u, 0x85ef8000u, 0x3fc9a0f8u,
    0x54466a6au, 0xbd002204u, 0xb0ac2000u, 0x3fc93baeu, 0xd601fd65u, 0x3d18840cu,
    0x1bb9b000u, 0x3fc8d71cu, 0x7bf58766u, 0xbd14f897u, 0x34aae800u, 0x3fc8733eu,
    0x3af6ac24u, 0xbd0f5c45u, 0x76d68000u, 0x3fc81012u, 0x4303e1a1u, 0xbd1f9a80u,
    0x6af57800u, 0x3fc7ad96u, 0x43fbcb46u, 0x3cf4c33eu, 0xa6c51000u, 0x3fc74bc7u,
    0x70f0eac5u, 0xbd192e3bu, 0xccab9800u, 0x3fc6eaa3u, 0xc0093dfeu, 0xbd0faf15u,
    0x8b60b800u, 0x3fc68a28u, 0xde78d5fdu, 0xbc9ea4eeu, 0x9d987000u, 0x3fc62a53u,
    0x962bea6eu, 0xbd194084u, 0xc9b0e800u, 0x3fc5cb22u, 0x888dd999u, 0x3d1fe201u,
    0xe1634800u, 0x3fc56c93u, 0x16ada7adu, 0x3d1b1188u, 0xc176c000u, 0x3fc50ea4u,
    0x4159b5b5u, 0xbcf09c08u, 0x51766000u, 0x3fc4b153u, 0x84393d23u, 0xbcf6a89cu,
    0x83695000u, 0x3fc4549du, 0x9f0b8bbbu, 0x3d1c4b8cu, 0x538d5800u, 0x3fc3f881u,
    0xf49df747u, 0x3cf89b99u, 0xc8138000u, 0x3fc39cfcu, 0xd503b834u, 0xbd13b99fu,
    0xf0df0800u, 0x3fc3420du, 0xf011b386u, 0xbd05d8beu, 0xe7466800u, 0x3fc2e7b2u,
    0xf39c7bc2u, 0xbd1bb94eu, 0xcdd62800u, 0x3fc28de9u, 0x05e6d69bu, 0xbd10ed05u,
    0xd015d800u, 0x3fc234b0u, 0xe29b6c9du, 0xbd1ff967u, 0x224ea800u, 0x3fc1dc06u,
    0x727711fcu, 0xbcffb30du, 0x01540000u, 0x3fc183e8u, 0x39786c5au, 0x3cc23f57u,
    0xb24d9800u, 0x3fc12c54u, 0xc905a342u, 0x3d003a1du, 0x82835800u, 0x3fc0d54au,
    0x9b9920c0u, 0x3d03b25au, 0xc72ac000u, 0x3fc07ec7u, 0x46f26a24u, 0x3cf0fa41u,
    0xdd35d800u, 0x3fc028cau, 0x41d9d6dcu, 0x3d034a65u, 0x52474000u, 0x3fbfa6a4u,
    0x44f66449u, 0x3d19cad3u, 0x2da3d000u, 0x3fbefcb8u, 0x67832999u, 0x3d18400fu,
    0x32a10000u, 0x3fbe53ceu, 0x9c0e3b1au, 0xbcff62fdu, 0x556b7000u, 0x3fbdabe3u,
    0x02976913u, 0xbcf8243bu, 0x97e88000u, 0x3fbd04f4u, 0xec793797u, 0x3d1c0578u,
    0x09647000u, 0x3fbc5effu, 0x05fc0565u, 0xbd1d799eu, 0xc6426000u, 0x3fbbb9ffu,
    0x4625f5edu, 0x3d1f5723u, 0xf7afd000u, 0x3fbb15f3u, 0xdd5aae61u, 0xbd1a7e1eu,
    0xd358b000u, 0x3fba72d8u, 0x3314e4d3u, 0x3d17bc91u, 0x9b1f5000u, 0x3fb9d0abu,
    0x9a4d514bu, 0x3cf18c9bu, 0x9cd4e000u, 0x3fb92f69u, 0x7e4496abu, 0x3cf1f96du,
    0x31f4f000u, 0x3fb88f10u, 0xf56479e7u, 0x3d165818u, 0xbf628000u, 0x3fb7ef9cu,
    0x26bf486du, 0xbd1113a6u, 0xb526b000u, 0x3fb7510cu, 0x1a1c3384u, 0x3ca9898du,
    0x8e31e000u, 0x3fb6b35du, 0xb3875361u, 0xbd0661acu, 0xd01de000u, 0x3fb6168cu,
    0x2a7cacfau, 0xbd1bdf10u, 0x0af23000u, 0x3fb57a98u, 0xff868816u, 0x3cf046d0u,
    0xd8ea0000u, 0x3fb4df7cu, 0x1515fbe7u, 0xbd1fd529u, 0xde3b2000u, 0x3fb44538u,
    0x6e59a132u, 0x3d1faeeeu, 0xc8df9000u, 0x3fb3abc9u, 0xf1322361u, 0xbd198807u,
    0x505f1000u, 0x3fb3132du, 0x0888e6abu, 0x3d1e5380u, 0x359bd000u, 0x3fb27b61u,
    0xdfbcbb22u, 0xbcfe2724u, 0x429ee000u, 0x3fb1e463u, 0x6eb4c58cu, 0xbcfe4dd6u,
    0x4a673000u, 0x3fb14e31u, 0x4ce1ac9bu, 0x3d1ba691u, 0x28b96000u, 0x3fb0b8c9u,
    0x8c7813b8u, 0xbd0b3872u, 0xc1f08000u, 0x3fb02428u, 0xc2bc8c2cu, 0x3cb5ea6bu,
    0x05a1a000u, 0x3faf209cu, 0x72e8f18eu, 0xbce8df84u, 0xc0b5e000u, 0x3fadfa6du,
    0x9fdef436u, 0x3d087364u, 0xaf416000u, 0x3facd5c2u, 0x1068c3a9u, 0x3d0827e7u,
    0xdb356000u, 0x3fabb296u, 0x120a34d3u, 0x3d101a9fu, 0x5dfea000u, 0x3faa90e6u,
    0xdaded264u, 0xbd14c392u, 0x6034c000u, 0x3fa970adu, 0x1c9d06a9u, 0xbd1b705eu,
    0x194c6000u, 0x3fa851e8u, 0x83996ad9u, 0xbd0117bcu, 0xcf4ac000u, 0x3fa73492u,
    0xb1a94a62u, 0xbca5ea42u, 0xd67b4000u, 0x3fa618a9u, 0x75aed8cau, 0xbd07119bu,
    0x9126c000u, 0x3fa4fe29u, 0x5291d533u, 0x3d12658fu, 0x6f4d4000u, 0x3fa3e50eu,
    0xcd2c5cd9u, 0x3d1d5c70u, 0xee608000u, 0x3fa2cd54u, 0xd1008489u, 0x3d1a4802u,
    0x9900e000u, 0x3fa1b6f9u, 0x54fb5598u, 0xbd16593fu, 0x06bb6000u, 0x3fa0a1f9u,
    0x64ef57b4u, 0xbd17636bu, 0xb7940000u, 0x3f9f1c9fu, 0xee6a4737u, 0x3cb5d479u,
    0x91aa0000u, 0x3f9cf7f5u, 0x3a16373cu, 0x3d087114u, 0x156b8000u, 0x3f9ad5edu,
    0x836c554au, 0x3c6900b0u, 0xd4764000u, 0x3f98b67fu, 0xed12f17bu, 0xbcffc974u,
    0x77dec000u, 0x3f9699a7u, 0x232ce7eau, 0x3d1e35bbu, 0xbfbf4000u, 0x3f947f5du,
    0xd84ffa6eu, 0x3d0e0a49u, 0x82c7c000u, 0x3f92679cu, 0x8d170e90u, 0xbd14d9f2u,
    0xadd20000u, 0x3f90525du, 0x86d9f88eu, 0x3cdeb986u, 0x86f10000u, 0x3f8c7f36u,
    0xb9e0a517u, 0x3ce29faau, 0xb75c8000u, 0x3f885e9eu, 0x542568cbu, 0xbd1f7bdbu,
    0x46b30000u, 0x3f8442e8u, 0xb954e7d9u, 0x3d1e5287u, 0xb7e60000u, 0x3f802c07u,
    0x22da0b17u, 0xbd19fb27u, 0x6c8b0000u, 0x3f7833e3u, 0x821271efu, 0xbd190f96u,
    0x29910000u, 0x3f701936u, 0xbc3491a5u, 0xbd1bcf45u, 0x354a0000u, 0x3f600fe3u,
    0xc0ff520au, 0xbd19d71cu, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
    0x509f7800u, 0x3f934413u, 0x1f12b358u, 0x3cdfef31u, 0xc1a5f12eu, 0x40358874u,
    0x64d4ef0du, 0xc0089309u, 0x385593b1u, 0xc025c917u, 0xdc963467u, 0x3ffc6a02u,
    0x7f9d3aa1u, 0x4016ab9fu, 0xdc77b115u, 0xbff27af2u, 0xf8000000u, 0xffffffffu,
    0x00000000u, 0xffffe000u, 0x00000000u, 0x3fdbc000u, 0xbf2e4108u, 0x3f5a7a6cu,
};

double isaac_intel_log10(double x) {
    uint8_t S[136] __attribute__((aligned(16)));
    uint32_t fa = 0, fb = 0, eax = 0, ecx = 0, edx = 0;
    v2d xmm0 = {0, 0}, xmm1 = {0, 0}, xmm2 = {0, 0}, xmm3 = {0, 0}, xmm4 = {0, 0}, xmm5 = {0, 0}, xmm6 = {0, 0}, xmm7 = {0, 0};
    double st0 = 0;
    std_(S, 112, x);
    xmm2 = lowd(0.0);
    eax = 0x3ff0u;
    xmm2 = insw(xmm2, 3, eax);
    ecx = 0x3ede0000u;
    xmm7 = (v2d)(v4u){ecx, 0, 0, 0};
    xmm3 = lowd(0.0);
    edx = 0x77f0u;
    xmm3 = insw(xmm3, 3, edx);
    xmm0 = lowd(ldd(S, 112));
    xmm1 = xmm0;
    edx = 0x8000u;
    xmm4 = (v2d)(v4u){edx, 0, 0, 0};
    xmm5 = ld16(T, 2128);
    eax = ((v8u)xmm0)[3];
    xmm0 = (v2d)((v2u)xmm0 | (v2u)xmm2);
    ecx = 0x3fe0u;
    xmm0 = (v2d)((v2u)xmm0 << 5);
    xmm2 = lowd(ldd(T, 2144));
    xmm0 = (v2d)((v2u)xmm0 >> 34);
    xmm0 = rcpss(xmm0, xmm0);
    xmm1 = (v2d)((v2u)xmm1 << 12);
    xmm6 = SHUF(xmm5, 2, 3, 0, 1);
    xmm1 = (v2d)((v2u)xmm1 >> 12);
    fa = eax; fb = 0x10u; eax = fa - fb;
    fa = eax; fb = 0x7fe0u;
    if (fa >= fb) goto L0;
L1:;
    xmm0 = mulss(xmm0, xmm7);
    xmm1 = (v2d)((v2u)xmm1 | (v2u)xmm3);
    xmm5 = (v2d)((v2u)xmm5 & (v2u)xmm1);
    xmm0 = (v2d)((v4u)xmm0 + (v4u)xmm4);
    xmm1[0] = xmm1[0] - xmm5[0];
    edx = ((v4u)xmm0)[0];
    xmm0 = (v2d)((v2u)xmm0 << 29);
    xmm0 = (v2d)((v2u)xmm0 & (v2u)xmm6);
    eax = eax & 0x7ff0u; fa = eax; fb = 0u;
    fa = eax; fb = ecx; eax = fa - fb;
    xmm7[0] = (double)(int32_t)eax;
    xmm5 = xmm5 * xmm0;
    xmm1[0] = xmm1[0] * xmm0[0];
    xmm6 = lowd(ldd(T, 2064));
    xmm3 = ld16(T, 2080);
    xmm5[0] = xmm5[0] - xmm2[0];
    edx = edx & 0xff0000u; fa = edx; fb = 0u;
    edx = edx >> 12;
    xmm0 = ld16(T, -1504 + edx * 1u);
    xmm4 = ld16(T, 2096);
    xmm1[0] = xmm1[0] + xmm5[0];
    xmm2 = ld16(T, 2112);
    xmm6[0] = xmm6[0] * xmm7[0];
    xmm5 = SHUF(xmm1, 0, 1, 0, 1);
    xmm7[0] = xmm7[0] * ldd(T, 2072);
    xmm3[0] = xmm3[0] * xmm1[0];
    xmm0[0] = xmm0[0] + xmm6[0];
    xmm4 = xmm4 * xmm5;
    xmm6 = lowd(ldd(T, 2152));
    xmm5 = xmm5 * xmm5;
    xmm4 = xmm4 + xmm2;
    xmm3 = xmm3 * xmm5;
    xmm2 = xmm0;
    xmm0[0] = xmm0[0] + xmm1[0];
    xmm4[0] = xmm4[0] * xmm1[0];
    xmm2[0] = xmm2[0] - xmm0[0];
    xmm6[0] = xmm6[0] * xmm1[0];
    xmm1[0] = xmm1[0] + xmm2[0];
    xmm2 = SHUF(xmm0, 2, 3, 2, 3);
    xmm5[0] = xmm5[0] * xmm5[0];
    xmm7[0] = xmm7[0] + xmm2[0];
    xmm1[0] = xmm1[0] + xmm6[0];
    xmm4 = xmm4 + xmm3;
    xmm1[0] = xmm1[0] + xmm7[0];
    xmm4 = xmm4 * xmm5;
    xmm1[0] = xmm1[0] + xmm4[0];
    xmm5 = SHUF(xmm4, 2, 3, 2, 3);
    xmm1[0] = xmm1[0] + xmm5[0];
    xmm0[0] = xmm0[0] + xmm1[0];
    goto L2;
L0:;
    xmm0 = lowd(ldd(S, 112));
    xmm1 = xmm0;
    eax = eax + 0x10u; fa = eax; fb = 0u;
    fa = eax; fb = 0x8000u;
    if (fa >= fb) goto L3;
    fa = eax; fb = 0x10u;
    if (fa < fb) goto L4;
L5:;
    xmm0[0] = xmm0[0] + xmm0[0];
    goto L2;
L6:;
    if (fa > fb) goto L5;
    fa = edx; fb = 0x0u;
    if (fa > fb) goto L5;
    goto L7;
L3:;
    edx = ((v4u)xmm1)[0];
    xmm1 = (v2d)((v2u)xmm1 >> 32);
    ecx = ((v4u)xmm1)[0];
    ecx = ecx + ecx; fa = ecx; fb = 0u;
    fa = ecx; fb = 0xffe00000u;
    if (fa >= fb) goto L6;
    edx = edx | ecx; fa = edx; fb = 0u;
    fa = edx; fb = 0x0u;
    if (fa == fb) goto L8;
L7:;
    xmm1 = lowd(0.0);
    xmm0 = lowd(0.0);
    eax = 0x7ff0u;
    xmm1 = insw(xmm1, 3, eax);
    edx = 0x9u;
    xmm0[0] = xmm0[0] * xmm1[0];
L9:;
    std_(S, 0, xmm0[0]);
    xmm0 = lowd(ldd(S, 112));
    st0 = ldd(S, 0);
    goto L10;
L8:;
    xmm1 = lowd(0.0);
    xmm0 = lowd(0.0);
    eax = 0xbff0u;
    xmm0 = insw(xmm0, 3, eax);
    xmm0[0] = xmm0[0] / xmm1[0];
    edx = 0x8u;
    goto L9;
L4:;
    edx = ((v4u)xmm1)[0];
    xmm1 = (v2d)((v2u)xmm1 >> 32);
    ecx = ((v4u)xmm1)[0];
    edx = edx | ecx; fa = edx; fb = 0u;
    fa = edx; fb = 0x0u;
    if (fa == fb) goto L8;
    xmm1 = lowd(0.0);
    eax = 0x47f0u;
    xmm1 = insw(xmm1, 3, eax);
    xmm0[0] = xmm0[0] * xmm1[0];
    xmm2 = lowd(0.0);
    eax = 0x3ff0u;
    xmm2 = insw(xmm2, 3, eax);
    xmm1 = xmm0;
    eax = ((v8u)xmm0)[3];
    xmm0 = (v2d)((v2u)xmm0 | (v2u)xmm2);
    ecx = 0x47f0u;
    xmm0 = (v2d)((v2u)xmm0 << 5);
    xmm2 = lowd(ldd(T, 2144));
    xmm0 = (v2d)((v2u)xmm0 >> 34);
    xmm0 = rcpss(xmm0, xmm0);
    xmm1 = (v2d)((v2u)xmm1 << 12);
    xmm6 = SHUF(xmm5, 2, 3, 0, 1);
    xmm1 = (v2d)((v2u)xmm1 >> 12);
    goto L1;
L2:;
    std_(S, 24, xmm0[0]);
    st0 = ldd(S, 24);
L10:;
    return st0;
}
