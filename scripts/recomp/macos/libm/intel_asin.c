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
//  To compute asin(s), separate schemes are used when s is in different
//  intervals.
//
//  |s| in [2^{-4}, sqrt(3)/2):
//       Let t=2^k*1.b1 b2..b6 1, where s=2^k*1.b1 b2 .. b52
//       asin(s)=asin(t)+asin(r), where r=s*sqrt(1-t^2)-t*sqrt(1-s^2)
//       asin(r)-r evaluated as 7-degree polynomial (c3*r^3+c5*r^5+c7*r^7)
//       For the first degree term, r is evaluated as
//                R=(s^2-t^2)/(sqrt(1-t^2)*s+sqrt(1-s^2)*t)
//       (sqrt(1-t^2) read from table)
//  The main source of error is still R (may still be affected by up to 3 ulps
//  of rounding error). The table size must be sufficiently large, to minimize
//  this effect.
//
//  |s| in [sqrt(3)/2, 255/256):
//       Let t=2^k*1.b1 b2..b6 1, where sqrt(1-s^2)=2^k*1.b1 b2 .. b52 (rounded)
//       asin(|s|)=pi/2-asin(t)+asin(r), r=s*t-sqrt(1-s^2)*sqrt(1-t^2)
//       asin(r) evaluated as polynomial (same as above)
//       The first degree term is evaluated as
//                        r=(s^2+t^2-1)/(s*t+sqrt(1-s^2)*sqrt(1-t^2))
//
//  |s|<2^{-4}: evaluate as 13-degree polynomial
//
//  |s| in [255/256,1): asin(|s|)=pi/2-asin(sqrt(1-s^2))
//         use 17-degree polynomial, get error term
//         Q*eps ~ (1-s^2-Q^2)/(2*Q) for first term
//                 ( Q(1+eps)=sqrt(1-s^2) )
//
// Special cases:
//  asin(NaN) = quiet NaN, and raise invalid exception
//  asin(INF) = QNaN and raise invalid exception
//  asin(x) = QNaN and raise invalid exception, for |x|>1.0
//  asin(+/-0) = +/-0
//
/******************************************************************************/

/* Transcribed from bionic android-9.0.0_r1 libm/x86/e_asin.S by
 * import_intel.py; edit that script, not this file. */
#include "intel_sse2.h"

static const uint32_t T[1524] __attribute__((aligned(16))) = {
    0x2e8ba2e9u, 0x3f96e8bau, 0x33333333u, 0x3fb33333u, 0xc71c71c7u, 0x3f9f1c71u,
    0x55555555u, 0x3fc55555u, 0x4ec4ec4fu, 0x3f91c4ecu, 0xb6db6db7u, 0x3fa6db6du,
    0x78787224u, 0x3f87a878u, 0x9999999au, 0x3f8c9999u, 0x55555555u, 0x3fc55555u,
    0x33333333u, 0x3fb33333u, 0xb6db6db7u, 0x3fa6db6du, 0x00000000u, 0x00000000u,
    0xe3dda158u, 0x3ce4faccu, 0x0ae53100u, 0x3fb022bcu, 0x86f52717u, 0x3cc53bfcu,
    0x26afc300u, 0x3fb062ddu, 0x6b1e2c99u, 0x3ceefc67u, 0x4a182100u, 0x3fb0a2ffu,
    0x546582c4u, 0x3ce1ee31u, 0x79319d00u, 0x3fb0e322u, 0x8c7a10fau, 0x3ce717fcu,
    0xb8101d00u, 0x3fb12346u, 0x9f168d56u, 0x3cec61c2u, 0x0ac82400u, 0x3fb1636cu,
    0xd493a30du, 0x3ce0b278u, 0x756ed200u, 0x3fb1a392u, 0x3576d563u, 0x3ce019ebu,
    0xfc19e500u, 0x3fb1e3b9u, 0x19fd9730u, 0x3ce01a4eu, 0xa2dfbe00u, 0x3fb223e2u,
    0x22c1c109u, 0x3cd82408u, 0x6dd76200u, 0x3fb2640cu, 0x51af678cu, 0x3ce1c616u,
    0x61187c00u, 0x3fb2a437u, 0x8fbae9e8u, 0x3cdc1bbcu, 0x80bb6100u, 0x3fb2e463u,
    0x480b300du, 0x3ce9a05fu, 0xd0d91000u, 0x3fb32490u, 0x201d555du, 0x3cc80f3fu,
    0x558b3800u, 0x3fb364bfu, 0xf37d7d7cu, 0x3cd53fa3u, 0x12ec3500u, 0x3fb3a4efu,
    0x089b2b7eu, 0x3ce1f2dcu, 0x0d171800u, 0x3fb3e520u, 0xaf3e3029u, 0x3ccbad42u,
    0x4827a700u, 0x3fb42552u, 0x81c019abu, 0x3cb32649u, 0xc83a5e00u, 0x3fb46585u,
    0x8eca213eu, 0x3ce8ca12u, 0x916c7300u, 0x3fb4a5bau, 0x6263c365u, 0x3ccf717eu,
    0xa7dbdb00u, 0x3fb4e5f0u, 0xdcaa9372u, 0x3cc280cau, 0x0fa74600u, 0x3fb52628u,
    0x6e9af65au, 0x3cd2e104u, 0xccee2700u, 0x3fb56660u, 0x3704d634u, 0x3cc0e26au,
    0xe3d0b500u, 0x3fb5a69au, 0xffb3692bu, 0x3cc35509u, 0x586fec00u, 0x3fb5e6d6u,
    0x2eef9f46u, 0x3cd73b4bu, 0x2eed9100u, 0x3fb62713u, 0xc5fc6859u, 0x3ce81489u,
    0x6b6c3400u, 0x3fb66751u, 0x9e2b3bf6u, 0x3ce7c255u, 0x120f3300u, 0x3fb6a791u,
    0x099cd0dcu, 0x3ce5386du, 0x26fabb00u, 0x3fb6e7d2u, 0x98f38eebu, 0x3cccf9abu,
    0xae53cc00u, 0x3fb72814u, 0xd959141au, 0x3c74df3du, 0xac403a00u, 0x3fb76858u,
    0x406ee42cu, 0x3ced6034u, 0x24e6b000u, 0x3fb7a89eu, 0xef1cd1dbu, 0x3ce705f1u,
    0x1c6eb600u, 0x3fb7e8e5u, 0xf03994feu, 0x3cdfaedcu, 0x9700ad00u, 0x3fb8292du,
    0x9daa5c07u, 0x3cc4bfbbu, 0x98c5d600u, 0x3fb86977u, 0xe5e9a1e0u, 0x3cef3d11u,
    0x25e85200u, 0x3fb8a9c3u, 0xd81f66fdu, 0x3ca5ff40u, 0x42932a00u, 0x3fb8ea10u,
    0xd9c9ad61u, 0x3ceabc77u, 0xf2f24700u, 0x3fb92a5eu, 0x93286dafu, 0x3ce6f73cu,
    0x3b328100u, 0x3fb96aafu, 0x50f306a0u, 0x3cde45a0u, 0x1f819800u, 0x3fb9ab01u,
    0x832fd63cu, 0x3ceadca8u, 0xa40e3a00u, 0x3fb9eb54u, 0xbe8f7446u, 0x3ca9a717u,
    0xcd080800u, 0x3fba2ba9u, 0x6269824eu, 0x3cd8507au, 0x9e9f9200u, 0x3fba6c00u,
    0x2020fcb0u, 0x3ce65825u, 0x1d066100u, 0x3fbaac59u, 0xbaec405du, 0x3c9c7d5fu,
    0x4c6ef600u, 0x3fbaecb3u, 0x9a9cbcfbu, 0x3cbc0947u, 0x310cca00u, 0x3fbb2d0fu,
    0x7fe9dc61u, 0x3cef28a1u, 0xcf145500u, 0x3fbb6d6cu, 0xed095469u, 0x3ce0913fu,
    0x2abb1100u, 0x3fbbadccu, 0x2acfe356u, 0x3cb6fad7u, 0x48377700u, 0x3fbbee2du,
    0x588d16adu, 0x3cb4465bu, 0x2bc10600u, 0x3fbc2e90u, 0x15208e58u, 0x3ce06e6bu,
    0xd9904500u, 0x3fbc6ef4u, 0x28a954dbu, 0x3ce52b8du, 0x55dec600u, 0x3fbcaf5bu,
    0xd41b89d6u, 0x3ce49c06u, 0xa4e72700u, 0x3fbcefc3u, 0x3421756au, 0x3ca995b8u,
    0xcae51600u, 0x3fbd302du, 0xf7a817d6u, 0x3ce1efa2u, 0xcc155100u, 0x3fbd7099u,
    0x86e5ba05u, 0x3ce28abfu, 0xacb5ae00u, 0x3fbdb107u, 0x98b60287u, 0x3cebdc7bu,
    0x71051800u, 0x3fbdf177u, 0xe4a8575fu, 0x3cc9f098u, 0x1d439600u, 0x3fbe31e9u,
    0xc6029027u, 0x3c01d3fau, 0xb5b24900u, 0x3fbe725cu, 0x44aeedd1u, 0x3c6304ccu,
    0x3e937300u, 0x3fbeb2d2u, 0xd6abe9c7u, 0x3cedc1d2u, 0xbc2a7700u, 0x3fbef349u,
    0x6e93a5b2u, 0x3cc42427u, 0x32bbe000u, 0x3fbf33c3u, 0x12a2a77au, 0x3cd937fcu,
    0xa68d5b00u, 0x3fbf743eu, 0x412d5605u, 0x3cd7d469u, 0x1be5c300u, 0x3fbfb4bcu,
    0x44b26007u, 0x3ce16254u, 0x970d1e00u, 0x3fbff53bu, 0x889f1153u, 0x3ce8892eu,
    0x52065400u, 0x3fc02affu, 0xc452b129u, 0x3cd399e6u, 0xf8e03200u, 0x3fc06b84u,
    0xd825ac2cu, 0x3ce48bd9u, 0xd1fe7200u, 0x3fc0ac0eu, 0x14435314u, 0x3cdd0a3fu,
    0xee9e4800u, 0x3fc0ec9cu, 0xcc67785au, 0x3cf6e566u, 0x6006f000u, 0x3fc12d2fu,
    0x88f8f708u, 0x3cea23f3u, 0x3789de00u, 0x3fc16dc6u, 0x810677c7u, 0x3cdf0dacu,
    0x8682e600u, 0x3fc1ae61u, 0x43e0225fu, 0x3ce1fec0u, 0x5e586c00u, 0x3fc1ef01u,
    0x409caf8eu, 0x3cf9a905u, 0xd07b9000u, 0x3fc22fa5u, 0x1838a824u, 0x3cf55ef2u,
    0xee685d00u, 0x3fc2704eu, 0x58bc1c62u, 0x3cff8f2au, 0xc9a5f300u, 0x3fc2b0fcu,
    0x977d1ca9u, 0x3cbecf5fu, 0x73c6ba00u, 0x3fc2f1afu, 0x7008baf7u, 0x3cf474cau,
    0xfe688900u, 0x3fc33266u, 0xb524a2b7u, 0x3cee5601u, 0x7b34de00u, 0x3fc37323u,
    0xf9c88f55u, 0x3cd70a67u, 0xfbe10500u, 0x3fc3b3e4u, 0x771fb799u, 0x3ceab3b1u,
    0x922e4a00u, 0x3fc3f4abu, 0x5a19a049u, 0x3ce8f60cu, 0x4fea2a00u, 0x3fc43577u,
    0x2efd87edu, 0x3cf59040u, 0x46ee8000u, 0x3fc47648u, 0xe5db094eu, 0x3ce7f386u,
    0x8921b800u, 0x3fc4b71eu, 0xbf6a05e3u, 0x3cf3f6b5u, 0x2876fc00u, 0x3fc4f7fau,
    0xee7a98afu, 0x3ceb2216u, 0x36ee6900u, 0x3fc538dbu, 0x213f8900u, 0x3cfabdbdu,
    0xc6953c00u, 0x3fc579c1u, 0x6fe1ac47u, 0x3cf0e31eu, 0xe9860800u, 0x3fc5baadu,
    0x466578c3u, 0x3cf5f7c8u, 0xb1e8e300u, 0x3fc5fb9fu, 0xfff947d4u, 0x3ce2da54u,
    0x31f39d00u, 0x3fc63c97u, 0xda09e656u, 0x3cf91980u, 0x7be9ee00u, 0x3fc67d94u,
    0x30e59aa5u, 0x3cc2ac83u, 0xa21daf00u, 0x3fc6be97u, 0x61fdcad9u, 0x3cff8340u,
    0xb6ef0500u, 0x3fc6ffa0u, 0xa5301ca6u, 0x3cc19692u, 0xcccca000u, 0x3fc740afu,
    0xe70d14a1u, 0x3cfa1d31u, 0xf633e200u, 0x3fc781c4u, 0x612ea884u, 0x3ce2551au,
    0x45b12100u, 0x3fc7c2e0u, 0xa895499du, 0x3cd2f488u, 0xcddfd100u, 0x3fc80401u,
    0x09c7d6f9u, 0x3cd1e3b7u, 0xa16ac000u, 0x3fc84529u, 0xb4fe144fu, 0x3cfec1acu,
    0xd30c4900u, 0x3fc88657u, 0xdd309857u, 0x3cf32965u, 0x758e8e00u, 0x3fc8c78cu,
    0xe794a2feu, 0x3cc8540au, 0x9bcba900u, 0x3fc908c7u, 0xa4c1cfd5u, 0x3cf8893fu,
    0x58ade600u, 0x3fc94a09u, 0x4f500721u, 0x3cfc3937u, 0xbf2ffe00u, 0x3fc98b51u,
    0xe91d3bf5u, 0x3cf9a458u, 0xe25d4a00u, 0x3fc9cca0u, 0x3a653a56u, 0x3cf2f1d4u,
    0xd551fe00u, 0x3fca0df6u, 0xa86d57efu, 0x3ccf60dcu, 0xab3b6200u, 0x3fca4f53u,
    0x17645434u, 0x3cf4a627u, 0x77580a00u, 0x3fca90b7u, 0xde5980d0u, 0x3cfc0103u,
    0x4cf81400u, 0x3fcad222u, 0xddf4b964u, 0x3cf253a9u, 0x3f7d5f00u, 0x3fcb1394u,
    0x9d1854b7u, 0x3cf47806u, 0x625bc600u, 0x3fcb550du, 0x7ae75ca3u, 0x3cf78123u,
    0xc9195e00u, 0x3fcb968du, 0x130ebc31u, 0x3ceabe97u, 0x874eb100u, 0x3fcbd815u,
    0x856177e3u, 0x3cfab817u, 0xb0a6f900u, 0x3fcc19a4u, 0x1bf1eafdu, 0x3cfe394eu,
    0x58e06100u, 0x3fcc5b3bu, 0x5990bd9au, 0x3ce35d27u, 0x93cc4000u, 0x3fcc9cd9u,
    0x1cc8ad1au, 0x3cea45eeu, 0x754f5600u, 0x3fccde7fu, 0xc3975321u, 0x3cf45880u,
    0x11620f00u, 0x3fcd202du, 0x923ab243u, 0x3cf6e107u, 0x7c10c000u, 0x3fcd61e2u,
    0xaf3cae42u, 0x3cfb24b0u, 0xc97be700u, 0x3fcda39fu, 0xa9ea582bu, 0x3ce94755u,
    0x0dd86d00u, 0x3fcde565u, 0xdb06553eu, 0x3cd7078au, 0x5d6fe500u, 0x3fce2732u,
    0x008ea106u, 0x3cead949u, 0xcca0d000u, 0x3fce6907u, 0x10d6fd47u, 0x3ce1d6b3u,
    0x6fdee000u, 0x3fceaae5u, 0xcedadb20u, 0x3cc16e99u, 0x5bb33900u, 0x3fceeccbu,
    0x7c8b09e9u, 0x3cc75ee4u, 0xa4bcb600u, 0x3fcf2eb9u, 0x1a6f3e83u, 0x3cd3ac6au,
    0x5fb02e00u, 0x3fcf70b0u, 0xb3f05331u, 0x3cf7c199u, 0xa158b800u, 0x3fcfb2afu,
    0xea9e931cu, 0x3cfc6cc3u, 0x7e97f300u, 0x3fcff4b7u, 0xb2782e6fu, 0x3cf715dcu,
    0x06332500u, 0x3fd01b64u, 0x13f8869du, 0x3d007bbdu, 0xad203400u, 0x3fd04cf8u,
    0x567fcb11u, 0x3d06c521u, 0xce016200u, 0x3fd08f23u, 0x1a01f08du, 0x3d096740u,
    0x0f0c1e00u, 0x3fd0d161u, 0x020fe547u, 0x3d097aa4u, 0xc65d8800u, 0x3fd113b0u,
    0x9da09601u, 0x3d0d8736u, 0x4ada6f00u, 0x3fd15613u, 0x20f38e4au, 0x3d0562b2u,
    0xf4342700u, 0x3fd19888u, 0x7490b52fu, 0x3ce13edeu, 0x1aed7700u, 0x3fd1db12u,
    0xcc60eb61u, 0x3cf8d7d6u, 0x185fa300u, 0x3fd21dafu, 0x09dd611fu, 0x3d0765aeu,
    0x46bf9500u, 0x3fd26060u, 0x19fa2f12u, 0x3d096616u, 0x01231e00u, 0x3fd2a326u,
    0x6d533595u, 0x3cf83454u, 0xa3865700u, 0x3fd2e600u, 0x1d7ab552u, 0x3cb9efafu,
    0x8ad12000u, 0x3fd328f0u, 0xb217dee2u, 0x3cf35976u, 0x14dcc000u, 0x3fd36bf6u,
    0x0e59e070u, 0x3d0b2eebu, 0xa079a600u, 0x3fd3af11u, 0x27b33885u, 0x3cf08198u,
    0x8d754b00u, 0x3fd3f243u, 0x9413fc6au, 0x3d0c7b3cu, 0x3ca03200u, 0x3fd4358cu,
    0xc3d70397u, 0x3d0964bdu, 0x0fd41900u, 0x3fd478ecu, 0x176122e8u, 0x3d0cdb89u,
    0x69fa4000u, 0x3fd4bc63u, 0x5b8f25a7u, 0x3d0839f4u, 0xaf11e200u, 0x3fd4fff2u,
    0xd310526bu, 0x3cc38d46u, 0x4436d000u, 0x3fd5439au, 0xdc0a9fc5u, 0x3cec5facu,
    0x8fa83500u, 0x3fd5875au, 0x6b89a1c8u, 0x3d082a05u, 0xf8cf8a00u, 0x3fd5cb33u,
    0x782b2a8du, 0x3ce62869u, 0xe847b100u, 0x3fd60f26u, 0x0a72c7cau, 0x3d04796cu,
    0xc7e43a00u, 0x3fd65333u, 0x0a03117au, 0x3cfd6a87u, 0x02b8e300u, 0x3fd6975bu,
    0x812799b1u, 0x3ce3d9e5u, 0x05213b00u, 0x3fd6db9du, 0x9f846807u, 0x3d08c693u,
    0x3cc87f00u, 0x3fd71ffau, 0x3af39b89u, 0x3ce39c13u, 0x18b1ad00u, 0x3fd76473u,
    0xec17a30eu, 0x3d0db033u, 0x093fc100u, 0x3fd7a908u, 0x6d219c7bu, 0x3ce442bbu,
    0x803e3c00u, 0x3fd7edb9u, 0x182a0b9au, 0x3d003298u, 0xf0e9cf00u, 0x3fd83287u,
    0x79cd4d63u, 0x3d0f476fu, 0xcff95600u, 0x3fd87773u, 0xb71e4b38u, 0x3cf5248bu,
    0x93a70400u, 0x3fd8bc7du, 0x6c03e743u, 0x3cf4ffa8u, 0xb3b9cf00u, 0x3fd901a5u,
    0x2d968ff1u, 0x3cdba403u, 0xa98f2700u, 0x3fd946ecu, 0xab8c95c9u, 0x3cbe7be1u,
    0xf024e800u, 0x3fd98c52u, 0x29a88adcu, 0x3cfdcb42u, 0x04239800u, 0x3fd9d1d9u,
    0xc1ebfac7u, 0x3cd818c3u, 0x63e8ef00u, 0x3fda177fu, 0xfea8203fu, 0x3cf7d17eu,
    0x8f92a500u, 0x3fda5d46u, 0x26a79dbcu, 0x3d0ee2b5u, 0x09099800u, 0x3fdaa32fu,
    0x14943439u, 0x3cc545c0u, 0x540d3f00u, 0x3fdae939u, 0x0bcb2a39u, 0x3cfd298fu,
    0xf63f6c00u, 0x3fdb2f65u, 0x9c3642fdu, 0x3d0f4621u, 0x77307500u, 0x3fdb75b5u,
    0xeb994d88u, 0x3d0b9096u, 0x606bab00u, 0x3fdbbc28u, 0xb3ffdc91u, 0x3ce912ecu,
    0x3d843400u, 0x3fdc02bfu, 0x038b704bu, 0x3d03c102u, 0x9c224700u, 0x3fdc497au,
    0x547dbe24u, 0x3ce23577u, 0x0c10d400u, 0x3fdc905bu, 0xae80aadfu, 0x3cbf6217u,
    0x1f4b8a00u, 0x3fdcd761u, 0x0246611bu, 0x3d08b937u, 0x6a0d5600u, 0x3fdd1e8du,
    0x1caf5494u, 0x3cfe799au, 0x82df5200u, 0x3fdd65e0u, 0xec2d5d4du, 0x3ce065d0u,
    0x02a82400u, 0x3fddad5bu, 0xea9ee333u, 0x3cf9f7adu, 0x84bbe100u, 0x3fddf4fdu,
    0x5a51f49cu, 0x3d0de46fu, 0xa6ec6e00u, 0x3fde3cc8u, 0x490a2d31u, 0x3cdc78f6u,
    0x099a6600u, 0x3fde84bdu, 0xb6ad4905u, 0x3d0ba75du, 0x4fc68500u, 0x3fdeccdbu,
    0x78dacbedu, 0x3d0e881eu, 0x1f23b300u, 0x3fdf1524u, 0x7a7f6e8bu, 0x3d06d889u,
    0x20299400u, 0x3fdf5d98u, 0xe69982a7u, 0x3cf8c568u, 0xfe27bf00u, 0x3fdfa637u,
    0xc0685d79u, 0x3d010f1au, 0x67599500u, 0x3fdfef04u, 0xd153de0bu, 0x3cf20e63u,
    0x067d6200u, 0x3fe01bffu, 0x24b59907u, 0x3d01abdau, 0xd1ae3b00u, 0x3fe04092u,
    0xb98e444fu, 0x3d1b2991u, 0xf0fd9f00u, 0x3fe0653du, 0x5db0513au, 0x3cfb5c44u,
    0xc1cae300u, 0x3fe08a00u, 0xcd486e46u, 0x3ced5941u, 0xa3221c00u, 0x3fe0aedbu,
    0x1042299bu, 0x3d19b670u, 0xe8522900u, 0x3fe0e651u, 0x7bb3f0ecu, 0x3cf1f1beu,
    0xbf4cdb00u, 0x3fe1309cu, 0x55b792f1u, 0x3ce81dd0u, 0xe1641300u, 0x3fe17b4eu,
    0x63d6bbb9u, 0x3d0b31d4u, 0x9ffd6600u, 0x3fe1c66bu, 0x86b44f69u, 0x3d142901u,
    0x6db3a500u, 0x3fe211f6u, 0xc90a1e8du, 0x3d0052f0u, 0xe05b6c00u, 0x3fe25df2u,
    0xc524cc1eu, 0x3d10699cu, 0xb32f7700u, 0x3fe2aa64u, 0xb81df8beu, 0x3d1b8343u,
    0xc9289a00u, 0x3fe2f74fu, 0x31bc8275u, 0x3d1bdde4u, 0x2f859a00u, 0x3fe344b8u,
    0xba201205u, 0x3d1d2619u, 0x2087b700u, 0x3fe392a2u, 0x3143fe69u, 0x3cf15d0bu,
    0x06694500u, 0x3fe3e112u, 0x143da658u, 0x3cf1d367u, 0x7e945000u, 0x3fe4300cu,
    0xe93b0759u, 0x3d0de5f1u, 0x5d201d00u, 0x3fe47f96u, 0xa9a38a1eu, 0x3cfefd6du,
    0xb09d1a00u, 0x3fe4cfb4u, 0x38e54193u, 0x3ce2798bu, 0xc637e000u, 0x3fe5206cu,
    0xce361653u, 0x3d1cebe5u, 0x2e3d0b00u, 0x3fe571c4u, 0xd58c602bu, 0x3d06db04u,
    0xc108f900u, 0x3fe5c3c0u, 0x25d3c782u, 0x3d103521u, 0xa46ffa00u, 0x3fe61668u,
    0xb779da7fu, 0x3d1ce7c4u, 0x51ad6900u, 0x3fe669c2u, 0x9937c576u, 0x3d19c6b2u,
    0x9bea0500u, 0x3fe6bdd4u, 0xde524464u, 0x3d123bb8u, 0xb76c6e00u, 0x3fe712a6u,
    0x742a1962u, 0x3d14ed23u, 0x41897800u, 0x3fe76840u, 0xbb1b85f5u, 0x3d04ded0u,
    0x496d5a00u, 0x3fe7bea9u, 0x506ff105u, 0x3d1440ebu, 0x59dab000u, 0x3fe815eau,
    0xcfb17fe2u, 0x3d0903bfu, 0x84010700u, 0x3fe86e0cu, 0x98d0cd75u, 0x3d1bb33fu,
    0x6b922500u, 0x3fe8c719u, 0x2d4d455au, 0x3d105e27u, 0x54441000u, 0x3fe9211bu,
    0xcac25a3au, 0x3d1a3d6eu, 0x30f5b700u, 0x3fe97c1du, 0xde4fd007u, 0x3d1fa7fcu,
    0xb4b5fd00u, 0x3fe9d82au, 0x07497d6du, 0x3d147bd2u, 0x65f87f00u, 0x3fea3550u,
    0x5a7dfa2bu, 0x3d140f49u, 0xb451e200u, 0x3fea939bu, 0x186f5ef5u, 0x3cf73b63u,
    0x11270200u, 0x3feaf31bu, 0x2fb4750au, 0x3cf1e172u, 0x0bcffc00u, 0x3feb53deu,
    0xd0ca6985u, 0x3d0c31ddu, 0x71cb0500u, 0x3febb5f5u, 0xb6ab862fu, 0x3d1e11d7u,
    0x73bc7b00u, 0x3fec1973u, 0xf5265656u, 0x3d0d7f17u, 0xd023da00u, 0x3fec7e6bu,
    0xa008995bu, 0x3cfd1a09u, 0x04e29b00u, 0x3fece4f4u, 0x0d1d4276u, 0x3cd5a7fbu,
    0x88f63600u, 0x3fed4d23u, 0xf01193f2u, 0x3cdbda21u, 0x101e0a00u, 0x3fedb714u,
    0x77f85f71u, 0x3ce72311u, 0xda97bb00u, 0x3fee22e1u, 0xa299b1d2u, 0x3cf9e452u,
    0x13b18200u, 0x3fee90acu, 0xaf3d196bu, 0x3d1e431fu, 0x42b71200u, 0x3fef0095u,
    0x5fe08810u, 0x3cf4ca9cu, 0xd2c57500u, 0x3fef72c3u, 0x14d779f2u, 0x3d1aa68fu,
    0xb7774400u, 0x3fefe762u, 0x782c28fcu, 0x3ced6e11u, 0x1b223c00u, 0x3ff02f51u,
    0x71c1ffc0u, 0x3d2971fcu, 0x6f8ce900u, 0x3ff06c5cu, 0xa5fb29deu, 0x3d2654e5u,
    0x61370000u, 0x3ff0aaf2u, 0x158610deu, 0x3cf8054cu, 0x7c3fd600u, 0x3ff0eb36u,
    0x9d85b0fdu, 0x3fefefbbu, 0x5a448f23u, 0x3fefef39u, 0x13dad6c5u, 0x3fefeeb5u,
    0xca2f8598u, 0x3fefee2eu, 0x7d29363eu, 0x3fefeda6u, 0x2cae202cu, 0x3fefed1cu,
    0xd8a41794u, 0x3fefec8fu, 0x80f08d4du, 0x3fefec01u, 0x25788eb6u, 0x3fefeb71u,
    0xc620c59fu, 0x3fefeadeu, 0x62cd782fu, 0x3fefea4au, 0xfb6288c8u, 0x3fefe9b3u,
    0x8fc375edu, 0x3fefe91bu, 0x1fd35a28u, 0x3fefe881u, 0xab74ebecu, 0x3fefe7e4u,
    0x328a7d7bu, 0x3fefe746u, 0xb4f5fcc9u, 0x3fefe6a5u, 0x3298f35fu, 0x3fefe603u,
    0xab54863eu, 0x3fefe55eu, 0x1f0975c2u, 0x3fefe4b8u, 0x8d981d81u, 0x3fefe40fu,
    0xf6e07434u, 0x3fefe364u, 0x5ac20b8eu, 0x3fefe2b8u, 0xb91c1028u, 0x3fefe209u,
    0x11cd4957u, 0x3fefe159u, 0x64b41914u, 0x3fefe0a6u, 0xb1ae7bd8u, 0x3fefdff1u,
    0xf89a087cu, 0x3fefdf3au, 0x3953f017u, 0x3fefde82u, 0x73b8fddeu, 0x3fefddc7u,
    0xa7a59702u, 0x3fefdd0au, 0xd4f5ba8du, 0x3fefdc4bu, 0xfb85013fu, 0x3fefdb8au,
    0x1b2e9d6cu, 0x3fefdac8u, 0x33cd5ad7u, 0x3fefda03u, 0x453b9e8fu, 0x3fefd93cu,
    0x4f5366cau, 0x3fefd873u, 0x51ee4ac4u, 0x3fefd7a8u, 0x4ce57a92u, 0x3fefd6dbu,
    0x4011bf04u, 0x3fefd60cu, 0x2b4b797bu, 0x3fefd53bu, 0x0e6aa3c3u, 0x3fefd468u,
    0xe946cfefu, 0x3fefd392u, 0xbbb7282du, 0x3fefd2bbu, 0x85926ea2u, 0x3fefd1e2u,
    0x46aefd40u, 0x3fefd107u, 0xfee2c59fu, 0x3fefd029u, 0xae0350d3u, 0x3fefcf4au,
    0x53e5bf43u, 0x3fefce69u, 0xf05ec87fu, 0x3fefcd85u, 0x8342bb15u, 0x3fefcca0u,
    0x0c657c69u, 0x3fefcbb9u, 0x8b9a8886u, 0x3fefcacfu, 0x00b4f1f7u, 0x3fefc9e4u,
    0x6b876195u, 0x3fefc8f6u, 0xcbe41663u, 0x3fefc806u, 0x219ce558u, 0x3fefc715u,
    0x6c833938u, 0x3fefc621u, 0xac681266u, 0x3fefc52bu, 0xe11c06b0u, 0x3fefc433u,
    0x0a6f4129u, 0x3fefc33au, 0x283181f3u, 0x3fefc23eu, 0x3a321e12u, 0x3fefc140u,
    0x403fff3eu, 0x3fefc040u, 0x72814922u, 0x3fefbebcu, 0x348a8536u, 0x3fefbcb0u,
    0xc34003f7u, 0x3fefba9bu, 0x1d04d3a4u, 0x3fefb87fu, 0x40353637u, 0x3fefb65au,
    0x2b269ae4u, 0x3fefb42du, 0xdc279777u, 0x3fefb1f7u, 0x517fe194u, 0x3fefafbau,
    0x897047dcu, 0x3fefad74u, 0x8232aaf1u, 0x3fefab26u, 0x39f9f658u, 0x3fefa8d0u,
    0xaef21942u, 0x3fefa671u, 0xdf3fff2fu, 0x3fefa40au, 0xc9018876u, 0x3fefa19bu,
    0x6a4d82acu, 0x3fef9f24u, 0xc133a0e7u, 0x3fef9ca4u, 0xcbbc73e4u, 0x3fef9a1cu,
    0x87e9620cu, 0x3fef978cu, 0xf3b49f56u, 0x3fef94f3u, 0x0d112508u, 0x3fef9253u,
    0xd1eaa956u, 0x3fef8fa9u, 0x402596dfu, 0x3fef8cf8u, 0x559f0408u, 0x3fef8a3eu,
    0x102caa32u, 0x3fef877cu, 0x6d9cdcd0u, 0x3fef84b1u, 0x6bb68056u, 0x3fef81deu,
    0x08390106u, 0x3fef7f03u, 0x40dc4998u, 0x3fef7c1fu, 0x1350b9c1u, 0x3fef7933u,
    0x7d3f1c8cu, 0x3fef763eu, 0x7c489e96u, 0x3fef7341u, 0x0e06c423u, 0x3fef703cu,
    0x300b5f08u, 0x3fef6d2eu, 0xdfe08474u, 0x3fef6a17u, 0x1b08828fu, 0x3fef66f9u,
    0xdefdd5efu, 0x3fef63d1u, 0x29331eedu, 0x3fef60a2u, 0xf71316ccu, 0x3fef5d69u,
    0x460084b3u, 0x3fef5a29u, 0x1356328bu, 0x3fef56e0u, 0x5c66e1a6u, 0x3fef538eu,
    0x1e7d3f42u, 0x3fef5034u, 0x56dbd8e2u, 0x3fef4cd1u, 0x02bd107bu, 0x3fef4966u,
    0x1f531075u, 0x3fef45f2u, 0xa9c7bf7cu, 0x3fef4275u, 0x9f3cb431u, 0x3fef3ef0u,
    0xfccb289du, 0x3fef3b62u, 0xbf83ed86u, 0x3fef37ccu, 0xe46f5d88u, 0x3fef342du,
    0x688d500eu, 0x3fef3086u, 0x48d50c0cu, 0x3fef2cd6u, 0x82353a99u, 0x3fef291du,
    0x1193d949u, 0x3fef255cu, 0xf3ce2c66u, 0x3fef2191u, 0x25b8b0eau, 0x3fef1dbfu,
    0xa41f0e4eu, 0x3fef19e3u, 0x6bc40824u, 0x3fef15ffu, 0x79616f80u, 0x3fef1212u,
    0xc9a8142au, 0x3fef0e1cu, 0x593fb59cu, 0x3fef0a1eu, 0x24c6f3cdu, 0x3fef0617u,
    0x28d33fc2u, 0x3fef0207u, 0x61f0cbeeu, 0x3feefdeeu, 0xb37939f8u, 0x3feef7b8u,
    0x390d1539u, 0x3feeef52u, 0x52e79225u, 0x3feee6c8u, 0xe3a3af46u, 0x3feede1au,
    0xcd40b9fcu, 0x3feed549u, 0xf120186au, 0x3feecc54u, 0x300303b3u, 0x3feec33cu,
    0x6a08321fu, 0x3feeb9ffu, 0x7ea970c1u, 0x3feeb09eu, 0x4cb92c17u, 0x3feea719u,
    0xb25fe740u, 0x3fee9d6fu, 0x8d19a137u, 0x3fee93a1u, 0xb9b3279fu, 0x3fee89aeu,
    0x14475693u, 0x3fee7f97u, 0x783c44e7u, 0x3fee755au, 0xc0405c60u, 0x3fee6af8u,
    0xc6475d29u, 0x3fee6071u, 0x63874c0bu, 0x3fee55c5u, 0x70754aaeu, 0x3fee4af3u,
    0xc4c25943u, 0x3fee3ffbu, 0x375800ebu, 0x3fee34deu, 0x9e54e61bu, 0x3fee299au,
    0xcf09424bu, 0x3fee1e30u, 0x9df34426u, 0x3fee12a0u, 0xdebb556cu, 0x3fee06e9u,
    0x643045b7u, 0x3fedfb0cu, 0x0043594bu, 0x3fedef08u, 0x84043af9u, 0x3fede2dcu,
    0xbf9cd040u, 0x3fedd689u, 0x824cee9fu, 0x3fedca0fu, 0x9a65f123u, 0x3fedbd6du,
    0xd5462d1fu, 0x3fedb0a3u, 0xff5444f3u, 0x3feda3b1u, 0xe3fa57ceu, 0x3fed9697u,
    0x4da10d2au, 0x3fed8955u, 0x05aa7accu, 0x3fed7beau, 0xd46ce40fu, 0x3fed6e55u,
    0x812d510au, 0x3fed6098u, 0xd219fc3eu, 0x3fed52b1u, 0x8c449556u, 0x3fed44a1u,
    0x739c576fu, 0x3fed3667u, 0x4ae7f155u, 0x3fed2803u, 0xd3bf3e18u, 0x3fed1974u,
    0xce84cc32u, 0x3fed0abbu, 0xfa5f3181u, 0x3fecfbd7u, 0x15322a24u, 0x3fececc9u,
    0xdb97805bu, 0x3fecdd8eu, 0x08d7bb4eu, 0x3fecce29u, 0x56e2929au, 0x3fecbe97u,
    0x7e47246cu, 0x3fecaed9u, 0x362bebd9u, 0x3fec9eefu, 0x344674f1u, 0x3fec8ed8u,
    0x2cd2cc10u, 0x3fec7e94u, 0xd28aa5b5u, 0x3fec6e22u, 0xd69c3c15u, 0x3fec5d83u,
    0xe8a0df7cu, 0x3fec4cb6u, 0xb693366cu, 0x3fec3bbbu, 0xecc52a36u, 0x3fec2a91u,
    0x35d57cbdu, 0x3fec1939u, 0x3aa503cau, 0x3fec07b1u, 0xa24b8648u, 0x3febf5f9u,
    0x120c3773u, 0x3febe412u, 0x2d49cbf1u, 0x3febd1fau, 0x957a2482u, 0x3febbfb1u,
    0x8e5c39edu, 0x3feba3e8u, 0x7c3ed68eu, 0x3feb7e2eu, 0x912de205u, 0x3feb57aau,
    0x735c5e90u, 0x3feb3059u, 0xa370523au, 0x3feb0837u, 0x7a62a16du, 0x3feadf41u,
    0x2734fa47u, 0x3feab573u, 0xac79d249u, 0x3fea8ac8u, 0xddaa0225u, 0x3fea5f3du,
    0x5c4305efu, 0x3fea32ceu, 0x94a84fc8u, 0x3fea0575u, 0xbac16dd6u, 0x3fe9d72eu,
    0xc64dfe16u, 0x3fe9a7f4u, 0x6ee7878au, 0x3fe977c2u, 0x27a84b4bu, 0x3fe94692u,
    0x1a6cf381u, 0x3fe9145eu, 0x22a5ab3au, 0x3fe8e120u, 0xc7a997f1u, 0x3fe8acd1u,
    0x367dda86u, 0x3fe8776cu, 0x3aff1d1du, 0x3fe840e8u, 0x385a3700u, 0x3fe8093eu,
    0x20bd8524u, 0x3fe7d066u, 0x6c292765u, 0x3fe79657u, 0x0e40447au, 0x3fe75b09u,
    0x6af8a794u, 0x3fe71e71u, 0x4a0050d6u, 0x3fe6e086u, 0xc8a9b946u, 0x3fe6a13cu,
    0x4a2751ccu, 0x3fe66089u, 0x65d4d978u, 0x3fe61e5fu, 0xd341202au, 0x3fe5dab1u,
    0x539c229bu, 0x3fe59572u, 0x981b7778u, 0x3fe54e91u, 0x24d0e46bu, 0x3fe505ffu,
    0x2f53830au, 0x3fe4bba9u, 0x7879a3bdu, 0x3fe46f7cu, 0x20369e50u, 0x3fe42164u,
    0x72795a11u, 0x3fe3d149u, 0xaba2fbb6u, 0x3fe37f13u, 0xb2d3fd8fu, 0x3fe32aa7u,
    0xc7da540au, 0x3fe2d3e7u, 0x21f3dcf1u, 0x3fe27ab3u, 0x7bd01fd8u, 0x3fe21ee5u,
    0x8830ae9du, 0x3fe1c056u, 0x491d3888u, 0x3fe15ed9u, 0x41afe8adu, 0x3fe0fa3bu,
    0x77cc95c0u, 0x3fe09243u, 0x37474acau, 0x3fe026b1u, 0x051127beu, 0x3fdf6e75u,
    0x2982b1b1u, 0x3fde8714u, 0x9ba6f66du, 0x3fdd9679u, 0x9bb903fau, 0x3fdc9bbcu,
    0xd37c8daau, 0x3fdb95c8u, 0xe7be222cu, 0x3fda8351u, 0x0e982febu, 0x3fd962c2u,
    0xfb335650u, 0x3fd83220u, 0x8953be07u, 0x3fd6eeeeu, 0xede2700du, 0x3fd595e8u,
    0xba618156u, 0x3fd422aeu, 0x6c540fbau, 0x3fd28f1cu, 0x6aeb7150u, 0x3fd0d21cu,
    0xd10bfe08u, 0x3fcdba59u, 0xf0107011u, 0x3fc92ca4u, 0x226c1299u, 0x3fc389d6u,
    0x89b35963u, 0x3fb69af5u, 0xffffffffu, 0x7fffffffu, 0x00000000u, 0x00000000u,
    0x00000000u, 0xffffc000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x3ff00000u,
    0x00000000u, 0x00000000u, 0xf8000000u, 0xffffffffu, 0xf8000000u, 0xffffffffu,
    0x00000000u, 0x7fffffc0u, 0x00000000u, 0x00000000u, 0x00000000u, 0x80000000u,
    0x00000000u, 0x00000000u, 0x33145c07u, 0x3c91a626u, 0x54442d18u, 0x3ff921fbu,
};

double isaac_intel_asin(double x) {
    uint8_t S[152] __attribute__((aligned(16)));
    uint32_t fa = 0, fb = 0, eax = 0, ecx = 0, edx = 0;
    v2d xmm0 = {0, 0}, xmm1 = {0, 0}, xmm2 = {0, 0}, xmm3 = {0, 0}, xmm4 = {0, 0}, xmm5 = {0, 0}, xmm6 = {0, 0}, xmm7 = {0, 0};
    double st0 = 0;
    std_(S, 128, x);
    xmm0 = lowd(ldd(S, 128));
    st4(S, 16, 0x1f80u);
    edx = ld4(S, 16);
    edx = edx & 0xffff9fffu; fa = edx; fb = 0u;
    fa = ld4(S, 16); fb = edx;
    if (fa != fb) goto L0;
L1:;
    xmm4 = lowd(ldd(T, 5984));
    xmm3 = lowd(ldd(T, 6016));
    xmm5 = lowd(0.0);
    xmm2 = lowd(ldd(T, 6000));
    ecx = 0x2000u;
    xmm5 = insw(xmm5, 2, ecx);
    xmm1 = xmm0;
    std_(S, 8, xmm0[0]);
    xmm0 = (v2d)((v2u)xmm0 >> 44);
    edx = ((v4u)xmm0)[0];
    xmm7 = xmm1;
    ecx = 0x2000u;
    xmm5 = insw(xmm5, 2, ecx);
    xmm0 = xmm1;
    eax = 0x7ffffu;
    eax = eax & edx; fa = eax; fb = 0u;
    fa = eax; fb = 0x3fb00u; eax = fa - fb;
    fa = eax; fb = 0x3bbu;
    if (fa >= fb) goto L2;
    xmm1[0] = xmm1[0] * xmm1[0];
    edx = edx & 0xffffu; fa = edx; fb = 0u;
    xmm3[0] = xmm3[0] - xmm1[0];
    xmm3[0] = __builtin_sqrt(xmm3[0]);
    xmm2 = (v2d)((v2u)xmm2 & (v2u)xmm7);
    edx = edx & 0xfffffffcu; fa = edx; fb = 0u;
    fa = edx; fb = 0xfb00u; edx = fa - fb;
    xmm1 = lowd(ldd(T, 3936 + edx * 2u));
    xmm2 = (v2d)((v2u)xmm2 | (v2u)xmm5);
    xmm4 = ld16(T, 96 + edx * 4u);
    xmm6 = xmm7;
    xmm7[0] = xmm7[0] + xmm2[0];
    xmm0[0] = xmm0[0] - xmm2[0];
    xmm0[0] = xmm0[0] * xmm7[0];
    xmm6[0] = xmm6[0] * xmm1[0];
    xmm3[0] = xmm3[0] * xmm2[0];
    xmm1 = xmm6;
    xmm6[0] = xmm6[0] + xmm3[0];
    xmm0[0] = xmm0[0] / xmm6[0];
    xmm7 = lowd(ldd(T, 80));
    xmm5 = lowd(ldd(T, 64));
    xmm1[0] = xmm1[0] - xmm3[0];
    xmm2 = (v2d)((v2u)xmm2 & (v2u)ld16(T, 6064));
    xmm3 = xmm1;
    xmm1[0] = xmm1[0] * xmm1[0];
    xmm6 = lowd(ldd(T, 72));
    xmm3[0] = xmm3[0] * xmm1[0];
    xmm7[0] = xmm7[0] * xmm1[0];
    xmm5[0] = xmm5[0] * xmm3[0];
    xmm4 = (v2d)((v2u)xmm4 ^ (v2u)xmm2);
    xmm3[0] = xmm3[0] * xmm1[0];
    xmm6[0] = xmm6[0] + xmm7[0];
    xmm6[0] = xmm6[0] * xmm3[0];
    xmm5[0] = xmm5[0] + xmm4[0];
    xmm4 = SHUF(xmm4, 2, 3, 2, 3);
    xmm6[0] = xmm6[0] + xmm5[0];
    xmm4 = (v2d)((v2u)xmm4 | (v2u)xmm2);
    xmm0[0] = xmm0[0] + xmm6[0];
    eax = ld4(S, 16);
    eax = eax & 0xffff9fffu; fa = eax; fb = 0u;
    fa = eax; fb = ld4(S, 16);
    if (fa == fb) goto L3;
    st4(S, 24, 0x1f80u);
    eax = ld4(S, 16);
    eax = eax & 0x6000u; fa = eax; fb = 0u;
    st4(S, 24, ld4(S, 24) | eax);
L3:;
    xmm0[0] = xmm0[0] + xmm4[0];
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L4;
L2:;
    fa = eax; fb = 0x3bbu; eax = fa - fb;
    fa = eax; fb = 0x43u;
    if (fa >= fb) goto L5;
    xmm1[0] = xmm1[0] * xmm1[0];
    xmm3[0] = xmm3[0] - xmm1[0];
    xmm3[0] = __builtin_sqrt(xmm3[0]);
    eax = edx;
    xmm0 = (v2d)((v2u)xmm0 & (v2u)ld16(T, 5984));
    xmm7 = (v2d)((v2u)xmm7 & (v2u)ld16(T, 6048));
    xmm1 = xmm0;
    xmm4 = lowd(ldd(T, 6016));
    xmm6 = xmm7;
    xmm1[0] = xmm1[0] - xmm7[0];
    xmm7[0] = xmm7[0] * xmm7[0];
    xmm0[0] = xmm0[0] + xmm6[0];
    xmm4[0] = xmm4[0] - xmm7[0];
    xmm0[0] = xmm0[0] * xmm1[0];
    xmm7 = xmm3;
    xmm2 = (v2d)((v2u)xmm2 & (v2u)xmm3);
    xmm3 = (v2d)((v2u)xmm3 << 2);
    edx = ((v8u)xmm3)[3];
    xmm2 = (v2d)((v2u)xmm2 | (v2u)xmm5);
    fa = edx; fb = 0xfec0u; edx = fa - fb;
    edx = edx + edx; fa = edx; fb = 0u;
    xmm7[0] = xmm7[0] * ldd(T, 3936 + edx * 4u);
    xmm6[0] = xmm6[0] * xmm2[0];
    xmm3 = ld16(T, 6080);
    xmm1[0] = xmm1[0] * xmm2[0];
    xmm2[0] = xmm2[0] * xmm2[0];
    xmm6[0] = xmm6[0] - xmm7[0];
    xmm6[0] = xmm6[0] + xmm1[0];
    xmm4[0] = xmm4[0] - xmm2[0];
    xmm7[0] = xmm7[0] + xmm7[0];
    xmm5 = lowd(ldd(T, 64));
    xmm4[0] = xmm4[0] - xmm0[0];
    xmm7[0] = xmm7[0] + xmm6[0];
    xmm0 = lowd(ldd(T, 80));
    xmm4[0] = xmm4[0] / xmm7[0];
    xmm2 = lowd(ldd(T, 72));
    xmm3 = xmm3 - ld16(T, 96 + edx * 8u);
    xmm1 = xmm6;
    xmm6[0] = xmm6[0] * xmm6[0];
    eax = eax & 0x80000u; fa = eax; fb = 0u;
    eax = eax >> 4;
    xmm0[0] = xmm0[0] * xmm6[0];
    xmm1[0] = xmm1[0] * xmm6[0];
    xmm5[0] = xmm5[0] * xmm1[0];
    xmm1[0] = xmm1[0] * xmm6[0];
    xmm0[0] = xmm0[0] + xmm2[0];
    xmm6 = lowd(0.0);
    xmm0[0] = xmm0[0] * xmm1[0];
    xmm5[0] = xmm5[0] + xmm3[0];
    xmm6 = insw(xmm6, 3, eax);
    xmm0[0] = xmm0[0] + xmm5[0];
    xmm5 = xmm4;
    xmm3 = SHUF(xmm3, 2, 3, 2, 3);
    xmm4[0] = xmm4[0] - xmm3[0];
    xmm3[0] = xmm3[0] + xmm4[0];
    xmm5[0] = xmm5[0] - xmm3[0];
    xmm0[0] = xmm0[0] - xmm5[0];
    eax = ld4(S, 16);
    eax = eax & 0xffff9fffu; fa = eax; fb = 0u;
    fa = eax; fb = ld4(S, 16);
    if (fa == fb) goto L6;
    st4(S, 24, 0x1f80u);
    eax = ld4(S, 16);
    eax = eax & 0x6000u; fa = eax; fb = 0u;
    st4(S, 24, ld4(S, 24) | eax);
L6:;
    xmm0 = (v2d)((v2u)xmm0 ^ (v2u)xmm6);
    xmm4 = (v2d)((v2u)xmm4 ^ (v2u)xmm6);
    xmm0[0] = xmm0[0] - xmm4[0];
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L4;
L5:;
    eax = eax + 0x3bbbu; fa = eax; fb = 0u;
    fa = eax; fb = 0x3800u;
    if (fa >= fb) goto L7;
    xmm7[1] = xmm7[0];
    xmm1 = ld16(T, 0);
    xmm6 = xmm7;
    xmm2 = ld16(T, 16);
    xmm4 = ld16(T, 32);
    xmm7 = xmm7 * xmm7;
    xmm6 = xmm6 * xmm7;
    xmm1 = xmm1 * xmm7;
    xmm7 = xmm7 * xmm7;
    xmm3 = xmm6;
    xmm6[0] = xmm6[0] * xmm6[0];
    xmm1 = xmm1 + xmm2;
    xmm4 = xmm4 * xmm7;
    xmm6[0] = xmm6[0] * xmm3[0];
    xmm1 = xmm1 + xmm4;
    xmm1 = xmm1 * xmm6;
    xmm2 = SHUF(xmm1, 2, 3, 2, 3);
    xmm1[0] = xmm1[0] + xmm2[0];
    eax = ld4(S, 16);
    eax = eax & 0xffff9fffu; fa = eax; fb = 0u;
    fa = eax; fb = ld4(S, 16);
    if (fa == fb) goto L8;
    st4(S, 24, 0x1f80u);
    eax = ld4(S, 16);
    eax = eax & 0x6000u; fa = eax; fb = 0u;
    st4(S, 24, ld4(S, 24) | eax);
L8:;
    xmm0[0] = xmm0[0] + xmm1[0];
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L4;
L7:;
    fa = eax; fb = 0x3bfeu; eax = fa - fb;
    fa = eax; fb = 0x2u;
    if (fa >= fb) goto L9;
    xmm1[0] = xmm1[0] * xmm1[0];
    xmm3[0] = xmm3[0] - xmm1[0];
    xmm3[0] = __builtin_sqrt(xmm3[0]);
    eax = edx;
    xmm7 = (v2d)((v2u)xmm7 & (v2u)ld16(T, 6032));
    xmm5 = SHUF(xmm3, 0, 1, 0, 1);
    xmm3 = (v2d)((v2u)xmm3 & (v2u)ld16(T, 6032));
    xmm1 = xmm7;
    xmm4 = lowd(ldd(T, 6016));
    xmm6 = xmm7;
    xmm0[0] = xmm0[0] - xmm7[0];
    xmm7[0] = xmm7[0] * xmm7[0];
    xmm1[0] = xmm1[0] + xmm1[0];
    xmm1[0] = xmm1[0] * xmm0[0];
    xmm4[0] = xmm4[0] - xmm7[0];
    xmm6 = xmm3;
    xmm3[0] = xmm3[0] * xmm3[0];
    xmm0[0] = xmm0[0] * xmm0[0];
    xmm4[0] = xmm4[0] - xmm1[0];
    xmm6[0] = xmm6[0] - xmm5[0];
    xmm5[0] = xmm5[0] + xmm5[0];
    xmm4[0] = xmm4[0] - xmm3[0];
    xmm2 = ld16(T, 0);
    xmm3 = SHUF(xmm5, 2, 3, 2, 3);
    xmm4[0] = xmm4[0] - xmm0[0];
    xmm5[0] = xmm5[0] + xmm6[0];
    xmm7 = SHUF(xmm3, 2, 3, 2, 3);
    xmm3[0] = xmm3[0] + xmm3[0];
    xmm5[0] = xmm5[0] * xmm6[0];
    xmm4[0] = xmm4[0] + xmm5[0];
    xmm6 = SHUF(xmm7, 2, 3, 2, 3);
    xmm4[0] = xmm4[0] / xmm3[0];
    xmm1 = ld16(T, 48);
    xmm5 = ld16(T, 16);
    xmm0 = ld16(T, 32);
    xmm7 = xmm7 * xmm7;
    xmm3 = xmm6;
    xmm2 = xmm2 * xmm7;
    xmm6 = xmm6 * xmm7;
    eax = eax >> 4;
    eax = eax & 0x8000u; fa = eax; fb = 0u;
    xmm1[0] = xmm1[0] * xmm7[0];
    xmm7 = xmm7 * xmm7;
    xmm5 = xmm5 + xmm2;
    xmm2 = xmm6;
    xmm6[0] = xmm6[0] * xmm6[0];
    xmm7 = xmm7 * xmm0;
    xmm0 = ld16(T, 6080);
    xmm2[0] = xmm2[0] * xmm6[0];
    xmm7 = xmm7 + xmm5;
    xmm5 = SHUF(xmm1, 2, 3, 2, 3);
    xmm6[0] = xmm6[0] * xmm2[0];
    xmm7 = xmm7 * xmm2;
    xmm1[0] = xmm1[0] + xmm5[0];
    xmm5 = lowd(0.0);
    xmm2 = SHUF(xmm7, 2, 3, 2, 3);
    xmm1[0] = xmm1[0] * xmm6[0];
    xmm6 = SHUF(xmm0, 2, 3, 2, 3);
    xmm7[0] = xmm7[0] + xmm2[0];
    xmm2 = xmm3;
    xmm5 = insw(xmm5, 3, eax);
    xmm3[0] = xmm3[0] - xmm6[0];
    xmm0[0] = xmm0[0] + xmm1[0];
    xmm6[0] = xmm6[0] + xmm3[0];
    xmm7[0] = xmm7[0] + xmm4[0];
    xmm2[0] = xmm2[0] - xmm6[0];
    xmm0[0] = xmm0[0] - xmm7[0];
    xmm0[0] = xmm0[0] - xmm2[0];
    eax = ld4(S, 16);
    eax = eax & 0xffff9fffu; fa = eax; fb = 0u;
    fa = eax; fb = ld4(S, 16);
    if (fa == fb) goto L10;
    st4(S, 24, 0x1f80u);
    eax = ld4(S, 16);
    eax = eax & 0x6000u; fa = eax; fb = 0u;
    st4(S, 24, ld4(S, 24) | eax);
L10:;
    xmm0 = (v2d)((v2u)xmm0 ^ (v2u)xmm5);
    xmm3 = (v2d)((v2u)xmm3 ^ (v2u)xmm5);
    xmm0[0] = xmm0[0] - xmm3[0];
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L4;
L9:;
    eax = eax + 0x3fefeu; fa = eax; fb = 0u;
    fa = eax; fb = 0x3ff00u;
    if (fa < fb) goto L11;
    ecx = ((v4u)xmm0)[0];
    xmm0 = (v2d)((v2u)xmm0 >> 32);
    edx = ((v4u)xmm0)[0];
    edx = edx & 0x7fffffffu; fa = edx; fb = 0u;
    eax = 0x3ff00000u;
    fa = eax; fb = edx; eax = fa - fb;
    eax = eax | ecx; fa = eax; fb = 0u;
    fa = eax; fb = 0x0u;
    if (fa == fb) goto L12;
    xmm2 = lowd(ldd(S, 8));
    edx = ((v4u)xmm2)[0];
    xmm2 = (v2d)((v2u)xmm2 >> 32);
    ecx = ((v4u)xmm2)[0];
    ecx = ecx & 0x7fffffffu; fa = ecx; fb = 0u;
    fa = edx; fb = 0x1u; edx = fa - fb;
    ecx = ecx - 0x7ff00000u - (fa < fb);
    fa = ecx; fb = 0x0u;
    if ((int32_t)fa >= (int32_t)fb) goto L11;
    xmm1 = lowd(0.0);
    xmm0 = lowd(0.0);
    edx = 0x7ff0u;
    xmm1 = insw(xmm1, 3, edx);
    xmm0[0] = xmm0[0] * xmm1[0];
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L13;
L12:;
    xmm1 = lowd(ldd(T, 5984));
    xmm2 = lowd(ldd(T, 6080));
    xmm0 = lowd(ldd(T, 6088));
    eax = ld4(S, 16);
    eax = eax & 0xffff9fffu; fa = eax; fb = 0u;
    fa = eax; fb = ld4(S, 16);
    if (fa == fb) goto L14;
    st4(S, 24, 0x1f80u);
    eax = ld4(S, 16);
    eax = eax & 0x6000u; fa = eax; fb = 0u;
    st4(S, 24, ld4(S, 24) | eax);
L14:;
    xmm1 = (v2d)(~(v2u)xmm1 & (v2u)xmm7);
    xmm0 = (v2d)((v2u)xmm0 | (v2u)xmm1);
    xmm2 = (v2d)((v2u)xmm2 | (v2u)xmm1);
    xmm0[0] = xmm0[0] + xmm2[0];
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
    goto L4;
L0:;
    edx = ld4(S, 16);
    edx = edx & 0xffff9fffu; fa = edx; fb = 0u;
    st4(S, 24, edx);
    goto L1;
L11:;
    xmm0 = lowd(ldd(S, 8));
    xmm6 = lowd(0.0);
    xmm7 = xmm0;
    edx = ((v8u)xmm0)[3];
    edx = edx & 0x7ff0u; fa = edx; fb = 0u;
    fa = edx; fb = 0x10u; edx = fa - fb;
    fa = edx; fb = 0x7fe0u;
    if (fa < fb) goto L15;
    xmm6[0] = xmm6[0] + xmm0[0];
    xmm0 = (v2d)((v2u)xmm0 | (v2u)xmm6);
    xmm7[0] = xmm7[0] * xmm0[0];
L15:;
    std_(S, 0, xmm0[0]);
    st0 = ldd(S, 0);
L13:;
    edx = ld4(S, 16);
    edx = edx & 0xffff9fffu; fa = edx; fb = 0u;
    fa = edx; fb = ld4(S, 16);
    if (fa == fb) goto L4;
    st4(S, 24, 0x1f80u);
    edx = ld4(S, 16);
    edx = edx & 0x6000u; fa = edx; fb = 0u;
    st4(S, 24, ld4(S, 24) | edx);
L4:;
    return st0;
}
