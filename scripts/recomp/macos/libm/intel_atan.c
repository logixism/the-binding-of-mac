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
// This implementation uses the main path for |x| in [2^{-5},2^65).
// For |x| in [2^{-64},2^{-5}), a secondary path is used.
// For the biased exponent of X within 3FFH-64 and 3FF+64, we use one branch.
// We use the following definition of B and X` so that the formula
// atan(X) = Tau + atan( (X`-B) / (One + BX) ) is correct
//
// X = (-1)^s * 2^k * 1. x1 x2 ... x52
//
// Define X`  = 0 if k >= 5; and X`  = |X| otherwise
// Define One = 0 if k >= 5; and One = 1 otherwise
// Define B  = 0 if k <= -6; B =  2^k * 1.x1 x2 x3 x4 1  if -5 <= k <= 4
// Define B  =  2^5 * 1.0 0 ... 0   if  k >= 5
//
// Tau is 0 if k <= -6;
// Tau is atan( B )  if -5 <= k <= 4
// Tau is pi/2 if k >= 5
//
// Special cases:
//  atan(NaN) = quiet NaN
//  atan(+/-INF) = +/-Pi/2
//  atan(+/-0) = +/-0
//
/******************************************************************************/

/* Transcribed from bionic android-9.0.0_r1 libm/x86/s_atan.S by
 * import_intel.py; edit that script, not this file. */
#include "intel_sse2.h"

static const uint32_t T[676] __attribute__((aligned(16))) = {
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0xe3abee7eu, 0x3fa07e89u,
    0x8ef8f523u, 0xbc1487bau, 0xb2bdeb61u, 0x3fa17e41u, 0xe6941860u, 0xbc2ec808u,
    0xc70b94dfu, 0x3fa27df0u, 0xc47f3298u, 0x3c3edc1fu, 0xa1875a50u, 0x3fa37d96u,
    0xcae354c7u, 0x3c414630u, 0xc33f3cb4u, 0x3fa47d32u, 0x0726717du, 0x3c4a00dbu,
    0xad5e46d1u, 0x3fa57cc4u, 0x92e5208cu, 0x3c4af5b6u, 0xe12e0476u, 0x3fa67c4bu,
    0xc2789435u, 0x3c2edbefu, 0xe017f8dbu, 0x3fa77bc7u, 0x6d8fa6a3u, 0xbc31b274u,
    0x2ba71414u, 0x3fa87b38u, 0x47badbd9u, 0x3c3438cbu, 0x4589278du, 0x3fa97a9cu,
    0xacededc3u, 0xbc43a5d9u, 0xaf90597cu, 0x3faa79f3u, 0xde1816d2u, 0x3c2fc19bu,
    0xebb49750u, 0x3fab793du, 0x4cd739d1u, 0x3c2aad65u, 0x7c1506fdu, 0x3fac787au,
    0x6d7d0532u, 0x3bf993ffu, 0xe2f9772cu, 0x3fad77a8u, 0x817d1ba4u, 0xbc1f361eu,
    0xa2d3ce3cu, 0x3fae76c8u, 0xcdadc8b8u, 0xbc4dd1a3u, 0x3e417809u, 0x3faf75d9u,
    0x84f38a8du, 0x3c491c53u, 0x58a0c16fu, 0x3fb07a2au, 0xaa8fbfd2u, 0x3c5286a0u,
    0x88aca931u, 0x3fb1790au, 0x08281008u, 0x3c5c57fdu, 0x0c02ec4du, 0x3fb277c8u,
    0x03c4d7f0u, 0x3c5869beu, 0xf1a6b5d8u, 0x3fb37660u, 0xea115ef0u, 0x3c500c2bu,
    0x4a4bbb9du, 0x3fb474d3u, 0x5910af34u, 0xbc10d396u, 0x286c4ecbu, 0x3fb5731du,
    0x4b5c9fd0u, 0xbc4e6e75u, 0xa05f38b3u, 0x3fb6713cu, 0xe8e0089bu, 0x3c28844bu,
    0xc86d613du, 0x3fb76f2fu, 0x6267cdb9u, 0xbc40517bu, 0xb8e73cbfu, 0x3fb86cf4u,
    0x15cf736bu, 0xbc5dcdd9u, 0x8c39fefbu, 0x3fb96a89u, 0xeef407ceu, 0xbc51cfa6u,
    0x5f04910au, 0x3fba67ecu, 0x1bd12082u, 0x3c59eda5u, 0x502c480au, 0x3fbb651bu,
    0x87331ba0u, 0xbc5c46fcu, 0x80f15a6au, 0x3fbc6214u, 0xa3f66870u, 0xbc3cfccau,
    0x150311dcu, 0x3fbd5ed6u, 0x6855286cu, 0x3c4eb3fdu, 0x3293b7cfu, 0x3fbe5b5eu,
    0x80ff2fd5u, 0x3c4d4aaeu, 0x026c3a90u, 0x3fbf57abu, 0xafc8b17au, 0xbc4c26c3u,
    0x84212b3eu, 0x3fc068d5u, 0x83019bfdu, 0xbc69e2d2u, 0x41060850u, 0x3fc16465u,
    0x8ae7ea92u, 0x3c66bceeu, 0x171a535cu, 0x3fc25f6eu, 0xbde1a310u, 0x3c67c6d7u,
    0xedeb99a4u, 0x3fc359e8u, 0x4e4604c6u, 0xbc6a5fd7u, 0xc6092a9eu, 0x3fc453ceu,
    0xb3a5a78bu, 0x3c61f653u, 0xba11570au, 0x3fc54d18u, 0xf2884073u, 0x3c618282u,
    0xffb3aa74u, 0x3fc645bfu, 0x677c2cb4u, 0xbc3f536bu, 0xe8a7d202u, 0x3fc73dbdu,
    0x6d4a665du, 0xbc55ad0fu, 0xe398ebc8u, 0x3fc8350bu, 0x32b9c90du, 0xbc55a913u,
    0x7d050272u, 0x3fc92ba3u, 0xd0ff4764u, 0xbc60d3deu, 0x601081a6u, 0x3fca217eu,
    0xa60af374u, 0xbc60def8u, 0x574d780cu, 0x3fcb1696u, 0xfc15a673u, 0xbc585ab8u,
    0x4d768467u, 0x3fcc0ae5u, 0xf55f26dcu, 0xbc604cdbu, 0x4e1d5395u, 0x3fccfe65u,
    0x3f71eafbu, 0x3c647b9au, 0x864c9d9eu, 0x3fcdf110u, 0x53bf4781u, 0xbc35818bu,
    0x451d980du, 0x3fcee2e1u, 0x8c46ba91u, 0xbc59a770u, 0x510665b6u, 0x3fd025fau,
    0x6832fa48u, 0xbc7672dfu, 0x362431cau, 0x3fd1151au, 0xc9077b9fu, 0xbc74dc8du,
    0x67e47c96u, 0x3fd20255u, 0x28f4290eu, 0xbc618323u, 0x7a823cfeu, 0x3fd2ed98u,
    0x8ea012cau, 0x3c6b9125u, 0x29271134u, 0x3fd3d6d1u, 0x41cc958au, 0x3c7137cau,
    0x586890e7u, 0x3fd4bdeeu, 0x7c22a757u, 0xbc6e4dc7u, 0x175e0f4eu, 0x3fd5a2e0u,
    0x8f82e457u, 0x3c713b7au, 0x9f5fa6feu, 0x3fd68597u, 0x4d1ada9cu, 0xbc425781u,
    0x52817502u, 0x3fd76607u, 0x91cc7600u, 0xbc4dd117u, 0xb8df95d7u, 0x3fd84422u,
    0x299b41b6u, 0x3c7d76a0u, 0x7cd0c662u, 0x3fd91fdeu, 0x88054b53u, 0x3c710741u,
    0x66168002u, 0x3fd9f930u, 0x47c9439au, 0xbc7c8270u, 0x5422058bu, 0x3fdad00fu,
    0x3891d2e8u, 0x3c7fc4c3u, 0x378624a5u, 0x3fdba473u, 0xb46e4affu, 0x3c7519a1u,
    0x0aad71f9u, 0x3fdc7655u, 0xff7043e4u, 0xbc774b8bu, 0xc9ec862bu, 0x3fdd45aeu,
    0x163ef92du, 0x3c689421u, 0x7f175a34u, 0x3fde77ebu, 0xc1bf3435u, 0x3c70e53du,
    0x73c1a40cu, 0x3fe0039cu, 0x49c9d593u, 0xbc8b32c9u, 0x5b5b43dau, 0x3fe0c614u,
    0x13b5404fu, 0x3c5974fau, 0x88be7c13u, 0x3fe1835au, 0xec00c301u, 0x3c8c621cu,
    0xe2cc9e6au, 0x3fe23b71u, 0x9f38224eu, 0x3c6c421cu, 0x8406cbcau, 0x3fe2ee62u,
    0x9ff0cf8du, 0x3c8c5d5eu, 0x1cd4171au, 0x3fe39c39u, 0x31d8bf46u, 0xbc823043u,
    0x5b795b56u, 0x3fe44506u, 0x163f79c8u, 0xbc7f76d0u, 0x5bb6ec04u, 0x3fe4e8deu,
    0xbeb3796cu, 0x3c84a33du, 0x1f732fbbu, 0x3fe587d8u, 0xd8c5a950u, 0xbc75e5c9u,
    0x115d7b8eu, 0x3fe6220du, 0x350ee8c1u, 0xbc62b785u, 0x920b3d99u, 0x3fe6b798u,
    0x6188c50eu, 0xbc8a8038u, 0x8fba8e0fu, 0x3fe74897u, 0x165884a1u, 0x3c47b2a6u,
    0x289fa093u, 0x3fe7d528u, 0x1e2f3aa9u, 0x3c856082u, 0x576cc2c5u, 0x3fe85d69u,
    0x7fc8b8c3u, 0x3c66b66eu, 0xa99cc05eu, 0x3fe8e17au, 0xab042f61u, 0xbc7ec182u,
    0xa935bd8eu, 0x3fe9a000u, 0xdf0dccefu, 0x3c759411u, 0xfa5b1d4au, 0x3fea908au,
    0x5d5f808bu, 0xbc75d7beu, 0xb4e25bdau, 0x3feb7291u, 0x26e63660u, 0xbc7c49ccu,
    0xbf2d3d01u, 0x3fec470au, 0xbf199479u, 0x3c76a61du, 0x253886a6u, 0x3fed0ee2u,
    0x3793ddedu, 0x3c82c9f7u, 0x2dc1a6f4u, 0x3fedcaf8u, 0x3ddd4790u, 0xbc8f99cbu,
    0x42350f87u, 0x3fee7c20u, 0x8d5a7dd8u, 0xbc60e14du, 0x73aeb172u, 0x3fef2320u,
    0xa2cdfc2cu, 0xbc85f5b3u, 0x71ec926cu, 0x3fefc0b1u, 0x69af334fu, 0xbc533373u,
    0x692f6d0cu, 0x3ff02abfu, 0x29351e05u, 0xbc97e03au, 0xc6a93a21u, 0x3ff07113u,
    0xd3a3e69fu, 0x3c7c2bc4u, 0x4eca23aeu, 0x3ff0b39fu, 0x545c016cu, 0x3c925934u,
    0xd9fff026u, 0x3ff0f2a5u, 0xe9161719u, 0x3c8e6ac2u, 0xfa32aaedu, 0x3ff12e65u,
    0x8b14d8d6u, 0xbc9f25b0u, 0x5a203265u, 0x3ff16719u, 0xa105c6aeu, 0x3c91a5acu,
    0x1b0603ddu, 0x3ff19cf5u, 0xf12e503du, 0xbc84b79cu, 0x73c5d5cau, 0x3ff1e8d4u,
    0x2505c143u, 0x3c940b5bu, 0xfaf23111u, 0x3ff245b4u, 0xa0fe318bu, 0xbc9bcadbu,
    0xf97bdbeau, 0x3ff29a33u, 0xf82d028du, 0x3c920768u, 0x28833a54u, 0x3ff2e757u,
    0xf7326bdau, 0x3c716e3eu, 0x01c11c21u, 0x3ff32dfeu, 0x39d75eb5u, 0x3c9cb1afu,
    0xf2a24644u, 0x3ff36ee7u, 0x975621fbu, 0xbc92c820u, 0x8641f26bu, 0x3ff3aab9u,
    0xcc175bc7u, 0xbc8dc349u, 0xaea00d99u, 0x3ff3e200u, 0xda3dc8fbu, 0xbc94794du,
    0x521b2f98u, 0x3ff41538u, 0xedb2ee98u, 0x3c6b0a24u, 0x3d7d780cu, 0x3ff444cbu,
    0xdae1963fu, 0x3c984edbu, 0x95fedde2u, 0x3ff47116u, 0x2089162cu, 0xbc8369e2u,
    0xe20c3a52u, 0x3ff49a6bu, 0xcbdae1abu, 0x3c961f86u, 0xbb9f7c63u, 0x3ff4c112u,
    0x50006c33u, 0x3c6f7466u, 0x3b8e6cf8u, 0x3ff4e54au, 0x3bfb75f0u, 0xbc854667u,
    0x2a612ac3u, 0x3ff5074au, 0x0046b390u, 0xbc870b6fu, 0x00eea72bu, 0x3ff52744u,
    0x64844338u, 0xbc9c8ca2u, 0x48a04765u, 0x3ff553ceu, 0x5b01af76u, 0xbc8fb2a1u,
    0x974dfc9bu, 0x3ff58990u, 0x877fdf56u, 0xbc938724u, 0x494c0d73u, 0x3ff5b9c9u,
    0xb11f72aeu, 0xbc7dbb3cu, 0xb9b1a4c8u, 0x3ff5e545u, 0xfb3dd31du, 0xbc9b1f8au,
    0xf03e444du, 0x3ff60cadu, 0x7209e76bu, 0xbc91cafcu, 0xa2a1ee29u, 0x3ff6308cu,
    0xaa88c2dcu, 0x3c869afbu, 0x42adf35bu, 0x3ff65155u, 0x6117c655u, 0x3c91abcau,
    0x9fe6ecd7u, 0x3ff66f68u, 0xad3ab6dau, 0x3c7296b3u, 0x7b9d2c61u, 0x3ff68b18u,
    0x4ed76ae6u, 0xbc9e6541u, 0x53aac449u, 0x3ff6a4aau, 0x18cdc2a7u, 0xbc84371au,
    0x952bf3b1u, 0x3ff6bc59u, 0xc13d209cu, 0x3c7977d7u, 0x5b4f5943u, 0x3ff6d259u,
    0x5139467eu, 0x3c96d3e4u, 0xd4f4d24bu, 0x3ff6e6d5u, 0xdd1ee93fu, 0x3c5bc3dau,
    0x650fd3efu, 0x3ff6f9f5u, 0xed3f43e4u, 0x3c99b070u, 0x8cd96433u, 0x3ff70bd9u,
    0x981024a8u, 0x3c5a965fu, 0xab4414b2u, 0x3ff71c9fu, 0xbd9c91bcu, 0x3c9ed22au,
    0x3ec95ff3u, 0x3ff733e8u, 0xb741b5afu, 0x3c9daa1cu, 0xc2f08578u, 0x3ff74fe3u,
    0x971de777u, 0xbc885702u, 0x50aec6fcu, 0x3ff768e2u, 0x45f7481bu, 0x3c87d3c9u,
    0xd148f11cu, 0x3ff77f57u, 0x4a1ff42du, 0xbc72113au, 0xf5a56d14u, 0x3ff793a1u,
    0x17c1ec50u, 0xbc9436a3u, 0x4728e3dau, 0x3ff7a60du, 0x6faf1683u, 0xbc93ccc3u,
    0xe630ad5eu, 0x3ff7b6d8u, 0xe4f4fe5bu, 0x3c88a1b0u, 0x58a05d02u, 0x3ff7c639u,
    0x616ff378u, 0xbc947cceu, 0xab9c6633u, 0x3ff7d45au, 0x0bf2b832u, 0xbc98eca1u,
    0x16f80625u, 0x3ff7e162u, 0x46b6593du, 0x3c7df2f3u, 0x431b596fu, 0x3ff7ed6fu,
    0x0c22192eu, 0xbc6cc4ffu, 0x48cc7f43u, 0x3ff7f89du, 0xc99c7f13u, 0x3c7eb24au,
    0x7bd17135u, 0x3ff80303u, 0x3be8ededu, 0xbc9d61a0u, 0x0cd9f7edu, 0x3ff80cb6u,
    0x150d62acu, 0xbc9e3611u, 0x8beac681u, 0x3ff815c6u, 0x41c0a1c0u, 0x3c9733b9u,
    0x5233973du, 0x3ff81e44u, 0x16be80adu, 0xbc859431u, 0xe7eef9ffu, 0x3ff82a0au,
    0x699385eau, 0x3c7a66d9u, 0xca698943u, 0x3ff8382du, 0x8c1fe6b2u, 0xbc97059au,
    0xa6e36176u, 0x3ff844cau, 0xac7e2cd4u, 0xbc8b87e5u, 0x43dec744u, 0x3ff8501du,
    0x9c4bab71u, 0xbc997834u, 0xcb2f0384u, 0x3ff85a55u, 0xa6f20ff2u, 0x3c8f0fb0u,
    0x79e21172u, 0x3ff8639bu, 0x24089f11u, 0x3c9e89b5u, 0x99b54aa8u, 0x3ff86c0eu,
    0x986dcdbdu, 0x3c90fdfdu, 0xfa1e3b82u, 0x3ff873c9u, 0x79236efbu, 0x3c91e6afu,
    0x0d675cb3u, 0x3ff87ae4u, 0x1dadc304u, 0x3c9d61a7u, 0xc2fd657au, 0x3ff8816fu,
    0xa056105eu, 0x3c9890d9u, 0x307f1995u, 0x3ff8877du, 0x2c86da8du, 0xbc9ee5d8u,
    0x160b268fu, 0x3ff88d1au, 0x820f31c2u, 0xbc8a7444u, 0x46ca8b4cu, 0x3ff89252u,
    0x282bba8bu, 0x3c91373du, 0xfc482372u, 0x3ff8972fu, 0x1dab7260u, 0xbc7b05c7u,
    0x196ec7feu, 0x3ff89bbcu, 0xb696e88fu, 0x3c9c232au, 0x60cd476eu, 0x3ff89ffeu,
    0x50b7d564u, 0xbc8f3ca2u, 0x54442d18u, 0x3ff921fbu, 0x33145c07u, 0x3c91a626u,
    0x54442d18u, 0x3ff921fbu, 0x33145c07u, 0x3c91a626u, 0xffffffffu, 0x7fffffffu,
    0x00000000u, 0x00000000u, 0x00000000u, 0x3ff00000u, 0x00000000u, 0x00000000u,
    0x00000000u, 0xffff0000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00008000u,
    0x00000000u, 0x00000000u, 0x779524c9u, 0x3fbc638fu, 0x8c93153fu, 0xbfc4beb3u,
    0xe534fa10u, 0x3fc62d29u, 0xa8a97a2du, 0x4000742du,
};

double isaac_intel_atan(double x) {
    uint8_t S[136] __attribute__((aligned(16)));
    uint32_t fa = 0, fb = 0, eax = 0, ecx = 0, edx = 0;
    v2d xmm0 = {0, 0}, xmm1 = {0, 0}, xmm2 = {0, 0}, xmm3 = {0, 0}, xmm4 = {0, 0}, xmm5 = {0, 0}, xmm6 = {0, 0}, xmm7 = {0, 0};
    double st0 = 0;
    std_(S, 112, x);
    xmm0 = lowd(ldd(S, 112));
    xmm3 = lowd(ldd(T, 2640));
    xmm5 = lowd(ldd(T, 2624));
    xmm4 = lowd(ldd(T, 2656));
    std_(S, 8, xmm0[0]);
    edx = ((v8u)xmm0)[3];
    xmm3 = (v2d)((v2u)xmm3 & (v2u)xmm0);
    xmm1 = SHUF(xmm0, 0, 1, 0, 1);
    xmm3 = (v2d)((v2u)xmm3 | (v2u)xmm4);
    eax = edx;
    edx = edx & 0x7fffu; fa = edx; fb = 0u;
    fa = edx; fb = 0x3fa0u; edx = fa - fb;
    fa = edx; fb = 0x9fu;
    if (fa > fb) goto L0;
    xmm1[0] = xmm1[0] * xmm3[0];
    xmm0[0] = xmm0[0] - xmm3[0];
    xmm1[0] = xmm1[0] + xmm5[0];
    xmm0[0] = xmm0[0] / xmm1[0];
    edx = edx + 0x1u; fa = edx; fb = 0u;
    xmm2 = lowd(ldd(T, 2672));
    xmm4 = lowd(ldd(T, 2688));
    eax = eax & 0x8000u; fa = eax; fb = 0u;
    xmm7 = lowd(0.0);
    xmm7 = insw(xmm7, 3, eax);
    edx = edx + edx; fa = edx; fb = 0u;
    xmm6 = lowd(ldd(T, 0 + edx * 8u));
    xmm5 = lowd(ldd(T, 8 + edx * 8u));
    xmm5 = (v2d)((v2u)xmm5 ^ (v2u)xmm7);
    xmm6 = (v2d)((v2u)xmm6 ^ (v2u)xmm7);
    xmm7 = lowd(ldd(T, 2680));
    xmm1 = SHUF(xmm0, 0, 1, 0, 1);
    xmm0[0] = xmm0[0] * xmm0[0];
    xmm3 = SHUF(xmm1, 0, 1, 0, 1);
    xmm1[0] = xmm1[0] + xmm6[0];
    xmm2[0] = xmm2[0] * xmm0[0];
    xmm4[0] = xmm4[0] + xmm0[0];
    xmm6[0] = xmm6[0] - xmm1[0];
    xmm4[0] = xmm4[0] * xmm0[0];
    xmm2[0] = xmm2[0] + xmm7[0];
    xmm0[0] = xmm0[0] * xmm3[0];
    xmm6[0] = xmm6[0] + xmm3[0];
    xmm0[0] = xmm0[0] * xmm2[0];
    xmm4[0] = xmm4[0] + ldd(T, 2696);
    xmm6[0] = xmm6[0] + xmm5[0];
    xmm0[0] = xmm0[0] * xmm4[0];
    xmm0[0] = xmm0[0] + xmm6[0];
    xmm0[0] = xmm0[0] + xmm1[0];
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L1;
L0:;
    edx = edx + 0x3b0u; fa = edx; fb = 0u;
    fa = edx; fb = 0x44fu;
    if (fa > fb) goto L2;
    xmm4 = lowd(ldd(T, 2672));
    xmm7 = lowd(ldd(T, 2688));
    xmm0 = lowd(ldd(S, 8));
    xmm1[0] = xmm1[0] * xmm1[0];
    xmm2 = lowd(ldd(T, 2680));
    xmm5 = lowd(ldd(T, 2696));
    xmm4[0] = xmm4[0] * xmm1[0];
    xmm7[0] = xmm7[0] + xmm1[0];
    xmm6 = xmm1;
    xmm1[0] = xmm1[0] * xmm0[0];
    xmm2[0] = xmm2[0] + xmm4[0];
    xmm7[0] = xmm7[0] * xmm6[0];
    xmm2[0] = xmm2[0] * xmm1[0];
    xmm7[0] = xmm7[0] + xmm5[0];
    xmm2[0] = xmm2[0] * xmm7[0];
    xmm0[0] = xmm0[0] + xmm2[0];
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L1;
L2:;
    edx = edx + 0x3bf0u; fa = edx; fb = 0u;
    fa = edx; fb = 0x3ff0u;
    if (fa > fb) goto L3;
    xmm0 = lowd(ldd(S, 8));
    xmm1 = lowd(ldd(S, 8));
    fa = edx; fb = 0x10u;
    if (fa >= fb) goto L4;
    xmm1[0] = xmm1[0] * xmm0[0];
L4:;
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L1;
L3:;
    fa = edx; fb = 0x43f0u;
    if (fa >= fb) goto L5;
    xmm1 = lowd(0.0);
    ecx = 0xbff0u;
    xmm1 = insw(xmm1, 3, ecx);
    xmm1[0] = xmm1[0] / xmm0[0];
    xmm2 = lowd(ldd(T, 2672));
    xmm4 = lowd(ldd(T, 2688));
    eax = eax & 0x8000u; fa = eax; fb = 0u;
    xmm7 = lowd(0.0);
    xmm7 = insw(xmm7, 3, eax);
    edx = edx + edx; fa = edx; fb = 0u;
    xmm6 = lowd(ldd(T, 2592));
    xmm5 = lowd(ldd(T, 2600));
    xmm5 = (v2d)((v2u)xmm5 ^ (v2u)xmm7);
    xmm6 = (v2d)((v2u)xmm6 ^ (v2u)xmm7);
    xmm7 = lowd(ldd(T, 2680));
    xmm0 = SHUF(xmm1, 0, 1, 0, 1);
    xmm1[0] = xmm1[0] * xmm1[0];
    xmm3 = SHUF(xmm0, 0, 1, 0, 1);
    xmm0[0] = xmm0[0] + xmm6[0];
    xmm2[0] = xmm2[0] * xmm1[0];
    xmm4[0] = xmm4[0] + xmm1[0];
    xmm6[0] = xmm6[0] - xmm0[0];
    xmm4[0] = xmm4[0] * xmm1[0];
    xmm2[0] = xmm2[0] + xmm7[0];
    xmm1[0] = xmm1[0] * xmm3[0];
    xmm6[0] = xmm6[0] + xmm3[0];
    xmm1[0] = xmm1[0] * xmm2[0];
    xmm4[0] = xmm4[0] + ldd(T, 2696);
    xmm6[0] = xmm6[0] + xmm5[0];
    xmm1[0] = xmm1[0] * xmm4[0];
    xmm1[0] = xmm1[0] + xmm6[0];
    xmm0[0] = xmm0[0] + xmm1[0];
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L1;
L5:;
    xmm4 = lowd(ldd(S, 8));
    xmm0 = lowd(ldd(T, 2608));
    xmm2 = lowd(ldd(T, 2592));
    xmm3 = lowd(ldd(T, 2600));
    eax = ((v4u)xmm1)[0];
    xmm1 = (v2d)((v2u)xmm1 >> 32);
    edx = ((v4u)xmm1)[0];
    edx = edx & 0x7fffffffu; fa = edx; fb = 0u;
    fa = edx; fb = 0x7ff00000u;
    if (fa >= fb) goto L6;
L7:;
    xmm0 = (v2d)(~(v2u)xmm0 & (v2u)xmm4);
    xmm2 = (v2d)((v2u)xmm2 | (v2u)xmm0);
    xmm0 = (v2d)((v2u)xmm0 | (v2u)xmm3);
    xmm0[0] = xmm0[0] + xmm2[0];
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L1;
L6:;
    fa = edx; fb = 0x7ff00000u; edx = fa - fb;
    eax = eax | edx; fa = eax; fb = 0u;
    fa = eax; fb = 0x0u;
    if (fa == fb) goto L7;
    xmm0 = xmm4;
    xmm0[0] = xmm0[0] + xmm0[0];
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
L1:;
    return st0;
}
