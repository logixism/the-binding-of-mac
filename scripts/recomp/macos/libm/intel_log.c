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
//    x=2^k * mx, mx in [1,2)
//
//    Get B~1/mx based on the output of rcpss instruction (B0)
//    B = int((B0*2^7+0.5))/2^7
//
//    Reduced argument: r=B*mx-1.0 (computed accurately in high and low parts)
//
//    Result:  k*log(2) - log(B) + p(r) if |x-1| >= small value (2^-6)  and
//             p(r) is a degree 7 polynomial
//             -log(B) read from data table (high, low parts)
//             Result is formed from high and low parts
//
// Special cases:
//  log(NaN) = quiet NaN, and raise invalid exception
//  log(+INF) = that INF
//  log(0) = -INF with divide-by-zero exception raised
//  log(1) = +0
//  log(x) = NaN with invalid exception raised if x < -0, including -INF
//
/******************************************************************************/

/* Transcribed from bionic android-9.0.0_r1 libm/x86/e_log.S by
 * import_intel.py; edit that script, not this file. */
#include "intel_sse2.h"

static const uint32_t T[536] __attribute__((aligned(16))) = {
    0xfefa3800u, 0x3fe62e42u, 0x93c76730u, 0x3d2ef357u, 0xaa241800u, 0x3fe5ee82u,
    0x0cda46beu, 0x3d220238u, 0x5c364800u, 0x3fe5af40u, 0xac10c9fbu, 0x3d2dfa63u,
    0x26bb8c00u, 0x3fe5707au, 0xff3303ddu, 0x3d09980bu, 0x26867800u, 0x3fe5322eu,
    0x5d257531u, 0x3d05ccc4u, 0x835a5000u, 0x3fe4f45au, 0x6d93b8fbu, 0xbd2e6c51u,
    0x6f970c00u, 0x3fe4b6fdu, 0xed4c541cu, 0x3cef7115u, 0x27e8a400u, 0x3fe47a15u,
    0xf94d60aau, 0xbd22cb6au, 0xf2f92400u, 0x3fe43d9fu, 0x481051f7u, 0xbcfd984fu,
    0x2125cc00u, 0x3fe4019cu, 0x30f0c74cu, 0xbd26ce79u, 0x0c36c000u, 0x3fe3c608u,
    0x7cfe13c2u, 0xbd02b736u, 0x17197800u, 0x3fe38ae2u, 0xbb5569a4u, 0xbd218b7au,
    0xad9d8c00u, 0x3fe35028u, 0x9527e6acu, 0x3d10b83fu, 0x44340800u, 0x3fe315dau,
    0xc5a0ed9cu, 0xbd274e93u, 0x57b0e000u, 0x3fe2dbf5u, 0x07b9dc11u, 0xbd17a6e5u,
    0x6d0ec000u, 0x3fe2a278u, 0xe797882du, 0x3d206d2bu, 0x1134dc00u, 0x3fe26962u,
    0x05226250u, 0xbd0b61f1u, 0xd8bebc00u, 0x3fe230b0u, 0x6e48667bu, 0x3d12fc06u,
    0x5fc61800u, 0x3fe1f863u, 0xc9fe81d3u, 0xbd2a7242u, 0x49ae6000u, 0x3fe1c078u,
    0xed70e667u, 0x3cccacdeu, 0x40f23c00u, 0x3fe188eeu, 0xf8ab4650u, 0x3d14cc4eu,
    0xf6f29800u, 0x3fe151c3u, 0xa293ae49u, 0xbd2edd97u, 0x23c75c00u, 0x3fe11af8u,
    0xbb9ddcb2u, 0xbd258647u, 0x8611cc00u, 0x3fe0e489u, 0x07801742u, 0x3d1c2998u,
    0xe2d05400u, 0x3fe0ae76u, 0x887e7e27u, 0x3d1f486bu, 0x0533c400u, 0x3fe078bfu,
    0x41edf5fdu, 0x3d268122u, 0xbe760400u, 0x3fe04360u, 0xe79539e0u, 0xbd04c45fu,
    0xe5b20800u, 0x3fe00e5au, 0xb1727b1cu, 0xbd053ba3u, 0xaf7a4800u, 0x3fdfb358u,
    0x3c164935u, 0x3d0085fau, 0xee031800u, 0x3fdf4aa7u, 0x6f014a8bu, 0x3d12cde5u,
    0x56b41000u, 0x3fdee2a1u, 0x5a470251u, 0x3d2f27f4u, 0xc3ddb000u, 0x3fde7b42u,
    0x5372bd08u, 0xbd246550u, 0x1a272800u, 0x3fde148au, 0x07322938u, 0xbd1326b2u,
    0x484c9800u, 0x3fddae75u, 0x60dc616au, 0xbd1ea42du, 0x46def800u, 0x3fdd4902u,
    0xe9a767a8u, 0x3d235bafu, 0x18064800u, 0x3fdce42fu, 0x3ec7a6b0u, 0xbd0797c3u,
    0xc7455800u, 0x3fdc7ff9u, 0xc15249aeu, 0xbd29b6ddu, 0x693fa000u, 0x3fdc1c60u,
    0x7fe8e180u, 0x3d2cec80u, 0x1b80e000u, 0x3fdbb961u, 0xf40a666du, 0x3d27d85bu,
    0x04462800u, 0x3fdb56fau, 0x2d841995u, 0x3d109525u, 0x5248d000u, 0x3fdaf529u,
    0x52774458u, 0xbd217cc5u, 0x3c8ad800u, 0x3fda93edu, 0xbea77a5du, 0x3d1e36f2u,
    0x0224f800u, 0x3fda3344u, 0x7f9d79f5u, 0x3d23c645u, 0xea15f000u, 0x3fd9d32bu,
    0x10d0c0b0u, 0xbd26279eu, 0x43135800u, 0x3fd973a3u, 0xa502d9f0u, 0xbd152313u,
    0x635bf800u, 0x3fd914a8u, 0x2ee6307du, 0xbd1766b5u, 0xa88b3000u, 0x3fd8b639u,
    0xe5e70470u, 0xbd205ae1u, 0x776dc800u, 0x3fd85855u, 0x3333778au, 0x3d2fd56fu,
    0x3bd81800u, 0x3fd7fafau, 0xc812566au, 0xbd272090u, 0x687cf800u, 0x3fd79e26u,
    0x2efd1778u, 0x3d29ec7du, 0x76c67800u, 0x3fd741d8u, 0x49dc60b3u, 0x3d2d8b09u,
    0xe6af1800u, 0x3fd6e60eu, 0x7c222d87u, 0x3d172165u, 0x3e9c6800u, 0x3fd68ac8u,
    0x2756eba0u, 0x3d20a0d3u, 0x0b3ab000u, 0x3fd63003u, 0xe731ae00u, 0xbd2db623u,
    0xdf596000u, 0x3fd5d5bdu, 0x08a465dcu, 0xbd0a0b2au, 0x53c8d000u, 0x3fd57bf7u,
    0xee5d40efu, 0x3d1fadedu, 0x0738a000u, 0x3fd522aeu, 0x8164c759u, 0x3d2ebe70u,
    0x9e173000u, 0x3fd4c9e0u, 0x1b0ad8a4u, 0xbd2e2089u, 0xc271c800u, 0x3fd4718du,
    0x0967d675u, 0xbd2f27ceu, 0x23d5e800u, 0x3fd419b4u, 0xec90e09du, 0x3d08e436u,
    0x77333000u, 0x3fd3c252u, 0xb606bd5cu, 0x3d183b54u, 0x76be1000u, 0x3fd36b67u,
    0xb0f177c8u, 0x3d116ecdu, 0xe1d36000u, 0x3fd314f1u, 0xd3213cb8u, 0xbd28e27au,
    0x7cdc9000u, 0x3fd2bef0u, 0x4a5004f4u, 0x3d2a9cfau, 0x1134d800u, 0x3fd26962u,
    0xdf5bb3b6u, 0x3d2c93c1u, 0x6d0eb800u, 0x3fd21445u, 0xba46baeau, 0x3d0a87deu,
    0x635a6800u, 0x3fd1bf99u, 0x5147bdb7u, 0x3d2ca6edu, 0xcbacf800u, 0x3fd16b5cu,
    0xf7a51681u, 0x3d2b9acdu, 0x8227e800u, 0x3fd1178eu, 0x63a5f01cu, 0xbd2c210eu,
    0x67616000u, 0x3fd0c42du, 0x163ceae9u, 0x3d27188bu, 0x604d5800u, 0x3fd07138u,
    0x16ed4e91u, 0x3cf89cdbu, 0x5626c800u, 0x3fd01eaeu, 0x1485e94au, 0xbd16f08cu,
    0x6cb3b000u, 0x3fcf991cu, 0xca0cdf30u, 0x3d1bcbecu, 0xe4dd0000u, 0x3fcef5adu,
    0x65bb8e11u, 0xbcca2115u, 0xffe71000u, 0x3fce530eu, 0x6041f430u, 0x3cc21227u,
    0xb0d49000u, 0x3fcdb13du, 0xf715b035u, 0xbd2aff2au, 0xf2656000u, 0x3fcd1037u,
    0x75b6f6e4u, 0xbd084a7eu, 0xc6f01000u, 0x3fcc6ffbu, 0xc5962bd2u, 0xbcf1ec72u,
    0x383be000u, 0x3fcbd087u, 0x595412b6u, 0xbd2d4bc4u, 0x575bd000u, 0x3fcb31d8u,
    0x4eace1aau, 0xbd0c358du, 0x3c8ae000u, 0x3fca93edu, 0x50562169u, 0xbd287243u,
    0x07089000u, 0x3fc9f6c4u, 0x6865817au, 0x3d29904du, 0xdcf70000u, 0x3fc95a5au,
    0x58a0ff6fu, 0x3d07f228u, 0xeb390000u, 0x3fc8beafu, 0xaae92cd1u, 0xbd073d54u,
    0x6551a000u, 0x3fc823c1u, 0x9a631e83u, 0x3d1e0ddbu, 0x85445000u, 0x3fc7898du,
    0x70914305u, 0xbd1c6610u, 0x8b757000u, 0x3fc6f012u, 0xe59c21e1u, 0xbd25118du,
    0xbe8c1000u, 0x3fc6574eu, 0x2c3c2e78u, 0x3d19cf8bu, 0x6b544000u, 0x3fc5bf40u,
    0xeb68981cu, 0xbd127023u, 0xe4a1b000u, 0x3fc527e5u, 0xe5697dc7u, 0x3d2633e8u,
    0x8333b000u, 0x3fc4913du, 0x54fdb678u, 0x3d258379u, 0xa5993000u, 0x3fc3fb45u,
    0x7e6a354du, 0xbd2cd1d8u, 0xb0159000u, 0x3fc365fcu, 0x234b7289u, 0x3cc62fa8u,
    0x0c868000u, 0x3fc2d161u, 0xcb81b4a1u, 0x3d039d6cu, 0x2a49c000u, 0x3fc23d71u,
    0x8fd3df5cu, 0x3d100d23u, 0x7e23f000u, 0x3fc1aa2bu, 0x44389934u, 0x3d2ca78eu,
    0x8227e000u, 0x3fc1178eu, 0xce2d07f2u, 0x3d21ef78u, 0xb59e4000u, 0x3fc08598u,
    0x7009902cu, 0xbd27e5ddu, 0x39dbe000u, 0x3fbfe891u, 0x4fa10afdu, 0xbd2534d6u,
    0x830a2000u, 0x3fbec739u, 0xafe645e0u, 0xbd2dc068u, 0x63844000u, 0x3fbda727u,
    0x1fa71733u, 0x3d1a8940u, 0x01bc4000u, 0x3fbc8858u, 0xc65aacd3u, 0x3d2646d1u,
    0x8dad6000u, 0x3fbb6ac8u, 0x2bf768e5u, 0xbd139080u, 0x40b1c000u, 0x3fba4e76u,
    0xb94407c8u, 0xbd0e42b6u, 0x5d594000u, 0x3fb9335eu, 0x3abd47dau, 0x3d23115cu,
    0x2f40e000u, 0x3fb8197eu, 0xf96ffdf7u, 0x3d0f80dcu, 0x0aeac000u, 0x3fb700d3u,
    0xa99ded32u, 0x3cec1e8du, 0x4d97a000u, 0x3fb5e95au, 0x3c5d1d1eu, 0xbd2c6906u,
    0x5d208000u, 0x3fb4d311u, 0x82f4e1efu, 0xbcf53a25u, 0xa7d1e000u, 0x3fb3bdf5u,
    0xa5db4ed7u, 0x3d2cc85eu, 0xa4472000u, 0x3fb2aa04u, 0xae9c697du, 0xbd20b6e8u,
    0xd1466000u, 0x3fb1973bu, 0x560d9e9bu, 0xbd25325du, 0xb59e4000u, 0x3fb08598u,
    0x7009902cu, 0xbd17e5ddu, 0xc006c000u, 0x3faeea31u, 0x4fc93b7bu, 0xbd0e113eu,
    0xcdddc000u, 0x3faccb73u, 0x47d82807u, 0xbd1a68f2u, 0xd0fb0000u, 0x3faaaef2u,
    0x353bb42eu, 0x3d20fc1au, 0x149fc000u, 0x3fa894aau, 0xd05a267du, 0xbd197995u,
    0xf2d4c000u, 0x3fa67c94u, 0xec19afa2u, 0xbd029efbu, 0xd42e0000u, 0x3fa466aeu,
    0x75bdfd28u, 0xbd2c1673u, 0x2f8d0000u, 0x3fa252f3u, 0xe021b67bu, 0x3d283e9au,
    0x89e74000u, 0x3fa0415du, 0x5cf1d753u, 0x3d0111c0u, 0xec148000u, 0x3f9c63d2u,
    0x3f9eb2f3u, 0x3d2578c6u, 0x28c90000u, 0x3f984925u, 0x325a0c34u, 0xbd2aa0bau,
    0x25980000u, 0x3f9432a9u, 0x928637feu, 0x3d098139u, 0x58938000u, 0x3f902056u,
    0x06e2f7d2u, 0xbd23dc5bu, 0xa3890000u, 0x3f882448u, 0xda74f640u, 0xbd275577u,
    0x75890000u, 0x3f801015u, 0x999d2be8u, 0xbd10c76bu, 0x59580000u, 0x3f700805u,
    0xcb31c67bu, 0x3d2166afu, 0x00000000u, 0x00000000u, 0x00000000u, 0x80000000u,
    0xfefa3800u, 0x3fa62e42u, 0x93c76730u, 0x3ceef357u, 0x92492492u, 0x3fc24924u,
    0x00000000u, 0xbfd00000u, 0x3d6fb175u, 0xbfc5555eu, 0x55555555u, 0x3fd55555u,
    0x9999999au, 0x3fc99999u, 0x00000000u, 0xbfe00000u, 0x00000000u, 0xffffe000u,
    0x00000000u, 0xffffe000u,
};

double isaac_intel_log(double x) {
    uint8_t S[136] __attribute__((aligned(16)));
    uint32_t fa = 0, fb = 0, eax = 0, ecx = 0, edx = 0;
    v2d xmm0 = {0, 0}, xmm1 = {0, 0}, xmm2 = {0, 0}, xmm3 = {0, 0}, xmm4 = {0, 0}, xmm5 = {0, 0}, xmm6 = {0, 0}, xmm7 = {0, 0};
    double st0 = 0;
    std_(S, 112, x);
    xmm2 = lowd(0.0);
    eax = 0x3ff0u;
    xmm2 = insw(xmm2, 3, eax);
    xmm3 = lowd(0.0);
    edx = 0x77f0u;
    xmm3 = insw(xmm3, 3, edx);
    xmm0 = lowd(ldd(S, 112));
    xmm1 = xmm0;
    ecx = 0x8000u;
    xmm4 = (v2d)(v4u){ecx, 0, 0, 0};
    xmm5 = lowd(ldd(T, 2128));
    eax = ((v8u)xmm0)[3];
    xmm0 = (v2d)((v2u)xmm0 | (v2u)xmm2);
    xmm0 = (v2d)((v2u)xmm0 << 5);
    ecx = 0x3fe0u;
    xmm0 = (v2d)((v2u)xmm0 >> 34);
    xmm0 = rcpss(xmm0, xmm0);
    xmm1 = (v2d)((v2u)xmm1 << 12);
    xmm6 = xmm5;
    xmm1 = (v2d)((v2u)xmm1 >> 12);
    fa = eax; fb = 0x10u; eax = fa - fb;
    fa = eax; fb = 0x7fe0u;
    if (fa >= fb) goto L0;
L1:;
    xmm0 = (v2d)((v4u)xmm0 + (v4u)xmm4);
    xmm1 = (v2d)((v2u)xmm1 | (v2u)xmm3);
    edx = ((v4u)xmm0)[0];
    xmm0 = (v2d)((v2u)xmm0 << 29);
    xmm5 = (v2d)((v2u)xmm5 & (v2u)xmm1);
    xmm0 = (v2d)((v2u)xmm0 & (v2u)xmm6);
    xmm1[0] = xmm1[0] - xmm5[0];
    xmm5 = xmm5 * xmm0;
    eax = eax & 0x7ff0u; fa = eax; fb = 0u;
    fa = eax; fb = ecx; eax = fa - fb;
    xmm7[0] = (double)(int32_t)eax;
    xmm1[0] = xmm1[0] * xmm0[0];
    xmm6 = lowd(ldd(T, 2064));
    xmm3 = ld16(T, 2080);
    xmm5[0] = xmm5[0] - xmm2[0];
    edx = edx & 0xff0000u; fa = edx; fb = 0u;
    edx = edx >> 12;
    xmm0 = ld16(T, 0 + edx * 1u);
    xmm4 = ld16(T, 2096);
    xmm1[0] = xmm1[0] + xmm5[0];
    xmm2 = ld16(T, 2112);
    xmm6[0] = xmm6[0] * xmm7[0];
    xmm5 = SHUF(xmm1, 0, 1, 0, 1);
    xmm7[0] = xmm7[0] * ldd(T, 2072);
    xmm3[0] = xmm3[0] * xmm1[0];
    xmm0[0] = xmm0[0] + xmm6[0];
    xmm4 = xmm4 * xmm5;
    xmm5 = xmm5 * xmm5;
    xmm6 = xmm0;
    xmm0[0] = xmm0[0] + xmm1[0];
    xmm4 = xmm4 + xmm2;
    xmm3 = xmm3 * xmm5;
    xmm6[0] = xmm6[0] - xmm0[0];
    xmm4[0] = xmm4[0] * xmm1[0];
    xmm2 = SHUF(xmm0, 2, 3, 2, 3);
    xmm1[0] = xmm1[0] + xmm6[0];
    xmm5[0] = xmm5[0] * xmm5[0];
    xmm7[0] = xmm7[0] + xmm2[0];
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
    edx = 0x3u;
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
    edx = 0x2u;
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
    xmm1 = xmm0;
    eax = ((v8u)xmm0)[3];
    xmm0 = (v2d)((v2u)xmm0 | (v2u)xmm2);
    xmm0 = (v2d)((v2u)xmm0 << 5);
    ecx = 0x47f0u;
    xmm0 = (v2d)((v2u)xmm0 >> 34);
    xmm0 = rcpss(xmm0, xmm0);
    xmm1 = (v2d)((v2u)xmm1 << 12);
    xmm6 = xmm5;
    xmm1 = (v2d)((v2u)xmm1 >> 12);
    goto L1;
L2:;
    std_(S, 24, xmm0[0]);
    st0 = ldd(S, 24);
L10:;
    return st0;
}
