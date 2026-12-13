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

    struct EacComputeAvailability
    {
        bool supported = false;
        const char* reason = "not queried";
    };

    EacComputeAvailability queryEacCompute(VkPhysicalDevice physicalDevice);

    struct EacComputeEncodeResult
    {
        bool success = false;
        std::string error;
    };

    class EacCompute
    {
    public:
        EacCompute() = default;
        ~EacCompute();

        EacCompute(const EacCompute&) = delete;
        EacCompute& operator=(const EacCompute&) = delete;

        bool create(VkPhysicalDevice physical, VkDevice device,
                    std::string& error);
        void destroy();
        bool ready() const { return m_pipeline != VK_NULL_HANDLE; }

        // channel: 0 = R, 1 = G; signed_mode: 0 = UNORM, 1 = SNORM
        EacComputeEncodeResult record(
            VkImageView src_view,
            u32 width, u32 height, u32 channel, u32 signed_mode,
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
