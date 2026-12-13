/*
    ETC1. Ericsson's way around the BC1 patent.

    Jacob Ström and Tomas Akenine-Möller, "iPACKMAN: High-Quality,
    Low-Complexity Texture Compression for Mobile Phones", Graphics
    Hardware 2005. A 4x4 block split into two 4x2 or 2x4 subblocks, a base
    color, a small delta table, a flip bit, and per-texel indices into the
    table. No interpolated endpoints. That was the point. S3 owned the line
    between two colors, so Ericsson stored a color and a table instead.

    The search follows Google's etc1 encoder, Apache-2.0, Copyright 2009
    Google Inc., vendored in mango as source/external/google/etc1.cpp.
    SPDX-License-Identifier: Apache-2.0

    Rewritten as a Vulkan compute shader for the mango compressor. ETC1 has
    no Vulkan format of its own. Hardware samples the bits as ETC2 RGB,
    which was designed to accept them.
*/

#include "etc1_compute.hpp"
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

    static const char* kEtc1Source =
R"GLSL(
#version 450
/*
    ETC1 compute encoder — Phase 5.

    Algorithm adapted from Google etc1 (Apache-2.0) as used by mango's
    encode_block_etc1. One thread per 4x4 block. See info/LICENSE-ETC.md.

    Output is ETC1-compatible bitstream; sample as ETC2_R8G8B8_UNORM_BLOCK.
*/
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(binding = 0) uniform sampler2D uSrc;
layout(std430, binding = 1) writeonly buffer Blocks {
    uvec2 blocks[];
};

layout(push_constant) uniform Push {
    uint width;
    uint height;
    uint blocksX;
    uint uniformMetric;
} u;

// Perceptual 3:6:1, or every channel alike for data textures.
ivec3 metricW(){ return u.uniformMetric != 0u ? ivec3(1) : ivec3(3,6,1); }

// Google etc1 modifier order: index 0..3 → +a,+b,-a,-b
const int kMod[32] = int[](
    2, 8, -2, -8,
    5, 17, -5, -17,
    9, 29, -9, -29,
    13, 42, -13, -42,
    18, 60, -18, -60,
    24, 80, -24, -80,
    33, 106, -33, -106,
    47, 183, -47, -183
);

int clamp255(int x)
{
    return clamp(x, 0, 255);
}

int convert4To8(int b)
{
    int c = b & 15;
    return (c << 4) | c;
}

int convert5To8(int b)
{
    int c = b & 31;
    return (c << 3) | (c >> 2);
}

int divideBy255(int d)
{
    return (d + 128 + (d >> 8)) >> 8;
}

int convert8To4(int b)
{
    return divideBy255((b & 255) * 15);
}

int convert8To5(int b)
{
    return divideBy255((b & 255) * 31);
}

uint byteSwap(uint v)
{
    return ((v >> 24) & 0xffu)
         | ((v >> 8) & 0xff00u)
         | ((v << 8) & 0xff0000u)
         | ((v << 24) & 0xff000000u);
}

ivec3 loadRgb(ivec2 base, int x, int y)
{
    ivec2 p = clamp(base + ivec2(x, y), ivec2(0),
                    ivec2(int(u.width) - 1, int(u.height) - 1));
    vec3 c = texelFetch(uSrc, p, 0).rgb * 255.0;
    return ivec3(int(c.r + 0.5), int(c.g + 0.5), int(c.b + 0.5));
}

void averageSubblock(ivec2 base, bool flipped, int subBase, out ivec3 avg)
{
    int r = 0, g = 0, b = 0;
    if (flipped)
    {
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 4; ++x)
            {
                ivec3 p = loadRgb(base, x, subBase + y);
                r += p.r; g += p.g; b += p.b;
            }
    }
    else
    {
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 2; ++x)
            {
                ivec3 p = loadRgb(base, subBase + x, y);
                r += p.r; g += p.g; b += p.b;
            }
    }
    avg = ivec3((r + 4) >> 3, (g + 4) >> 3, (b + 4) >> 3);
}

uint chooseModifier(ivec3 baseColor, ivec3 pixel, inout uint low, int bitIndex, int table)
{
    uint bestScore = 0xffffffffu;
    int bestIndex = 0;
    for (int i = 0; i < 4; ++i)
    {
        int modifier = kMod[table * 4 + i];
        int dG = clamp255(baseColor.g + modifier) - pixel.g;
        uint score = uint(metricW().g * dG * dG);
        if (score >= bestScore)
            continue;
        int dR = clamp255(baseColor.r + modifier) - pixel.r;
        score += uint(metricW().r * dR * dR);
        if (score >= bestScore)
            continue;
        int dB = clamp255(baseColor.b + modifier) - pixel.b;
        score += uint(metricW().b * dB * dB);
        if (score < bestScore)
        {
            bestScore = score;
            bestIndex = i;
        }
    }
    low |= (((uint(bestIndex) >> 1) << 16) | (uint(bestIndex) & 1u)) << uint(bitIndex);
    return bestScore;
}

uint encodeSubblock(ivec2 base, bool flipped, int subBase, ivec3 baseColor, int table, inout uint low)
{
    uint score = 0u;
    if (flipped)
    {
        for (int y = 0; y < 2; ++y)
        {
            int yy = subBase + y;
            for (int x = 0; x < 4; ++x)
                score += chooseModifier(baseColor, loadRgb(base, x, yy), low, yy + x * 4, table);
        }
    }
    else
    {
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 2; ++x)
            {
                int xx = subBase + x;
                score += chooseModifier(baseColor, loadRgb(base, xx, y), low, y + xx * 4, table);
            }
    }
    return score;
}

void encodeBaseColors(ivec3 c0, ivec3 c1, out ivec3 b0, out ivec3 b1, inout uint high)
{
    int r51 = convert8To5(c0.r);
    int g51 = convert8To5(c0.g);
    int b51 = convert8To5(c0.b);
    int r52 = convert8To5(c1.r);
    int g52 = convert8To5(c1.g);
    int b52 = convert8To5(c1.b);

    int dr = r52 - r51;
    int dg = g52 - g51;
    int db = b52 - b51;
    bool differential = (dr >= -4 && dr <= 3 && dg >= -4 && dg <= 3 && db >= -4 && db <= 3);

    if (differential)
    {
        b0 = ivec3(convert5To8(r51), convert5To8(g51), convert5To8(b51));
        b1 = ivec3(convert5To8(r51 + dr), convert5To8(g51 + dg), convert5To8(b51 + db));
        high |= uint(r51) << 27;
        high |= uint(dr & 7) << 24;
        high |= uint(g51) << 19;
        high |= uint(dg & 7) << 16;
        high |= uint(b51) << 11;
        high |= uint(db & 7) << 8;
        high |= 2u; // diff bit
    }
    else
    {
        int r41 = convert8To4(c0.r);
        int g41 = convert8To4(c0.g);
        int b41 = convert8To4(c0.b);
        int r42 = convert8To4(c1.r);
        int g42 = convert8To4(c1.g);
        int b42 = convert8To4(c1.b);
        b0 = ivec3(convert4To8(r41), convert4To8(g41), convert4To8(b41));
        b1 = ivec3(convert4To8(r42), convert4To8(g42), convert4To8(b42));
        high |= uint(r41) << 28;
        high |= uint(r42) << 24;
        high |= uint(g41) << 20;
        high |= uint(g42) << 16;
        high |= uint(b41) << 12;
        high |= uint(b42) << 8;
    }
}

void encodeBlockHelper(ivec2 base, ivec3 avg0, ivec3 avg1, bool flipped,
                       out uint bestHigh, out uint bestLow, out uint bestScore)
{
    bestScore = 0xffffffffu;
    bestHigh = 0u;
    bestLow = 0u;

    uint high0 = flipped ? 1u : 0u;
    ivec3 b0, b1;
    encodeBaseColors(avg0, avg1, b0, b1, high0);
    uint originalHigh = high0;

    uint bestScore0 = 0xffffffffu;
    uint bestHigh0 = 0u;
    uint bestLow0 = 0u;

    for (int i = 0; i < 8; ++i)
    {
        uint low = 0u;
        uint high = originalHigh | (uint(i) << 5);
        uint score = encodeSubblock(base, flipped, 0, b0, i, low);
        if (score < bestScore0)
        {
            bestScore0 = score;
            bestHigh0 = high;
            bestLow0 = low;
        }
    }

    for (int i = 0; i < 8; ++i)
    {
        uint low = bestLow0;
        uint high = bestHigh0 | (uint(i) << 2);
        uint score = bestScore0 + encodeSubblock(base, flipped, 2, b1, i, low);
        if (score < bestScore)
        {
            bestScore = score;
            bestHigh = high;
            bestLow = low;
        }
    }
}

void main()
{
    uint bx = gl_GlobalInvocationID.x;
    uint by = gl_GlobalInvocationID.y;
    if (bx >= u.blocksX)
        return;
    uint blocksY = (u.height + 3u) / 4u;
    if (by >= blocksY)
        return;

    ivec2 base = ivec2(int(bx) * 4, int(by) * 4);

    ivec3 avgL, avgR, avgT, avgB;
    averageSubblock(base, false, 0, avgL);
    averageSubblock(base, false, 2, avgR);
    averageSubblock(base, true, 0, avgT);
    averageSubblock(base, true, 2, avgB);

    uint highA, lowA, scoreA;
    uint highB, lowB, scoreB;
    encodeBlockHelper(base, avgL, avgR, false, highA, lowA, scoreA);
    encodeBlockHelper(base, avgT, avgB, true, highB, lowB, scoreB);

    uint high = highA;
    uint low = lowA;
    if (scoreB < scoreA)
    {
        high = highB;
        low = lowB;
    }

    // Match mango CPU: big-endian store of high/low words.
    blocks[by * u.blocksX + bx] = uvec2(byteSwap(high), byteSwap(low));
}

)GLSL"
    ;

    struct PushConstants
    {
        u32 width;
        u32 height;
        u32 blocksX;
        u32 uniformMetric;
    };

} // namespace

    Etc1ComputeAvailability queryEtc1Compute(VkPhysicalDevice)
    {
        return { true, "ETC1 UF compute available (etc1)" };
    }

    Etc1Compute::~Etc1Compute()
    {
        destroy();
    }

    void Etc1Compute::destroy()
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
    }

    bool Etc1Compute::create(VkPhysicalDevice physical, VkDevice device,
                             std::string& error)
    {
        destroy();
        m_physical = physical;
        m_device = device;

        Compiler compiler;
        Shader shader = compiler.compile(kEtc1Source, ShaderStage::Compute);
        if (!shader)
        {
            error = "ETC1 compute shader compile failed:\n" + shader.log;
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
            error = "ETC1: set layout failed";
            destroy();
            return false;
        }

        VkPushConstantRange push { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = sizeof(PushConstants) };
        VkPipelineLayoutCreateInfo plInfo { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &m_set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
        if (vkCreatePipelineLayout(m_device, &plInfo, nullptr, &m_pipeline_layout) != VK_SUCCESS)
        {
            error = "ETC1: pipeline layout failed";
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
            error = "ETC1: pipeline failed";
            destroy();
            return false;
        }

        VkDescriptorPoolSize poolSizes[2] = {
            { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32 },
            { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 32 },
        };
        VkDescriptorPoolCreateInfo poolInfo {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
            .maxSets = 32, .poolSizeCount = 2, .pPoolSizes = poolSizes,
        };
        if (vkCreateDescriptorPool(m_device, &poolInfo, nullptr, &m_desc_pool) != VK_SUCCESS)
        {
            error = "ETC1: descriptor pool failed";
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
            error = "ETC1: sampler failed";
            destroy();
            return false;
        }
        return true;
    }

    Etc1ComputeEncodeResult Etc1Compute::record(
        VkImageView src_view,
        u32 width, u32 height,
        bool uniform_metric,
        BlockBatch& batch)
    {
        Etc1ComputeEncodeResult result;
        if (!ready())
        {
            result.error = "ETC1 compute not initialized";
            return result;
        }

        const u32 blocksX = (width + 3u) / 4u;
        const u32 blocksY = (height + 3u) / 4u;

        VkCommandBuffer cmd = batch.cmd;
        VkDescriptorSet descSet = batch.allocate(m_desc_pool, m_set_layout);
        if (!descSet)
        {
            result.error = "compress: descriptor allocation failed";
            return result;
        }

        VkDescriptorImageInfo imageInfo { .sampler = m_sampler, .imageView = src_view, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        const VkDescriptorBufferInfo& bufferInfo = batch.output;
        VkWriteDescriptorSet writes[2] = {
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &imageInfo },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descSet, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bufferInfo },
        };
        vkUpdateDescriptorSets(m_device, 2, writes, 0, nullptr);

        PushConstants push { .width = width, .height = height, .blocksX = blocksX, .uniformMetric = uniform_metric ? 1u : 0u };

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline_layout, 0, 1, &descSet, 0, nullptr);
        vkCmdPushConstants(cmd, m_pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, (blocksX + 7u) / 8u, (blocksY + 7u) / 8u, 1);

        result.success = true;
        return result;
    }

} // namespace mango::vulkan
