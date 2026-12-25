/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/vulkan/compiler.hpp>
#include <mango/image/compression.hpp>
#include "block_compute.hpp"

namespace mango::vulkan::detail
{
    BlockCompute::BlockCompute(VkDevice device)
        : m_device(device)
    {
        VkDescriptorSetLayoutBinding bindings[] =
        {
            { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        };
        VkDescriptorSetLayoutCreateInfo set =
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = 2, .pBindings = bindings,
        };
        if (vkCreateDescriptorSetLayout(device, &set, nullptr, &m_set) != VK_SUCCESS)
            return;
        VkPushConstantRange range { VK_SHADER_STAGE_COMPUTE_BIT, 0, 16 };
        VkPipelineLayoutCreateInfo layout =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 1, .pSetLayouts = &m_set,
            .pushConstantRangeCount = 1, .pPushConstantRanges = &range,
        };
        vkCreatePipelineLayout(device, &layout, nullptr, &m_layout);
    }

    BlockCompute::~BlockCompute()
    {
        for (auto& family : m_pipelines)
            for (VkPipeline pipeline : family)
                vkDestroyPipeline(m_device, pipeline, nullptr);
        vkDestroyPipelineLayout(m_device, m_layout, nullptr);
        vkDestroyDescriptorSetLayout(m_device, m_set, nullptr);
    }

    static const char* common = R"GLSL(
layout(local_size_x=8, local_size_y=8) in;
layout(binding=0, std430) readonly buffer Blocks { uint words[]; };
layout(binding=1, OUTPUT_FORMAT) writeonly uniform image2D dest;
layout(push_constant) uniform Params { uint fmt, stride, bw, bh; };

uint bits(uvec4 b, uint pos, uint n)
{
    uint i = pos / 32u;
    uint shift = pos % 32u;
    uint value = b[i] >> shift;
    if (shift + n > 32u)
        value |= b[i+1u] << (32u-shift);
    return value & ((1u << n)-1u);
}

vec4 decodeBlock(uvec4 b, uint i);
void main()
{
    uvec2 p = gl_GlobalInvocationID.xy;
    uvec2 size = imageSize(dest);
    if (any(greaterThanEqual(p, size))) return;
    uint base = ((p.y / bh) * ((size.x + bw - 1u) / bw) + p.x / bw) * stride;
    uvec4 b = uvec4(words[base], words[base+1u], 0, 0);
    if (stride == 4u) b.zw = uvec2(words[base+2u], words[base+3u]);
    imageStore(dest, ivec2(p), decodeBlock(b, (p.y % bh)*bw + p.x % bw));
}
)GLSL";

    VkPipeline BlockCompute::prepare(const BlockPlan& plan, std::string& error)
    {
        if (!m_layout)
            return VK_NULL_HANDLE;

        enum Family { BC, BPTC, ETC, ASTC };
        static const char* const decoders[] =
        {
#include "bc.glsl"
            ,
#include "../bc_partitions.glsl"
#include "bptc.glsl"
            ,
#include "etc.glsl"
            ,
#include "astc_tables.glsl"
#include "astc.glsl"
        };

        const bool fp = plan.output == VK_FORMAT_R16G16B16A16_SFLOAT;
        const Family family = plan.source <= VK_FORMAT_BC5_SNORM_BLOCK ? BC :
            plan.source <= VK_FORMAT_BC7_SRGB_BLOCK ? BPTC :
            plan.source <= VK_FORMAT_EAC_R11G11_SNORM_BLOCK ? ETC : ASTC;
        std::lock_guard lock(m_mutex);
        VkPipeline& pipeline = m_pipelines[family][fp];
        if (pipeline)
            return pipeline;

        std::string source = "#version 450\n#define OUTPUT_FORMAT ";
        source += fp ? "rgba16f\n" : "rgba8\n";
        source += common;
        source += decoders[family];
        Compiler compiler;
        Shader shader = compiler.compile(source, ShaderStage::Compute);
        if (!shader)
        {
            error = shader.log;
            return VK_NULL_HANDLE;
        }
        VkShaderModule module = Compiler::createShaderModule(m_device, shader);
        if (!module)
            return VK_NULL_HANDLE;
        VkComputePipelineCreateInfo info =
        {
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                       .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main" },
            .layout = m_layout,
        };
        VkResult result = vkCreateComputePipelines(m_device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);
        vkDestroyShaderModule(m_device, module, nullptr);
        if (result != VK_SUCCESS)
            error = getString(result);
        return pipeline;
    }

    bool BlockCompute::record(VkCommandBuffer cmd, VkPipeline pipeline, const BlockPlan& plan,
                              VkBuffer buffer, VkImage image, VkImageView view, u32 width, u32 height,
                              VkDescriptorPool& pool)
    {
        VkDescriptorPoolSize sizes[] =
        {
            { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 },
            { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 },
        };
        VkDescriptorPoolCreateInfo create =
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = sizes,
        };
        if (vkCreateDescriptorPool(m_device, &create, nullptr, &pool) != VK_SUCCESS)
            return false;
        VkDescriptorSetAllocateInfo alloc =
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = pool, .descriptorSetCount = 1, .pSetLayouts = &m_set,
        };
        VkDescriptorSet set;
        if (vkAllocateDescriptorSets(m_device, &alloc, &set) != VK_SUCCESS)
            return false;
        VkDescriptorBufferInfo src { buffer, 0, plan.bytes };
        VkDescriptorImageInfo dst { VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL };
        VkWriteDescriptorSet writes[] =
        {
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
              .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &src },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1,
              .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &dst },
        };
        vkUpdateDescriptorSets(m_device, 2, writes, 0, nullptr);
        VkImageMemoryBarrier barrier =
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &barrier);
        image::TextureCompression tc(plan.compression);
        u32 params[] = { u32(plan.source), u32(tc.bytes / 4), u32(tc.width), u32(tc.height) };
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_layout, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cmd, m_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params), params);
        vkCmdDispatch(cmd, (width + 7) / 8, (height + 7) / 8, 1);

        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            0, 0, nullptr, 0, nullptr, 1, &barrier);
        return true;
    }
}
