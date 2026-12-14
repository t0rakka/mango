/*
    BC7 mode 6. The mode you ship when you cannot ship all eight.

    BC7 is Direct3D 11's "pick a mode" format: partitions, rotation bits,
    index widths that change per mode. Mode 6 is the plain one. One subset,
    two RGBA endpoints at 7 bits plus a p-bit, and 4-bit indices. On an
    ordinary photograph it is annoyingly close to the best the other modes
    can do, which is why every fast encoder starts here.

    The fit is Richard Geldreich, Jr.'s bc7enc, 31 March 2020:

        https://github.com/richgel999/bc7enc
        Copyright (c) 2020 Richard Geldreich, Jr.
        SPDX-License-Identifier: MIT OR Unlicense

    MIT or public domain, his choice and therefore ours. ArmorPaint carried
    the mode-6 path onto the GPU (gpu_bc7.shader, zlib-style: do not pretend
    you wrote the original). This file is that path, rewritten as a Vulkan
    compute shader for the mango compressor.

    High effort uses all eight modes: Basis Universal bc7f (Apache-2.0,
    Binomial LLC) by way of Shader.jp's HLSL port (MIT),
    https://github.com/shaderjp/BC7AnalyticalEncoder
*/

#include "bc7_compute.hpp"
#include "block_image.hpp"

#include <algorithm>
#include <cstring>
#include <functional>

#include <mango/core/core.hpp>
#include <mango/image/compression.hpp>
#include <mango/vulkan/compiler.hpp>

using namespace mango;
using namespace mango::image;
using namespace mango::vulkan;

namespace mango::vulkan
{
namespace
{

    static const std::string kBc7Common = R"GLSL(
#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(binding = 0) uniform sampler2D uSrc;
layout(binding = 2) uniform sampler2D uMips;

vec4 readPixel(ivec2 p, int lod)
{
    return lod == 0 ? texelFetch(uSrc, p, 0) : texelFetch(uMips, p, lod - 1);
}

layout(std430, binding = 1) writeonly buffer Blocks {
    uvec4 blocks[];
};

layout(push_constant) uniform Push {
    uint width;
    uint height;
    uint levels;
    uint alignment;
    uint uniformMetric; // mode 6; bc7f is always uniform
} u;

// Level zero uses the original grid. Pack subsequent grids consecutively
// after it. Offsets and alignment are in 16-byte BC7 blocks.
bool locateBlock(out ivec2 base, out ivec2 last, out int lod, out uint index)
{
    uvec2 size = uvec2(u.width, u.height);
    uint group = gl_WorkGroupID.y * gl_NumWorkGroups.x + gl_WorkGroupID.x;
    uint offset = 0u;
    for (uint level = 0u; level < u.levels; ++level)
    {
        uvec2 count = (size + 3u) / 4u;
        uvec2 grid = (count + 7u) / 8u;
        uint groups = grid.x * grid.y;
        if (group < groups)
        {
            uvec2 tile = level == 0u ? gl_WorkGroupID.xy : uvec2(group % grid.x, group / grid.x);
            uvec2 block = tile * 8u + gl_LocalInvocationID.xy;
            if (any(greaterThanEqual(block, count)))
                return false;
            base = ivec2(block * 4u);
            last = ivec2(size) - 1;
            lod = int(level);
            index = offset + block.y * count.x + block.x;
            return true;
        }
        group -= groups;
        size = max(size >> 1u, uvec2(1));
        offset += (count.x * count.y + u.alignment - 1u) & ~(u.alignment - 1u);
    }
    return false;
}
)GLSL";

    static const std::string kBc7Source = kBc7Common + R"GLSL(
/*
    BC7 mode-6 compute encoder.

    Algorithm adapted from ArmorPaint gpu_bc7.shader (zlib), itself a port of
    richgel999/bc7enc mode-6 (MIT / public domain). See info/LICENSE-BC7.md.

    One thread per 4x4 block. RGBA8 UNORM source → 16-byte BC7 blocks.
*/

// Pixel i as 0..255 float4 (ArmorPaint/bc7enc convention).
vec4 loadPixel(ivec2 base, ivec2 last, int lod, int i)
{
    int x = i & 3;
    int y = i >> 2;
    ivec2 p = clamp(base + ivec2(x, y), ivec2(0),
                    last);
    return readPixel(p, lod) * 255.0;
}

// 7-bit endpoint with p-bit → reconstructed 8-bit value (ep << 1 | p).
int quantize(float x, int p)
{
    int v = int((x * 255.0 - float(p)) / 2.0 + 0.5) * 2 + p;
    v = max(v, p);
    v = min(v, 254 + p);
    return v;
}

float quantizeError(vec4 x, int p, bool hasAlpha)
{
    float d = float(quantize(x.x, p)) - x.x * 255.0;
    float err = d * d;
    d = float(quantize(x.y, p)) - x.y * 255.0;
    err += d * d;
    d = float(quantize(x.z, p)) - x.z * 255.0;
    err += d * d;
    if (hasAlpha)
    {
        d = float(quantize(x.w, p)) - x.w * 255.0;
        err += d * d;
    }
    return err;
}

int bestPbit(vec4 x, bool hasAlpha)
{
    return quantizeError(x, 1, hasAlpha) < quantizeError(x, 0, hasAlpha) ? 1 : 0;
}

int interpolate(int a, int b, int j)
{
    int w = (j * 64 + 7) / 15;
    return (a * (64 - w) + b * w + 32) >> 6;
}

uint selector(uint lo, uint hi, int i)
{
    if (i < 8)
        return (lo >> uint(i * 4)) & 15u;
    return (hi >> uint((i - 8) * 4)) & 15u;
}

uint bitsInWord(uint val, int ofs, int word)
{
    int shift = ofs - word * 32;
    if (shift >= 0 && shift < 32)
        return val << uint(shift);
    if (shift < 0 && shift > -32)
        return val >> uint(-shift);
    return 0u;
}

void main()
{
    ivec2 base, last;
    int lod;
    uint index;
    if (!locateBlock(base, last, lod, index))
        return;

    bool hasAlpha = false;
    vec4 meanSum = vec4(0.0);
    vec4 pix[16];
    for (int i = 0; i < 16; ++i)
    {
        pix[i] = loadPixel(base, last, lod, i);
        if (pix[i].w < 255.0)
            hasAlpha = true;
        meanSum += pix[i];
    }

    vec4 meanScaled = meanSum * 0.0625; // /16
    vec4 meanColor = clamp(meanSum * (1.0 / (16.0 * 255.0)), vec4(0.0), vec4(1.0));

    vec4 axis = vec4(0.0);
    if (hasAlpha)
    {
        for (int i = 0; i < 16; ++i)
        {
            vec4 color = pix[i] - meanScaled;
            vec4 n = (i == 0) ? color : axis;
            float s = dot(n, n);
            if (s != 0.0)
                n *= inversesqrt(s);
            axis.x += dot(color * color.x, n);
            axis.y += dot(color * color.y, n);
            axis.z += dot(color * color.z, n);
            axis.w += dot(color * color.w, n);
        }
        float s = dot(axis, axis);
        if (s != 0.0)
            axis *= inversesqrt(s);
    }
    else
    {
        float cov0 = 0.0, cov1 = 0.0, cov2 = 0.0, cov3 = 0.0, cov4 = 0.0, cov5 = 0.0;
        for (int i = 0; i < 16; ++i)
        {
            float r = pix[i].x - meanScaled.x;
            float g = pix[i].y - meanScaled.y;
            float b = pix[i].z - meanScaled.z;
            cov0 += r * r;
            cov1 += r * g;
            cov2 += r * b;
            cov3 += g * g;
            cov4 += g * b;
            cov5 += b * b;
        }

        float vfr = 0.9, vfg = 1.0, vfb = 0.7;
        for (int iter = 0; iter < 3; ++iter)
        {
            float r = vfr * cov0 + vfg * cov1 + vfb * cov2;
            float g = vfr * cov1 + vfg * cov3 + vfb * cov4;
            float b = vfr * cov2 + vfg * cov4 + vfb * cov5;
            float m = max(max(abs(r), abs(g)), abs(b));
            if (m > 1e-10)
            {
                m = 1.0 / m;
                r *= m;
                g *= m;
                b *= m;
            }
            vfr = r;
            vfg = g;
            vfb = b;
        }

        float len = vfr * vfr + vfg * vfg + vfb * vfb;
        if (len >= 1e-10)
        {
            len = inversesqrt(len);
            axis = vec4(vfr * len, vfg * len, vfb * len, 0.0);
        }
    }

    if (dot(axis, axis) < 0.5)
    {
        axis = vec4(0.213, 0.715, 0.072, 0.0);
        if (hasAlpha)
            axis.w = 0.715;
        axis *= inversesqrt(dot(axis, axis));
    }

    float lo = 1e9;
    float hi = -1e9;
    for (int i = 0; i < 16; ++i)
    {
        vec4 q = pix[i] - meanScaled;
        float d = dot(q.xyz, axis.xyz);
        if (hasAlpha)
            d += q.w * axis.w;
        lo = min(lo, d);
        hi = max(hi, d);
    }
    lo *= (1.0 / 255.0);
    hi *= (1.0 / 255.0);

    vec4 minColor = clamp(meanColor + axis * lo, vec4(0.0), vec4(1.0));
    vec4 maxColor = clamp(meanColor + axis * hi, vec4(0.0), vec4(1.0));
    if (dot(minColor, vec4(1.0)) > dot(maxColor, vec4(1.0)))
    {
        vec4 t = minColor;
        minColor = maxColor;
        maxColor = t;
    }

    int pbit0 = bestPbit(minColor, hasAlpha);
    int pbit1 = bestPbit(maxColor, hasAlpha);
    int loR = quantize(minColor.x, pbit0);
    int loG = quantize(minColor.y, pbit0);
    int loB = quantize(minColor.z, pbit0);
    int loA = quantize(minColor.w, pbit0);
    int hiR = quantize(maxColor.x, pbit1);
    int hiG = quantize(maxColor.y, pbit1);
    int hiB = quantize(maxColor.z, pbit1);
    int hiA = quantize(maxColor.w, pbit1);

    uint selLo = 0u;
    uint selHi = 0u;
    for (int i = 0; i < 16; ++i)
    {
        int px = int(pix[i].x + 0.5);
        int py = int(pix[i].y + 0.5);
        int pz = int(pix[i].z + 0.5);
        int pa = int(pix[i].w + 0.5);
        int pixLum = px * 109 + py * 366 + pz * 37;
        float pixL = float(pixLum);
        float pixCr = float(px * 512 - pixLum);
        float pixCb = float(pz * 512 - pixLum);
        float pixA = float(pa);

        float bestErr = 1e30;
        int bestSel = 0;
        for (int j = 0; j < 16; ++j)
        {
            int r = interpolate(loR, hiR, j);
            int g = interpolate(loG, hiG, j);
            int b = interpolate(loB, hiB, j);
            int lum = r * 109 + g * 366 + b * 37;
            float dr = (float(lum) - pixL) * 0.00390625;
            float dg = (float(r * 512 - lum) - pixCr) * 0.00390625;
            float db = (float(b * 512 - lum) - pixCb) * 0.00390625;
            float err = 512.0 * (dr * dr) + 103.0 * (dg * dg) + 18.0 * (db * db);
            float alphaWeight = 128.0;
            if (u.uniformMetric != 0u)
            {
                ivec3 d = ivec3(r, g, b) - ivec3(px, py, pz);
                err = float(d.x * d.x + d.y * d.y + d.z * d.z);
                alphaWeight = 1.0;
            }
            if (hasAlpha)
            {
                float da = float(interpolate(loA, hiA, j)) - pixA;
                err += alphaWeight * (da * da);
            }
            if (err < bestErr)
            {
                bestErr = err;
                bestSel = j;
            }
        }
        if (i < 8)
            selLo |= uint(bestSel) << uint(i * 4);
        else
            selHi |= uint(bestSel) << uint((i - 8) * 4);
    }

    int eLoR = loR >> 1, eLoG = loG >> 1, eLoB = loB >> 1, eLoA = loA >> 1;
    int eHiR = hiR >> 1, eHiG = hiG >> 1, eHiB = hiB >> 1, eHiA = hiA >> 1;
    if ((selLo & 8u) != 0u)
    {
        uint allOnes = 0xffffffffu;
        selLo ^= allOnes;
        selHi ^= allOnes;
        eLoR = hiR >> 1; eLoG = hiG >> 1; eLoB = hiB >> 1; eLoA = hiA >> 1;
        eHiR = loR >> 1; eHiG = loG >> 1; eHiB = loB >> 1; eHiA = loA >> 1;
        int t = pbit0; pbit0 = pbit1; pbit1 = t;
    }

    // Mode 6: mode=64 at bit0, endpoints, pbits, indices
    uvec4 block = uvec4(0u);
    for (int w = 0; w < 4; ++w)
    {
        uint word = bitsInWord(64u, 0, w);
        word |= bitsInWord(uint(eLoR), 7, w);
        word |= bitsInWord(uint(eHiR), 14, w);
        word |= bitsInWord(uint(eLoG), 21, w);
        word |= bitsInWord(uint(eHiG), 28, w);
        word |= bitsInWord(uint(eLoB), 35, w);
        word |= bitsInWord(uint(eHiB), 42, w);
        word |= bitsInWord(uint(eLoA), 49, w);
        word |= bitsInWord(uint(eHiA), 56, w);
        word |= bitsInWord(uint(pbit0), 63, w);
        word |= bitsInWord(uint(pbit1), 64, w);
        word |= bitsInWord(selLo & 7u, 65, w);
        for (int i = 1; i < 16; ++i)
            word |= bitsInWord(selector(selLo, selHi, i), 68 + (i - 1) * 4, w);
        block[w] = word;
    }

    blocks[index] = block;
}

)GLSL"
    ;

    static const std::string kBc7fSource = kBc7Common + R"GLSL(
/*
    BC7 all-mode analytical compute encoder (High effort).

    GLSL port of the Shader.jp HLSL adaptation (MIT) of Basis Universal bc7f
    (Apache-2.0, Copyright 2016-2026 Binomial LLC):
        https://github.com/shaderjp/BC7AnalyticalEncoder
        https://github.com/BinomialLLC/basis_universal
    Partition tables from Microsoft DirectXTex BC7Encode.hlsl (MIT).

    One thread per 4x4 block. Block statistics predict the error of every
    mode; the two best candidates are fitted and the lower SSE is kept.
    PARTIAL 0 fits only the predicted winner.
*/
#define PARTIAL 1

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

vec4 px[16];

float max4(vec4 x) { return max(max(x.x, x.y), max(x.z, x.w)); }
float sum4(vec4 x) { return dot(x, vec4(1.0)); }

vec4 rotateChannel(vec4 x, uint r)
{
    if (r == 1u) return x.wyzx;
    if (r == 2u) return x.xwzy;
    if (r == 3u) return x.xywz;
    return x;
}

// Rows of the symmetric covariance matrix.
vec4 mulC(mat4 C, vec4 v)
{
    return vec4(dot(C[0], v), dot(C[1], v), dot(C[2], v), dot(C[3], v));
}

struct Stats
{
    vec4 mean, lo, hi, axis, var;
    vec4 corr;
    float residual, n;
};

// Unnormalized covariance. Start from the highest-energy row, two power steps.
Stats moments(uint n, uint p, uint s, uint rot, bool dual)
{
    Stats a;
    a.mean = vec4(0.0);
    a.lo = vec4(255.0);
    a.hi = vec4(0.0);
    a.var = vec4(0.0);
    a.corr = vec4(0.0);
    a.n = 0.0;
    mat4 C = mat4(0.0);
    for (uint i = 0u; i < 16u; ++i)
    {
        vec4 x = rotateChannel(px[i], rot);
        if (subsetAt(n, p, i) == s)
        {
            a.n += 1.0;
            a.mean += x;
            a.lo = min(a.lo, x);
            a.hi = max(a.hi, x);
            for (int k = 0; k < 4; ++k)
                C[k] += x[k] * x;
        }
    }
    a.mean /= max(1.0, a.n);
    for (int k = 0; k < 4; ++k)
    {
        C[k] -= a.mean[k] * a.mean * a.n;
        a.var[k] = max(C[k][k], 0.0);
    }
    vec4 scale = inversesqrt(max(vec4(1.0), a.var));
    for (int k = 0; k < 4; ++k)
        a.corr[k] = sum4(abs(C[k] * scale[k] * scale)) - min(1.0, a.var[k]);
    if (dual)
    {
        C[3] = vec4(0.0);
        C[0].w = 0.0;
        C[1].w = 0.0;
        C[2].w = 0.0;
        a.var.w = 0.0;
    }
    vec4 v = C[0];
    float peak = a.var.x;
    for (int k = 1; k < 4; ++k)
    {
        if (a.var[k] > peak)
        {
            v = C[k];
            peak = a.var[k];
        }
    }
    for (int j = 0; j < 2; ++j)
        v = mulC(C, v / max(max4(abs(v)), 1.0));
    a.axis = dot(v, v) > 1e-10 ? normalize(v) : vec4(1.0, 0.0, 0.0, 0.0);
    a.residual = max(0.0, sum4(a.var) - dot(a.axis, mulC(C, a.axis)));
    return a;
}

// analytical_quant_est_sse(): endpoint noise plus selector noise scaled by squared span.
float quant(float levels, float N, float channels, float span2, float discount)
{
    float blend = (2.0 * N - 1.0) / (3.0 * (N - 1.0));
    float ep = 255.0 / (levels - 1.0);
    float endpoint = levels == 256.0 ? 0.0 : ep * ep * blend * channels * discount;
    return (endpoint + span2 / ((N - 1.0) * (N - 1.0))) / 12.0;
}

float predict(Stats a, uint m, uint sel)
{
    vec4 span = a.hi - a.lo;
    bool dp = m == 4u || m == 5u;
    bool alpha = (m == 6u || m == 7u) && a.lo.a < 255.0;
    float discount = m == 1u ? 0.85 : ((m == 0u || m == 3u || m == 7u) ? 0.95 : 1.0);
    float q = quant(float(1u << rgbbits[m]), float(1u << (ibits[m] + sel)), alpha ? 4.0 : 3.0,
                    dot(span.rgb, span.rgb) + (alpha ? span.a * span.a : 0.0), discount);
    if (dp)
        q += quant(float(1u << abits[m]), (m == 4u && sel == 0u) ? 8.0 : 4.0, 1.0, span.a * span.a, 1.0);
    return a.residual + a.n * q;
}

struct Choice
{
    uint mode, part, rot, sel;
    float err;
};

void offer(inout Choice best, inout Choice next, uint m, uint p, uint rot, uint sel, float e)
{
    Choice c = Choice(m, p, rot, sel, e);
    if (e < best.err)
    {
        next = best;
        best = c;
    }
    else if (e < next.err)
        next = c;
}

// 2 subsets: distance to a binary template. 3 subsets: minimize mismatch over label permutations.
uvec3 partitions(Stats a, bool three)
{
    uint pos = 0u, l = 0u, h = 0u;
    float threshold = 0.42 * sqrt(max(0.0, (sum4(a.var) - a.residual) / 16.0));
    for (uint i = 0u; i < 16u; ++i)
    {
        float t = dot(px[i] - a.mean, a.axis);
        pos |= uint(t > 0.0) << i;
        l |= uint(t < -threshold) << (i * 2u);
        h |= uint(t > threshold) << (i * 2u);
    }
    uint mid = 0x55555555u ^ (l | h);
    uvec3 best = uvec3(0xffffffffu);
    for (uint p = 0u; p < 64u; ++p)
    {
        uint d = uint(bitCount(candidateSectionBit[p] ^ pos));
        best.x = min(best.x, min(d, 16u - d) * 256u + p);
        if (three)
        {
            uint bits = candidateSectionBit2[p];
            uint y = bits & 0x55555555u;
            uint z = (bits >> 1) & 0x55555555u;
            uint x = 0x55555555u ^ (y | z);
            int correct = max(max(bitCount((x & l) | (y & mid) | (z & h)), bitCount((x & l) | (z & mid) | (y & h))),
                          max(max(bitCount((y & l) | (x & mid) | (z & h)), bitCount((y & l) | (z & mid) | (x & h))),
                              max(bitCount((z & l) | (x & mid) | (y & h)), bitCount((z & l) | (y & mid) | (x & h)))));
            best.z = min(best.z, uint(16 - correct) * 256u + p);
            if (p < 16u)
                best.y = best.z;
        }
    }
    return best & 63u;
}

void selectModes(out Choice best, out Choice next)
{
    Stats a = moments(1u, 0u, 0u, 0u, false);
    bool alpha = a.lo.a < 255.0;
    best = Choice(0u, 0u, 0u, 0u, 1e30);
    next = best;
    offer(best, next, 6u, 0u, 0u, 0u, predict(a, 6u, 0u));
    float energy = max4(a.var);
    if (energy < (alpha ? 32.0 : 320.0))
        return;
    bool three = !alpha && energy >= 8000.0;
    if (energy >= 1600.0 && a.residual > max(16.0, 0.004 * sum4(a.var)))
    {
        uvec3 pats = partitions(a, three);
        vec2 score = vec2(0.0);
        for (uint s = 0u; s < 2u; ++s)
        {
            Stats b = moments(2u, pats.x, s, 0u, false);
            score += vec2(predict(b, alpha ? 7u : 1u, 0u), predict(b, 3u, 0u));
        }
        offer(best, next, alpha ? 7u : 1u, pats.x, 0u, 0u, score.x);
        if (!alpha)
            offer(best, next, 3u, pats.x, 0u, 0u, score.y);
        if (three)
        {
            vec2 e = vec2(0.0);
            for (uint s = 0u; s < 3u; ++s)
            {
                Stats b = moments(3u, pats.y, s, 0u, false);
                e.x += predict(b, 0u, 0u);
                if (pats.z != pats.y)
                    b = moments(3u, pats.z, s, 0u, false);
                e.y += predict(b, 2u, 0u);
            }
            offer(best, next, 0u, pats.y, 0u, 0u, e.x);
            offer(best, next, 2u, pats.z, 0u, 0u, e.y);
        }
    }
    // Separate the least correlated varying component.
    float weak = 100.0;
    uint r = 0u;
    for (uint k = 0u; k < 4u; ++k)
    {
        if (a.var[k] >= 16.0 && a.corr[k] < weak)
        {
            weak = a.corr[k];
            r = (k + 1u) % 4u;
        }
    }
    if (weak < (alpha ? 2.985 : 1.7))
    {
        Stats b = moments(1u, 0u, 0u, r, true);
        offer(best, next, 4u, 0u, r, 0u, predict(b, 4u, 0u));
        offer(best, next, 4u, 0u, r, 1u, predict(b, 4u, 1u));
        offer(best, next, 5u, 0u, r, 0u, predict(b, 5u, 0u));
    }
}

void put(inout uvec4 data, inout uint offset, uint value, uint bits)
{
    if (bits == 0u)
        return;
    uint w = offset >> 5;
    uint sh = offset & 31u;
    value &= (1u << bits) - 1u;
    data[w] |= value << sh;
    if (sh + bits > 32u)
        data[(w + 1u) & 3u] |= value >> (32u - sh);
    offset += bits;
}

uvec4 expandColor(uvec4 q, uvec4 bits)
{
    uvec4 hi = q << (uvec4(8u) - bits);
    return hi | (hi >> bits);
}

uvec4 rounded(vec4 ep, uvec4 bits, uint pb, uint parity)
{
    vec4 v = clamp(ep / 255.0, 0.0, 1.0) * vec4((uvec4(1u) << bits) - 1u);
    vec4 q = floor((v - float(parity)) / float(1u + pb) + 0.5);
    return uvec4(clamp(q, vec4(0.0), vec4((uvec4(1u) << (bits - pb)) - 1u)));
}

uint selector(float t, uint bits) { return uint(clamp(t, 0.0, 1.0) * float((1u << bits) - 1u) + 0.5); }
uint weight(uint i, uint bits) { return weights[(1u << bits) - 4u + i]; }

vec4 interpolate(vec4 lo, vec4 hi, uint w)
{
    float fw = float(w);
    return floor((lo * (64.0 - fw) + hi * fw + 32.0) / 64.0);
}

// Index with the lowest decoded error over the masked channels.
uint bestIndex(vec4 x, vec4 lo, vec4 hi, uint bits, vec4 mask, out float error)
{
    uint best = 0u;
    error = 1e30;
    for (uint i = 0u; i < (1u << bits); ++i)
    {
        vec4 d = (interpolate(lo, hi, weight(i, bits)) - x) * mask;
        float e = dot(d, d);
        if (e < error)
        {
            error = e;
            best = i;
        }
    }
    return best;
}

// Fit endpoints only after the mode decision. Correct the anchor by reversing each affected ramp.
uvec4 encodeBlock(Choice c, out float sse)
{
    uint m = c.mode, n = nsub[m], p = c.part, rb = rgbbits[m], ab = abits[m], pb = hasp[m];
    uint ib = ibits[m], jb = m == 4u ? 3u : 2u;
    uint cb = c.sel != 0u ? jb : ib;
    uint db = c.sel != 0u ? ib : jb;
    bool dp = m == 4u || m == 5u;
    uvec4 bits = uvec4(rb, rb, rb, ab != 0u ? ab : rb) + pb;
    vec4 mask = vec4(1.0, 1.0, 1.0, (dp || ab == 0u) ? 0.0 : 1.0);
    uvec4 endpoints[6];
    uint parity[6];
    uint idx[16], idxA[16];
    sse = 0.0;
    for (uint s = 0u; s < n; ++s)
    {
        Stats a = moments(n, p, s, c.rot, dp);
        vec4 axis = a.axis * mask;
        float low = 1e10, high = -1e10;
        for (uint i = 0u; i < 16u; ++i)
        {
            if (subsetAt(n, p, i) == s)
            {
                float t = dot(rotateChannel(px[i], c.rot) - a.mean, axis);
                low = min(low, t);
                high = max(high, t);
            }
        }
        vec4 left = a.mean + low * axis;
        vec4 right = a.mean + high * axis;

)GLSL"
// Adjacent literals: MSVC rejects a raw string past 16380 characters.
R"GLSL(        // One least-squares solve with fixed indices.
        float sum = 0.0, sum2 = 0.0;
        vec4 sumX = vec4(0.0);
        for (uint i = 0u; i < 16u; ++i)
        {
            if (subsetAt(n, p, i) == s)
            {
                vec4 x = rotateChannel(px[i], c.rot);
                float t = (dot(x - a.mean, axis) - low) / max(high - low, 1e-5);
                float w = float(weight(selector(t, cb), cb)) / 64.0;
                sum += w;
                sum2 += w * w;
                sumX += x * w;
            }
        }
        float det = sum2 - sum * sum / a.n;
        if (det > 1e-5)
        {
            vec4 slope = (sumX - a.mean * sum) / det;
            left = a.mean - slope * (sum / a.n);
            right = left + slope;
        }
        if (dp)
        {
            left.w = a.lo.w;
            right.w = a.hi.w;
        }

        uvec4 q0 = uvec4(0u), q1 = uvec4(0u);
        uint p0 = 0u, p1 = 0u;
        float best = 1e30;
        uint trials = pb != 0u ? (m == 1u ? 2u : 4u) : 1u;
        for (uint k = 0u; k < trials; ++k)
        {
            uint pu = k & 1u;
            uint pv = m == 1u ? pu : (k >> 1);
            if (m == 6u && a.lo.w == 255.0 && k != 3u)
                continue;
            uvec4 l = rounded(left, bits, pb, pu);
            uvec4 h = rounded(right, bits, pb, pv);
            vec4 dl = vec4(expandColor((l << pb) | pu, bits)) - left;
            vec4 dh = vec4(expandColor((h << pb) | pv, bits)) - right;
            float e = dot(dl * dl + dh * dh, vec4(1.0, 1.0, 1.0, ab != 0u ? 1.0 : 0.0));
            if (e < best)
            {
                best = e;
                q0 = l;
                q1 = h;
                p0 = pu;
                p1 = pv;
            }
        }

        vec4 lo = vec4(expandColor((q0 << pb) | p0, bits));
        vec4 hi = vec4(expandColor((q1 << pb) | p1, bits));
        if (ab == 0u)
        {
            lo.w = 255.0;
            hi.w = 255.0;
        }
        const vec4 alphaMask = vec4(0.0, 0.0, 0.0, 1.0);
        float unused;
        vec4 f = rotateChannel(px[anchor(n, p, s)], c.rot);
        bool flip = bestIndex(f, lo, hi, cb, mask, unused) >= (1u << (cb - 1u));
        bool flipA = dp && bestIndex(f, lo, hi, db, alphaMask, unused) >= (1u << (db - 1u));
        endpoints[s * 2u] = flip ? q1 : q0;
        endpoints[s * 2u + 1u] = flip ? q0 : q1;
        parity[s * 2u] = flip ? p1 : p0;
        parity[s * 2u + 1u] = flip ? p0 : p1;
        if (dp)
        {
            endpoints[s * 2u].a = flipA ? q1.a : q0.a;
            endpoints[s * 2u + 1u].a = flipA ? q0.a : q1.a;
        }
        for (uint i = 0u; i < 16u; ++i)
        {
            if (subsetAt(n, p, i) == s)
            {
                vec4 x = rotateChannel(px[i], c.rot);
                float colorError, alphaError = 0.0;
                uint ci = bestIndex(x, lo, hi, cb, mask, colorError);
                uint ai = dp ? bestIndex(x, lo, hi, db, alphaMask, alphaError) : 0u;
                sse += colorError + alphaError;
                if (flip)
                    ci = (1u << cb) - 1u - ci;
                if (flipA)
                    ai = (1u << db) - 1u - ai;
                idx[i] = c.sel != 0u ? ai : ci;
                idxA[i] = c.sel != 0u ? ci : ai;
            }
        }
    }

    uvec4 block = uvec4(1u << m, 0u, 0u, 0u);
    uint cursor = m + 1u;
    put(block, cursor, p, pwidth[m]);
    if (dp)
        put(block, cursor, c.rot, 2u);
    if (m == 4u)
        put(block, cursor, c.sel, 1u);
    for (uint k = 0u; k < (ab != 0u ? 4u : 3u); ++k)
        for (uint j = 0u; j < n * 2u; ++j)
            put(block, cursor, endpoints[j][k], k == 3u ? ab : rb);
    if (pb != 0u)
        for (uint j = 0u; j < n * 2u; j += (m == 1u ? 2u : 1u))
            put(block, cursor, parity[j], 1u);
    for (uint i = 0u; i < 16u; ++i)
        put(block, cursor, idx[i], ib - uint(anchor(n, p, subsetAt(n, p, i)) == i));
    if (dp)
        for (uint i = 0u; i < 16u; ++i)
            put(block, cursor, idxA[i], jb - uint(i == 0u));
    return block;
}

void main()
{
    ivec2 base, last;
    int lod;
    uint index;
    if (!locateBlock(base, last, lod, index))
        return;

    for (int i = 0; i < 16; ++i)
    {
        ivec2 p = clamp(base + ivec2(i & 3, i >> 2), ivec2(0), last);
        px[i] = round(readPixel(p, lod) * 255.0);
    }

    Choice a, b;
    selectModes(a, b);
    float e;
    uvec4 block = encodeBlock(a, e);
#if PARTIAL
    if (b.err < 1e29)
    {
        float other;
        uvec4 trial = encodeBlock(b, other);
        if (other < e)
            block = trial;
    }
#endif
    blocks[index] = block;
}

)GLSL"
    ;

    struct PushConstants
    {
        u32 width;
        u32 height;
        u32 levels;
        u32 alignment;
        u32 uniformMetric;
    };

} // namespace

    Bc7ComputeAvailability queryBc7Compute(VkPhysicalDevice)
    {
        return { true, "BC7 UF compute available (mode 6)" };
    }

    Bc7Compute::~Bc7Compute()
    {
        destroy();
    }

    void Bc7Compute::destroy()
    {
        if (m_device == VK_NULL_HANDLE)
            return;
        if (m_desc_pool) vkDestroyDescriptorPool(m_device, m_desc_pool, nullptr);
        if (m_sampler) vkDestroySampler(m_device, m_sampler, nullptr);
        if (m_pipeline) vkDestroyPipeline(m_device, m_pipeline, nullptr);
        if (m_pipeline_high) vkDestroyPipeline(m_device, m_pipeline_high, nullptr);
        if (m_pipeline_layout) vkDestroyPipelineLayout(m_device, m_pipeline_layout, nullptr);
        if (m_set_layout) vkDestroyDescriptorSetLayout(m_device, m_set_layout, nullptr);
        if (m_shader) vkDestroyShaderModule(m_device, m_shader, nullptr);
        if (m_shader_high) vkDestroyShaderModule(m_device, m_shader_high, nullptr);
        m_desc_pool = VK_NULL_HANDLE;
        m_sampler = VK_NULL_HANDLE;
        m_pipeline = VK_NULL_HANDLE;
        m_pipeline_high = VK_NULL_HANDLE;
        m_pipeline_layout = VK_NULL_HANDLE;
        m_set_layout = VK_NULL_HANDLE;
        m_shader = VK_NULL_HANDLE;
        m_shader_high = VK_NULL_HANDLE;
        m_device = VK_NULL_HANDLE;
        m_physical = VK_NULL_HANDLE;
    }

    bool Bc7Compute::create(VkPhysicalDevice physical, VkDevice device,
                             std::string& error)
    {
        destroy();
        m_physical = physical;
        m_device = device;

        Compiler compiler;
        Shader shader = compiler.compile(kBc7Source, ShaderStage::Compute);
        if (!shader)
        {
            error = "BC7 compute shader compile failed:\n" + shader.log;
            destroy();
            return false;
        }
        m_shader = Compiler::createShaderModule(m_device, shader);

        Shader shaderHigh = compiler.compile(kBc7fSource, ShaderStage::Compute);
        if (!shaderHigh)
        {
            error = "BC7 bc7f compute shader compile failed:\n" + shaderHigh.log;
            destroy();
            return false;
        }
        m_shader_high = Compiler::createShaderModule(m_device, shaderHigh);

        VkDescriptorSetLayoutBinding bindings[3] = {
            { 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        };
        VkDescriptorSetLayoutCreateInfo setInfo { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = bindings };
        if (vkCreateDescriptorSetLayout(m_device, &setInfo, nullptr, &m_set_layout) != VK_SUCCESS)
        {
            error = "BC7: set layout failed";
            destroy();
            return false;
        }

        VkPushConstantRange push { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = sizeof(PushConstants) };
        VkPipelineLayoutCreateInfo plInfo { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &m_set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
        if (vkCreatePipelineLayout(m_device, &plInfo, nullptr, &m_pipeline_layout) != VK_SUCCESS)
        {
            error = "BC7: pipeline layout failed";
            destroy();
            return false;
        }

        VkComputePipelineCreateInfo pipeInfo {
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m_shader, .pName = "main" },
            .layout = m_pipeline_layout,
        };
        VkComputePipelineCreateInfo pipeInfoHigh = pipeInfo;
        pipeInfoHigh.stage.module = m_shader_high;
        if (vkCreateComputePipelines(m_device, VK_NULL_HANDLE, 1, &pipeInfo, nullptr, &m_pipeline) != VK_SUCCESS ||
            vkCreateComputePipelines(m_device, VK_NULL_HANDLE, 1, &pipeInfoHigh, nullptr, &m_pipeline_high) != VK_SUCCESS)
        {
            error = "BC7: pipeline failed";
            destroy();
            return false;
        }

        VkDescriptorPoolSize poolSizes[2] = {
            { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 64 },
            { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 32 },
        };
        VkDescriptorPoolCreateInfo poolInfo {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
            .maxSets = 32, .poolSizeCount = 2, .pPoolSizes = poolSizes,
        };
        if (vkCreateDescriptorPool(m_device, &poolInfo, nullptr, &m_desc_pool) != VK_SUCCESS)
        {
            error = "BC7: descriptor pool failed";
            destroy();
            return false;
        }

        VkSamplerCreateInfo samplerInfo {
            .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST,
            .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
            .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .maxLod = VK_LOD_CLAMP_NONE,
        };
        if (vkCreateSampler(m_device, &samplerInfo, nullptr, &m_sampler) != VK_SUCCESS)
        {
            error = "BC7: sampler failed";
            destroy();
            return false;
        }
        return true;
    }

    Bc7ComputeEncodeResult Bc7Compute::record(
        VkImageView src_view,
        u32 width, u32 height,
        bool high, bool uniform_metric,
        BlockBatch& batch, VkImageView mipView, u32 levels, u32 alignment)
    {
        Bc7ComputeEncodeResult result;
        if (!ready())
        {
            result.error = "BC7 compute not initialized";
            return result;
        }

        const u32 columns = (width + 31u) / 32u;
        u32 groups = 0;
        for (u32 level = 0; level < levels; ++level)
        {
            const u32 w = std::max(1u, width >> level);
            const u32 h = std::max(1u, height >> level);
            groups += ((w + 31) / 32) * ((h + 31) / 32);
        }

        VkCommandBuffer cmd = batch.cmd;
        VkDescriptorSet descSet = batch.allocate(m_desc_pool, m_set_layout);
        if (!descSet)
        {
            result.error = "compress: descriptor allocation failed";
            return result;
        }

        VkDescriptorImageInfo imageInfo { .sampler = m_sampler, .imageView = src_view, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        const VkDescriptorBufferInfo& bufferInfo = batch.output;
        VkDescriptorImageInfo mipInfo = imageInfo;
        if (mipView)
            mipInfo.imageView = mipView;
        VkWriteDescriptorSet writes[3] = {
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &mipInfo },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &imageInfo },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bufferInfo },
        };
        vkUpdateDescriptorSets(m_device, 3, writes, 0, nullptr);

        PushConstants push { .width = width, .height = height, .levels = levels, .alignment = alignment, .uniformMetric = uniform_metric ? 1u : 0u };

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, high ? m_pipeline_high : m_pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline_layout, 0, 1, &descSet, 0, nullptr);
        vkCmdPushConstants(cmd, m_pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, columns, (groups + columns - 1) / columns, 1);

        result.success = true;
        return result;
    }

} // namespace mango::vulkan
