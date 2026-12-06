/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <mango/vulkan/vulkan_api.hpp>

namespace mango::vulkan
{

    // vkCreateImage of a block format this device cannot sample is not a clean
    // VK_ERROR_FORMAT_NOT_SUPPORTED on every driver. Skip the image and keep
    // the storage-buffer encode.
    inline bool sampledBlockImageSupported(VkPhysicalDevice physical, VkFormat format)
    {
        VkFormatProperties props {};
        vkGetPhysicalDeviceFormatProperties(physical, format, &props);
        const VkFormatFeatureFlags need =
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
            VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        return (props.optimalTilingFeatures & need) == need;
    }

} // namespace mango::vulkan
