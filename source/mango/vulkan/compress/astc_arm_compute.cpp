/*
    ASTC, the long way. Every legal 2D block mode.

    The format is the 2012 ARM and AMD paper: Jörn Nystad, Anders Lassen,
    Andy Pomianowski, Sean Ellis, Tom Olson and others, High Performance
    Graphics. The search is ARM's astc-encoder, the reference compressor
    that taught everyone else which candidates are worth scoring.

        https://github.com/ARM-software/astc-encoder
        Copyright Arm Limited and contributors
        SPDX-License-Identifier: Apache-2.0

    Fourteen footprints, 4x4 through 12x12. Every legal weight grid and
    weight quant, one plane and two. One partition and two, the second
    from k-means with seeds ranked by how badly a single plane failed.
    Endpoint formats CEM 8 and CEM 9, blue contraction included. The weight
    tables, the integer sequence and the partition patterns are generated
    from astcenc's own sources by src/gen_astc_arm_tables.py, so this
    shader and a real decoder agree on the bits.

    Not a line-by-line transplant of the C++. That search, rewritten as
    Vulkan compute for the mango compressor: records laid out so a warp
    loads them together, one exact refine of the winner. Effort 0 is the
    one mango calls High. The CPU oracle in mango is still the vendored
    astc-encoder, and it remains the judge.
*/

#include "astc_arm_compute.hpp"
#include "block_image.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <vector>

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

    // Adjacent literals: MSVC rejects a raw string past 16380 characters.
    static const char* kAstcArmSource =
R"GLSL(
#version 450
#extension GL_EXT_control_flow_attributes : require

/*
    ASTC arm compute: astcenc-style LDR RGB search for all 2D footprints.

    Candidates are 1 partition, 2 partitions (k-means ranked seeds) and
    1 partition with dual weight planes (one per RGB channel).
    Pass 0 (per block) sets up the candidates and writes their ideal weights and
    error terms to a record buffer.
    Pass 1 (per block, candidate and grid group) estimates every legal block mode
    in weight space and keeps a local top-N. Neighbouring invocations share the
    grid, so control flow is uniform.
    Pass 2 (per block) merges the local lists into the global top-N.
    Passes 3-4 counting-sort the ranked candidates by grid shape.
    Pass 5 (per ranked candidate, in shape order) runs the exact decode-emulated
    refinement: quantized weights -> least-squares endpoints -> ordered endpoint
    quantization -> per-weight realignment.
    Pass 6 keeps the lowest-error encoding per block.

    Tables (block modes, partition masks, quant/scramble tables) are generated on
    the host from ARM astc-encoder (Apache-2.0). See info/LICENSE-ASTC.md.
*/

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

#ifndef DIM_X
#define DIM_X 4
#endif
#ifndef DIM_Y
#define DIM_Y 4
#endif
#ifndef SIZE_INDEX
#define SIZE_INDEX 0
#endif
#ifndef PASS
#define PASS 0          // 0: setup, 1: grid sweep, 2: rank, 3: scan, 4: scatter, 5: refine, 6: select
#endif

#define NTEX (DIM_X * DIM_Y)
#define MASK_WORDS ((NTEX + 31) / 32)
#define MAX_GRID ((2 * NTEX) < 64 ? (2 * NTEX) : 64)
#define MAX_GRID_X (DIM_X < 12 ? DIM_X : 12)
#define MODES_PER_SIZE 1024
#define PART_STRIDE 8
#define MAX_PART_CAND 16
#ifndef MAX_TOP
#define MAX_TOP 16
#endif
#define MAX_GRIDS 128
#define DUAL_BASE 1000
#define DIM_INDEX(d) ((d) == 4 ? 0 : (d) == 5 ? 1 : (d) == 6 ? 2 : (d) == 8 ? 3 : (d) == 10 ? 4 : 5)
#define CEM_RGB_DIRECT 8u
#define CEM_RGB_DELTA 9u

layout(binding = 0) uniform sampler2D uSrc;

layout(std430, binding = 1) writeonly buffer Blocks
{
    uvec4 blocks[];
};

layout(std430, binding = 2) readonly buffer Tables
{
    uint mode_count[16];
    uvec4 modes[14 * MODES_PER_SIZE];   // x: mode bits, y: gw | gh << 8, z: wq | dual << 8, w: cq1 | cq2 << 8 | percentile << 16
    uint parts[14 * 1024 * PART_STRIDE];// mask words, [7] = valid flag
    uint w_unq[12 * 32];
    uint w_scr[12 * 32];
    uint c_unq[17 * 512];
    uint c_scr[17 * 256];
    uint trits[243];
    uint quints[125];
    float pinv[6 * 13 * 144];           // [dim index][grid size] m x d least-squares infill inverse
    uint grid_count[32];                // [size][planes - 1]
    uvec2 grids[14 * 2 * MAX_GRIDS];    // x: first mode | mode count << 16, y: gw | gh << 8 | min mode percentile << 16
    float ginv[6 * 13 * 144];           // [dim index][grid size] m x m inverse 1D infill Gram matrix
} tb;

layout(std430, binding = 3) buffer Debug
{
    float dbg[];
};

layout(std430, binding = 4) buffer Candidates
{
    uint cands[];       // [top slot][block]
};

struct Result
{
    uvec4 blk;
    float e;
};

layout(std430, binding = 5) buffer Results
{
    Result results[];   // [top slot][block]
};

// Per (slot, block) candidate record, field-major for coalescing: [slot][field][chunk block].
layout(std430, binding = 6) buffer Records
{
    uint recs[];
};

// Per (slot, grid group, rank) stage-1 estimate: x = error bits, y = mode index. [..][chunk block].
layout(std430, binding = 7) buffer Partial
{
    uvec2 partial[];
};

// Refine ordering: counting sort of ranked candidates by (candidate type, grid shape) so the
// lanes of a SIMD group refine the same grid shape. [0, NKEYS) counts, [NKEYS, 2 NKEYS) offsets,
// [2 NKEYS] total.
#define NKEYS 384
layout(std430, binding = 9) buffer Bins
{
    uint bins[];
};

layout(std430, binding = 10) buffer Order
{
    uint order[];       // sorted (rank * blockCount + block) items
};

layout(push_constant) uniform Push
{
    uint width;
    uint height;
    uint blocksX;
    uint effort;
    uint ntop;
    uint blockBase;     // first block of this chunk
    uint blockCount;    // blocks in this chunk
    uint groups;        // grid groups per slot in the sweep pass
    uint slots;         // candidate slots per block
} u;

#define F_KIND 0
#define F_EPERP 1
#define F_PLW 2
#define F_PN 5
#define F_SHAPE 7
#define F_EPERR 8
#define F_MASK 25
#define F_WID (F_MASK + MASK_WORDS)
#define REC_WORDS (F_WID + NTEX)
#define KIND_NONE 0xFFFFFFFFu

const uint WLEVELS[12] = uint[12](2u, 3u, 4u, 5u, 6u, 8u, 10u, 12u, 16u, 20u, 24u, 32u);
const uint BTQ_BITS[21]   = uint[21](1u,0u,2u,0u,1u,3u,1u,2u,4u,2u,3u,5u,3u,4u,6u,4u,5u,7u,5u,6u,8u);
const uint BTQ_TRITS[21]  = uint[21](0u,1u,0u,0u,1u,0u,0u,1u,0u,0u,1u,0u,0u,1u,0u,0u,1u,0u,0u,1u,0u);
const uint BTQ_QUINTS[21] = uint[21](0u,0u,0u,1u,0u,0u,1u,0u,0u,1u,0u,0u,1u,0u,0u,1u,0u,0u,1u,0u,0u);

// ---------------------------------------------------------------------------
// Per-invocation state
// ---------------------------------------------------------------------------

uint texp[NTEX];        // RGB8 packed

vec3 texc(int t)
{
    uint v = texp[t];
    return vec3(float(v & 255u), float((v >> 8) & 255u), float(v >> 16));
}

// candidate: partitioning / planes
int pcount;
int nplanes;
int ccs;                // channel on plane 1, or -1
uint pmask[MASK_WORDS];
float wid[2 * NTEX];    // ideal weight per plane and texel

uint recSlot;           // sweep pass: record being read
uint recLi;

uint rec_index(uint slot, uint field, uint li)
{
    return (slot * uint(REC_WORDS) + field) * u.blockCount + li;
}

#if PASS == 1
float getW(int t, int pl)
{
    uint v = recs[rec_index(recSlot, uint(F_WID + t), recLi)];
    return float((v >> uint(pl * 16)) & 0xFFFFu) * (1.0 / 65535.0);
}
#else
float getW(int t, int pl)
{
    return wid[pl * NTEX + t];
}
#endif
float plw[4];           // squared line length per plane * 2 + partition
vec3 pe0[2];
vec3 pe1[2];
float pn[2];
float eperp;

// weight grid
int gW;
int gH;
int ax_j[DIM_X];
int ax_f[DIM_X];
int ay_j[DIM_Y];
int ay_f[DIM_Y];
uint gx_range[DIM_X];   // texel x range influenced by grid column: x0 | x1 << 8
uint gy_range[DIM_Y];
float g[MAX_GRID];
#define GV(j) g[j]
float gcx[DIM_X];
float gcy[DIM_Y];
float glw[2];
float edecim;

// working encoding
uint qi[MAX_GRID];      // plane p, grid point j at p * gW * gH + j
int wu[MAX_GRID];       // unquantized qi (0..64)
uint Sp[NTEX];          // unrounded infill sum (0..1024) per texel: plane 0 | plane 1 << 16

int getS(int t, int pl)
{
    return int((Sp[t] >> uint(pl * 16)) & 0xFFFFu);
}

int getP(int t, int pl)
{
    return (getS(t, pl) + 8) >> 4;
}

void setS(int t, int pl, int v)
{
    uint sh = uint(pl * 16);
    Sp[t] = (Sp[t] & ~(0xFFFFu << sh)) | (uint(v) << sh);
}
ivec3 q0[2];            // decoded endpoints
ivec3 q1[2];
ivec3 r0[2];            // stored (unquantized) endpoint values
ivec3 r1[2];
uint cemSel;

// best encoding
float bestE;
uint bestMode;
int bestSeed;
int bestPc;
int bestPlanes;
int bestCcs;
uint bestCq;
uint bestWq;
int bestGridN;
uint bestQi[MAX_GRID];
ivec3 bestR0[2];
ivec3 bestR1[2];
uint bestCem;

uint encVals[MAX_GRID];

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

int partOf(int t)
{
    return int((pmask[t >> 5] >> uint(t & 31)) & 1u);
}

// Weight unquantization (astcenc), 4 levels per word: [quant][level / 4].
const uint WUNQ[96] = uint[96](
    0x00004000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
    0x00402000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
    0x402b1500u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
    0x30201000u, 0x00000040u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
    0x27190c00u, 0x00004034u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
    0x1b120900u, 0x40372e25u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
    0x150e0700u, 0x322b241cu, 0x00004039u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
    0x110b0500u, 0x29241c17u, 0x403b352fu, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
    0x0c080400u, 0x1d191511u, 0x2f2b2723u, 0x403c3834u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
    0x09060300u, 0x1713100du, 0x26231d1au, 0x33302d29u, 0x403d3a37u, 0x00000000u, 0x00000000u, 0x00000000u,
    0x08050200u, 0x13100d0bu, 0x1e1b1816u, 0x2a282522u, 0x3533302du, 0x403e3b38u, 0x00000000u, 0x00000000u,
    0x06040200u, 0x0e0c0a08u, 0x16141210u, 0x1e1c1a18u, 0x28262422u, 0x302e2c2au, 0x38363432u, 0x403e3c3au
);

uint wunq(uint wq, uint i)
{
    return (WUNQ[wq * 8u + (i >> 2)] >> ((i & 3u) * 8u)) & 255u;
}

uint quant_weight(float v, uint wq)
{
    uint levels = WLEVELS[wq];
    float target = clamp(v, 0.0, 1.0) * 64.0;
    int i = clamp(int(v * float(levels - 1u) + 0.5), 0, int(levels) - 1);
    int best = i;
    float bd = abs(float(wunq(wq, uint(i))) - target);
    if (i > 0)
    {
        float d = abs(float(wunq(wq, uint(i - 1))) - target);
        if (d < bd) { bd = d; best = i - 1; }
    }
    if (i < int(levels) - 1)
    {
        float d = abs(float(wunq(wq, uint(i + 1))) - target);
        if (d < bd) { bd = d; best = i + 1; }
    }
    return uint(best);
}

int quant_color(uint cq, float v)
{
    v = clamp(v, 0.0, 255.0);
    int iv = int(v + 0.5);
    int idx = iv * 2 + ((v - float(iv)) >= -0.1 ? 1 : 0);
    return int(tb.c_unq[(cq - 4u) * 512u + uint(idx)]);
}

ivec3 quant_color3(uint cq, vec3 v)
{
    return ivec3(quant_color(cq, v.x), quant_color(cq, v.y), quant_color(cq, v.z));
}

// astcenc quantize_rgb: nudge apart until the sum ordering (no blue contraction) holds.
void quantize_rgb(vec3 c0, vec3 c1, uint cq, out ivec3 a, out ivec3 b)
{
    for (int it = 0; it < 64; ++it)
    {
        a = quant_color3(cq, c0);
        b = quant_color3(cq, c1);
        if (a.x + a.y + a.z <= b.x + b.y + b.z)
            return;
        c0 -= vec3(0.2);
        c1 += vec3(0.2);
    }
    b = a;
}

int quant_color_int(uint cq, int v)
{
    return int(tb.c_unq[(cq - 4u) * 512u + uint(clamp(v, 0, 255)) * 2u + 1u]);
}

ivec3 quant_color3_int(uint cq, ivec3 v)
{
    return ivec3(quant_color_int(cq, v.x), quant_color_int(cq, v.y), quant_color_int(cq, v.z));
}

int hsum(ivec3 v)
{
    return v.x + v.y + v.z;
}

ivec3 uncontract(ivec3 c)
{
    return ivec3((c.x + c.z) >> 1, (c.y + c.z) >> 1, c.z);
}

// CEM 8 decode
void unpack_rgb(ivec3 v0, ivec3 v1, out ivec3 o0, out ivec3 o1)
{
    if (hsum(v0) > hsum(v1))
    {
        o0 = uncontract(v1);
        o1 = uncontract(v0);
    }
    else
    {
        o0 = v0;
        o1 = v1;
    }
}

// bit_transfer_signed(offset, base)
void bit_transfer_signed(inout ivec3 offs, inout ivec3 base)
{
    base = (base >> 1) | (offs & 0x80);
    offs = (offs >> 1) & 0x3F;
    offs -= ivec3(greaterThanEqual(offs, ivec3(0x20))) * 0x40;
}

// CEM 9 decode
void unpack_rgb_delta(ivec3 v0, ivec3 v1, out ivec3 o0, out ivec3 o1)
{
    ivec3 base = v0;
    ivec3 offs = v1;
    bit_transfer_signed(offs, base);
    int s = hsum(offs);
    ivec3 e0 = base;
    ivec3 e1 = base + offs;
    if (s < 0)
    {
        ivec3 t = uncontract(e0);
        e0 = uncontract(e1);
        e1 = t;
    }
    o0 = clamp(e0, ivec3(0), ivec3(255));
    o1 = clamp(e1, ivec3(0), ivec3(255));
}

ivec3 rtn3(vec3 v)
{
    return ivec3(floor(v + 0.5));
}

bool try_quantize_rgb_blue_contract(vec3 c0, vec3 c1, uint cq, out ivec3 v0, out ivec3 v1)
{
    c0 += c0 - vec3(c0.z);
    c1 += c1 - vec3(c1.z);
    v0 = ivec3(0);
    v1 = ivec3(0);
    if (any(lessThan(c0, vec3(0.0))) || any(greaterThan(c0, vec3(255.0))) ||
        any(lessThan(c1, vec3(0.0))) || any(greaterThan(c1, vec3(255.0))))
        return false;
    ivec3 a = quant_color3(cq, c0);
    ivec3 b = quant_color3(cq, c1);
    if (hsum(b) <= hsum(a))
        return false;
    v0 = b;
    v1 = a;
    return true;
}

bool try_quantize_delta_core(vec3 c0, vec3 c1, uint cq, bool want_bc, out ivec3 v0, out ivec3 v1)
{
    v0 = ivec3(0);
    v1 = ivec3(0);
    ivec3 a = rtn3(c0) << 1;
    ivec3 b0 = a & 0xFF;
    ivec3 b0e = quant_color3_int(cq, b0);
    ivec3 b = b0e | (a & 0x100);
    ivec3 d = (rtn3(c1) << 1) - b;
    if (any(greaterThan(d, ivec3(63))) || any(lessThan(d, ivec3(-64))))
        return false;
    d = (d & 0x7F) | ((b & 0x100) >> 1);
    ivec3 de = quant_color3_int(cq, d);
    if (any(notEqual((d ^ de) & 0xC0, ivec3(0))))
        return false;
    ivec3 base = b0e;
    ivec3 offs = de;
    bit_transfer_signed(offs, base);
    if (want_bc ? (hsum(offs) >= 0) : (hsum(offs) < 0))
        return false;
    ivec3 e = base + offs;
    if (any(lessThan(e, ivec3(0))) || any(greaterThan(e, ivec3(255))))
        return false;
    v0 = b0e;
    v1 = de;
    return true;
}

bool try_quantize_rgb_delta(vec3 c0, vec3 c1, uint cq, out ivec3 v0, out ivec3 v1)
{
    return try_quantize_delta_core(c0, c1, cq, false, v0, v1);
}

bool try_quantize_rgb_delta_blue_contract(vec3 c0, vec3 c1, uint cq, out ivec3 v0, out ivec3 v1)
{
    vec3 t0 = c1 + (c1 - vec3(c1.z));
    vec3 t1 = c0 + (c0 - vec3(c0.z));
    v0 = ivec3(0);
    v1 = ivec3(0);
    if (any(lessThan(t0, vec3(0.0))) || any(greaterThan(t0, vec3(255.0))) ||
        any(lessThan(t1, vec3(0.0))) || any(greaterThan(t1, vec3(255.0))))
        return false;
    return try_quantize_delta_core(t0, t1, cq, true, v0, v1);
}

float ep_error(vec3 c0, vec3 c1, ivec3 o0, ivec3 o1)
{
    vec3 a = vec3(o0) - c0;
    vec3 b = vec3(o1) - c1;
    return dot(a, a) + dot(b, b);
}

// Best CEM 8 encoding (direct or blue-contracted).
float encode_rgb(vec3 c0, vec3 c1, uint cq, out ivec3 v0, out ivec3 v1, out ivec3 o0, out ivec3 o1)
{
    quantize_rgb(c0, c1, cq, v0, v1);
    unpack_rgb(v0, v1, o0, o1);
    float best = ep_error(c0, c1, o0, o1);
    ivec3 a, b;
    if (cq < 20u && try_quantize_rgb_blue_contract(c0, c1, cq, a, b))
    {
        ivec3 u0, u1;
        unpack_rgb(a, b, u0, u1);
        float e = ep_error(c0, c1, u0, u1);
        if (e < best)
        {
            best = e;
            v0 = a; v1 = b; o0 = u0; o1 = u1;
        }
    }
    return best;
}

// Best CEM 9 encoding (base+offset, optionally blue-contracted); negative if not encodable.
)GLSL"
R"GLSL(float encode_rgb_delta(vec3 c0, vec3 c1, uint cq, out ivec3 v0, out ivec3 v1, out ivec3 o0, out ivec3 o1)
{
    float best = -1.0;
    v0 = ivec3(0); v1 = ivec3(0); o0 = ivec3(0); o1 = ivec3(0);
    if (cq > 18u)
        return best;
    ivec3 a, b, u0, u1;
    if (try_quantize_rgb_delta_blue_contract(c0, c1, cq, a, b))
    {
        unpack_rgb_delta(a, b, u0, u1);
        best = ep_error(c0, c1, u0, u1);
        v0 = a; v1 = b; o0 = u0; o1 = u1;
    }
    if (try_quantize_rgb_delta(c0, c1, cq, a, b))
    {
        unpack_rgb_delta(a, b, u0, u1);
        float e = ep_error(c0, c1, u0, u1);
        if (best < 0.0 || e < best)
        {
            best = e;
            v0 = a; v1 = b; o0 = u0; o1 = u1;
        }
    }
    return best;
}

// ---------------------------------------------------------------------------
// Weight grid infill (exact ASTC)
// ---------------------------------------------------------------------------

void setup_grid(int gw, int gh)
{
    gW = gw;
    gH = gh;
    const int Ds = (1024 + DIM_X / 2) / (DIM_X - 1);
    const int Dt = (1024 + DIM_Y / 2) / (DIM_Y - 1);
    for (int s = 0; s < DIM_X; ++s)
    {
        int gs = (Ds * s * (gw - 1) + 32) >> 6;
        ax_j[s] = gs >> 4;
        ax_f[s] = gs & 15;
    }
    for (int t = 0; t < DIM_Y; ++t)
    {
        int gt = (Dt * t * (gh - 1) + 32) >> 6;
        ay_j[t] = gt >> 4;
        ay_f[t] = gt & 15;
    }
    for (int j = 0; j < gw; ++j)
    {
        int x0 = DIM_X, x1 = -1;
        for (int s = 0; s < DIM_X; ++s)
            if (ax_j[s] == j || (ax_j[s] == j - 1 && ax_f[s] > 0)) { x0 = min(x0, s); x1 = max(x1, s); }
        gx_range[j] = uint(x0) | (uint(x1) << 8);
    }
    for (int j = 0; j < gh; ++j)
    {
        int y0 = DIM_Y, y1 = -1;
        for (int t = 0; t < DIM_Y; ++t)
            if (ay_j[t] == j || (ay_j[t] == j - 1 && ay_f[t] > 0)) { y0 = min(y0, t); y1 = max(y1, t); }
        gy_range[j] = uint(y0) | (uint(y1) << 8);
    }
}

void infill(int t, out ivec4 idx, out ivec4 f)
{
    int y = t / DIM_X;
    int x = t - y * DIM_X;
    int js = ax_j[x], fs = ax_f[x];
    int jt = ay_j[y], ft = ay_f[y];
    int v0 = js + jt * gW;
    int w11 = (fs * ft + 8) >> 4;
    int w10 = ft - w11;
    int w01 = fs - w11;
    int w00 = 16 - fs - ft + w11;
    int last = gW * gH - 1;
    idx = min(ivec4(v0, v0 + 1, v0 + gW, v0 + gW + 1), ivec4(last));
    f = ivec4(w00, w01, w10, w11);
}

// Least-squares projection of the ideal weights onto the grid, g = Py * W * Px^T
// (separable), plus the exact infill residual. Per-grid-point quantization
// sensitivity is the separable factor glw[plane] * gcx[jx] * gcy[jy].
#if PASS == 1
// Row pass W.Px^T depends only on the grid width; the sweep shares it across a width segment.
float tmpS[2 * DIM_Y * MAX_GRID_X];

void decimate_rows()
{
    uint px = uint((DIM_INDEX(DIM_X) * 13 + gW) * 144);
    for (int pl = 0; pl < nplanes; ++pl)
    {
        for (int jx = 0; jx < gW; ++jx)
        {
            float pr[DIM_X];
            for (int x = 0; x < DIM_X; ++x)
                pr[x] = tb.pinv[px + uint(jx * DIM_X + x)];
            for (int y = 0; y < DIM_Y; ++y)
            {
                float a = 0.0;
                for (int x = 0; x < DIM_X; ++x)
                    a += pr[x] * getW(y * DIM_X + x, pl);
                tmpS[pl * (DIM_Y * MAX_GRID_X) + y * MAX_GRID_X + jx] = a;
            }
        }
    }
}
#endif

void decimate_ls()
{
    int n = gW * gH;
    edecim = 0.0;

    for (int j = 0; j < gW; ++j) gcx[j] = 0.0;
    for (int j = 0; j < gH; ++j) gcy[j] = 0.0;
    for (int s = 0; s < DIM_X; ++s)
    {
        float f = float(ax_f[s]) * (1.0 / 16.0);
        gcx[ax_j[s]] += (1.0 - f) * (1.0 - f);
        if (ax_f[s] > 0) gcx[ax_j[s] + 1] += f * f;
    }
    for (int s = 0; s < DIM_Y; ++s)
    {
        float f = float(ay_f[s]) * (1.0 / 16.0);
        gcy[ay_j[s]] += (1.0 - f) * (1.0 - f);
        if (ay_f[s] > 0) gcy[ay_j[s] + 1] += f * f;
    }
    glw[0] = pcount == 1 ? plw[0] : (pn[0] * plw[0] + pn[1] * plw[1]) * (1.0 / float(NTEX));
    glw[1] = plw[2];

    if (gW == DIM_X && gH == DIM_Y)
    {
        for (int pl = 0; pl < nplanes; ++pl)
            for (int t = 0; t < NTEX; ++t)
                GV(pl * n + t) = getW(t, pl);
        return;
    }

    uint px = uint((DIM_INDEX(DIM_X) * 13 + gW) * 144);
    uint py = uint((DIM_INDEX(DIM_Y) * 13 + gH) * 144);

    for (int pl = 0; pl < nplanes; ++pl)
    {
        int go = pl * n;
        int to = pl * NTEX;

#if PASS == 1
#define TMP(i) tmpS[pl * (DIM_Y * MAX_GRID_X) + (i)]
#else
        float tmp[DIM_Y * MAX_GRID_X];
#define TMP(i) tmp[i]
        for (int jx = 0; jx < gW; ++jx)
        {
            float pr[DIM_X];
            for (int x = 0; x < DIM_X; ++x)
                pr[x] = tb.pinv[px + uint(jx * DIM_X + x)];
            for (int y = 0; y < DIM_Y; ++y)
            {
                float a = 0.0;
                for (int x = 0; x < DIM_X; ++x)
                    a += pr[x] * getW(y * DIM_X + x, pl);
                TMP(y * MAX_GRID_X + jx) = a;
            }
        }
#endif
        for (int jy = 0; jy < gH; ++jy)
        {
            float pc[DIM_Y];
            for (int y = 0; y < DIM_Y; ++y)
                pc[y] = tb.pinv[py + uint(jy * DIM_Y + y)];
            for (int jx = 0; jx < gW; ++jx)
            {
                float a = 0.0;
                for (int y = 0; y < DIM_Y; ++y)
                    a += pc[y] * TMP(y * MAX_GRID_X + jx);
                GV(go + jy * gW + jx) = clamp(a, 0.0, 1.0);
            }
        }

#if PASS != 5
        for (int y = 0; y < DIM_Y; ++y)
        {
            int ft = ay_f[y];
            int r0 = go + ay_j[y] * gW;
            int r1 = go + min(ay_j[y] + 1, gH - 1) * gW;
            for (int x = 0; x < DIM_X; ++x)
            {
                int fs = ax_f[x];
                int c0 = ax_j[x];
                int c1 = min(c0 + 1, gW - 1);
                int w11 = (fs * ft + 8) >> 4;
                float v = float(16 - fs - ft + w11) * GV(r0 + c0) + float(fs - w11) * GV(r0 + c1) +
                          float(ft - w11) * GV(r1 + c0) + float(w11) * GV(r1 + c1);
                int t = y * DIM_X + x;
                float e = getW(t, pl) - v * (1.0 / 16.0);
                edecim += plw[pl * 2 + partOf(t)] * e * e;
            }
        }
#endif
    }
}

// ---------------------------------------------------------------------------
// Candidates
// ---------------------------------------------------------------------------

vec3 principal_direction(mat3 C, vec3 start)
{
    vec3 dir = start;
    float dl = dot(dir, dir);
    dir = dl > 1e-12 ? dir * inversesqrt(dl) : vec3(0.57735);
    for (int it = 0; it < 8; ++it)
    {
        vec3 nd = C * dir;
        float l = dot(nd, nd);
        if (l < 1e-12) break;
        dir = nd * inversesqrt(l);
    }
    if (dir.x + dir.y + dir.z < 0.0)
        dir = -dir;
    return dir;
}

void setup_partitioning(int seed)
{
    nplanes = 1;
    ccs = -1;
    if (seed < 0)
    {
        pcount = 1;
        for (int k = 0; k < MASK_WORDS; ++k)
            pmask[k] = 0u;
    }
    else
    {
        pcount = 2;
        uint base = (uint(SIZE_INDEX) * 1024u + uint(seed)) * uint(PART_STRIDE);
        for (int k = 0; k < MASK_WORDS; ++k)
            pmask[k] = tb.parts[base + uint(k)];
    }

    eperp = 0.0;
    for (int p = 0; p < pcount; ++p)
    {
        vec3 mean = vec3(0.0);
        float cnt = 0.0;
        for (int t = 0; t < NTEX; ++t)
        {
            if (partOf(t) != p) continue;
            mean += texc(t);
            cnt += 1.0;
        }
        pn[p] = cnt;
        if (cnt == 0.0)
        {
            pe0[p] = vec3(0.0);
            pe1[p] = vec3(0.0);
            continue;
        }
        mean /= cnt;

        mat3 C = mat3(0.0);
        for (int t = 0; t < NTEX; ++t)
        {
            if (partOf(t) != p) continue;
            vec3 d = texc(t) - mean;
            C += outerProduct(d, d);
        }
        vec3 dir = principal_direction(C, vec3(C[0][0], C[1][1], C[2][2]));

        float tmin = 1e30, tmax = -1e30;
        for (int t = 0; t < NTEX; ++t)
        {
            if (partOf(t) != p) continue;
            float s = dot(texc(t) - mean, dir);
            tmin = min(tmin, s);
            tmax = max(tmax, s);
        }
        float range = tmax - tmin;
        float lsq = range * range;
        for (int t = 0; t < NTEX; ++t)
        {
            if (partOf(t) != p) continue;
            vec3 d = texc(t) - mean;
            float s = dot(d, dir);
            wid[t] = range > 1e-6 ? (s - tmin) / range : 0.0;
            eperp += max(dot(d, d) - s * s, 0.0);
        }
        plw[p] = lsq;
        pe0[p] = mean + dir * tmin;
        pe1[p] = mean + dir * tmax;
    }
}

// One partition, channel ch on its own weight plane.
void setup_dual(int ch)
{
    pcount = 1;
    nplanes = 2;
    ccs = ch;
    for (int k = 0; k < MASK_WORDS; ++k)
        pmask[k] = 0u;
    pn[0] = float(NTEX);

    vec3 sel = vec3(1.0);
    sel[ch] = 0.0;

    vec3 mean = vec3(0.0);
    for (int t = 0; t < NTEX; ++t)
        mean += texc(t);
    mean /= float(NTEX);

    mat3 C = mat3(0.0);
    float cmin = 1e30, cmax = -1e30;
    for (int t = 0; t < NTEX; ++t)
    {
        vec3 d = (texc(t) - mean) * sel;
        C += outerProduct(d, d);
        cmin = min(cmin, texc(t)[ch]);
        cmax = max(cmax, texc(t)[ch]);
    }
    vec3 dir = principal_direction(C, vec3(C[0][0], C[1][1], C[2][2]) * sel);
    dir *= sel;

    float tmin = 1e30, tmax = -1e30;
    for (int t = 0; t < NTEX; ++t)
    {
        float s = dot(texc(t) - mean, dir);
        tmin = min(tmin, s);
        tmax = max(tmax, s);
    }
    float range = tmax - tmin;
    float crange = cmax - cmin;
    eperp = 0.0;
    for (int t = 0; t < NTEX; ++t)
    {
        vec3 d = (texc(t) - mean) * sel;
        float s = dot(d, dir);
        wid[t] = range > 1e-6 ? (s - tmin) / range : 0.0;
        wid[NTEX + t] = crange > 1e-6 ? (texc(t)[ch] - cmin) / crange : 0.0;
        eperp += max(dot(d, d) - s * s, 0.0);
    }
    plw[0] = range * range;
    plw[2] = crange * crange;
    pe0[0] = mean + dir * tmin;
    pe1[0] = mean + dir * tmax;
    pe0[0][ch] = cmin;
    pe1[0][ch] = cmax;
}

void setup_candidate(int code, int seeds[MAX_PART_CAND])
{
    if (code >= DUAL_BASE)
        setup_dual(code - DUAL_BASE);
    else
        setup_partitioning(code == 0 ? -1 : seeds[code - 1]);
}

float endpoint_quant_err(uint cq)
{
    float e8 = 0.0;
    float e9 = 0.0;
    bool ok9 = true;
    for (int p = 0; p < pcount; ++p)
    {
        vec3 a = clamp(pe0[p], 0.0, 255.0);
        vec3 b = clamp(pe1[p], 0.0, 255.0);
        ivec3 v0, v1, o0, o1;
        e8 += pn[p] * (1.0 / 3.0) * encode_rgb(a, b, cq, v0, v1, o0, o1);
        float d = encode_rgb_delta(a, b, cq, v0, v1, o0, o1);
        ok9 = ok9 && d >= 0.0;
        e9 += pn[p] * (1.0 / 3.0) * max(d, 0.0);
    }
    return ok9 ? min(e8, e9) : e8;
}

// ---------------------------------------------------------------------------
// Exact evaluation
// ---------------------------------------------------------------------------

int texel_S(int t, int pl)
{
    ivec4 idx, f;
    infill(t, idx, f);
    int o = pl * gW * gH;
    return f.x * wu[o + idx.x] + f.y * wu[o + idx.y] + f.z * wu[o + idx.z] + f.w * wu[o + idx.w];
}

float texel_err(int t, int P0, int P1)
{
    int p = partOf(t);
    ivec3 Pv = ivec3(P0);
    if (ccs >= 0)
        Pv[ccs] = P1;
    ivec3 c = (q0[p] * 257 * (64 - Pv) + q1[p] * 257 * Pv + 32) >> 6;
    vec3 d = vec3(c) * (1.0 / 257.0) - texc(t);
    return dot(d, d);
}

float total_err()
{
    float e = 0.0;
    for (int t = 0; t < NTEX; ++t)
        e += texel_err(t, getP(t, 0), getP(t, 1));
    return e;
}

void compute_all_P(uint wq)
{
    for (int j = 0; j < nplanes * gW * gH; ++j)
        wu[j] = int(wunq(wq, qi[j]));
    for (int pl = 0; pl < nplanes; ++pl)
        for (int t = 0; t < NTEX; ++t)
            setS(t, pl, texel_S(t, pl));
}

void least_squares_plane(int pl, int p, out vec3 e0, out vec3 e1)
{
    float saa = 0.0, sab = 0.0, sbb = 0.0, cnt = 0.0;
    vec3 ra = vec3(0.0), rb = vec3(0.0), mean = vec3(0.0);
    for (int t = 0; t < NTEX; ++t)
    {
        if (partOf(t) != p) continue;
        float w = float(getP(t, pl)) * (1.0 / 64.0);
        float iw = 1.0 - w;
        saa += iw * iw;
        sab += iw * w;
        sbb += w * w;
        ra += iw * texc(t);
        rb += w * texc(t);
        mean += texc(t);
        cnt += 1.0;
    }
    mean /= max(cnt, 1.0);
    float det = saa * sbb - sab * sab;
    if (abs(det) < 1e-4 * max(saa * sbb, 1e-6))
    {
        e0 = mean;
        e1 = mean;
    }
    else
    {
        float inv = 1.0 / det;
        e0 = clamp((ra * sbb - rb * sab) * inv, 0.0, 255.0);
        e1 = clamp((rb * saa - ra * sab) * inv, 0.0, 255.0);
    }
}

void least_squares_endpoints(out vec3 e0[2], out vec3 e1[2])
{
    e0[1] = vec3(0.0);
    e1[1] = vec3(0.0);
    for (int p = 0; p < pcount; ++p)
        least_squares_plane(0, p, e0[p], e1[p]);
    if (ccs >= 0)
    {
        vec3 a, b;
        least_squares_plane(1, 0, a, b);
        e0[0][ccs] = a[ccs];
        e1[0][ccs] = b[ccs];
    }
}

void consider(float E, uint mode, int seed, uint cq, uint wq)
{
    if (E >= bestE) return;
    bestE = E;
    bestMode = mode;
    bestSeed = seed;
    bestPc = pcount;
    bestPlanes = nplanes;
    bestCcs = ccs;
    bestCq = cq;
    bestWq = wq;
    bestGridN = gW * gH;
    for (int j = 0; j < nplanes * gW * gH; ++j)
        bestQi[j] = qi[j];
    bestR0[0] = r0[0]; bestR0[1] = r0[1];
    bestR1[0] = r1[0]; bestR1[1] = r1[1];
    bestCem = cemSel;
}


// Infill weight (of 16) of grid point (jx, jy) on texel (x, y); x, y within the point's range.
int grid_factor(int x, int y, int jx, int jy)
{
    int fs = ax_f[x], ft = ay_f[y];
    int w11 = (fs * ft + 8) >> 4;
    bool dx = jx != ax_j[x];
    bool dy = jy != ay_j[y];
    return dx ? (dy ? w11 : fs - w11) : (dy ? ft - w11 : 16 - fs - ft + w11);
}

// One downhill +-1 step per quantized grid weight: the sign of the error gradient over the
// affected texels picks the direction, then the exact error decides.
bool realign_gradient(uint wq)
{
    bool changed = false;
    int levels = int(WLEVELS[wq]);
    int n = gW * gH;
    for (int pl = 0; pl < nplanes; ++pl)
    for (int jy = 0; jy < gH; ++jy)
    for (int jx = 0; jx < gW; ++jx)
    {
        int j = pl * n + jx + jy * gW;
        int x0 = int(gx_range[jx] & 255u), x1 = int(gx_range[jx] >> 8);
)GLSL"
R"GLSL(        int y0 = int(gy_range[jy] & 255u), y1 = int(gy_range[jy] >> 8);

        float eOld = 0.0;
        float grad = 0.0;
        for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x)
        {
            int t = x + y * DIM_X;
            int p = partOf(t);
            int c0 = getP(t, 0), c1 = getP(t, 1);
            ivec3 Pv = ivec3(c0);
            if (ccs >= 0)
                Pv[ccs] = c1;
            ivec3 c = (q0[p] * 257 * (64 - Pv) + q1[p] * 257 * Pv + 32) >> 6;
            vec3 d = vec3(c) * (1.0 / 257.0) - texc(t);
            eOld += dot(d, d);
            vec3 slope = vec3(q1[p] - q0[p]);
            vec3 sel = vec3(1.0);
            if (ccs >= 0)
            {
                sel = vec3(pl == 1 ? 0.0 : 1.0);
                sel[ccs] = pl == 1 ? 1.0 : 0.0;
            }
            grad += float(grid_factor(x, y, jx, jy)) * dot(d * slope, sel);
        }
        if (grad == 0.0) continue;
        int cand = int(qi[j]) + (grad > 0.0 ? -1 : 1);
        if (cand < 0 || cand >= levels) continue;

        int dw = int(wunq(wq, uint(cand))) - wu[j];
        float eNew = 0.0;
        for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x)
        {
            int t = x + y * DIM_X;
            int np = (getS(t, pl) + grid_factor(x, y, jx, jy) * dw + 8) >> 4;
            int c0 = getP(t, 0), c1 = getP(t, 1);
            eNew += texel_err(t, pl == 0 ? np : c0, pl == 1 ? np : c1);
        }
        if (eNew < eOld)
        {
            for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x)
            {
                int t = x + y * DIM_X;
                setS(t, pl, getS(t, pl) + grid_factor(x, y, jx, jy) * dw);
            }
            qi[j] = uint(cand);
            wu[j] += dw;
            changed = true;
        }
    }
    return changed;
}

// Try +-1 steps on each quantized grid weight, keeping exact error improvements.
void select_endpoints(vec3 e0[2], vec3 e1[2], uint cq)
{
    ivec3 a0[2], a1[2], d0[2], d1[2];
    bool ok9 = true;
    for (int p = 0; p < pcount; ++p)
    {
        encode_rgb(e0[p], e1[p], cq, r0[p], r1[p], q0[p], q1[p]);
        ok9 = ok9 && encode_rgb_delta(e0[p], e1[p], cq, a0[p], a1[p], d0[p], d1[p]) >= 0.0;
    }
    cemSel = CEM_RGB_DIRECT;
    if (!ok9)
        return;

    float e8 = total_err();
    ivec3 s0[2], s1[2], sr0[2], sr1[2];
    for (int p = 0; p < pcount; ++p)
    {
        s0[p] = q0[p]; s1[p] = q1[p]; sr0[p] = r0[p]; sr1[p] = r1[p];
        q0[p] = d0[p]; q1[p] = d1[p]; r0[p] = a0[p]; r1[p] = a1[p];
    }
    if (total_err() < e8)
    {
        cemSel = CEM_RGB_DELTA;
        return;
    }
    for (int p = 0; p < pcount; ++p)
    {
        q0[p] = s0[p]; q1[p] = s1[p]; r0[p] = sr0[p]; r1[p] = sr1[p];
    }
}

void refine_candidate(uint mode, int seed, uint cq, uint wq, int iters)
{
    int n = nplanes * gW * gH;
    for (int j = 0; j < n; ++j)
        qi[j] = quant_weight(GV(j), wq);
    compute_all_P(wq);

    // e0: skip weight realign (LS + ordered endpoints already carry most quality).
    uint eff = min(u.effort & 15u, 3u);
    int passes = (eff == 0u) ? 0 : (1 + int(eff) / 2);
#ifdef TUNE_NOREALIGN
    passes = 0;
#endif
#ifdef TUNE_REALIGN
    passes = 1 + int(eff) / 2;
#endif
    for (int it = 0; it < iters; ++it)
    {
        vec3 e0[2], e1[2];
        least_squares_endpoints(e0, e1);

        if (pcount == 1 && (e0[0].x + e0[0].y + e0[0].z) > (e1[0].x + e1[0].y + e1[0].z))
        {
            vec3 tmp = e0[0]; e0[0] = e1[0]; e1[0] = tmp;
            uint top = WLEVELS[wq] - 1u;
            for (int j = 0; j < n; ++j)
                qi[j] = top - qi[j];
            compute_all_P(wq);
        }

        select_endpoints(e0, e1, cq);
        consider(total_err(), mode, seed, cq, wq);

        bool any = false;
        for (int r = 0; r < passes; ++r)
        {
            if (!realign_gradient(wq)) break;
            any = true;
        }
        if (!any) break;
        consider(total_err(), mode, seed, cq, wq);
    }
}

// ---------------------------------------------------------------------------
// Partition candidate selection (k-means + mismatch ranking, astcenc style)
// ---------------------------------------------------------------------------

int find_partition_candidates(int K, out int seeds[MAX_PART_CAND])
{
    for (int i = 0; i < MAX_PART_CAND; ++i)
        seeds[i] = -1;
    if (K <= 0) return 0;

    vec3 mean = vec3(0.0);
    for (int t = 0; t < NTEX; ++t)
        mean += texc(t);
    mean /= float(NTEX);

    int i0 = 0;
    float dmax = -1.0;
    for (int t = 0; t < NTEX; ++t)
    {
        vec3 d = texc(t) - mean;
        float l = dot(d, d);
        if (l > dmax) { dmax = l; i0 = t; }
    }
    vec3 c0 = texc(i0);
    int i1 = 0;
    dmax = -1.0;
    for (int t = 0; t < NTEX; ++t)
    {
        vec3 d = texc(t) - c0;
        float l = dot(d, d);
        if (l > dmax) { dmax = l; i1 = t; }
    }
    vec3 c1 = texc(i1);
    if (dmax < 1e-6) return 0;

    uint amask[MASK_WORDS];
    for (int it = 0; it < 4; ++it)
    {
        for (int k = 0; k < MASK_WORDS; ++k)
            amask[k] = 0u;
        vec3 s0 = vec3(0.0), s1 = vec3(0.0);
        float n0 = 0.0, n1 = 0.0;
        for (int t = 0; t < NTEX; ++t)
        {
            vec3 d0 = texc(t) - c0;
            vec3 d1 = texc(t) - c1;
            if (dot(d1, d1) < dot(d0, d0))
            {
                amask[t >> 5] |= 1u << uint(t & 31);
                s1 += texc(t);
                n1 += 1.0;
            }
            else
            {
                s0 += texc(t);
                n0 += 1.0;
            }
        }
        if (n0 > 0.0) c0 = s0 / n0;
        if (n1 > 0.0) c1 = s1 / n1;
    }

    int mm[MAX_PART_CAND];
    int found = 0;
    for (int s = 0; s < 1024; ++s)
    {
        uint base = (uint(SIZE_INDEX) * 1024u + uint(s)) * uint(PART_STRIDE);
        if ((tb.parts[base + 7u] & 1u) == 0u) continue;
        int m = 0;
        for (int k = 0; k < MASK_WORDS; ++k)
            m += bitCount(amask[k] ^ tb.parts[base + uint(k)]);
        m = min(m, NTEX - m);
        if (found == K && m >= mm[K - 1]) continue;
        int pos = (found < K) ? found : K - 1;
        while (pos > 0 && mm[pos - 1] > m)
        {
            mm[pos] = mm[pos - 1];
            seeds[pos] = seeds[pos - 1];
            --pos;
        }
        mm[pos] = m;
        seeds[pos] = s;
        if (found < K) ++found;
    }
    return found;
}

// ---------------------------------------------------------------------------
// Bit packing
// ---------------------------------------------------------------------------

void put_bits(inout uvec4 b, uint pos, uint value, uint n)
{
    if (n == 0u) return;
    value &= (n >= 32u) ? 0xFFFFFFFFu : ((1u << n) - 1u);
    uint w = pos >> 5;
    uint s = pos & 31u;
    if (w < 4u) b[w] |= value << s;
    if (s != 0u && s + n > 32u && w + 1u < 4u) b[w + 1u] |= value >> (32u - s);
}

uint encode_ise(uint q, uint count, inout uvec4 b, uint pos)
{
    uint bits = BTQ_BITS[q];
    uint mask = (1u << bits) - 1u;
    if (BTQ_TRITS[q] != 0u)
    {
        const uint TB[5] = uint[5](2u, 2u, 1u, 2u, 1u);
        const uint TS[5] = uint[5](0u, 2u, 4u, 5u, 7u);
        for (uint i = 0u; i < count; i += 5u)
        {
            uint tt[5];
            uint mm[5];
            for (uint k = 0u; k < 5u; ++k)
            {
                uint v = (i + k < count) ? encVals[i + k] : 0u;
                tt[k] = v >> bits;
                mm[k] = v & mask;
            }
            uint T = tb.trits[tt[4] * 81u + tt[3] * 27u + tt[2] * 9u + tt[1] * 3u + tt[0]];
            for (uint k = 0u; k < 5u; ++k)
            {
                if (i + k >= count) break;
                put_bits(b, pos, mm[k], bits); pos += bits;
                put_bits(b, pos, (T >> TS[k]) & ((1u << TB[k]) - 1u), TB[k]); pos += TB[k];
            }
        }
    }
    else if (BTQ_QUINTS[q] != 0u)
    {
        const uint QB[3] = uint[3](3u, 2u, 2u);
        const uint QS[3] = uint[3](0u, 3u, 5u);
        for (uint i = 0u; i < count; i += 3u)
        {
            uint qq[3];
            uint mm[3];
            for (uint k = 0u; k < 3u; ++k)
            {
                uint v = (i + k < count) ? encVals[i + k] : 0u;
                qq[k] = v >> bits;
                mm[k] = v & mask;
            }
            uint Q = tb.quints[qq[2] * 25u + qq[1] * 5u + qq[0]];
            for (uint k = 0u; k < 3u; ++k)
            {
                if (i + k >= count) break;
                put_bits(b, pos, mm[k], bits); pos += bits;
                put_bits(b, pos, (Q >> QS[k]) & ((1u << QB[k]) - 1u), QB[k]); pos += QB[k];
            }
        }
    }
    else
    {
        for (uint i = 0u; i < count; ++i)
        {
            put_bits(b, pos, encVals[i], bits);
            pos += bits;
        }
    }
    return pos;
}

uvec4 pack_best()
{
    uvec4 blk = uvec4(0u);
    put_bits(blk, 0u, bestMode, 11u);
    uint pos;
    if (bestPc == 1)
    {
        put_bits(blk, 11u, 0u, 2u);
        put_bits(blk, 13u, bestCem, 4u);
        pos = 17u;
    }
    else
    {
        put_bits(blk, 11u, 1u, 2u);
        put_bits(blk, 13u, uint(bestSeed), 10u);
        put_bits(blk, 23u, bestCem << 2, 6u);
        pos = 29u;
    }

    uint cbase = (bestCq - 4u) * 256u;
    for (int p = 0; p < bestPc; ++p)
    {
        uint o = uint(p) * 6u;
        encVals[o + 0u] = tb.c_scr[cbase + uint(bestR0[p].x)];
        encVals[o + 1u] = tb.c_scr[cbase + uint(bestR1[p].x)];
        encVals[o + 2u] = tb.c_scr[cbase + uint(bestR0[p].y)];
        encVals[o + 3u] = tb.c_scr[cbase + uint(bestR1[p].y)];
        encVals[o + 4u] = tb.c_scr[cbase + uint(bestR0[p].z)];
        encVals[o + 5u] = tb.c_scr[cbase + uint(bestR1[p].z)];
    }
    encode_ise(bestCq, uint(bestPc) * 6u, blk, pos);

    uint count = uint(bestGridN * bestPlanes);
    for (int j = 0; j < bestGridN; ++j)
        for (int pl = 0; pl < bestPlanes; ++pl)
            encVals[j * bestPlanes + pl] = tb.w_scr[bestWq * 32u + bestQi[pl * bestGridN + j]];
    uvec4 wb = uvec4(0u);
    uint wbits = encode_ise(bestWq, count, wb, 0u);
    blk |= uvec4(bitfieldReverse(wb.w), bitfieldReverse(wb.z), bitfieldReverse(wb.y), bitfieldReverse(wb.x));

    if (bestPlanes == 2)
        put_bits(blk, 128u - wbits - 2u, uint(bestCcs), 2u);
    return blk;
}

// ---------------------------------------------------------------------------

void load_block(uint bx, uint by)
{
    for (int k = 0; k < NTEX; ++k)
    {
        int y = k / DIM_X;
        int x = k - y * DIM_X;
        ivec2 pp = ivec2(int(bx) * DIM_X + x, int(by) * DIM_Y + y);
        pp = clamp(pp, ivec2(0), ivec2(int(u.width) - 1, int(u.height) - 1));
        uvec3 c = uvec3(clamp(texelFetch(uSrc, pp, 0).rgb, 0.0, 1.0) * 255.0 + 0.5);
        texp[k] = c.r | (c.g << 8) | (c.b << 16);
    }
}

// LDR void-extent / constant-color (coords = all 1s). UNORM16 = byte-replicated 8-bit.
uvec4 pack_void_extent_ldr(uint r, uint g, uint b, uint a)
{
    uint r16 = r | (r << 8);
    uint g16 = g | (g << 8);
    uint b16 = b | (b << 8);
    uint a16 = a | (a << 8);
    return uvec4(0xFFFFFDFCu, 0xFFFFFFFFu, r16 | (g16 << 16), b16 | (a16 << 16));
}

bool block_is_constant(out uint rgb8)
{
    uint c0 = texp[0];
    for (int i = 1; i < NTEX; ++i)
        if (texp[i] != c0)
            return false;
    rgb8 = c0;
    return true;
}

// Candidate word: 0 = 1 partition, 1 + seed = 2 partitions, 0x800 | ch = dual plane; mode index << 12.
uint candidate_word(int code, int seeds[MAX_PART_CAND])
{
    if (code == 0) return 0u;
    if (code >= DUAL_BASE) return 0x800u | uint(code - DUAL_BASE);
    return 1u + uint(seeds[code - 1]);
}

uint mode_cq(uvec4 md)
{
    return (pcount == 1) ? (md.w & 255u) : ((md.w >> 8) & 255u);
}

void write_record(uint slot, uint li, uint kind)
{
    recs[rec_index(slot, F_KIND, li)] = kind;
    if (kind == KIND_NONE)
        return;
    recs[rec_index(slot, F_EPERP, li)] = floatBitsToUint(eperp);
    for (int k = 0; k < 3; ++k)
        recs[rec_index(slot, uint(F_PLW + k), li)] = floatBitsToUint(plw[k]);
    for (int k = 0; k < 2; ++k)
        recs[rec_index(slot, uint(F_PN + k), li)] = floatBitsToUint(pn[k]);
    recs[rec_index(slot, F_SHAPE, li)] = uint(pcount) | (uint(nplanes) << 4);
    for (int q = 0; q < 17; ++q)
        recs[rec_index(slot, uint(F_EPERR + q), li)] = floatBitsToUint(endpoint_quant_err(uint(q + 4)));
    for (int k = 0; k < MASK_WORDS; ++k)
        recs[rec_index(slot, uint(F_MASK + k), li)] = pmask[k];
    for (int t = 0; t < NTEX; ++t)
    {
        uint w0 = uint(clamp(wid[t], 0.0, 1.0) * 65535.0 + 0.5);
        uint w1 = nplanes == 2 ? uint(clamp(wid[NTEX + t], 0.0, 1.0) * 65535.0 + 0.5) : 0u;
        recs[rec_index(slot, uint(F_WID + t), li)] = w0 | (w1 << 16);
    }
}

uint partial_index(uint slot, uint group, uint rank, uint li)
{
    return ((slot * u.groups + group) * u.ntop + rank) * u.blockCount + li;
}

uint cand_key(uint cw)
{
    uvec4 md = tb.modes[uint(SIZE_INDEX) * uint(MODES_PER_SIZE) + (cw >> 12)];
    uint kind = cw & 0xFFFu;
    uint type = kind == 0u ? 0u : (kind >= 0x800u ? 1u : 2u);
    return type * 121u + ((md.y & 255u) - 2u) * 11u + (((md.y >> 8) & 255u) - 2u);
}

void main()
{
    uint effort = min(u.effort & 15u, 3u);
    const int KPART[4] = int[4](0, 2, 4, 8);
    uint mbase = uint(SIZE_INDEX) * uint(MODES_PER_SIZE);

#if PASS == 3
    // Scan: bin counts -> offsets; reset the counts for the next chunk.
    if (gl_GlobalInvocationID.x != 0u) return;
    uint sum = 0u;
    for (uint k = 0u; k < uint(NKEYS); ++k)
    {
        uint c = bins[k];
        bins[k] = 0u;
        bins[uint(NKEYS) + k] = sum;
        sum += c;
    }
    bins[2u * uint(NKEYS)] = sum;
    return;
    uint li = 0u;       // unreachable; keeps the shared tail below well-formed
#elif PASS == 4
    // Scatter ranked candidates into shape order.
    uint item = gl_GlobalInvocationID.x;
    if (item >= u.ntop * u.blockCount) return;
    uint cw = cands[item];
    if (cw == 0xFFFFFFFFu)
    {
        results[item].e = 1e30;
        return;
    }
    order[atomicAdd(bins[uint(NKEYS) + cand_key(cw)], 1u)] = item;
    return;
    uint li = 0u;
#elif PASS == 5
    // Refine one ranked candidate exactly.
#ifdef TUNE_DIRECT_REFINE
    // ntop==1: refine in candidate-buffer order (skip counting-sort).
    uint item = gl_GlobalInvocationID.x;
    if (item >= u.ntop * u.blockCount) return;
    uint li = item % u.blockCount;
#else
    // Shape-sorted order for better refine coherence when ntop>1.
)GLSL"
R"GLSL(    uint pos = gl_GlobalInvocationID.x;
    if (pos >= bins[2u * uint(NKEYS)]) return;
    uint item = order[pos];
    uint li = item % u.blockCount;
#endif
#else
    uint li = gl_GlobalInvocationID.x;
    if (li >= u.blockCount) return;
#endif
    uint blockID = u.blockBase + li;
    uint bx = blockID % u.blocksX;
    uint by = blockID / u.blocksX;

#if PASS == 0
    // Setup: candidate records. Slots: 0 = 1 partition, 1..KPART = 2-partition seeds, then dual plane.
    load_block(bx, by);
    {
        uint solidRgb;
        if (block_is_constant(solidRgb))
        {
            // Skip partition/dual setup — select pass emits void-extent.
            for (uint slot = 0u; slot < u.slots; ++slot)
                write_record(slot, li, KIND_NONE);
            return;
        }
    }
    int seeds[MAX_PART_CAND];
    int nseeds = find_partition_candidates(KPART[effort], seeds);

#ifdef TUNE_DUAL_ONLY
    if (effort == 0u)
    {
        int bestCh = 0;
        float bestPerp = 1e30;
        for (int ch = 0; ch < 3; ++ch)
        {
            setup_dual(ch);
            if (eperp < bestPerp)
            {
                bestPerp = eperp;
                bestCh = ch;
            }
        }
        if (bestCh != 2)
            setup_dual(bestCh);
        write_record(0u, li, 0x800u | uint(bestCh));
        return;
    }
#endif
    setup_partitioning(-1);
    write_record(0u, li, 0u);
    for (int k = 0; k < KPART[effort]; ++k)
    {
        uint slot = uint(1 + k);
        if (k < nseeds)
        {
            setup_partitioning(seeds[k]);
            write_record(slot, li, 1u + uint(seeds[k]));
        }
        else
            write_record(slot, li, KIND_NONE);
    }
    uint dslot = uint(1 + KPART[effort]);
    // Dual plane slots: e0/e1=1 (best channel), e2/e3=all 3.
    // TUNE_NODUAL drops dual at e0 for speed A/B (large PSNR hit on photos).
    const int KDUAL[4] = int[4](1, 1, 3, 3);
#ifdef TUNE_NODUAL
    int ndual = (effort == 0u) ? 0 : KDUAL[effort];
#else
    int ndual = KDUAL[effort];
#endif
    if (ndual == 1)
    {
        // Rank dual channels by setup eperp (plane fit residual); keep best.
        int bestCh = 0;
        float bestPerp = 1e30;
        for (int ch = 0; ch < 3; ++ch)
        {
            setup_dual(ch);
            if (eperp < bestPerp)
            {
                bestPerp = eperp;
                bestCh = ch;
            }
        }
        // Re-run only if the winner wasn't the last channel (already resident).
        if (bestCh != 2)
            setup_dual(bestCh);
        write_record(dslot, li, 0x800u | uint(bestCh));
    }
    else if (ndual >= 3)
    {
        for (int ch = 0; ch < 3; ++ch)
        {
            setup_dual(ch);
            write_record(dslot + uint(ch), li, 0x800u | uint(ch));
        }
    }

#elif PASS == 1
    // Sweep: one grid group of one candidate; keep the local top-N estimates.
    // astcenc block mode usage percentile cutoff (x10000), per effort.
    // e0: 9000 keeps common modes (~46 of 113) — big sweep win, ~0.1–0.3 dB hit vs 10000.
    const uint CUTOFF[4] = uint[4](9000u, 10000u, 10000u, 10000u);
    uint cutoff = CUTOFF[effort];
#ifdef TUNE_CUTOFF
    cutoff = TUNE_CUTOFF;
#endif
    uint slot = gl_GlobalInvocationID.z;
    uint group = gl_GlobalInvocationID.y;
    int maxTop = int(u.ntop);
    float topE[MAX_TOP];
    int topM[MAX_TOP];
    int ntop = 0;

    if (recs[rec_index(slot, F_KIND, li)] != KIND_NONE)
    {
        recSlot = slot;
        recLi = li;
        eperp = uintBitsToFloat(recs[rec_index(slot, F_EPERP, li)]);
        for (int k = 0; k < 3; ++k)
            plw[k] = uintBitsToFloat(recs[rec_index(slot, uint(F_PLW + k), li)]);
        for (int k = 0; k < 2; ++k)
            pn[k] = uintBitsToFloat(recs[rec_index(slot, uint(F_PN + k), li)]);
        uint shape = recs[rec_index(slot, F_SHAPE, li)];
        pcount = int(shape & 15u);
        nplanes = int(shape >> 4);
        for (int k = 0; k < MASK_WORDS; ++k)
            pmask[k] = recs[rec_index(slot, uint(F_MASK + k), li)];

        uint list = uint(SIZE_INDEX) * 2u + uint(nplanes - 1);
        uint ngrids = tb.grid_count[list];
        // groups==1: one thread walks every legal grid. Splitting one thread per
        // grid width re-read the mode list once per width; the block count already
        // fills the GPU. ASTC_ARM_GROUPS restores the split.
        uint segW = group + 2u;
        bool allWidths = (u.groups <= 1u);
        if (allWidths || segW <= uint(DIM_X))
        {
        int rowW = -1;
        for (uint gi = 0u; gi < ngrids; ++gi)
        {
            uvec2 gd = tb.grids[list * uint(MAX_GRIDS) + gi];
            uint gw = gd.y & 255u;
            if (!allWidths && gw != segW) continue;
            if ((gd.y >> 16) > cutoff) continue;
            uint gh = (gd.y >> 8) & 255u;
            if (gw > uint(DIM_X) || gh > uint(DIM_Y)) continue;
            setup_grid(int(gw), int(gh));
            if (rowW != int(gw))
            {
                decimate_rows();
                rowW = int(gw);
            }
            decimate_ls();
            float base = eperp + edecim;
            // Weight-quant and endpoint errors are >= 0, so a grid whose infill
            // residual already loses cannot host the winning mode.
            if (ntop == maxTop && base >= topE[0]) continue;
            uint m0 = gd.x & 0xFFFFu;
            uint m1 = m0 + (gd.x >> 16);

            // Weight quantization error for every quant level used by this grid, one pass over g.
            uint qmask = 0u;
            for (uint m = m0; m < m1; ++m)
            {
                uvec4 md = tb.modes[mbase + m];
                if ((md.w >> 16) <= cutoff)
                    qmask |= 1u << (md.z & 255u);
            }
            float eqL[12];
            [[unroll]] for (int q = 0; q < 12; ++q)
                eqL[q] = 0.0;
            for (int pl = 0; pl < nplanes; ++pl)
            {
                int j = pl * gW * gH;
                for (int jy = 0; jy < gH; ++jy)
                {
                    float rowL[12];
                    [[unroll]] for (int q = 0; q < 12; ++q)
                        rowL[q] = 0.0;
                    for (int jx = 0; jx < gW; ++jx, ++j)
                    {
                        float v = GV(j);
                        float c = gcx[jx];
                        [[unroll]] for (int q = 0; q < 12; ++q)
                        {
                            if ((qmask & (1u << q)) == 0u) continue;
                            float d = v - float(wunq(uint(q), uint(v * float(WLEVELS[q] - 1u) + 0.5))) * (1.0 / 64.0);
                            rowL[q] += c * d * d;
                        }
                    }
                    float wy = glw[pl] * gcy[jy];
                    [[unroll]] for (int q = 0; q < 12; ++q)
                        eqL[q] += wy * rowL[q];
                }
            }

            for (uint m = m0; m < m1; ++m)
            {
                uvec4 md = tb.modes[mbase + m];
                uint cq = mode_cq(md);
                if (cq == 255u || (md.w >> 16) > cutoff) continue;
                uint wq = md.z & 255u;
                float eq = 0.0;
                [[unroll]] for (int q = 0; q < 12; ++q)
                    eq = uint(q) == wq ? eqL[q] : eq;
                float E = base + eq + uintBitsToFloat(recs[rec_index(slot, F_EPERR + cq - 4u, li)]);

                if (ntop == maxTop && E >= topE[maxTop - 1]) continue;
                int pos = (ntop < maxTop) ? ntop : maxTop - 1;
                while (pos > 0 && topE[pos - 1] > E)
                {
                    topE[pos] = topE[pos - 1];
                    topM[pos] = topM[pos - 1];
                    --pos;
                }
                topE[pos] = E;
                topM[pos] = int(m);
                if (ntop < maxTop) ++ntop;
            }
        }
        }
    }
    for (int i = 0; i < maxTop; ++i)
        partial[partial_index(slot, group, uint(i), li)] = i < ntop ? uvec2(floatBitsToUint(topE[i]), uint(topM[i])) : uvec2(floatBitsToUint(1e30), 0u);

#elif PASS == 2
    // Rank: merge the sweep results into the global top-N candidate words.
    uint nslots = u.slots;
    int maxTop = int(u.ntop);
    float topE[MAX_TOP];
    uint topW[MAX_TOP];
    int ntop = 0;
    for (uint slot = 0u; slot < nslots; ++slot)
    {
        uint kind = recs[rec_index(slot, F_KIND, li)];
        if (kind == KIND_NONE) continue;
        for (uint group = 0u; group < u.groups; ++group)
            for (uint r = 0u; r < u.ntop; ++r)
            {
                uvec2 pe = partial[partial_index(slot, group, r, li)];
                float E = uintBitsToFloat(pe.x);
                if (E >= 1e30) break;
                if (ntop == maxTop && E >= topE[maxTop - 1]) break;
                int pos = (ntop < maxTop) ? ntop : maxTop - 1;
                while (pos > 0 && topE[pos - 1] > E)
                {
                    topE[pos] = topE[pos - 1];
                    topW[pos] = topW[pos - 1];
                    --pos;
                }
                topE[pos] = E;
                topW[pos] = kind | (pe.y << 12);
                if (ntop < maxTop) ++ntop;
            }
    }
    for (int i = 0; i < maxTop; ++i)
    {
        uint cw = i < ntop ? topW[i] : 0xFFFFFFFFu;
        cands[uint(i) * u.blockCount + li] = cw;
#ifndef TUNE_DIRECT_REFINE
        if (i < ntop)
            atomicAdd(bins[cand_key(cw)], 1u);
#endif
    }

#elif PASS == 5
    uint slot = item;
    uint cw = cands[slot];
    if (cw == 0xFFFFFFFFu)
    {
        results[slot].e = 1e30;
        return;
    }
    load_block(bx, by);
    uint kind = cw & 0xFFFu;
    int seed = -1;
    // Ideal weights and the plane fit were stored in pass 0. Reloading them
    // skips a second PCA / dual-plane fit (the whole setup pass's job).
    uint recSlotFound = 0u;
    for (uint s = 0u; s < u.slots; ++s)
    {
        if (recs[rec_index(s, F_KIND, li)] == kind)
        {
            recSlotFound = s;
            break;
        }
    }
    recSlot = recSlotFound;
    recLi = li;
    eperp = uintBitsToFloat(recs[rec_index(recSlot, F_EPERP, li)]);
    for (int k = 0; k < 3; ++k)
        plw[k] = uintBitsToFloat(recs[rec_index(recSlot, uint(F_PLW + k), li)]);
    for (int k = 0; k < 2; ++k)
        pn[k] = uintBitsToFloat(recs[rec_index(recSlot, uint(F_PN + k), li)]);
    uint shape = recs[rec_index(recSlot, F_SHAPE, li)];
    pcount = int(shape & 15u);
    nplanes = int(shape >> 4);
    for (int k = 0; k < MASK_WORDS; ++k)
        pmask[k] = recs[rec_index(recSlot, uint(F_MASK + k), li)];
    for (int t = 0; t < NTEX; ++t)
    {
        uint v = recs[rec_index(recSlot, uint(F_WID + t), li)];
        wid[t] = float(v & 0xFFFFu) * (1.0 / 65535.0);
        wid[NTEX + t] = float(v >> 16) * (1.0 / 65535.0);
    }
    if (kind >= 0x800u)
        ccs = int(kind & 3u);
    else
    {
        ccs = -1;
        seed = int(kind) - 1;
    }
    const int ITERS[4] = int[4](1, 2, 3, 3);
    uvec4 md = tb.modes[mbase + (cw >> 12)];
    bestE = 1e30;
    setup_grid(int(md.y & 255u), int(md.y >> 8));
    decimate_ls();
    refine_candidate(md.x, seed, mode_cq(md), md.z & 255u, ITERS[effort]);
    results[slot].blk = pack_best();
    results[slot].e = bestE;

#else
    // Select the best refined encoding (or LDR void-extent for solid blocks).
    load_block(bx, by);
    uint solidRgb;
    if (block_is_constant(solidRgb))
    {
        blocks[blockID] = pack_void_extent_ldr(
            solidRgb & 255u, (solidRgb >> 8) & 255u, solidRgb >> 16, 255u);
        if ((u.effort & 16u) != 0u)
            dbg[blockID] = 0.0;
        return;
    }
    float e = 1e30;
    uvec4 blk = uvec4(0u);
    for (uint i = 0u; i < u.ntop; ++i)
    {
        uint slot = i * u.blockCount + li;
        if (results[slot].e < e)
        {
            e = results[slot].e;
            blk = results[slot].blk;
        }
    }
    blocks[blockID] = blk;
    if ((u.effort & 16u) != 0u)
        dbg[blockID] = e;
#endif
}

)GLSL"
    ;

    struct PushConstants
    {
        u32 width;
        u32 height;
        u32 blocksX;
        u32 effort;
        u32 ntop;
        u32 blockBase;
        u32 blockCount;
        u32 groups;
        u32 slots;
    };

    // Ranked candidates refined per block, by effort (pass 1 runs one invocation per rank).
    // e0: ntop=1 is ~2× faster than 3 at ~−0.1 dB on mango1; raise via ASTC_ARM_NTOP.
    static const u32 kTopCount[4] = { 1, 4, 6, 10 };

    // Candidate slots per block by effort: 1 partition, 2-partition seeds, dual plane.
    // Slots: 1p + KPART 2p seeds + dual planes. e0 keeps one dual (best channel).
    static const u32 kSlotCount[4] = { 1 + 0 + 1, 1 + 2 + 1, 1 + 4 + 3, 1 + 8 + 3 };

    // Sweep assigns one group per grid width (segW = group + 2), covering widths 2..min(bw,12).

    // Scratch memory budget per chunk of blocks.
    constexpr u64 kChunkBytes = 256ull << 20;

    static const int kSizes[AstcArmCompute::kSizeCount][2] = {
        {4,4},{5,4},{5,5},{6,5},{6,6},{8,5},{8,6},{8,8},
        {10,5},{10,6},{10,8},{10,10},{12,10},{12,12}
    };

// BEGIN astc-arm-tables
// Generated from ARM astc-encoder tables (Apache-2.0). See info/LICENSE-ASTC.md.
// Do not edit by hand.

static const u8 kWeightUnquant[384] =
{
        0, 64, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 32, 64, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 21, 43, 64, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 16, 32, 48, 64, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 12, 25, 39, 52, 64, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 9, 18, 27, 37, 46, 55, 64, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 7, 14, 21, 28, 36, 43, 50, 57, 64, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 5, 11, 17, 23, 28, 36, 41, 47, 53, 59, 64, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 4, 8, 12, 17, 21, 25, 29, 35, 39, 43, 47, 52, 56, 60, 64,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 3, 6, 9, 13, 16, 19, 23, 26, 29, 35, 38, 41, 45, 48, 51,
        55, 58, 61, 64, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 2, 5, 8, 11, 13, 16, 19, 22, 24, 27, 30, 34, 37, 40, 42,
        45, 48, 51, 53, 56, 59, 62, 64, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30,
        34, 36, 38, 40, 42, 44, 46, 48, 50, 52, 54, 56, 58, 60, 62, 64,
};

static const u8 kWeightScramble[384] =
{
        0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 1, 2, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 1, 2, 3, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 2, 4, 5, 3, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 1, 2, 3, 4, 5, 6, 7, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 2, 4, 6, 8, 9, 7, 5, 3, 1, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 4, 8, 2, 6, 10, 11, 7, 3, 9, 5, 1, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 4, 8, 12, 16, 2, 6, 10, 14, 18, 19, 15, 11, 7, 3, 17,
        13, 9, 5, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 8, 16, 2, 10, 18, 4, 12, 20, 6, 14, 22, 23, 15, 7, 21,
        13, 5, 19, 11, 3, 17, 9, 1, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
        16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
};

static const u8 kColorUnquantToUquant[8704] =
{
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51,
        51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51,
        51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51,
        51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51,
        51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51,
        51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51,
        51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 102, 102, 102, 102, 102, 102,
        102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102,
        102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102,
        102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102,
        102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102,
        102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102,
        102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102,
        153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153,
        153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153,
        153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153,
        153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153,
        153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153,
        153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153,
        153, 153, 153, 153, 153, 153, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204,
        204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204,
        204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204,
        204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204,
        204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204,
        204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204,
        204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 255, 255, 255, 255,
        255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
        255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
        255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36,
        36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36,
        36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36,
        36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36,
        36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 36, 73, 73,
        73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73,
        73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73,
        73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73,
        73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73, 73,
        73, 73, 73, 73, 73, 73, 73, 109, 109, 109, 109, 109, 109, 109, 109, 109,
        109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109,
        109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109,
        109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109,
        109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109, 109,
        146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146,
        146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146,
        146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146,
        146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146,
        146, 146, 146, 146, 146, 146, 146, 146, 146, 182, 182, 182, 182, 182, 182, 182,
        182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182,
        182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182,
        182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182,
        182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182, 182,
        182, 182, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219,
        219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219,
        219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219,
        219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219,
        219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 219, 255, 255, 255, 255, 255,
        255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
        255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 28, 28, 28,
        28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28,
        28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28,
        28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28,
        28, 28, 28, 28, 28, 56, 56, 56, 56, 56, 56, 56, 56, 56, 56, 56,
        56, 56, 56, 56, 56, 56, 56, 56, 56, 56, 56, 56, 56, 56, 56, 56,
        56, 56, 56, 56, 56, 56, 56, 56, 56, 56, 56, 56, 56, 56, 56, 56,
        56, 56, 56, 56, 56, 56, 56, 56, 56, 56, 56, 56, 56, 84, 84, 84,
        84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84,
        84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84,
        84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84,
        84, 84, 84, 84, 84, 84, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113,
        113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113,
        113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113,
        113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113, 113,
        142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142,
        142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142,
        142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 142,
        142, 142, 142, 142, 142, 142, 142, 142, 142, 142, 171, 171, 171, 171, 171, 171,
        171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171,
        171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171,
        171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171,
        171, 171, 171, 199, 199, 199, 199, 199, 199, 199, 199, 199, 199, 199, 199, 199,
        199, 199, 199, 199, 199, 199, 199, 199, 199, 199, 199, 199, 199, 199, 199, 199,
        199, 199, 199, 199, 199, 199, 199, 199, 199, 199, 199, 199, 199, 199, 199, 199,
        199, 199, 199, 199, 199, 199, 199, 199, 199, 199, 199, 227, 227, 227, 227, 227,
        227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227,
        227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227,
        227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227, 227,
        227, 227, 227, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
        255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 23, 23, 23, 23, 23, 23, 23, 23,
        23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23,
        23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23,
        23, 23, 23, 23, 23, 23, 46, 46, 46, 46, 46, 46, 46, 46, 46, 46,
        46, 46, 46, 46, 46, 46, 46, 46, 46, 46, 46, 46, 46, 46, 46, 46,
        46, 46, 46, 46, 46, 46, 46, 46, 46, 46, 46, 46, 46, 46, 46, 46,
        46, 46, 46, 46, 69, 69, 69, 69, 69, 69, 69, 69, 69, 69, 69, 69,
        69, 69, 69, 69, 69, 69, 69, 69, 69, 69, 69, 69, 69, 69, 69, 69,
        69, 69, 69, 69, 69, 69, 69, 69, 69, 69, 69, 69, 69, 69, 69, 69,
        69, 69, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92,
        92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92,
        92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92,
        92, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116,
        116, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116,
        116, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116, 116,
        139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 139,
        139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 139,
        139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 139, 163,
        163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163,
        163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163,
        163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 186, 186,
        186, 186, 186, 186, 186, 186, 186, 186, 186, 186, 186, 186, 186, 186, 186, 186,
        186, 186, 186, 186, 186, 186, 186, 186, 186, 186, 186, 186, 186, 186, 186, 186,
        186, 186, 186, 186, 186, 186, 186, 186, 186, 186, 186, 186, 209, 209, 209, 209,
        209, 209, 209, 209, 209, 209, 209, 209, 209, 209, 209, 209, 209, 209, 209, 209,
        209, 209, 209, 209, 209, 209, 209, 209, 209, 209, 209, 209, 209, 209, 209, 209,
        209, 209, 209, 209, 209, 209, 209, 209, 209, 209, 232, 232, 232, 232, 232, 232,
        232, 232, 232, 232, 232, 232, 232, 232, 232, 232, 232, 232, 232, 232, 232, 232,
        232, 232, 232, 232, 232, 232, 232, 232, 232, 232, 232, 232, 232, 232, 232, 232,
        232, 232, 232, 232, 232, 232, 232, 232, 255, 255, 255, 255, 255, 255, 255, 255,
        255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17,
        17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17,
        17, 17, 17, 17, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34,
        34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34,
        34, 34, 34, 34, 34, 34, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51,
        51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51,
        51, 51, 51, 51, 51, 51, 51, 51, 68, 68, 68, 68, 68, 68, 68, 68,
        68, 68, 68, 68, 68, 68, 68, 68, 68, 68, 68, 68, 68, 68, 68, 68,
        68, 68, 68, 68, 68, 68, 68, 68, 68, 68, 85, 85, 85, 85, 85, 85,
        85, 85, 85, 85, 85, 85, 85, 85, 85, 85, 85, 85, 85, 85, 85, 85,
        85, 85, 85, 85, 85, 85, 85, 85, 85, 85, 85, 85, 102, 102, 102, 102,
        102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102,
        102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 119, 119,
        119, 119, 119, 119, 119, 119, 119, 119, 119, 119, 119, 119, 119, 119, 119, 119,
        119, 119, 119, 119, 119, 119, 119, 119, 119, 119, 119, 119, 119, 119, 119, 119,
        136, 136, 136, 136, 136, 136, 136, 136, 136, 136, 136, 136, 136, 136, 136, 136,
        136, 136, 136, 136, 136, 136, 136, 136, 136, 136, 136, 136, 136, 136, 136, 136,
        136, 136, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153,
        153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153, 153,
        153, 153, 153, 153, 170, 170, 170, 170, 170, 170, 170, 170, 170, 170, 170, 170,
        170, 170, 170, 170, 170, 170, 170, 170, 170, 170, 170, 170, 170, 170, 170, 170,
        170, 170, 170, 170, 170, 170, 187, 187, 187, 187, 187, 187, 187, 187, 187, 187,
        187, 187, 187, 187, 187, 187, 187, 187, 187, 187, 187, 187, 187, 187, 187, 187,
        187, 187, 187, 187, 187, 187, 187, 187, 204, 204, 204, 204, 204, 204, 204, 204,
        204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 204,
        204, 204, 204, 204, 204, 204, 204, 204, 204, 204, 221, 221, 221, 221, 221, 221,
        221, 221, 221, 221, 221, 221, 221, 221, 221, 221, 221, 221, 221, 221, 221, 221,
        221, 221, 221, 221, 221, 221, 221, 221, 221, 221, 221, 221, 238, 238, 238, 238,
        238, 238, 238, 238, 238, 238, 238, 238, 238, 238, 238, 238, 238, 238, 238, 238,
        238, 238, 238, 238, 238, 238, 238, 238, 238, 238, 238, 238, 238, 238, 255, 255,
        255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 13, 13,
        13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13,
        13, 13, 13, 13, 13, 13, 13, 13, 13, 27, 27, 27, 27, 27, 27, 27,
        27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27,
        27, 27, 27, 27, 40, 40, 40, 40, 40, 40, 40, 40, 40, 40, 40, 40,
        40, 40, 40, 40, 40, 40, 40, 40, 40, 40, 40, 40, 40, 40, 40, 54,
        54, 54, 54, 54, 54, 54, 54, 54, 54, 54, 54, 54, 54, 54, 54, 54,
        54, 54, 54, 54, 54, 54, 54, 54, 54, 54, 67, 67, 67, 67, 67, 67,
        67, 67, 67, 67, 67, 67, 67, 67, 67, 67, 67, 67, 67, 67, 67, 67,
        67, 67, 67, 67, 80, 80, 80, 80, 80, 80, 80, 80, 80, 80, 80, 80,
        80, 80, 80, 80, 80, 80, 80, 80, 80, 80, 80, 80, 80, 80, 80, 94,
        94, 94, 94, 94, 94, 94, 94, 94, 94, 94, 94, 94, 94, 94, 94, 94,
        94, 94, 94, 94, 94, 94, 94, 94, 94, 94, 107, 107, 107, 107, 107, 107,
        107, 107, 107, 107, 107, 107, 107, 107, 107, 107, 107, 107, 107, 107, 107, 107,
        107, 107, 107, 107, 107, 121, 121, 121, 121, 121, 121, 121, 121, 121, 121, 121,
        121, 121, 121, 121, 121, 121, 121, 121, 121, 121, 121, 121, 121, 121, 121, 121,
        134, 134, 134, 134, 134, 134, 134, 134, 134, 134, 134, 134, 134, 134, 134, 134,
        134, 134, 134, 134, 134, 134, 134, 134, 134, 134, 134, 148, 148, 148, 148, 148,
        148, 148, 148, 148, 148, 148, 148, 148, 148, 148, 148, 148, 148, 148, 148, 148,
        148, 148, 148, 148, 148, 148, 161, 161, 161, 161, 161, 161, 161, 161, 161, 161,
        161, 161, 161, 161, 161, 161, 161, 161, 161, 161, 161, 161, 161, 161, 161, 161,
        161, 175, 175, 175, 175, 175, 175, 175, 175, 175, 175, 175, 175, 175, 175, 175,
        175, 175, 175, 175, 175, 175, 175, 175, 175, 175, 175, 175, 188, 188, 188, 188,
        188, 188, 188, 188, 188, 188, 188, 188, 188, 188, 188, 188, 188, 188, 188, 188,
        188, 188, 188, 188, 188, 188, 201, 201, 201, 201, 201, 201, 201, 201, 201, 201,
        201, 201, 201, 201, 201, 201, 201, 201, 201, 201, 201, 201, 201, 201, 201, 201,
        201, 215, 215, 215, 215, 215, 215, 215, 215, 215, 215, 215, 215, 215, 215, 215,
        215, 215, 215, 215, 215, 215, 215, 215, 215, 215, 215, 215, 228, 228, 228, 228,
        228, 228, 228, 228, 228, 228, 228, 228, 228, 228, 228, 228, 228, 228, 228, 228,
        228, 228, 228, 228, 228, 228, 228, 242, 242, 242, 242, 242, 242, 242, 242, 242,
        242, 242, 242, 242, 242, 242, 242, 242, 242, 242, 242, 242, 242, 242, 242, 242,
        242, 242, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 11, 11, 11, 11,
        11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11,
        11, 11, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22,
        22, 22, 22, 22, 22, 22, 22, 22, 33, 33, 33, 33, 33, 33, 33, 33,
        33, 33, 33, 33, 33, 33, 33, 33, 33, 33, 33, 33, 33, 33, 44, 44,
        44, 44, 44, 44, 44, 44, 44, 44, 44, 44, 44, 44, 44, 44, 44, 44,
        44, 44, 44, 44, 55, 55, 55, 55, 55, 55, 55, 55, 55, 55, 55, 55,
        55, 55, 55, 55, 55, 55, 55, 55, 55, 55, 66, 66, 66, 66, 66, 66,
        66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66,
        77, 77, 77, 77, 77, 77, 77, 77, 77, 77, 77, 77, 77, 77, 77, 77,
        77, 77, 77, 77, 77, 77, 88, 88, 88, 88, 88, 88, 88, 88, 88, 88,
        88, 88, 88, 88, 88, 88, 88, 88, 88, 88, 88, 88, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
        99, 99, 110, 110, 110, 110, 110, 110, 110, 110, 110, 110, 110, 110, 110, 110,
        110, 110, 110, 110, 110, 110, 110, 110, 121, 121, 121, 121, 121, 121, 121, 121,
        121, 121, 121, 121, 121, 121, 121, 121, 121, 121, 121, 121, 121, 121, 121, 121,
        134, 134, 134, 134, 134, 134, 134, 134, 134, 134, 134, 134, 134, 134, 134, 134,
        134, 134, 134, 134, 134, 134, 134, 134, 145, 145, 145, 145, 145, 145, 145, 145,
        145, 145, 145, 145, 145, 145, 145, 145, 145, 145, 145, 145, 145, 145, 156, 156,
        156, 156, 156, 156, 156, 156, 156, 156, 156, 156, 156, 156, 156, 156, 156, 156,
        156, 156, 156, 156, 167, 167, 167, 167, 167, 167, 167, 167, 167, 167, 167, 167,
        167, 167, 167, 167, 167, 167, 167, 167, 167, 167, 178, 178, 178, 178, 178, 178,
        178, 178, 178, 178, 178, 178, 178, 178, 178, 178, 178, 178, 178, 178, 178, 178,
        189, 189, 189, 189, 189, 189, 189, 189, 189, 189, 189, 189, 189, 189, 189, 189,
        189, 189, 189, 189, 189, 189, 200, 200, 200, 200, 200, 200, 200, 200, 200, 200,
        200, 200, 200, 200, 200, 200, 200, 200, 200, 200, 200, 200, 211, 211, 211, 211,
        211, 211, 211, 211, 211, 211, 211, 211, 211, 211, 211, 211, 211, 211, 211, 211,
        211, 211, 222, 222, 222, 222, 222, 222, 222, 222, 222, 222, 222, 222, 222, 222,
        222, 222, 222, 222, 222, 222, 222, 222, 233, 233, 233, 233, 233, 233, 233, 233,
        233, 233, 233, 233, 233, 233, 233, 233, 233, 233, 233, 233, 233, 233, 244, 244,
        244, 244, 244, 244, 244, 244, 244, 244, 244, 244, 244, 244, 244, 244, 244, 244,
        244, 244, 244, 244, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 8, 8, 8, 8, 8, 8, 8,
        8, 8, 8, 8, 8, 8, 8, 8, 8, 16, 16, 16, 16, 16, 16, 16,
        16, 16, 16, 16, 16, 16, 16, 16, 16, 24, 24, 24, 24, 24, 24, 24,
        24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 33, 33, 33, 33, 33, 33,
        33, 33, 33, 33, 33, 33, 33, 33, 33, 33, 33, 41, 41, 41, 41, 41,
        41, 41, 41, 41, 41, 41, 41, 41, 41, 41, 41, 49, 49, 49, 49, 49,
        49, 49, 49, 49, 49, 49, 49, 49, 49, 49, 49, 57, 57, 57, 57, 57,
        57, 57, 57, 57, 57, 57, 57, 57, 57, 57, 57, 57, 66, 66, 66, 66,
        66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 74, 74, 74,
        74, 74, 74, 74, 74, 74, 74, 74, 74, 74, 74, 74, 74, 82, 82, 82,
        82, 82, 82, 82, 82, 82, 82, 82, 82, 82, 82, 82, 82, 90, 90, 90,
        90, 90, 90, 90, 90, 90, 90, 90, 90, 90, 90, 90, 90, 90, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 107,
        107, 107, 107, 107, 107, 107, 107, 107, 107, 107, 107, 107, 107, 107, 107, 115,
        115, 115, 115, 115, 115, 115, 115, 115, 115, 115, 115, 115, 115, 115, 115, 123,
        123, 123, 123, 123, 123, 123, 123, 123, 123, 123, 123, 123, 123, 123, 123, 123,
        132, 132, 132, 132, 132, 132, 132, 132, 132, 132, 132, 132, 132, 132, 132, 132,
        132, 140, 140, 140, 140, 140, 140, 140, 140, 140, 140, 140, 140, 140, 140, 140,
        140, 148, 148, 148, 148, 148, 148, 148, 148, 148, 148, 148, 148, 148, 148, 148,
        148, 156, 156, 156, 156, 156, 156, 156, 156, 156, 156, 156, 156, 156, 156, 156,
        156, 156, 165, 165, 165, 165, 165, 165, 165, 165, 165, 165, 165, 165, 165, 165,
        165, 165, 165, 173, 173, 173, 173, 173, 173, 173, 173, 173, 173, 173, 173, 173,
        173, 173, 173, 181, 181, 181, 181, 181, 181, 181, 181, 181, 181, 181, 181, 181,
        181, 181, 181, 189, 189, 189, 189, 189, 189, 189, 189, 189, 189, 189, 189, 189,
        189, 189, 189, 189, 198, 198, 198, 198, 198, 198, 198, 198, 198, 198, 198, 198,
        198, 198, 198, 198, 198, 206, 206, 206, 206, 206, 206, 206, 206, 206, 206, 206,
        206, 206, 206, 206, 206, 214, 214, 214, 214, 214, 214, 214, 214, 214, 214, 214,
        214, 214, 214, 214, 214, 222, 222, 222, 222, 222, 222, 222, 222, 222, 222, 222,
        222, 222, 222, 222, 222, 222, 231, 231, 231, 231, 231, 231, 231, 231, 231, 231,
        231, 231, 231, 231, 231, 231, 231, 239, 239, 239, 239, 239, 239, 239, 239, 239,
        239, 239, 239, 239, 239, 239, 239, 247, 247, 247, 247, 247, 247, 247, 247, 247,
        247, 247, 247, 247, 247, 247, 247, 255, 255, 255, 255, 255, 255, 255, 255, 255,
        0, 0, 0, 0, 0, 0, 0, 6, 6, 6, 6, 6, 6, 6, 6, 6,
        6, 6, 6, 6, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13,
        13, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 26, 26,
        26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 32, 32, 32, 32, 32,
        32, 32, 32, 32, 32, 32, 32, 32, 39, 39, 39, 39, 39, 39, 39, 39,
        39, 39, 39, 39, 39, 45, 45, 45, 45, 45, 45, 45, 45, 45, 45, 45,
        45, 45, 52, 52, 52, 52, 52, 52, 52, 52, 52, 52, 52, 52, 52, 58,
        58, 58, 58, 58, 58, 58, 58, 58, 58, 58, 58, 58, 65, 65, 65, 65,
        65, 65, 65, 65, 65, 65, 65, 65, 65, 71, 71, 71, 71, 71, 71, 71,
        71, 71, 71, 71, 71, 71, 78, 78, 78, 78, 78, 78, 78, 78, 78, 78,
        78, 78, 78, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84, 84,
        91, 91, 91, 91, 91, 91, 91, 91, 91, 91, 91, 91, 91, 97, 97, 97,
        97, 97, 97, 97, 97, 97, 97, 97, 97, 97, 104, 104, 104, 104, 104, 104,
        104, 104, 104, 104, 104, 104, 104, 110, 110, 110, 110, 110, 110, 110, 110, 110,
        110, 110, 110, 110, 117, 117, 117, 117, 117, 117, 117, 117, 117, 117, 117, 117,
        117, 123, 123, 123, 123, 123, 123, 123, 123, 123, 123, 123, 123, 123, 123, 123,
        132, 132, 132, 132, 132, 132, 132, 132, 132, 132, 132, 132, 132, 132, 132, 138,
        138, 138, 138, 138, 138, 138, 138, 138, 138, 138, 138, 138, 145, 145, 145, 145,
        145, 145, 145, 145, 145, 145, 145, 145, 145, 151, 151, 151, 151, 151, 151, 151,
        151, 151, 151, 151, 151, 151, 158, 158, 158, 158, 158, 158, 158, 158, 158, 158,
        158, 158, 158, 164, 164, 164, 164, 164, 164, 164, 164, 164, 164, 164, 164, 164,
        171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 171, 177, 177, 177,
        177, 177, 177, 177, 177, 177, 177, 177, 177, 177, 184, 184, 184, 184, 184, 184,
        184, 184, 184, 184, 184, 184, 184, 190, 190, 190, 190, 190, 190, 190, 190, 190,
        190, 190, 190, 190, 197, 197, 197, 197, 197, 197, 197, 197, 197, 197, 197, 197,
        197, 203, 203, 203, 203, 203, 203, 203, 203, 203, 203, 203, 203, 203, 210, 210,
        210, 210, 210, 210, 210, 210, 210, 210, 210, 210, 210, 216, 216, 216, 216, 216,
        216, 216, 216, 216, 216, 216, 216, 216, 223, 223, 223, 223, 223, 223, 223, 223,
        223, 223, 223, 223, 223, 229, 229, 229, 229, 229, 229, 229, 229, 229, 229, 229,
        229, 229, 236, 236, 236, 236, 236, 236, 236, 236, 236, 236, 236, 236, 236, 242,
        242, 242, 242, 242, 242, 242, 242, 242, 242, 242, 242, 242, 249, 249, 249, 249,
        249, 249, 249, 249, 249, 249, 249, 249, 249, 255, 255, 255, 255, 255, 255, 255,
        0, 0, 0, 0, 0, 0, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
        5, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 16, 16, 16, 16,
        16, 16, 16, 16, 16, 16, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21,
        21, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 32, 32, 32, 32,
        32, 32, 32, 32, 32, 32, 32, 38, 38, 38, 38, 38, 38, 38, 38, 38,
        38, 38, 43, 43, 43, 43, 43, 43, 43, 43, 43, 43, 48, 48, 48, 48,
        48, 48, 48, 48, 48, 48, 48, 54, 54, 54, 54, 54, 54, 54, 54, 54,
        54, 54, 59, 59, 59, 59, 59, 59, 59, 59, 59, 59, 59, 65, 65, 65,
        65, 65, 65, 65, 65, 65, 65, 65, 70, 70, 70, 70, 70, 70, 70, 70,
        70, 70, 70, 76, 76, 76, 76, 76, 76, 76, 76, 76, 76, 76, 81, 81,
        81, 81, 81, 81, 81, 81, 81, 81, 86, 86, 86, 86, 86, 86, 86, 86,
        86, 86, 86, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 92, 97, 97,
        97, 97, 97, 97, 97, 97, 97, 97, 97, 103, 103, 103, 103, 103, 103, 103,
        103, 103, 103, 103, 108, 108, 108, 108, 108, 108, 108, 108, 108, 108, 113, 113,
        113, 113, 113, 113, 113, 113, 113, 113, 113, 119, 119, 119, 119, 119, 119, 119,
        119, 119, 119, 119, 124, 124, 124, 124, 124, 124, 124, 124, 124, 124, 124, 124,
        131, 131, 131, 131, 131, 131, 131, 131, 131, 131, 131, 131, 136, 136, 136, 136,
        136, 136, 136, 136, 136, 136, 136, 142, 142, 142, 142, 142, 142, 142, 142, 142,
        142, 142, 147, 147, 147, 147, 147, 147, 147, 147, 147, 147, 152, 152, 152, 152,
        152, 152, 152, 152, 152, 152, 152, 158, 158, 158, 158, 158, 158, 158, 158, 158,
        158, 158, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 163, 169, 169, 169,
        169, 169, 169, 169, 169, 169, 169, 169, 174, 174, 174, 174, 174, 174, 174, 174,
        174, 174, 179, 179, 179, 179, 179, 179, 179, 179, 179, 179, 179, 185, 185, 185,
        185, 185, 185, 185, 185, 185, 185, 185, 190, 190, 190, 190, 190, 190, 190, 190,
        190, 190, 190, 196, 196, 196, 196, 196, 196, 196, 196, 196, 196, 196, 201, 201,
        201, 201, 201, 201, 201, 201, 201, 201, 201, 207, 207, 207, 207, 207, 207, 207,
        207, 207, 207, 207, 212, 212, 212, 212, 212, 212, 212, 212, 212, 212, 217, 217,
        217, 217, 217, 217, 217, 217, 217, 217, 217, 223, 223, 223, 223, 223, 223, 223,
        223, 223, 223, 223, 228, 228, 228, 228, 228, 228, 228, 228, 228, 228, 228, 234,
        234, 234, 234, 234, 234, 234, 234, 234, 234, 234, 239, 239, 239, 239, 239, 239,
        239, 239, 239, 239, 244, 244, 244, 244, 244, 244, 244, 244, 244, 244, 244, 250,
        250, 250, 250, 250, 250, 250, 250, 250, 250, 250, 255, 255, 255, 255, 255, 255,
        0, 0, 0, 0, 0, 4, 4, 4, 4, 4, 4, 4, 4, 8, 8, 8,
        8, 8, 8, 8, 8, 12, 12, 12, 12, 12, 12, 12, 12, 16, 16, 16,
        16, 16, 16, 16, 16, 20, 20, 20, 20, 20, 20, 20, 20, 24, 24, 24,
        24, 24, 24, 24, 24, 28, 28, 28, 28, 28, 28, 28, 28, 32, 32, 32,
        32, 32, 32, 32, 32, 36, 36, 36, 36, 36, 36, 36, 36, 40, 40, 40,
        40, 40, 40, 40, 40, 44, 44, 44, 44, 44, 44, 44, 44, 48, 48, 48,
        48, 48, 48, 48, 48, 52, 52, 52, 52, 52, 52, 52, 52, 56, 56, 56,
        56, 56, 56, 56, 56, 60, 60, 60, 60, 60, 60, 60, 60, 60, 65, 65,
        65, 65, 65, 65, 65, 65, 65, 69, 69, 69, 69, 69, 69, 69, 69, 73,
        73, 73, 73, 73, 73, 73, 73, 77, 77, 77, 77, 77, 77, 77, 77, 81,
        81, 81, 81, 81, 81, 81, 81, 85, 85, 85, 85, 85, 85, 85, 85, 89,
        89, 89, 89, 89, 89, 89, 89, 93, 93, 93, 93, 93, 93, 93, 93, 97,
        97, 97, 97, 97, 97, 97, 97, 101, 101, 101, 101, 101, 101, 101, 101, 105,
        105, 105, 105, 105, 105, 105, 105, 109, 109, 109, 109, 109, 109, 109, 109, 113,
        113, 113, 113, 113, 113, 113, 113, 117, 117, 117, 117, 117, 117, 117, 117, 121,
        121, 121, 121, 121, 121, 121, 121, 125, 125, 125, 125, 125, 125, 125, 125, 125,
        130, 130, 130, 130, 130, 130, 130, 130, 130, 134, 134, 134, 134, 134, 134, 134,
        134, 138, 138, 138, 138, 138, 138, 138, 138, 142, 142, 142, 142, 142, 142, 142,
        142, 146, 146, 146, 146, 146, 146, 146, 146, 150, 150, 150, 150, 150, 150, 150,
        150, 154, 154, 154, 154, 154, 154, 154, 154, 158, 158, 158, 158, 158, 158, 158,
        158, 162, 162, 162, 162, 162, 162, 162, 162, 166, 166, 166, 166, 166, 166, 166,
        166, 170, 170, 170, 170, 170, 170, 170, 170, 174, 174, 174, 174, 174, 174, 174,
        174, 178, 178, 178, 178, 178, 178, 178, 178, 182, 182, 182, 182, 182, 182, 182,
        182, 186, 186, 186, 186, 186, 186, 186, 186, 190, 190, 190, 190, 190, 190, 190,
        190, 190, 195, 195, 195, 195, 195, 195, 195, 195, 195, 199, 199, 199, 199, 199,
        199, 199, 199, 203, 203, 203, 203, 203, 203, 203, 203, 207, 207, 207, 207, 207,
        207, 207, 207, 211, 211, 211, 211, 211, 211, 211, 211, 215, 215, 215, 215, 215,
        215, 215, 215, 219, 219, 219, 219, 219, 219, 219, 219, 223, 223, 223, 223, 223,
        223, 223, 223, 227, 227, 227, 227, 227, 227, 227, 227, 231, 231, 231, 231, 231,
        231, 231, 231, 235, 235, 235, 235, 235, 235, 235, 235, 239, 239, 239, 239, 239,
        239, 239, 239, 243, 243, 243, 243, 243, 243, 243, 243, 247, 247, 247, 247, 247,
        247, 247, 247, 251, 251, 251, 251, 251, 251, 251, 251, 255, 255, 255, 255, 255,
        0, 0, 0, 0, 3, 3, 3, 3, 3, 3, 6, 6, 6, 6, 6, 6,
        9, 9, 9, 9, 9, 9, 9, 13, 13, 13, 13, 13, 13, 13, 16, 16,
        16, 16, 16, 16, 19, 19, 19, 19, 19, 19, 22, 22, 22, 22, 22, 22,
        25, 25, 25, 25, 25, 25, 25, 29, 29, 29, 29, 29, 29, 29, 32, 32,
        32, 32, 32, 32, 35, 35, 35, 35, 35, 35, 38, 38, 38, 38, 38, 38,
        38, 42, 42, 42, 42, 42, 42, 42, 45, 45, 45, 45, 45, 45, 48, 48,
        48, 48, 48, 48, 51, 51, 51, 51, 51, 51, 54, 54, 54, 54, 54, 54,
        54, 58, 58, 58, 58, 58, 58, 58, 61, 61, 61, 61, 61, 61, 64, 64,
        64, 64, 64, 64, 67, 67, 67, 67, 67, 67, 67, 71, 71, 71, 71, 71,
        71, 71, 74, 74, 74, 74, 74, 74, 77, 77, 77, 77, 77, 77, 80, 80,
        80, 80, 80, 80, 83, 83, 83, 83, 83, 83, 83, 87, 87, 87, 87, 87,
        87, 87, 90, 90, 90, 90, 90, 90, 93, 93, 93, 93, 93, 93, 96, 96,
        96, 96, 96, 96, 96, 100, 100, 100, 100, 100, 100, 100, 103, 103, 103, 103,
        103, 103, 106, 106, 106, 106, 106, 106, 109, 109, 109, 109, 109, 109, 112, 112,
        112, 112, 112, 112, 112, 116, 116, 116, 116, 116, 116, 116, 119, 119, 119, 119,
        119, 119, 122, 122, 122, 122, 122, 122, 125, 125, 125, 125, 125, 125, 125, 125,
        130, 130, 130, 130, 130, 130, 130, 130, 133, 133, 133, 133, 133, 133, 136, 136,
        136, 136, 136, 136, 139, 139, 139, 139, 139, 139, 139, 143, 143, 143, 143, 143,
        143, 143, 146, 146, 146, 146, 146, 146, 149, 149, 149, 149, 149, 149, 152, 152,
        152, 152, 152, 152, 155, 155, 155, 155, 155, 155, 155, 159, 159, 159, 159, 159,
        159, 159, 162, 162, 162, 162, 162, 162, 165, 165, 165, 165, 165, 165, 168, 168,
        168, 168, 168, 168, 168, 172, 172, 172, 172, 172, 172, 172, 175, 175, 175, 175,
        175, 175, 178, 178, 178, 178, 178, 178, 181, 181, 181, 181, 181, 181, 184, 184,
        184, 184, 184, 184, 184, 188, 188, 188, 188, 188, 188, 188, 191, 191, 191, 191,
        191, 191, 194, 194, 194, 194, 194, 194, 197, 197, 197, 197, 197, 197, 197, 201,
        201, 201, 201, 201, 201, 201, 204, 204, 204, 204, 204, 204, 207, 207, 207, 207,
        207, 207, 210, 210, 210, 210, 210, 210, 213, 213, 213, 213, 213, 213, 213, 217,
        217, 217, 217, 217, 217, 217, 220, 220, 220, 220, 220, 220, 223, 223, 223, 223,
        223, 223, 226, 226, 226, 226, 226, 226, 226, 230, 230, 230, 230, 230, 230, 230,
        233, 233, 233, 233, 233, 233, 236, 236, 236, 236, 236, 236, 239, 239, 239, 239,
        239, 239, 242, 242, 242, 242, 242, 242, 242, 246, 246, 246, 246, 246, 246, 246,
        249, 249, 249, 249, 249, 249, 252, 252, 252, 252, 252, 252, 255, 255, 255, 255,
        0, 0, 0, 2, 2, 2, 2, 2, 5, 5, 5, 5, 5, 5, 8, 8,
        8, 8, 8, 10, 10, 10, 10, 10, 13, 13, 13, 13, 13, 13, 16, 16,
        16, 16, 16, 18, 18, 18, 18, 18, 21, 21, 21, 21, 21, 21, 24, 24,
        24, 24, 24, 26, 26, 26, 26, 26, 29, 29, 29, 29, 29, 29, 32, 32,
        32, 32, 32, 32, 35, 35, 35, 35, 35, 37, 37, 37, 37, 37, 40, 40,
        40, 40, 40, 40, 43, 43, 43, 43, 43, 45, 45, 45, 45, 45, 48, 48,
        48, 48, 48, 48, 51, 51, 51, 51, 51, 53, 53, 53, 53, 53, 56, 56,
        56, 56, 56, 56, 59, 59, 59, 59, 59, 61, 61, 61, 61, 61, 64, 64,
        64, 64, 64, 64, 67, 67, 67, 67, 67, 67, 70, 70, 70, 70, 70, 72,
        72, 72, 72, 72, 75, 75, 75, 75, 75, 75, 78, 78, 78, 78, 78, 80,
        80, 80, 80, 80, 83, 83, 83, 83, 83, 83, 86, 86, 86, 86, 86, 88,
        88, 88, 88, 88, 91, 91, 91, 91, 91, 91, 94, 94, 94, 94, 94, 96,
        96, 96, 96, 96, 99, 99, 99, 99, 99, 99, 102, 102, 102, 102, 102, 104,
        104, 104, 104, 104, 107, 107, 107, 107, 107, 107, 110, 110, 110, 110, 110, 112,
        112, 112, 112, 112, 115, 115, 115, 115, 115, 115, 118, 118, 118, 118, 118, 120,
        120, 120, 120, 120, 123, 123, 123, 123, 123, 123, 126, 126, 126, 126, 126, 126,
        129, 129, 129, 129, 129, 129, 132, 132, 132, 132, 132, 132, 135, 135, 135, 135,
        135, 137, 137, 137, 137, 137, 140, 140, 140, 140, 140, 140, 143, 143, 143, 143,
        143, 145, 145, 145, 145, 145, 148, 148, 148, 148, 148, 148, 151, 151, 151, 151,
        151, 153, 153, 153, 153, 153, 156, 156, 156, 156, 156, 156, 159, 159, 159, 159,
        159, 161, 161, 161, 161, 161, 164, 164, 164, 164, 164, 164, 167, 167, 167, 167,
        167, 169, 169, 169, 169, 169, 172, 172, 172, 172, 172, 172, 175, 175, 175, 175,
        175, 177, 177, 177, 177, 177, 180, 180, 180, 180, 180, 180, 183, 183, 183, 183,
        183, 185, 185, 185, 185, 185, 188, 188, 188, 188, 188, 188, 191, 191, 191, 191,
        191, 191, 194, 194, 194, 194, 194, 196, 196, 196, 196, 196, 199, 199, 199, 199,
        199, 199, 202, 202, 202, 202, 202, 204, 204, 204, 204, 204, 207, 207, 207, 207,
        207, 207, 210, 210, 210, 210, 210, 212, 212, 212, 212, 212, 215, 215, 215, 215,
        215, 215, 218, 218, 218, 218, 218, 220, 220, 220, 220, 220, 223, 223, 223, 223,
        223, 223, 226, 226, 226, 226, 226, 226, 229, 229, 229, 229, 229, 231, 231, 231,
        231, 231, 234, 234, 234, 234, 234, 234, 237, 237, 237, 237, 237, 239, 239, 239,
        239, 239, 242, 242, 242, 242, 242, 242, 245, 245, 245, 245, 245, 247, 247, 247,
        247, 247, 250, 250, 250, 250, 250, 250, 253, 253, 253, 253, 253, 255, 255, 255,
        0, 0, 0, 2, 2, 2, 2, 4, 4, 4, 4, 6, 6, 6, 6, 8,
        8, 8, 8, 10, 10, 10, 10, 12, 12, 12, 12, 14, 14, 14, 14, 16,
        16, 16, 16, 18, 18, 18, 18, 20, 20, 20, 20, 22, 22, 22, 22, 24,
        24, 24, 24, 26, 26, 26, 26, 28, 28, 28, 28, 30, 30, 30, 30, 32,
        32, 32, 32, 34, 34, 34, 34, 36, 36, 36, 36, 38, 38, 38, 38, 40,
        40, 40, 40, 42, 42, 42, 42, 44, 44, 44, 44, 46, 46, 46, 46, 48,
        48, 48, 48, 50, 50, 50, 50, 52, 52, 52, 52, 54, 54, 54, 54, 56,
        56, 56, 56, 58, 58, 58, 58, 60, 60, 60, 60, 62, 62, 62, 62, 64,
        64, 64, 64, 66, 66, 66, 66, 68, 68, 68, 68, 70, 70, 70, 70, 72,
        72, 72, 72, 74, 74, 74, 74, 76, 76, 76, 76, 78, 78, 78, 78, 80,
        80, 80, 80, 82, 82, 82, 82, 84, 84, 84, 84, 86, 86, 86, 86, 88,
        88, 88, 88, 90, 90, 90, 90, 92, 92, 92, 92, 94, 94, 94, 94, 96,
        96, 96, 96, 98, 98, 98, 98, 100, 100, 100, 100, 102, 102, 102, 102, 104,
        104, 104, 104, 106, 106, 106, 106, 108, 108, 108, 108, 110, 110, 110, 110, 112,
        112, 112, 112, 114, 114, 114, 114, 116, 116, 116, 116, 118, 118, 118, 118, 120,
        120, 120, 120, 122, 122, 122, 122, 124, 124, 124, 124, 126, 126, 126, 126, 126,
        129, 129, 129, 129, 129, 131, 131, 131, 131, 133, 133, 133, 133, 135, 135, 135,
        135, 137, 137, 137, 137, 139, 139, 139, 139, 141, 141, 141, 141, 143, 143, 143,
        143, 145, 145, 145, 145, 147, 147, 147, 147, 149, 149, 149, 149, 151, 151, 151,
        151, 153, 153, 153, 153, 155, 155, 155, 155, 157, 157, 157, 157, 159, 159, 159,
        159, 161, 161, 161, 161, 163, 163, 163, 163, 165, 165, 165, 165, 167, 167, 167,
        167, 169, 169, 169, 169, 171, 171, 171, 171, 173, 173, 173, 173, 175, 175, 175,
        175, 177, 177, 177, 177, 179, 179, 179, 179, 181, 181, 181, 181, 183, 183, 183,
        183, 185, 185, 185, 185, 187, 187, 187, 187, 189, 189, 189, 189, 191, 191, 191,
        191, 193, 193, 193, 193, 195, 195, 195, 195, 197, 197, 197, 197, 199, 199, 199,
        199, 201, 201, 201, 201, 203, 203, 203, 203, 205, 205, 205, 205, 207, 207, 207,
        207, 209, 209, 209, 209, 211, 211, 211, 211, 213, 213, 213, 213, 215, 215, 215,
        215, 217, 217, 217, 217, 219, 219, 219, 219, 221, 221, 221, 221, 223, 223, 223,
        223, 225, 225, 225, 225, 227, 227, 227, 227, 229, 229, 229, 229, 231, 231, 231,
        231, 233, 233, 233, 233, 235, 235, 235, 235, 237, 237, 237, 237, 239, 239, 239,
        239, 241, 241, 241, 241, 243, 243, 243, 243, 245, 245, 245, 245, 247, 247, 247,
        247, 249, 249, 249, 249, 251, 251, 251, 251, 253, 253, 253, 253, 255, 255, 255,
        0, 0, 1, 1, 1, 3, 3, 3, 4, 4, 4, 6, 6, 6, 6, 8,
        8, 8, 9, 9, 9, 11, 11, 11, 12, 12, 12, 14, 14, 14, 14, 16,
        16, 16, 17, 17, 17, 19, 19, 19, 20, 20, 20, 22, 22, 22, 22, 24,
        24, 24, 25, 25, 25, 27, 27, 27, 28, 28, 28, 30, 30, 30, 30, 32,
        32, 32, 33, 33, 33, 35, 35, 35, 36, 36, 36, 38, 38, 38, 38, 40,
        40, 40, 41, 41, 41, 43, 43, 43, 44, 44, 44, 46, 46, 46, 46, 48,
        48, 48, 49, 49, 49, 51, 51, 51, 52, 52, 52, 54, 54, 54, 54, 56,
        56, 56, 57, 57, 57, 59, 59, 59, 60, 60, 60, 62, 62, 62, 62, 64,
        64, 64, 65, 65, 65, 67, 67, 67, 68, 68, 68, 70, 70, 70, 70, 72,
        72, 72, 73, 73, 73, 75, 75, 75, 76, 76, 76, 78, 78, 78, 78, 80,
        80, 80, 81, 81, 81, 83, 83, 83, 84, 84, 84, 86, 86, 86, 86, 88,
        88, 88, 89, 89, 89, 91, 91, 91, 92, 92, 92, 94, 94, 94, 94, 96,
        96, 96, 97, 97, 97, 99, 99, 99, 100, 100, 100, 102, 102, 102, 102, 104,
        104, 104, 105, 105, 105, 107, 107, 107, 108, 108, 108, 110, 110, 110, 110, 112,
        112, 112, 113, 113, 113, 115, 115, 115, 116, 116, 116, 118, 118, 118, 118, 120,
        120, 120, 121, 121, 121, 123, 123, 123, 124, 124, 124, 126, 126, 126, 126, 126,
        129, 129, 129, 129, 129, 131, 131, 131, 132, 132, 132, 134, 134, 134, 135, 135,
        135, 137, 137, 137, 137, 139, 139, 139, 140, 140, 140, 142, 142, 142, 143, 143,
        143, 145, 145, 145, 145, 147, 147, 147, 148, 148, 148, 150, 150, 150, 151, 151,
        151, 153, 153, 153, 153, 155, 155, 155, 156, 156, 156, 158, 158, 158, 159, 159,
        159, 161, 161, 161, 161, 163, 163, 163, 164, 164, 164, 166, 166, 166, 167, 167,
        167, 169, 169, 169, 169, 171, 171, 171, 172, 172, 172, 174, 174, 174, 175, 175,
        175, 177, 177, 177, 177, 179, 179, 179, 180, 180, 180, 182, 182, 182, 183, 183,
        183, 185, 185, 185, 185, 187, 187, 187, 188, 188, 188, 190, 190, 190, 191, 191,
        191, 193, 193, 193, 193, 195, 195, 195, 196, 196, 196, 198, 198, 198, 199, 199,
        199, 201, 201, 201, 201, 203, 203, 203, 204, 204, 204, 206, 206, 206, 207, 207,
        207, 209, 209, 209, 209, 211, 211, 211, 212, 212, 212, 214, 214, 214, 215, 215,
        215, 217, 217, 217, 217, 219, 219, 219, 220, 220, 220, 222, 222, 222, 223, 223,
        223, 225, 225, 225, 225, 227, 227, 227, 228, 228, 228, 230, 230, 230, 231, 231,
        231, 233, 233, 233, 233, 235, 235, 235, 236, 236, 236, 238, 238, 238, 239, 239,
        239, 241, 241, 241, 241, 243, 243, 243, 244, 244, 244, 246, 246, 246, 247, 247,
        247, 249, 249, 249, 249, 251, 251, 251, 252, 252, 252, 254, 254, 254, 255, 255,
        0, 0, 1, 1, 2, 2, 2, 4, 4, 4, 5, 5, 6, 6, 6, 8,
        8, 8, 9, 9, 10, 10, 10, 12, 12, 12, 13, 13, 14, 14, 14, 16,
        16, 16, 17, 17, 18, 18, 18, 20, 20, 20, 21, 21, 22, 22, 22, 24,
        24, 24, 25, 25, 26, 26, 26, 28, 28, 28, 29, 29, 30, 30, 30, 32,
        32, 32, 33, 33, 34, 34, 34, 36, 36, 36, 37, 37, 38, 38, 38, 40,
        40, 40, 41, 41, 42, 42, 42, 44, 44, 44, 45, 45, 46, 46, 46, 48,
        48, 48, 49, 49, 50, 50, 50, 52, 52, 52, 53, 53, 54, 54, 54, 56,
        56, 56, 57, 57, 58, 58, 58, 60, 60, 60, 61, 61, 62, 62, 62, 64,
        64, 64, 65, 65, 66, 66, 66, 68, 68, 68, 69, 69, 70, 70, 70, 72,
        72, 72, 73, 73, 74, 74, 74, 76, 76, 76, 77, 77, 78, 78, 78, 80,
        80, 80, 81, 81, 82, 82, 82, 84, 84, 84, 85, 85, 86, 86, 86, 88,
        88, 88, 89, 89, 90, 90, 90, 92, 92, 92, 93, 93, 94, 94, 94, 96,
        96, 96, 97, 97, 98, 98, 98, 100, 100, 100, 101, 101, 102, 102, 102, 104,
        104, 104, 105, 105, 106, 106, 106, 108, 108, 108, 109, 109, 110, 110, 110, 112,
        112, 112, 113, 113, 114, 114, 114, 116, 116, 116, 117, 117, 118, 118, 118, 120,
        120, 120, 121, 121, 122, 122, 122, 124, 124, 124, 125, 125, 126, 126, 126, 126,
        129, 129, 129, 129, 130, 130, 131, 131, 131, 133, 133, 133, 134, 134, 135, 135,
        135, 137, 137, 137, 138, 138, 139, 139, 139, 141, 141, 141, 142, 142, 143, 143,
        143, 145, 145, 145, 146, 146, 147, 147, 147, 149, 149, 149, 150, 150, 151, 151,
        151, 153, 153, 153, 154, 154, 155, 155, 155, 157, 157, 157, 158, 158, 159, 159,
        159, 161, 161, 161, 162, 162, 163, 163, 163, 165, 165, 165, 166, 166, 167, 167,
        167, 169, 169, 169, 170, 170, 171, 171, 171, 173, 173, 173, 174, 174, 175, 175,
        175, 177, 177, 177, 178, 178, 179, 179, 179, 181, 181, 181, 182, 182, 183, 183,
        183, 185, 185, 185, 186, 186, 187, 187, 187, 189, 189, 189, 190, 190, 191, 191,
        191, 193, 193, 193, 194, 194, 195, 195, 195, 197, 197, 197, 198, 198, 199, 199,
        199, 201, 201, 201, 202, 202, 203, 203, 203, 205, 205, 205, 206, 206, 207, 207,
        207, 209, 209, 209, 210, 210, 211, 211, 211, 213, 213, 213, 214, 214, 215, 215,
        215, 217, 217, 217, 218, 218, 219, 219, 219, 221, 221, 221, 222, 222, 223, 223,
        223, 225, 225, 225, 226, 226, 227, 227, 227, 229, 229, 229, 230, 230, 231, 231,
        231, 233, 233, 233, 234, 234, 235, 235, 235, 237, 237, 237, 238, 238, 239, 239,
        239, 241, 241, 241, 242, 242, 243, 243, 243, 245, 245, 245, 246, 246, 247, 247,
        247, 249, 249, 249, 250, 250, 251, 251, 251, 253, 253, 253, 254, 254, 255, 255,
        0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7,
        8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15, 15,
        16, 16, 17, 17, 18, 18, 19, 19, 20, 20, 21, 21, 22, 22, 23, 23,
        24, 24, 25, 25, 26, 26, 27, 27, 28, 28, 29, 29, 30, 30, 31, 31,
        32, 32, 33, 33, 34, 34, 35, 35, 36, 36, 37, 37, 38, 38, 39, 39,
        40, 40, 41, 41, 42, 42, 43, 43, 44, 44, 45, 45, 46, 46, 47, 47,
        48, 48, 49, 49, 50, 50, 51, 51, 52, 52, 53, 53, 54, 54, 55, 55,
        56, 56, 57, 57, 58, 58, 59, 59, 60, 60, 61, 61, 62, 62, 63, 63,
        64, 64, 65, 65, 66, 66, 67, 67, 68, 68, 69, 69, 70, 70, 71, 71,
        72, 72, 73, 73, 74, 74, 75, 75, 76, 76, 77, 77, 78, 78, 79, 79,
        80, 80, 81, 81, 82, 82, 83, 83, 84, 84, 85, 85, 86, 86, 87, 87,
        88, 88, 89, 89, 90, 90, 91, 91, 92, 92, 93, 93, 94, 94, 95, 95,
        96, 96, 97, 97, 98, 98, 99, 99, 100, 100, 101, 101, 102, 102, 103, 103,
        104, 104, 105, 105, 106, 106, 107, 107, 108, 108, 109, 109, 110, 110, 111, 111,
        112, 112, 113, 113, 114, 114, 115, 115, 116, 116, 117, 117, 118, 118, 119, 119,
        120, 120, 121, 121, 122, 122, 123, 123, 124, 124, 125, 125, 126, 126, 127, 127,
        128, 128, 129, 129, 130, 130, 131, 131, 132, 132, 133, 133, 134, 134, 135, 135,
        136, 136, 137, 137, 138, 138, 139, 139, 140, 140, 141, 141, 142, 142, 143, 143,
        144, 144, 145, 145, 146, 146, 147, 147, 148, 148, 149, 149, 150, 150, 151, 151,
        152, 152, 153, 153, 154, 154, 155, 155, 156, 156, 157, 157, 158, 158, 159, 159,
        160, 160, 161, 161, 162, 162, 163, 163, 164, 164, 165, 165, 166, 166, 167, 167,
        168, 168, 169, 169, 170, 170, 171, 171, 172, 172, 173, 173, 174, 174, 175, 175,
        176, 176, 177, 177, 178, 178, 179, 179, 180, 180, 181, 181, 182, 182, 183, 183,
        184, 184, 185, 185, 186, 186, 187, 187, 188, 188, 189, 189, 190, 190, 191, 191,
        192, 192, 193, 193, 194, 194, 195, 195, 196, 196, 197, 197, 198, 198, 199, 199,
        200, 200, 201, 201, 202, 202, 203, 203, 204, 204, 205, 205, 206, 206, 207, 207,
        208, 208, 209, 209, 210, 210, 211, 211, 212, 212, 213, 213, 214, 214, 215, 215,
        216, 216, 217, 217, 218, 218, 219, 219, 220, 220, 221, 221, 222, 222, 223, 223,
        224, 224, 225, 225, 226, 226, 227, 227, 228, 228, 229, 229, 230, 230, 231, 231,
        232, 232, 233, 233, 234, 234, 235, 235, 236, 236, 237, 237, 238, 238, 239, 239,
        240, 240, 241, 241, 242, 242, 243, 243, 244, 244, 245, 245, 246, 246, 247, 247,
        248, 248, 249, 249, 250, 250, 251, 251, 252, 252, 253, 253, 254, 254, 255, 255,
};

static const u8 kColorUquantToScrambled[4352] =
{
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 2, 2, 2, 2,
        2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
        2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
        2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 4, 4, 4,
        4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
        4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
        4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
        5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
        5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
        5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
        5, 5, 5, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
        3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
        3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
        3, 3, 3, 3, 3, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
        1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
        1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
        1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2,
        2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
        2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3,
        3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
        3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
        4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
        4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
        4, 4, 4, 4, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
        5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
        5, 5, 5, 5, 5, 5, 5, 5, 5, 6, 6, 6, 6, 6, 6, 6,
        6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
        6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 7, 7, 7,
        7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2,
        2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
        2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 4, 4, 4, 4, 4, 4,
        4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
        4, 4, 4, 4, 4, 4, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
        6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
        6, 6, 6, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
        8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
        9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9,
        9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 7, 7, 7,
        7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
        7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 5, 5, 5, 5, 5, 5,
        5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
        5, 5, 5, 5, 5, 5, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
        3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
        3, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4, 4, 4, 4,
        4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
        4, 4, 4, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
        8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 2, 2, 2, 2, 2, 2,
        2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
        2, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
        6, 6, 6, 6, 6, 6, 6, 6, 10, 10, 10, 10, 10, 10, 10, 10,
        10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10,
        11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11,
        11, 11, 11, 11, 11, 11, 11, 11, 7, 7, 7, 7, 7, 7, 7, 7,
        7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 3,
        3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
        3, 3, 3, 3, 3, 3, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9,
        9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 5, 5, 5,
        5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
        5, 5, 5, 5, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1,
        1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2,
        2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3,
        3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 4, 4, 4, 4,
        4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5,
        5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 6, 6,
        6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 7,
        7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
        8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
        8, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9,
        9, 9, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10,
        10, 10, 10, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11,
        11, 11, 11, 11, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12,
        12, 12, 12, 12, 12, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13,
        13, 13, 13, 13, 13, 13, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14,
        14, 14, 14, 14, 14, 14, 14, 15, 15, 15, 15, 15, 15, 15, 15, 15,
        0, 0, 0, 0, 0, 0, 0, 4, 4, 4, 4, 4, 4, 4, 4, 4,
        4, 4, 4, 4, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
        8, 8, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 16,
        16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 2, 2, 2,
        2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 6, 6, 6, 6, 6, 6,
        6, 6, 6, 6, 6, 6, 6, 10, 10, 10, 10, 10, 10, 10, 10, 10,
        10, 10, 10, 10, 10, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14,
        14, 14, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18,
        19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 15, 15,
        15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 11, 11, 11, 11, 11,
        11, 11, 11, 11, 11, 11, 11, 11, 11, 7, 7, 7, 7, 7, 7, 7,
        7, 7, 7, 7, 7, 7, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
        3, 3, 3, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17,
        17, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 9, 9,
        9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 5, 5, 5, 5,
        5, 5, 5, 5, 5, 5, 5, 5, 5, 1, 1, 1, 1, 1, 1, 1,
        0, 0, 0, 0, 0, 0, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
        8, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 2, 2, 2, 2,
        2, 2, 2, 2, 2, 2, 2, 10, 10, 10, 10, 10, 10, 10, 10, 10,
        10, 10, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 4, 4, 4,
        4, 4, 4, 4, 4, 4, 4, 4, 12, 12, 12, 12, 12, 12, 12, 12,
        12, 12, 12, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 6, 6,
        6, 6, 6, 6, 6, 6, 6, 6, 6, 14, 14, 14, 14, 14, 14, 14,
        14, 14, 14, 14, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22,
        23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 15, 15, 15, 15,
        15, 15, 15, 15, 15, 15, 15, 7, 7, 7, 7, 7, 7, 7, 7, 7,
        7, 7, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 13, 13, 13,
        13, 13, 13, 13, 13, 13, 13, 13, 5, 5, 5, 5, 5, 5, 5, 5,
        5, 5, 5, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 11, 11,
        11, 11, 11, 11, 11, 11, 11, 11, 11, 3, 3, 3, 3, 3, 3, 3,
        3, 3, 3, 3, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 9,
        9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 1, 1, 1, 1, 1, 1,
        0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2,
        2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3, 3, 4, 4, 4,
        4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5, 5, 5, 6, 6, 6,
        6, 6, 6, 6, 6, 7, 7, 7, 7, 7, 7, 7, 7, 7, 8, 8,
        8, 8, 8, 8, 8, 8, 9, 9, 9, 9, 9, 9, 9, 9, 10, 10,
        10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 11, 11, 11, 11, 12,
        12, 12, 12, 12, 12, 12, 12, 13, 13, 13, 13, 13, 13, 13, 13, 14,
        14, 14, 14, 14, 14, 14, 14, 15, 15, 15, 15, 15, 15, 15, 15, 15,
        16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 17, 17, 17, 17,
        18, 18, 18, 18, 18, 18, 18, 18, 19, 19, 19, 19, 19, 19, 19, 19,
        19, 20, 20, 20, 20, 20, 20, 20, 20, 21, 21, 21, 21, 21, 21, 21,
        21, 22, 22, 22, 22, 22, 22, 22, 22, 23, 23, 23, 23, 23, 23, 23,
        23, 23, 24, 24, 24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25, 25,
        25, 25, 26, 26, 26, 26, 26, 26, 26, 26, 27, 27, 27, 27, 27, 27,
        27, 27, 27, 28, 28, 28, 28, 28, 28, 28, 28, 29, 29, 29, 29, 29,
        29, 29, 29, 30, 30, 30, 30, 30, 30, 30, 30, 31, 31, 31, 31, 31,
        0, 0, 0, 8, 8, 8, 8, 8, 8, 8, 16, 16, 16, 16, 16, 16,
        24, 24, 24, 24, 24, 24, 24, 32, 32, 32, 32, 32, 32, 32, 2, 2,
        2, 2, 2, 2, 10, 10, 10, 10, 10, 10, 18, 18, 18, 18, 18, 18,
        18, 26, 26, 26, 26, 26, 26, 34, 34, 34, 34, 34, 34, 34, 4, 4,
        4, 4, 4, 4, 12, 12, 12, 12, 12, 12, 12, 20, 20, 20, 20, 20,
        20, 28, 28, 28, 28, 28, 28, 28, 36, 36, 36, 36, 36, 36, 36, 6,
        6, 6, 6, 6, 6, 14, 14, 14, 14, 14, 14, 22, 22, 22, 22, 22,
        22, 22, 30, 30, 30, 30, 30, 30, 38, 38, 38, 38, 38, 38, 38, 38,
        39, 39, 39, 39, 39, 39, 39, 39, 31, 31, 31, 31, 31, 31, 23, 23,
        23, 23, 23, 23, 23, 15, 15, 15, 15, 15, 15, 7, 7, 7, 7, 7,
        7, 37, 37, 37, 37, 37, 37, 37, 29, 29, 29, 29, 29, 29, 29, 21,
        21, 21, 21, 21, 21, 13, 13, 13, 13, 13, 13, 13, 5, 5, 5, 5,
        5, 5, 35, 35, 35, 35, 35, 35, 35, 27, 27, 27, 27, 27, 27, 19,
        19, 19, 19, 19, 19, 19, 11, 11, 11, 11, 11, 11, 3, 3, 3, 3,
        3, 3, 33, 33, 33, 33, 33, 33, 33, 25, 25, 25, 25, 25, 25, 25,
        17, 17, 17, 17, 17, 17, 9, 9, 9, 9, 9, 9, 9, 1, 1, 1,
        0, 0, 0, 16, 16, 16, 16, 16, 32, 32, 32, 32, 32, 32, 2, 2,
        2, 2, 2, 18, 18, 18, 18, 18, 34, 34, 34, 34, 34, 34, 4, 4,
        4, 4, 4, 20, 20, 20, 20, 20, 20, 36, 36, 36, 36, 36, 6, 6,
        6, 6, 6, 22, 22, 22, 22, 22, 22, 38, 38, 38, 38, 38, 38, 8,
        8, 8, 8, 8, 24, 24, 24, 24, 24, 40, 40, 40, 40, 40, 40, 10,
        10, 10, 10, 10, 26, 26, 26, 26, 26, 42, 42, 42, 42, 42, 42, 12,
        12, 12, 12, 12, 28, 28, 28, 28, 28, 28, 44, 44, 44, 44, 44, 14,
        14, 14, 14, 14, 30, 30, 30, 30, 30, 30, 46, 46, 46, 46, 46, 46,
        47, 47, 47, 47, 47, 47, 31, 31, 31, 31, 31, 31, 15, 15, 15, 15,
        15, 45, 45, 45, 45, 45, 29, 29, 29, 29, 29, 29, 13, 13, 13, 13,
        13, 43, 43, 43, 43, 43, 43, 27, 27, 27, 27, 27, 11, 11, 11, 11,
        11, 41, 41, 41, 41, 41, 41, 25, 25, 25, 25, 25, 9, 9, 9, 9,
        9, 39, 39, 39, 39, 39, 39, 23, 23, 23, 23, 23, 23, 7, 7, 7,
        7, 7, 37, 37, 37, 37, 37, 21, 21, 21, 21, 21, 21, 5, 5, 5,
        5, 5, 35, 35, 35, 35, 35, 35, 19, 19, 19, 19, 19, 3, 3, 3,
        3, 3, 33, 33, 33, 33, 33, 33, 17, 17, 17, 17, 17, 1, 1, 1,
        0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4,
        4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7, 8, 8,
        8, 8, 9, 9, 9, 9, 10, 10, 10, 10, 11, 11, 11, 11, 12, 12,
        12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 15, 15, 15, 15, 15, 16,
        16, 16, 16, 17, 17, 17, 17, 18, 18, 18, 18, 19, 19, 19, 19, 20,
        20, 20, 20, 21, 21, 21, 21, 22, 22, 22, 22, 23, 23, 23, 23, 24,
        24, 24, 24, 25, 25, 25, 25, 26, 26, 26, 26, 27, 27, 27, 27, 28,
        28, 28, 28, 29, 29, 29, 29, 30, 30, 30, 30, 31, 31, 31, 31, 31,
        32, 32, 32, 32, 33, 33, 33, 33, 34, 34, 34, 34, 35, 35, 35, 35,
        36, 36, 36, 36, 37, 37, 37, 37, 38, 38, 38, 38, 39, 39, 39, 39,
        40, 40, 40, 40, 41, 41, 41, 41, 42, 42, 42, 42, 43, 43, 43, 43,
        44, 44, 44, 44, 45, 45, 45, 45, 46, 46, 46, 46, 47, 47, 47, 47,
        47, 48, 48, 48, 48, 49, 49, 49, 49, 50, 50, 50, 50, 51, 51, 51,
        51, 52, 52, 52, 52, 53, 53, 53, 53, 54, 54, 54, 54, 55, 55, 55,
        55, 56, 56, 56, 56, 57, 57, 57, 57, 58, 58, 58, 58, 59, 59, 59,
        59, 60, 60, 60, 60, 61, 61, 61, 61, 62, 62, 62, 62, 63, 63, 63,
        0, 0, 16, 16, 16, 32, 32, 32, 48, 48, 48, 64, 64, 64, 64, 2,
        2, 2, 18, 18, 18, 34, 34, 34, 50, 50, 50, 66, 66, 66, 66, 4,
        4, 4, 20, 20, 20, 36, 36, 36, 52, 52, 52, 52, 68, 68, 68, 6,
        6, 6, 22, 22, 22, 38, 38, 38, 54, 54, 54, 54, 70, 70, 70, 8,
        8, 8, 24, 24, 24, 40, 40, 40, 40, 56, 56, 56, 72, 72, 72, 10,
        10, 10, 26, 26, 26, 42, 42, 42, 42, 58, 58, 58, 74, 74, 74, 12,
        12, 12, 28, 28, 28, 28, 44, 44, 44, 60, 60, 60, 76, 76, 76, 14,
        14, 14, 30, 30, 30, 30, 46, 46, 46, 62, 62, 62, 78, 78, 78, 78,
        79, 79, 79, 79, 63, 63, 63, 47, 47, 47, 31, 31, 31, 31, 15, 15,
        15, 77, 77, 77, 61, 61, 61, 45, 45, 45, 29, 29, 29, 29, 13, 13,
        13, 75, 75, 75, 59, 59, 59, 43, 43, 43, 43, 27, 27, 27, 11, 11,
        11, 73, 73, 73, 57, 57, 57, 41, 41, 41, 41, 25, 25, 25, 9, 9,
        9, 71, 71, 71, 55, 55, 55, 55, 39, 39, 39, 23, 23, 23, 7, 7,
        7, 69, 69, 69, 53, 53, 53, 53, 37, 37, 37, 21, 21, 21, 5, 5,
        5, 67, 67, 67, 67, 51, 51, 51, 35, 35, 35, 19, 19, 19, 3, 3,
        3, 65, 65, 65, 65, 49, 49, 49, 33, 33, 33, 17, 17, 17, 1, 1,
        0, 32, 32, 32, 64, 64, 64, 2, 2, 34, 34, 34, 66, 66, 66, 4,
        4, 36, 36, 36, 68, 68, 68, 6, 6, 38, 38, 38, 70, 70, 70, 8,
        8, 8, 40, 40, 72, 72, 72, 10, 10, 10, 42, 42, 74, 74, 74, 12,
        12, 12, 44, 44, 76, 76, 76, 14, 14, 14, 46, 46, 78, 78, 78, 16,
        16, 16, 48, 48, 48, 80, 80, 80, 18, 18, 50, 50, 50, 82, 82, 82,
        20, 20, 52, 52, 52, 84, 84, 84, 22, 22, 54, 54, 54, 86, 86, 86,
        24, 24, 56, 56, 56, 88, 88, 88, 26, 26, 58, 58, 58, 90, 90, 90,
        28, 28, 60, 60, 60, 92, 92, 92, 30, 30, 62, 62, 62, 94, 94, 94,
        95, 95, 95, 63, 63, 63, 31, 31, 93, 93, 93, 61, 61, 61, 29, 29,
        91, 91, 91, 59, 59, 59, 27, 27, 89, 89, 89, 57, 57, 57, 25, 25,
        87, 87, 87, 55, 55, 55, 23, 23, 85, 85, 85, 53, 53, 53, 21, 21,
        83, 83, 83, 51, 51, 51, 19, 19, 81, 81, 81, 49, 49, 49, 17, 17,
        17, 79, 79, 79, 47, 47, 15, 15, 15, 77, 77, 77, 45, 45, 13, 13,
        13, 75, 75, 75, 43, 43, 11, 11, 11, 73, 73, 73, 41, 41, 9, 9,
        9, 71, 71, 71, 39, 39, 39, 7, 7, 69, 69, 69, 37, 37, 37, 5,
        5, 67, 67, 67, 35, 35, 35, 3, 3, 65, 65, 65, 33, 33, 33, 1,
        0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8,
        8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15, 15, 16,
        16, 17, 17, 18, 18, 19, 19, 20, 20, 21, 21, 22, 22, 23, 23, 24,
        24, 25, 25, 26, 26, 27, 27, 28, 28, 29, 29, 30, 30, 31, 31, 32,
        32, 33, 33, 34, 34, 35, 35, 36, 36, 37, 37, 38, 38, 39, 39, 40,
        40, 41, 41, 42, 42, 43, 43, 44, 44, 45, 45, 46, 46, 47, 47, 48,
        48, 49, 49, 50, 50, 51, 51, 52, 52, 53, 53, 54, 54, 55, 55, 56,
        56, 57, 57, 58, 58, 59, 59, 60, 60, 61, 61, 62, 62, 63, 63, 63,
        64, 64, 65, 65, 66, 66, 67, 67, 68, 68, 69, 69, 70, 70, 71, 71,
        72, 72, 73, 73, 74, 74, 75, 75, 76, 76, 77, 77, 78, 78, 79, 79,
        80, 80, 81, 81, 82, 82, 83, 83, 84, 84, 85, 85, 86, 86, 87, 87,
        88, 88, 89, 89, 90, 90, 91, 91, 92, 92, 93, 93, 94, 94, 95, 95,
        96, 96, 97, 97, 98, 98, 99, 99, 100, 100, 101, 101, 102, 102, 103, 103,
        104, 104, 105, 105, 106, 106, 107, 107, 108, 108, 109, 109, 110, 110, 111, 111,
        112, 112, 113, 113, 114, 114, 115, 115, 116, 116, 117, 117, 118, 118, 119, 119,
        120, 120, 121, 121, 122, 122, 123, 123, 124, 124, 125, 125, 126, 126, 127, 127,
        0, 32, 64, 64, 96, 128, 128, 128, 2, 34, 66, 66, 98, 130, 130, 130,
        4, 36, 68, 68, 100, 132, 132, 132, 6, 38, 70, 70, 102, 134, 134, 134,
        8, 40, 72, 72, 104, 136, 136, 136, 10, 42, 74, 74, 106, 138, 138, 138,
        12, 44, 76, 76, 108, 140, 140, 140, 14, 46, 78, 78, 110, 142, 142, 142,
        16, 48, 80, 80, 112, 144, 144, 144, 18, 50, 82, 82, 114, 146, 146, 146,
        20, 52, 84, 84, 116, 148, 148, 148, 22, 54, 86, 86, 118, 150, 150, 150,
        24, 56, 88, 88, 120, 152, 152, 152, 26, 58, 90, 90, 122, 154, 154, 154,
        28, 60, 92, 92, 124, 156, 156, 156, 30, 62, 94, 94, 126, 158, 158, 158,
        159, 159, 159, 127, 95, 95, 63, 31, 157, 157, 157, 125, 93, 93, 61, 29,
        155, 155, 155, 123, 91, 91, 59, 27, 153, 153, 153, 121, 89, 89, 57, 25,
        151, 151, 151, 119, 87, 87, 55, 23, 149, 149, 149, 117, 85, 85, 53, 21,
        147, 147, 147, 115, 83, 83, 51, 19, 145, 145, 145, 113, 81, 81, 49, 17,
        143, 143, 143, 111, 79, 79, 47, 15, 141, 141, 141, 109, 77, 77, 45, 13,
        139, 139, 139, 107, 75, 75, 43, 11, 137, 137, 137, 105, 73, 73, 41, 9,
        135, 135, 135, 103, 71, 71, 39, 7, 133, 133, 133, 101, 69, 69, 37, 5,
        131, 131, 131, 99, 67, 67, 35, 3, 129, 129, 129, 97, 65, 65, 33, 1,
        0, 64, 128, 128, 2, 66, 130, 130, 4, 68, 132, 132, 6, 70, 134, 134,
        8, 72, 136, 136, 10, 74, 138, 138, 12, 76, 140, 140, 14, 78, 142, 142,
        16, 80, 144, 144, 18, 82, 146, 146, 20, 84, 148, 148, 22, 86, 150, 150,
        24, 88, 152, 152, 26, 90, 154, 154, 28, 92, 156, 156, 30, 94, 158, 158,
        32, 96, 160, 160, 34, 98, 162, 162, 36, 100, 164, 164, 38, 102, 166, 166,
        40, 104, 168, 168, 42, 106, 170, 170, 44, 108, 172, 172, 46, 110, 174, 174,
        48, 112, 176, 176, 50, 114, 178, 178, 52, 116, 180, 180, 54, 118, 182, 182,
        56, 120, 184, 184, 58, 122, 186, 186, 60, 124, 188, 188, 62, 126, 190, 190,
        191, 191, 127, 63, 189, 189, 125, 61, 187, 187, 123, 59, 185, 185, 121, 57,
        183, 183, 119, 55, 181, 181, 117, 53, 179, 179, 115, 51, 177, 177, 113, 49,
        175, 175, 111, 47, 173, 173, 109, 45, 171, 171, 107, 43, 169, 169, 105, 41,
        167, 167, 103, 39, 165, 165, 101, 37, 163, 163, 99, 35, 161, 161, 97, 33,
        159, 159, 95, 31, 157, 157, 93, 29, 155, 155, 91, 27, 153, 153, 89, 25,
        151, 151, 87, 23, 149, 149, 85, 21, 147, 147, 83, 19, 145, 145, 81, 17,
        143, 143, 79, 15, 141, 141, 77, 13, 139, 139, 75, 11, 137, 137, 73, 9,
        135, 135, 71, 7, 133, 133, 69, 5, 131, 131, 67, 3, 129, 129, 65, 1,
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
        16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
        32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47,
        48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63,
        64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79,
        80, 81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 91, 92, 93, 94, 95,
        96, 97, 98, 99, 100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111,
        112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 123, 124, 125, 126, 127,
        128, 129, 130, 131, 132, 133, 134, 135, 136, 137, 138, 139, 140, 141, 142, 143,
        144, 145, 146, 147, 148, 149, 150, 151, 152, 153, 154, 155, 156, 157, 158, 159,
        160, 161, 162, 163, 164, 165, 166, 167, 168, 169, 170, 171, 172, 173, 174, 175,
        176, 177, 178, 179, 180, 181, 182, 183, 184, 185, 186, 187, 188, 189, 190, 191,
        192, 193, 194, 195, 196, 197, 198, 199, 200, 201, 202, 203, 204, 205, 206, 207,
        208, 209, 210, 211, 212, 213, 214, 215, 216, 217, 218, 219, 220, 221, 222, 223,
        224, 225, 226, 227, 228, 229, 230, 231, 232, 233, 234, 235, 236, 237, 238, 239,
        240, 241, 242, 243, 244, 245, 246, 247, 248, 249, 250, 251, 252, 253, 254, 255,
};

static const u8 kIntegerOfTrits[243] =
{
        0, 1, 2, 4, 5, 6, 8, 9, 10, 16, 17, 18, 20, 21, 22, 24,
        25, 26, 3, 7, 15, 19, 23, 27, 12, 13, 14, 32, 33, 34, 36, 37,
        38, 40, 41, 42, 48, 49, 50, 52, 53, 54, 56, 57, 58, 35, 39, 47,
        51, 55, 59, 44, 45, 46, 64, 65, 66, 68, 69, 70, 72, 73, 74, 80,
        81, 82, 84, 85, 86, 88, 89, 90, 67, 71, 79, 83, 87, 91, 76, 77,
        78, 128, 129, 130, 132, 133, 134, 136, 137, 138, 144, 145, 146, 148, 149, 150,
        152, 153, 154, 131, 135, 143, 147, 151, 155, 140, 141, 142, 160, 161, 162, 164,
        165, 166, 168, 169, 170, 176, 177, 178, 180, 181, 182, 184, 185, 186, 163, 167,
        175, 179, 183, 187, 172, 173, 174, 192, 193, 194, 196, 197, 198, 200, 201, 202,
        208, 209, 210, 212, 213, 214, 216, 217, 218, 195, 199, 207, 211, 215, 219, 204,
        205, 206, 96, 97, 98, 100, 101, 102, 104, 105, 106, 112, 113, 114, 116, 117,
        118, 120, 121, 122, 99, 103, 111, 115, 119, 123, 108, 109, 110, 224, 225, 226,
        228, 229, 230, 232, 233, 234, 240, 241, 242, 244, 245, 246, 248, 249, 250, 227,
        231, 239, 243, 247, 251, 236, 237, 238, 28, 29, 30, 60, 61, 62, 92, 93,
        94, 156, 157, 158, 188, 189, 190, 220, 221, 222, 31, 63, 127, 159, 191, 255,
        252, 253, 254,
};

static const u8 kIntegerOfQuints[125] =
{
        0, 1, 2, 3, 4, 8, 9, 10, 11, 12, 16, 17, 18, 19, 20, 24,
        25, 26, 27, 28, 5, 13, 21, 29, 6, 32, 33, 34, 35, 36, 40, 41,
        42, 43, 44, 48, 49, 50, 51, 52, 56, 57, 58, 59, 60, 37, 45, 53,
        61, 14, 64, 65, 66, 67, 68, 72, 73, 74, 75, 76, 80, 81, 82, 83,
        84, 88, 89, 90, 91, 92, 69, 77, 85, 93, 22, 96, 97, 98, 99, 100,
        104, 105, 106, 107, 108, 112, 113, 114, 115, 116, 120, 121, 122, 123, 124, 101,
        109, 117, 125, 30, 102, 103, 70, 71, 38, 110, 111, 78, 79, 46, 118, 119,
        86, 87, 54, 126, 127, 94, 95, 62, 39, 47, 55, 63, 31,
};

static const u16 kModePercentile[28672] =
{
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 8641, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 7717, 8587, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 7826, 8913, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 4565, 5652, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 4185, 4946, 5326, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9130,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9402,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9674,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8098, 8859,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8315, 8967,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9185, 9674, 9837, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9674, 9891, 8696, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9076, 9348, 8804, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8750, 8967, 7337, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 2772, 0, 761, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 1467, 2174, 3261, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9891, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9511, 9837, 9946,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9728, 9891, 9457,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9891, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9946, 10000, 9946,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9946, 10000, 9620,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9293, 9565, 9076,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9022, 9239, 7500,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9787, 9858, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9929, 9929, 9787, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9858, 9504, 8156, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9787, 8511, 6241, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9504, 7163, 7021, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8369, 3759, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9787, 9858,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9929, 9929, 9858,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9929, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9858, 9858,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9858, 9787, 9716,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9929, 9433, 8440,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9716, 8582, 6454,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9645, 9220, 8440, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9574, 9574, 9504, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6809, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7943, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9929, 10000, 9929,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9929, 10000, 9645,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9858, 9149, 8014,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9716, 9291, 9362,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9929, 10000, 9787,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8865, 5957, 9291,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8227, 7660, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6596, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7872, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 9503, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8696, 9565, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9161, 9752, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 7112, 8199, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7205, 8478, 8789, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 8106, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 7547, 8944, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 7609, 8634, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8137, 7795, 7857, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 4099, 4596, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 3789, 3354, 1863, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9255,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9472,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9783,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8602, 9348,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9006, 9410,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9876, 9969, 9969, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9969, 10000, 9845, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9689, 9783, 9720, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9379, 9689, 8571, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7050, 5963, 6429, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6087, 6708, 7733, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9286, 9565, 8758, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9689, 9534, 8385, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8882, 5683, 6335, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8261, 8292, 6894, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 0, 2702, 5404, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 963, 5839, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9938, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9441, 9845, 9907,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9752, 9938, 9068,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9938, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9969, 10000, 9938,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9627,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9565, 9783, 9472,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9503, 9596, 7919,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9849, 9892, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9957, 9957, 9914, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9892, 9310, 8664, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9763, 8901, 4353, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9634, 8039, 5216, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9138, 5043, 9978, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9849, 9634, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9655, 9828, 8815, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9741, 8427, 6207, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9418, 6616, 6961, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9526, 6530, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7414, 9655, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9978,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9978, 9978,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9978, 9978,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9720, 9914,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9935, 9871, 9914,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9957, 9978,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9978, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9914, 9892,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9871, 9871, 9806,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9892, 9677, 9246,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9806, 9397, 6789,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9935, 9095, 7478, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9828, 9030, 9224, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 4828, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7263, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8513, 8966, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8341, 9957, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9978,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9957, 10000, 9978,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9935, 10000, 9591,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9849, 9052, 7974,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9763, 9289, 9353,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9957, 10000, 9978,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9957, 10000, 9720,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9116, 5539, 9461,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8836, 7672, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7349, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9203, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 9690, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8992, 9690, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9496, 9884, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 7791, 9031, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8333, 9186, 9419, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 6667, 7481, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6357, 6279, 4612, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 7752, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 6899, 8953, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 7636, 8915, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8101, 8101, 7868, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 6860, 7248, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6938, 6202, 3527, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 2674, 5000, 1744, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 5194, 1202, 0, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9729,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8915,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9070, 9109,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9651,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9845,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9147, 9729,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9496, 9884,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8023, 9109,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8450, 8411, 8527,
        10000, 9922, 9961, 9961, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9961, 10000, 9806, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9767, 9884, 9845, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9574, 9729, 8721, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7674, 7442, 8721, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6783, 8876, 8411, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 3256, 5349, 8178, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 3760, 8488, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9186, 9535, 8295, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9729, 9457, 7597, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9302, 6512, 7054, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8798, 8643, 7519, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 3023, 6085, 8256, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 4806, 8876, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 2209, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 4186, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9961, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9922, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9806,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9419, 9651, 9186,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9845, 9729, 8760,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9961, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9922,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9612,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9767, 9884, 9884,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9612, 9806, 8682,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9574, 7209, 7287,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9264, 9147, 7558,
        10000, 10000, 9828, 9897, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9966, 9966, 9966, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9897, 9588, 9210, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9794, 9244, 5739, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9622, 7010, 3986, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8763, 4399, 9897, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9691, 6598, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8041, 9072, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9794, 9691, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9450, 9794, 8591, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9863, 9003, 7354, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9656, 7732, 8488, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9691, 6426, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7973, 9347, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9416, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8144, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9966, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9966, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9863, 9966,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9966, 9931, 9966,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9759, 9828,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9622, 9828, 9553,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9966, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9966, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9897, 9931,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9931, 9931, 9863,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9897, 9588, 9244,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9759, 9313, 5979,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9794, 9003, 7148,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9622, 8213, 7938,
        10000, 9931, 9381, 7388, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9931, 9313, 9519, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 5464, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8007, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8351, 9347, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8282, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9966, 10000, 9931,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9931, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9931, 10000, 9485,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9897, 8557, 6701,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9828, 8660, 9381,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8832, 8591, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7835, 9966, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9931, 10000, 9966,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9966, 10000, 9725,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9381, 5601, 9485,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8832, 7113, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 5842, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7904, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 9820, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9253, 9794, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9588, 9923, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8428, 9227, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8892, 9459, 9562, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 7371, 8170, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7216, 6804, 5412, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 9613, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9588, 9845, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9046, 9691, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9098, 9330, 8711, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 7938, 7912, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7758, 6856, 4304, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8015, 6418, 3686, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6598, 5077, 799, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 6701, 8144, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 7036, 8814, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 7603, 7423, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7990, 8247, 7887, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7629, 6907, 3093, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6366, 6031, 2809, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9871,
        10000, 2113, 1289, 0, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8943,
        10000, 4021, 1727, 2474, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9407, 9304,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9820,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9871,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9253, 9820,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9639, 9897,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8531, 9175,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8789, 8634, 8557,
        10000, 9948, 10000, 9974, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 9742, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9794, 9923, 9897, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9613, 9845, 8918, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8428, 8351, 9278, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7526, 9227, 8840, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 4433, 6237, 8892, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 5180, 8969, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9974, 9871, 9356, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9948, 9845, 9665, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9536, 7500, 8582, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9407, 9536, 8634, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 4175, 7448, 8325, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 5876, 9459, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 3505, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6160, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8943, 9201, 8737, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8660, 9021, 5954, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 5696, 6289, 9433, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9974, 10000,
        10000, 6495, 8196, 9381, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 3325, 7732, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9974, 10000, 10000,
        10000, 6108, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9974, 10000, 9845,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9562, 9768, 9304,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9871, 9768, 8840,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9974, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9974, 10000, 9923,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9485,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9768, 9897, 9820,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9510, 9768, 8557,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9510, 7345, 7706,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9330, 9124, 7809,
        10000, 10000, 9852, 9975, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9975, 9951, 9951, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9877, 9654, 9210, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9728, 9407, 5309, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9580, 7556, 3852, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8790, 4938, 9951, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9679, 7185, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8765, 9012, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9877, 9802, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9753, 9926, 9432, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9827, 8617, 5778, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9383, 7309, 6741, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9605, 4691, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7852, 7679, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9679, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8296, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9679, 9704, 8691, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9728, 9358, 6988, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9778, 8025, 9827, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9975, 10000,
        10000, 9630, 7259, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9975, 9975,
        10000, 9556, 9926, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9901, 9951,
        10000, 6642, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9975, 9951, 9975,
        10000, 8988, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9778, 9778,
        10000, 9951, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9704, 9901, 9654,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9951, 9975,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9951, 9975,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9926, 9926,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9877, 9901, 9852,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9901, 9704, 9111,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9728, 9481, 5605,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9728, 9111, 7827,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9654, 8469, 8123,
        10000, 9951, 9284, 7136, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9926, 9185, 9136, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 4815, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8222, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8370, 8395, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7086, 9975, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8494, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9753, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9951,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9975, 10000, 9975,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9951, 10000, 9531,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9926, 8716, 6938,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9852, 8494, 9160,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9062, 8864, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8272, 9975, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9926, 9975, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9877, 10000, 9506,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9086, 4568, 8988,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8074, 6543, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 5506, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8099, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8101, 8856,
        10000, 10000, 10000, 9935, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7867, 9454,
        10000, 10000, 9519, 9909, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8218, 8010,
        10000, 10000, 9714, 9948, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8453, 8648, 8635,
        10000, 10000, 8895, 9584, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8531, 7724, 4577,
        10000, 9116, 9597, 9714, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7074, 7009, 2809,
        10000, 10000, 8440, 8544, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7620, 3420, 0,
        10000, 8336, 7438, 5514, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6892, 2432, 2978,
        10000, 10000, 10000, 9740, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9766, 9870, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9181, 9727, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9194, 9402, 8674, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8375, 8557, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8283, 7217, 5254, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8466, 7191, 4343, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6931, 5761, 2172, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 6970, 8401, 793, 10000, 10000, 10000, 403, 10000, 10000, 10000, 3576, 10000, 10000, 10000,
        10000, 10000, 8322, 9090, 1886, 10000, 10000, 10000, 1170, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 7919, 7841, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8257, 8492, 8088, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7971, 7529, 4096, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6853, 6814, 3277, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9896,
        10000, 7256, 3134, 1547, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9805,
        10000, 6645, 2627, 3849, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9831, 9948,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9909,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9909,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9454, 9896,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9714, 9883,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9246, 9753,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9363, 9376, 8960,
        10000, 9961, 10000, 9987, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9610, 9727, 9155,
        10000, 9987, 10000, 9792, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9415, 9571, 6554,
        10000, 9779, 9909, 9844, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6502, 6151, 9051,
        10000, 9467, 9805, 8817, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7113, 8153, 9428,
        10000, 8869, 8765, 9389, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 3706, 9012, 10000,
        10000, 7945, 9428, 9077, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6307, 10000, 10000,
        10000, 5072, 8127, 8934, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6411, 9584, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9974, 9909, 9298, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9987, 9831, 9480, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9545, 7282, 8700, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9246, 9337, 8986, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 4980, 8362, 8882, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6463, 9649, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 5683, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6606, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9129, 9168, 8414, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8726, 9025, 5839, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 5904, 6255, 9298, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9987, 10000,
        10000, 6359, 8192, 9285, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 4785, 9038, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9987, 10000, 9987,
        10000, 7048, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9792,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9974, 9935, 9597,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9974, 9883, 9688,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9987, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9987, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9987, 9844,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9987, 9974, 9194,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9779, 9909, 9883,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9480, 9831, 8947,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9623, 7698, 8713,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9324, 9545, 8843,
        10000, 10000, 9922, 9984, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9814, 9783, 9705,
        10000, 9969, 9984, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9860, 9705, 8665,
        10000, 9938, 9627, 9146, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9767, 8773, 9752,
        10000, 9736, 9503, 5155, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9503, 7407, 10000,
        10000, 9658, 8043, 4224, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9348, 9922, 10000,
        10000, 8509, 5342, 9891, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7469, 10000, 10000,
        10000, 9519, 4876, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9488, 10000, 10000,
        10000, 8168, 7562, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9969, 10000, 10000,
        10000, 10000, 9876, 9860, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9689, 9953, 9612, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9845, 8789, 6102, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9317, 7500, 7314, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9425, 5435, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8245, 7593, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9534, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6211, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9689, 9798, 8913, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9814, 9379, 7376, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9969,
        10000, 9674, 8307, 9829, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9969, 9984,
        10000, 9658, 7345, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9969, 9953,
        10000, 9565, 9938, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9814, 9953,
        10000, 7143, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9969, 9953, 9969,
        10000, 9658, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9860, 9938,
        10000, 9953, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9752, 9984, 9643,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9969, 9969,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9907, 9953,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9922, 9953,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9860, 9783, 9845,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9922, 9550, 9270,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9736, 9224, 5606,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9845, 8618, 6040,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9255, 7748, 6693,
        10000, 9953, 9317, 7888, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8571, 10000, 10000,
        10000, 9953, 9363, 9441, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9627, 10000, 10000,
        10000, 4457, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7671, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9006, 9099, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7780, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8742, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9984, 9984, 10000,
        10000, 9674, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9938,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9860, 10000, 9984,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9876, 10000, 9208,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9938, 9068, 6770,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9891, 8975, 9224,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8059, 7981, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6724, 9984, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9876, 9984, 9984,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9922, 10000, 9534,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8804, 3975, 8602,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7640, 5978, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 4674, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7811, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 6121, 7693, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 9882, 10000, 6514, 7169, 8598, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9554, 9921, 10000, 7471, 7510, 4640, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9751, 9921, 10000, 6920, 7130, 4260, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8991, 9450, 10000, 6802, 3827, 3316, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9253, 9646, 9685, 10000, 6068, 1062, 6592, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 7851, 9043, 10000, 406, 0, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8519, 7720, 6422, 10000, 1573, 2464, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 9764, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9751, 9974, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9305, 9843, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9266, 9515, 9056, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8637, 8676, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8322, 7772, 5308, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8965, 7588, 5649, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7667, 6461, 2254, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9096, 9803, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9633, 9869, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8886, 8453, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8991, 9174, 8729, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8978, 8139, 3591, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7746, 6959, 2779, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9948,
        10000, 8231, 3945, 786, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9515,
        10000, 7300, 2910, 4364, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9607, 9659,
        10000, 10000, 9161, 9528, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9030, 9436, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8283, 8467, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9934,
        10000, 8309, 9083, 3709, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9961,
        10000, 8716, 5898, 1809, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9541, 9934,
        10000, 6173, 3054, 3185, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9869, 9961,
        10000, 7025, 2045, 2621, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9332, 9659,
        10000, 4456, 1324, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9358, 9240, 9135,
        10000, 9974, 10000, 9974, 10000, 7824, 5963, 7104, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 9594, 10000, 6553, 7235, 7392, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9817, 9895, 9895, 10000, 5439, 9489, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9476, 9790, 8663, 10000, 7798, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8689, 8611, 9371, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7995, 9345, 8899, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 5505, 7615, 9410, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6225, 9541, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9908, 9122, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9987, 9777, 9672, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9738, 8178, 9017, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9502, 9672, 8768, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 4902, 8349, 8912, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6723, 9646, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 4993, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7969, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9830, 9830, 9738, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9567, 9712, 8362, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6330, 8401, 9803, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9987, 10000,
        10000, 8008, 9201, 9633, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 5229, 8702, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9987, 10000, 10000,
        10000, 7444, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9882,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9607, 9777, 9240,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9934, 9790, 8558,
        10000, 8034, 8794, 9148, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9450, 8100, 8244, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 5780, 9004, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9987, 9895,
        10000, 7326, 9358, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9987, 9214,
        10000, 5583, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9843, 9948, 9856,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9554, 9869, 8834,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9699, 8060, 8126,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9502, 9187, 8204,
        10000, 10000, 9865, 9865, 10000, 9188, 8511, 8375, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9961, 9923, 9981, 10000, 9613, 7427, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9903, 9574, 9381, 10000, 9613, 9942, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9710, 9323, 4545, 10000, 7911, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9710, 8259, 4159, 10000, 9574, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8859, 5377, 9942, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9749, 7950, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9226, 9265, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9845, 9845, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9710, 9942, 9574, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9807, 8414, 5068, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8859, 7369, 5841, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9420, 4043, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7892, 7002, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9807, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8491, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9787, 9826, 9536, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9826, 9594, 6886, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9729, 7060, 8627, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9981, 10000,
        10000, 8956, 4739, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9961, 9981,
        10000, 9110, 9458, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9923, 9961,
        10000, 4816, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9981, 9961, 9981,
        10000, 9458, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9787, 9903,
        10000, 9961, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9729, 9903, 9826,
        10000, 9768, 9381, 7640, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9942, 9981,
        10000, 9671, 8801, 7273, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9981, 9923,
        10000, 9632, 6015, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9884, 9981,
        10000, 8743, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9961, 9923, 9923,
        10000, 9110, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9961, 9903, 9478,
        10000, 7563, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9884, 9691, 6267,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9942, 9691, 8936,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9826, 9284, 9323,
        10000, 9942, 8433, 5706, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9884, 8162, 7872, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 3443, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7195, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8085, 6770, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6673, 9961, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6634, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9981, 9981, 9981,
        10000, 9284, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9981, 10000, 9903,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9961, 10000, 9981,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9942, 10000, 9768,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9981, 9072, 7544,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9942, 8820, 9420,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9400, 8917, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8569, 9923, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9729, 9981, 9981,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9865, 10000, 8781,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9226, 5145, 9400,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8549, 6847, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6383, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9304, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 6352, 7864, 10000, 10000, 10000, 10000, 10000, 10000, 8284, 9045,
        10000, 10000, 10000, 9943, 10000, 6852, 7227, 8705, 10000, 10000, 10000, 10000, 10000, 10000, 7989, 9614,
        10000, 10000, 9489, 9920, 10000, 7693, 7648, 4875, 10000, 10000, 10000, 10000, 10000, 10000, 8943, 8716,
        10000, 10000, 9807, 9955, 10000, 6909, 7034, 4159, 10000, 10000, 10000, 10000, 10000, 9250, 9273, 9102,
        10000, 10000, 9261, 9489, 10000, 7136, 4682, 4239, 10000, 10000, 10000, 10000, 10000, 9080, 8500, 5773,
        10000, 9386, 9727, 9625, 10000, 6705, 2420, 8045, 10000, 10000, 10000, 10000, 10000, 7795, 8114, 3818,
        10000, 10000, 8966, 9011, 10000, 6080, 670, 10000, 10000, 10000, 10000, 10000, 10000, 8205, 5330, 1477,
        10000, 8852, 7943, 5977, 10000, 3068, 5080, 10000, 10000, 10000, 10000, 10000, 10000, 7602, 3739, 4750,
        10000, 10000, 10000, 9795, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9841, 9989, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9466, 9784, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9398, 9545, 8784, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8773, 8989, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8557, 8023, 5614, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9125, 7625, 5261, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7773, 6466, 2705, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9341, 9886, 7432, 10000, 10000, 10000, 1977, 10000, 10000, 10000, 5818, 10000, 10000, 10000,
        10000, 10000, 9716, 9909, 4943, 10000, 10000, 10000, 1295, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8977, 8409, 5386, 10000, 10000, 10000, 898, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9114, 9318, 8568, 2284, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9216, 8352, 3989, 352, 10000, 10000, 10000, 4614, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8000, 7330, 3909, 0, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9932,
        10000, 8523, 4080, 1114, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9909,
        10000, 7250, 2830, 4398, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9909, 9977,
        10000, 10000, 9364, 9705, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9352, 9534, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8170, 8398, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9943,
        10000, 8466, 8920, 3273, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9966,
        10000, 8898, 6511, 2568, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9693, 9943,
        10000, 6739, 3557, 4466, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9909, 9955,
        10000, 7193, 1818, 2955, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9466, 9875,
        10000, 5500, 1648, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9591, 9602, 9182,
        10000, 9977, 9989, 9977, 10000, 7920, 6125, 6875, 10000, 10000, 10000, 10000, 10000, 9602, 9693, 9136,
        10000, 10000, 10000, 9580, 10000, 6773, 7000, 7295, 10000, 10000, 10000, 10000, 10000, 9511, 9432, 6545,
        10000, 9739, 9875, 9830, 10000, 5920, 9511, 10000, 10000, 10000, 10000, 10000, 10000, 7170, 6966, 9409,
        10000, 9307, 9750, 8318, 10000, 7818, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7886, 8795, 9716,
        10000, 8761, 8727, 9568, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 5136, 9443, 10000,
        10000, 8136, 9500, 9023, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7455, 10000, 10000,
        10000, 5443, 8682, 9250, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7080, 9773, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9920, 9068, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9989, 9841, 9636, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9670, 7841, 8750, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9432, 9591, 8841, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 5011, 8909, 9239, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7352, 9852, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6670, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7716, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9852, 9852, 9682, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9648, 9795, 8364, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6432, 8455, 9739, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7966, 9205, 9625, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6307, 9057, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9989, 10000, 10000,
        10000, 8375, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9886,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9966, 9932, 9705,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9955, 9659,
        10000, 8216, 8739, 9284, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9989, 10000,
        10000, 9636, 8080, 8580, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9989,
        10000, 5875, 9170, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9989, 9773,
        10000, 7557, 9295, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9977, 8886,
        10000, 6591, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9830, 9966, 9898,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9534, 9864, 9034,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9739, 8273, 8932,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9557, 9693, 9205,
        10000, 10000, 9833, 9800, 10000, 9400, 8633, 8333, 10000, 10000, 10000, 10000, 10000, 9800, 9833, 9767,
        10000, 9967, 9867, 9967, 10000, 9567, 7767, 10000, 10000, 10000, 10000, 10000, 10000, 9900, 9800, 9100,
        10000, 9967, 9433, 9000, 10000, 9667, 9933, 10000, 10000, 10000, 10000, 10000, 10000, 9833, 9400, 9900,
        10000, 9767, 9167, 3167, 10000, 8233, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9733, 8433, 10000,
        10000, 9633, 8067, 3633, 10000, 9600, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9500, 9867, 10000,
        10000, 8600, 5200, 9967, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8667, 10000, 10000,
        10000, 9433, 5567, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9567, 10000, 10000,
        10000, 8267, 8100, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9900, 10000, 10000,
        10000, 10000, 9900, 9933, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9900, 9933, 9700, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9800, 8167, 4533, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9133, 7500, 6033, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9333, 3467, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7533, 6167, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9367, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 5733, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9767, 9867, 9667, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9767, 9767, 7467, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9967,
        10000, 9733, 7100, 9067, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9167, 4333, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9967, 9967,
        10000, 9267, 9333, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9900, 9967,
        10000, 4800, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9967, 10000, 10000,
        10000, 9200, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9867, 9967,
        10000, 9467, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9900, 9967, 9833,
        10000, 9800, 9467, 8300, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9967, 10000,
        10000, 9733, 9133, 7900, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9967, 9867,
        10000, 9667, 6633, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9900, 9967,
        10000, 8867, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9933, 9933, 9867,
        10000, 8967, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9933, 9533, 9667,
        10000, 6933, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9833, 9567, 6233,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9933, 9300, 7067,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9533, 8633, 8433,
        10000, 9933, 8833, 6400, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8667, 10000, 10000,
        10000, 9933, 8800, 8500, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9467, 10000, 10000,
        10000, 2133, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6800, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8633, 7367, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7267, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7733, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9967, 10000, 10000,
        10000, 9667, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9867,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9933, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9933, 10000, 9467,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9233, 7567,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9967, 8900, 9600,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8600, 8200, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7667, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9800, 10000, 9967,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9833, 10000, 9367,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8533, 3367, 8833,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7400, 6267, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 5667, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8500, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 6538, 8059, 10000, 10000, 8191, 8663, 10000, 10000, 9668, 9930,
        10000, 10000, 10000, 9965, 10000, 7561, 7448, 8566, 10000, 8164, 8706, 8925, 10000, 10000, 9860, 9956,
        10000, 10000, 9790, 9956, 10000, 8531, 8121, 5927, 10000, 9100, 8610, 6748, 10000, 10000, 9379, 8724,
        10000, 10000, 9939, 9939, 10000, 7544, 7981, 4965, 10000, 8365, 8497, 5367, 10000, 9476, 9484, 9213,
        10000, 10000, 9327, 9589, 10000, 7203, 6145, 5411, 10000, 7850, 6075, 3234, 10000, 9502, 8645, 5122,
        10000, 9563, 9712, 9694, 10000, 7115, 3715, 9161, 10000, 7946, 2448, 9187, 10000, 8453, 8103, 4808,
        10000, 10000, 8794, 8986, 10000, 6451, 1530, 10000, 10000, 7063, 988, 10000, 10000, 8733, 4913, 1853,
        10000, 8907, 8007, 5804, 10000, 5175, 6626, 10000, 10000, 4580, 6110, 10000, 10000, 7605, 3313, 5586,
        10000, 10000, 10000, 9790, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9764, 9825,
        10000, 10000, 9930, 9991, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9642, 9659,
        10000, 10000, 9720, 9816, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8969, 9196,
        10000, 9642, 9747, 9091, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9038, 9336, 5629,
        10000, 10000, 9021, 9222, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9309, 7037, 2719,
        10000, 8715, 8217, 5839, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6993, 4213, 5017,
        10000, 9379, 7745, 5455, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8068, 2255, 3942,
        10000, 7885, 6801, 3147, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6250, 2063, 10000,
        10000, 10000, 9624, 9965, 7963, 10000, 10000, 10000, 1276, 10000, 10000, 10000, 4642, 10000, 10000, 10000,
        10000, 10000, 9913, 9965, 5498, 10000, 10000, 10000, 1748, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9344, 8855, 6477, 10000, 10000, 10000, 1136, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9519, 9615, 8942, 2981, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9458, 8916, 4694, 6416, 10000, 10000, 10000, 6215, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8173, 8129, 4860, 664, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9991,
        10000, 8846, 5070, 2159, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9913,
        10000, 7710, 3558, 5717, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9921, 9991,
        10000, 10000, 9659, 9851, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9703, 9545, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8654, 8811, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9878,
        10000, 9056, 9231, 4747, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9983,
        10000, 9257, 7360, 3479, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9808, 9965,
        10000, 7229, 4082, 6040, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9930, 9939,
        10000, 7762, 2535, 4467, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9694, 9913,
        10000, 6565, 3636, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9712, 9843, 8995,
        10000, 9991, 9991, 9974, 10000, 7736, 5883, 7133, 10000, 8767, 7273, 7386, 10000, 9930, 9956, 9843,
        10000, 10000, 9991, 9589, 10000, 6600, 6914, 7404, 10000, 7928, 7343, 7465, 10000, 9808, 9904, 8671,
        10000, 9633, 9834, 9781, 10000, 6320, 9607, 10000, 10000, 5997, 9694, 10000, 10000, 7299, 8698, 9886,
        10000, 9266, 9685, 8392, 10000, 8339, 10000, 10000, 10000, 7911, 10000, 10000, 10000, 8549, 9493, 9843,
        10000, 8470, 8234, 9467, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6862, 9240, 10000,
        10000, 7815, 9432, 8601, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8689, 10000, 10000,
        10000, 4283, 8899, 9432, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7483, 9755, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9948, 9283, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9135, 9371, 9397,
        10000, 10000, 9851, 9720, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9825, 8977, 8872,
        10000, 9650, 8278, 9047, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6661, 9126, 10000,
        10000, 9545, 9703, 9318, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8243, 9677, 10000,
        10000, 4344, 9082, 9449, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7902, 10000, 10000,
        10000, 7526, 9851, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7159, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7622, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9886, 9886, 9720, 6774, 10000, 10000, 10000, 830, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9738, 9773, 8584, 2893, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7019, 8776, 9860, 6512, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8418, 9441, 9764, 0, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7089, 9274, 10000, 3400, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9991, 10000, 9983,
        10000, 9030, 10000, 10000, 2806, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9991, 10000, 9677,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9991, 9956, 9537,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9904, 9729,
        10000, 8330, 8759, 9117, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9554, 8147, 8540, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6355, 9388, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9983, 9974, 9580,
        10000, 8357, 9615, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9991, 9948, 8383,
        10000, 7692, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9633, 9869, 9869,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9309, 9650, 8287,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9738, 8208, 9108,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9554, 9650, 9292,
        10000, 10000, 9888, 9888, 10000, 9588, 8876, 8427, 10000, 9588, 9700, 8801, 10000, 9925, 9738, 9813,
        10000, 10000, 9925, 10000, 10000, 9326, 8015, 10000, 10000, 9738, 9176, 10000, 10000, 9888, 9925, 7790,
        10000, 9963, 9401, 9363, 10000, 9813, 10000, 10000, 10000, 9775, 9888, 10000, 10000, 9813, 8277, 9513,
        10000, 9813, 9401, 4419, 10000, 8839, 10000, 10000, 10000, 9513, 10000, 10000, 10000, 9363, 5543, 10000,
        10000, 9813, 7978, 1648, 10000, 9513, 10000, 10000, 10000, 9775, 10000, 10000, 10000, 8951, 8801, 10000,
        10000, 8614, 4532, 9888, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 5318, 10000, 10000,
        10000, 9588, 3783, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8577, 10000, 10000,
        10000, 7640, 5243, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8390, 10000, 10000,
        10000, 10000, 9925, 9963, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9888, 9775, 8951,
        10000, 9925, 9925, 9963, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9775, 9588, 8090,
        10000, 9850, 9064, 5693, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9738, 7678, 10000,
        10000, 9288, 8427, 7640, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9176, 10000, 10000,
        10000, 9663, 4007, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9251, 10000, 10000,
        10000, 7790, 6292, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6704, 10000, 10000,
        10000, 9139, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 3858, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9813, 9850, 9775, 6967, 10000, 10000, 10000, 5962, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9850, 9813, 8839, 507, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9925,
        10000, 9663, 8052, 9813, 3068, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9963,
        10000, 9513, 6180, 10000, 2360, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9963,
        10000, 9213, 9176, 10000, 271, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9963, 9963,
        10000, 5768, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9963, 10000,
        10000, 8951, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9963, 9963,
        10000, 8315, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9850, 9925, 9888,
        10000, 9738, 9551, 8764, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9925, 9363, 8614, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9963, 9963,
        10000, 9813, 7303, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9888, 9888,
        10000, 9438, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9925, 9625, 9850,
        10000, 9438, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9963, 9476, 9288,
        10000, 6929, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9738, 9401, 4157,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9963, 9251, 6367,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9401, 7865, 7266,
        10000, 10000, 9513, 7416, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7191, 10000, 10000,
        10000, 9963, 9476, 9738, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9588, 10000, 10000,
        10000, 1423, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6704, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9551, 9139, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8876, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8989, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9963,
        10000, 9963, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9963,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9925, 10000, 9963,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9925, 10000, 8876,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9963, 9026, 6891,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9888, 8502, 9064,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8464, 7828, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7566, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9888, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9888, 10000, 9625,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8315, 2622, 8502,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7491, 5281, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 1948, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6816, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 8459, 9403, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 9937, 10000, 8595, 9151, 9675, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9633, 9948, 10000, 8910, 8323, 4423, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9895, 9958, 10000, 7945, 7851, 3826, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9329, 9644, 10000, 7966, 3742, 2757, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9549, 9811, 9759, 10000, 7254, 860, 6373, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8375, 9245, 10000, 6698, 608, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9046, 8354, 7285, 10000, 2662, 5136, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 9769, 10000, 10000, 8134, 8019, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9780, 9927, 10000, 8239, 8857, 8386, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9455, 9853, 10000, 8166, 7421, 3910, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9434, 9539, 8742, 10000, 7589, 3145, 4057, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8847, 8753, 10000, 7610, 1268, 5618, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8417, 7725, 5786, 10000, 5262, 1803, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8952, 8092, 6457, 10000, 4486, 1971, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8155, 7369, 2096, 10000, 1457, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9350, 9885, 10000, 10000, 5325, 7704, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9780, 9948, 10000, 5010, 5556, 5943, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8962, 8407, 10000, 6730, 5723, 2558, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9057, 9193, 8805, 10000, 7034, 5073, 6541, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9203, 8302, 3323, 10000, 6237, 1080, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8113, 7453, 2862, 10000, 2956, 5839, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9969,
        10000, 8648, 5503, 1635, 10000, 0, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9528,
        10000, 7767, 3658, 5199, 10000, 325, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9665, 9602,
        10000, 10000, 9172, 9507, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9224, 9570, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8826, 9015, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9958,
        10000, 8564, 9182, 4822, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9958,
        10000, 9140, 6834, 2222, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9738, 9979,
        10000, 7138, 3229, 4623, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9885, 9937,
        10000, 7683, 3050, 4277, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9287, 9696,
        10000, 6153, 2338, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9476, 9371, 9266,
        10000, 9979, 10000, 9969, 10000, 8899, 8449, 9392, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 9350, 10000, 7998, 9308, 9266, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9843, 9948, 9937, 10000, 6939, 9193, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9528, 9832, 8816, 10000, 8690, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9067, 8983, 9686, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8553, 9654, 9434, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6101, 8270, 9706, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7170, 9727, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9969, 9801, 8574, 10000, 6331, 7317, 9738, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9990, 9727, 9214, 10000, 7338, 8040, 9612, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9602, 7662, 8700, 10000, 7547, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9444, 9518, 8679, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 4214, 8187, 9025, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7065, 9560, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6048, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8637, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9811, 9906, 9727, 10000, 3491, 6195, 9151, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9539, 9769, 7987, 10000, 4885, 8994, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6614, 8291, 9319, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7872, 9004, 9717, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 5996, 8795, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9990, 10000, 10000,
        10000, 7788, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9990, 9927,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9759, 9874, 9361,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9979, 9843, 8480,
        10000, 8658, 9329, 9633, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9990, 10000,
        10000, 9832, 9109, 9046, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7107, 9654, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9990, 9906,
        10000, 8501, 9675, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9990, 9036,
        10000, 6656, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9864, 9927, 9874,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9581, 9885, 8522,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9801, 7904, 8061,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9476, 9130, 8218,
        10000, 10000, 9907, 9969, 10000, 9568, 8611, 7407, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9969, 10000, 9969, 10000, 9383, 7500, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9969, 9660, 9630, 10000, 9228, 9691, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9877, 9444, 5679, 10000, 6296, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9784, 8765, 5895, 10000, 8920, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8920, 6975, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9722, 8858, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9630, 9630, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9938, 9877, 10000, 9506, 7623, 9969, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9815, 9846, 9414, 10000, 9383, 7562, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9846, 8086, 3395, 10000, 9414, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9105, 7222, 5370, 10000, 7531, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9290, 4136, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7932, 7006, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9475, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8735, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9907, 9691, 9290, 10000, 9383, 7809, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9815, 9290, 6512, 10000, 8951, 9907, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9475, 6883, 7469, 10000, 9753, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8765, 2438, 10000, 10000, 9938, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9969, 10000,
        10000, 8704, 9105, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9938, 9969,
        10000, 4352, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9969, 10000, 10000,
        10000, 9630, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9846, 9877,
        10000, 9877, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9753, 9907, 9815,
        10000, 9907, 9506, 7901, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9969,
        10000, 9599, 9074, 6790, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9969, 9907,
        10000, 9599, 4938, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9938, 9969,
        10000, 8611, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9969, 9877, 9907,
        10000, 9352, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9938, 9784, 9568,
        10000, 6420, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9815, 9753, 6574,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9907, 9691, 9105,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9846, 9599, 9568,
        10000, 9969, 8333, 5432, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9815, 8210, 8272, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 3580, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7747, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6914, 3981, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 4691, 9784, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 4568, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9969,
        10000, 8426, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9938,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9969, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9969, 10000, 9846,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9414, 7840,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9938, 9228, 9475,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9691, 8889, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8889, 9938, 10000,
        10000, 9969, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9846, 9969, 9907,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9784, 9969, 8488,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9259, 4753, 9167,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8549, 7191, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6759, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9506, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 8937, 9469, 10000, 10000, 10000, 10000, 10000, 10000, 8384, 9490,
        10000, 10000, 10000, 9946, 10000, 8991, 9436, 9696, 10000, 10000, 10000, 10000, 10000, 10000, 8156, 9707,
        10000, 10000, 9772, 9935, 10000, 9078, 8644, 4328, 10000, 10000, 10000, 10000, 10000, 10000, 9165, 8850,
        10000, 10000, 9870, 9935, 10000, 8134, 7809, 4024, 10000, 10000, 10000, 10000, 10000, 9371, 9360, 9132,
        10000, 10000, 9512, 9761, 10000, 8243, 4620, 4729, 10000, 10000, 10000, 10000, 10000, 9360, 8948, 6670,
        10000, 9664, 9848, 9794, 10000, 7560, 1085, 7354, 10000, 10000, 10000, 10000, 10000, 8351, 8590, 5054,
        10000, 10000, 9241, 9219, 10000, 7603, 553, 10000, 10000, 10000, 10000, 10000, 10000, 8416, 5922, 1952,
        10000, 9143, 8341, 6974, 10000, 3091, 3959, 10000, 10000, 10000, 10000, 10000, 10000, 7972, 4382, 5521,
        10000, 10000, 10000, 9859, 10000, 10000, 8406, 8395, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9881, 9902, 10000, 8514, 9100, 8460, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9566, 9837, 10000, 8265, 7831, 4143, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9577, 9610, 8471, 10000, 7733, 3677, 4447, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8764, 8742, 10000, 7679, 1486, 6833, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8688, 7701, 5152, 10000, 5564, 2375, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9262, 7950, 5748, 10000, 5336, 2169, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7907, 6887, 2560, 10000, 933, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9523, 9935, 7842, 10000, 5293, 7538, 2278, 10000, 10000, 10000, 7061, 10000, 10000, 10000,
        10000, 10000, 9826, 9957, 6204, 5390, 5434, 5705, 1226, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9013, 8492, 7321, 6768, 5792, 3167, 1725, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9067, 9230, 8427, 3547, 7039, 5000, 6920, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9317, 8286, 3818, 7278, 6041, 1605, 10000, 5879, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8037, 7657, 3471, 336, 4078, 6703, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9978,
        10000, 8894, 4794, 1367, 5195, 6247, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9946,
        10000, 7755, 2755, 4902, 1833, 759, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9935, 9989,
        10000, 10000, 9447, 9729, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9382, 9751, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 8709, 8970, 0, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9957,
        10000, 8362, 9295, 4262, 6128, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9946,
        10000, 9121, 7202, 3243, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9685, 9946,
        10000, 7299, 3883, 5998, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9924, 9978,
        10000, 8059, 2473, 4501, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9631, 9870,
        10000, 6573, 2842, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9664, 9783, 9252,
        10000, 9967, 9989, 9978, 10000, 9111, 8655, 9599, 10000, 10000, 10000, 10000, 10000, 9675, 9696, 9089,
        10000, 10000, 10000, 9414, 10000, 8178, 9501, 9685, 10000, 10000, 10000, 10000, 10000, 9685, 9512, 6540,
        10000, 9783, 9957, 9848, 10000, 7169, 9197, 10000, 10000, 10000, 10000, 10000, 10000, 7473, 7245, 9208,
        10000, 9262, 9816, 8482, 10000, 8829, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7863, 8774, 9794,
        10000, 9111, 9143, 9740, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6508, 9707, 10000,
        10000, 8623, 9740, 9447, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8167, 10000, 10000,
        10000, 5618, 9197, 9566, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7614, 9892, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9978, 9816, 8612, 10000, 6475, 7440, 9642, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9989, 9740, 9317, 10000, 7223, 8254, 9718, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9479, 7495, 8308, 10000, 7928, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9187, 9284, 8449, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 4208, 8677, 9306, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7397, 9805, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6952, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8004, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9859, 9881, 9751, 10000, 3612, 6161, 9154, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9631, 9761, 8026, 10000, 4675, 8839, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6356, 8091, 9338, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7722, 8926, 9675, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9978, 10000,
        10000, 6638, 9067, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9989, 10000, 10000,
        10000, 8124, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9924,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9978, 9967, 9751,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9957, 9794,
        10000, 8796, 9403, 9620, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9989, 10000,
        10000, 9816, 9219, 9165, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7007, 9653, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9978, 9653,
        10000, 8579, 9555, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9989, 9967, 8731,
        10000, 7093, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9859, 9924, 9913,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9544, 9892, 8785,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9805, 8525, 8818,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9718, 9577, 9403,
        10000, 10000, 9895, 9895, 10000, 9764, 9003, 7795, 10000, 10000, 10000, 10000, 10000, 9816, 9633, 9869,
        10000, 9974, 9948, 10000, 10000, 9606, 8110, 10000, 10000, 10000, 10000, 10000, 10000, 9843, 9843, 9239,
        10000, 9974, 9318, 9423, 10000, 9449, 9738, 10000, 10000, 10000, 10000, 10000, 10000, 9895, 9528, 9948,
        10000, 9606, 9606, 3753, 10000, 6614, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9816, 8871, 10000,
        10000, 9869, 8819, 4567, 10000, 9029, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9423, 9921, 10000,
        10000, 9029, 6430, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9396, 10000, 10000,
        10000, 9843, 6850, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9738, 10000, 10000,
        10000, 8950, 8556, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9895, 10000, 10000,
        10000, 10000, 9921, 9895, 10000, 9659, 8215, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9711, 9948, 9396, 10000, 9475, 8215, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9843, 7953, 2940, 10000, 9475, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8871, 7113, 4856, 10000, 7638, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9186, 3333, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7585, 6325, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9265, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6404, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9974, 9816, 9528, 10000, 9449, 7874, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9843, 9554, 6798, 10000, 9055, 9921, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9974,
        10000, 9633, 6745, 7507, 10000, 9711, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8924, 2651, 10000, 10000, 9921, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9948, 9974,
        10000, 8688, 8320, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9895, 9974,
        10000, 3412, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9974, 9974, 10000,
        10000, 8924, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9921, 10000,
        10000, 9344, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9895, 9948, 9921,
        10000, 9843, 9318, 8530, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9948, 10000,
        10000, 9554, 9344, 7428, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9974, 9869,
        10000, 9580, 4961, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9895, 9921,
        10000, 8583, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9843, 9921, 9869,
        10000, 9055, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9974, 9501, 9764,
        10000, 5249, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9659, 9580, 5958,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9948, 9633, 7900,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9764, 9003, 8976,
        10000, 9974, 8556, 6089, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8740, 10000, 10000,
        10000, 9921, 8005, 8635, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9528, 10000, 10000,
        10000, 2047, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7139, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7375, 5092, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 5827, 9790, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 5486, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8714, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9974,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9974,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9974, 10000, 9790,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9974, 9580, 8084,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9974, 9423, 9501,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9370, 8871, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8189, 10000, 10000,
        10000, 9974, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9895, 10000, 9948,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9895, 10000, 8294,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8661, 3018, 8898,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7769, 5669, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6273, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9291, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 9517, 9482, 10000, 10000, 8695, 8767, 10000, 10000, 9848, 9955,
        10000, 10000, 10000, 9911, 10000, 9607, 9294, 9714, 10000, 8954, 9088, 9401, 10000, 10000, 9973, 9991,
        10000, 10000, 9848, 9973, 10000, 9660, 9464, 6273, 10000, 9491, 9133, 7283, 10000, 10000, 9669, 9097,
        10000, 10000, 9964, 9964, 10000, 9508, 8722, 6059, 10000, 8686, 8892, 5710, 10000, 9759, 9714, 9258,
        10000, 10000, 9651, 9651, 10000, 9339, 6408, 6023, 10000, 8963, 7480, 4102, 10000, 9696, 9446, 6345,
        10000, 9839, 9911, 9750, 10000, 8785, 2288, 8490, 10000, 9088, 4281, 9374, 10000, 9321, 8919, 5871,
        10000, 10000, 9491, 9410, 10000, 8588, 652, 10000, 10000, 8079, 1171, 10000, 10000, 9276, 5827, 2547,
        10000, 9500, 8758, 6702, 10000, 5237, 5094, 10000, 10000, 6497, 6863, 10000, 10000, 8945, 3798, 6470,
        10000, 10000, 10000, 9857, 10000, 10000, 9401, 8883, 10000, 10000, 10000, 10000, 10000, 10000, 9929, 9875,
        10000, 10000, 9875, 9973, 10000, 9535, 9428, 8481, 10000, 10000, 10000, 10000, 10000, 10000, 9893, 9786,
        10000, 10000, 9643, 9866, 10000, 9196, 8811, 5460, 10000, 10000, 10000, 10000, 10000, 10000, 9249, 9258,
        10000, 9794, 9857, 8615, 10000, 9115, 5746, 5907, 10000, 10000, 10000, 10000, 10000, 9500, 9643, 6139,
        10000, 10000, 9357, 8731, 10000, 8910, 3396, 7918, 10000, 10000, 10000, 10000, 10000, 9723, 8579, 4567,
        10000, 9330, 8177, 5139, 10000, 7391, 3861, 10000, 10000, 10000, 10000, 10000, 10000, 8463, 5282, 6095,
        10000, 9625, 8454, 5496, 10000, 7355, 3029, 10000, 10000, 10000, 10000, 10000, 10000, 9142, 3181, 4942,
        10000, 8972, 7239, 3253, 10000, 2377, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7668, 2869, 10000,
        10000, 10000, 9750, 9920, 9035, 10000, 7015, 8061, 1287, 10000, 10000, 10000, 5326, 10000, 10000, 10000,
        10000, 10000, 9875, 9946, 6783, 6622, 6443, 5630, 1823, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9687, 8713, 8311, 8016, 7212, 3923, 1716, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9732, 9553, 8838, 4334, 8776, 5952, 6997, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9526, 9160, 4620, 8409, 7069, 3101, 10000, 4164, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9080, 8204, 4218, 0, 6729, 6890, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9937,
        10000, 8999, 5541, 2011, 7775, 6845, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9937,
        10000, 8651, 2949, 5040, 1609, 1055, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9991, 9991,
        10000, 10000, 9723, 9786, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9768, 9580, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9374, 9357, 920, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9973,
        10000, 9589, 9741, 6211, 6175, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9902,
        10000, 9705, 8543, 4835, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9902, 9991,
        10000, 8561, 4781, 7122, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9946, 9946,
        10000, 9017, 3467, 5416, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9848, 9929,
        10000, 7971, 4513, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9893, 9911, 9071,
        10000, 9991, 9991, 9973, 10000, 9026, 8668, 9562, 10000, 8856, 7435, 7578, 10000, 9955, 9946, 9830,
        10000, 10000, 10000, 9544, 10000, 8427, 9410, 9812, 10000, 8105, 7534, 7632, 10000, 9866, 9929, 8740,
        10000, 9607, 9866, 9830, 10000, 8034, 9473, 10000, 10000, 6559, 9678, 10000, 10000, 7650, 8874, 9777,
        10000, 9062, 9759, 8356, 10000, 9124, 10000, 10000, 10000, 7828, 10000, 10000, 10000, 8606, 9598, 9884,
        10000, 8660, 8820, 9625, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7811, 9508, 10000,
        10000, 8275, 9714, 9464, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9285, 10000, 10000,
        10000, 5192, 9178, 9732, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8195, 9723, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9982, 9830, 8847, 10000, 6533, 7498, 9276, 10000, 10000, 10000, 10000, 10000, 9321, 9455, 9437,
        10000, 9982, 9705, 9285, 10000, 7516, 8168, 9821, 10000, 10000, 10000, 10000, 10000, 9875, 9053, 8963,
        10000, 9419, 7739, 8525, 10000, 8508, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7140, 9053, 10000,
        10000, 9366, 9383, 9267, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8338, 9786, 10000,
        10000, 3333, 7980, 9348, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8865, 10000, 10000,
        10000, 7194, 9214, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7757, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7954, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9893, 9803, 9741, 8043, 3673, 5585, 9223, 518, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9616, 9786, 8320, 4039, 4450, 8418, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7096, 8704, 9696, 8499, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8257, 9187, 9821, 188, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7167, 9008, 10000, 6810, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9973,
        10000, 8624, 10000, 10000, 1921, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9750,
        10000, 10000, 10000, 10000, 786, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9982, 9643,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9929, 9821,
        10000, 9106, 9473, 9571, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9982, 10000,
        10000, 9884, 9330, 9383, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7685, 9687, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9964, 9535,
        10000, 8937, 9777, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9964, 9946, 8123,
        10000, 7793, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9589, 9848, 9696,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9214, 9678, 8248,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9553, 8374, 8981,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9562, 9598, 9312,
        10000, 10000, 9973, 10000, 10000, 9894, 8750, 8245, 10000, 9947, 9761, 8830, 10000, 9973, 9894, 9814,
        10000, 10000, 10000, 9973, 10000, 9628, 8218, 10000, 10000, 9920, 9122, 10000, 10000, 9920, 9947, 8298,
        10000, 9973, 9973, 9521, 10000, 9840, 9814, 10000, 10000, 9867, 9894, 10000, 10000, 9973, 8564, 9654,
        10000, 9947, 9814, 4681, 10000, 7314, 10000, 10000, 10000, 9335, 10000, 10000, 10000, 9840, 6915, 10000,
        10000, 9894, 9016, 2207, 10000, 9176, 10000, 10000, 10000, 9894, 10000, 10000, 10000, 9681, 8910, 10000,
        10000, 9415, 5372, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6596, 10000, 10000,
        10000, 9840, 4894, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9229, 10000, 10000,
        10000, 9043, 5984, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7872, 10000, 10000,
        10000, 10000, 9973, 9947, 10000, 9894, 8138, 9761, 10000, 10000, 10000, 10000, 10000, 9867, 9920, 9229,
        10000, 9973, 9973, 9574, 10000, 9548, 7872, 10000, 10000, 10000, 10000, 10000, 10000, 9920, 9574, 8378,
        10000, 9441, 9149, 3537, 10000, 9787, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9920, 7713, 10000,
        10000, 9628, 7553, 5000, 10000, 7606, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9495, 10000, 10000,
        10000, 9894, 2473, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9654, 10000, 10000,
        10000, 8351, 3590, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6968, 10000, 10000,
        10000, 9601, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 2713, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9761, 9894, 9628, 7900, 9601, 6383, 10000, 6238, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9894, 9840, 7846, 1501, 8431, 9761, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9867, 7447, 8590, 5791, 9149, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9973, 10000,
        10000, 9521, 3723, 10000, 2788, 9920, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9973, 10000,
        10000, 9681, 6941, 10000, 375, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9947, 10000,
        10000, 3989, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9973, 10000,
        10000, 8803, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9947, 9973,
        10000, 6755, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9787, 9973, 9947,
        10000, 9973, 9734, 8936, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9947, 9920,
        10000, 9867, 9309, 8138, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9973, 9920,
        10000, 9814, 6303, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9947, 10000,
        10000, 8830, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9973, 9787,
        10000, 9441, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9947, 9920, 9681,
        10000, 4734, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9947, 9734, 4388,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9628, 6649,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9787, 8298, 7367,
        10000, 9973, 9309, 7606, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7713, 10000, 10000,
        10000, 9947, 9229, 9814, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9840, 10000, 10000,
        10000, 1383, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6676, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8404, 7340, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7261, 9920, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7048, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8989, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9814,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9920, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9947, 10000, 9548,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9388, 8005,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9441, 9202,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9176, 8644, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8085, 10000, 10000,
        10000, 9973, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9947, 10000, 9973,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9867, 10000, 9202,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8670, 2101, 8537,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7926, 5665, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 2633, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7420, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 9689, 9635, 10000, 10000, 9872, 9699, 10000, 10000, 9954, 9982,
        10000, 10000, 10000, 9991, 10000, 9598, 9644, 9817, 10000, 9909, 9808, 9872, 10000, 10000, 9982, 9991,
        10000, 10000, 9863, 9991, 10000, 9717, 9516, 6840, 10000, 9680, 9562, 6731, 10000, 10000, 9854, 8913,
        10000, 10000, 9973, 9963, 10000, 9489, 9123, 6283, 10000, 9553, 9215, 5772, 10000, 9845, 9799, 9023,
        10000, 10000, 9726, 9735, 10000, 9589, 7178, 6995, 10000, 9489, 6922, 6082, 10000, 9680, 9461, 5479,
        10000, 9927, 9890, 9626, 10000, 9315, 3863, 9151, 10000, 9443, 3224, 8995, 10000, 9324, 8731, 5205,
        10000, 10000, 9361, 9050, 10000, 8594, 1205, 10000, 10000, 8612, 466, 10000, 10000, 9543, 5050, 2356,
        10000, 9553, 8447, 5671, 10000, 6055, 6703, 10000, 10000, 5982, 6146, 10000, 10000, 8868, 3151, 5406,
        10000, 10000, 10000, 9936, 10000, 10000, 9699, 8932, 10000, 10000, 9763, 9068, 10000, 10000, 9900, 9936,
        10000, 10000, 9982, 9982, 10000, 9753, 9306, 8621, 10000, 9616, 9653, 9114, 10000, 10000, 9872, 9881,
        10000, 10000, 9918, 9909, 10000, 9434, 9068, 5918, 10000, 9616, 9215, 6347, 10000, 10000, 9507, 9342,
        10000, 9854, 9854, 8667, 10000, 9352, 5945, 6411, 10000, 9342, 6374, 4886, 10000, 9726, 9817, 6648,
        10000, 10000, 9571, 9224, 10000, 9279, 4703, 8703, 10000, 9406, 4174, 8393, 10000, 9790, 8539, 5598,
        10000, 9598, 8530, 5708, 10000, 8119, 5005, 10000, 10000, 8228, 3288, 10000, 10000, 9005, 4840, 7516,
        10000, 9580, 8749, 4566, 10000, 7425, 4274, 10000, 10000, 8009, 2438, 10000, 10000, 9142, 3580, 6119,
        10000, 8840, 6785, 2511, 10000, 3352, 10000, 10000, 10000, 2950, 10000, 10000, 10000, 8091, 4612, 10000,
        10000, 10000, 9863, 9963, 8995, 10000, 7242, 8110, 804, 10000, 7753, 8804, 4320, 10000, 10000, 10000,
        10000, 10000, 9954, 9982, 6895, 7114, 7023, 5333, 1297, 7288, 8146, 7205, 10000, 10000, 10000, 10000,
        10000, 10000, 9717, 9014, 8311, 8164, 7406, 4018, 1662, 8950, 7562, 3909, 10000, 10000, 10000, 10000,
        10000, 9826, 9680, 9087, 4521, 8986, 5744, 7068, 10000, 8886, 6813, 6676, 10000, 10000, 10000, 10000,
        10000, 9699, 9470, 5562, 8511, 7498, 3963, 10000, 4658, 8347, 2667, 10000, 10000, 10000, 10000, 10000,
        10000, 9434, 8813, 5516, 320, 7160, 7927, 10000, 10000, 7479, 7808, 10000, 10000, 10000, 10000, 9982,
        10000, 9498, 5132, 2594, 7671, 6868, 10000, 10000, 10000, 7598, 10000, 10000, 10000, 10000, 10000, 9991,
        10000, 9160, 3087, 5087, 2274, 1005, 10000, 10000, 10000, 1571, 10000, 10000, 10000, 10000, 9991, 10000,
        10000, 10000, 9781, 9945, 3014, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9863, 9817, 6438, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9534, 9297, 2018, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9973,
        10000, 9689, 9479, 6584, 6502, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9991,
        10000, 9836, 8922, 5635, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9927, 9991,
        10000, 9032, 5169, 7772, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9982, 9945,
        10000, 8822, 3808, 6466, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9954, 9772,
        10000, 8292, 5288, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9909, 9918, 8795,
        10000, 9991, 9991, 9982, 10000, 9233, 8849, 9589, 10000, 9379, 8941, 9370, 10000, 9954, 9963, 9890,
        10000, 10000, 10000, 9626, 10000, 8639, 9489, 9881, 10000, 9160, 9525, 9781, 10000, 9854, 9872, 8886,
        10000, 9525, 9872, 9799, 10000, 8082, 9543, 10000, 10000, 8046, 9443, 10000, 10000, 7087, 8904, 9671,
        10000, 9205, 9653, 8301, 10000, 9178, 10000, 10000, 10000, 9041, 10000, 10000, 10000, 8411, 9333, 9909,
        10000, 9023, 8831, 9781, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7534, 9406, 10000,
        10000, 8584, 9607, 9772, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8959, 10000, 10000,
        10000, 3689, 8694, 9671, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7553, 9388, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9982, 9900, 8968, 10000, 7041, 7790, 9516, 10000, 7973, 7735, 9059, 10000, 9297, 9662, 9763,
        10000, 9982, 9790, 9352, 10000, 7461, 8192, 9900, 10000, 8384, 8557, 9927, 10000, 9863, 9452, 9817,
        10000, 9397, 7653, 8484, 10000, 8758, 10000, 10000, 10000, 8548, 10000, 10000, 10000, 7991, 9863, 10000,
        10000, 9187, 9269, 9123, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9233, 9927, 10000,
        10000, 3635, 8493, 9671, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9196, 10000, 10000,
        10000, 7717, 9479, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7342, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7708, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9918, 9927, 9744, 8201, 3525, 5370, 9251, 1388, 6018, 5845, 9799, 10000, 10000, 10000, 10000,
        10000, 9689, 9836, 8566, 4374, 4073, 8274, 10000, 10000, 6311, 8329, 10000, 10000, 10000, 10000, 10000,
        10000, 7132, 8858, 9598, 8365, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8429, 9388, 9836, 0, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9991,
        10000, 8018, 9461, 10000, 7306, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9991, 9963,
        10000, 9288, 10000, 10000, 2110, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9653,
        10000, 10000, 10000, 10000, 913, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9918, 9196,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9826, 9607,
        10000, 9288, 9425, 9607, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9826, 9242, 9525, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7854, 9735, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9991, 9945, 9507,
        10000, 9105, 9836, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9918, 7863,
        10000, 8941, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9635, 9890, 9735,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9132, 9644, 8438,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9470, 7689, 8374,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9324, 9333, 8977,
        10000, 10000, 9979, 10000, 10000, 9958, 9174, 8475, 10000, 9576, 9831, 8686, 10000, 9915, 9936, 9894,
        10000, 10000, 9958, 10000, 10000, 9894, 8729, 10000, 10000, 9979, 9258, 10000, 10000, 9915, 9958, 8178,
        10000, 10000, 9979, 9386, 10000, 9852, 9936, 10000, 10000, 9831, 9703, 10000, 10000, 10000, 7627, 8898,
        10000, 9894, 9852, 3475, 10000, 7881, 10000, 10000, 10000, 8242, 10000, 10000, 10000, 9619, 4746, 10000,
        10000, 9979, 9047, 2182, 10000, 9089, 10000, 10000, 10000, 9492, 10000, 10000, 10000, 9407, 7373, 10000,
        10000, 9809, 4958, 9936, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 5254, 10000, 10000,
        10000, 9958, 2881, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8708, 10000, 10000,
        10000, 8602, 4470, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 5890, 10000, 10000,
        10000, 10000, 9979, 9979, 10000, 9979, 8623, 9958, 10000, 9894, 9237, 9936, 10000, 9958, 9767, 8877,
        10000, 9979, 10000, 9767, 10000, 9682, 8136, 10000, 10000, 9873, 8750, 10000, 10000, 9936, 9703, 8072,
        10000, 10000, 9131, 3411, 10000, 9788, 10000, 10000, 10000, 9936, 10000, 10000, 10000, 9958, 6525, 10000,
        10000, 9661, 7585, 6208, 10000, 7966, 10000, 10000, 10000, 8220, 10000, 10000, 10000, 9258, 10000, 10000,
        10000, 9936, 2818, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9576, 10000, 10000,
        10000, 8792, 4788, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 4915, 10000, 10000,
        10000, 9725, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 1843, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9894, 9936, 9640, 8521, 9746, 6758, 10000, 3753, 9746, 8771, 10000, 10000, 10000, 10000, 10000,
        10000, 9979, 9809, 8411, 164, 8665, 9746, 10000, 10000, 9576, 9894, 10000, 10000, 10000, 10000, 10000,
        10000, 9958, 7394, 9089, 7324, 9174, 10000, 10000, 10000, 9788, 10000, 10000, 10000, 10000, 9958, 9979,
        10000, 9725, 4216, 10000, 1936, 9788, 10000, 10000, 10000, 9809, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9767, 7924, 10000, 1105, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9979, 10000,
        10000, 5445, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9979, 10000, 9936,
        10000, 8686, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6610, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9979, 10000, 9894,
        10000, 10000, 9661, 9428, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9958, 10000,
        10000, 9936, 9428, 8771, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9979, 9852,
        10000, 9936, 6970, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9703,
        10000, 9449, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9725, 9767,
        10000, 9746, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9873, 9407,
        10000, 5805, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9979, 9873, 4428,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9979, 9534, 4131,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9576, 7818, 6186,
        10000, 10000, 9767, 8030, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7267, 10000, 10000,
        10000, 9958, 9619, 9915, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9386, 10000, 10000,
        10000, 1758, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 6949, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9110, 8347, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9979, 10000, 10000,
        10000, 8263, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7903, 10000, 10000, 7616, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9746, 10000, 10000, 584, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9831,
        10000, 10000, 10000, 10000, 694, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9979, 9979, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9852, 10000, 9301,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9958, 9364, 7839,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9915, 9280, 9555,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8644, 7436, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7945, 9958, 10000,
        10000, 9936, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9958, 10000, 9958,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9979, 10000, 9555,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8475, 2733, 8242,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7225, 6250, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 1483, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6568, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 6206, 10000, 9773, 9509, 7944, 10000, 9927, 9864, 4904, 10000, 9973, 10000,
        10000, 10000, 10000, 9982, 7325, 9736, 9791, 9809, 7361, 9955, 9909, 9636, 2602, 10000, 9973, 9991,
        10000, 10000, 9955, 9991, 7552, 9800, 9554, 6652, 5596, 9936, 9709, 7170, 8271, 10000, 9873, 9290,
        10000, 10000, 9964, 9845, 8025, 9418, 9108, 6470, 4823, 9818, 9336, 6633, 10000, 9882, 9591, 9172,
        10000, 10000, 9900, 9718, 7343, 9572, 7061, 6915, 8344, 9609, 7207, 6297, 10000, 9836, 9490, 5705,
        10000, 9918, 9854, 9536, 2320, 9208, 3621, 8999, 10000, 9190, 3449, 9072, 10000, 9691, 8599, 5523,
        10000, 10000, 9536, 9072, 1947, 8781, 974, 10000, 10000, 9390, 1447, 10000, 10000, 9490, 5951, 3048,
        10000, 9763, 8553, 5842, 6843, 6051, 6178, 10000, 10000, 6733, 7143, 10000, 10000, 9017, 4049, 6497,
        10000, 10000, 10000, 9964, 10000, 10000, 9663, 9299, 10000, 10000, 9854, 9399, 10000, 10000, 9982, 9973,
        10000, 10000, 9964, 9991, 10000, 9591, 9454, 9145, 10000, 9873, 9882, 9063, 10000, 10000, 9955, 9727,
        10000, 10000, 9909, 9836, 10000, 9581, 8944, 6524, 10000, 9736, 9445, 6752, 10000, 10000, 9800, 9527,
        10000, 9873, 9945, 8708, 10000, 9399, 6360, 7106, 10000, 9581, 6606, 6333, 10000, 9809, 9818, 6824,
        10000, 10000, 9754, 9199, 10000, 9536, 4741, 8626, 10000, 9563, 4613, 8617, 10000, 9891, 8944, 5914,
        10000, 9754, 8735, 6142, 10000, 7998, 5742, 10000, 10000, 8308, 3567, 10000, 10000, 9254, 5487, 7470,
        10000, 9791, 8917, 5378, 10000, 7489, 4149, 10000, 10000, 8371, 3167, 10000, 10000, 9263, 4522, 6679,
        10000, 9427, 6979, 2730, 10000, 2866, 10000, 10000, 10000, 4386, 10000, 10000, 10000, 8189, 5560, 10000,
        10000, 10000, 9882, 9973, 9117, 10000, 9500, 9272, 1538, 10000, 7789, 8726, 5296, 10000, 10000, 10000,
        10000, 10000, 9955, 9973, 6797, 9645, 8590, 6779, 1874, 7853, 8280, 6934, 10000, 10000, 10000, 10000,
        10000, 10000, 9763, 8899, 8226, 9727, 7507, 5814, 446, 9045, 7698, 5259, 10000, 10000, 10000, 10000,
        10000, 9864, 9718, 8881, 3339, 9609, 6388, 8162, 10000, 8863, 7043, 7270, 10000, 10000, 10000, 10000,
        10000, 9900, 9481, 4950, 8399, 9035, 3676, 10000, 3785, 8544, 2666, 10000, 10000, 10000, 10000, 10000,
        10000, 9427, 8699, 4868, 173, 7188, 8016, 10000, 10000, 7962, 7689, 10000, 10000, 10000, 10000, 10000,
        10000, 9290, 5105, 2247, 7652, 8517, 10000, 10000, 10000, 8062, 10000, 10000, 10000, 10000, 10000, 9991,
        10000, 9017, 2803, 4986, 773, 1074, 10000, 10000, 10000, 2102, 10000, 10000, 10000, 10000, 9991, 10000,
        10000, 10000, 9891, 9900, 4295, 10000, 8471, 8080, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9736, 9800, 6870, 9518, 8844, 4659, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9554, 9263, 3394, 9227, 5632, 7025, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9991,
        10000, 9563, 9572, 5223, 5150, 9227, 4340, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9991,
        10000, 9864, 8562, 4249, 10000, 8462, 6015, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9918, 9991,
        10000, 8835, 3995, 7288, 10000, 6078, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9991, 9936,
        10000, 9163, 2029, 4095, 10000, 6997, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9945, 9918,
        10000, 7607, 3285, 10000, 10000, 3731, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9827, 9964, 9054,
        10000, 9991, 10000, 9991, 4477, 9472, 8844, 9572, 9463, 9481, 9045, 9399, 10000, 9936, 9982, 9873,
        10000, 10000, 10000, 9390, 5778, 8790, 9299, 9745, 10000, 9181, 9554, 9827, 10000, 9909, 9927, 9090,
        10000, 9336, 9672, 9654, 10000, 8435, 9618, 10000, 10000, 8126, 9654, 10000, 10000, 7762, 8935, 9927,
        10000, 8954, 9600, 7880, 10000, 9363, 10000, 10000, 10000, 9436, 10000, 10000, 10000, 8872, 9618, 9964,
        10000, 8972, 8644, 9682, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7816, 9436, 10000,
        10000, 8253, 9636, 9736, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9099, 10000, 10000,
        10000, 3885, 8535, 9700, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7589, 9363, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9982, 9754, 8817, 10000, 8153, 8808, 9854, 10000, 7989, 7907, 9136, 10000, 9654, 9782, 9845,
        10000, 9991, 9718, 9327, 10000, 8826, 9672, 9918, 10000, 8317, 8681, 9936, 10000, 9900, 9609, 9773,
        10000, 9354, 7525, 8107, 10000, 9108, 10000, 10000, 10000, 8717, 10000, 10000, 10000, 8262, 9773, 10000,
        10000, 9081, 9236, 9181, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9308, 9936, 10000,
        10000, 3940, 8581, 9809, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9345, 10000, 10000,
        10000, 7671, 9591, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7780, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8408, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9891, 9836, 9691, 8772, 6115, 8608, 9809, 1720, 5978, 6242, 9800, 10000, 10000, 10000, 10000,
        10000, 9636, 9763, 8235, 5187, 7398, 9754, 10000, 10000, 6415, 8453, 10000, 10000, 10000, 10000, 10000,
        10000, 6706, 8763, 9500, 8508, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8144, 9163, 9854, 0, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7734, 9545, 10000, 7225, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8981, 10000, 10000, 1165, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9672,
        10000, 10000, 10000, 10000, 555, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9955, 9509,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9864, 9709,
        10000, 9318, 9454, 9600, 10000, 6551, 9126, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9845, 9236, 9691, 10000, 8380, 9973, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7379, 9445, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9927, 9381,
        10000, 8899, 9827, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9991, 9927, 7807,
        10000, 7862, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9718, 9836, 9845,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9372, 9727, 8499,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9663, 8044, 8672,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9518, 9372, 9627,
        10000, 10000, 10000, 10000, 9472, 9912, 9150, 7830, 9971, 9912, 9795, 8358, 10000, 9971, 9941, 9912,
        10000, 10000, 9971, 10000, 7097, 9824, 8768, 10000, 10000, 9971, 9179, 10000, 10000, 9971, 9971, 8680,
        10000, 9971, 9501, 9413, 10000, 9853, 9472, 10000, 10000, 9941, 9912, 10000, 10000, 9941, 8123, 9120,
        10000, 9971, 9912, 2991, 10000, 7566, 10000, 10000, 10000, 8504, 10000, 10000, 10000, 9941, 5865, 10000,
        10000, 9971, 8974, 1261, 10000, 8739, 10000, 10000, 10000, 9677, 10000, 10000, 10000, 9648, 8416, 10000,
        10000, 9883, 5337, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 5660, 10000, 10000,
        10000, 9912, 2933, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9091, 10000, 10000,
        10000, 8651, 4575, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6452, 10000, 10000,
        10000, 10000, 9971, 9941, 10000, 9971, 8358, 9912, 10000, 9971, 9326, 10000, 10000, 10000, 9941, 8974,
        10000, 9941, 9941, 9883, 10000, 9736, 7742, 10000, 10000, 9941, 9003, 10000, 10000, 9941, 9795, 7977,
        10000, 9853, 9531, 2375, 10000, 9589, 10000, 10000, 10000, 9941, 10000, 10000, 10000, 9971, 7126, 10000,
        10000, 9765, 7243, 4194, 10000, 6891, 10000, 10000, 10000, 8563, 10000, 10000, 10000, 9384, 10000, 10000,
        10000, 9883, 2170, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9648, 10000, 10000,
        10000, 8475, 4428, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6276, 10000, 10000,
        10000, 9326, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 2522, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9971, 9648, 8908, 10000, 7918, 10000, 5032, 9765, 9003, 10000, 10000, 10000, 10000, 10000,
        10000, 9971, 9883, 8416, 318, 9267, 9677, 10000, 10000, 9707, 9883, 10000, 10000, 10000, 10000, 9971,
        10000, 9941, 7889, 9208, 7434, 9150, 10000, 10000, 10000, 9853, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9765, 2463, 10000, 874, 9765, 10000, 10000, 10000, 9941, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9824, 7449, 10000, 1793, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9971, 10000,
        10000, 5455, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8886, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9971, 10000,
        10000, 3226, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9971, 10000, 9883,
        10000, 9941, 9707, 8856, 10000, 9707, 8094, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9971,
        10000, 9853, 9267, 7713, 10000, 8798, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9971,
        10000, 9795, 4692, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9941, 9912,
        10000, 8651, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9971,
        10000, 9619, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9971, 9795,
        10000, 3842, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9941, 9941, 5073,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9560, 5425,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9824, 8211, 7302,
        10000, 10000, 9326, 7625, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7625, 10000, 10000,
        10000, 9912, 9208, 9707, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9355, 10000, 10000,
        10000, 674, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 4780, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8680, 8211, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8299, 9824, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7419, 10000, 10000, 8180, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9267, 10000, 10000, 1356, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9971,
        10000, 10000, 10000, 10000, 1629, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9912, 10000, 9971,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9971, 9971, 9619,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9472, 7947,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9413, 9736,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9032, 8065, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8328, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9883, 10000, 9971,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9971, 10000, 9413,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8915, 3519, 9238,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7537, 6569, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 3109, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6950, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 6460, 10000, 9749, 9422, 8307, 10000, 9930, 9937, 5192, 10000, 9986, 9986,
        10000, 10000, 10000, 10000, 8014, 9895, 9895, 9882, 7254, 9868, 9930, 9624, 2348, 10000, 9979, 9986,
        10000, 10000, 9882, 9993, 7784, 9958, 9575, 7436, 6000, 9965, 9645, 7059, 8481, 10000, 9916, 9129,
        10000, 10000, 9993, 9916, 8258, 9791, 9226, 6934, 5373, 9714, 9359, 6780, 10000, 9861, 9784, 9066,
        10000, 10000, 9833, 9547, 7659, 9394, 6976, 7213, 8348, 9756, 7094, 6516, 10000, 9861, 9178, 4662,
        10000, 9728, 9930, 9436, 2474, 9192, 3610, 9206, 10000, 9401, 3157, 9157, 10000, 9610, 8537, 4871,
        10000, 10000, 9700, 8697, 3052, 8948, 1805, 10000, 10000, 9094, 1415, 10000, 10000, 9735, 5784, 2592,
        10000, 9798, 8627, 5547, 7233, 6822, 6997, 10000, 10000, 6564, 6801, 10000, 10000, 9136, 3108, 6348,
        10000, 10000, 10000, 9958, 7017, 10000, 9714, 9185, 8829, 10000, 9854, 9380, 6711, 10000, 9972, 9958,
        10000, 10000, 9972, 10000, 8725, 9875, 9484, 9401, 8209, 9645, 9784, 9024, 5150, 10000, 9979, 9923,
        10000, 10000, 9944, 9889, 8969, 9875, 9254, 7115, 6613, 9721, 9477, 7136, 8955, 10000, 9596, 9338,
        10000, 9923, 9868, 8878, 8634, 9463, 6892, 7470, 4042, 9505, 6753, 6871, 10000, 9833, 9707, 5812,
        10000, 10000, 9596, 9164, 8070, 9561, 5303, 8808, 8230, 9826, 4530, 8913, 10000, 9742, 8446, 3470,
        10000, 9833, 8760, 5652, 2711, 7979, 6293, 10000, 10000, 8118, 4265, 10000, 10000, 9108, 3659, 6537,
        10000, 9923, 9171, 5512, 5477, 7735, 5449, 10000, 10000, 8341, 3317, 10000, 10000, 9164, 2774, 5268,
        10000, 9533, 7275, 2941, 7449, 4620, 10000, 10000, 10000, 3756, 10000, 10000, 10000, 8091, 3854, 10000,
        10000, 10000, 9889, 9979, 9282, 10000, 9659, 9352, 1331, 10000, 9861, 9408, 5031, 10000, 10000, 10000,
        10000, 10000, 9986, 9986, 6955, 9477, 8815, 7157, 2014, 9812, 9456, 7798, 10000, 10000, 10000, 10000,
        10000, 10000, 9812, 9087, 8662, 9659, 8028, 6265, 962, 9916, 7895, 5714, 10000, 10000, 10000, 10000,
        10000, 9679, 9756, 9059, 3993, 9749, 6662, 8592, 10000, 9686, 6913, 7937, 10000, 10000, 10000, 10000,
        10000, 9707, 9638, 5226, 8502, 9247, 3366, 10000, 4829, 9338, 1944, 10000, 10000, 10000, 10000, 10000,
        10000, 9561, 8620, 4906, 439, 7749, 8516, 10000, 10000, 7345, 7770, 10000, 10000, 10000, 10000, 10000,
        10000, 9679, 5749, 2885, 7289, 8369, 10000, 10000, 10000, 8683, 10000, 10000, 10000, 10000, 10000, 9993,
        10000, 9310, 3268, 6237, 1066, 2146, 10000, 10000, 10000, 1150, 10000, 10000, 10000, 10000, 9979, 10000,
        10000, 10000, 9854, 9986, 4990, 10000, 8411, 8125, 10000, 10000, 9345, 8453, 10000, 10000, 10000, 10000,
        10000, 10000, 9951, 9805, 4948, 9456, 9254, 5338, 10000, 9875, 9693, 6592, 10000, 10000, 10000, 10000,
        10000, 10000, 9721, 9275, 4084, 9638, 5875, 7631, 10000, 9533, 5840, 6690, 10000, 10000, 10000, 10000,
        10000, 9721, 9443, 6146, 6209, 8787, 4704, 10000, 10000, 9150, 4446, 10000, 10000, 10000, 10000, 9889,
        10000, 9840, 8613, 4314, 10000, 8174, 6118, 10000, 10000, 8739, 2411, 10000, 10000, 10000, 9986, 9986,
        10000, 8997, 4181, 7484, 10000, 6432, 10000, 10000, 10000, 6404, 10000, 10000, 10000, 10000, 9986, 9916,
        10000, 9303, 2829, 5582, 10000, 7415, 10000, 10000, 10000, 8300, 10000, 10000, 10000, 10000, 9965, 9965,
        10000, 8244, 4578, 10000, 10000, 4746, 10000, 10000, 10000, 2216, 10000, 10000, 10000, 9944, 9902, 8836,
        10000, 9993, 10000, 9986, 4787, 9296, 8864, 9631, 9491, 9672, 9199, 9728, 10000, 9958, 9944, 9742,
        10000, 10000, 9993, 9603, 5965, 8871, 9429, 9652, 10000, 9324, 9554, 9784, 10000, 9812, 9868, 8892,
        10000, 9484, 9812, 9526, 10000, 8718, 9805, 10000, 10000, 8774, 9763, 10000, 10000, 7199, 8927, 9763,
        10000, 8962, 9603, 7826, 10000, 9463, 10000, 10000, 10000, 9631, 10000, 10000, 10000, 8383, 9519, 9951,
        10000, 8488, 8139, 9568, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7505, 9387, 10000,
        10000, 7812, 9380, 9638, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8321, 10000, 10000,
        10000, 2997, 8648, 9777, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7603, 9693, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 9847, 9024, 5617, 8056, 9003, 9972, 9686, 8509, 8557, 9958, 10000, 9443, 9777, 9763,
        10000, 9965, 9693, 9240, 6376, 8425, 9666, 9923, 10000, 8990, 9672, 9993, 10000, 9937, 9526, 9889,
        10000, 9610, 7923, 8571, 10000, 9240, 10000, 10000, 10000, 9345, 10000, 10000, 10000, 7533, 9770, 10000,
        10000, 9449, 9373, 9519, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9038, 9958, 10000,
        10000, 3213, 8920, 9707, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8767, 10000, 10000,
        10000, 7554, 9547, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 7840, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8704, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9916, 9805, 9624, 8544, 6174, 8780, 9819, 864, 6732, 8286, 9937, 10000, 10000, 10000, 10000,
        10000, 9742, 9735, 8202, 3805, 7519, 9930, 10000, 10000, 7617, 9882, 10000, 10000, 10000, 10000, 10000,
        10000, 7366, 9087, 9791, 8279, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8530, 9568, 9840, 0, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9993, 10000,
        10000, 7721, 9415, 10000, 6850, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9979, 9972,
        10000, 8885, 10000, 10000, 760, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9624,
        10000, 10000, 10000, 10000, 1240, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9923, 9275,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9826, 9498,
        10000, 9303, 9603, 9568, 10000, 6641, 9080, 10000, 10000, 7310, 8983, 10000, 10000, 10000, 9986, 10000,
        10000, 9895, 9213, 9672, 10000, 8362, 9972, 10000, 10000, 8007, 9847, 10000, 10000, 10000, 10000, 10000,
        10000, 7854, 9777, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9944, 9331,
        10000, 9122, 9895, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9902, 7868,
        10000, 8223, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9366, 9749, 9652,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9031, 9540, 7965,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9582, 8042, 8460,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9359, 9491, 9387,
        10000, 10000, 9970, 10000, 9104, 10000, 9433, 8985, 9970, 9970, 9851, 8149, 10000, 9940, 9970, 9791,
        10000, 10000, 10000, 9970, 7642, 9731, 9104, 10000, 10000, 9970, 9224, 10000, 10000, 9970, 9851, 8149,
        10000, 10000, 9821, 9552, 10000, 9791, 9672, 10000, 10000, 9791, 9582, 10000, 10000, 9970, 7582, 8866,
        10000, 9851, 9821, 4119, 10000, 8179, 10000, 10000, 10000, 8388, 10000, 10000, 10000, 9672, 4388, 10000,
        10000, 9940, 8567, 657, 10000, 9134, 10000, 10000, 10000, 9134, 10000, 10000, 10000, 9881, 7164, 10000,
        10000, 9881, 2657, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 5910, 10000, 10000,
        10000, 9940, 1731, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8687, 10000, 10000,
        10000, 8716, 5075, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 3940, 10000, 10000,
        10000, 10000, 10000, 10000, 9940, 9970, 8657, 9851, 10000, 9910, 9254, 9731, 10000, 9970, 9940, 8597,
        10000, 9940, 9851, 9701, 9045, 9761, 8000, 10000, 10000, 9940, 8418, 10000, 10000, 9970, 9881, 7313,
        10000, 9940, 9582, 3910, 10000, 9791, 10000, 10000, 10000, 9851, 10000, 10000, 10000, 9970, 6090, 10000,
        10000, 9403, 7701, 5403, 10000, 7881, 10000, 10000, 10000, 7075, 10000, 10000, 10000, 9284, 10000, 10000,
        10000, 9910, 2269, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9522, 10000, 10000,
        10000, 8597, 4209, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 2537, 10000, 10000,
        10000, 9821, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 2090, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9970, 9701, 9761, 8474, 9881, 8328, 10000, 3707, 9970, 9015, 10000, 10000, 10000, 10000, 10000,
        10000, 9970, 9881, 8687, 321, 9582, 9761, 10000, 10000, 9821, 9940, 10000, 10000, 10000, 10000, 10000,
        10000, 9940, 8090, 9493, 7038, 9224, 10000, 10000, 10000, 9851, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9612, 5104, 10000, 209, 9910, 10000, 10000, 10000, 9791, 10000, 10000, 10000, 10000, 9970, 10000,
        10000, 9373, 7403, 10000, 1652, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9970,
        10000, 5672, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9910, 10000,
        10000, 8925, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9970, 10000,
        10000, 4478, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9940, 9910,
        10000, 9940, 9851, 8896, 10000, 9582, 7940, 10000, 10000, 9940, 9075, 10000, 10000, 10000, 10000, 10000,
        10000, 9910, 9642, 8269, 10000, 9224, 10000, 10000, 10000, 9493, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9970, 6328, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9015, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9821, 9612,
        10000, 9194, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9940, 9463,
        10000, 3522, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9910, 9910, 3433,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9970, 9463, 4358,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9910, 7910, 6060,
        10000, 9970, 9910, 8836, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 7373, 10000, 10000,
        10000, 10000, 9910, 9761, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9313, 10000, 10000,
        10000, 1881, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 5940, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9284, 8746, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8090, 9970, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 8448, 10000, 10000, 7693, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 9522, 10000, 10000, 544, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9940,
        10000, 10000, 10000, 10000, 1498, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9970, 9940, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9433,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9910, 9313, 7582,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9940, 9254, 9313,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9433, 7672, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8806, 10000, 10000,
        10000, 9970, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9552,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 9045, 3552, 8896,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 8836, 6478, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 1582, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 6030, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
        10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000, 10000,
};

// END astc-arm-tables

    // Must match the Tables block in the embedded shader.
    constexpr u32 kModesPerSize = 1024;
    constexpr u32 kPartStride = 8;

    constexpr u32 kOffModeCount = 0;
    constexpr u32 kOffModes = kOffModeCount + 16;
    constexpr u32 kOffParts = kOffModes + AstcArmCompute::kSizeCount * kModesPerSize * 4;
    constexpr u32 kOffWUnq = kOffParts + AstcArmCompute::kSizeCount * 1024 * kPartStride;
    constexpr u32 kOffWScr = kOffWUnq + 12 * 32;
    constexpr u32 kOffCUnq = kOffWScr + 12 * 32;
    constexpr u32 kOffCScr = kOffCUnq + 17 * 512;
    constexpr u32 kOffTrits = kOffCScr + 17 * 256;
    constexpr u32 kOffQuints = kOffTrits + 243;
    constexpr u32 kOffPinv = kOffQuints + 125;
    constexpr u32 kMaxGrids = 128;
    constexpr u32 kOffGridCount = kOffPinv + 6 * 13 * 144;
    constexpr u32 kOffGrids = (kOffGridCount + 32 + 1) & ~1u;
    constexpr u32 kOffGinv = kOffGrids + AstcArmCompute::kSizeCount * 2 * kMaxGrids * 2;
    constexpr u32 kTableWords = kOffGinv + 6 * 13 * 144;
    static_assert(kOffGridCount + 32 == kOffGrids, "grids must follow grid_count without padding (std430 uvec2 alignment)");

    // Block dimensions with pseudo-inverse tables: 4, 5, 6, 8, 10, 12.
    static const int kDims[6] = { 4, 5, 6, 8, 10, 12 };

    // Least-squares inverse of the 1D ASTC weight infill (d texels <- m grid points), m x d, row-major,
    // and the inverse of its Gram matrix A^T A, m x m.
    void buildInfillPinv(int d, int m, float* out, float* gram_inv)
    {
        double A[12][12] = {};
        const int D = (1024 + d / 2) / (d - 1);
        for (int s = 0; s < d; ++s)
        {
            int gs = (D * s * (m - 1) + 32) >> 6;
            int js = gs >> 4;
            int fs = gs & 15;
            A[s][js] += (16 - fs) / 16.0;
            if (fs > 0)
                A[s][js + 1] += fs / 16.0;
        }

        // M = A^T A, then invert with Gauss-Jordan.
        double M[12][24] = {};
        for (int i = 0; i < m; ++i)
        {
            for (int j = 0; j < m; ++j)
                for (int s = 0; s < d; ++s)
                    M[i][j] += A[s][i] * A[s][j];
            M[i][m + i] = 1.0;
        }
        for (int c = 0; c < m; ++c)
        {
            int piv = c;
            for (int r = c + 1; r < m; ++r)
                if (std::abs(M[r][c]) > std::abs(M[piv][c])) piv = r;
            for (int k = 0; k < 2 * m; ++k)
                std::swap(M[c][k], M[piv][k]);
            double inv = 1.0 / M[c][c];
            for (int k = 0; k < 2 * m; ++k)
                M[c][k] *= inv;
            for (int r = 0; r < m; ++r)
            {
                if (r == c) continue;
                double f = M[r][c];
                for (int k = 0; k < 2 * m; ++k)
                    M[r][k] -= f * M[c][k];
            }
        }

        for (int j = 0; j < m; ++j)
            for (int k = 0; k < m; ++k)
                gram_inv[j * m + k] = float(M[j][m + k]);

        for (int j = 0; j < m; ++j)
            for (int s = 0; s < d; ++s)
            {
                double v = 0.0;
                for (int k = 0; k < m; ++k)
                    v += M[j][m + k] * A[s][k];
                out[j * d + s] = float(v);
            }
    }

    // (scale, divisor) for ISE bit count, indexed by quant method QUANT_2 .. QUANT_256.
    static const u8 kIseSizes[21][2] = {
        {1,0},{8,2},{2,0},{7,1},{13,2},{3,0},{10,1},{18,2},{4,0},{13,1},{23,2},
        {5,0},{16,1},{28,2},{6,0},{19,1},{33,2},{7,0},{22,1},{38,2},{8,0}
    };

    u32 iseBitCount(u32 count, u32 quant)
    {
        u32 scale = kIseSizes[quant][0];
        u32 div = (kIseSizes[quant][1] << 1) + 1;
        return (scale * count + div - 1) / div;
    }

    bool decodeBlockMode2D(u32 mode, u32& wx, u32& wy, bool& dual, u32& quant, u32& wbits)
    {
        u32 base_quant = (mode >> 4) & 1;
        u32 H = (mode >> 9) & 1;
        u32 D = (mode >> 10) & 1;
        u32 A = (mode >> 5) & 3;
        wx = 0;
        wy = 0;

        if ((mode & 3) != 0)
        {
            base_quant |= (mode & 3) << 1;
            u32 B = (mode >> 7) & 3;
            switch ((mode >> 2) & 3)
            {
                case 0: wx = B + 4; wy = A + 2; break;
                case 1: wx = B + 8; wy = A + 2; break;
                case 2: wx = A + 2; wy = B + 8; break;
                case 3:
                    B &= 1;
                    if (mode & 0x100) { wx = B + 2; wy = A + 2; }
                    else { wx = A + 2; wy = B + 6; }
                    break;
            }
        }
        else
        {
            base_quant |= ((mode >> 2) & 3) << 1;
            if (((mode >> 2) & 3) == 0)
                return false;
            u32 B = (mode >> 9) & 3;
            switch ((mode >> 7) & 3)
            {
                case 0: wx = 12; wy = A + 2; break;
                case 1: wx = A + 2; wy = 12; break;
                case 2: wx = A + 6; wy = B + 6; D = 0; H = 0; break;
                case 3:
                    switch ((mode >> 5) & 3)
                    {
                        case 0: wx = 6; wy = 10; break;
                        case 1: wx = 10; wy = 6; break;
                        default: return false;
                    }
                    break;
            }
        }

        u32 count = wx * wy * (D + 1);
        quant = (base_quant - 2) + 6 * H;
        dual = D != 0;
        wbits = iseBitCount(count, quant);
        return count <= 64 && wbits >= 24 && wbits <= 96;
    }

    // Highest color quant (QUANT_6 = 4 .. QUANT_256 = 20) that fits, or 255.
    u32 colorQuantFor(u32 values, int avail_bits)
    {
        for (int q = 20; q >= 4; --q)
            if (int(iseBitCount(values, u32(q))) <= avail_bits)
                return u32(q);
        return 255;
    }

    u32 hash52(u32 inp)
    {
        inp ^= inp >> 15;
        inp *= 0xEEDE0891u;
        inp ^= inp >> 5;
        inp += inp << 16;
        inp ^= inp >> 7;
        inp ^= inp >> 3;
        inp ^= inp << 6;
        inp ^= inp >> 17;
        return inp;
    }

    int selectPartition(int seed, int x, int y, int partition_count, bool small_block)
    {
        if (small_block)
        {
            x <<= 1;
            y <<= 1;
        }
        seed += (partition_count - 1) * 1024;
        u32 rnum = hash52(u32(seed));

        u8 s[13];
        s[1] = rnum & 0xF;
        s[2] = (rnum >> 4) & 0xF;
        s[3] = (rnum >> 8) & 0xF;
        s[4] = (rnum >> 12) & 0xF;
        s[5] = (rnum >> 16) & 0xF;
        s[6] = (rnum >> 20) & 0xF;
        s[7] = (rnum >> 24) & 0xF;
        s[8] = (rnum >> 28) & 0xF;
        s[9] = (rnum >> 18) & 0xF;
        s[10] = (rnum >> 22) & 0xF;
        s[11] = (rnum >> 26) & 0xF;
        s[12] = ((rnum >> 30) | (rnum << 2)) & 0xF;
        for (int i = 1; i <= 12; ++i)
            s[i] = u8(s[i] * s[i]);

        int sh1, sh2;
        if (seed & 1)
        {
            sh1 = (seed & 2) ? 4 : 5;
            sh2 = (partition_count == 3) ? 6 : 5;
        }
        else
        {
            sh1 = (partition_count == 3) ? 6 : 5;
            sh2 = (seed & 2) ? 4 : 5;
        }
        int sh3 = (seed & 0x10) ? sh1 : sh2;

        s[1] >>= sh1; s[2] >>= sh2; s[3] >>= sh1; s[4] >>= sh2;
        s[5] >>= sh1; s[6] >>= sh2; s[7] >>= sh1; s[8] >>= sh2;
        s[9] >>= sh3; s[10] >>= sh3; s[11] >>= sh3; s[12] >>= sh3;

        int a = int((s[1] * x + s[2] * y + (rnum >> 14)) & 0x3F);
        int b = int((s[3] * x + s[4] * y + (rnum >> 10)) & 0x3F);
        int c = int((s[5] * x + s[6] * y + (rnum >> 6)) & 0x3F);
        int d = int((s[7] * x + s[8] * y + (rnum >> 2)) & 0x3F);

        if (partition_count <= 3) d = 0;
        if (partition_count <= 2) c = 0;
        if (partition_count <= 1) b = 0;

        if (a >= b && a >= c && a >= d) return 0;
        if (b >= c && b >= d) return 1;
        if (c >= d) return 2;
        return 3;
    }

    std::vector<u32> buildTables(std::string& error)
    {
        std::vector<u32> data(kTableWords, 0);

        for (int si = 0; si < AstcArmCompute::kSizeCount; ++si)
        {
            const u32 bw = u32(kSizes[si][0]);
            const u32 bh = u32(kSizes[si][1]);

            struct Mode { u32 bits, wx, wy, quant, dual, cq1, cq2; };
            std::vector<Mode> list;
            for (u32 m = 0; m < 2048; ++m)
            {
                u32 wx, wy, quant, wbits;
                bool dual;
                if (!decodeBlockMode2D(m, wx, wy, dual, quant, wbits))
                    continue;
                if (wx > bw || wy > bh)
                    continue;
                bool dup = false;
                for (const Mode& e : list)
                    dup |= (e.wx == wx && e.wy == wy && e.quant == quant && e.dual == u32(dual));
                if (dup)
                    continue;
                // Dual plane: 1 partition only; the 2-bit plane-2 component selector sits below the weights.
                u32 cq1 = colorQuantFor(6, 128 - 17 - int(wbits) - (dual ? 2 : 0));
                u32 cq2 = dual ? 255 : colorQuantFor(12, 128 - 29 - int(wbits));
                if (cq1 == 255 && cq2 == 255)
                    continue;
                list.push_back({ m, wx, wy, quant, u32(dual), cq1, cq2 });
            }
            std::sort(list.begin(), list.end(), [](const Mode& a, const Mode& b)
            {
                if (a.dual != b.dual) return a.dual < b.dual;
                if (a.wx != b.wx) return a.wx < b.wx;
                if (a.wy != b.wy) return a.wy < b.wy;
                return a.quant < b.quant;
            });
            if (list.size() > kModesPerSize)
            {
                error = "ASTC arm: block mode table overflow";
                return {};
            }
            data[kOffModeCount + si] = u32(list.size());
            for (size_t i = 0; i < list.size(); ++i)
            {
                // Grid lists: modes are sorted by (dual, wx, wy), so each grid is a contiguous range.
                const u32 list_index = si * 2 + list[i].dual;
                u32& count = data[kOffGridCount + list_index];
                u32* grids = &data[kOffGrids + list_index * kMaxGrids * 2];
                const u32 shape = list[i].wx | (list[i].wy << 8);
                const u32 percentile = kModePercentile[si * 2048 + list[i].bits];
                if (count == 0 || (grids[(count - 1) * 2 + 1] & 0xFFFF) != shape)
                {
                    if (count == kMaxGrids)
                    {
                        error = "ASTC arm: grid table overflow";
                        return {};
                    }
                    grids[count * 2 + 0] = u32(i);
                    grids[count * 2 + 1] = shape | (0xFFFFu << 16);
                    ++count;
                }
                u32& g = grids[(count - 1) * 2 + 1];
                g = (g & 0xFFFF) | (std::min(g >> 16, percentile) << 16);
                grids[(count - 1) * 2 + 0] += 1u << 16;

                u32* dst = &data[kOffModes + (si * kModesPerSize + u32(i)) * 4];
                dst[0] = list[i].bits;
                dst[1] = list[i].wx | (list[i].wy << 8);
                dst[2] = list[i].quant | (list[i].dual << 8);
                dst[3] = list[i].cq1 | (list[i].cq2 << 8) | (u32(kModePercentile[si * 2048 + list[i].bits]) << 16);
            }

            const u32 ntex = bw * bh;
            const bool small_block = ntex < 32;
            std::vector<std::array<u32, 5>> seen;
            for (int seed = 0; seed < 1024; ++seed)
            {
                std::array<u32, 5> mask {};
                u32 ones = 0;
                for (u32 y = 0; y < bh; ++y)
                for (u32 x = 0; x < bw; ++x)
                {
                    u32 t = y * bw + x;
                    if (selectPartition(seed, int(x), int(y), 2, small_block) == 1)
                    {
                        mask[t >> 5] |= 1u << (t & 31);
                        ++ones;
                    }
                }
                u32* dst = &data[kOffParts + (si * 1024 + u32(seed)) * kPartStride];
                for (int k = 0; k < 5; ++k)
                    dst[k] = mask[k];

                bool valid = ones > 0 && ones < ntex;
                if (valid)
                {
                    std::array<u32, 5> canon = mask;
                    if (canon[0] & 1)
                    {
                        for (u32 t = 0; t < ntex; ++t)
                            canon[t >> 5] ^= 1u << (t & 31);
                    }
                    valid = std::find(seen.begin(), seen.end(), canon) == seen.end();
                    if (valid)
                        seen.push_back(canon);
                }
                dst[7] = valid ? 1u : 0u;
            }
        }

        for (u32 i = 0; i < 12 * 32; ++i)
        {
            data[kOffWUnq + i] = kWeightUnquant[i];
            data[kOffWScr + i] = kWeightScramble[i];
        }
        for (u32 i = 0; i < 17 * 512; ++i)
            data[kOffCUnq + i] = kColorUnquantToUquant[i];
        for (u32 i = 0; i < 17 * 256; ++i)
            data[kOffCScr + i] = kColorUquantToScrambled[i];
        for (u32 i = 0; i < 243; ++i)
            data[kOffTrits + i] = kIntegerOfTrits[i];
        for (u32 i = 0; i < 125; ++i)
            data[kOffQuints + i] = kIntegerOfQuints[i];

        for (int di = 0; di < 6; ++di)
        {
            const int d = kDims[di];
            for (int m = 2; m <= std::min(d, 12); ++m)
            {
                float pinv[144];
                float ginv[144];
                buildInfillPinv(d, m, pinv, ginv);
                std::memcpy(&data[kOffPinv + (di * 13 + m) * 144], pinv, size_t(m * d) * sizeof(float));
                std::memcpy(&data[kOffGinv + (di * 13 + m) * 144], ginv, size_t(m * m) * sizeof(float));
            }
        }

        return data;
    }

} // namespace

    int AstcArmCompute::sizeIndex(int block_w, int block_h)
    {
        for (int i = 0; i < kSizeCount; ++i)
            if (kSizes[i][0] == block_w && kSizes[i][1] == block_h)
                return i;
        return -1;
    }

    void AstcArmCompute::sizeDims(int index, int& block_w, int& block_h)
    {
        index = std::clamp(index, 0, kSizeCount - 1);
        block_w = kSizes[index][0];
        block_h = kSizes[index][1];
    }

    AstcArmComputeAvailability queryAstcArmCompute(VkPhysicalDevice)
    {
        return { true, "ASTC arm compute available (all 2D LDR footprints)" };
    }

    bool AstcArmCompute::buildSize(int si, u32 ntop, std::string& error)
    {
        SizePipe& pipe = m_sizes[si];
        const char* envDefines = std::getenv("ASTC_ARM_DEFINES");
        const std::string defineKey = envDefines ? envDefines : "";
        if (pipe.pipeline[0] && pipe.maxTop == ntop && pipe.defineKey == defineKey)
            return true;
        // Effort / ntop / defines changed: drop the previous specialization for this footprint.
        if (pipe.pipeline[0])
        {
            for (int p = 0; p < kPassCount; ++p)
            {
                if (pipe.pipeline[p]) vkDestroyPipeline(m_device, pipe.pipeline[p], nullptr);
                if (pipe.shader[p]) vkDestroyShaderModule(m_device, pipe.shader[p], nullptr);
                pipe.pipeline[p] = VK_NULL_HANDLE;
                pipe.shader[p] = VK_NULL_HANDLE;
            }
            pipe.maxTop = 0;
            pipe.defineKey.clear();
        }

        std::string defines;
        if (envDefines)
        {
            // "A=1;B" -> "#define A 1\n#define B\n"
            std::string list = envDefines;
            size_t start = 0;
            while (start < list.size())
            {
                size_t end = list.find(';', start);
                std::string item = list.substr(start, end == std::string::npos ? std::string::npos : end - start);
                size_t eq = item.find('=');
                if (!item.empty())
                    defines += "#define " + (eq == std::string::npos ? item : item.substr(0, eq) + " " + item.substr(eq + 1)) + "\n";
                if (end == std::string::npos) break;
                start = end + 1;
            }
        }
        // Keep private top-N arrays tight: register pressure in sweep scales with MAX_TOP.
        if (defines.find("MAX_TOP") == std::string::npos)
            defines += "#define MAX_TOP " + std::to_string(ntop) + "\n";
        // ntop==1: skip shape counting-sort; refine candidates in buffer order.
        if (ntop == 1 && defines.find("TUNE_DIRECT_REFINE") == std::string::npos
            && defines.find("TUNE_SORT_REFINE") == std::string::npos)
            defines += "#define TUNE_DIRECT_REFINE\n";

        Compiler compiler;
        const std::string name = std::to_string(kSizes[si][0]) + "x" + std::to_string(kSizes[si][1]);
        for (int pass = 0; pass < kPassCount; ++pass)
        {
            char buffer[128];
            std::snprintf(buffer, sizeof(buffer), "#define DIM_X %d\n#define DIM_Y %d\n#define SIZE_INDEX %d\n#define PASS %d\n",
                kSizes[si][0], kSizes[si][1], si, pass);
            std::string preamble = buffer + defines;
            Shader shader = compiler.compile(kAstcArmSource, ShaderStage::Compute, preamble.c_str());
            if (!shader)
            {
                error = "ASTC arm shader compile failed for " + name + ":\n" + shader.log;
                return false;
            }
            pipe.shader[pass] = Compiler::createShaderModule(m_device, shader);

            VkComputePipelineCreateInfo pipeInfo {
                .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = pipe.shader[pass], .pName = "main" },
                .layout = m_pipeline_layout,
            };
            if (vkCreateComputePipelines(m_device, VK_NULL_HANDLE, 1, &pipeInfo, nullptr, &pipe.pipeline[pass]) != VK_SUCCESS)
            {
                error = "ASTC arm: pipeline failed for " + name;
                return false;
            }
        }
        pipe.maxTop = ntop;
        pipe.defineKey = defineKey;
        return true;
    }

    AstcArmCompute::~AstcArmCompute()
    {
        destroy();
    }

    void AstcArmCompute::destroy()
    {
        if (m_device == VK_NULL_HANDLE)
            return;
        if (m_desc_pool) vkDestroyDescriptorPool(m_device, m_desc_pool, nullptr);
        if (m_tables) vkDestroyBuffer(m_device, m_tables, nullptr);
        if (m_tables_memory) vkFreeMemory(m_device, m_tables_memory, nullptr);
        m_tables = VK_NULL_HANDLE;
        m_tables_memory = VK_NULL_HANDLE;
        if (m_sampler) vkDestroySampler(m_device, m_sampler, nullptr);
        for (auto& s : m_sizes)
        {
            for (int p = 0; p < kPassCount; ++p)
            {
                if (s.pipeline[p]) vkDestroyPipeline(m_device, s.pipeline[p], nullptr);
                if (s.shader[p]) vkDestroyShaderModule(m_device, s.shader[p], nullptr);
            }
            s = {};
        }
        if (m_pipeline_layout) vkDestroyPipelineLayout(m_device, m_pipeline_layout, nullptr);
        if (m_set_layout) vkDestroyDescriptorSetLayout(m_device, m_set_layout, nullptr);
        m_desc_pool = VK_NULL_HANDLE;
        m_sampler = VK_NULL_HANDLE;
        m_pipeline_layout = VK_NULL_HANDLE;
        m_set_layout = VK_NULL_HANDLE;
        m_device = VK_NULL_HANDLE;
        m_physical = VK_NULL_HANDLE;
        m_submitter = nullptr;
        m_pool = VK_NULL_HANDLE;
        m_ready = false;
    }

    u32 AstcArmCompute::findMemoryType(u32 typeBits, VkMemoryPropertyFlags props) const
    {
        VkPhysicalDeviceMemoryProperties memProps;
        vkGetPhysicalDeviceMemoryProperties(m_physical, &memProps);
        for (u32 i = 0; i < memProps.memoryTypeCount; ++i)
            if ((typeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & props) == props)
                return i;
        return 0;
    }

    void AstcArmCompute::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                   VkMemoryPropertyFlags props,
                                   VkBuffer& buffer, VkDeviceMemory& memory) const
    {
        VkBufferCreateInfo info { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
        vkCreateBuffer(m_device, &info, nullptr, &buffer);
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(m_device, buffer, &req);
        VkMemoryAllocateInfo alloc { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = findMemoryType(req.memoryTypeBits, props) };
        vkAllocateMemory(m_device, &alloc, nullptr, &memory);
        vkBindBufferMemory(m_device, buffer, memory, 0);
    }

    VkResult AstcArmCompute::submitOneTime(const std::function<void(VkCommandBuffer)>& record) const
    {
        VkCommandBufferAllocateInfo alloc { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = m_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(m_device, &alloc, &cmd);
        VkCommandBufferBeginInfo begin { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        vkBeginCommandBuffer(cmd, &begin);
        record(cmd);
        vkEndCommandBuffer(cmd);
        const VkResult submitted = m_submitter->submitAndWait(cmd);
        vkFreeCommandBuffers(m_device, m_pool, 1, &cmd);
        return submitted;
    }

    bool AstcArmCompute::create(VkPhysicalDevice physical, VkDevice device,
                             QueueSubmitter& submitter, VkCommandPool pool, Allocator& allocator, std::string& error)
    {
        destroy();
        m_physical = physical;
        m_device = device;
        m_submitter = &submitter;
        m_pool = pool;
        m_allocator = &allocator;

        std::vector<u32> tables = buildTables(error);
        if (tables.empty())
        {
            destroy();
            return false;
        }
        const VkDeviceSize tableBytes = tables.size() * sizeof(u32);
        createBuffer(tableBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
            m_tables, m_tables_memory);
        {
            void* mapped = nullptr;
            vkMapMemory(m_device, m_tables_memory, 0, tableBytes, 0, &mapped);
            std::memcpy(mapped, tables.data(), size_t(tableBytes));
            vkUnmapMemory(m_device, m_tables_memory);
        }
        m_tables_bytes = tableBytes;

        VkDescriptorSetLayoutBinding bindings[10] = {
            { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 9, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 10, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        };
        VkDescriptorSetLayoutCreateInfo setInfo { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 10, .pBindings = bindings };
        if (vkCreateDescriptorSetLayout(m_device, &setInfo, nullptr, &m_set_layout) != VK_SUCCESS)
        {
            error = "ASTC arm: set layout failed";
            destroy();
            return false;
        }

        VkPushConstantRange push { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = sizeof(PushConstants) };
        VkPipelineLayoutCreateInfo plInfo { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &m_set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
        if (vkCreatePipelineLayout(m_device, &plInfo, nullptr, &m_pipeline_layout) != VK_SUCCESS)
        {
            error = "ASTC arm: pipeline layout failed";
            destroy();
            return false;
        }

        VkDescriptorPoolSize poolSizes[2] = {
            { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 },
            { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 9 },
        };
        VkDescriptorPoolCreateInfo poolInfo {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
            .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = poolSizes,
        };
        if (vkCreateDescriptorPool(m_device, &poolInfo, nullptr, &m_desc_pool) != VK_SUCCESS)
        {
            error = "ASTC arm: descriptor pool failed";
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
            .maxLod = 1.0f,
        };
        if (vkCreateSampler(m_device, &samplerInfo, nullptr, &m_sampler) != VK_SUCCESS)
        {
            error = "ASTC arm: sampler failed";
            destroy();
            return false;
        }
        m_ready = true;
        return true;
    }

    AstcArmComputeEncodeResult AstcArmCompute::encodeFromImage(
        VkImage /*src_image*/, VkImageView src_view,
        u32 width, u32 height,
        int block_w, int block_h,
        int effort,
        VkFormat bc_format,
        ImageAllocation* out_alloc, VkImageView* out_view,
        u8* out_blocks, u64 out_bytes)
    {
        AstcArmComputeEncodeResult result;
        if (!ready())
        {
            result.error = "ASTC arm not initialized";
            return result;
        }

        const int si = sizeIndex(block_w, block_h);
        if (si < 0)
        {
            result.error = "ASTC arm: unsupported block size";
            return result;
        }
        u32 ntop = kTopCount[std::clamp(effort, 0, 3)];
        if (const char* env = std::getenv("ASTC_ARM_NTOP"))
            ntop = u32(std::clamp(std::atoi(env), 1, 16));
        if (!buildSize(si, ntop, result.error))
            return result;
        const SizePipe& pipe = m_sizes[si];

        // Match mango TextureCompression for this footprint (any UNORM size works for byte count).
        u32 tc_id = TextureCompression::ASTC_UNORM_4x4;
        static const u32 kTc[kSizeCount] = {
            TextureCompression::ASTC_UNORM_4x4,
            TextureCompression::ASTC_UNORM_5x4,
            TextureCompression::ASTC_UNORM_5x5,
            TextureCompression::ASTC_UNORM_6x5,
            TextureCompression::ASTC_UNORM_6x6,
            TextureCompression::ASTC_UNORM_8x5,
            TextureCompression::ASTC_UNORM_8x6,
            TextureCompression::ASTC_UNORM_8x8,
            TextureCompression::ASTC_UNORM_10x5,
            TextureCompression::ASTC_UNORM_10x6,
            TextureCompression::ASTC_UNORM_10x8,
            TextureCompression::ASTC_UNORM_10x10,
            TextureCompression::ASTC_UNORM_12x10,
            TextureCompression::ASTC_UNORM_12x12,
        };
        TextureCompression tc(kTc[si]);
        const u64 need = tc.getBlockBytes(int(width), int(height));
        if (out_blocks && out_bytes < need)
        {
            result.error = "ASTC arm: output buffer too small";
            return result;
        }

        const u32 blocksX = (width + u32(block_w) - 1u) / u32(block_w);
        const u32 blocksY = (height + u32(block_h) - 1u) / u32(block_h);
        const VkDeviceSize blockSize = need;

        VkBuffer blockBuf = VK_NULL_HANDLE;
        VkDeviceMemory blockMem = VK_NULL_HANDLE;
        createBuffer(blockSize,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, blockBuf, blockMem);

        VkImage bcImage = VK_NULL_HANDLE;
        ImageAllocation bcAlloc;
        VkDeviceMemory bcMem = VK_NULL_HANDLE;
        VkImageView bcView = VK_NULL_HANDLE;
        if (out_alloc && sampledBlockImageSupported(m_physical, bc_format))
        {
            VkImageCreateInfo imageInfo {
                .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                .imageType = VK_IMAGE_TYPE_2D,
                .format = bc_format,
                .extent = { width, height, 1 },
                .mipLevels = 1, .arrayLayers = 1,
                .samples = VK_SAMPLE_COUNT_1_BIT,
                .tiling = VK_IMAGE_TILING_OPTIMAL,
                .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            };
            bcAlloc = m_allocator->createImage(imageInfo, MemoryUsage::GpuOnly);
            if (!bcAlloc)
            {
                result.error = "block image allocation failed";
                return result;
            }
            bcImage = bcAlloc.image;
            VkImageViewCreateInfo viewInfo {
                .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                .image = bcImage, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = bc_format,
                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
            };
            vkCreateImageView(m_device, &viewInfo, nullptr, &bcView);
        }

        VkDescriptorSet descSet = VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo dsAlloc { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = m_desc_pool, .descriptorSetCount = 1, .pSetLayouts = &m_set_layout };
        vkAllocateDescriptorSets(m_device, &dsAlloc, &descSet);

        VkDescriptorImageInfo imageInfo { .sampler = m_sampler, .imageView = src_view, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkDescriptorBufferInfo bufferInfo { .buffer = blockBuf, .offset = 0, .range = blockSize };
        const bool debug = std::getenv("ASTC_ARM_DEBUG") != nullptr;
        const VkDeviceSize debugBytes = VkDeviceSize(blocksX) * blocksY * sizeof(float);
        VkBuffer debugBuf = VK_NULL_HANDLE;
        VkDeviceMemory debugMem = VK_NULL_HANDLE;
        createBuffer(debug ? debugBytes : 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, debugBuf, debugMem);

        // Scratch per block: candidate records, sweep partials, ranked candidate words, refined results.
        const u32 ntex = u32(block_w * block_h);
        const u32 recWords = 25 + (ntex + 31) / 32 + ntex;
        u32 nslots = kSlotCount[std::clamp(effort, 0, 3)];
        // TUNE_DUAL_ONLY: e0 keeps the winning dual plane and skips the 1-plane slot.
        if (effort <= 0)
        {
            if (const char* d = std::getenv("ASTC_ARM_DEFINES"); d && std::strstr(d, "TUNE_DUAL_ONLY"))
                nslots = 1;
        }
        // TUNE_NODUAL drops the e0 dual slot for speed A/B tests.
        if (effort <= 0)
        {
            if (const char* d = std::getenv("ASTC_ARM_DEFINES"); d && std::strstr(d, "TUNE_NODUAL"))
                nslots = 1 + 0 + 0;
        }
        // Widths 2..min(bw,12). One group per width keeps row-decimation shared and
        // the sweep uniform. ASTC_ARM_GROUPS=1 walks every width in one thread.
        const u32 widthGroups = u32(std::min(block_w, 12) - 1);
        const u32 groups = std::getenv("ASTC_ARM_GROUPS")
            ? u32(std::atoi(std::getenv("ASTC_ARM_GROUPS"))) : widthGroups;
        const u64 recBytes = u64(nslots) * recWords * 4;
        const u64 partialBytes = u64(nslots) * groups * ntop * 8;
        const u64 perBlock = recBytes + partialBytes + ntop * 4 + ntop * 32;
        const u32 totalBlocks = blocksX * blocksY;
        // Refine dispatches ntop invocations per block in one dimension (65535 workgroups max).
        const u64 maxChunk = std::min<u64>(kChunkBytes / perBlock, 65535ull * 64 / ntop) / 64 * 64;
        const u32 chunk = u32(std::clamp<u64>(maxChunk, 64, (totalBlocks + 63) / 64 * 64));

        VkBuffer candBuf = VK_NULL_HANDLE;
        VkDeviceMemory candMem = VK_NULL_HANDLE;
        VkBuffer resultBuf = VK_NULL_HANDLE;
        VkDeviceMemory resultMem = VK_NULL_HANDLE;
        VkBuffer recBuf = VK_NULL_HANDLE;
        VkDeviceMemory recMem = VK_NULL_HANDLE;
        VkBuffer partialBuf = VK_NULL_HANDLE;
        VkDeviceMemory partialMem = VK_NULL_HANDLE;
        createBuffer(u64(chunk) * ntop * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, candBuf, candMem);
        createBuffer(u64(chunk) * ntop * 32, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, resultBuf, resultMem);
        createBuffer(u64(chunk) * recBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, recBuf, recMem);
        createBuffer(u64(chunk) * partialBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, partialBuf, partialMem);
        constexpr u32 kKeys = 384;     // NKEYS in the embedded shader
        VkBuffer binBuf = VK_NULL_HANDLE;
        VkDeviceMemory binMem = VK_NULL_HANDLE;
        VkBuffer orderBuf = VK_NULL_HANDLE;
        VkDeviceMemory orderMem = VK_NULL_HANDLE;
        createBuffer((2 * kKeys + 1) * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, binBuf, binMem);
        createBuffer(u64(chunk) * ntop * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, orderBuf, orderMem);

        VkDescriptorBufferInfo tablesInfo { .buffer = m_tables, .offset = 0, .range = m_tables_bytes };
        VkDescriptorBufferInfo debugInfo { .buffer = debugBuf, .offset = 0, .range = VK_WHOLE_SIZE };
        VkDescriptorBufferInfo candInfo { .buffer = candBuf, .offset = 0, .range = VK_WHOLE_SIZE };
        VkDescriptorBufferInfo resultInfo { .buffer = resultBuf, .offset = 0, .range = VK_WHOLE_SIZE };
        VkDescriptorBufferInfo recInfo { .buffer = recBuf, .offset = 0, .range = VK_WHOLE_SIZE };
        VkDescriptorBufferInfo partialInfo { .buffer = partialBuf, .offset = 0, .range = VK_WHOLE_SIZE };
        VkDescriptorBufferInfo binInfo { .buffer = binBuf, .offset = 0, .range = VK_WHOLE_SIZE };
        VkDescriptorBufferInfo orderInfo { .buffer = orderBuf, .offset = 0, .range = VK_WHOLE_SIZE };
        VkWriteDescriptorSet writes[10] = {
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &imageInfo },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bufferInfo },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &tablesInfo },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 3, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &debugInfo },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 4, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &candInfo },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 5, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &resultInfo },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 6, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &recInfo },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 7, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &partialInfo },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 9, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &binInfo },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 10, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &orderInfo },
        };
        vkUpdateDescriptorSets(m_device, 10, writes, 0, nullptr);

        PushConstants push { .width = width, .height = height, .blocksX = blocksX, .effort = u32(effort < 0 ? 0 : effort) | (debug ? 16u : 0u), .ntop = ntop, .groups = groups, .slots = nslots };

        const u32 nchunks = (totalBlocks + chunk - 1) / chunk;
        const VkMemoryBarrier passBarrier {
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
        };
        auto recordPass = [&](VkCommandBuffer cmd, u32 base, int pass)
        {
            push.blockBase = base;
            push.blockCount = std::min(chunk, totalBlocks - base);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline_layout, 0, 1, &descSet, 0, nullptr);
            vkCmdPushConstants(cmd, m_pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
            // x: blocks, ranked candidates (scatter, refine) or one workgroup (scan);
            // y: grid group (sweep); z: candidate slot (sweep).
            const u32 items = push.blockCount * ntop;
            const u32 dispatchX[kPassCount] = { push.blockCount, push.blockCount, push.blockCount, 1, items, items, push.blockCount };
            const u32 dispatchY[kPassCount] = { 1, groups, 1, 1, 1, 1, 1 };
            const u32 dispatchZ[kPassCount] = { 1, nslots, 1, 1, 1, 1, 1 };
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe.pipeline[pass]);
            vkCmdDispatch(cmd, (dispatchX[pass] + 63) / 64, dispatchY[pass], dispatchZ[pass]);
        };

        // ASTC_ARM_PROFILE: run every pass as its own submit first and print wall time per pass.
        if (std::getenv("ASTC_ARM_PROFILE"))
        {
            static const char* kPassNames[kPassCount] = { "setup", "sweep", "rank", "scan", "scatter", "refine", "select" };
            submitOneTime([&](VkCommandBuffer cmd) { vkCmdFillBuffer(cmd, binBuf, 0, VK_WHOLE_SIZE, 0); });
            double ms[kPassCount] = {};
            const bool directRefine = (ntop == 1);
            for (int run = 0; run < 2; ++run)       // first run warms up clocks and caches
                for (u32 base = 0; base < totalBlocks; base += chunk)
                    for (int pass = 0; pass < kPassCount; ++pass)
                    {
                        if (directRefine && (pass == 3 || pass == 4))
                            continue;
                        const u64 p0 = Time::us();
                        submitOneTime([&](VkCommandBuffer cmd) { recordPass(cmd, base, pass); });
                        ms[pass] = (run == 0 || base == 0 ? 0.0 : ms[pass]) + double(Time::us() - p0) / 1000.0;
                    }
            std::printf("astc_arm passes (%u chunk%s of %u blocks):", nchunks, nchunks > 1 ? "s" : "", chunk);
            for (int pass = 0; pass < kPassCount; ++pass)
                std::printf("  %s %.2f", kPassNames[pass], ms[pass]);
            std::printf(" ms\n");
        }

        const u64 t0 = Time::us();
        VkResult submitted = submitOneTime([&](VkCommandBuffer cmd)
        {
            // ntop==1 uses TUNE_DIRECT_REFINE and never reads the sort bins.
            const bool directRefine = (ntop == 1);
            if (!directRefine)
            {
                vkCmdFillBuffer(cmd, binBuf, 0, VK_WHOLE_SIZE, 0);
                VkMemoryBarrier fillBarrier {
                    .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                    .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                    .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                };
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                    0, 1, &fillBarrier, 0, nullptr, 0, nullptr);
            }
            // Passes: 0 setup, 1 sweep, 2 rank, 3 scan, 4 scatter, 5 refine, 6 select.
            for (u32 base = 0; base < totalBlocks; base += chunk)
                for (int pass = 0; pass < kPassCount; ++pass)
                {
                    if (directRefine && (pass == 3 || pass == 4))
                        continue;
                    if (base > 0 || pass > 0)
                        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                            0, 1, &passBarrier, 0, nullptr, 0, nullptr);
                    recordPass(cmd, base, pass);
                }

            VkBufferMemoryBarrier blockBarrier {
                .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .buffer = blockBuf, .offset = 0, .size = blockSize,
            };
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 0, nullptr, 1, &blockBarrier, 0, nullptr);

            if (bcImage)
            {
            VkImageMemoryBarrier bcToDst {
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = bcImage,
                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
            };
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 0, nullptr, 0, nullptr, 1, &bcToDst);

            VkBufferImageCopy region { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { width, height, 1 } };
            vkCmdCopyBufferToImage(cmd, blockBuf, bcImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

            VkImageMemoryBarrier bcToSample = bcToDst;
            bcToSample.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            bcToSample.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
            bcToSample.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            bcToSample.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 0, nullptr, 0, nullptr, 1, &bcToSample);
            }
        });
        result.encode_ms = double(Time::us() - t0) / 1000.0;

        if (debug)
        {
            void* mapped = nullptr;
            vkMapMemory(m_device, debugMem, 0, debugBytes, 0, &mapped);
            const float* e = static_cast<const float*>(mapped);
            double sum = 0.0;
            for (u64 i = 0; i < u64(blocksX) * blocksY; ++i)
                sum += e[i];
            vkUnmapMemory(m_device, debugMem);
            double mse = sum / (double(blocksX) * blocksY * block_w * block_h * 3.0) / (255.0 * 255.0);
            std::printf("astc_arm predicted: MSE %g  PSNR %.2f dB (block-padded)\n", mse, 10.0 * std::log10(1.0 / mse));
        }
        vkDestroyBuffer(m_device, debugBuf, nullptr);
        vkFreeMemory(m_device, debugMem, nullptr);

        if (out_blocks && submitted == VK_SUCCESS)
        {
            VkBuffer blockRead = VK_NULL_HANDLE;
            VkDeviceMemory blockReadMem = VK_NULL_HANDLE;
            createBuffer(blockSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                blockRead, blockReadMem);
            submitted = submitOneTime([&](VkCommandBuffer cmd)
            {
                VkBufferCopy bc { .size = blockSize };
                vkCmdCopyBuffer(cmd, blockBuf, blockRead, 1, &bc);
                VkBufferMemoryBarrier hostBarrier {
                    .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                    .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                    .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .buffer = blockRead, .offset = 0, .size = blockSize,
                };
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                    0, 0, nullptr, 1, &hostBarrier, 0, nullptr);
            });
            void* mapped = nullptr;
            vkMapMemory(m_device, blockReadMem, 0, blockSize, 0, &mapped);
            if (submitted == VK_SUCCESS)
                std::memcpy(out_blocks, mapped, size_t(blockSize));
            vkUnmapMemory(m_device, blockReadMem);
            vkDestroyBuffer(m_device, blockRead, nullptr);
            vkFreeMemory(m_device, blockReadMem, nullptr);
        }

        vkFreeDescriptorSets(m_device, m_desc_pool, 1, &descSet);
        vkDestroyBuffer(m_device, candBuf, nullptr);
        vkFreeMemory(m_device, candMem, nullptr);
        vkDestroyBuffer(m_device, resultBuf, nullptr);
        vkFreeMemory(m_device, resultMem, nullptr);
        vkDestroyBuffer(m_device, recBuf, nullptr);
        vkFreeMemory(m_device, recMem, nullptr);
        vkDestroyBuffer(m_device, partialBuf, nullptr);
        vkFreeMemory(m_device, partialMem, nullptr);
        vkDestroyBuffer(m_device, binBuf, nullptr);
        vkFreeMemory(m_device, binMem, nullptr);
        vkDestroyBuffer(m_device, orderBuf, nullptr);
        vkFreeMemory(m_device, orderMem, nullptr);
        vkDestroyBuffer(m_device, blockBuf, nullptr);
        vkFreeMemory(m_device, blockMem, nullptr);

        if (submitted != VK_SUCCESS)
        {
            if (bcView)
                vkDestroyImageView(m_device, bcView, nullptr);
            m_allocator->destroyImage(bcAlloc);
            result.error = "submit failed: VkResult " + std::to_string(int(submitted));
            return result;
        }

        if (out_view)
            *out_view = bcView;
        if (out_alloc)
            *out_alloc = bcAlloc;
        result.success = bcImage != VK_NULL_HANDLE || out_blocks != nullptr;
        if (!result.success && result.error.empty())
            result.error = "format cannot be sampled on this device";
        return result;
    }

} // namespace mango::vulkan
