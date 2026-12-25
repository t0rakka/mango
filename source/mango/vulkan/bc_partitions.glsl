R"GLSL(
// Partition tables from Microsoft DirectXTex BC7Encode.hlsl (MIT).
const uint candidateSectionBit[64] = uint[](
    0xCCCCu, 0x8888u, 0xEEEEu, 0xECC8u, 0xC880u, 0xFEECu, 0xFEC8u, 0xEC80u,
    0xC800u, 0xFFECu, 0xFE80u, 0xE800u, 0xFFE8u, 0xFF00u, 0xFFF0u, 0xF000u,
    0xF710u, 0x008Eu, 0x7100u, 0x08CEu, 0x008Cu, 0x7310u, 0x3100u, 0x8CCEu,
    0x088Cu, 0x3110u, 0x6666u, 0x366Cu, 0x17E8u, 0x0FF0u, 0x718Eu, 0x399Cu,
    0xAAAAu, 0xF0F0u, 0x5A5Au, 0x33CCu, 0x3C3Cu, 0x55AAu, 0x9696u, 0xA55Au,
    0x73CEu, 0x13C8u, 0x324Cu, 0x3BDCu, 0x6996u, 0xC33Cu, 0x9966u, 0x0660u,
    0x0272u, 0x04E4u, 0x4E40u, 0x2720u, 0xC936u, 0x936Cu, 0x39C6u, 0x639Cu,
    0x9336u, 0x9CC6u, 0x817Eu, 0xE718u, 0xCCF0u, 0x0FCCu, 0x7744u, 0xEE22u);

const uint candidateSectionBit2[64] = uint[](
    0xAA685050u, 0x6A5A5040u, 0x5A5A4200u, 0x5450A0A8u, 0xA5A50000u, 0xA0A05050u, 0x5555A0A0u, 0x5A5A5050u,
    0xAA550000u, 0xAA555500u, 0xAAAA5500u, 0x90909090u, 0x94949494u, 0xA4A4A4A4u, 0xA9A59450u, 0x2A0A4250u,
    0xA5945040u, 0x0A425054u, 0xA5A5A500u, 0x55A0A0A0u, 0xA8A85454u, 0x6A6A4040u, 0xA4A45000u, 0x1A1A0500u,
    0x0050A4A4u, 0xAAA59090u, 0x14696914u, 0x69691400u, 0xA08585A0u, 0xAA821414u, 0x50A4A450u, 0x6A5A0200u,
    0xA9A58000u, 0x5090A0A8u, 0xA8A09050u, 0x24242424u, 0x00AA5500u, 0x24924924u, 0x24499224u, 0x50A50A50u,
    0x500AA550u, 0xAAAA4444u, 0x66660000u, 0xA5A0A5A0u, 0x50A050A0u, 0x69286928u, 0x44AAAA44u, 0x66666600u,
    0xAA444444u, 0x54A854A8u, 0x95809580u, 0x96969600u, 0xA85454A8u, 0x80959580u, 0xAA141414u, 0x96960000u,
    0xAAAA1414u, 0xA05050A0u, 0xA0A5A5A0u, 0x96000000u, 0x40804080u, 0xA9A8A9A8u, 0xAAAAAA44u, 0x2A4A5254u);

// Anchor of subset 1 (2 subsets, partitions 0..63) and subsets 1, 2
// (3 subsets, partitions 64..127).
const uvec2 candidateFixUpIndex1D[128] = uvec2[](
    uvec2(15, 0), uvec2(15, 0), uvec2(15, 0), uvec2(15, 0), uvec2(15, 0), uvec2(15, 0), uvec2(15, 0), uvec2(15, 0),
    uvec2(15, 0), uvec2(15, 0), uvec2(15, 0), uvec2(15, 0), uvec2(15, 0), uvec2(15, 0), uvec2(15, 0), uvec2(15, 0),
    uvec2(15, 0), uvec2( 2, 0), uvec2( 8, 0), uvec2( 2, 0), uvec2( 2, 0), uvec2( 8, 0), uvec2( 8, 0), uvec2(15, 0),
    uvec2( 2, 0), uvec2( 8, 0), uvec2( 2, 0), uvec2( 2, 0), uvec2( 8, 0), uvec2( 8, 0), uvec2( 2, 0), uvec2( 2, 0),
    uvec2(15, 0), uvec2(15, 0), uvec2( 6, 0), uvec2( 8, 0), uvec2( 2, 0), uvec2( 8, 0), uvec2(15, 0), uvec2(15, 0),
    uvec2( 2, 0), uvec2( 8, 0), uvec2( 2, 0), uvec2( 2, 0), uvec2( 2, 0), uvec2(15, 0), uvec2(15, 0), uvec2( 6, 0),
    uvec2( 6, 0), uvec2( 2, 0), uvec2( 6, 0), uvec2( 8, 0), uvec2(15, 0), uvec2(15, 0), uvec2( 2, 0), uvec2( 2, 0),
    uvec2(15, 0), uvec2(15, 0), uvec2(15, 0), uvec2(15, 0), uvec2(15, 0), uvec2( 2, 0), uvec2( 2, 0), uvec2(15, 0),
    uvec2( 3,15), uvec2( 3, 8), uvec2(15, 8), uvec2(15, 3), uvec2( 8,15), uvec2( 3,15), uvec2(15, 3), uvec2(15, 8),
    uvec2( 8,15), uvec2( 8,15), uvec2( 6,15), uvec2( 6,15), uvec2( 6,15), uvec2( 5,15), uvec2( 3,15), uvec2( 3, 8),
    uvec2( 3,15), uvec2( 3, 8), uvec2( 8,15), uvec2(15, 3), uvec2( 3,15), uvec2( 3, 8), uvec2( 6,15), uvec2(10, 8),
    uvec2( 5, 3), uvec2( 8,15), uvec2( 8, 6), uvec2( 6,10), uvec2( 8,15), uvec2( 5,15), uvec2(15,10), uvec2(15, 8),
    uvec2( 8,15), uvec2(15, 3), uvec2( 3,15), uvec2( 5,10), uvec2( 6,10), uvec2(10, 8), uvec2( 8, 9), uvec2(15,10),
    uvec2(15, 6), uvec2( 3,15), uvec2(15, 8), uvec2( 5,15), uvec2(15, 3), uvec2(15, 6), uvec2(15, 6), uvec2(15, 8),
    uvec2( 3,15), uvec2(15, 3), uvec2( 5,15), uvec2( 5,15), uvec2( 5,15), uvec2( 8,15), uvec2( 5,15), uvec2(10,15),
    uvec2( 5,15), uvec2(10,15), uvec2( 8,15), uvec2(13,15), uvec2(15, 3), uvec2(12,15), uvec2( 3,15), uvec2( 3, 8));

const uint nsub[8]    = uint[](3u, 2u, 3u, 2u, 1u, 1u, 1u, 2u);
const uint pwidth[8]  = uint[](4u, 6u, 6u, 6u, 0u, 0u, 0u, 6u);
const uint rgbbits[8] = uint[](4u, 6u, 5u, 7u, 5u, 7u, 7u, 5u);
const uint abits[8]   = uint[](0u, 0u, 0u, 0u, 6u, 8u, 7u, 5u);
const uint ibits[8]   = uint[](3u, 3u, 2u, 2u, 2u, 2u, 4u, 2u);
const uint hasp[8]    = uint[](1u, 1u, 0u, 1u, 0u, 0u, 1u, 1u);
const uint weights[28] = uint[](
    0u, 21u, 43u, 64u,
    0u, 9u, 18u, 27u, 37u, 46u, 55u, 64u,
    0u, 4u, 9u, 13u, 17u, 21u, 26u, 30u, 34u, 38u, 43u, 47u, 51u, 55u, 60u, 64u);

uint subsetAt(uint n, uint p, uint i)
{
    if (n == 1u)
        return 0u;
    if (n == 2u)
        return (candidateSectionBit[p] >> i) & 1u;
    return (candidateSectionBit2[p] >> (2u * i)) & 3u;
}

uint anchor(uint n, uint p, uint s)
{
    if (s == 0u)
        return 0u;
    return candidateFixUpIndex1D[p + (n == 3u ? 64u : 0u)][s - 1u];
}

)GLSL"
