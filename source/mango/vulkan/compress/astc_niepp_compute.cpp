/*
    ASTC, the 4x4 you can read in an afternoon.

    Adaptive Scalable Texture Compression was published by Jörn Nystad,
    Anders Lassen, Andy Pomianowski, Sean Ellis, Tom Olson and others at
    ARM and AMD, High Performance Graphics 2012. One hundred and twenty
    eight bits. A block from 4x4 up to 12x12. Enough modes that a complete
    encoder is a research project of its own.

    niedap, on GitHub as niepp, wrote a real-time subset as a Direct3D
    compute shader and licensed it MIT in 2021. One partition, a fixed
    weight quant, the block packed the way a decoder expects:

        https://github.com/niepp/astc_encoder
        Copyright (c) 2021 niedap
        SPDX-License-Identifier: MIT

    Upstream also has 6x6. It stays off here. 4x4 is the highest quality
    this subset can write, and that is what Fast effort means. Ported off
    the HLSL and rewritten as a Vulkan compute shader for the mango
    compressor.
*/

#include "astc_niepp_compute.hpp"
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

    // Adjacent literals: MSVC rejects a raw string past 16380 characters.
    static const char* kAstcSource =
R"GLSL(
#version 450
/*
    ASTC 4x4 LDR RGB compute — niepp path.
    Port of niepp/astc_encoder (MIT). See info/LICENSE-ASTC.md.
*/
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(binding = 0) uniform sampler2D uSrc;
layout(std430, binding = 1) writeonly buffer Blocks {
    uvec4 blocks[];
};

layout(push_constant) uniform Push {
    uint width;
    uint height;
    uint blocksX;
    uint _pad;
} u;

#define DIM 4
#define BLOCK_SIZE 16
#define BLOCK_BYTES 16
#define X_GRIDS 4
#define Y_GRIDS 4
#define SMALL_VALUE 0.00001
#define CEM_LDR_RGB_DIRECT 8
#define CEM_LDR_RGBA_DIRECT 12
#define HAS_ALPHA 0
#define IS_NORMALMAP 0
#define BLOCK_6X6 0
#define QUANT_2 0
#define QUANT_3 1
#define QUANT_4 2
#define QUANT_5 3
#define QUANT_6 4
#define QUANT_8 5
#define QUANT_10 6
#define QUANT_12 7
#define QUANT_16 8
#define QUANT_20 9
#define QUANT_24 10
#define QUANT_32 11
#define QUANT_40 12
#define QUANT_48 13
#define QUANT_64 14
#define QUANT_80 15
#define QUANT_96 16
#define QUANT_128 17
#define QUANT_160 18
#define QUANT_192 19
#define QUANT_256 20
#define QUANT_MAX 21
#define WEIGHT_QUANTIZE_NUM 32


// from [ARM:astc-encoder] quantization_and_transfer_table quant_and_xfer_tables
#define WEIGHT_QUANTIZE_NUM 32
const int scramble_table[12 * WEIGHT_QUANTIZE_NUM] = {
	// quantization method 0, range 0..1
	//{
		0, 1,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	//},
	// quantization method 1, range 0..2
	//{
		0, 1, 2,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	//},
	// quantization method 2, range 0..3
	//{
		0, 1, 2, 3,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	//},
	// quantization method 3, range 0..4
	//{
		0, 1, 2, 3, 4,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	//},
	// quantization method 4, range 0..5
	//{
		0, 2, 4, 5, 3, 1,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	//},
	// quantization method 5, range 0..7
	//{
		0, 1, 2, 3, 4, 5, 6, 7,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	//},
	// quantization method 6, range 0..9
	//{
		0, 2, 4, 6, 8, 9, 7, 5, 3, 1,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	//},
	// quantization method 7, range 0..11
	//{
		0, 4, 8, 2, 6, 10, 11, 7, 3, 9, 5, 1,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	//},
	// quantization method 8, range 0..15
	//{
		0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	//},
	// quantization method 9, range 0..19
	//{
		0, 4, 8, 12, 16, 2, 6, 10, 14, 18, 19, 15, 11, 7, 3, 17, 13, 9, 5, 1,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	//},
	// quantization method 10, range 0..23
	//{
		0, 8, 16, 2, 10, 18, 4, 12, 20, 6, 14, 22, 23, 15, 7, 21, 13, 5, 19,
		11, 3, 17, 9, 1, 0, 0, 0, 0, 0, 0, 0, 0,
	//},
	// quantization method 11, range 0..31
	//{
		0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19,
		20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
	//}

};


 /**
  * Table that describes the number of trits or quints along with bits required
  * for storing each range.
  */
const int bits_trits_quints_table[QUANT_MAX * 3] =
{
	1, 0, 0,  // RANGE_2
	0, 1, 0,  // RANGE_3
	2, 0, 0,  // RANGE_4
	0, 0, 1,  // RANGE_5
	1, 1, 0,  // RANGE_6
	3, 0, 0,  // RANGE_8
	1, 0, 1,  // RANGE_10
	2, 1, 0,  // RANGE_12
	4, 0, 0,  // RANGE_16
	2, 0, 1,  // RANGE_20
	3, 1, 0,  // RANGE_24
	5, 0, 0,  // RANGE_32
	3, 0, 1,  // RANGE_40
	4, 1, 0,  // RANGE_48
	6, 0, 0,  // RANGE_64
	4, 0, 1,  // RANGE_80
	5, 1, 0,  // RANGE_96
	7, 0, 0,  // RANGE_128
	5, 0, 1,  // RANGE_160
	6, 1, 0,  // RANGE_192
	8, 0, 0   // RANGE_256
};

const int integer_from_trits[243] =
{
	0,1,2,    4,5,6,    8,9,10, 
	16,17,18, 20,21,22, 24,25,26,
	3,7,15,   19,23,27, 12,13,14, 
	32,33,34, 36,37,38, 40,41,42,
	48,49,50, 52,53,54, 56,57,58,
	35,39,47, 51,55,59, 44,45,46, 
	64,65,66, 68,69,70, 72,73,74,
	80,81,82, 84,85,86, 88,89,90,
	67,71,79, 83,87,91, 76,77,78,

	128,129,130, 132,133,134, 136,137,138,
	144,145,146, 148,149,150, 152,153,154,
	131,135,143, 147,151,155, 140,141,142,
	160,161,162, 164,165,166, 168,169,170,
	176,177,178, 180,181,182, 184,185,186,
	163,167,175, 179,183,187, 172,173,174,
	192,193,194, 196,197,198, 200,201,202,
	208,209,210, 212,213,214, 216,217,218,
	195,199,207, 211,215,219, 204,205,206,

	96,97,98, 	 100,101,102, 104,105,106,
	112,113,114, 116,117,118, 120,121,122,
	99,103,111,  115,119,123, 108,109,110, 
	224,225,226, 228,229,230, 232,233,234,
	240,241,242, 244,245,246, 248,249,250,
	227,231,239, 243,247,251, 236,237,238,
	28,29,30, 	 60,61,62, 	  92,93,94, 
	156,157,158, 188,189,190, 220,221,222,
	31,63,127, 	 159,191,255, 252,253,254,

};

const int integer_from_quints[125] =
{
	0,1,2,3,4, 			8,9,10,11,12, 			16,17,18,19,20,			24,25,26,27,28, 		5,13,21,29,6,
	32,33,34,35,36, 	40,41,42,43,44, 		48,49,50,51,52, 		56,57,58,59,60, 		37,45,53,61,14,	
	64,65,66,67,68, 	72,73,74,75,76, 		80,81,82,83,84, 		88,89,90,91,92, 		69,77,85,93,22,
	96,97,98,99,100, 	104,105,106,107,108,	112,113,114,115,116,	120,121,122,123,124, 	101,109,117,125,30,	
	102,103,70,71,38, 	110,111,78,79,46, 		118,119,86,87,54, 		126,127,94,95,62, 		39,47,55,63,31
};


// Compute the number of bits required to store a number of items in a specific
// range using the bounded integer sequence encoding.
uint compute_ise_bitcount(uint items, int range)
{
	uint bits = bits_trits_quints_table[range * 3 + 0];
	uint trits = bits_trits_quints_table[range * 3 + 1];
	uint quints = bits_trits_quints_table[range * 3 + 2];

	if (trits != 0u)
	{
		return ((8 + 5 * bits) * items + 4) / 5;
	}

	if (quints != 0u)
	{
		return ((7 + 3 * bits) * items + 2) / 3;
	}

	return items * bits;
}


// 把number的低bitcount位写到bytes的bitoffset偏移处开始的位置
// number must be <= 255; bitcount must be <= 8
void orbits8_ptr(inout uvec4 outputs, inout uint bitoffset, uint number, uint bitcount)
{
	//bitcount = clamp(bitcount, 0, 8);
	//number &= (1u << bitcount) - 1u;
	uint newpos = bitoffset + bitcount;

	uint nidx = newpos >> 5;
	uint uidx = bitoffset >> 5;
	uint bit_idx = bitoffset & 31;

	uint bytes[4] = {outputs.x, outputs.y, outputs.z, outputs.w};
	bytes[uidx] |= (number << bit_idx);
	bytes[uidx + 1] |= (nidx > uidx) ? (number >> (32 - bit_idx)) : 0;

	outputs.x = bytes[0];
	outputs.y = bytes[1];
	outputs.z = bytes[2];
	outputs.w = bytes[3];

	bitoffset = newpos;

}

void split_high_low(uint n, uint i, out int high, out uint low)
{
	uint low_mask = ((1u << i) - 1u);
	low = n & low_mask;
	high = int((n >> i) & 0xFFu);
}

/**
 * Reverse bits of a byte.
 */
uint reverse_byte(uint p)
{
	p = ((p & 0xFu) << 4) | ((p >> 4) & 0xFu);
	p = ((p & 0x33u) << 2) | ((p >> 2) & 0x33u);
	p = ((p & 0x55u) << 1) | ((p >> 1) & 0x55u);
	return p;
}

/**
 * Encode a group of 5 numbers using trits and bits.
 */
void encode_trits(uint bitcount,
	uint b0,
	uint b1,
	uint b2,
	uint b3,
	uint b4,
	inout uvec4 outputs, inout uint outpos)
{
	int t0, t1, t2, t3, t4;
	uint m0, m1, m2, m3, m4;

	split_high_low(b0, bitcount, t0, m0);
	split_high_low(b1, bitcount, t1, m1);
	split_high_low(b2, bitcount, t2, m2);
	split_high_low(b3, bitcount, t3, m3);
	split_high_low(b4, bitcount, t4, m4);

	uint packhigh = integer_from_trits[t4 * 81 + t3 * 27 + t2 * 9 + t1 * 3 + t0];

	orbits8_ptr(outputs, outpos, m0, bitcount);
	orbits8_ptr(outputs, outpos, packhigh & 3, 2);

	orbits8_ptr(outputs, outpos, m1, bitcount);
	orbits8_ptr(outputs, outpos, (packhigh >> 2) & 3, 2);

	orbits8_ptr(outputs, outpos, m2, bitcount);
	orbits8_ptr(outputs, outpos, (packhigh >> 4) & 1, 1);

	orbits8_ptr(outputs, outpos, m3, bitcount);
	orbits8_ptr(outputs, outpos, (packhigh >> 5) & 3, 2);

	orbits8_ptr(outputs, outpos, m4, bitcount);
	orbits8_ptr(outputs, outpos, (packhigh >> 7) & 1, 1);

}

/**
 * Encode a group of 3 numbers using quints and bits.
 */
void encode_quints(uint bitcount,
	uint b0,
	uint b1,
	uint b2,
	inout uvec4 outputs, inout uint outpos)
{
	int q0, q1, q2;
	uint m0, m1, m2;

	split_high_low(b0, bitcount, q0, m0);
	split_high_low(b1, bitcount, q1, m1);
	split_high_low(b2, bitcount, q2, m2);

	uint packhigh = integer_from_quints[q2 * 25 + q1 * 5 + q0];

	orbits8_ptr(outputs, outpos, m0, bitcount);	
	orbits8_ptr(outputs, outpos, packhigh & 7, 3);
	
	orbits8_ptr(outputs, outpos, m1, bitcount);	
	orbits8_ptr(outputs, outpos, (packhigh >> 3) & 3, 2);
	
	orbits8_ptr(outputs, outpos, m2, bitcount);
	orbits8_ptr(outputs, outpos, (packhigh >> 5) & 3, 2);

}

void bise_endpoints(uint numbers[8], int range, inout uvec4 outputs)
{
	uint bitpos = 0;
	uint bits = bits_trits_quints_table[range * 3 + 0];
	uint trits = bits_trits_quints_table[range * 3 + 1];
	uint quints = bits_trits_quints_table[range * 3 + 2];

#if HAS_ALPHA
	int count = 8;
#else
	int count = 6;
#endif

	if (trits == 1u)
	{
		encode_trits(bits, numbers[0], numbers[1], numbers[2], numbers[3], numbers[4], outputs, bitpos);
		encode_trits(bits, numbers[5], numbers[6], numbers[7], 0u, 0u, outputs, bitpos);
		bitpos = ((8 + 5 * bits) * count + 4) / 5;
	}
	else if (quints == 1u)
	{
		encode_quints(bits, numbers[0], numbers[1], numbers[2], outputs, bitpos);
		encode_quints(bits, numbers[3], numbers[4], numbers[5], outputs, bitpos);
		encode_quints(bits, numbers[6], numbers[7], 0u, outputs, bitpos);
		bitpos = ((7 + 3 * bits) * count + 2) / 3;
	}
	else
	{
		for (int i = 0; i < count; ++i)
		{
			orbits8_ptr(outputs, bitpos, numbers[i], bits);
		}
	}

}

void bise_weights(uint numbers[16], int range, inout uvec4 outputs)
{
	uint bitpos = 0;
	uint bits = bits_trits_quints_table[range * 3 + 0];
	uint trits = bits_trits_quints_table[range * 3 + 1];
	uint quints = bits_trits_quints_table[range * 3 + 2];

	if (trits == 1u)
	{
		encode_trits(bits, numbers[0], numbers[1], numbers[2], numbers[3], numbers[4], outputs, bitpos);
		encode_trits(bits, numbers[5], numbers[6], numbers[7], numbers[8], numbers[9], outputs, bitpos);
		encode_trits(bits, numbers[10], numbers[11], numbers[12], numbers[13], numbers[14], outputs, bitpos);
		encode_trits(bits, numbers[15], 0, 0, 0u, 0u, outputs, bitpos);
		bitpos = ((8 + 5 * bits) * 16 + 4) / 5;
	}
	else if (quints == 1u)
	{
		encode_quints(bits, numbers[0], numbers[1], numbers[2], outputs, bitpos);
		encode_quints(bits, numbers[3], numbers[4], numbers[5], outputs, bitpos);
		encode_quints(bits, numbers[6], numbers[7], numbers[8], outputs, bitpos);
		encode_quints(bits, numbers[9], numbers[10], numbers[11], outputs, bitpos);
		encode_quints(bits, numbers[12], numbers[13], numbers[14], outputs, bitpos);
		encode_quints(bits, numbers[15], 0u, 0u, outputs, bitpos);
		bitpos = ((7 + 3 * bits) * 16 + 2) / 3;
	}
	else
	{
		for (int i = 0; i < 16; ++i)
		{
			orbits8_ptr(outputs, bitpos, numbers[i], bits);
		}
	}

}




//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// calc the dominant axis
//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
void swap(inout vec4 lhs, inout vec4 rhs)
{
	vec4 tmp = lhs;
	lhs = rhs;
	rhs = tmp;
}

vec4 eigen_vector(mat4 m)
{
	// calc the max eigen value by iteration
	vec4 v = vec4(0.26726, 0.80178, 0.53452, 0.0);
	for (int i = 0; i < 8; ++i)
	{
		v = (m * v);
		if (length(v) < SMALL_VALUE) {
			return v;
		}
		v = normalize(m * v);
	}
	return v;
}

void find_min_max(vec4 texels[BLOCK_SIZE], vec4 pt_mean, vec4 vec_k, out vec4 e0, out vec4 e1)
{
	float a = 1e31;
	float b = -1e31;
	for (int i = 0; i < BLOCK_SIZE; ++i)
	{
		vec4 texel = texels[i] - pt_mean;
		float t = dot(texel, vec_k);
		a = min(a, t);
		b = max(b, t);
	}

	e0 = clamp(vec_k * a + pt_mean, 0.0, 255.0);
	e1 = clamp(vec_k * b + pt_mean, 0.0, 255.0);

	// if the direction-vector ends up pointing from light to dark, FLIP IT!
	// this will make the first endpoint the darkest one.
	vec4 e0u = round(e0);
	vec4 e1u = round(e1);
	if (e0u.x + e0u.y + e0u.z > e1u.x + e1u.y + e1u.z)
	{
		swap(e0, e1);
	}

#if !HAS_ALPHA
	e0.a = 255.0;
	e1.a = 255.0;
#endif

}

void principal_component_analysis(vec4 texels[BLOCK_SIZE], out vec4 e0, out vec4 e1)
{
	int i = 0;
	vec4 pt_mean = vec4(0.0);
	for (i = 0; i < BLOCK_SIZE; ++i)
	{
		pt_mean += texels[i];
	}
	pt_mean /= BLOCK_SIZE;

	mat4 cov = mat4(0.0);
	float s = 0;
	for (int k = 0; k < BLOCK_SIZE; ++k)
	{
		vec4 texel = texels[k] - pt_mean;
		for (i = 0; i < 4; ++i)
		{
			for (int j = 0; j < 4; ++j)
			{
				cov[i][j] += texel[i] * texel[j];
			}
		}
	}
	cov /= BLOCK_SIZE - 1;

	vec4 vec_k = eigen_vector(cov);

	find_min_max(texels, pt_mean, vec_k, e0, e1);

}

void max_accumulation_pixel_direction(vec4 texels[BLOCK_SIZE], out vec4 e0, out vec4 e1)
{
	int i = 0;
	vec4 pt_mean = vec4(0.0);
	for (i = 0; i < BLOCK_SIZE; ++i)
	{
		pt_mean += texels[i];
	}
	pt_mean /= BLOCK_SIZE;

	vec4 sum_r = vec4(0.0);
	vec4 sum_g = vec4(0.0);
	vec4 sum_b = vec4(0.0);
	vec4 sum_a = vec4(0.0);
	for (i = 0; i < BLOCK_SIZE; ++i)
	{
		vec4 dt = texels[i] - pt_mean;
		sum_r += (dt.x > 0) ? dt : vec4(0.0);
		sum_g += (dt.y > 0) ? dt : vec4(0.0);
		sum_b += (dt.z > 0) ? dt : vec4(0.0);
		sum_a += (dt.w > 0) ? dt : vec4(0.0);
	}

	float dot_r = dot(sum_r, sum_r);
	float dot_g = dot(sum_g, sum_g);
	float dot_b = dot(sum_b, sum_b);
	float dot_a = dot(sum_a, sum_a);

	float maxdot = dot_r;
	vec4 vec_k = sum_r;

	if (dot_g > maxdot)
	{
		vec_k = sum_g;
		maxdot = dot_g;
	}

	if (dot_b > maxdot)
	{
		vec_k = sum_b;
		maxdot = dot_b;
	}

#if HAS_ALPHA
	if (dot_a > maxdot)
	{
		vec_k = sum_a;
		maxdot = dot_a;
	}
#endif

	// safe normalize
	float lenk = length(vec_k);
	vec_k = (lenk < SMALL_VALUE) ? vec_k : normalize(vec_k);

	find_min_max(texels, pt_mean, vec_k, e0, e1);

}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// quantize & unquantize the endpoints
//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// for QUANT_256 quantization
void encode_color(uint qm_index, vec4 e0, vec4 e1, out uint endpoint_quantized[8])
{
	uvec4 e0q = uvec4(round(e0));
	uvec4 e1q = uvec4(round(e1));
	endpoint_quantized[0] = e0q.r;
)GLSL"
R"GLSL(	endpoint_quantized[1] = e1q.r;
	endpoint_quantized[2] = e0q.g;
	endpoint_quantized[3] = e1q.g;
	endpoint_quantized[4] = e0q.b;
	endpoint_quantized[5] = e1q.b;
	endpoint_quantized[6] = e0q.a;
	endpoint_quantized[7] = e1q.a;
}

void decode_color(uint qm_index, uint endpoint_quantized[8], out vec4 e0, out vec4 e1)
{
	e0 = vec4(endpoint_quantized[0], endpoint_quantized[2], endpoint_quantized[4], endpoint_quantized[6]);
	e1 = vec4(endpoint_quantized[1], endpoint_quantized[3], endpoint_quantized[5], endpoint_quantized[7]);
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// calculate quantized weights
//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
uint quantize_weight(uint weight_range, float weight)
{
	uint q = uint(round(weight * float(weight_range)));
	return clamp(q, 0, weight_range);
}

float unquantize_weight(uint weight_range, uint qw)
{
	float w = 1.0 * qw / weight_range;
	return clamp(w, 0.0, 1.0);
}

const uvec4 idx_grids[16] = {
	uvec4(0, 1, 6, 7),
	uvec4(1, 2, 7, 8),
	uvec4(3, 4, 9, 10),
	uvec4(4, 5, 10, 11),
	uvec4(6, 7, 12, 13),
	uvec4(7, 8, 13, 14),
	uvec4(9, 10, 15, 16),
	uvec4(10, 11, 16, 17),
	uvec4(18, 19, 24, 25),
	uvec4(19, 20, 25, 26),
	uvec4(21, 22, 27, 28),
	uvec4(22, 23, 28, 29),
	uvec4(24, 25, 30, 31),
	uvec4(25, 26, 31, 32),
	uvec4(27, 28, 33, 34),
	uvec4(28, 29, 34, 35),
};

const vec4 wt_grids[16] = {
	vec4(0.444, 0.222, 0.222, 0.111),
	vec4(0.222, 0.444, 0.111, 0.222),
	vec4(0.444, 0.222, 0.222, 0.111),
	vec4(0.222, 0.444, 0.111, 0.222),
	vec4(0.222, 0.111, 0.444, 0.222),
	vec4(0.111, 0.222, 0.222, 0.444),
	vec4(0.222, 0.111, 0.444, 0.222),
	vec4(0.111, 0.222, 0.222, 0.444),
	vec4(0.444, 0.222, 0.222, 0.111),
	vec4(0.222, 0.444, 0.111, 0.222),
	vec4(0.444, 0.222, 0.222, 0.111),
	vec4(0.222, 0.444, 0.111, 0.222),
	vec4(0.222, 0.111, 0.444, 0.222),
	vec4(0.111, 0.222, 0.222, 0.444),
	vec4(0.222, 0.111, 0.444, 0.222),
	vec4(0.111, 0.222, 0.222, 0.444),
};


vec4 sample_texel(vec4 texels[BLOCK_SIZE], uvec4 index, vec4 coff)
{
	vec4 sum = texels[index.x] * coff.x;
	sum += texels[index.y] * coff.y;
	sum += texels[index.z] * coff.z;
	sum += texels[index.w] * coff.w;
	return sum;
}

void calculate_normal_weights(vec4 texels[BLOCK_SIZE],
	vec4 ep0,
	vec4 ep1,
	out float projw[X_GRIDS * Y_GRIDS])
{
	int i = 0;
	vec4 vec_k = ep1 - ep0;
	if (length(vec_k) < SMALL_VALUE)
	{
		for (i = 0; i < X_GRIDS * Y_GRIDS; ++i)
		{
			projw[i] = 0;
		}
	}
	else
	{
		vec_k = normalize(vec_k);
		float minw = 1e31;
		float maxw = -1e31;
#if BLOCK_6X6

/* bilinear interpolation: GirdSize is 4，BlockSize is 6

	0     1     2     3     4     5
|-----|-----|-----|-----|-----|-----|
|--------|--------|--------|--------|
    0        1        2        3
*/
		for (i = 0; i < X_GRIDS * Y_GRIDS; ++i)
		{
			vec4 sum = sample_texel(texels, idx_grids[i], wt_grids[i]);
			float w = dot(vec_k, sum - ep0);
			minw = min(w, minw);
			maxw = max(w, maxw);
			projw[i] = w;
		}
#else
		// ensure "X_GRIDS * Y_GRIDS == BLOCK_SIZE"
		for (i = 0; i < BLOCK_SIZE; ++i)
		{
			vec4 texel = texels[i];
			float w = dot(vec_k, texel - ep0);
			minw = min(w, minw);
			maxw = max(w, maxw);
			projw[i] = w;
		}
#endif

		float invlen = maxw - minw;
		invlen = max(SMALL_VALUE, invlen);
		invlen = 1.0 / invlen;
		for (i = 0; i < X_GRIDS * Y_GRIDS; ++i)
		{
			projw[i] = (projw[i] - minw) * invlen;
		}
	}
}

void quantize_weights(float projw[X_GRIDS * Y_GRIDS],
	uint weight_range,
	out uint weights[X_GRIDS * Y_GRIDS])
{
	for (int i = 0; i < X_GRIDS * Y_GRIDS; ++i)
	{
		weights[i] = quantize_weight(weight_range, projw[i]);
	}
}

void calculate_quantized_weights(vec4 texels[BLOCK_SIZE],
	uint weight_range,
	vec4 ep0,
	vec4 ep1,
	out uint weights[X_GRIDS * Y_GRIDS])
{
	float projw[X_GRIDS * Y_GRIDS];
	calculate_normal_weights(texels, ep0, ep1, projw);
	quantize_weights(projw, weight_range, weights);
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// encode single partition
//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// candidate blockmode uvec4(weights quantmethod, endpoints quantmethod, weights range, endpoints quantmethod index of table)

uvec4 assemble_block(uint blockmode, uint color_endpoint_mode, uint partition_count, uint partition_index, uvec4 ep_ise, uvec4 wt_ise)
{
	uvec4 phy_blk = uvec4(0, 0, 0, 0);
	// weights ise
	phy_blk.w |= reverse_byte(wt_ise.x & 0xFF) << 24;
	phy_blk.w |= reverse_byte((wt_ise.x >> 8) & 0xFF) << 16;
	phy_blk.w |= reverse_byte((wt_ise.x >> 16) & 0xFF) << 8;
	phy_blk.w |= reverse_byte((wt_ise.x >> 24) & 0xFF);

	phy_blk.z |= reverse_byte(wt_ise.y & 0xFF) << 24;
	phy_blk.z |= reverse_byte((wt_ise.y >> 8) & 0xFF) << 16;
	phy_blk.z |= reverse_byte((wt_ise.y >> 16) & 0xFF) << 8;
	phy_blk.z |= reverse_byte((wt_ise.y >> 24) & 0xFF);

	phy_blk.y |= reverse_byte(wt_ise.z & 0xFF) << 24;
	phy_blk.y |= reverse_byte((wt_ise.z >> 8) & 0xFF) << 16;
	phy_blk.y |= reverse_byte((wt_ise.z >> 16) & 0xFF) << 8;
	phy_blk.y |= reverse_byte((wt_ise.z >> 24) & 0xFF);

	// blockmode & partition count
	phy_blk.x = blockmode; // blockmode is 11 bit

	//if (partition_count > 1)
	//{
	//	uint endpoint_offset = 29;
	//	uint cem_bits = 6;
	//	uint bitpos = 13;
	//	orbits8_ptr(phy_blk, bitpos, partition_count - 1, 2);
	//	orbits8_ptr(phy_blk, bitpos, partition_index & 63, 6);
	//	orbits8_ptr(phy_blk, bitpos, partition_index >> 6, 4);
	//  ...
	//}

	// cem: color_endpoint_mode is 4 bit
	phy_blk.x |= (color_endpoint_mode & 0xFu) << 13;

	// endpoints start from ( multi_part ? bits 29 : bits 17 )
	phy_blk.x |= (ep_ise.x & 0x7FFF) << 17;
	phy_blk.y = ((ep_ise.x >> 15) & 0x1FFFF);
	phy_blk.y |= (ep_ise.y & 0x7FFF) << 17;
	phy_blk.z |= ((ep_ise.y >> 15) & 0x1FFFF);

	return phy_blk;

}

uint assemble_blockmode(uint weight_quantmethod)
{
/*
	the first row of "Table C.2.8 - 2D Block Mode Layout".
	------------------------------------------------------------------------
	10  9   8   7   6   5   4   3   2   1   0   Width Height Notes
	------------------------------------------------------------------------
	D   H     B       A     R0  0   0   R2  R1  B + 4   A + 2
*/

	uint a = (Y_GRIDS - 2) & 0x3;
	uint b = (X_GRIDS - 4) & 0x3;

	uint d = 0;  // dual plane

	// more details from "Table C.2.7 - Weight Range Encodings"	
	uint h = (weight_quantmethod < 6) ? 0 : 1;	// "a precision bit H"
	uint r = (weight_quantmethod % 6) + 2;		// "The weight ranges are encoded using a 3 bit value R"

	// block mode
	uint blockmode = (r >> 1) & 0x3;
	blockmode |= (r & 0x1) << 4;
	blockmode |= (a & 0x3) << 5;
	blockmode |= (b & 0x3) << 7;
	blockmode |= h << 9;
	blockmode |= d << 10;
	return blockmode;
}

uvec4 endpoint_ise(uint colorquant_index, vec4 ep0, vec4 ep1, uint endpoint_quantmethod)
{
	// encode endpoints
	uint ep_quantized[8];
	encode_color(colorquant_index, ep0, ep1, ep_quantized);
#if !HAS_ALPHA
	ep_quantized[6] = 0;
	ep_quantized[7] = 0;
#endif

	// endpoints quantized ise encode
	uvec4 ep_ise = uvec4(0u);
	bise_endpoints(ep_quantized, int(endpoint_quantmethod), ep_ise);
	return ep_ise;
}

uvec4 weight_ise(vec4 texels[BLOCK_SIZE], uint weight_range, vec4 ep0, vec4 ep1, uint  weight_quantmethod)
{
	int i = 0;
	// encode weights
	uint wt_quantized[X_GRIDS * Y_GRIDS];
	calculate_quantized_weights(texels, weight_range, ep0, ep1, wt_quantized);

	for (i = 0; i < X_GRIDS * Y_GRIDS; ++i)
	{
		int w = int(weight_quantmethod) * WEIGHT_QUANTIZE_NUM + int(wt_quantized[i]);
		wt_quantized[i] = uint(scramble_table[w]);
	}

	// weights quantized ise encode
	uvec4 wt_ise = uvec4(0u);
	bise_weights(wt_quantized, int(weight_quantmethod), wt_ise);
	return wt_ise;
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

bool block_is_constant(vec4 texels[BLOCK_SIZE], out uvec4 color8)
{
	uvec4 c0 = uvec4(round(clamp(texels[0], vec4(0.0), vec4(255.0))));
#if !HAS_ALPHA
	c0.a = 255u;
#endif
	for (int i = 1; i < BLOCK_SIZE; ++i)
	{
		uvec4 c = uvec4(round(clamp(texels[i], vec4(0.0), vec4(255.0))));
#if !HAS_ALPHA
		c.a = 255u;
#endif
		if (any(notEqual(c, c0)))
			return false;
	}
	color8 = c0;
	return true;
}

uvec4 encode_block(vec4 texels[BLOCK_SIZE])
{
	uvec4 solid;
	if (block_is_constant(texels, solid))
		return pack_void_extent_ldr(solid.r, solid.g, solid.b, solid.a);

	vec4 ep0, ep1;
	principal_component_analysis(texels, ep0, ep1);

	// Fast single-mode: QUANT_12 weights + QUANT_256 endpoints.
#if HAS_ALPHA
	uvec4 best_blockmode = uvec4(QUANT_6, QUANT_256, 6, 7);
#else
	uvec4 best_blockmode = uvec4(QUANT_12, QUANT_256, 12, 7);
#endif

	uint weight_quantmethod = best_blockmode.x;
	uint endpoint_quantmethod = best_blockmode.y;
	uint weight_range = best_blockmode.z;
	uint colorquant_index = best_blockmode.w;

	uint blockmode = assemble_blockmode(weight_quantmethod);
	uvec4 ep_ise = endpoint_ise(colorquant_index, ep0, ep1, endpoint_quantmethod);
	uvec4 wt_ise = weight_ise(texels, weight_range - 1, ep0, ep1, weight_quantmethod);

#if HAS_ALPHA
	uint color_endpoint_mode = CEM_LDR_RGBA_DIRECT;
#else
	uint color_endpoint_mode = CEM_LDR_RGB_DIRECT;
#endif
	return assemble_block(blockmode, color_endpoint_mode, 1, 0, ep_ise, wt_ise);
}



void main()
{
    uint bx = gl_GlobalInvocationID.x;
    uint by = gl_GlobalInvocationID.y;
    if (bx >= u.blocksX) return;
    uint blocksY = (u.height + uint(DIM) - 1u) / uint(DIM);
    if (by >= blocksY) return;

    vec4 texels[BLOCK_SIZE];
    for (int k = 0; k < BLOCK_SIZE; ++k)
    {
        int y = k / DIM;
        int x = k - y * DIM;
        ivec2 pixelPos = ivec2(int(bx) * DIM + x, int(by) * DIM + y);
        pixelPos = clamp(pixelPos, ivec2(0), ivec2(int(u.width) - 1, int(u.height) - 1));
        texels[k] = texelFetch(uSrc, pixelPos, 0) * 255.0;
    }
    uint blockID = by * u.blocksX + bx;
    blocks[blockID] = encode_block(texels);
}

)GLSL"
    ;

    struct PushConstants
    {
        u32 width;
        u32 height;
        u32 blocksX;
        u32 _pad;
    };

} // namespace

    AstcNieppComputeAvailability queryAstcNieppCompute(VkPhysicalDevice)
    {
        return { true, "ASTC niepp compute available (4x4 LDR)" };
    }

    AstcNieppCompute::~AstcNieppCompute()
    {
        destroy();
    }

    void AstcNieppCompute::destroy()
    {
        if (m_device == VK_NULL_HANDLE)
            return;
        if (m_desc_pool) vkDestroyDescriptorPool(m_device, m_desc_pool, nullptr);
        if (m_sampler) vkDestroySampler(m_device, m_sampler, nullptr);
        if (m_pipeline) vkDestroyPipeline(m_device, m_pipeline, nullptr);
        if (m_pipeline_layout) vkDestroyPipelineLayout(m_device, m_pipeline_layout, nullptr);
        if (m_set_layout) vkDestroyDescriptorSetLayout(m_device, m_set_layout, nullptr);
        if (m_shader) vkDestroyShaderModule(m_device, m_shader, nullptr);
        m_desc_pool = VK_NULL_HANDLE;
        m_sampler = VK_NULL_HANDLE;
        m_pipeline = VK_NULL_HANDLE;
        m_pipeline_layout = VK_NULL_HANDLE;
        m_set_layout = VK_NULL_HANDLE;
        m_shader = VK_NULL_HANDLE;
        m_device = VK_NULL_HANDLE;
        m_physical = VK_NULL_HANDLE;
        m_submitter = nullptr;
        m_pool = VK_NULL_HANDLE;
    }

    u32 AstcNieppCompute::findMemoryType(u32 typeBits, VkMemoryPropertyFlags props) const
    {
        VkPhysicalDeviceMemoryProperties memProps;
        vkGetPhysicalDeviceMemoryProperties(m_physical, &memProps);
        for (u32 i = 0; i < memProps.memoryTypeCount; ++i)
            if ((typeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & props) == props)
                return i;
        return 0;
    }

    void AstcNieppCompute::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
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

    VkResult AstcNieppCompute::submitOneTime(const std::function<void(VkCommandBuffer)>& record) const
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

    bool AstcNieppCompute::create(VkPhysicalDevice physical, VkDevice device,
                             QueueSubmitter& submitter, VkCommandPool pool, Allocator& allocator, std::string& error)
    {
        destroy();
        m_physical = physical;
        m_device = device;
        m_submitter = &submitter;
        m_pool = pool;
        m_allocator = &allocator;

        Compiler compiler;
        Shader shader = compiler.compile(kAstcSource, ShaderStage::Compute);
        if (!shader)
        {
            error = "ASTC niepp shader compile failed:\n" + shader.log;
            destroy();
            return false;
        }
        m_shader = Compiler::createShaderModule(m_device, shader);

        VkDescriptorSetLayoutBinding bindings[2] = {
            { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        };
        VkDescriptorSetLayoutCreateInfo setInfo { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = bindings };
        if (vkCreateDescriptorSetLayout(m_device, &setInfo, nullptr, &m_set_layout) != VK_SUCCESS)
        {
            error = "ASTC niepp: set layout failed";
            destroy();
            return false;
        }

        VkPushConstantRange push { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = sizeof(PushConstants) };
        VkPipelineLayoutCreateInfo plInfo { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &m_set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
        if (vkCreatePipelineLayout(m_device, &plInfo, nullptr, &m_pipeline_layout) != VK_SUCCESS)
        {
            error = "ASTC niepp: pipeline layout failed";
            destroy();
            return false;
        }

        VkComputePipelineCreateInfo pipeInfo {
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m_shader, .pName = "main" },
            .layout = m_pipeline_layout,
        };
        if (vkCreateComputePipelines(m_device, VK_NULL_HANDLE, 1, &pipeInfo, nullptr, &m_pipeline) != VK_SUCCESS)
        {
            error = "ASTC niepp: pipeline failed";
            destroy();
            return false;
        }

        VkDescriptorPoolSize poolSizes[2] = {
            { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 },
            { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 },
        };
        VkDescriptorPoolCreateInfo poolInfo {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
            .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = poolSizes,
        };
        if (vkCreateDescriptorPool(m_device, &poolInfo, nullptr, &m_desc_pool) != VK_SUCCESS)
        {
            error = "ASTC niepp: descriptor pool failed";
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
            error = "ASTC niepp: sampler failed";
            destroy();
            return false;
        }
        return true;
    }

    AstcNieppComputeEncodeResult AstcNieppCompute::encodeFromImage(
        VkImage /*src_image*/, VkImageView src_view,
        u32 width, u32 height,
        VkFormat bc_format,
        ImageAllocation* out_alloc, VkImageView* out_view,
        u8* out_blocks, u64 out_bytes)
    {
        AstcNieppComputeEncodeResult result;
        if (!ready())
        {
            result.error = "ASTC niepp not initialized";
            return result;
        }

        TextureCompression tc(TextureCompression::ASTC_UNORM_4x4);
        const u64 need = tc.getBlockBytes(int(width), int(height));
        if (out_blocks && out_bytes < need)
        {
            result.error = "ASTC niepp: output buffer too small";
            return result;
        }

        const u32 blocksX = (width + 3u) / 4u;
        const u32 blocksY = (height + 3u) / 4u;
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
        VkWriteDescriptorSet writes[2] = {
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &imageInfo },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bufferInfo },
        };
        vkUpdateDescriptorSets(m_device, 2, writes, 0, nullptr);

        PushConstants push { .width = width, .height = height, .blocksX = blocksX };

        const u64 t0 = Time::us();
        VkResult submitted = submitOneTime([&](VkCommandBuffer cmd)
        {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline_layout, 0, 1, &descSet, 0, nullptr);
            vkCmdPushConstants(cmd, m_pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
            vkCmdDispatch(cmd, (blocksX + 7u) / 8u, (blocksY + 7u) / 8u, 1);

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
