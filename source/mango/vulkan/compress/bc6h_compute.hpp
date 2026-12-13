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

    struct Bc6hComputeAvailability
    {
        bool supported = false;
        const char* reason = "not queried";
    };

    Bc6hComputeAvailability queryBc6hCompute(VkPhysicalDevice physicalDevice);

    struct Bc6hComputeEncodeResult
    {
        bool success = false;
        std::string error;
    };

    class Bc6hCompute
    {
    public:
        Bc6hCompute() = default;
        ~Bc6hCompute();

        Bc6hCompute(const Bc6hCompute&) = delete;
        Bc6hCompute& operator=(const Bc6hCompute&) = delete;

        bool create(VkPhysicalDevice physical, VkDevice device,
                    std::string& error);
        void destroy();
        bool ready() const { return m_pipeline != VK_NULL_HANDLE; }

        // src: sampleable float RGB image in SHADER_READ_ONLY_OPTIMAL.
        Bc6hComputeEncodeResult record(
            VkImageView src_view,
            u32 width, u32 height,
            bool uniform_metric,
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
