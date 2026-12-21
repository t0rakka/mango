/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/vulkan/vulkan.hpp>
#include <cstdio>

using namespace mango;
using namespace mango::vulkan;

int main()
{
    constexpr VkSurfaceFormatKHR sdr {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    constexpr VkSurfaceFormatKHR edr {VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT};
    constexpr VkSurfaceFormatKHR pq {VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT};
    const std::vector<VkSurfaceFormatKHR> formats {sdr, pq, edr};
    const std::vector<VkSurfaceFormatKHR> preferences {edr, pq, sdr};
    const auto hdr = SurfaceFormatIntent::HDR;
    if (selectWindowFormat(formats, hdr, preferences, DisplayRange::SDR).format != sdr.format ||
        selectWindowFormat(formats, hdr, preferences, DisplayRange::HDR).format != edr.format ||
        selectWindowFormat(formats, hdr, preferences, DisplayRange::Unknown).format != edr.format ||
        selectWindowFormat({sdr}, hdr, preferences, DisplayRange::HDR).format != sdr.format ||
        selectWindowFormat({pq}, hdr, preferences, DisplayRange::SDR).format != pq.format ||
        selectWindowFormat(formats, SurfaceFormatIntent::SDR, {sdr}, DisplayRange::HDR).format != sdr.format)
    {
        std::fprintf(stderr, "Window format selection failed.\n");
        return 1;
    }

    // Exercise both the public standalone and dynamic resolve entry points
    // without requiring a Vulkan device or a particular monitor.
    Compiler compiler;
    for (auto format : formats)
    {
        auto options = defaultOutputOptions(format);
        for (auto mode : {TonemapMode::None, TonemapMode::Photographic, TonemapMode::Reinhard,
                          TonemapMode::Agx, TonemapMode::Aces})
        {
            options.tonemap = mode;
            std::string source = "#version 450\nlayout(location=0) out vec4 outputColor;\n";
            source += getOutputTransformGLSL(format, options);
            source += "void main() { outputColor = encodeOutput(vec4(1)) + encodeOutput(vec4(4), 2.0); }";
            Shader shader = compiler.compile(source, ShaderStage::Fragment);
            if (!shader)
            {
                std::fprintf(stderr, "%s\n", shader.log.c_str());
                return 1;
            }
        }
    }
    return 0;
}
