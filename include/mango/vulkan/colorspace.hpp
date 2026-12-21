/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <string>
#include <vulkan/vulkan.h>

namespace mango::vulkan
{

    enum class InputColorSpace
    {
        BT709_LINEAR,
        BT709_NONLINEAR,
    };

    enum class TonemapMode
    {
        None,
        Reinhard,
        Aces,
        Agx,
        Photographic, // neutral shoulder, scaled to available display headroom
    };

    struct OutputTransformOptions
    {
        InputColorSpace input = InputColorSpace::BT709_LINEAR;
        float sdrWhiteNits = 203.0f;
        float peakNits = 10000.0f;

        // Reinhard, Aces and Agx apply on SDR. Photographic also adapts to
        // known HDR headroom in the Float16 RenderTarget resolve.
        TonemapMode tonemap = TonemapMode::None;
        float exposure = 1.0f;
    };

    bool isSRGB(VkFormat format);
    bool isLinear(VkColorSpaceKHR colorSpace);
    bool isHDR(VkSurfaceFormatKHR surfaceFormat);
    bool isSDR(VkSurfaceFormatKHR surfaceFormat);

    // Scene-linear HDR workflow defaults: Reinhard tonemap preference (used only
    // when the swapchain is SDR) and surface-appropriate nits.
    OutputTransformOptions defaultOutputOptions(VkSurfaceFormatKHR surfaceFormat,
                                                float exposure = 1.0f);

    // Display-referred sRGB input (vertex colors, 8-bit textures): no tonemap or grading.
    OutputTransformOptions defaultDisplayOutputOptions(VkSurfaceFormatKHR surfaceFormat);

    // Returns GLSL helpers plus encodeOutput(vec4) for the given swapchain surface format.
    // Constants such as exposure and nits are baked into the generated source.
    // encodeOutput(color) uses 1x for SDR and native range for HDR.
    // encodeOutput(color, headroom) accepts a dynamic white-relative limit
    // for Photographic. Zero leaves highlights uncompressed.
    std::string getOutputTransformGLSL(VkSurfaceFormatKHR surfaceFormat);
    std::string getOutputTransformGLSL(VkSurfaceFormatKHR surfaceFormat, const OutputTransformOptions& options);

    std::string getDisplayOutputTransformGLSL(VkSurfaceFormatKHR surfaceFormat);

} // namespace mango::vulkan
