/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <cstring>
#include <mango/vulkan/compiler.hpp>
#include "icc_compute.hpp"

namespace mango::vulkan::detail
{
    // Use the UNORM storage view. The sRGB sampled view will undo the final
    // encoding when the client samples the finished texture.
    static constexpr char shader[] = R"(#version 450
        layout(local_size_x = 16, local_size_y = 8) in;
        layout(binding = 0, rgba8) uniform image2D pixels;
        layout(binding = 1, std430) readonly buffer Profile { vec4 lut[768]; };

        void main()
        {
            ivec2 p = ivec2(gl_GlobalInvocationID.xy);
            if (any(greaterThanEqual(p, imageSize(pixels))))
                return;
            vec4 value = imageLoad(pixels, p);
            ivec3 code = ivec3(value.rgb * 255.0 + 0.5);
            vec3 rgb = lut[code.r].rgb + lut[256 + code.g].rgb + lut[512 + code.b].rgb;
            rgb = clamp(rgb, 0.0, 1.0);
            vec3 srgb = mix(12.92 * rgb, 1.055 * pow(rgb, vec3(1.0 / 2.4)) - 0.055,
                            greaterThan(rgb, vec3(0.0031308)));
            imageStore(pixels, p, vec4(srgb, value.a));
        }
    )";

    IccCompute::IccCompute(VkDevice device, Allocator& allocator)
        : m_device(device), m_allocator(allocator)
    {
    }

    IccCompute::~IccCompute()
    {
        vkDestroyPipeline(m_device, m_pipeline, nullptr);
        vkDestroyPipelineLayout(m_device, m_layout, nullptr);
        vkDestroyDescriptorSetLayout(m_device, m_set, nullptr);
    }

    void IccCompute::initialize()
    {
        Compiler compiler;
        Shader code = compiler.compile(shader, ShaderStage::Compute);
        if (!code)
            return;

        VkDescriptorSetLayoutBinding bindings[] =
        {
            { 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        };
        VkDescriptorSetLayoutCreateInfo set =
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = 2,
            .pBindings = bindings,
        };
        if (vkCreateDescriptorSetLayout(m_device, &set, nullptr, &m_set) != VK_SUCCESS)
            return;
        VkPipelineLayoutCreateInfo layout =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 1,
            .pSetLayouts = &m_set,
        };
        if (vkCreatePipelineLayout(m_device, &layout, nullptr, &m_layout) != VK_SUCCESS)
            return;

        VkShaderModule module = Compiler::createShaderModule(m_device, code);
        if (!module)
            return;
        VkComputePipelineCreateInfo pipeline =
        {
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                       .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main" },
            .layout = m_layout,
        };
        VkResult result = vkCreateComputePipelines(m_device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &m_pipeline);
        vkDestroyShaderModule(m_device, module, nullptr);
        if (result != VK_SUCCESS)
            m_pipeline = VK_NULL_HANDLE;
    }

    image::detail::IccMode IccCompute::prepare(IccBinding& binding, ConstMemory profile)
    {
        using image::detail::IccMode;
        image::detail::IccTable table;
        const auto mode = image::detail::buildIccTable(table, profile);
        if (mode != IccMode::Compute)
            return mode;
        std::call_once(m_once, [this] { initialize(); });
        if (!m_pipeline)
            return IccMode::Cpu;

        binding.table = m_allocator.createBuffer(sizeof(table), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            MemoryUsage::Upload, true);
        if (!binding.table || !binding.table.mapped)
            return IccMode::Cpu;
        std::memcpy(binding.table.mapped, &table, sizeof(table));
        m_allocator.flush(binding.table.allocation, 0, sizeof(table));

        VkDescriptorPoolSize sizes[] =
        {
            { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 },
            { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 },
        };
        VkDescriptorPoolCreateInfo pool =
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .maxSets = 1,
            .poolSizeCount = 2,
            .pPoolSizes = sizes,
        };
        if (vkCreateDescriptorPool(m_device, &pool, nullptr, &binding.pool) != VK_SUCCESS)
            return IccMode::Cpu;
        VkDescriptorSetAllocateInfo alloc =
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = binding.pool,
            .descriptorSetCount = 1,
            .pSetLayouts = &m_set,
        };
        return vkAllocateDescriptorSets(m_device, &alloc, &binding.set) == VK_SUCCESS ? IccMode::Compute : IccMode::Cpu;
    }

    void IccCompute::release(IccBinding& binding)
    {
        if (binding.pool)
            vkDestroyDescriptorPool(m_device, binding.pool, nullptr);
        if (binding.table)
            m_allocator.destroyBuffer(binding.table);
        binding = {};
    }

    void IccCompute::record(VkCommandBuffer cmd, const IccBinding& binding, VkImage image,
                            VkImageView storage, u32 width, u32 height) const
    {
        VkDescriptorImageInfo pixels = { VK_NULL_HANDLE, storage, VK_IMAGE_LAYOUT_GENERAL };
        VkDescriptorBufferInfo lut = { binding.table.buffer, 0, sizeof(image::detail::IccTable) };
        VkWriteDescriptorSet writes[] =
        {
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = binding.set,
              .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
              .pImageInfo = &pixels },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = binding.set,
              .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
              .pBufferInfo = &lut },
        };
        vkUpdateDescriptorSets(m_device, 2, writes, 0, nullptr);

        VkImageMemoryBarrier barrier =
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &barrier);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_layout, 0, 1, &binding.set, 0, nullptr);
        vkCmdDispatch(cmd, (width + 15) / 16, (height + 7) / 8, 1);

        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            0, 0, nullptr, 0, nullptr, 1, &barrier);
    }
}
