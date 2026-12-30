/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#define MANGO_IMPLEMENT_MAIN
#include <mango/mango.hpp>
#include "../wobble.hpp"
#include <mango/vulkan/framebuffer.hpp>

#include <vector>

using namespace mango;
using namespace mango::image;
using namespace mango::math;
using namespace mango::vulkan;
using namespace wobble;

namespace
{
    struct VulkanDemoArgs
    {
        bool info = false;
        bool validate = false;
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

    void printBanner()
    {
        constexpr auto border = "+----------------------------------------------------------+";
        printLine(border);
        printLine("|{:^58}|", "W O B B L E");
        printLine("|{:^58}|", "VulkanFramebuffer CPU rendering example");
        printLine("|{:^58}|", fmt::format("{} x {}  /  Float RGBA  /  Vulkan presentation", width, height));
        printLine(border);
        printLine("|{:^58}|", fmt::format("[1] {}   [2] {}   [3] {}", scenes[0].name, scenes[1].name, scenes[2].name));
        printLine(border);
        printLine("|  Left / Right   Change scene          A     Auto cycle   |");
        printLine("|  Space          Pause / resume        F     Fullscreen   |");
        printLine("|                                       Esc   Quit         |");
        printLine(border);
    }
}

class WobbleWindow : public VulkanFramebuffer
{
    Renderer m_renderer;
    int m_scene = 0;
    bool m_auto = true;
    bool m_paused = false;
    double m_time = 0;
    double m_elapsed = 0;
    int m_frames = 0;

public:
    explicit WobbleWindow(VulkanContext& context)
        : VulkanFramebuffer(context, width, height, RGBA_FLOAT)
    {
        setExposure(1);
        setWindowSize(width * 2, height * 2);
    }

    void onKeyPress(Keycode key, u32) override
    {
        switch (key)
        {
            case KEYCODE_ESC: requestQuit(); return;
            case KEYCODE_F: toggleFullscreen(); return;
            case KEYCODE_SPACE: m_paused = !m_paused; return;
            case KEYCODE_A:
                m_auto = !m_auto;
                if (m_auto)
                    m_time = 0;
                return;
            case KEYCODE_1: m_scene = 0; break;
            case KEYCODE_2: m_scene = 1; break;
            case KEYCODE_3: m_scene = 2; break;
            case KEYCODE_LEFT: m_scene = (m_scene + 2) % 3; break;
            case KEYCODE_RIGHT: m_scene = (m_scene + 1) % 3; break;
            default: return;
        }
        m_auto = false;
        m_time = 0;
    }

    void onFrame(const FrameInfo& info) override
    {
        constexpr double duration = 16;
        if (!m_paused)
            m_time += info.dt;
        if (m_auto && m_time >= duration)
        {
            m_scene = (m_scene + 1) % 3;
            m_time = 0;
        }
        ++m_frames;
        m_elapsed += info.dt;
        if (m_elapsed > 0.25)
        {
            setTitle(fmt::format("Wobble  |  {}  |  {}  |  {:.0f} fps  |  1-3 select   A auto   Space pause   F fullscreen",
                scenes[m_scene].name, m_paused ? "Paused" : m_auto ? "Auto" : "Manual", m_frames / m_elapsed));
            m_frames = 0;
            m_elapsed = 0;
        }

        float fade = m_auto && !m_paused ? saturate(float(std::min(m_time, duration - m_time)) * 2) : 1;
        Surface s = lock();
        m_renderer.render(s, m_scene, float(m_time), fade);
        unlock();
        present(VulkanFramebuffer::FILTER_NEAREST);
    }
};

int mangoMain(const mango::CommandLine& commands)
{
    VulkanDemoArgs args;
    configureVulkanDemoParser(commands, args);

    if (!commands.parse())
    {
        return 1;
    }

    printBanner();

    if (args.info)
    {
        printEnable(Print::Info, true);
    }

    std::vector<const char*> enabledLayers;

    if (args.validate)
    {
        enabledLayers.push_back("VK_LAYER_KHRONOS_validation");
    }

    std::vector<const char*> enabledExtensions = requiredSurfaceExtensions();

    InstanceExtensionProperties instanceExtensionProperties;
    if (instanceExtensionProperties.contains(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME))
    {
        enabledExtensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
    }

    VkApplicationInfo applicationInfo =
    {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "wobble",
        .applicationVersion = 1,
        .pEngineName = "mango",
        .engineVersion = 1,
        .apiVersion = VK_MAKE_VERSION(1, 3, 0),
    };

    Instance instance(applicationInfo, enabledLayers, enabledExtensions);
    VulkanContext ctx(instance);
    WobbleWindow window(ctx);

    EventLoopConfig config;
    config.mode = FrameMode::Continuous;
    config.trackDisplayRefreshRate = true;
    config.waitForFrame = true;

    EventLoop loop;
    loop.attach(window, config);
    loop.run();

    return 0;
}
