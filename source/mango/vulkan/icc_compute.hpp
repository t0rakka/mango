/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include "../image/icc.hpp"
#include <mutex>
#include <mango/vulkan/allocator.hpp>

namespace mango::vulkan::detail
{
    struct IccBinding
    {
        BufferAllocation table;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
    };

    class IccCompute : private NonCopyable
    {
        VkDevice m_device;
        Allocator& m_allocator;
        VkDescriptorSetLayout m_set = VK_NULL_HANDLE;
        VkPipelineLayout m_layout = VK_NULL_HANDLE;
        VkPipeline m_pipeline = VK_NULL_HANDLE;
        std::once_flag m_once;

        void initialize();

    public:
        IccCompute(VkDevice device, Allocator& allocator);
        ~IccCompute();

        image::detail::IccMode prepare(IccBinding& binding, ConstMemory profile);
        void release(IccBinding& binding);
        // Base level enters and leaves in SHADER_READ_ONLY_OPTIMAL.
        void record(VkCommandBuffer cmd, const IccBinding& binding, VkImage image,
                    VkImageView storage, u32 width, u32 height) const;
    };
}
