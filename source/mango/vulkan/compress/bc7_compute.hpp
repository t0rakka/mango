/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <functional>
#include <string>

#include <mango/core/configure.hpp>
#include <mango/vulkan/vulkan_api.hpp>
#include <mango/vulkan/allocator.hpp>
#include "../queue_submitter.hpp"

namespace mango::vulkan
{
    struct BlockBatch;

    using mango::u32;
    using mango::u64;
    using mango::u8;

    struct Bc7ComputeAvailability
    {
        bool supported = false;
        const char* reason = "not queried";
    };

    Bc7ComputeAvailability queryBc7Compute(VkPhysicalDevice physicalDevice);

    struct Bc7ComputeEncodeResult
    {
        bool success = false;
        std::string error;
    };

    class Bc7Compute
    {
    public:
        Bc7Compute() = default;
        ~Bc7Compute();

        Bc7Compute(const Bc7Compute&) = delete;
        Bc7Compute& operator=(const Bc7Compute&) = delete;

        bool create(VkPhysicalDevice physical, VkDevice device,
                    std::string& error);
        void destroy();
        bool ready() const { return m_pipeline != VK_NULL_HANDLE; }

        // src: sampleable RGBA8 image in SHADER_READ_ONLY_OPTIMAL.
        // high: bc7f all modes; otherwise mode 6 only.
        // uniform_metric: channels weigh alike (mode 6; bc7f always does).
        Bc7ComputeEncodeResult record(
            VkImageView src_view,
            u32 width, u32 height,
            bool high, bool uniform_metric,
            BlockBatch& batch, VkImageView mipView = VK_NULL_HANDLE, u32 levels = 1, u32 alignment = 1);

    private:
        VkPhysicalDevice m_physical = VK_NULL_HANDLE;
        VkDevice m_device = VK_NULL_HANDLE;

        VkShaderModule m_shader = VK_NULL_HANDLE;
        VkShaderModule m_shader_high = VK_NULL_HANDLE;
        VkDescriptorSetLayout m_set_layout = VK_NULL_HANDLE;
        VkPipelineLayout m_pipeline_layout = VK_NULL_HANDLE;
        VkPipeline m_pipeline = VK_NULL_HANDLE;
        VkPipeline m_pipeline_high = VK_NULL_HANDLE;
        VkDescriptorPool m_desc_pool = VK_NULL_HANDLE;
        VkSampler m_sampler = VK_NULL_HANDLE;

    };

} // namespace mango::vulkan
