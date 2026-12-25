/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <mutex>
#include <string>
#include <mango/core/configure.hpp>
#include <mango/vulkan/vulkan_api.hpp>

namespace mango::vulkan::detail
{
    struct BlockPlan
    {
        u32 compression = 0;
        VkFormat source = VK_FORMAT_UNDEFINED;
        VkFormat output = VK_FORMAT_UNDEFINED;
        size_t bytes = 0;

        bool native() const { return source == output; }
    };

    class BlockCompute : private NonCopyable
    {
        VkDevice m_device;
        VkDescriptorSetLayout m_set = VK_NULL_HANDLE;
        VkPipelineLayout m_layout = VK_NULL_HANDLE;
        std::mutex m_mutex;
        VkPipeline m_pipelines[4][2] = {}; // codec family, RGBA8 or RGBA16F

    public:
        explicit BlockCompute(VkDevice device);
        ~BlockCompute();

        VkPipeline prepare(const BlockPlan& plan, std::string& error);
        bool record(VkCommandBuffer cmd, VkPipeline pipeline, const BlockPlan& plan,
                    VkBuffer buffer, VkImage image, VkImageView view, u32 width, u32 height,
                    VkDescriptorPool& pool);
    };
}
