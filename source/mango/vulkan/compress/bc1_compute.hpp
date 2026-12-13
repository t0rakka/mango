/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <functional>
#include <string>

#include <mango/core/configure.hpp>
#include <mango/image/image.hpp>
#include <mango/vulkan/vulkan_api.hpp>
#include <mango/vulkan/allocator.hpp>
#include "../queue_submitter.hpp"

namespace mango::vulkan
{
    struct BlockBatch;

    using mango::u32;
    using mango::u64;
    using mango::u8;

    struct Bc1ComputeAvailability
    {
        bool supported = false;
        const char* reason = "not queried";
    };

    Bc1ComputeAvailability queryBc1Compute(VkPhysicalDevice physicalDevice);

    struct Bc1ComputeEncodeResult
    {
        bool success = false;
        std::string error;
    };

    // Owns Vulkan compute pipeline; create once per device, reuse.
    class Bc1Compute
    {
    public:
        Bc1Compute() = default;
        ~Bc1Compute();

        Bc1Compute(const Bc1Compute&) = delete;
        Bc1Compute& operator=(const Bc1Compute&) = delete;

        bool create(VkPhysicalDevice physical, VkDevice device,
                    std::string& error);
        void destroy();
        bool ready() const { return m_pipeline != VK_NULL_HANDLE; }

        // src must be SHADER_READ_ONLY_OPTIMAL, sampled RGBA8 view.
        Bc1ComputeEncodeResult record(
            VkImageView src_view,
            u32 width, u32 height,
            bool punch_alpha, int effort,
            BlockBatch& batch);

    private:
        VkPhysicalDevice m_physical = VK_NULL_HANDLE;
        VkDevice m_device = VK_NULL_HANDLE;

        VkShaderModule m_shader = VK_NULL_HANDLE;
        VkDescriptorSetLayout m_set_layout = VK_NULL_HANDLE;
        VkPipelineLayout m_pipeline_layout = VK_NULL_HANDLE;
        VkPipeline m_pipeline = VK_NULL_HANDLE;
        VkDescriptorPool m_desc_pool = VK_NULL_HANDLE;
        VkSampler m_sampler = VK_NULL_HANDLE;

    };

} // namespace mango::vulkan
