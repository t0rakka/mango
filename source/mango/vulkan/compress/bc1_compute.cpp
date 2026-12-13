/*
    BC1. The block that taught GPUs to live on a budget.

    S3 Texture Compression, Konstantine Iourcha, Krishna Nayak and Zhou Hong
    at S3 Graphics. Patented in the late nineties, shipped as DXT1, and later
    renamed BC1 when Direct3D 10 lined the family up. Sixty-four bits: two
    RGB565 endpoints and sixteen 2-bit indices along the line between them.
    Order the endpoints one way and you get four colors. Order them the other
    way and the fourth color is transparent. That punch bit is still the
    whole reason BC1_RGBA exists.

    The shader in this file is original. Principal axis, then index
    assignment, written against the published block layout. It is not
    stb_dxt (Fabian Giesen, ported by Sean Barrett, MIT or public domain),
    not Betsy (Matias N. Goldberg, MIT), and not the DirectXTex CPU encoder.
    Those were read so this one would not accidentally become them.

    Rewritten as a Vulkan compute shader for the mango compressor: a
    sampleable image in, a BC1 image out. The format's history is not a
    copyright on this kernel.
*/

#include "bc1_compute.hpp"
#include "block_image.hpp"

#include <algorithm>
#include <cstring>
#include <functional>

#include <mango/core/core.hpp>
#include <mango/vulkan/compiler.hpp>

using namespace mango;
using namespace mango::image;
using namespace mango::vulkan;

namespace mango::vulkan
{
namespace
{

    // Original BC1 compute: principal-axis endpoints + Euclidean index assign.
    // Optional LS refine passes via push.refinements (effort).
    static const char* kBc1ComputeSource = R"(#version 450

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(binding = 0) uniform sampler2D uSrc;
layout(std430, binding = 1) writeonly restrict buffer Blocks {
    uvec2 blocks[];
};

layout(push_constant) uniform Push {
    uint width;
    uint height;
    uint blocksX;
    uint punchAlpha;   // 1 = BC1a
    uint refinements;  // LS refine iterations
} pc;

vec3 expand565(uint c)
{
    float r = float((c >> 11) & 31u);
    float g = float((c >> 5) & 63u);
    float b = float(c & 31u);
    return vec3(
        (r * 527.0 + 23.0) / 64.0,
        (g * 259.0 + 33.0) / 64.0,
        (b * 527.0 + 23.0) / 64.0) / 255.0;
}

uint pack565(vec3 c)
{
    c = clamp(c, 0.0, 1.0);
    uint r = uint(c.r * 31.0 + 0.5);
    uint g = uint(c.g * 63.0 + 0.5);
    uint b = uint(c.b * 31.0 + 0.5);
    return (r << 11) | (g << 5) | b;
}

void palette4(uint c0, uint c1, out vec3 pal[4])
{
    pal[0] = expand565(c0);
    pal[1] = expand565(c1);
    pal[2] = (2.0 * pal[0] + pal[1]) / 3.0;
    pal[3] = (pal[0] + 2.0 * pal[1]) / 3.0;
}

void palette3(uint c0, uint c1, out vec3 pal[4])
{
    pal[0] = expand565(c0);
    pal[1] = expand565(c1);
    pal[2] = 0.5 * (pal[0] + pal[1]);
    pal[3] = vec3(0.0);
}

float blockError(vec3 pix[16], bool opaque[16], uint c0, uint c1, bool fourColor, uint mask)
{
    vec3 pal[4];
    if (fourColor)
        palette4(c0, c1, pal);
    else
        palette3(c0, c1, pal);

    float err = 0.0;
    for (uint i = 0u; i < 16u; ++i)
    {
        if (!fourColor && !opaque[i])
            continue;
        uint idx = (mask >> (i * 2u)) & 3u;
        if (!fourColor && idx == 3u)
            continue;
        vec3 d = pix[i] - pal[idx];
        err += dot(d, d);
    }
    return err;
}

uint assignIndices(vec3 pix[16], bool opaque[16], uint c0, uint c1, bool fourColor)
{
    vec3 pal[4];
    if (fourColor)
        palette4(c0, c1, pal);
    else
        palette3(c0, c1, pal);

    uint mask = 0u;
    for (uint i = 0u; i < 16u; ++i)
    {
        uint best = 0u;
        if (!fourColor && !opaque[i])
        {
            best = 3u;
        }
        else
        {
            float bestD = 1e30;
            uint limit = fourColor ? 4u : 3u;
            for (uint k = 0u; k < limit; ++k)
            {
                vec3 d = pix[i] - pal[k];
                float e = dot(d, d);
                if (e < bestD)
                {
                    bestD = e;
                    best = k;
                }
            }
        }
        mask |= best << (i * 2u);
    }
    return mask;
}

void refineLS(vec3 pix[16], bool opaque[16], uint mask, bool fourColor,
              out uint outC0, out uint outC1)
{
    // Weighted least-squares for endpoints along clusters (ryg-style idea, own code).
    vec3 sum0 = vec3(0.0);
    vec3 sum1 = vec3(0.0);
    float w00 = 0.0, w01 = 0.0, w11 = 0.0;

    for (uint i = 0u; i < 16u; ++i)
    {
        if (!fourColor && !opaque[i])
            continue;
        uint idx = (mask >> (i * 2u)) & 3u;
        if (!fourColor && idx == 3u)
            continue;

        float a = 0.0;
        float b = 0.0;
        if (fourColor)
        {
            // indices map to weights (1,0), (0,1), (2/3,1/3), (1/3,2/3)
            if (idx == 0u) { a = 1.0; b = 0.0; }
            else if (idx == 1u) { a = 0.0; b = 1.0; }
            else if (idx == 2u) { a = 2.0 / 3.0; b = 1.0 / 3.0; }
            else { a = 1.0 / 3.0; b = 2.0 / 3.0; }
        }
        else
        {
            if (idx == 0u) { a = 1.0; b = 0.0; }
            else if (idx == 1u) { a = 0.0; b = 1.0; }
            else { a = 0.5; b = 0.5; }
        }

        sum0 += a * pix[i];
        sum1 += b * pix[i];
        w00 += a * a;
        w01 += a * b;
        w11 += b * b;
    }

    float det = w00 * w11 - w01 * w01;
    vec3 e0, e1;
    if (abs(det) < 1e-8)
    {
        e0 = sum0 + sum1;
        e1 = e0;
        float n = w00 + 2.0 * w01 + w11;
        if (n > 0.0)
        {
            e0 /= n;
            e1 = e0;
        }
    }
    else
    {
        e0 = (w11 * sum0 - w01 * sum1) / det;
        e1 = (w00 * sum1 - w01 * sum0) / det;
    }

    outC0 = pack565(e0);
    outC1 = pack565(e1);
}

void main()
{
    uvec2 blockCoord = gl_GlobalInvocationID.xy;
    if (blockCoord.x >= pc.blocksX)
        return;

    uint blocksY = (pc.height + 3u) / 4u;
    if (blockCoord.y >= blocksY)
        return;

    vec3 pix[16];
    bool opaque[16];
    bool anyTransparent = false;
    bool allTransparent = true;

    ivec2 base = ivec2(blockCoord) * 4;
    for (uint i = 0u; i < 16u; ++i)
    {
        ivec2 p = base + ivec2(int(i & 3u), int(i >> 2u));
        p = clamp(p, ivec2(0), ivec2(int(pc.width) - 1, int(pc.height) - 1));
        vec4 s = texelFetch(uSrc, p, 0);
        pix[i] = s.rgb;
        opaque[i] = true;
        if (pc.punchAlpha != 0u)
        {
            opaque[i] = s.a >= 0.5;
            anyTransparent = anyTransparent || !opaque[i];
            allTransparent = allTransparent && !opaque[i];
        }
        else
        {
            allTransparent = false;
        }
    }

    uint c0 = 0u;
    uint c1 = 0u;
    uint mask = 0u;
    bool fourColor = true;

    if (pc.punchAlpha != 0u && allTransparent)
    {
        c0 = 0u;
        c1 = 0u;
        mask = 0xFFFFFFFFu; // all index 3
        fourColor = false;
    }
    else
    {
        // Mean of opaque pixels
        vec3 mean = vec3(0.0);
        float count = 0.0;
        for (uint i = 0u; i < 16u; ++i)
        {
            if (!opaque[i])
                continue;
            mean += pix[i];
            count += 1.0;
        }
        if (count < 1.0)
            mean = vec3(0.0);
        else
            mean /= count;

        // Covariance → principal axis (power iteration)
        mat3 cov = mat3(0.0);
        for (uint i = 0u; i < 16u; ++i)
        {
            if (!opaque[i])
                continue;
            vec3 d = pix[i] - mean;
            cov[0] += d * d.x;
            cov[1] += d * d.y;
            cov[2] += d * d.z;
        }
        vec3 axis = vec3(cov[0][0], cov[1][1], cov[2][2]);
        if (dot(axis, axis) < 1e-12)
            axis = vec3(1.0, 0.0, 0.0);
        else
            axis = normalize(axis);

        for (uint it = 0u; it < 4u; ++it)
        {
            vec3 v = cov * axis;
            float len2 = dot(v, v);
            if (len2 < 1e-20)
                break;
            axis = v * inversesqrt(len2);
        }

        float minDot = 1e30;
        float maxDot = -1e30;
        vec3 minC = mean;
        vec3 maxC = mean;
        for (uint i = 0u; i < 16u; ++i)
        {
            if (!opaque[i])
                continue;
            float t = dot(pix[i] - mean, axis);
            if (t < minDot) { minDot = t; minC = pix[i]; }
            if (t > maxDot) { maxDot = t; maxC = pix[i]; }
        }

        c0 = pack565(maxC);
        c1 = pack565(minC);

        fourColor = !(pc.punchAlpha != 0u && anyTransparent);
        if (fourColor)
        {
            if (c0 < c1)
            {
                uint tmp = c0; c0 = c1; c1 = tmp;
            }
            else if (c0 == c1)
            {
                // Force distinct endpoints for 4-color when possible
                if (c0 < 0xFFFFu)
                    c0 = c0 + 1u;
                else
                    c1 = c1 - 1u;
            }
        }
        else
        {
            if (c0 > c1)
            {
                uint tmp = c0; c0 = c1; c1 = tmp;
            }
        }

        mask = assignIndices(pix, opaque, c0, c1, fourColor);
        float bestErr = blockError(pix, opaque, c0, c1, fourColor, mask);

        for (uint r = 0u; r < pc.refinements; ++r)
        {
            uint nc0, nc1;
            refineLS(pix, opaque, mask, fourColor, nc0, nc1);
            if (fourColor)
            {
                if (nc0 < nc1) { uint t = nc0; nc0 = nc1; nc1 = t; }
                else if (nc0 == nc1)
                {
                    if (nc0 < 0xFFFFu) nc0++; else if (nc1 > 0u) nc1--;
                }
            }
            else
            {
                if (nc0 > nc1) { uint t = nc0; nc0 = nc1; nc1 = t; }
            }
            uint nmask = assignIndices(pix, opaque, nc0, nc1, fourColor);
            float nerr = blockError(pix, opaque, nc0, nc1, fourColor, nmask);
            if (nerr + 1e-8 < bestErr)
            {
                bestErr = nerr;
                c0 = nc0;
                c1 = nc1;
                mask = nmask;
            }
            else
            {
                break; // refine stopped helping
            }
        }
    }

    uint blockIndex = blockCoord.y * pc.blocksX + blockCoord.x;
    blocks[blockIndex] = uvec2(c0 | (c1 << 16), mask);
}
)";

    struct PushConstants
    {
        u32 width;
        u32 height;
        u32 blocksX;
        u32 punchAlpha;
        u32 refinements;
        u32 _pad0;
        u32 _pad1;
        u32 _pad2;
    };

} // namespace

    Bc1ComputeAvailability queryBc1Compute(VkPhysicalDevice /*physicalDevice*/)
    {
        // Pipeline create is the real gate; advertise support so the workbench
        // can prefer compute and fall back if create/encode fails.
        return { true, "BC1 compute available" };
    }

    Bc1Compute::~Bc1Compute()
    {
        destroy();
    }

    void Bc1Compute::destroy()
    {
        if (m_device == VK_NULL_HANDLE)
            return;

        if (m_desc_pool)
            vkDestroyDescriptorPool(m_device, m_desc_pool, nullptr);
        if (m_sampler)
            vkDestroySampler(m_device, m_sampler, nullptr);
        if (m_pipeline)
            vkDestroyPipeline(m_device, m_pipeline, nullptr);
        if (m_pipeline_layout)
            vkDestroyPipelineLayout(m_device, m_pipeline_layout, nullptr);
        if (m_set_layout)
            vkDestroyDescriptorSetLayout(m_device, m_set_layout, nullptr);
        if (m_shader)
            vkDestroyShaderModule(m_device, m_shader, nullptr);

        m_desc_pool = VK_NULL_HANDLE;
        m_sampler = VK_NULL_HANDLE;
        m_pipeline = VK_NULL_HANDLE;
        m_pipeline_layout = VK_NULL_HANDLE;
        m_set_layout = VK_NULL_HANDLE;
        m_shader = VK_NULL_HANDLE;
        m_device = VK_NULL_HANDLE;
        m_physical = VK_NULL_HANDLE;
    }

    bool Bc1Compute::create(VkPhysicalDevice physical, VkDevice device,
                            std::string& error)
    {
        destroy();
        m_physical = physical;
        m_device = device;

        Compiler compiler;
        Shader shader = compiler.compile(kBc1ComputeSource, ShaderStage::Compute);
        if (!shader)
        {
            error = "BC1 compute shader compile failed:\n" + shader.log;
            destroy();
            return false;
        }
        m_shader = Compiler::createShaderModule(m_device, shader);

        VkDescriptorSetLayoutBinding bindings[2] =
        {
            { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        };
        VkDescriptorSetLayoutCreateInfo setInfo
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = 2,
            .pBindings = bindings,
        };
        if (vkCreateDescriptorSetLayout(m_device, &setInfo, nullptr, &m_set_layout) != VK_SUCCESS)
        {
            error = "BC1 compute: descriptor set layout failed";
            destroy();
            return false;
        }

        VkPushConstantRange push
        {
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
            .offset = 0,
            .size = sizeof(PushConstants),
        };
        VkPipelineLayoutCreateInfo plInfo
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 1,
            .pSetLayouts = &m_set_layout,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &push,
        };
        if (vkCreatePipelineLayout(m_device, &plInfo, nullptr, &m_pipeline_layout) != VK_SUCCESS)
        {
            error = "BC1 compute: pipeline layout failed";
            destroy();
            return false;
        }

        VkComputePipelineCreateInfo pipeInfo
        {
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage =
            {
                .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                .module = m_shader,
                .pName = "main",
            },
            .layout = m_pipeline_layout,
        };
        if (vkCreateComputePipelines(m_device, VK_NULL_HANDLE, 1, &pipeInfo, nullptr, &m_pipeline) != VK_SUCCESS)
        {
            error = "BC1 compute: pipeline create failed";
            destroy();
            return false;
        }

        VkDescriptorPoolSize poolSizes[2] =
        {
            { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32 },
            { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 32 },
        };
        VkDescriptorPoolCreateInfo poolInfo
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
            .maxSets = 32,
            .poolSizeCount = 2,
            .pPoolSizes = poolSizes,
        };
        if (vkCreateDescriptorPool(m_device, &poolInfo, nullptr, &m_desc_pool) != VK_SUCCESS)
        {
            error = "BC1 compute: descriptor pool failed";
            destroy();
            return false;
        }

        VkSamplerCreateInfo samplerInfo
        {
            .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .magFilter = VK_FILTER_NEAREST,
            .minFilter = VK_FILTER_NEAREST,
            .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
            .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .maxLod = 1.0f,
        };
        if (vkCreateSampler(m_device, &samplerInfo, nullptr, &m_sampler) != VK_SUCCESS)
        {
            error = "BC1 compute: sampler failed";
            destroy();
            return false;
        }

        return true;
    }

    Bc1ComputeEncodeResult Bc1Compute::record(
        VkImageView src_view,
        u32 width, u32 height,
        bool punch_alpha, int effort,
        BlockBatch& batch)
    {
        Bc1ComputeEncodeResult result;
        if (!ready())
        {
            result.error = "BC1 compute not initialized";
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

        VkDescriptorImageInfo imageInfo
        {
            .sampler = m_sampler,
            .imageView = src_view,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };
        const VkDescriptorBufferInfo& bufferInfo = batch.output;
        VkWriteDescriptorSet writes[2] =
        {
            {
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = descSet,
                .dstBinding = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = &imageInfo,
            },
            {
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = descSet,
                .dstBinding = 1,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pBufferInfo = &bufferInfo,
            },
        };
        vkUpdateDescriptorSets(m_device, 2, writes, 0, nullptr);

        PushConstants push
        {
            .width = width,
            .height = height,
            .blocksX = blocksX,
            .punchAlpha = punch_alpha ? 1u : 0u,
            .refinements = u32(std::max(0, effort)),
        };

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
            m_pipeline_layout, 0, 1, &descSet, 0, nullptr);
        vkCmdPushConstants(cmd, m_pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT,
            0, sizeof(push), &push);

        const u32 gx = (blocksX + 7u) / 8u;
        const u32 gy = (blocksY + 7u) / 8u;
        vkCmdDispatch(cmd, gx, gy, 1);

        result.success = true;
        return result;
    }

} // namespace mango::vulkan
