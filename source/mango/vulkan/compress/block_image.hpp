/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <functional>
#include <vector>
#include <mango/vulkan/allocator.hpp>

namespace mango::vulkan
{

    // A dispatch binds its own descriptor set and a disjoint slice of the
    // output buffer. Resources stay live until the whole chain has retired.
    struct BlockBatch
    {
        VkDevice device;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkDescriptorBufferInfo output {};
        std::vector<std::function<void()>> cleanup;
        std::vector<std::function<void()>> diagnostics;

        VkDescriptorSet allocate(VkDescriptorPool pool, VkDescriptorSetLayout layout)
        {
            VkDescriptorSetAllocateInfo info {
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                .descriptorPool = pool, .descriptorSetCount = 1, .pSetLayouts = &layout,
            };
            VkDescriptorSet set = VK_NULL_HANDLE;
            if (vkAllocateDescriptorSets(device, &info, &set) != VK_SUCCESS)
                return VK_NULL_HANDLE;
            cleanup.emplace_back([this, pool, set] { vkFreeDescriptorSets(device, pool, 1, &set); });
            return set;
        }

        ~BlockBatch()
        {
            for (auto it = cleanup.rbegin(); it != cleanup.rend(); ++it)
                (*it)();
        }
    };

    // vkCreateImage of a block format this device cannot sample is not a clean
    // VK_ERROR_FORMAT_NOT_SUPPORTED on every driver. Skip the image and keep
    // the storage-buffer encode.
    inline bool sampledBlockImageSupported(VkPhysicalDevice physical, VkFormat format)
    {
        VkFormatProperties props {};
        vkGetPhysicalDeviceFormatProperties(physical, format, &props);
        const VkFormatFeatureFlags need =
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
            VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        return (props.optimalTilingFeatures & need) == need;
    }

} // namespace mango::vulkan
