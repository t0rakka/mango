/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <cmath>
#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <vector>

#define MANGO_IMPLEMENT_MAIN

#include <mango/core/core.hpp>
#include <mango/math/math.hpp>
#include <mango/vulkan/vulkan.hpp>
#include <mango/vulkan/allocator.hpp>
#include <mango/vulkan/font.hpp>
#include <mango/vulkan/render_target.hpp>
#include "../font_sample.hpp"

using namespace mango;
using namespace mango::math;
using namespace mango::vulkan;

namespace
{
    struct VulkanDemoArgs
    {
        bool info = false;
        bool validate = false;
        std::string bodyFontPath = "data/fonts/GreatVibes-Regular.ttf";
    };

    inline
    void configureVulkanDemoParser(const CommandLine& commands, VulkanDemoArgs& args)
    {
        commands.usage("[options]");

        commands.flag("--info", "enable verbose info output",
            [&]()
            {
                args.info = true;
            });

        commands.flag("--validate", "enable Khronos validation layer",
            [&]()
            {
                args.validate = true;
            });
    }

} // namespace

class FontWindow : public VulkanWindow
{
protected:
    std::unique_ptr<Allocator> m_allocator;
    std::unique_ptr<FontRenderer> m_renderer;
    std::unique_ptr<RenderTarget> m_renderTarget;
    std::unique_ptr<font_demo::Sample> sample;
    std::string m_bodyFontPath;

public:
    FontWindow(VulkanContext& context, int width, int height, u32 flags, const std::string& bodyFontPath)
        : VulkanWindow(context, width, height, flags)
        , m_bodyFontPath(bodyFontPath)
    {
    }

    void onDeviceReady() override
    {
        m_allocator = std::make_unique<Allocator>(instance(), physicalDevice(), device(), VK_API_VERSION_1_3);

        FontRenderer::CreateInfo fontInfo =
        {
            .physicalDevice = physicalDevice(),
            .device = device(),
            .queue = graphicsQueue(),
            .queueFamily = graphicsQueueFamilyIndex(),
            .allocator = m_allocator.get(),
        };

        m_renderer = std::make_unique<FontRenderer>(fontInfo);

        sample = std::make_unique<font_demo::Sample>(*m_renderer, m_bodyFontPath);

        recreateRenderTarget(swapchainExtent());
    }

    void onSwapchainResize(VkExtent2D extent) override
    {
        recreateRenderTarget(extent);
    }

    ~FontWindow()
    {
        if (device() != VK_NULL_HANDLE)
        {
            vkDeviceWaitIdle(device());
            m_renderTarget.reset();
            sample.reset();
            m_renderer.reset();
            m_allocator.reset();
        }
    }

    void recreateRenderTarget(VkExtent2D extent)
    {
        if (!m_allocator || extent.width == 0 || extent.height == 0)
        {
            return;
        }

        m_renderTarget = std::make_unique<RenderTarget>(RenderTarget::CreateInfo
        {
            .device = device(),
            .allocator = m_allocator.get(),
            .queue = graphicsQueue(),
            .queueFamily = graphicsQueueFamilyIndex(),
            .format = RenderTargetFormat::UNORM8,
            .extent = extent,
        });

        if (m_renderer)
        {
            m_renderer->resize(extent);
            m_renderer->bindTarget(m_renderTarget->view());
        }
    }

    void recordCommandBuffer(VkCommandBuffer cmd, u32 imageIndex, u32 frameIndex, VkExtent2D extent)
    {
        vkResetCommandBuffer(cmd, 0);

        VkCommandBufferBeginInfo beginInfo =
        {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };

        vkBeginCommandBuffer(cmd, &beginInfo);

        const u64 queue_begin = Time::us();

        sample->buildText();

        sample->m_queueTimeMs = float(Time::us() - queue_begin) / 1000.0f;

        m_renderTarget->clear(cmd, float32x4(0.1f, 0.14f, 0.23f, 1.0f));

        const u64 encode_begin = Time::us();
        m_renderer->encode(cmd,
        {
            .imageView = m_renderTarget->view(),
            .extent = extent,
            .frameIndex = frameIndex,
        });
        sample->m_encodeTimeMs = float(Time::us() - encode_begin) / 1000.0f;

        m_renderTarget->resolve(cmd, swapchain(), imageIndex);

        vkEndCommandBuffer(cmd);
    }

    void render()
    {
        auto frame = beginDraw();
        if (!frame || !m_renderTarget || !(*m_renderTarget))
        {
            return;
        }

        const VkExtent2D extent = swapchainExtent();
        const u32 frameIndex = swapchain().frameIndex();
        VkCommandBuffer cmd = commandBuffer(frame.imageIndex());
        recordCommandBuffer(cmd, frame.imageIndex(), frameIndex, extent);
        frame.submitAndPresent(graphicsQueue(), cmd);
    }

    void onFrame(const FrameInfo& info) override
    {
        sample->update(info.time, info.dt, getContentScale());
        render();
    }

    void onKeyPress(Keycode code, u32 mask) override
    {
        MANGO_UNREFERENCED(mask);

        if (code == KEYCODE_ESC)
        {
            requestQuit();
        }
        else if (code == KEYCODE_F)
        {
            toggleFullscreen();
        }
        else if (code == KEYCODE_S)
        {
            if (sample)
                sample->cycleUiScale();
        }
    }
};

int mangoMain(const mango::CommandLine& commands)
{
    VulkanDemoArgs args;
    configureVulkanDemoParser(commands, args);

    commands.usage("[options] [font.ttf]");
    commands.positional([&](std::string_view token)
    {
        args.bodyFontPath = token;
    });

    if (!commands.parse())
    {
        return 1;
    }

    if (args.info)
    {
        printEnable(Print::Info, true);
    }

    std::vector<const char*> enabledLayers;

    if (args.validate)
    {
        enabledLayers.push_back("VK_LAYER_KHRONOS_validation");
    }

    std::vector<const char*> enabledExtensions = vulkan::requiredSurfaceExtensions();

    InstanceExtensionProperties instanceExtensionProperties;
    if (instanceExtensionProperties.contains(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME))
    {
        enabledExtensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
    }

    VkApplicationInfo applicationInfo =
    {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "font",
        .applicationVersion = 1,
        .pEngineName = "mango",
        .engineVersion = 1,
        .apiVersion = VK_MAKE_VERSION(1, 3, 0),
    };

    Instance instance(applicationInfo, enabledLayers, enabledExtensions);

    VulkanContext ctx(instance);
    FontWindow window(ctx, 1280, 720, 0, args.bodyFontPath);
    window.setTitle("Scanline Sweeper Font (Vulkan)");

    EventLoopConfig config;
    config.mode = FrameMode::Continuous;
    config.waitForFrame = true;

    EventLoop loop;
    loop.attach(window, config);
    loop.run();

    return 0;
}
