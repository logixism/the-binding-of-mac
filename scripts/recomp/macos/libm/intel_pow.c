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
//    log2(x) calculation:
//
//    Get B~1/mx based on the output of rcpps instruction (B0)
//    B = int((B0*LH*2^9+0.5))/2^9
//    LH is a short approximation for log2(e)
//
//    Reduced argument, scaled by LH:
//                r=B*mx-LH (computed accurately in high and low parts)
//
//    log2(x) result:  k - log2(B) + p(r)
//             p(r) is a degree 8 polynomial
//             -log2(B) read from data table (high, low parts)
//             log2(x) is formed from high and low parts
//    For |x| in [1-1/32, 1+1/16), a slower but more accurate computation
//    based om the same table design is performed.
//
//   Main path is taken if | floor(log2(|log2(|x|)|) + floor(log2|y|) | < 8,
//   to filter out all potential OF/UF cases.
//   exp2(y*log2(x)) is computed using an 8-bit index table and a degree 5
//   polynomial
//
// Special cases:
//  pow(-0,y) = -INF and raises the divide-by-zero exception for y an odd 
//  integer < 0.
//  pow(-0,y) = +INF and raises the divide-by-zero exception for y < 0 and 
//  not an odd integer.
//  pow(-0,y) = -0 for y an odd integer > 0.
//  pow(-0,y) = +0 for y > 0 and not an odd integer.
//  pow(-1,-INF) = 1.
//  pow(+1,y) = 1 for any y, even a NaN.
//  pow(x,-0) = 1 for any x, even a NaN.
//  pow(x,y) = a NaN and raises the invalid exception for finite x < 0 and
//  finite non-integer y.
//  pow(x,-INF) = +INF for |x|<1.
//  pow(x,-INF) = +0 for |x|>1.
//  pow(x,+INF) = +0 for |x|<1.
//  pow(x,+INF) = +INF for |x|>1.
//  pow(-INF,y) = -0 for y an odd integer < 0.
//  pow(-INF,y) = +0 for y < 0 and not an odd integer.
//  pow(-INF,y) = -INF for y an odd integer > 0.
//  pow(-INF,y) = +INF for y > 0 and not an odd integer.
//  pow(+INF,y) = +0 for y <0.
//  pow(+INF,y) = +INF for y >0.
//
/******************************************************************************/

/* Transcribed from bionic android-9.0.0_r1 libm/x86/e_pow.S by
 * import_intel.py; edit that script, not this file. */
#include "intel_sse2.h"

static const uint32_t T[3144] __attribute__((aligned(16))) = {
    0x00000000u, 0xbfd61a00u, 0x00000000u, 0xbf5dabe1u, 0xf8000000u, 0xffffffffu,
    0x00000000u, 0xfffff800u, 0x00000000u, 0x3ff00000u, 0x00000000u, 0x00000000u,
    0x20000000u, 0x3feff00au, 0x96621f95u, 0x3e5b1856u, 0xe0000000u, 0x3fefe019u,
    0xe5916f9eu, 0xbe325278u, 0x00000000u, 0x3fefd02fu, 0x859a1062u, 0x3e595fb7u,
    0xc0000000u, 0x3fefc049u, 0xb245f18fu, 0xbe529c38u, 0xe0000000u, 0x3fefb069u,
    0xad2880a7u, 0xbe501230u, 0x60000000u, 0x3fefa08fu, 0xc8e72420u, 0x3e597bd1u,
    0x80000000u, 0x3fef90bau, 0xc30c4500u, 0xbe5d6c75u, 0xe0000000u, 0x3fef80eau,
    0x02c63f43u, 0x3e2e1318u, 0xc0000000u, 0x3fef7120u, 0xb3d4ccccu, 0xbe44c52au,
    0x00000000u, 0x3fef615cu, 0xdbd91397u, 0xbe4e7d6cu, 0xa0000000u, 0x3fef519cu,
    0x65c5cd68u, 0xbe522dc8u, 0xa0000000u, 0x3fef41e2u, 0x46d1306cu, 0xbe5a840eu,
    0xe0000000u, 0x3fef322du, 0xd2980e94u, 0x3e5071afu, 0xa0000000u, 0x3fef227eu,
    0x773abadeu, 0xbe5891e5u, 0xa0000000u, 0x3fef12d4u, 0xdc6bf46bu, 0xbe5cccbeu,
    0xe0000000u, 0x3fef032fu, 0xbc7247fau, 0xbe2bab83u, 0x80000000u, 0x3feef390u,
    0xbcaa1e46u, 0xbe53bb3bu, 0x60000000u, 0x3feee3f6u, 0x5f6c682du, 0xbe54c619u,
    0x80000000u, 0x3feed461u, 0x5141e368u, 0xbe4b6d86u, 0xe0000000u, 0x3feec4d1u,
    0xec678f76u, 0xbe369af6u, 0x80000000u, 0x3feeb547u, 0x41301f55u, 0xbe2d4312u,
    0x60000000u, 0x3feea5c2u, 0x676da6bdu, 0xbe4d8dd0u, 0x60000000u, 0x3fee9642u,
    0x57a891c4u, 0x3e51f991u, 0xa0000000u, 0x3fee86c7u, 0xe4eb491eu, 0x3e579bf9u,
    0x20000000u, 0x3fee7752u, 0xfddc4a2cu, 0xbe3356e6u, 0xc0000000u, 0x3fee67e1u,
    0xd75b5bf1u, 0xbe449531u, 0x80000000u, 0x3fee5876u, 0xbd423b8eu, 0x3df54fe4u,
    0x60000000u, 0x3fee4910u, 0x330e51b9u, 0x3e54289cu, 0x80000000u, 0x3fee39afu,
    0x8651a95fu, 0xbe55aad6u, 0xa0000000u, 0x3fee2a53u, 0x5e98c708u, 0xbe2fc4a9u,
    0xe0000000u, 0x3fee1afcu, 0x0989328du, 0x3e23958cu, 0x40000000u, 0x3fee0babu,
    0xee642abdu, 0xbe425dd8u, 0xa0000000u, 0x3fedfc5eu, 0xc394d236u, 0x3e526362u,
    0x20000000u, 0x3feded17u, 0xe104aa8eu, 0x3e4ce247u, 0xc0000000u, 0x3fedddd4u,
    0x265a9be4u, 0xbe5bb77au, 0x40000000u, 0x3fedce97u, 0x0ecac52fu, 0x3e4a7cb1u,
    0xe0000000u, 0x3fedbf5eu, 0x124cb3b8u, 0x3e257024u, 0x80000000u, 0x3fedb02bu,
    0xe6d4febeu, 0xbe2033eeu, 0x20000000u, 0x3feda0fdu, 0x39cca00eu, 0xbe3ddabcu,
    0xc0000000u, 0x3fed91d3u, 0xef8a552au, 0xbe543390u, 0x40000000u, 0x3fed82afu,
    0xb8e85204u, 0x3e513850u, 0xe0000000u, 0x3fed738fu, 0x3d59fe08u, 0xbe5db728u,
    0x40000000u, 0x3fed6475u, 0x3aa7ead1u, 0x3e58804bu, 0xc0000000u, 0x3fed555fu,
    0xf8a35ba9u, 0xbe5298b0u, 0x00000000u, 0x3fed464fu, 0x9a88dd15u, 0x3e5a8cdbu,
    0x40000000u, 0x3fed3743u, 0xb0b0a190u, 0x3e598635u, 0x80000000u, 0x3fed283cu,
    0xe2113295u, 0xbe5c1119u, 0x80000000u, 0x3fed193au, 0xafbf1728u, 0xbe492e9cu,
    0x60000000u, 0x3fed0a3du, 0xe4a4ccf3u, 0x3e19b90eu, 0x20000000u, 0x3fecfb45u,
    0xba3cbeb8u, 0x3e406b50u, 0xc0000000u, 0x3fecec51u, 0x110f7dddu, 0x3e0d6806u,
    0x40000000u, 0x3fecdd63u, 0x7dd7d508u, 0xbe5a8943u, 0x80000000u, 0x3fecce79u,
    0x9b60f271u, 0xbe50676au, 0x80000000u, 0x3fecbf94u, 0x0b9ad660u, 0x3e59174fu,
    0x60000000u, 0x3fecb0b4u, 0x00823d9cu, 0x3e5bbf72u, 0x20000000u, 0x3feca1d9u,
    0x38a6ec89u, 0xbe4d38f9u, 0x80000000u, 0x3fec9302u, 0x3a0b7d8eu, 0x3e53dbfdu,
    0xc0000000u, 0x3fec8430u, 0xc6826b34u, 0xbe27c5c9u, 0xc0000000u, 0x3fec7563u,
    0x0c706381u, 0xbe593653u, 0x60000000u, 0x3fec669bu, 0x7df34ec7u, 0x3e461ab5u,
    0xe0000000u, 0x3fec57d7u, 0x40e5e7e8u, 0xbe5c3daeu, 0x00000000u, 0x3fec4919u,
    0x5602770fu, 0xbe55219du, 0xc0000000u, 0x3fec3a5eu, 0xec7911ebu, 0x3e5a5d25u,
    0x60000000u, 0x3fec2ba9u, 0xb39ea225u, 0xbe53c00bu, 0x80000000u, 0x3fec1cf8u,
    0x967a212eu, 0x3e5a8ddfu, 0x60000000u, 0x3fec0e4cu, 0x580798bdu, 0x3e5f53abu,
    0x00000000u, 0x3febffa5u, 0xb8282df6u, 0xbe46b874u, 0x20000000u, 0x3febf102u,
    0xe33a6729u, 0x3e54963fu, 0x00000000u, 0x3febe264u, 0x3b53e88au, 0xbe3adce1u,
    0x60000000u, 0x3febd3cau, 0xc2585084u, 0x3e5cde9fu, 0x80000000u, 0x3febc535u,
    0xa335c5eeu, 0xbe39fd9cu, 0x20000000u, 0x3febb6a5u, 0x7325b04du, 0x3e42ba15u,
    0x60000000u, 0x3feba819u, 0x1564540fu, 0x3e3a9f35u, 0x40000000u, 0x3feb9992u,
    0x83fff592u, 0xbe5465ceu, 0xa0000000u, 0x3feb8b0fu, 0xb9da63d3u, 0xbe4b1a0au,
    0x80000000u, 0x3feb7c91u, 0x6d6f1ea4u, 0x3e557657u, 0x00000000u, 0x3feb6e18u,
    0x5e80a1bfu, 0x3e4ddbb6u, 0x00000000u, 0x3feb5fa3u, 0x1c9eacb5u, 0x3e592877u,
    0xa0000000u, 0x3feb5132u, 0x6d40beb3u, 0xbe51858cu, 0xa0000000u, 0x3feb42c6u,
    0xd740c67bu, 0x3e427ad2u, 0x40000000u, 0x3feb345fu, 0xa3e0cceeu, 0xbe5c2fc4u,
    0x40000000u, 0x3feb25fcu, 0x8e752b50u, 0xbe3da3c2u, 0xc0000000u, 0x3feb179du,
    0xa892e7deu, 0x3e1fb481u, 0xc0000000u, 0x3feb0943u, 0x21ed71e9u, 0xbe365206u,
    0x20000000u, 0x3feafaeeu, 0x0e1380a3u, 0x3e5c5b7bu, 0x20000000u, 0x3feaec9du,
    0x3c3d640eu, 0xbe5dbbd0u, 0x60000000u, 0x3feade50u, 0x8f97a715u, 0x3e3a8ec5u,
    0x20000000u, 0x3fead008u, 0x23ab2839u, 0x3e2fe98au, 0x40000000u, 0x3feac1c4u,
    0xf4bbd50fu, 0x3e54d8f6u, 0xe0000000u, 0x3feab384u, 0x14757c4du, 0xbe48774cu,
    0xc0000000u, 0x3feaa549u, 0x7c7b0eeau, 0x3e5b51bbu, 0x20000000u, 0x3fea9713u,
    0xf56f7013u, 0x3e386200u, 0xe0000000u, 0x3fea88e0u, 0xbe428ebeu, 0xbe514af5u,
    0xe0000000u, 0x3fea7ab2u, 0x8d0e4496u, 0x3e4f9165u, 0x60000000u, 0x3fea6c89u,
    0xdbacc5d5u, 0xbe5c063bu, 0x20000000u, 0x3fea5e64u, 0x3f19d970u, 0xbe5a0c8cu,
    0x20000000u, 0x3fea5043u, 0x09ea3e6bu, 0x3e5065dcu, 0x80000000u, 0x3fea4226u,
    0x78df246cu, 0x3e5e05f6u, 0x40000000u, 0x3fea340eu, 0x4057d4a0u, 0x3e431b2bu,
    0x40000000u, 0x3fea25fau, 0x82867bb5u, 0x3e4b76beu, 0xa0000000u, 0x3fea17eau,
    0x9436f40au, 0xbe5aad39u, 0x20000000u, 0x3fea09dfu, 0x4b5253b3u, 0x3e46380bu,
    0x00000000u, 0x3fe9fbd8u, 0x8fc52466u, 0xbe386f9bu, 0x20000000u, 0x3fe9edd5u,
    0x22d3f344u, 0xbe538347u, 0x60000000u, 0x3fe9dfd6u, 0x1ac33522u, 0x3e5dbc53u,
    0x00000000u, 0x3fe9d1dcu, 0xeabdff1du, 0x3e40fc0cu, 0xe0000000u, 0x3fe9c3e5u,
    0xafd30e73u, 0xbe585e63u, 0xe0000000u, 0x3fe9b5f3u, 0xa52f226au, 0xbe43e8f9u,
    0x20000000u, 0x3fe9a806u, 0xecb8698du, 0xbe515b36u, 0x80000000u, 0x3fe99a1cu,
    0xf2b4e89du, 0x3e48b62bu, 0x20000000u, 0x3fe98c37u, 0x7c9a88fbu, 0x3e44414cu,
    0x00000000u, 0x3fe97e56u, 0xda015741u, 0xbe5d13bau, 0xe0000000u, 0x3fe97078u,
    0x5fdace06u, 0x3e51b947u, 0x00000000u, 0x3fe962a0u, 0x956ca094u, 0x3e518785u,
    0x40000000u, 0x3fe954cbu, 0x01164c1du, 0x3e5d5b57u, 0xc0000000u, 0x3fe946fau,
    0xe63b3767u, 0xbe4f84e7u, 0x40000000u, 0x3fe9392eu, 0xe57cc2a9u, 0x3e34eda3u,
    0xe0000000u, 0x3fe92b65u, 0x8c75b544u, 0x3e5766a0u, 0xc0000000u, 0x3fe91da1u,
    0x37d1d087u, 0xbe5e2ab1u, 0x80000000u, 0x3fe90fe1u, 0xa953dc20u, 0x3e5fa1f3u,
    0x80000000u, 0x3fe90225u, 0xdbd3f369u, 0x3e47d6dbu, 0xa0000000u, 0x3fe8f46du,
    0x1c9be989u, 0xbe5e2b0au, 0xa0000000u, 0x3fe8e6b9u, 0x3c93d76au, 0x3e5c8618u,
    0xe0000000u, 0x3fe8d909u, 0x2182fc9au, 0xbe41aa9eu, 0x20000000u, 0x3fe8cb5eu,
    0xe6b3539du, 0xbe530d19u, 0x60000000u, 0x3fe8bdb6u, 0x49e58cc3u, 0xbe3bb374u,
    0xa0000000u, 0x3fe8b012u, 0xa7cfeb8fu, 0x3e56c412u, 0x00000000u, 0x3fe8a273u,
    0x8d52bc19u, 0x3e1429b8u, 0x60000000u, 0x3fe894d7u, 0x4dc32c6cu, 0xbe48604cu,
    0xc0000000u, 0x3fe8873fu, 0x0c868e56u, 0xbe564ee5u, 0x00000000u, 0x3fe879acu,
    0x56aee828u, 0x3e5e2fd8u, 0x60000000u, 0x3fe86c1cu, 0x7ceab8ecu, 0x3e493365u,
    0xc0000000u, 0x3fe85e90u, 0x78d4dadcu, 0xbe4f7f25u, 0x00000000u, 0x3fe85109u,
    0x0ccd8280u, 0x3e31e7a2u, 0x40000000u, 0x3fe84385u, 0x34ba4e15u, 0x3e328077u,
    0x80000000u, 0x3fe83605u, 0xa670975au, 0xbe53eee5u, 0xa0000000u, 0x3fe82889u,
    0xf61b77b2u, 0xbe43a20au, 0xa0000000u, 0x3fe81b11u, 0x13e6643bu, 0x3e5e5fe5u,
    0xc0000000u, 0x3fe80d9du, 0x82cc94e8u, 0xbe5ff1f9u, 0xa0000000u, 0x3fe8002du,
    0x8a0c9c5du, 0xbe42b0e7u, 0x60000000u, 0x3fe7f2c1u, 0x22a16f01u, 0x3e5d9ea0u,
    0x20000000u, 0x3fe7e559u, 0xc38cd451u, 0x3e506963u, 0xc0000000u, 0x3fe7d7f4u,
    0x9902bc71u, 0x3e4503d7u, 0x40000000u, 0x3fe7ca94u, 0xdef2a3c0u, 0x3e3d98edu,
    0xa0000000u, 0x3fe7bd37u, 0xed49abb0u, 0x3e24c1ffu, 0xe0000000u, 0x3fe7afdeu,
    0xe3b0be70u, 0xbe40c467u, 0x00000000u, 0x3fe7a28au, 0xaf9f193cu, 0xbe5dff6cu,
    0xe0000000u, 0x3fe79538u, 0xb74cf6b6u, 0xbe258ed0u, 0xa0000000u, 0x3fe787ebu,
    0x1d9127c7u, 0x3e345fb0u, 0x40000000u, 0x3fe77aa2u, 0x1028c21du, 0xbe4619bdu,
    0xa0000000u, 0x3fe76d5cu, 0x7cb0b5e4u, 0x3e40f1a2u, 0xe0000000u, 0x3fe7601au,
    0x2b1bc4adu, 0xbe32e8bbu, 0xe0000000u, 0x3fe752dcu, 0x6839f64eu, 0x3e41f57bu,
    0xc0000000u, 0x3fe745a2u, 0xc4121f7eu, 0xbe52c40au, 0x60000000u, 0x3fe7386cu,
    0xd6852d72u, 0xbe5c4e6bu, 0xc0000000u, 0x3fe72b39u, 0x91d690f7u, 0xbe57f88fu,
    0xe0000000u, 0x3fe71e0au, 0x627a2159u, 0xbe4425d5u, 0xc0000000u, 0x3fe710dfu,
    0x50a54033u, 0x3e422b7eu, 0x60000000u, 0x3fe703b8u, 0x3b0b5f91u, 0x3e5d3857u,
    0xe0000000u, 0x3fe6f694u, 0x84d628a2u, 0xbe51f090u, 0x00000000u, 0x3fe6e975u,
    0x306d8894u, 0xbe414d83u, 0xe0000000u, 0x3fe6dc58u, 0x30bf24aau, 0xbe4650cau,
    0x80000000u, 0x3fe6cf40u, 0xd4628d69u, 0xbe5db007u, 0xc0000000u, 0x3fe6c22bu,
    0xa2aae57bu, 0xbe31d279u, 0xc0000000u, 0x3fe6b51au, 0x860edf7eu, 0xbe2d4c4au,
    0x80000000u, 0x3fe6a80du, 0xf3559341u, 0xbe5f7e98u, 0xe0000000u, 0x3fe69b03u,
    0xa885899eu, 0xbe5c2011u, 0xe0000000u, 0x3fe68dfdu, 0x2bdc6d37u, 0x3e224a82u,
    0xa0000000u, 0x3fe680fbu, 0xc12ad1b9u, 0xbe40cf56u, 0x00000000u, 0x3fe673fdu,
    0x1bcdf659u, 0xbdf52f2du, 0x00000000u, 0x3fe66702u, 0x5df10408u, 0x3e5663e0u,
    0xc0000000u, 0x3fe65a0au, 0xa4070568u, 0xbe40b12fu, 0x00000000u, 0x3fe64d17u,
    0x71c54c47u, 0x3e5f5e8bu, 0x00000000u, 0x3fe64027u, 0xbd4b7e83u, 0x3e42ead6u,
    0xa0000000u, 0x3fe6333au, 0x61598bd2u, 0xbe4c48d4u, 0xc0000000u, 0x3fe62651u,
    0x6f538d61u, 0x3e548401u, 0xa0000000u, 0x3fe6196cu, 0x14344120u, 0xbe529af6u,
    0x00000000u, 0x3fe60c8bu, 0x5982c587u, 0xbe3e1e4fu, 0x00000000u, 0x3fe5ffadu,
    0xfe51d4eau, 0xbe4c897au, 0x80000000u, 0x3fe5f2d2u, 0xfd46ebe1u, 0x3e552e00u,
    0xa0000000u, 0x3fe5e5fbu, 0xa4695699u, 0x3e5ed471u, 0x60000000u, 0x3fe5d928u,
    0x80d118aeu, 0x3e456b61u, 0xa0000000u, 0x3fe5cc58u, 0x304c330bu, 0x3e54dc29u,
    0x80000000u, 0x3fe5bf8cu, 0x0af2dedfu, 0xbe3aa9bdu, 0xe0000000u, 0x3fe5b2c3u,
    0x15fc9258u, 0xbe479a37u, 0xc0000000u, 0x3fe5a5feu, 0x9292c7eau, 0x3e188650u,
    0x20000000u, 0x3fe5993du, 0x33b4d380u, 0x3e5d6d93u, 0x20000000u, 0x3fe58c7fu,
    0x02fd16c7u, 0x3e2fe961u, 0xa0000000u, 0x3fe57fc4u, 0x4a05edb6u, 0xbe4d55b4u,
    0xa0000000u, 0x3fe5730du, 0x3d443abbu, 0xbe5e6954u, 0x00000000u, 0x3fe5665au,
    0x024acfeau, 0x3e50e61bu, 0x00000000u, 0x3fe559aau, 0xcc9edd09u, 0xbe325403u,
    0x60000000u, 0x3fe54cfdu, 0x1fe26950u, 0x3e5d500eu, 0x60000000u, 0x3fe54054u,
    0x6c5ae164u, 0xbe4a79b4u, 0xc0000000u, 0x3fe533aeu, 0x154b0287u, 0xbe401571u,
    0xa0000000u, 0x3fe5270cu, 0x0673f401u, 0xbe56e56bu, 0xe0000000u, 0x3fe51a6du,
    0x751b639cu, 0x3e235269u, 0xa0000000u, 0x3fe50dd2u, 0x7c7b2bedu, 0x3ddec887u,
    0xc0000000u, 0x3fe5013au, 0xafab4e17u, 0x3e5e7575u, 0x60000000u, 0x3fe4f4a6u,
    0x2e308668u, 0x3e59aed6u, 0x80000000u, 0x3fe4e815u, 0xf33e2a76u, 0xbe51f184u,
    0xe0000000u, 0x3fe4db87u, 0x839f3e3eu, 0x3e57db01u, 0xc0000000u, 0x3fe4cefdu,
    0xa9eda7bbu, 0x3e535e0fu, 0x00000000u, 0x3fe4c277u, 0x2a8f66a5u, 0x3e5ce451u,
    0xc0000000u, 0x3fe4b5f3u, 0x05192456u, 0xbe4e8518u, 0xc0000000u, 0x3fe4a973u,
    0x4aa7cd1du, 0x3e46784au, 0x40000000u, 0x3fe49cf7u, 0x8e23025eu, 0xbe5749f2u,
    0x00000000u, 0x3fe4907eu, 0x18d30215u, 0x3e360f39u, 0x20000000u, 0x3fe48408u,
    0x63dcf2f3u, 0x3e5e00feu, 0xc0000000u, 0x3fe47795u, 0x46182d09u, 0xbe5173d9u,
    0xa0000000u, 0x3fe46b26u, 0x8f0e62aau, 0xbe48f281u, 0xe0000000u, 0x3fe45ebau,
    0x5775c40cu, 0xbe56aad4u, 0x60000000u, 0x3fe45252u, 0x0fe25f69u, 0x3e48bd71u,
    0x40000000u, 0x3fe445edu, 0xe9989ec5u, 0x3e590d97u, 0x80000000u, 0x3fe4398bu,
    0xb3d9ffe3u, 0x3e479dbcu, 0x20000000u, 0x3fe42d2du, 0x388e4d2eu, 0xbe5eed80u,
    0xe0000000u, 0x3fe420d1u, 0x6f797c18u, 0x3e554b4cu, 0x20000000u, 0x3fe4147au,
    0x31048bb4u, 0xbe5b1112u, 0x80000000u, 0x3fe40825u, 0x2efba4f9u, 0x3e48ebc7u,
    0x40000000u, 0x3fe3fbd4u, 0x50201119u, 0x3e40b701u, 0x40000000u, 0x3fe3ef86u,
    0x0a4db32cu, 0x3e551de8u, 0xa0000000u, 0x3fe3e33bu, 0x0c9c148bu, 0xbe50c1f6u,
    0x20000000u, 0x3fe3d6f4u, 0xc9129447u, 0x3e533fa0u, 0x00000000u, 0x3fe3cab0u,
    0xaae5b5a0u, 0xbe22b68eu, 0x20000000u, 0x3fe3be6fu, 0x02305e8au, 0xbe54fc08u,
    0x60000000u, 0x3fe3b231u, 0x7f908258u, 0x3e57dc05u, 0x00000000u, 0x3fe3a5f7u,
    0x1a09af78u, 0x3e08038bu, 0xe0000000u, 0x3fe399bfu, 0x490643c1u, 0xbe5dbe42u,
    0xe0000000u, 0x3fe38d8bu, 0x5e8ad724u, 0xbe3c2b72u, 0x20000000u, 0x3fe3815bu,
    0xc67196b6u, 0x3e1713cfu, 0xa0000000u, 0x3fe3752du, 0x6182e429u, 0xbe3ec14cu,
    0x40000000u, 0x3fe36903u, 0xab6eb1aeu, 0x3e5a2cc5u, 0x40000000u, 0x3fe35cdcu,
    0xfe5dc064u, 0xbe5c5878u, 0x40000000u, 0x3fe350b8u, 0x0ba6b9e4u, 0x3e51619bu,
    0x80000000u, 0x3fe34497u, 0x857761aau, 0x3e5fff53u, 0x00000000u, 0x3fe3387au,
    0xf872d68cu, 0x3e484f4du, 0xa0000000u, 0x3fe32c5fu, 0x087e97c2u, 0x3e52842eu,
    0x80000000u, 0x3fe32048u, 0x73d6d0c0u, 0xbe503edfu, 0x80000000u, 0x3fe31434u,
    0x0c1456a1u, 0xbe5f72adu, 0xa0000000u, 0x3fe30823u, 0x83a1a4d5u, 0xbe5e65ccu,
    0xe0000000u, 0x3fe2fc15u, 0x855a7390u, 0xbe506438u, 0x40000000u, 0x3fe2f00bu,
    0xa2898287u, 0x3e3d22a2u, 0xe0000000u, 0x3fe2e403u, 0x8b56f66fu, 0xbe5aa5fdu,
    0x80000000u, 0x3fe2d7ffu, 0x52db119au, 0x3e3a2e3du, 0x60000000u, 0x3fe2cbfeu,
    0xe2ddd4c0u, 0xbe586469u, 0x40000000u, 0x3fe2c000u, 0x6b01bf10u, 0x3e352b9du,
    0x40000000u, 0x3fe2b405u, 0xb07a1cdfu, 0x3e5c5cdau, 0x80000000u, 0x3fe2a80du,
    0xc7b5f868u, 0xbe5668b3u, 0xc0000000u, 0x3fe29c18u, 0x185edf62u, 0xbe563d66u,
    0x00000000u, 0x3fe29027u, 0xf729e1ccu, 0x3e59a9a0u, 0x80000000u, 0x3fe28438u,
    0x6433c727u, 0xbe43cc89u, 0x00000000u, 0x3fe2784du, 0x41782631u, 0xbe30750cu,
    0xa0000000u, 0x3fe26c64u, 0x914911b7u, 0xbe58290eu, 0x40000000u, 0x3fe2607fu,
    0x3dcc73e1u, 0xbe4269cdu, 0x00000000u, 0x3fe2549du, 0x2751bf70u, 0xbe5a6998u,
    0xc0000000u, 0x3fe248bdu, 0x4248b9fbu, 0xbe4ddb00u, 0x80000000u, 0x3fe23ce1u,
    0xf35cf82fu, 0x3e561b71u, 0x60000000u, 0x3fe23108u, 0x8e481a2du, 0x3e518fb9u,
    0x60000000u, 0x3fe22532u, 0x5ab96edcu, 0xbe5fafc5u, 0x40000000u, 0x3fe2195fu,
    0x80943911u, 0xbe07f819u, 0x40000000u, 0x3fe20d8fu, 0x386f2d6cu, 0xbe54ba8bu,
    0x40000000u, 0x3fe201c2u, 0xf29664acu, 0xbe5eb815u, 0x20000000u, 0x3fe1f5f8u,
    0x64f03390u, 0x3e5e320cu, 0x20000000u, 0x3fe1ea31u, 0x747ff696u, 0x3e5ef0a5u,
    0x40000000u, 0x3fe1de6du, 0x3e9ceb51u, 0xbe5f8d27u, 0x20000000u, 0x3fe1d2acu,
    0x4ae0b55eu, 0x3e5faa21u, 0x20000000u, 0x3fe1c6eeu, 0x28569a5eu, 0x3e598a4fu,
    0x20000000u, 0x3fe1bb33u, 0x54b33e07u, 0x3e46130au, 0x20000000u, 0x3fe1af7bu,
    0x024f1078u, 0xbe4dbf93u, 0x00000000u, 0x3fe1a3c6u, 0xb0783bfau, 0x3e419248u,
    0xe0000000u, 0x3fe19813u, 0x2f02b836u, 0x3e4e02b7u, 0xc0000000u, 0x3fe18c64u,
    0x28dec9d4u, 0x3e09064fu, 0x80000000u, 0x3fe180b8u, 0x45cbf406u, 0x3e5b1f46u,
    0x40000000u, 0x3fe1750fu, 0x03d9964cu, 0x3e5b0a79u, 0x00000000u, 0x3fe16969u,
    0x8b5b882bu, 0xbe238086u, 0xa0000000u, 0x3fe15dc5u, 0x73bad6f8u, 0xbdf1fca4u,
    0x20000000u, 0x3fe15225u, 0x5385769cu, 0x3e5e8d76u, 0xa0000000u, 0x3fe14687u,
    0x1676dc6bu, 0x3e571d08u, 0x20000000u, 0x3fe13aedu, 0xa8c41c7fu, 0xbe598a25u,
    0x60000000u, 0x3fe12f55u, 0xc4e1aaf0u, 0x3e435277u, 0xa0000000u, 0x3fe123c0u,
    0x403638e1u, 0xbe21aa7cu, 0xc0000000u, 0x3fe1182eu, 0x557a092bu, 0xbdd0116bu,
    0xc0000000u, 0x3fe10c9fu, 0x7d779f66u, 0x3e4a61bau, 0xc0000000u, 0x3fe10113u,
    0x2b09c645u, 0xbe5d586eu, 0x20000000u, 0x3fe0ea04u, 0xea2cad46u, 0x3e5aa97cu,
    0x20000000u, 0x3fe0d300u, 0x23190e54u, 0x3e50f1a7u, 0xa0000000u, 0x3fe0bc07u,
    0x1379a5a6u, 0xbe51619du, 0x60000000u, 0x3fe0a51au, 0x926a3d4au, 0x3e5cf019u,
    0xa0000000u, 0x3fe08e38u, 0xa8c24358u, 0x3e35241eu, 0x20000000u, 0x3fe07762u,
    0x24317e7au, 0x3e512cfau, 0x00000000u, 0x3fe06097u, 0xfd9cf274u, 0xbe55bef3u,
    0x00000000u, 0x3fe049d7u, 0x3689b49du, 0xbe36d26du, 0x40000000u, 0x3fe03322u,
    0xf72ef6c4u, 0xbe54cd08u, 0xa0000000u, 0x3fe01c78u, 0x23702d2du, 0xbe5900bfu,
    0x00000000u, 0x3fe005dau, 0x3f59c14cu, 0x3e57d80bu, 0x40000000u, 0x3fdfde8du,
    0xad67766du, 0xbe57fad4u, 0x40000000u, 0x3fdfb17cu, 0x644f4ae7u, 0x3e1ee43bu,
    0x40000000u, 0x3fdf8481u, 0x903234d2u, 0x3e501a86u, 0x40000000u, 0x3fdf579cu,
    0xafe9e509u, 0xbe267c3eu, 0x00000000u, 0x3fdf2acdu, 0xb7dfda0bu, 0xbe48149bu,
    0x40000000u, 0x3fdefe13u, 0x3b94305eu, 0x3e5f4ea7u, 0x80000000u, 0x3fded16fu,
    0x5d95da61u, 0xbe55c198u, 0x00000000u, 0x3fdea4e1u, 0x406960c9u, 0xbdd99a19u,
    0x00000000u, 0x3fde7868u, 0xd22f3539u, 0x3e470c78u, 0x80000000u, 0x3fde4c04u,
    0x83eec535u, 0xbe3e1232u, 0x40000000u, 0x3fde1fb6u, 0x3dfbffcbu, 0xbe4b7d71u,
    0x40000000u, 0x3fddf37du, 0x7e1be4e0u, 0xbe5b8f8fu, 0x40000000u, 0x3fddc759u,
    0x46dae887u, 0xbe350458u, 0x80000000u, 0x3fdd9b4au, 0xed6ecc49u, 0xbe5f0045u,
    0x80000000u, 0x3fdd6f50u, 0x2e9e883cu, 0x3e2915dau, 0x80000000u, 0x3fdd436bu,
    0xf0bccb32u, 0x3e4a68c9u, 0x80000000u, 0x3fdd179bu, 0x9bbfc779u, 0xbe54a26au,
    0x00000000u, 0x3fdcebe0u, 0x7cea33abu, 0x3e43c6b7u, 0x40000000u, 0x3fdcc039u,
    0xe740fd06u, 0x3e5526c2u, 0x40000000u, 0x3fdc94a7u, 0x9eadeb1au, 0xbe396d8du,
    0xc0000000u, 0x3fdc6929u, 0xf0a8f95au, 0xbe5c0ab2u, 0x80000000u, 0x3fdc3dc0u,
    0x6ee2693bu, 0x3e0992e6u, 0xc0000000u, 0x3fdc126bu, 0x5ac6b581u, 0xbe2834b6u,
    0x40000000u, 0x3fdbe72bu, 0x8cc226ffu, 0x3e3596a6u, 0x00000000u, 0x3fdbbbffu,
    0xf92a74bbu, 0x3e3c5813u, 0x00000000u, 0x3fdb90e7u, 0x479664c0u, 0xbe50d644u,
    0x00000000u, 0x3fdb65e3u, 0x5004975bu, 0xbe55258fu, 0x00000000u, 0x3fdb3af3u,
    0xe4b23194u, 0xbe588407u, 0xc0000000u, 0x3fdb1016u, 0xe65d4d0au, 0x3e527c26u,
    0x80000000u, 0x3fdae54eu, 0x814fddd6u, 0x3e5962a2u, 0x40000000u, 0x3fdaba9au,
    0xe19d0913u, 0xbe562f4eu, 0x80000000u, 0x3fda8ff9u, 0x43cfd006u, 0xbe4cfdebu,
    0x40000000u, 0x3fda656cu, 0x686f0a4eu, 0x3e5e47a8u, 0xc0000000u, 0x3fda3af2u,
    0x7200d410u, 0x3e5e1199u, 0xc0000000u, 0x3fda108cu, 0xabd2266eu, 0x3e5ee4d1u,
    0x40000000u, 0x3fd9e63au, 0x396f8f2cu, 0x3e4dbffbu, 0x00000000u, 0x3fd9bbfbu,
    0xe32b25ddu, 0x3e5c3a54u, 0x40000000u, 0x3fd991cfu, 0x431e4035u, 0xbe457925u,
    0x80000000u, 0x3fd967b6u, 0x7bed3dd3u, 0x3e40c61du, 0x00000000u, 0x3fd93db1u,
    0xd7449365u, 0x3e306419u, 0x80000000u, 0x3fd913beu, 0x1746e791u, 0x3e56fcfcu,
    0x40000000u, 0x3fd8e9dfu, 0xf3a9028bu, 0xbe5041b9u, 0xc0000000u, 0x3fd8c012u,
    0x56840c50u, 0xbe26e20au, 0x40000000u, 0x3fd89659u, 0x19763102u, 0xbe51f466u,
    0x80000000u, 0x3fd86cb2u, 0x7032de7cu, 0xbe4d298au, 0x80000000u, 0x3fd8431eu,
    0xdeb39fabu, 0xbe4361ebu, 0x40000000u, 0x3fd8199du, 0x5d01cbe0u, 0xbe5425b3u,
    0x80000000u, 0x3fd7f02eu, 0x3ce99aa9u, 0x3e146fa8u, 0x80000000u, 0x3fd7c6d2u,
    0xd1a262b9u, 0xbe5a1a69u, 0xc0000000u, 0x3fd79d88u, 0x8606c236u, 0x3e423a08u,
    0x80000000u, 0x3fd77451u, 0x8fd1e1b7u, 0x3e5a6a63u, 0xc0000000u, 0x3fd74b2cu,
    0xe491456au, 0x3e42c1cau, 0x40000000u, 0x3fd7221au, 0x4499a6d7u, 0x3e36a69au,
    0x00000000u, 0x3fd6f91au, 0x5237df94u, 0xbe0f8f02u, 0x00000000u, 0x3fd6d02cu,
    0xb6482c6eu, 0xbe5abcf7u, 0x00000000u, 0x3fd6a750u, 0x1919fd61u, 0xbe57ade2u,
    0x00000000u, 0x3fd67e86u, 0xaa7a994du, 0xbe3f3fbdu, 0x00000000u, 0x3fd655ceu,
    0x67db014cu, 0x3e33c550u, 0x00000000u, 0x3fd62d28u, 0xa82856b7u, 0xbe1409d1u,
    0xc0000000u, 0x3fd60493u, 0x1e6a300du, 0x3e55d899u, 0x80000000u, 0x3fd5dc11u,
    0x1222bd5cu, 0xbe35bfc0u, 0xc0000000u, 0x3fd5b3a0u, 0x6e8dc2d3u, 0x3e5d4d79u,
    0x00000000u, 0x3fd58b42u, 0xe0e4ace6u, 0xbe517303u, 0x80000000u, 0x3fd562f4u,
    0xb306e0a8u, 0x3e5edf0fu, 0xc0000000u, 0x3fd53ab8u, 0x6574bc54u, 0x3e5ee859u,
    0x80000000u, 0x3fd5128eu, 0xea902207u, 0x3e5f6188u, 0xc0000000u, 0x3fd4ea75u,
    0x9f911d79u, 0x3e511735u, 0x80000000u, 0x3fd4c26eu, 0xf9c77397u, 0xbe5b1643u,
    0x40000000u, 0x3fd49a78u, 0x15fc9258u, 0x3e479a37u, 0x80000000u, 0x3fd47293u,
    0xd5a04dd9u, 0xbe426e56u, 0xc0000000u, 0x3fd44abfu, 0xe04042f5u, 0x3e56f7c6u,
    0x40000000u, 0x3fd422fdu, 0x1d8bf2c8u, 0x3e5d8810u, 0x00000000u, 0x3fd3fb4cu,
    0x88a8ddeeu, 0xbe311454u, 0xc0000000u, 0x3fd3d3abu, 0x3e3b5e47u, 0xbe5d1b72u,
    0x40000000u, 0x3fd3ac1cu, 0xc2ab5d59u, 0x3e31b02bu, 0xc0000000u, 0x3fd3849du,
    0xd4e34b9eu, 0x3e51cb2fu, 0x40000000u, 0x3fd35d30u, 0x177204fbu, 0xbe2b8cd7u,
    0x80000000u, 0x3fd335d3u, 0xfcd38c82u, 0xbe4356e1u, 0x80000000u, 0x3fd30e87u,
    0x64f54accu, 0xbe4e6224u, 0x00000000u, 0x3fd2e74cu, 0xaa7975d9u, 0x3e5dc0feu,
    0x80000000u, 0x3fd2c021u, 0x516dab3fu, 0xbe50ffa3u, 0x40000000u, 0x3fd29907u,
    0x2bfb7313u, 0x3e5674a2u, 0xc0000000u, 0x3fd271fdu, 0x0549fc99u, 0x3e385d29u,
    0xc0000000u, 0x3fd24b04u, 0x55b63073u, 0xbe500c6du, 0x00000000u, 0x3fd2241cu,
    0x3f91953au, 0x3e389977u, 0xc0000000u, 0x3fd1fd43u, 0xa1543f71u, 0xbe3487abu,
    0xc0000000u, 0x3fd1d67bu, 0x4ec8867cu, 0x3df6a2dcu, 0x00000000u, 0x3fd1afc4u,
    0x4328e3bbu, 0x3e41d9c0u, 0x80000000u, 0x3fd1891cu, 0x2e1cda84u, 0x3e3bdd87u,
    0x40000000u, 0x3fd16285u, 0x4b5331aeu, 0xbe53128eu, 0x00000000u, 0x3fd13bfeu,
    0xb9aec164u, 0xbe52ac98u, 0xc0000000u, 0x3fd11586u, 0xd91e1316u, 0xbe350630u,
    0x80000000u, 0x3fd0ef1fu, 0x7cacc12cu, 0x3e3f5219u, 0x40000000u, 0x3fd0c8c8u,
    0xbce277b7u, 0x3e3d30c0u, 0x00000000u, 0x3fd0a281u, 0x2a63447du, 0xbe541377u,
    0x80000000u, 0x3fd07c49u, 0xfac483b5u, 0xbe5772ecu, 0xc0000000u, 0x3fd05621u,
    0x36b8a570u, 0xbe4fd4bdu, 0xc0000000u, 0x3fd03009u, 0xbae505f7u, 0xbe450388u,
    0x80000000u, 0x3fd00a01u, 0x3e35aeadu, 0xbe5430fcu, 0x80000000u, 0x3fcfc811u,
    0x707475acu, 0x3e38806eu, 0x80000000u, 0x3fcf7c3fu, 0xc91817fcu, 0xbe40cceau,
    0x80000000u, 0x3fcf308cu, 0xae05d5e9u, 0xbe4919b8u, 0x80000000u, 0x3fcee4f8u,
    0xae6cc9e6u, 0xbe530b94u, 0x00000000u, 0x3fce9983u, 0x1efe3e8eu, 0x3e57747eu,
    0x00000000u, 0x3fce4e2du, 0xda78d9bfu, 0xbe59a608u, 0x00000000u, 0x3fce02f5u,
    0x8abe2c2eu, 0x3e4a35adu, 0x00000000u, 0x3fcdb7dcu, 0x1495450du, 0xbe0872ccu,
    0x80000000u, 0x3fcd6ce1u, 0x86ee0ba0u, 0xbe4f59a0u, 0x00000000u, 0x3fcd2205u,
    0xe81ca888u, 0x3e5402c3u, 0x00000000u, 0x3fccd747u, 0x3b4424b9u, 0x3e5dfdc3u,
    0x80000000u, 0x3fcc8ca7u, 0xd305b56cu, 0x3e202da6u, 0x00000000u, 0x3fcc4226u,
    0x399a6910u, 0xbe482a1cu, 0x80000000u, 0x3fcbf7c2u, 0x747f7938u, 0xbe587372u,
    0x80000000u, 0x3fcbad7cu, 0x6fc246a0u, 0x3e50d83du, 0x00000000u, 0x3fcb6355u,
    0xee9e9be5u, 0xbe5c35bdu, 0x80000000u, 0x3fcb194au, 0x8416c0bcu, 0x3e546d4fu,
    0x00000000u, 0x3fcacf5eu, 0x49f7f08fu, 0x3e56da76u, 0x00000000u, 0x3fca858fu,
    0x5dc30de2u, 0x3e5f390cu, 0x00000000u, 0x3fca3bdeu, 0x950583b6u, 0xbe5e4169u,
    0x80000000u, 0x3fc9f249u, 0x33631553u, 0x3e52aeb1u, 0x00000000u, 0x3fc9a8d3u,
    0xde8795a6u, 0xbe59a504u, 0x00000000u, 0x3fc95f79u, 0x076bf41eu, 0x3e5122feu,
    0x80000000u, 0x3fc9163cu, 0x2914c8e7u, 0x3e3dd064u, 0x00000000u, 0x3fc8cd1du,
    0x3a30eca3u, 0xbe21b4aau, 0x80000000u, 0x3fc8841au, 0xb2a96650u, 0xbe575444u,
    0x80000000u, 0x3fc83b34u, 0x2376c0cbu, 0xbe2a74c7u, 0x80000000u, 0x3fc7f26bu,
    0xd8a0b653u, 0xbe5181b6u, 0x00000000u, 0x3fc7a9bfu, 0x32257882u, 0xbe4a78b4u,
    0x00000000u, 0x3fc7612fu, 0x1eee8bd9u, 0xbe1bfe9du, 0x80000000u, 0x3fc718bbu,
    0x0c603cc4u, 0x3e36fdc9u, 0x80000000u, 0x3fc6d064u, 0x3728b8cfu, 0xbe1e542eu,
    0x80000000u, 0x3fc68829u, 0xc79a4067u, 0x3e5c380fu, 0x00000000u, 0x3fc6400bu,
    0xf69eac69u, 0x3e550a84u, 0x80000000u, 0x3fc5f808u, 0xb7a780a4u, 0x3e5d9224u,
    0x80000000u, 0x3fc5b022u, 0xad9dfb1eu, 0xbe55242fu, 0x00000000u, 0x3fc56858u,
    0x659b18beu, 0xbe4bfda3u, 0x80000000u, 0x3fc520a9u, 0x66ee3631u, 0xbe57d769u,
    0x80000000u, 0x3fc4d916u, 0x1ec62819u, 0x3e2427f7u, 0x80000000u, 0x3fc4919fu,
    0xdec25369u, 0xbe435431u, 0x00000000u, 0x3fc44a44u, 0xa8acfc4bu, 0xbe3c62e8u,
    0x00000000u, 0x3fc40304u, 0xcf1d3eabu, 0xbdfba29fu, 0x80000000u, 0x3fc3bbdfu,
    0x79aba3eau, 0xbdf1b7c8u, 0x80000000u, 0x3fc374d6u, 0xb8d186dau, 0xbe5130cfu,
    0x80000000u, 0x3fc32de8u, 0x9d74f152u, 0x3e2285b6u, 0x00000000u, 0x3fc2e716u,
    0x50ae7ca9u, 0xbe503920u, 0x80000000u, 0x3fc2a05eu, 0x6caed92eu, 0xbe533924u,
    0x00000000u, 0x3fc259c2u, 0x9cb5034eu, 0xbe510e31u, 0x80000000u, 0x3fc21340u,
    0x12c4d378u, 0xbe540b43u, 0x80000000u, 0x3fc1ccd9u, 0xcc418706u, 0x3e59887au,
    0x00000000u, 0x3fc1868eu, 0x921f4106u, 0xbe528e67u, 0x80000000u, 0x3fc1405cu,
    0x3969441eu, 0x3e5d8051u, 0x00000000u, 0x3fc0fa46u, 0xd941ef5bu, 0x3e5f9079u,
    0x80000000u, 0x3fc0b44au, 0x5a3e81b2u, 0xbe567691u, 0x00000000u, 0x3fc06e69u,
    0x9d66afe7u, 0xbe4d43fbu, 0x00000000u, 0x3fc028a2u, 0x0a92a162u, 0xbe52f394u,
    0x00000000u, 0x3fbfc5eau, 0x209897e5u, 0x3e529e37u, 0x00000000u, 0x3fbf3ac5u,
    0x8458bd7bu, 0x3e582831u, 0x00000000u, 0x3fbeafd5u, 0xb8d8b4b8u, 0xbe486b4au,
    0x00000000u, 0x3fbe2518u, 0xe0a3b7b6u, 0x3e5bafd2u, 0x00000000u, 0x3fbd9a90u,
    0x2bf2710eu, 0x3e383b2bu, 0x00000000u, 0x3fbd103cu, 0x73eb6ab7u, 0xbe56d78du,
    0x00000000u, 0x3fbc861bu, 0x32ceaff5u, 0xbe32dc5au, 0x00000000u, 0x3fbbfc2eu,
    0xbee04cb7u, 0xbe4a71a4u, 0x00000000u, 0x3fbb7274u, 0x35ae9577u, 0x3e38142fu,
    0x00000000u, 0x3fbae8eeu, 0xcbaddab4u, 0xbe5490f0u, 0x00000000u, 0x3fba5f9au,
    0x95ce1114u, 0x3e597c71u, 0x00000000u, 0x3fb9d67au, 0x6d7c0f78u, 0x3e3abc2du,
    0x00000000u, 0x3fb94d8du, 0x2841a782u, 0xbe566cbcu, 0x00000000u, 0x3fb8c4d2u,
    0x6ed429c6u, 0xbe3cfff9u, 0x00000000u, 0x3fb83c4au, 0xe4a49fbbu, 0xbe552964u,
    0x00000000u, 0x3fb7b3f4u, 0x2193d81eu, 0xbe42fa72u, 0x00000000u, 0x3fb72bd0u,
    0xdd70c122u, 0x3e527a8cu, 0x00000000u, 0x3fb6a3dfu, 0x03108a54u, 0xbe450393u,
    0x00000000u, 0x3fb61c1fu, 0x30ff7954u, 0x3e565840u, 0x00000000u, 0x3fb59492u,
    0xdedd460cu, 0xbe5422b5u, 0x00000000u, 0x3fb50d36u, 0x950f9f45u, 0xbe5313f6u,
    0x00000000u, 0x3fb4860bu, 0x582cdcb1u, 0x3e506d39u, 0x00000000u, 0x3fb3ff12u,
    0x7216d3a6u, 0x3e4aa719u, 0x00000000u, 0x3fb3784au, 0x57a423fdu, 0x3e5a9b9fu,
    0x00000000u, 0x3fb2f1b4u, 0x7a138b41u, 0xbe50b418u, 0x00000000u, 0x3fb26b4eu,
    0x2fbfd7eau, 0x3e23a53eu, 0x00000000u, 0x3fb1e519u, 0x18913ccbu, 0x3e465fc1u,
    0x00000000u, 0x3fb15f15u, 0x7ea24e21u, 0x3e042843u, 0x00000000u, 0x3fb0d941u,
    0x7c6d9c77u, 0x3e59f61eu, 0x00000000u, 0x3fb0539eu, 0x114efd44u, 0x3e4ccab7u,
    0x00000000u, 0x3faf9c56u, 0x1777f657u, 0x3e552f65u, 0x00000000u, 0x3fae91d2u,
    0xc317b86au, 0xbe5a61e0u, 0x00000000u, 0x3fad87acu, 0xb7664efbu, 0xbe41f64eu,
    0x00000000u, 0x3fac7de6u, 0x5d3d03a9u, 0x3e0807a0u, 0x00000000u, 0x3fab7480u,
    0x743c38ebu, 0xbe3726e1u, 0x00000000u, 0x3faa6b78u, 0x06a253f1u, 0x3e5ad636u,
    0x00000000u, 0x3fa962d0u, 0xa35f541bu, 0x3e5a187au, 0x00000000u, 0x3fa85a88u,
    0x4b86e446u, 0xbe508150u, 0x00000000u, 0x3fa7529cu, 0x2589cacfu, 0x3e52938au,
    0x00000000u, 0x3fa64b10u, 0xaf6b11f2u, 0xbe3454cdu, 0x00000000u, 0x3fa543e2u,
    0x97506fefu, 0xbe5fdec5u, 0x00000000u, 0x3fa43d10u, 0xe75f7dd9u, 0xbe388dd3u,
    0x00000000u, 0x3fa3369cu, 0xa4139632u, 0xbdea5177u, 0x00000000u, 0x3fa23086u,
    0x352d6f1eu, 0xbe565ad6u, 0x00000000u, 0x3fa12accu, 0x77449eb7u, 0xbe50d5c7u,
    0x00000000u, 0x3fa0256eu, 0x7478da78u, 0x3e404724u, 0x00000000u, 0x3f9e40dcu,
    0xf59cef7fu, 0xbe539d0au, 0x00000000u, 0x3f9c3790u, 0x1511d43cu, 0x3e53c2c8u,
    0x00000000u, 0x3f9a2f00u, 0x9b8bff3cu, 0xbe43b3e1u, 0x00000000u, 0x3f982724u,
    0xad1e22a5u, 0x3e46f0bdu, 0x00000000u, 0x3f962000u, 0x130d9356u, 0x3e475ba0u,
    0x00000000u, 0x3f941994u, 0x8f86f883u, 0xbe513d0bu, 0x00000000u, 0x3f9213dcu,
    0x914d0dc8u, 0xbe534335u, 0x00000000u, 0x3f900ed8u, 0x2d73e5e7u, 0xbe22ba75u,
    0x00000000u, 0x3f8c1510u, 0xc5b7d70eu, 0x3e599c5du, 0x00000000u, 0x3f880de0u,
    0x8a27857eu, 0xbe3d28c8u, 0x00000000u, 0x3f840810u, 0xda767328u, 0x3e531b3du,
    0x00000000u, 0x3f8003b0u, 0x77bacaf3u, 0xbe5f04e3u, 0x00000000u, 0x3f780150u,
    0xdf4b0720u, 0x3e5a8bffu, 0x00000000u, 0x3f6ffc40u, 0x34c48e71u, 0xbe3fcd99u,
    0x00000000u, 0x3f5ff6c0u, 0x1ad218afu, 0xbe4c78a7u, 0x00000000u, 0x00000000u,
    0x00000000u, 0x80000000u, 0x00000000u, 0xfffff800u, 0x00000000u, 0xfffff800u,
    0x00000000u, 0x3ff72000u, 0x161bb241u, 0xbf5dabe1u, 0x6dc96112u, 0xbf836578u,
    0xee241472u, 0xbf9b0301u, 0x9f95985au, 0xbfb528dbu, 0xb3841d2au, 0xbfd619b6u,
    0x518775e3u, 0x3f9004f2u, 0xac8349bbu, 0x3fa76c9bu, 0x486ececcu, 0x3fc4635eu,
    0x161bb241u, 0xbf5dabe1u, 0x9f95985au, 0xbfb528dbu, 0xf8b5787du, 0x3ef2531eu,
    0x486ececbu, 0x3fc4635eu, 0x412055ccu, 0xbdd61bb2u, 0x00000000u, 0xfffffff8u,
    0x00000000u, 0xffffffffu, 0x00000000u, 0x3ff00000u, 0x00000000u, 0x3b700000u,
    0xfa5abcbfu, 0x3ff00b1au, 0xa7609f71u, 0xbc84f6b2u, 0xa9fb3335u, 0x3ff0163du,
    0x9ab8cdb7u, 0x3c9b6129u, 0x143b0281u, 0x3ff02168u, 0x0fc54eb6u, 0xbc82bf31u,
    0x3e778061u, 0x3ff02c9au, 0x535b085du, 0xbc719083u, 0x2e11bbccu, 0x3ff037d4u,
    0xeeade11au, 0x3c656811u, 0xe86e7f85u, 0x3ff04315u, 0x1977c96eu, 0xbc90a31cu,
    0x72f654b1u, 0x3ff04e5fu, 0x3aa0d08cu, 0x3c84c379u, 0xd3158574u, 0x3ff059b0u,
    0xa475b465u, 0x3c8d73e2u, 0x0e3c1f89u, 0x3ff0650au, 0x5799c397u, 0xbc95cb7bu,
    0x29ddf6deu, 0x3ff0706bu, 0xe2b13c27u, 0xbc8c91dfu, 0x2b72a836u, 0x3ff07bd4u,
    0x54458700u, 0x3c832334u, 0x18759bc8u, 0x3ff08745u, 0x4bb284ffu, 0x3c6186beu,
    0xf66607e0u, 0x3ff092bdu, 0x800a3fd1u, 0xbc968063u, 0xcac6f383u, 0x3ff09e3eu,
    0x18316136u, 0x3c914878u, 0x9b1f3919u, 0x3ff0a9c7u, 0x873d1d38u, 0x3c85d16cu,
    0x6cf9890fu, 0x3ff0b558u, 0x4adc610bu, 0x3c98a62eu, 0x45e46c85u, 0x3ff0c0f1u,
    0x06d21cefu, 0x3c94f989u, 0x2b7247f7u, 0x3ff0cc92u, 0x16e24f71u, 0x3c901edcu,
    0x23395decu, 0x3ff0d83bu, 0xe43f316au, 0xbc9bc14du, 0x32d3d1a2u, 0x3ff0e3ecu,
    0x27c57b52u, 0x3c403a17u, 0x5fdfa9c5u, 0x3ff0efa5u, 0xbc54021bu, 0xbc949db9u,
    0xaffed31bu, 0x3ff0fb66u, 0xc44ebd7bu, 0xbc6b9bedu, 0x28d7233eu, 0x3ff10730u,
    0x1692fdd5u, 0x3c8d46ebu, 0xd0125b51u, 0x3ff11301u, 0x39449b3au, 0xbc96c510u,
    0xab5e2ab6u, 0x3ff11edbu, 0xf703fb72u, 0xbc9ca454u, 0xc06c31ccu, 0x3ff12abdu,
    0xb36ca5c7u, 0xbc51b514u, 0x14f204abu, 0x3ff136a8u, 0xba48dcf0u, 0xbc67108fu,
    0xaea92de0u, 0x3ff1429au, 0x9af1369eu, 0xbc932fbfu, 0x934f312eu, 0x3ff14e95u,
    0x39bf44abu, 0xbc8b91e8u, 0xc8a58e51u, 0x3ff15a98u, 0xb9eeab0au, 0x3c82406au,
    0x5471c3c2u, 0x3ff166a4u, 0x82ea1a32u, 0x3c58f23bu, 0x3c7d517bu, 0x3ff172b8u,
    0xb9d78a76u, 0xbc819041u, 0x8695bbc0u, 0x3ff17ed4u, 0xe2ac5a64u, 0x3c709e3fu,
    0x388c8deau, 0x3ff18af9u, 0xd1970f6cu, 0xbc911023u, 0x58375d2fu, 0x3ff19726u,
    0x85f17e08u, 0x3c94aaddu, 0xeb6fcb75u, 0x3ff1a35bu, 0x7b4968e4u, 0x3c8e5b4cu,
    0xf8138a1cu, 0x3ff1af99u, 0xa4b69280u, 0x3c97bf85u, 0x84045cd4u, 0x3ff1bbe0u,
    0x352ef607u, 0xbc995386u, 0x95281c6bu, 0x3ff1c82fu, 0x8010f8c9u, 0x3c900977u,
    0x3168b9aau, 0x3ff1d487u, 0x00a2643cu, 0x3c9e016eu, 0x5eb44027u, 0x3ff1e0e7u,
    0x088cb6deu, 0xbc96fdd8u, 0x22fcd91du, 0x3ff1ed50u, 0x027bb78cu, 0xbc91df98u,
    0x8438ce4du, 0x3ff1f9c1u, 0xa097af5cu, 0xbc9bf524u, 0x88628cd6u, 0x3ff2063bu,
    0x814a8495u, 0x3c8dc775u, 0x3578a819u, 0x3ff212beu, 0x2cfcaac9u, 0x3c93592du,
    0x917ddc96u, 0x3ff21f49u, 0x9494a5eeu, 0x3c82a97eu, 0xa27912d1u, 0x3ff22bddu,
    0x5577d69fu, 0x3c8d34fbu, 0x6e756238u, 0x3ff2387au, 0xb6c70573u, 0x3c99b07eu,
    0xfb82140au, 0x3ff2451fu, 0x911ca996u, 0x3c8acfccu, 0x4fb2a63fu, 0x3ff251ceu,
    0xbef4f4a4u, 0x3c8ac155u, 0x711ece75u, 0x3ff25e85u, 0x4ac31b2cu, 0x3c93e1a2u,
    0x65e27cddu, 0x3ff26b45u, 0x9940e9d9u, 0x3c82bd33u, 0x341ddf29u, 0x3ff2780eu,
    0x05f9e76cu, 0x3c9e067cu, 0xe1f56381u, 0x3ff284dfu, 0x8c3f0d7eu, 0xbc9a4c3au,
    0x7591bb70u, 0x3ff291bau, 0x28401cbdu, 0xbc82cc72u, 0xf51fdee1u, 0x3ff29e9du,
    0xafad1255u, 0x3c8612e8u, 0x66d10f13u, 0x3ff2ab8au, 0x191690a7u, 0xbc995743u,
    0xd0dad990u, 0x3ff2b87fu, 0xd6381aa4u, 0xbc410adcu, 0x39771b2fu, 0x3ff2c57eu,
    0xa6eb5124u, 0xbc950145u, 0xa6e4030bu, 0x3ff2d285u, 0x54db41d5u, 0x3c900247u,
    0x1f641589u, 0x3ff2df96u, 0xfbbce198u, 0x3c9d16cfu, 0xa93e2f56u, 0x3ff2ecafu,
    0x45d52383u, 0x3c71ca0fu, 0x4abd886bu, 0x3ff2f9d2u, 0x532bda93u, 0xbc653c55u,
    0x0a31b715u, 0x3ff306feu, 0xd23182e4u, 0x3c86f46au, 0xedeeb2fdu, 0x3ff31432u,
    0xf3f3fcd1u, 0x3c8959a3u, 0xfc4cd831u, 0x3ff32170u, 0x8e18047cu, 0x3c8a9ce7u,
    0x3ba8ea32u, 0x3ff32eb8u, 0x3cb4f318u, 0xbc9c45e8u, 0xb26416ffu, 0x3ff33c08u,
    0x843659a6u, 0x3c932721u, 0x66e3fa2du, 0x3ff34962u, 0x930881a4u, 0xbc835a75u,
    0x5f929ff1u, 0x3ff356c5u, 0x5c4e4628u, 0xbc8b5ceeu, 0xa2de883bu, 0x3ff36431u,
    0xa06cb85eu, 0xbc8c3144u, 0x373aa9cbu, 0x3ff371a7u, 0xbf42eae2u, 0xbc963aeau,
    0x231e754au, 0x3ff37f26u, 0x9eceb23cu, 0xbc99f5cau, 0x6d05d866u, 0x3ff38caeu,
    0x3c9904bdu, 0xbc9e958du, 0x1b7140efu, 0x3ff39a40u, 0xfc8e2934u, 0xbc99a9a5u,
    0x34e59ff7u, 0x3ff3a7dbu, 0xd661f5e3u, 0xbc75e436u, 0xbfec6cf4u, 0x3ff3b57fu,
    0xe26fff18u, 0x3c954c66u, 0xc313a8e5u, 0x3ff3c32du, 0x375d29c3u, 0xbc9efff8u,
    0x44ede173u, 0x3ff3d0e5u, 0x8c284c71u, 0x3c7fe8d0u, 0x4c123422u, 0x3ff3dea6u,
    0x11f09ebcu, 0x3c8ada09u, 0xdf1c5175u, 0x3ff3ec70u, 0x7b8c9bcau, 0xbc8af663u,
    0x04ac801cu, 0x3ff3fa45u, 0xf956f9f3u, 0xbc97d023u, 0xc367a024u, 0x3ff40822u,
    0xb6f4d048u, 0x3c8bddf8u, 0x21f72e2au, 0x3ff4160au, 0x1c309278u, 0xbc5ef369u,
    0x2709468au, 0x3ff423fbu, 0xc0b314ddu, 0xbc98462du, 0xd950a897u, 0x3ff431f5u,
    0xe35f7999u, 0xbc81c7ddu, 0x3f84b9d4u, 0x3ff43ffau, 0x9704c003u, 0x3c8880beu,
    0x6061892du, 0x3ff44e08u, 0x04ef80d0u, 0x3c489b7au, 0x42a7d232u, 0x3ff45c20u,
    0x82fb1f8eu, 0xbc686419u, 0xed1d0057u, 0x3ff46a41u, 0xd1648a76u, 0x3c9c944bu,
    0x668b3237u, 0x3ff4786du, 0xed445733u, 0xbc9c20f0u, 0xb5c13cd0u, 0x3ff486a2u,
    0xb69062f0u, 0x3c73c1a3u, 0xe192aed2u, 0x3ff494e1u, 0x5e499ea0u, 0xbc83b289u,
    0xf0d7d3deu, 0x3ff4a32au, 0xf3d1be56u, 0x3c99cb62u, 0xea6db7d7u, 0x3ff4b17du,
    0x7f2897f0u, 0xbc8125b8u, 0xd5362a27u, 0x3ff4bfdau, 0xafec42e2u, 0x3c7d4397u,
    0xb817c114u, 0x3ff4ce41u, 0x690abd5du, 0x3c905e29u, 0x99fddd0du, 0x3ff4dcb2u,
    0xbc6a7833u, 0x3c98ecdbu, 0x81d8abffu, 0x3ff4eb2du, 0x2e5d7a52u, 0xbc95257du,
    0x769d2ca7u, 0x3ff4f9b2u, 0xd25957e3u, 0xbc94b309u, 0x7f4531eeu, 0x3ff50841u,
    0x49b7465fu, 0x3c7a249bu, 0xa2cf6642u, 0x3ff516dau, 0x69bd93efu, 0xbc8f7685u,
    0xe83f4eefu, 0x3ff5257du, 0x43efef71u, 0xbc7c998du, 0x569d4f82u, 0x3ff5342bu,
    0x1db13cadu, 0xbc807abeu, 0xf4f6ad27u, 0x3ff542e2u, 0x192d5f7eu, 0x3c87926du,
    0xca5d920fu, 0x3ff551a4u, 0xefede59bu, 0xbc8d689cu, 0xdde910d2u, 0x3ff56070u,
    0x168eebf0u, 0xbc90fb6eu, 0x36b527dau, 0x3ff56f47u, 0x011d93adu, 0x3c99bb2cu,
    0xdbe2c4cfu, 0x3ff57e27u, 0x8a57b9c4u, 0xbc90b98cu, 0xd497c7fdu, 0x3ff58d12u,
    0x5b9a1de8u, 0x3c8295e1u, 0x27ff07ccu, 0x3ff59c08u, 0xe467e60fu, 0xbc97e2ceu,
    0xdd485429u, 0x3ff5ab07u, 0x054647adu, 0x3c96324cu, 0xfba87a03u, 0x3ff5ba11u,
    0x4c233e1au, 0xbc9b77a1u, 0x8a5946b7u, 0x3ff5c926u, 0x816986a2u, 0x3c3c4b1bu,
    0x90998b93u, 0x3ff5d845u, 0xa8b45643u, 0xbc9cd6a7u, 0x15ad2148u, 0x3ff5e76fu,
    0x3080e65eu, 0x3c9ba6f9u, 0x20dceb71u, 0x3ff5f6a3u, 0xe3cdcf92u, 0xbc89eaddu,
    0xb976dc09u, 0x3ff605e1u, 0x9b56de47u, 0xbc93e242u, 0xe6cdf6f4u, 0x3ff6152au,
    0x4ab84c27u, 0x3c9e4b3eu, 0xb03a5585u, 0x3ff6247eu, 0x7e40b497u, 0xbc9383c1u,
    0x1d1929fdu, 0x3ff633ddu, 0xbeb964e5u, 0x3c984710u, 0x34ccc320u, 0x3ff64346u,
    0x759d8933u, 0xbc8c483cu, 0xfebc8fb7u, 0x3ff652b9u, 0xc9a73e09u, 0xbc9ae3d5u,
    0x82552225u, 0x3ff66238u, 0x87591c34u, 0xbc9bb609u, 0xc70833f6u, 0x3ff671c1u,
    0x586c6134u, 0xbc8e8732u, 0xd44ca973u, 0x3ff68155u, 0x44f73e65u, 0x3c6038aeu,
    0xb19e9538u, 0x3ff690f4u, 0x9aeb445du, 0x3c8804bdu, 0x667f3bcdu, 0x3ff6a09eu,
    0x13b26456u, 0xbc9bdd34u, 0xfa75173eu, 0x3ff6b052u, 0x2c9a9d0eu, 0x3c7a38f5u,
    0x750bdabfu, 0x3ff6c012u, 0x67ff0b0du, 0xbc728956u, 0xddd47645u, 0x3ff6cfdcu,
    0xb6f17309u, 0x3c9c7aa9u, 0x3c651a2fu, 0x3ff6dfb2u, 0x683c88abu, 0xbc6bbe3au,
    0x98593ae5u, 0x3ff6ef92u, 0x9e1ac8b2u, 0xbc90b974u, 0xf9519484u, 0x3ff6ff7du,
    0x25860ef6u, 0xbc883c0fu, 0x66f42e87u, 0x3ff70f74u, 0xd45aa65fu, 0x3c59d644u,
    0xe8ec5f74u, 0x3ff71f75u, 0x86887a99u, 0xbc816e47u, 0x86ead08au, 0x3ff72f82u,
    0x2cd62c72u, 0xbc920aa0u, 0x48a58174u, 0x3ff73f9au, 0x6c65d53cu, 0xbc90a8d9u,
    0x35d7cbfdu, 0x3ff74fbdu, 0x618a6e1cu, 0x3c9047fdu, 0x564267c9u, 0x3ff75febu,
    0x57316dd3u, 0xbc902459u, 0xb1ab6e09u, 0x3ff77024u, 0x169147f8u, 0x3c9b7877u,
    0x4fde5d3fu, 0x3ff78069u, 0x0a02162du, 0x3c9866b8u, 0x38ac1cf6u, 0x3ff790b9u,
    0x62aadd3eu, 0x3c9349a8u, 0x73eb0187u, 0x3ff7a114u, 0xee04992fu, 0xbc841577u,
    0x0976cfdbu, 0x3ff7b17bu, 0x8468dc88u, 0xbc9bebb5u, 0x0130c132u, 0x3ff7c1edu,
    0xd1164dd6u, 0x3c9f124cu, 0x62ff86f0u, 0x3ff7d26au, 0xfb72b8b4u, 0x3c91bddbu,
    0x36cf4e62u, 0x3ff7e2f3u, 0xba15797eu, 0x3c705d02u, 0x8491c491u, 0x3ff7f387u,
    0xcf9311aeu, 0xbc807f11u, 0x543e1a12u, 0x3ff80427u, 0x626d972bu, 0xbc927c86u,
    0xadd106d9u, 0x3ff814d2u, 0x0d151d4du, 0x3c946437u, 0x994cce13u, 0x3ff82589u,
    0xd41532d8u, 0xbc9d4c1du, 0x1eb941f7u, 0x3ff8364cu, 0x31df2bd5u, 0x3c999b9au,
    0x4623c7adu, 0x3ff8471au, 0xa341cdfbu, 0xbc88d684u, 0x179f5b21u, 0x3ff857f4u,
    0xf8b216d0u, 0xbc5ba748u, 0x9b4492edu, 0x3ff868d9u, 0x9bd4f6bau, 0xbc9fc6f8u,
    0xd931a436u, 0x3ff879cau, 0xd2db47bdu, 0x3c85d2d7u, 0xd98a6699u, 0x3ff88ac7u,
    0xf37cb53au, 0x3c9994c2u, 0xa478580fu, 0x3ff89bd0u, 0x4475202au, 0x3c9d5395u,
    0x422aa0dbu, 0x3ff8ace5u, 0x56864b27u, 0x3c96e9f1u, 0xbad61778u, 0x3ff8be05u,
    0xfc43446eu, 0x3c9ecb5eu, 0x16b5448cu, 0x3ff8cf32u, 0x32e9e3aau, 0xbc70d55eu,
    0x5e0866d9u, 0x3ff8e06au, 0x6fc9b2e6u, 0xbc97114au, 0x99157736u, 0x3ff8f1aeu,
    0xa2e3976cu, 0x3c85cc13u, 0xd0282c8au, 0x3ff902feu, 0x85fe3fd2u, 0x3c9592cau,
    0x0b91ffc6u, 0x3ff9145bu, 0x2e582524u, 0xbc9dd679u, 0x53aa2fe2u, 0x3ff925c3u,
    0xa639db7fu, 0xbc83455fu, 0xb0cdc5e5u, 0x3ff93737u, 0x81b57ebcu, 0xbc675fc7u,
    0x2b5f98e5u, 0x3ff948b8u, 0x797d2d99u, 0xbc8dc3d6u, 0xcbc8520fu, 0x3ff95a44u,
    0x96a5f039u, 0xbc764b7cu, 0x9a7670b3u, 0x3ff96bddu, 0x7f19c896u, 0xbc5ba596u,
    0x9fde4e50u, 0x3ff97d82u, 0x7c1b85d1u, 0xbc9d185bu, 0xe47a22a2u, 0x3ff98f33u,
    0xa24c78ecu, 0x3c7cabdau, 0x70ca07bau, 0x3ff9a0f1u, 0x91cee632u, 0xbc9173bdu,
    0x4d53fe0du, 0x3ff9b2bbu, 0x4df6d518u, 0xbc9dd84eu, 0x82a3f090u, 0x3ff9c491u,
    0xb071f2beu, 0x3c7c7c46u, 0x194bb8d5u, 0x3ff9d674u, 0xa3dd8233u, 0xbc9516beu,
    0x19e32323u, 0x3ff9e863u, 0x78e64c6eu, 0x3c7824cau, 0x8d07f29eu, 0x3ff9fa5eu,
    0xaaf1faceu, 0xbc84a9ceu, 0x7b5de565u, 0x3ffa0c66u, 0x5d1cd533u, 0xbc935949u,
    0xed8eb8bbu, 0x3ffa1e7au, 0xee8be70eu, 0x3c9c6618u, 0xec4a2d33u, 0x3ffa309bu,
    0x7ddc36abu, 0x3c96305cu, 0x80460ad8u, 0x3ffa42c9u, 0x589fb120u, 0xbc9aa780u,
    0xb23e255du, 0x3ffa5503u, 0xdb8d41e1u, 0xbc9d2f6eu, 0x8af46052u, 0x3ffa674au,
    0x30670366u, 0x3c650f56u, 0x1330b358u, 0x3ffa799eu, 0xcac563c7u, 0x3c9bcb7eu,
    0x53c12e59u, 0x3ffa8bfeu, 0xb2ba15a9u, 0xbc94f867u, 0x5579fdbfu, 0x3ffa9e6bu,
    0x0ef7fd31u, 0x3c90fac9u, 0x21356ebau, 0x3ffab0e5u, 0xdae94545u, 0x3c889c31u,
    0xbfd3f37au, 0x3ffac36bu, 0xcae76cd0u, 0xbc8f9234u, 0x3a3c2774u, 0x3ffad5ffu,
    0xb6b1b8e5u, 0x3c97ef3bu, 0x995ad3adu, 0x3ffae89fu, 0x345dcc81u, 0x3c97a1cdu,
    0xe622f2ffu, 0x3ffafb4cu, 0x0f315ecdu, 0xbc94b2fcu, 0x298db666u, 0x3ffb0e07u,
    0x4c80e425u, 0xbc9bdef5u, 0x6c9a8952u, 0x3ffb20ceu, 0x4a0756ccu, 0x3c94dd02u,
    0xb84f15fbu, 0x3ffb33a2u, 0x3084d708u, 0xbc62805eu, 0x15b749b1u, 0x3ffb4684u,
    0xe9df7c90u, 0xbc7f763du, 0x8de5593au, 0x3ffb5972u, 0xbbba6de3u, 0xbc9c71dfu,
    0x29f1c52au, 0x3ffb6c6eu, 0x52883f6eu, 0x3c92a8f3u, 0xf2fb5e47u, 0x3ffb7f76u,
    0x7e54ac3bu, 0xbc75584fu, 0xf22749e4u, 0x3ffb928cu, 0x54cb65c6u, 0xbc9b7216u,
    0x30a1064au, 0x3ffba5b0u, 0x0e54292eu, 0xbc9efcd3u, 0xb79a6f1fu, 0x3ffbb8e0u,
    0xc9696205u, 0xbc3f52d1u, 0x904bc1d2u, 0x3ffbcc1eu, 0x7a2d9e84u, 0x3c823dd0u,
    0xc3f3a207u, 0x3ffbdf69u, 0x60ea5b53u, 0xbc3c2623u, 0x5bd71e09u, 0x3ffbf2c2u,
    0x3f6b9c73u, 0xbc9efdcau, 0x6141b33du, 0x3ffc0628u, 0xa1fbca34u, 0xbc8d8a5au,
    0xdd85529cu, 0x3ffc199bu, 0x895048ddu, 0x3c811065u, 0xd9fa652cu, 0x3ffc2d1cu,
    0x17c8a5d7u, 0xbc96e516u, 0x5fffd07au, 0x3ffc40abu, 0xe083c60au, 0x3c9b4537u,
    0x78fafb22u, 0x3ffc5447u, 0x2493b5afu, 0x3c912f07u, 0x2e57d14bu, 0x3ffc67f1u,
    0xff483cadu, 0x3c92884du, 0x8988c933u, 0x3ffc7ba8u, 0xbe255559u, 0xbc8e76bbu,
    0x9406e7b5u, 0x3ffc8f6du, 0x48805c44u, 0x3c71acbcu, 0x5751c4dbu, 0x3ffca340u,
    0xd10d08f5u, 0xbc87f2beu, 0xdcef9069u, 0x3ffcb720u, 0xd1e949dbu, 0x3c7503cbu,
    0x2e6d1675u, 0x3ffccb0fu, 0x86009092u, 0xbc7d220fu, 0x555dc3fau, 0x3ffcdf0bu,
    0x53829d72u, 0xbc8dd83bu, 0x5b5bab74u, 0x3ffcf315u, 0xb86dff57u, 0xbc9a08e9u,
    0x4a07897cu, 0x3ffd072du, 0x43797a9cu, 0xbc9cbc37u, 0x2b08c968u, 0x3ffd1b53u,
    0x219a36eeu, 0x3c955636u, 0x080d89f2u, 0x3ffd2f87u, 0x719d8578u, 0xbc9d487bu,
    0xeacaa1d6u, 0x3ffd43c8u, 0xbf5a1614u, 0x3c93db53u, 0xdcfba487u, 0x3ffd5818u,
    0xd75b3707u, 0x3c82ed02u, 0xe862e6d3u, 0x3ffd6c76u, 0x4a8165a0u, 0x3c5fe87au,
    0x16c98398u, 0x3ffd80e3u, 0x8beddfe8u, 0xbc911ec1u, 0x71ff6075u, 0x3ffd955du,
    0xbb9af6beu, 0x3c9a052du, 0x03db3285u, 0x3ffda9e6u, 0x696db532u, 0x3c9c2300u,
    0xd63a8315u, 0x3ffdbe7cu, 0x926b8be4u, 0xbc9b76f1u, 0xf301b460u, 0x3ffdd321u,
    0x78f018c3u, 0x3c92da57u, 0x641c0658u, 0x3ffde7d5u, 0x8e79ba8fu, 0xbc9ca552u,
    0x337b9b5fu, 0x3ffdfc97u, 0x4f184b5cu, 0xbc91a5cdu, 0x6b197d17u, 0x3ffe1167u,
    0xbd5c7f44u, 0xbc72b529u, 0x14f5a129u, 0x3ffe2646u, 0x817a1496u, 0xbc97b627u,
    0x3b16ee12u, 0x3ffe3b33u, 0x31fdc68bu, 0xbc99f4a4u, 0xe78b3ff6u, 0x3ffe502eu,
    0x80a9cc8fu, 0x3c839e89u, 0x24676d76u, 0x3ffe6539u, 0x7522b735u, 0xbc863ff8u,
    0xfbc74c83u, 0x3ffe7a51u, 0xca0c8de2u, 0x3c92d522u, 0x77cdb740u, 0x3ffe8f79u,
    0x80b054b1u, 0xbc910894u, 0xa2a490dau, 0x3ffea4afu, 0x179c2893u, 0xbc9e9c23u,
    0x867cca6eu, 0x3ffeb9f4u, 0x2293e4f2u, 0x3c94832fu, 0x2d8e67f1u, 0x3ffecf48u,
    0xb411ad8cu, 0xbc9c93f3u, 0xa2188510u, 0x3ffee4aau, 0xa487568du, 0x3c91c68du,
    0xee615a27u, 0x3ffefa1bu, 0x86a4b6b0u, 0x3c9dc7f4u, 0x1cb6412au, 0x3fff0f9cu,
    0x65181d45u, 0xbc932200u, 0x376bba97u, 0x3fff252bu, 0xbf0d8e43u, 0x3c93a1a5u,
    0x48dd7274u, 0x3fff3ac9u, 0x3ed837deu, 0xbc795a5au, 0x5b6e4540u, 0x3fff5076u,
    0x2dd8a18bu, 0x3c99d3e1u, 0x798844f8u, 0x3fff6632u, 0x3539343eu, 0x3c9fa37bu,
    0xad9cbe14u, 0x3fff7bfdu, 0xd006350au, 0xbc9dbb12u, 0x02243c89u, 0x3fff91d8u,
    0xa779f689u, 0xbc612ea8u, 0x819e90d8u, 0x3fffa7c1u, 0xf3a5931eu, 0x3c874853u,
    0x3692d514u, 0x3fffbdbau, 0x15098eb6u, 0xbc796773u, 0x2b8f71f1u, 0x3fffd3c2u,
    0x966579e7u, 0x3c62eb74u, 0x6b2a23d9u, 0x3fffe9d9u, 0x7442fde3u, 0x3c74a603u,
    0xe78a6731u, 0x3f55d87fu, 0xd704a0c0u, 0x3fac6b08u, 0x6fba4e77u, 0x3f83b2abu,
    0xff82c58fu, 0x3fcebfbdu, 0xfefa39efu, 0x3fe62e42u, 0x00000000u, 0x00000000u,
    0xfefa39efu, 0x3fe62e42u, 0xfefa39efu, 0xbfe62e42u, 0xf8000000u, 0xffffffffu,
    0xf8000000u, 0xffffffffu, 0x00000000u, 0x80000000u, 0x00000000u, 0x00000000u,
};

double isaac_intel_pow(double x, double y) {
    uint8_t S[152] __attribute__((aligned(16)));
    uint32_t fa = 0, fb = 0, eax = 0, ecx = 0, edx = 0, esi = 0;
    v2d xmm0 = {0, 0}, xmm1 = {0, 0}, xmm2 = {0, 0}, xmm3 = {0, 0}, xmm4 = {0, 0}, xmm5 = {0, 0}, xmm6 = {0, 0}, xmm7 = {0, 0};
    double st0 = 0;
    std_(S, 128, x);
    std_(S, 136, y);
    xmm0 = lowd(ldd(S, 128));
    xmm1 = lowd(ldd(S, 136));
    xmm2 = lowd(0.0);
    eax = 0x3ff0u;
    xmm2 = insw(xmm2, 3, eax);
    ecx = 0x3fb90000u;
    xmm7 = (v2d)(v4u){ecx, 0, 0, 0};
    std_(S, 16, xmm1[0]);
    xmm1 = lowd(0.0);
    edx = 0x77f0u;
    xmm1 = insw(xmm1, 3, edx);
    std_(S, 8, xmm0[0]);
    xmm3 = xmm0;
    edx = 0x2000u;
    xmm4 = (v2d)(v4u){edx, 0, 0, 0};
    xmm6 = ld16(T, 8240);
    eax = ((v8u)xmm0)[3];
    xmm0 = (v2d)((v2u)xmm0 | (v2u)xmm2);
    xmm0 = (v2d)((v2u)xmm0 << 5);
    xmm2 = lowd(ldd(T, 8256));
    xmm0 = (v2d)((v2u)xmm0 >> 34);
    edx = eax;
    edx = edx & 0x7ff0u; fa = edx; fb = 0u;
    fa = edx; fb = 0x3ff0u; edx = fa - fb;
    ecx = edx;
    edx = (uint32_t)((int32_t)edx >> 31);
    ecx = ecx + edx; fa = ecx; fb = 0u;
    ecx = ecx ^ edx; fa = ecx; fb = 0u;
    xmm0 = rcpss(xmm0, xmm0);
    xmm3 = (v2d)((v2u)xmm3 << 12);
    ecx = ecx + 0x10u; fa = ecx; fb = 0u;
    if (ecx) ecx = 31u - (uint32_t)__builtin_clz(ecx);
    xmm3 = (v2d)((v2u)xmm3 >> 12);
    st4(S, 24, esi);
    fa = eax; fb = 0x10u; eax = fa - fb;
    fa = eax; fb = 0x7fe0u;
    if (fa >= fb) goto L0;
    esi = 0x0u;
L1:;
    xmm0 = mulss(xmm0, xmm7);
    edx = 0xffffffffu;
    fa = ecx; fb = 0x4u; ecx = fa - fb;
    edx = edx << (ecx & 31u);
    xmm5 = (v2d)(v4u){edx, 0, 0, 0};
    xmm3 = (v2d)((v2u)xmm3 | (v2u)xmm1);
    fa = eax; fb = 0x3fdfu; eax = fa - fb;
    fa = eax; fb = 0x1u;
    if (fa <= fb) goto L2;
    xmm0 = (v2d)((v4u)xmm0 + (v4u)xmm4);
    xmm5 = (v2d)((v2u)xmm5 << 32);
    edx = ((v4u)xmm0)[0];
    xmm0 = (v2d)((v2u)xmm0 << 29);
    xmm5 = (v2d)((v2u)xmm5 & (v2u)xmm3);
L3:;
    xmm0 = (v2d)((v2u)xmm0 & (v2u)xmm6);
    xmm3[0] = xmm3[0] - xmm5[0];
    fa = eax; fb = 0x1u; eax = fa - fb;
    eax = (uint32_t)((int32_t)eax >> 4);
    xmm7[0] = (double)(int32_t)eax;
    xmm5 = xmm5 * xmm0;
L4:;
    xmm3[0] = xmm3[0] * xmm0[0];
    xmm1 = ld16(T, 8272);
    xmm5[0] = xmm5[0] - xmm2[0];
    xmm4 = ld16(T, 8288);
    ecx = eax;
    eax = (uint32_t)((int32_t)eax >> 31);
    ecx = ecx + eax; fa = ecx; fb = 0u;
    eax = eax ^ ecx; fa = eax; fb = 0u;
    eax = eax + 0x1u; fa = eax; fb = 0u;
    if (eax) eax = 31u - (uint32_t)__builtin_clz(eax);
    xmm5[1] = xmm3[0];
    xmm6 = ld16(T, 8304);
    xmm3[0] = xmm3[0] + xmm5[0];
    edx = edx & 0xffc000u; fa = edx; fb = 0u;
    edx = edx >> 10;
    xmm5 = xmm5 + ld16(T, -3616 + edx * 1u);
    xmm0 = ld16(T, 8320);
    xmm2 = SHUF(xmm3, 0, 1, 0, 1);
    xmm3[0] = xmm3[0] * xmm3[0];
    xmm1 = xmm1 * xmm2;
    xmm4 = xmm4 * xmm2;
    xmm5[0] = xmm5[0] + xmm7[0];
    xmm2[0] = xmm2[0] * xmm3[0];
    xmm6 = xmm6 + xmm1;
    xmm3[0] = xmm3[0] * xmm3[0];
    xmm0 = xmm0 + xmm4;
    xmm1 = lowd(ldd(S, 16));
    ecx = ld2(S, 22);
    xmm7 = SHUF(xmm5, 2, 3, 2, 3);
    xmm4 = lowd(ldd(T, 8368));
    xmm6 = xmm6 * xmm2;
    xmm3 = SHUF(xmm3, 0, 1, 0, 1);
    xmm0 = xmm0 * xmm2;
    eax = eax << 4;
    fa = eax; fb = 0x3e00u; eax = fa - fb;
    ecx = ecx & 0x7ff0u; fa = ecx; fb = 0u;
    eax = eax + ecx; fa = eax; fb = 0u;
    xmm3 = xmm3 * xmm6;
    fa = eax; fb = 0x270u;
    if (fa >= fb) goto L5;
    xmm6 = lowd(0.0);
    edx = 0x42b8u;
    xmm6 = insw(xmm6, 3, edx);
    xmm2 = xmm1;
    xmm4 = (v2d)((v2u)xmm4 & (v2u)xmm1);
    xmm1[0] = xmm1[0] - xmm4[0];
    xmm4[0] = xmm4[0] * xmm5[0];
    xmm0[0] = xmm0[0] + xmm7[0];
    xmm1[0] = xmm1[0] * xmm5[0];
    xmm7 = xmm6;
    xmm6[0] = xmm6[0] + xmm4[0];
    xmm3 = xmm3 + xmm0;
    edx = ((v4u)xmm6)[0];
    xmm6[0] = xmm6[0] - xmm7[0];
    xmm0 = SHUF(xmm3, 2, 3, 2, 3);
    xmm4[0] = xmm4[0] - xmm6[0];
    xmm0[0] = xmm0[0] + xmm3[0];
    ecx = edx;
    edx = edx & 0xffu; fa = edx; fb = 0u;
    edx = edx + edx; fa = edx; fb = 0u;
    xmm5 = ld16(T, 8384 + edx * 8u);
    xmm4[0] = xmm4[0] + xmm1[0];
    xmm2[0] = xmm2[0] * xmm0[0];
    xmm7 = ld16(T, 12480);
    xmm3 = ld16(T, 12496);
    ecx = ecx << 12;
    ecx = ecx ^ esi; fa = ecx; fb = 0u;
    ecx = ecx & 0xfff00000u; fa = ecx; fb = 0u;
    xmm6 = (v2d)(v4u){ecx, 0, 0, 0};
    xmm2[0] = xmm2[0] + xmm4[0];
    xmm1 = lowd(ldd(T, 12512));
    xmm0 = SHUF(xmm2, 0, 1, 0, 1);
    xmm4 = SHUF(xmm2, 0, 1, 0, 1);
    xmm0 = xmm0 * xmm0;
    esi = ld4(S, 24);
    xmm7 = xmm7 * xmm4;
    xmm6 = SHUF(xmm6, 1, 0, 1, 0);
    xmm1[0] = xmm1[0] * xmm2[0];
    xmm0[0] = xmm0[0] * xmm0[0];
    xmm5 = (v2d)((v4u)xmm5 + (v4u)xmm6);
    xmm3 = xmm3 + xmm7;
    xmm1[0] = xmm1[0] * xmm5[0];
    xmm6 = SHUF(xmm5, 2, 3, 2, 3);
    xmm0 = xmm0 * xmm3;
    xmm1[0] = xmm1[0] + xmm6[0];
    xmm3 = SHUF(xmm0, 2, 3, 2, 3);
    xmm0[0] = xmm0[0] * xmm5[0];
    xmm3[0] = xmm3[0] * xmm5[0];
    xmm0[0] = xmm0[0] + xmm1[0];
    xmm0[0] = xmm0[0] + xmm3[0];
    xmm0[0] = xmm0[0] + xmm5[0];
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L6;
L7:;
    xmm0 = lowd(ldd(S, 128));
    xmm1 = lowd(ldd(S, 136));
    xmm0[0] = xmm0[0] * xmm1[0];
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L6;
L0:;
    eax = eax + 0x10u; fa = eax; fb = 0u;
    edx = 0x7ff0u;
    edx = edx & eax; fa = edx; fb = 0u;
    fa = edx; fb = 0x7ff0u;
    if (fa == fb) goto L8;
    fa = eax & 0x8000u; fb = 0u;
    if (fa != fb) goto L9;
L10:;
    ecx = ld4(S, 16);
    edx = 0u; fa = fb = 0u;
    fa = ecx & ecx; fb = 0u;
    ecx = 0x1u;
    if (fa != fb) edx = ecx;
    edx = edx | ld4(S, 20); fa = edx; fb = 0u;
    fa = edx; fb = 0x3ff00000u;
    if (fa == fb) goto L7;
    xmm0 = lowd(ldd(S, 8));
    xmm3 = lowd(ldd(S, 8));
    edx = ((v4u)xmm3)[0];
    xmm3 = (v2d)((v2u)xmm3 >> 32);
    ecx = ((v4u)xmm3)[0];
    edx = edx | ecx; fa = edx; fb = 0u;
    fa = edx; fb = 0x0u;
    if (fa == fb) goto L11;
    xmm3 = lowd(0.0);
    eax = 0x47f0u;
    xmm3 = insw(xmm3, 3, eax);
    xmm0[0] = xmm0[0] * xmm3[0];
    xmm2 = lowd(0.0);
    eax = 0x3ff0u;
    xmm2 = insw(xmm2, 3, eax);
    xmm3 = xmm0;
    eax = ((v8u)xmm0)[3];
    xmm0 = (v2d)((v2u)xmm0 | (v2u)xmm2);
    ecx = 0x47f0u;
    xmm0 = (v2d)((v2u)xmm0 << 5);
    xmm2 = lowd(ldd(T, 8256));
    xmm0 = (v2d)((v2u)xmm0 >> 34);
    xmm0 = rcpss(xmm0, xmm0);
    xmm3 = (v2d)((v2u)xmm3 << 12);
    xmm6 = ld16(T, 8240);
    xmm3 = (v2d)((v2u)xmm3 >> 12);
    xmm0 = mulss(xmm0, xmm7);
    edx = 0xfffffc00u;
    xmm5 = (v2d)(v4u){edx, 0, 0, 0};
    xmm3 = (v2d)((v2u)xmm3 | (v2u)xmm1);
    xmm0 = (v2d)((v4u)xmm0 + (v4u)xmm4);
    xmm5 = (v2d)((v2u)xmm5 << 32);
    edx = ((v4u)xmm0)[0];
    xmm0 = (v2d)((v2u)xmm0 << 29);
    xmm5 = (v2d)((v2u)xmm5 & (v2u)xmm3);
    esi = 0x0u;
    xmm0 = (v2d)((v2u)xmm0 & (v2u)xmm6);
    xmm3[0] = xmm3[0] - xmm5[0];
    eax = eax & 0x7ff0u; fa = eax; fb = 0u;
    fa = eax; fb = 0x47f0u; eax = fa - fb;
    eax = (uint32_t)((int32_t)eax >> 4);
    xmm7[0] = (double)(int32_t)eax;
    xmm5 = xmm5 * xmm0;
    goto L4;
L12:;
    ecx = ld4(S, 16);
    edx = 0u; fa = fb = 0u;
    fa = ecx & ecx; fb = 0u;
    ecx = 0x1u;
    if (fa != fb) edx = ecx;
    edx = edx | ld4(S, 20); fa = edx; fb = 0u;
    fa = edx; fb = 0x3ff00000u;
    if (fa == fb) goto L7;
    xmm0 = lowd(ldd(S, 8));
    xmm3 = lowd(ldd(S, 8));
    edx = ((v4u)xmm3)[0];
    xmm3 = (v2d)((v2u)xmm3 >> 32);
    ecx = ((v4u)xmm3)[0];
    edx = edx | ecx; fa = edx; fb = 0u;
    fa = edx; fb = 0x0u;
    if (fa == fb) goto L11;
    xmm3 = lowd(0.0);
    eax = 0x47f0u;
    xmm3 = insw(xmm3, 3, eax);
    xmm0[0] = xmm0[0] * xmm3[0];
    xmm2 = lowd(0.0);
    eax = 0x3ff0u;
    xmm2 = insw(xmm2, 3, eax);
    xmm3 = xmm0;
    eax = ((v8u)xmm0)[3];
    xmm0 = (v2d)((v2u)xmm0 | (v2u)xmm2);
    ecx = 0x47f0u;
    xmm0 = (v2d)((v2u)xmm0 << 5);
    xmm2 = lowd(ldd(T, 8256));
    xmm0 = (v2d)((v2u)xmm0 >> 34);
    xmm0 = rcpss(xmm0, xmm0);
    xmm3 = (v2d)((v2u)xmm3 << 12);
    xmm6 = ld16(T, 8240);
    xmm3 = (v2d)((v2u)xmm3 >> 12);
    xmm0 = mulss(xmm0, xmm7);
    edx = 0xfffffc00u;
    xmm5 = (v2d)(v4u){edx, 0, 0, 0};
    xmm3 = (v2d)((v2u)xmm3 | (v2u)xmm1);
    xmm0 = (v2d)((v4u)xmm0 + (v4u)xmm4);
    xmm5 = (v2d)((v2u)xmm5 << 32);
    edx = ((v4u)xmm0)[0];
    xmm0 = (v2d)((v2u)xmm0 << 29);
    xmm5 = (v2d)((v2u)xmm5 & (v2u)xmm3);
    esi = 0x80000000u;
    xmm0 = (v2d)((v2u)xmm0 & (v2u)xmm6);
    xmm3[0] = xmm3[0] - xmm5[0];
    eax = eax & 0x7ff0u; fa = eax; fb = 0u;
    fa = eax; fb = 0x47f0u; eax = fa - fb;
    eax = (uint32_t)((int32_t)eax >> 4);
    xmm7[0] = (double)(int32_t)eax;
    xmm5 = xmm5 * xmm0;
    goto L4;
L5:;
    fa = eax; fb = 0x0u;
    if ((int32_t)fa < (int32_t)fb) goto L13;
    fa = eax; fb = 0x2e0u;
    if (fa >= fb) goto L14;
L15:;
    xmm0[0] = xmm0[0] + xmm7[0];
    xmm2 = lowd(ldd(T, 12544));
    xmm3 = xmm3 + xmm0;
    xmm6 = lowd(0.0);
    eax = 0x42b8u;
    xmm6 = insw(xmm6, 3, eax);
    xmm0 = SHUF(xmm3, 2, 3, 2, 3);
    xmm0[0] = xmm0[0] + xmm3[0];
    xmm3 = xmm5;
    xmm5[0] = xmm5[0] + xmm0[0];
    xmm4 = xmm2;
    xmm3[0] = xmm3[0] - xmm5[0];
    xmm7 = xmm5;
    xmm5 = (v2d)((v2u)xmm5 & (v2u)xmm2);
    xmm2 = xmm1;
    xmm4 = (v2d)((v2u)xmm4 & (v2u)xmm1);
    xmm7[0] = xmm7[0] - xmm5[0];
    xmm0[0] = xmm0[0] + xmm3[0];
    xmm1[0] = xmm1[0] - xmm4[0];
    xmm4[0] = xmm4[0] * xmm5[0];
    xmm0[0] = xmm0[0] + xmm7[0];
    xmm2[0] = xmm2[0] * xmm0[0];
    xmm7 = xmm6;
    xmm1[0] = xmm1[0] * xmm5[0];
    xmm6[0] = xmm6[0] + xmm4[0];
    eax = ((v4u)xmm6)[0];
    xmm6[0] = xmm6[0] - xmm7[0];
    xmm2[0] = xmm2[0] + xmm1[0];
    xmm7 = ld16(T, 12480);
    xmm3 = ld16(T, 12496);
    xmm4[0] = xmm4[0] - xmm6[0];
    edx = ((v8u)xmm6)[3];
    ecx = eax;
    eax = eax & 0xffu; fa = eax; fb = 0u;
    eax = eax + eax; fa = eax; fb = 0u;
    xmm5 = ld16(T, 8384 + eax * 8u);
    xmm2[0] = xmm2[0] + xmm4[0];
    ecx = (uint32_t)((int32_t)ecx >> 8);
    eax = ecx;
    ecx = (uint32_t)((int32_t)ecx >> 1);
    fa = eax; fb = ecx; eax = fa - fb;
    ecx = ecx << 20;
    ecx = ecx ^ esi; fa = ecx; fb = 0u;
    xmm6 = (v2d)(v4u){ecx, 0, 0, 0};
    xmm1 = lowd(ldd(T, 12512));
    edx = edx & 0x7fffu; fa = edx; fb = 0u;
    fa = edx; fb = 0x4091u;
    if (fa > fb) goto L14;
    xmm0 = SHUF(xmm2, 0, 1, 0, 1);
    xmm4 = SHUF(xmm2, 0, 1, 0, 1);
    xmm0 = xmm0 * xmm0;
    xmm7 = xmm7 * xmm4;
    xmm6 = SHUF(xmm6, 1, 0, 1, 0);
    xmm1[0] = xmm1[0] * xmm2[0];
    xmm0[0] = xmm0[0] * xmm0[0];
    xmm5 = (v2d)((v4u)xmm5 + (v4u)xmm6);
    xmm3 = xmm3 + xmm7;
    xmm1[0] = xmm1[0] * xmm5[0];
    xmm6 = SHUF(xmm5, 2, 3, 2, 3);
    xmm0 = xmm0 * xmm3;
    xmm1[0] = xmm1[0] + xmm6[0];
    xmm3 = SHUF(xmm0, 2, 3, 2, 3);
    xmm0[0] = xmm0[0] * xmm5[0];
    xmm3[0] = xmm3[0] * xmm5[0];
    eax = eax << 4;
    xmm4 = lowd(0.0);
    eax = eax + 0x3ff0u; fa = eax; fb = 0u;
    xmm4 = insw(xmm4, 3, eax);
    xmm0[0] = xmm0[0] + xmm1[0];
    esi = ld4(S, 24);
    xmm0[0] = xmm0[0] + xmm3[0];
    xmm1 = xmm0;
    xmm0[0] = xmm0[0] + xmm5[0];
    xmm0[0] = xmm0[0] * xmm4[0];
    eax = ((v8u)xmm0)[3];
    eax = eax & 0x7ff0u; fa = eax; fb = 0u;
    if (fa == fb) goto L16;
    fa = eax; fb = 0x7ff0u;
    if (fa == fb) goto L17;
L18:;
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L6;
L8:;
    xmm1 = lowd(ldd(S, 16));
    xmm0 = lowd(ldd(S, 8));
    xmm2 = xmm0;
    eax = ((v4u)xmm2)[0];
    xmm2 = (v2d)((v2u)xmm2 >> 20);
    edx = ((v4u)xmm2)[0];
    eax = eax | edx; fa = eax; fb = 0u;
    if (fa == fb) goto L19;
    xmm0[0] = xmm0[0] + xmm0[0];
    eax = ((v4u)xmm1)[0];
    xmm1 = (v2d)((v2u)xmm1 >> 32);
    edx = ((v4u)xmm1)[0];
    ecx = edx;
    edx = edx + edx; fa = edx; fb = 0u;
    eax = eax | edx; fa = eax; fb = 0u;
    if (fa == fb) goto L20;
    goto L18;
L20:;
    xmm0 = lowd(0.0);
    eax = 0x3ff0u;
    xmm0 = insw(xmm0, 3, eax);
    edx = 0x1du;
    goto L21;
L22:;
    xmm0 = lowd(ldd(S, 16));
    xmm0 = xmm0 + xmm0;
    goto L18;
L19:;
    eax = ((v4u)xmm1)[0];
    xmm2 = xmm1;
    xmm1 = (v2d)((v2u)xmm1 >> 32);
    edx = ((v4u)xmm1)[0];
    ecx = edx;
    edx = edx + edx; fa = edx; fb = 0u;
    eax = eax | edx; fa = eax; fb = 0u;
    if (fa == fb) goto L23;
    eax = ((v8u)xmm2)[3];
    eax = eax & 0x7ff0u; fa = eax; fb = 0u;
    fa = eax; fb = 0x7ff0u;
    if (fa != fb) goto L24;
    eax = ((v4u)xmm2)[0];
    xmm2 = (v2d)((v2u)xmm2 >> 20);
    edx = ((v4u)xmm2)[0];
    eax = eax | edx; fa = eax; fb = 0u;
    if (fa != fb) goto L22;
L24:;
    eax = ((v8u)xmm0)[3];
    fa = eax & 0x8000u; fb = 0u;
    if (fa != fb) goto L25;
    fa = ecx & 0x80000000u; fb = 0u;
    if (fa != fb) goto L26;
    goto L18;
L27:;
    xmm1 = lowd(ldd(S, 16));
    eax = ((v4u)xmm1)[0];
    fa = eax & 0x1u; fb = 0u;
    if (fa != fb) goto L28;
    fa = eax & 0x2u; fb = 0u;
    if (fa != fb) goto L29;
    goto L28;
L25:;
    ecx = ecx >> 20;
    ecx = ecx & 0x7ffu; fa = ecx; fb = 0u;
    fa = ecx; fb = 0x433u;
    if (fa > fb) goto L28;
    if (fa == fb) goto L30;
    fa = ecx; fb = 0x432u;
    if (fa > fb) goto L27;
    fa = ecx; fb = 0x3ffu;
    if (fa < fb) goto L28;
    xmm1 = lowd(ldd(S, 16));
    eax = 0x4338u;
    xmm3 = lowd(0.0);
    xmm3 = insw(xmm3, 3, eax);
    xmm4 = xmm3;
    xmm3[0] = xmm3[0] + xmm1[0];
    xmm4[0] = xmm4[0] - xmm3[0];
    xmm1[0] = xmm1[0] + xmm4[0];
    eax = ((v8u)xmm1)[3];
    eax = eax & 0x7ff0u; fa = eax; fb = 0u;
    if (fa != fb) goto L28;
    eax = ((v4u)xmm3)[0];
    eax = eax & 0x1u; fa = eax; fb = 0u;
    if (fa == fb) goto L28;
L29:;
    xmm1 = lowd(ldd(S, 16));
    eax = ((v8u)xmm1)[3];
    eax = eax & 0x8000u; fa = eax; fb = 0u;
    if (fa == fb) goto L18;
    xmm0 = lowd(0.0);
    eax = 0x8000u;
    xmm0 = insw(xmm0, 3, eax);
    goto L18;
L28:;
    xmm1 = lowd(ldd(S, 16));
    eax = ((v8u)xmm1)[3];
    eax = eax & 0x8000u; fa = eax; fb = 0u;
    if (fa != fb) goto L26;
L31:;
    xmm0 = lowd(0.0);
    eax = 0x7ff0u;
    xmm0 = insw(xmm0, 3, eax);
    goto L18;
L30:;
    xmm1 = lowd(ldd(S, 16));
    eax = ((v4u)xmm1)[0];
    eax = eax & 0x1u; fa = eax; fb = 0u;
    if (fa == fb) goto L28;
    goto L29;
L32:;
    eax = ((v4u)xmm1)[0];
    xmm1 = (v2d)((v2u)xmm1 >> 20);
    edx = ((v4u)xmm1)[0];
    eax = eax | edx; fa = eax; fb = 0u;
    if (fa == fb) goto L33;
    xmm0 = lowd(ldd(S, 16));
    xmm0[0] = xmm0[0] + xmm0[0];
    goto L18;
L33:;
    xmm0 = lowd(ldd(S, 8));
    eax = ((v8u)xmm0)[3];
    fa = eax; fb = 0xbff0u;
    if (fa != fb) goto L34;
    ecx = ((v4u)xmm0)[0];
    xmm0 = (v2d)((v2u)xmm0 >> 20);
    edx = ((v4u)xmm0)[0];
    ecx = ecx | edx; fa = ecx; fb = 0u;
    if (fa != fb) goto L34;
    xmm0 = lowd(0.0);
    eax = 0x3ff0u;
    xmm0 = insw(xmm0, 3, eax);
    goto L18;
L34:;
    xmm1 = lowd(ldd(S, 16));
    eax = eax & 0x7ff0u; fa = eax; fb = 0u;
    fa = eax; fb = 0x3ff0u; eax = fa - fb;
    edx = ((v8u)xmm1)[3];
    xmm0 = lowd(0.0);
    eax = eax ^ edx; fa = eax; fb = 0u;
    eax = eax & 0x8000u; fa = eax; fb = 0u;
    if (fa != fb) goto L18;
    ecx = 0x7ff0u;
    xmm0 = insw(xmm0, 3, ecx);
    goto L18;
L35:;
    eax = ((v4u)xmm1)[0];
    fa = edx; fb = 0x4320u;
    if (fa > fb) goto L36;
    fa = eax & 0x1u; fb = 0u;
    if (fa != fb) goto L37;
    fa = eax & 0x2u; fb = 0u;
    if (fa == fb) goto L38;
    goto L39;
L36:;
    fa = eax & 0x1u; fb = 0u;
    if (fa == fb) goto L38;
    goto L39;
L9:;
    xmm2 = lowd(ldd(S, 8));
    eax = ((v4u)xmm2)[0];
    xmm2 = (v2d)((v2u)xmm2 >> 31);
    ecx = ((v4u)xmm2)[0];
    eax = eax | ecx; fa = eax; fb = 0u;
    if (fa == fb) goto L11;
    xmm1 = lowd(ldd(S, 16));
    edx = ((v8u)xmm1)[3];
    eax = ((v4u)xmm1)[0];
    xmm2 = xmm1;
    xmm2 = (v2d)((v2u)xmm2 >> 32);
    ecx = ((v4u)xmm2)[0];
    ecx = ecx + ecx; fa = ecx; fb = 0u;
    ecx = ecx | eax; fa = ecx; fb = 0u;
    if (fa == fb) goto L40;
    edx = edx & 0x7ff0u; fa = edx; fb = 0u;
    fa = edx; fb = 0x7ff0u;
    if (fa == fb) goto L32;
    fa = edx; fb = 0x4330u;
    if (fa > fb) goto L38;
    fa = edx; fb = 0x4320u;
    if (fa >= fb) goto L35;
    fa = edx; fb = 0x3ff0u;
    if (fa < fb) goto L37;
    eax = 0x4338u;
    xmm2 = lowd(0.0);
    xmm2 = insw(xmm2, 3, eax);
    xmm4 = xmm2;
    xmm2[0] = xmm2[0] + xmm1[0];
    xmm4[0] = xmm4[0] - xmm2[0];
    xmm1[0] = xmm1[0] + xmm4[0];
    eax = ((v8u)xmm1)[3];
    eax = eax & 0x7fffu; fa = eax; fb = 0u;
    if (fa != fb) goto L37;
    eax = ((v4u)xmm2)[0];
    eax = eax & 0x1u; fa = eax; fb = 0u;
    if (fa == fb) goto L38;
L39:;
    xmm1 = lowd(0.0);
    edx = 0x77f0u;
    xmm1 = insw(xmm1, 3, edx);
    xmm2 = lowd(ldd(T, 8256));
    xmm4 = lowd(ldd(S, 8));
    eax = ((v8u)xmm4)[3];
    edx = 0x2000u;
    xmm4 = (v2d)(v4u){edx, 0, 0, 0};
    eax = eax & 0x7fffu; fa = eax; fb = 0u;
    fa = eax; fb = 0x10u; eax = fa - fb;
    if ((int32_t)fa < (int32_t)fb) goto L12;
    edx = eax;
    edx = edx & 0x7ff0u; fa = edx; fb = 0u;
    fa = edx; fb = 0x3ff0u; edx = fa - fb;
    ecx = edx;
    edx = (uint32_t)((int32_t)edx >> 31);
    ecx = ecx + edx; fa = ecx; fb = 0u;
    ecx = ecx ^ edx; fa = ecx; fb = 0u;
    ecx = ecx + 0x10u; fa = ecx; fb = 0u;
    if (ecx) ecx = 31u - (uint32_t)__builtin_clz(ecx);
    esi = 0x80000000u;
    goto L1;
L37:;
    xmm1 = lowd(0.0);
    eax = 0x7ff0u;
    xmm1 = insw(xmm1, 3, eax);
    xmm0 = lowd(0.0);
    xmm0[0] = xmm0[0] * xmm1[0];
    edx = 0x1cu;
    goto L21;
L38:;
    xmm1 = lowd(0.0);
    edx = 0x77f0u;
    xmm1 = insw(xmm1, 3, edx);
    xmm2 = lowd(ldd(T, 8256));
    xmm4 = lowd(ldd(S, 8));
    eax = ((v8u)xmm4)[3];
    edx = 0x2000u;
    xmm4 = (v2d)(v4u){edx, 0, 0, 0};
    eax = eax & 0x7fffu; fa = eax; fb = 0u;
    fa = eax; fb = 0x10u; eax = fa - fb;
    if ((int32_t)fa < (int32_t)fb) goto L10;
    edx = eax;
    edx = edx & 0x7ff0u; fa = edx; fb = 0u;
    fa = edx; fb = 0x3ff0u; edx = fa - fb;
    ecx = edx;
    edx = (uint32_t)((int32_t)edx >> 31);
    ecx = ecx + edx; fa = ecx; fb = 0u;
    ecx = ecx ^ edx; fa = ecx; fb = 0u;
    ecx = ecx + 0x10u; fa = ecx; fb = 0u;
    if (ecx) ecx = 31u - (uint32_t)__builtin_clz(ecx);
    esi = 0x0u;
    goto L1;
L23:;
    xmm0 = lowd(0.0);
    eax = 0x3ff0u;
    xmm0 = insw(xmm0, 3, eax);
    goto L18;
L26:;
    xmm0 = lowd(0.0);
    goto L18;
L13:;
    eax = eax + 0x180u; fa = eax; fb = 0u;
    fa = eax; fb = 0x0u;
    if ((int32_t)fa < (int32_t)fb) goto L41;
    xmm5[0] = xmm5[0] * xmm1[0];
    xmm0[0] = xmm0[0] + xmm7[0];
    esi = esi >> 31;
    xmm3 = xmm3 + xmm0;
    xmm0 = SHUF(xmm3, 2, 3, 2, 3);
    xmm3[0] = xmm3[0] + xmm0[0];
    xmm4 = lowd(ldd(T, 12528 + esi * 8u));
    xmm1[0] = xmm1[0] * xmm3[0];
    xmm0 = lowd(0.0);
    eax = 0x3ff0u;
    esi = esi << 15;
    eax = eax | esi; fa = eax; fb = 0u;
    xmm0 = insw(xmm0, 3, eax);
    xmm5[0] = xmm5[0] + xmm1[0];
    esi = ld4(S, 24);
    xmm5[0] = xmm5[0] * xmm4[0];
    xmm0[0] = xmm0[0] + xmm5[0];
    goto L18;
L41:;
    esi = ld4(S, 24);
    xmm0 = lowd(0.0);
    eax = 0x3ff0u;
    xmm0 = insw(xmm0, 3, eax);
    goto L18;
L40:;
    xmm0 = lowd(0.0);
    eax = 0x3ff0u;
    xmm0 = insw(xmm0, 3, eax);
    goto L18;
L42:;
    xmm0 = lowd(0.0);
    eax = 0x3ff0u;
    xmm0 = insw(xmm0, 3, eax);
    edx = 0x1au;
    goto L21;
L11:;
    xmm1 = lowd(ldd(S, 16));
    xmm2 = xmm1;
    eax = ((v8u)xmm1)[3];
    eax = eax & 0x7ff0u; fa = eax; fb = 0u;
    fa = eax; fb = 0x7ff0u;
    if (fa != fb) goto L43;
    eax = ((v4u)xmm2)[0];
    xmm2 = (v2d)((v2u)xmm2 >> 20);
    edx = ((v4u)xmm2)[0];
    eax = eax | edx; fa = eax; fb = 0u;
    if (fa != fb) goto L22;
L43:;
    eax = ((v4u)xmm1)[0];
    xmm1 = (v2d)((v2u)xmm1 >> 32);
    edx = ((v4u)xmm1)[0];
    ecx = edx;
    edx = edx + edx; fa = edx; fb = 0u;
    eax = eax | edx; fa = eax; fb = 0u;
    if (fa == fb) goto L42;
    edx = edx >> 21;
    fa = edx; fb = 0x433u;
    if (fa > fb) goto L44;
    if (fa == fb) goto L45;
    fa = edx; fb = 0x3ffu;
    if (fa < fb) goto L44;
    xmm1 = lowd(ldd(S, 16));
    eax = 0x4338u;
    xmm3 = lowd(0.0);
    xmm3 = insw(xmm3, 3, eax);
    xmm4 = xmm3;
    xmm3[0] = xmm3[0] + xmm1[0];
    xmm4[0] = xmm4[0] - xmm3[0];
    xmm1[0] = xmm1[0] + xmm4[0];
    eax = ((v8u)xmm1)[3];
    eax = eax & 0x7ff0u; fa = eax; fb = 0u;
    if (fa != fb) goto L44;
    eax = ((v4u)xmm3)[0];
    eax = eax & 0x1u; fa = eax; fb = 0u;
    if (fa == fb) goto L44;
L46:;
    xmm0 = lowd(ldd(S, 8));
    fa = ecx & 0x80000000u; fb = 0u;
    if (fa != fb) goto L47;
    goto L18;
L45:;
    xmm1 = lowd(ldd(S, 16));
    eax = ((v4u)xmm1)[0];
    fa = eax & 0x1u; fb = 0u;
    if (fa != fb) goto L46;
L44:;
    fa = ecx & 0x80000000u; fb = 0u;
    if (fa == fb) goto L26;
    xmm0 = lowd(0.0);
L47:;
    eax = 0x3ff0u;
    xmm1 = lowd(0.0);
    xmm1 = insw(xmm1, 3, eax);
    xmm1[0] = xmm1[0] / xmm0[0];
    xmm0 = xmm1;
    edx = 0x1bu;
    goto L21;
L14:;
    xmm2 = lowd(ldd(S, 8));
    xmm6 = lowd(ldd(S, 16));
    eax = ((v8u)xmm2)[3];
    edx = ((v8u)xmm6)[3];
    ecx = 0x7ff0u;
    ecx = ecx & edx; fa = ecx; fb = 0u;
    fa = ecx; fb = 0x7ff0u;
    if (fa == fb) goto L48;
    eax = eax & 0x7ff0u; fa = eax; fb = 0u;
    fa = eax; fb = 0x3ff0u; eax = fa - fb;
    edx = edx ^ eax; fa = edx; fb = 0u;
    fa = edx & 0x8000u; fb = 0u;
    if (fa != fb) goto L49;
L50:;
    eax = 0x7fe0u;
    xmm0 = insw(xmm0, 3, eax);
    esi = esi >> 16;
    eax = eax | esi; fa = eax; fb = 0u;
    xmm1 = insw(xmm1, 3, eax);
    esi = ld4(S, 24);
    xmm0[0] = xmm0[0] * xmm1[0];
L17:;
    edx = 0x18u;
L21:;
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L6;
L49:;
    eax = 0x10u;
    xmm0 = insw(xmm0, 3, eax);
    xmm0[0] = xmm0[0] * xmm0[0];
    fa = esi & 0x80000000u; fb = 0u;
    if (fa == fb) goto L51;
    xmm2 = lowd(ldd(T, 12560));
    xmm0 = (v2d)((v2u)xmm0 ^ (v2u)xmm2);
L51:;
    esi = ld4(S, 24);
    edx = 0x19u;
    goto L21;
L16:;
    ecx = ((v8u)xmm5)[3];
    edx = ((v8u)xmm4)[3];
    eax = 0xffffffffu;
    ecx = ecx & 0x7ff0u; fa = ecx; fb = 0u;
    fa = ecx; fb = 0x3ff0u; ecx = fa - fb;
    edx = edx & 0x7ff0u; fa = edx; fb = 0u;
    edx = edx + ecx; fa = edx; fb = 0u;
    ecx = 0xffffffe1u;
    edx = (uint32_t)((int32_t)edx >> 4);
    fa = ecx; fb = edx; ecx = fa - fb;
    if ((int32_t)fa <= (int32_t)fb) goto L52;
    fa = ecx; fb = 0x14u;
    if (fa > fb) goto L53;
    eax = eax << (ecx & 31u);
L52:;
    xmm0 = (v2d)(v4u){eax, 0, 0, 0};
    xmm0 = (v2d)((v2u)xmm0 << 32);
    xmm0 = (v2d)((v2u)xmm0 & (v2u)xmm5);
    xmm5[0] = xmm5[0] - xmm0[0];
    xmm5[0] = xmm5[0] + xmm1[0];
    xmm0[0] = xmm0[0] * xmm4[0];
    xmm5[0] = xmm5[0] * xmm4[0];
    xmm0[0] = xmm0[0] + xmm5[0];
L53:;
    edx = 0x19u;
    goto L21;
L2:;
    ecx = ld2(S, 22);
    edx = 0x80000000u;
    xmm1 = (v2d)(v4u){edx, 0, 0, 0};
    xmm7 = lowd(0.0);
    xmm0 = (v2d)((v4u)xmm0 + (v4u)xmm4);
    xmm5 = (v2d)((v2u)xmm5 << 32);
    edx = ((v4u)xmm0)[0];
    xmm0 = (v2d)((v2u)xmm0 << 29);
    xmm1 = (v2d)((v2u)xmm1 + (v2u)xmm3);
    xmm5 = (v2d)((v2u)xmm5 & (v2u)xmm1);
    ecx = ecx & 0x7ff0u; fa = ecx; fb = 0u;
    fa = ecx; fb = 0x40b0u;
    if (fa < fb) goto L3;
    xmm0 = (v2d)((v2u)xmm0 & (v2u)xmm6);
    xmm3[0] = xmm3[0] - xmm5[0];
    eax = eax + 0x3fdfu; fa = eax; fb = 0u;
    eax = eax >> 4;
    fa = eax; fb = 0x3feu; eax = fa - fb;
    xmm7[0] = (double)(int32_t)eax;
    xmm5 = xmm5 * xmm0;
    xmm4 = lowd(ldd(T, 0));
    xmm3[0] = xmm3[0] * xmm0[0];
    xmm6 = lowd(ldd(T, 0));
    xmm5[0] = xmm5[0] - xmm2[0];
    xmm1 = lowd(ldd(T, 8));
    xmm2 = SHUF(xmm3, 0, 1, 0, 1);
    xmm5[1] = xmm3[0];
    xmm3[0] = xmm3[0] + xmm5[0];
    xmm0 = lowd(ldd(T, 8));
    edx = edx & 0xffc000u; fa = edx; fb = 0u;
    edx = edx >> 10;
    xmm7 = xmm7 + ld16(T, -3616 + edx * 1u);
    xmm4[0] = xmm4[0] * xmm5[0];
    xmm0[0] = xmm0[0] * xmm5[0];
    xmm6[0] = xmm6[0] * xmm2[0];
    xmm1[0] = xmm1[0] * xmm2[0];
    xmm2 = xmm5;
    xmm4[0] = xmm4[0] * xmm5[0];
    xmm5[0] = xmm5[0] + xmm0[0];
    xmm0 = xmm7;
    xmm2[0] = xmm2[0] + xmm3[0];
    xmm7[0] = xmm7[0] + xmm5[0];
    xmm6[0] = xmm6[0] * xmm2[0];
    xmm0[0] = xmm0[0] - xmm7[0];
    xmm2 = xmm7;
    xmm7[0] = xmm7[0] + xmm4[0];
    xmm0[0] = xmm0[0] + xmm5[0];
    xmm2[0] = xmm2[0] - xmm7[0];
    xmm4[0] = xmm4[0] + xmm2[0];
    xmm2 = SHUF(xmm5, 2, 3, 2, 3);
    xmm5 = xmm7;
    xmm7[0] = xmm7[0] + xmm2[0];
    xmm4[0] = xmm4[0] + xmm0[0];
    xmm0 = ld16(T, 8272);
    xmm5[0] = xmm5[0] - xmm7[0];
    xmm6[0] = xmm6[0] + xmm4[0];
    xmm4 = xmm7;
    xmm5[0] = xmm5[0] + xmm2[0];
    xmm7[0] = xmm7[0] + xmm1[0];
    xmm2 = ld16(T, 8336);
    xmm4[0] = xmm4[0] - xmm7[0];
    xmm6[0] = xmm6[0] + xmm5[0];
    xmm4[0] = xmm4[0] + xmm1[0];
    xmm5 = SHUF(xmm7, 2, 3, 2, 3);
    xmm1 = xmm7;
    xmm7[0] = xmm7[0] + xmm5[0];
    xmm1[0] = xmm1[0] - xmm7[0];
    xmm1[0] = xmm1[0] + xmm5[0];
    xmm5 = ld16(T, 8352);
    xmm3 = SHUF(xmm3, 0, 1, 0, 1);
    xmm6[0] = xmm6[0] + xmm4[0];
    xmm6[0] = xmm6[0] + xmm1[0];
    xmm1 = ld16(T, 8304);
    xmm0 = xmm0 * xmm3;
    xmm2 = xmm2 * xmm3;
    xmm4 = SHUF(xmm3, 0, 1, 0, 1);
    xmm3 = xmm3 * xmm3;
    xmm0 = xmm0 + xmm1;
    xmm5 = xmm5 + xmm2;
    xmm4[0] = xmm4[0] * xmm3[0];
    xmm2 = lowd(ldd(T, 16));
    xmm3 = xmm3 * xmm3;
    xmm1 = lowd(ldd(S, 16));
    ecx = ld2(S, 22);
    xmm0 = xmm0 * xmm4;
    eax = ((v8u)xmm7)[3];
    xmm5 = xmm5 * xmm4;
    xmm0 = xmm0 * xmm3;
    xmm4 = lowd(ldd(T, 8376));
    xmm2 = (v2d)((v2u)xmm2 & (v2u)xmm7);
    xmm5[0] = xmm5[0] + xmm6[0];
    xmm7[0] = xmm7[0] - xmm2[0];
    xmm5 = xmm5 + xmm0;
    eax = eax & 0x7ff0u; fa = eax; fb = 0u;
    fa = eax; fb = 0x3ff0u; eax = fa - fb;
    ecx = ecx & 0x7ff0u; fa = ecx; fb = 0u;
    fa = ecx; fb = 0x7ff0u;
    if (fa == fb) goto L48;
    ecx = ecx + eax; fa = ecx; fb = 0u;
    fa = ecx; fb = 0x40c0u;
    if (fa >= fb) goto L54;
    xmm0 = SHUF(xmm5, 2, 3, 2, 3);
    xmm4 = (v2d)((v2u)xmm4 & (v2u)xmm1);
    xmm3 = xmm1;
    xmm5[0] = xmm5[0] + xmm0[0];
    xmm1[0] = xmm1[0] - xmm4[0];
    xmm6 = lowd(0.0);
    edx = 0x42b8u;
    xmm6 = insw(xmm6, 3, edx);
    xmm7[0] = xmm7[0] + xmm5[0];
    xmm4[0] = xmm4[0] * xmm2[0];
    xmm1[0] = xmm1[0] * xmm2[0];
    xmm5 = xmm6;
    xmm3[0] = xmm3[0] * xmm7[0];
    xmm6[0] = xmm6[0] + xmm4[0];
    xmm1[0] = xmm1[0] + xmm3[0];
    xmm7 = ld16(T, 12480);
    edx = ((v4u)xmm6)[0];
    xmm6[0] = xmm6[0] - xmm5[0];
    xmm3 = ld16(T, 12496);
    xmm2 = lowd(ldd(T, 12512));
    xmm4[0] = xmm4[0] - xmm6[0];
    ecx = edx;
    edx = edx & 0xffu; fa = edx; fb = 0u;
    edx = edx + edx; fa = edx; fb = 0u;
    xmm5 = ld16(T, 8384 + edx * 8u);
    xmm4[0] = xmm4[0] + xmm1[0];
    edx = ((v8u)xmm6)[3];
    ecx = ecx >> 8;
    eax = ecx;
    ecx = ecx >> 1;
    fa = eax; fb = ecx; eax = fa - fb;
    ecx = ecx << 20;
    xmm6 = (v2d)(v4u){ecx, 0, 0, 0};
    xmm0 = SHUF(xmm4, 0, 1, 0, 1);
    xmm1 = SHUF(xmm4, 0, 1, 0, 1);
    xmm0 = xmm0 * xmm0;
    xmm7 = xmm7 * xmm1;
    xmm6 = SHUF(xmm6, 1, 0, 1, 0);
    xmm2[0] = xmm2[0] * xmm4[0];
    edx = edx & 0x7fffu; fa = edx; fb = 0u;
    fa = edx; fb = 0x4091u;
    if (fa > fb) goto L14;
    xmm0[0] = xmm0[0] * xmm0[0];
    xmm5 = (v2d)((v4u)xmm5 + (v4u)xmm6);
    xmm3 = xmm3 + xmm7;
    xmm2[0] = xmm2[0] * xmm5[0];
    xmm6 = SHUF(xmm5, 2, 3, 2, 3);
    xmm0 = xmm0 * xmm3;
    xmm2[0] = xmm2[0] + xmm6[0];
    xmm3 = SHUF(xmm0, 2, 3, 2, 3);
    eax = eax + 0x3ffu; fa = eax; fb = 0u;
    eax = eax << 20;
    eax = eax | esi; fa = eax; fb = 0u;
    xmm4 = (v2d)(v4u){eax, 0, 0, 0};
    xmm0[0] = xmm0[0] * xmm5[0];
    xmm3[0] = xmm3[0] * xmm5[0];
    xmm0[0] = xmm0[0] + xmm2[0];
    xmm4 = (v2d)((v2u)xmm4 << 32);
    xmm0[0] = xmm0[0] + xmm3[0];
    xmm1 = xmm0;
    xmm0[0] = xmm0[0] + xmm5[0];
    esi = ld4(S, 24);
    xmm0[0] = xmm0[0] * xmm4[0];
    eax = ((v8u)xmm0)[3];
    eax = eax & 0x7ff0u; fa = eax; fb = 0u;
    if (fa == fb) goto L16;
    fa = eax; fb = 0x7ff0u;
    if (fa == fb) goto L17;
L55:;
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L6;
L48:;
    esi = ld4(S, 24);
L56:;
    xmm0 = lowd(ldd(S, 8));
    xmm1 = lowd(ldd(S, 16));
    xmm1[0] = xmm1[0] + xmm1[0];
    xmm2 = lowd(0.0);
    eax = 0xbff0u;
    xmm2 = insw(xmm2, 3, eax);
    xmm2[0] = xmm2[0] + xmm0[0];
    eax = ((v8u)xmm2)[3];
    fa = eax; fb = 0x0u;
    if (fa == fb) goto L18;
    edx = ((v4u)xmm1)[0];
    xmm3 = xmm1;
    xmm3 = (v2d)((v2u)xmm3 >> 20);
    ecx = ((v4u)xmm3)[0];
    ecx = ecx | edx; fa = ecx; fb = 0u;
    if (fa == fb) goto L57;
    xmm1[0] = xmm1[0] + xmm1[0];
    xmm0 = xmm1;
    goto L18;
L57:;
    eax = ((v8u)xmm0)[3];
    eax = eax & 0x7ff0u; fa = eax; fb = 0u;
    edx = ((v8u)xmm1)[3];
    xmm0 = lowd(0.0);
    fa = eax; fb = 0x3ff0u; eax = fa - fb;
    eax = eax ^ edx; fa = eax; fb = 0u;
    fa = eax & 0x8000u; fb = 0u;
    if (fa != fb) goto L18;
    edx = 0x7ff0u;
    xmm0 = insw(xmm0, 3, edx);
    goto L18;
L54:;
    eax = ((v8u)xmm1)[3];
    ecx = ((v8u)xmm2)[3];
    eax = eax ^ ecx; fa = eax; fb = 0u;
    fa = eax & 0x8000u; fb = 0u;
    if (fa == fb) goto L50;
    goto L49;
L6:;
    return st0;
}
