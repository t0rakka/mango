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
    compute shader for the mango compressor. The other seven modes are a
    different project.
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

    static const char* kBc7Source =
R"GLSL(
#version 450
/*
    BC7 mode-6 compute encoder.

    Algorithm adapted from ArmorPaint gpu_bc7.shader (zlib), itself a port of
    richgel999/bc7enc mode-6 (MIT / public domain). See info/LICENSE-BC7.md.

    One thread per 4x4 block. RGBA8 UNORM source → 16-byte BC7 blocks.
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

// Pixel i as 0..255 float4 (ArmorPaint/bc7enc convention).
vec4 loadPixel(ivec2 base, int i)
{
    int x = i & 3;
    int y = i >> 2;
    ivec2 p = clamp(base + ivec2(x, y), ivec2(0),
                    ivec2(int(u.width) - 1, int(u.height) - 1));
    return texelFetch(uSrc, p, 0) * 255.0;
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
    uint bx = gl_GlobalInvocationID.x;
    uint by = gl_GlobalInvocationID.y;
    if (bx >= u.blocksX)
        return;
    uint blocksY = (u.height + 3u) / 4u;
    if (by >= blocksY)
        return;

    ivec2 base = ivec2(int(bx) * 4, int(by) * 4);

    bool hasAlpha = false;
    vec4 meanSum = vec4(0.0);
    vec4 pix[16];
    for (int i = 0; i < 16; ++i)
    {
        pix[i] = loadPixel(base, i);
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
            if (hasAlpha)
            {
                float da = float(interpolate(loA, hiA, j)) - pixA;
                err += 128.0 * (da * da);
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

    blocks[by * u.blocksX + bx] = block;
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

    u32 Bc7Compute::findMemoryType(u32 typeBits, VkMemoryPropertyFlags props) const
    {
        VkPhysicalDeviceMemoryProperties memProps;
        vkGetPhysicalDeviceMemoryProperties(m_physical, &memProps);
        for (u32 i = 0; i < memProps.memoryTypeCount; ++i)
            if ((typeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & props) == props)
                return i;
        return 0;
    }

    void Bc7Compute::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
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

    VkResult Bc7Compute::submitOneTime(const std::function<void(VkCommandBuffer)>& record) const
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

    bool Bc7Compute::create(VkPhysicalDevice physical, VkDevice device,
                             QueueSubmitter& submitter, VkCommandPool pool, Allocator& allocator, std::string& error)
    {
        destroy();
        m_physical = physical;
        m_device = device;
        m_submitter = &submitter;
        m_pool = pool;
        m_allocator = &allocator;

        Compiler compiler;
        Shader shader = compiler.compile(kBc7Source, ShaderStage::Compute);
        if (!shader)
        {
            error = "BC7 compute shader compile failed:\n" + shader.log;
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
        if (vkCreateComputePipelines(m_device, VK_NULL_HANDLE, 1, &pipeInfo, nullptr, &m_pipeline) != VK_SUCCESS)
        {
            error = "BC7: pipeline failed";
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
            .maxLod = 1.0f,
        };
        if (vkCreateSampler(m_device, &samplerInfo, nullptr, &m_sampler) != VK_SUCCESS)
        {
            error = "BC7: sampler failed";
            destroy();
            return false;
        }
        return true;
    }

    Bc7ComputeEncodeResult Bc7Compute::encodeFromImage(
        VkImage /*src_image*/, VkImageView src_view,
        u32 width, u32 height,
        VkFormat bc_format,
        ImageAllocation* out_alloc, VkImageView* out_view,
        u8* out_blocks, u64 out_bytes)
    {
        Bc7ComputeEncodeResult result;
        if (!ready())
        {
            result.error = "BC7 compute not initialized";
            return result;
        }

        TextureCompression tc(TextureCompression::BC7_UNORM);
        const u64 need = tc.getBlockBytes(int(width), int(height));
        if (out_blocks && out_bytes < need)
        {
            result.error = "BC7: output buffer too small";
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
