/*
    EAC R11. Eleven bits of one channel, and a table.

    Khronos published EAC next to ETC2. A base codeword, a multiplier, a
    table index, and sixteen small indices into that table. Eight bytes.
    Signed and unsigned are the same shape with a different range.

    The search is a seeded walk over base, table and multiplier, the window
    Basis Universal and Skia use, plus a short local refine. Constant blocks
    bail out early. The bit packing is inspired by Betsy's eac.glsl. Matias
    N. Goldberg wrote that one from scratch (Copyright 2020-2022, MIT) after
    reading Jean-Philippe André's etc2_encoder (Copyright (C) 2014,
    BSD-2-Clause) and deciding the brute-force loop was too buggy to keep.
    This is not his GLSL. It is the packing, and a search written for this
    compressor.

        https://github.com/darksylinc/betsy
        SPDX-License-Identifier: MIT

    Rewritten as a Vulkan compute shader for the mango compressor.
*/

#include "eac_compute.hpp"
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

    static const char* kEacSource =
R"GLSL(
#version 450
/*
    EAC R11 unsigned/signed compute encoder — Phase 5.

    Fast seeded search (Basis/Skia-style): per-table base/mult from block
    min/max, small windows, local refine. Packing: Betsy MIT lineage.
    One thread per 4x4 block. See info/LICENSE-ETC.md.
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
    uint channel; // 0=R, 1=G
    uint signedMode;
} u;

const int kMod[16][8] = {
    { -3, -6, -9, -15, 2, 5, 8, 14 },
    { -3, -7, -10, -13, 2, 6, 9, 12 },
    { -2, -5, -8, -13, 1, 4, 7, 12 },
    { -2, -4, -6, -13, 1, 3, 5, 12 },
    { -3, -6, -8, -12, 2, 5, 7, 11 },
    { -3, -7, -9, -11, 2, 6, 8, 10 },
    { -4, -7, -8, -11, 3, 6, 7, 10 },
    { -3, -5, -8, -11, 2, 4, 7, 10 },
    { -2, -6, -8, -10, 1, 5, 7, 9 },
    { -2, -5, -8, -10, 1, 4, 7, 9 },
    { -2, -4, -8, -10, 1, 3, 7, 9 },
    { -2, -5, -7, -10, 1, 4, 6, 9 },
    { -3, -4, -7, -10, 2, 3, 6, 9 },
    { -1, -2, -3, -10, 0, 1, 2, 9 },
    { -4, -6, -8, -9, 3, 5, 7, 8 },
    { -3, -5, -7, -9, 2, 4, 6, 8 }
};
const int kTabMin[16] = int[](-15,-13,-13,-13,-12,-11,-11,-11,-10,-10,-10,-10,-10,-10,-9,-9);
const int kTabMax[16] = int[](14,12,12,12,11,10,10,10,9,9,9,9,9,9,8,8);

int clampi(int v, int lo, int hi) { return clamp(v, lo, hi); }

int loadPixel(ivec2 base, int i)
{
    int x = i >> 2;
    int y = i & 3;
    ivec2 p = clamp(base + ivec2(x, y), ivec2(0),
                    ivec2(int(u.width) - 1, int(u.height) - 1));
    float v = (u.channel != 0u) ? texelFetch(uSrc, p, 0).g : texelFetch(uSrc, p, 0).r;
    if (u.signedMode != 0u)
        return int(round((v * 2.0 - 1.0) * 1023.0));
    return int(round(v * 2047.0));
}

uint evalError(int pixels[16], int baseCw, int mult, int table, uint bestSoFar)
{
    int base = (u.signedMode != 0u) ? (baseCw * 8) : (baseCw * 8 + 4);
    int m = mult > 0 ? mult * 8 : 1;
    int lo = (u.signedMode != 0u) ? -1023 : 0;
    int hi = (u.signedMode != 0u) ? 1023 : 2047;
    uint err = 0u;
    for (int i = 0; i < 16; ++i)
    {
        int best = 0x7fffffff;
        int px = pixels[i];
        // Unrolled-ish tight loop; early-out on bound.
        for (int j = 0; j < 8; ++j)
            best = min(best, abs(px - clampi(base + kMod[table][j] * m, lo, hi)));
        err += uint(best * best);
        if (err >= bestSoFar)
            return err;
    }
    return err;
}

uvec2 packEac(int pixels[16], int baseCw, int mult, uint table)
{
    int base = (u.signedMode != 0u) ? (baseCw * 8) : (baseCw * 8 + 4);
    int m = mult > 0 ? mult * 8 : 1;
    int lo = (u.signedMode != 0u) ? -1023 : 0;
    int hi = (u.signedMode != 0u) ? 1023 : 2047;
    uint idx[16];
    for (int i = 0; i < 16; ++i)
    {
        int best = 0x7fffffff;
        uint bestJ = 0u;
        int px = pixels[i];
        for (uint j = 0u; j < 8u; ++j)
        {
            int e = abs(px - clampi(base + kMod[table][int(j)] * m, lo, hi));
            if (e < best) { best = e; bestJ = j; }
        }
        idx[i] = bestJ;
    }
    uint iBase = (u.signedMode != 0u) ? uint(baseCw & 255) : uint(baseCw);
    uvec2 outb;
    outb.x = iBase | (table << 8u) | (uint(mult) << 12u);
    outb.x |= (idx[0] << 21u) | (idx[1] << 18u) | ((idx[2] & 6u) << 15u);
    outb.x |= ((idx[2] & 1u) << 31u) | (idx[3] << 28u) | (idx[4] << 25u) | ((idx[5] & 4u) << 22u);
    outb.y = ((idx[5] & 3u) << 6u) | (idx[6] << 3u) | idx[7];
    outb.y |= (idx[8] << 13u) | (idx[9] << 10u) | ((idx[10] & 6u) << 7u);
    outb.y |= ((idx[10] & 1u) << 23u) | (idx[11] << 20u) | (idx[12] << 17u) | ((idx[13] & 4u) << 14u);
    outb.y |= ((idx[13] & 3u) << 30u) | (idx[14] << 27u) | (idx[15] << 24u);
    return outb;
}

void consider(int pixels[16], int baseCw, int mult, int table,
              inout uint bestErr, inout int bestBase, inout int bestMult, inout int bestTable)
{
    uint err = evalError(pixels, baseCw, mult, table, bestErr);
    if (err < bestErr)
    {
        bestErr = err;
        bestBase = baseCw;
        bestMult = mult;
        bestTable = table;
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
    int pixels[16];
    for (int i = 0; i < 16; ++i)
        pixels[i] = loadPixel(base, i);

    int baseLo = (u.signedMode != 0u) ? -128 : 0;
    int baseHi = (u.signedMode != 0u) ? 127 : 255;

    int vmin = pixels[0];
    int vmax = pixels[0];
    for (int i = 1; i < 16; ++i)
    {
        vmin = min(vmin, pixels[i]);
        vmax = max(vmax, pixels[i]);
    }

    int bestBase;
    int bestMult;
    int bestTable;

    if (vmin == vmax)
    {
        bestBase = (u.signedMode != 0u)
            ? clampi((vmin + (vmin < 0 ? -4 : 4)) / 8, baseLo, baseHi)
            : clampi((vmin - 4) / 8, baseLo, baseHi);
        blocks[by * u.blocksX + bx] = packEac(pixels, bestBase, 1, 13u);
        return;
    }

    int range = vmax - vmin;
    uint bestErr = 0xffffffffu;
    bestBase = 0;
    bestMult = 1;
    bestTable = 0;

    // Seed: one (base,mult) per table, then small neighborhood.
    const int kBaseRad = 1;
    const int kMulRad = 1;
    for (int table = 0; table < 16; ++table)
    {
        int tMin = kTabMin[table];
        int tMax = kTabMax[table];
        int span = tMax - tMin;
        int mult0 = clampi((range + span * 4) / (span * 8), 0, 15);
        if (mult0 == 0 && range > span)
            mult0 = 1;
        int mPix = mult0 > 0 ? mult0 * 8 : 1;
        int basePix = vmin - tMin * mPix;
        int basePixC = (vmin + vmax) / 2 - ((tMin + tMax) * mPix) / 2;
        basePix = (basePix + basePixC) / 2;
        int base0 = (u.signedMode != 0u)
            ? clampi((basePix + (basePix < 0 ? -4 : 4)) / 8, baseLo, baseHi)
            : clampi((basePix - 4) / 8, baseLo, baseHi);

        int bMin = clampi(base0 - kBaseRad, baseLo, baseHi);
        int bMax = clampi(base0 + kBaseRad, baseLo, baseHi);
        int mMin = clampi(mult0 - kMulRad, 0, 15);
        int mMax = clampi(mult0 + kMulRad, 0, 15);
        for (int baseCw = bMin; baseCw <= bMax; ++baseCw)
            for (int mult = mMin; mult <= mMax; ++mult)
                consider(pixels, baseCw, mult, table, bestErr, bestBase, bestMult, bestTable);
        if (bestErr == 0u)
            break;
    }

    // Refine winner table more tightly; also probe neighbors ±1 table.
    if (bestErr > 0u)
    {
        int bMin = clampi(bestBase - 4, baseLo, baseHi);
        int bMax = clampi(bestBase + 4, baseLo, baseHi);
        int mMin = clampi(bestMult - 2, 0, 15);
        int mMax = clampi(bestMult + 2, 0, 15);
        int t0 = max(bestTable - 1, 0);
        int t1 = min(bestTable + 1, 15);
        for (int table = t0; table <= t1; ++table)
            for (int baseCw = bMin; baseCw <= bMax; ++baseCw)
                for (int mult = mMin; mult <= mMax; ++mult)
                    consider(pixels, baseCw, mult, table, bestErr, bestBase, bestMult, bestTable);
    }

    blocks[by * u.blocksX + bx] = packEac(pixels, bestBase, bestMult, uint(bestTable));
}
)GLSL"
    ;

    struct PushConstants
    {
        u32 width;
        u32 height;
        u32 blocksX;
        u32 channel;
        u32 signedMode;
        u32 _pad[3];
    };

} // namespace

    EacComputeAvailability queryEacCompute(VkPhysicalDevice)
    {
        return { true, "EAC R11 compute available" };
    }

    EacCompute::~EacCompute()
    {
        destroy();
    }

    void EacCompute::destroy()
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

    u32 EacCompute::findMemoryType(u32 typeBits, VkMemoryPropertyFlags props) const
    {
        VkPhysicalDeviceMemoryProperties memProps;
        vkGetPhysicalDeviceMemoryProperties(m_physical, &memProps);
        for (u32 i = 0; i < memProps.memoryTypeCount; ++i)
            if ((typeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & props) == props)
                return i;
        return 0;
    }

    void EacCompute::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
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

    VkResult EacCompute::submitOneTime(const std::function<void(VkCommandBuffer)>& record) const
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

    bool EacCompute::create(VkPhysicalDevice physical, VkDevice device,
                             QueueSubmitter& submitter, VkCommandPool pool, Allocator& allocator, std::string& error)
    {
        destroy();
        m_physical = physical;
        m_device = device;
        m_submitter = &submitter;
        m_pool = pool;
        m_allocator = &allocator;

        Compiler compiler;
        Shader shader = compiler.compile(kEacSource, ShaderStage::Compute);
        if (!shader)
        {
            error = "EAC compute shader compile failed:\n" + shader.log;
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
            error = "EAC: set layout failed";
            destroy();
            return false;
        }

        VkPushConstantRange push { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = sizeof(PushConstants) };
        VkPipelineLayoutCreateInfo plInfo { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &m_set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
        if (vkCreatePipelineLayout(m_device, &plInfo, nullptr, &m_pipeline_layout) != VK_SUCCESS)
        {
            error = "EAC: pipeline layout failed";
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
            error = "EAC: pipeline failed";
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
            error = "EAC: descriptor pool failed";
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
            error = "EAC: sampler failed";
            destroy();
            return false;
        }
        return true;
    }

    EacComputeEncodeResult EacCompute::encodeFromImage(
        VkImage /*src_image*/, VkImageView src_view,
        u32 width, u32 height, u32 channel, u32 signed_mode,
        VkFormat bc_format,
        ImageAllocation* out_alloc, VkImageView* out_view,
        u8* out_blocks, u64 out_bytes)
    {
        EacComputeEncodeResult result;
        if (!ready())
        {
            result.error = "EAC compute not initialized";
            return result;
        }

        TextureCompression tc(TextureCompression::EAC_R11);
        const u64 need = tc.getBlockBytes(int(width), int(height));
        if (out_blocks && out_bytes < need)
        {
            result.error = "EAC: output buffer too small";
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

        PushConstants push { .width = width, .height = height, .blocksX = blocksX, .channel = channel, .signedMode = signed_mode };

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
