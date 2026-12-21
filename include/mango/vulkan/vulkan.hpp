/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <vulkan/vulkan.h>

#include <string_view>
#include <unordered_set>
#include <vector>

#include <mango/core/configure.hpp>
#include <mango/window/window.hpp>
#include <mango/window/event_loop.hpp>
#include <mango/vulkan/allocator.hpp>
#include <mango/vulkan/colorspace.hpp>
#include <mango/vulkan/swapchain.hpp>
#include <mango/vulkan/compiler.hpp>
#include <mango/vulkan/context.hpp>

namespace mango::vulkan
{

    template <typename T>
    class VulkanHandle : public NonCopyable
    {
    protected:
        T m_handle = VK_NULL_HANDLE;

    public:
        operator T () const
        {
            return m_handle;
        }
    };

    class ExtensionProperties : protected NonCopyable
    {
    public:
        bool contains(std::string_view name) const;
        bool contains(const char* name) const;
        void print() const;

        size_t size() const
        {
            return m_properties.size();
        }

        bool empty() const
        {
            return m_properties.empty();
        }

        auto begin()
        {
            return m_properties.begin();
        }

        auto end()
        {
            return m_properties.end();
        }

        auto begin() const
        {
            return m_properties.begin();
        }

        auto end() const
        {
            return m_properties.end();
        }

    protected:
        ExtensionProperties(const std::vector<VkExtensionProperties>& properties);
        ~ExtensionProperties() = default;

        std::vector<VkExtensionProperties> m_properties;
        std::unordered_set<std::string_view> m_names;
    };

    class InstanceExtensionProperties : public ExtensionProperties
    {
    public:
        InstanceExtensionProperties(const char* layerName = nullptr);
        ~InstanceExtensionProperties() = default;
    };

    class DeviceExtensionProperties : public ExtensionProperties
    {
    public:
        DeviceExtensionProperties(VkPhysicalDevice physicalDevice);
        ~DeviceExtensionProperties() = default;
    };

    class Instance : public VulkanHandle<VkInstance>
    {
        VkDebugUtilsMessengerEXT m_debugMessenger = VK_NULL_HANDLE;

        void createDebugMessenger();

    public:
        Instance(const VkApplicationInfo& applicationInfo,
                 std::vector<const char*> layers,
                 std::vector<const char*> extensions);
        ~Instance();

    };

    class Device : public VulkanHandle<VkDevice>
    {
    public:
        Device(VkPhysicalDevice physicalDevice, const VkDeviceCreateInfo& deviceCreateInfo);
        ~Device();
    };

    class CommandPool : public VulkanHandle<VkCommandPool>
    {
    protected:
        VkDevice m_device = VK_NULL_HANDLE;

    public:
        CommandPool(VkDevice device, uint32_t graphicsQueueFamilyIndex);
        ~CommandPool();
    };

    // -------------------------------------------------------------------
    // VulkanDeviceConfig
    // -------------------------------------------------------------------

    // Declares the client's color workflow, not just a pixel format preference.
    //
    // SDR (default): display-referred output. Shaders write non-linear values
    // directly (e.g. outColor = vec4(1, 0, 0, 1)). Mango picks a classic SDR swapchain;
    // do not append colorspace GLSL or call encodeOutput().
    //
    // HDR: scene-linear workflow (PBR, raytracing, HDR image viewing). Render
    // in linear; append getOutputTransformGLSL() and finish with encodeOutput() in
    // the resolve pass. Mango requests an HDR swapchain when available; otherwise
    // falls back to SDR and the generated shader tonemaps linear input to SDR output.
    // On a display transition the format can change at the same extent. Check
    // surfaceFormat() in onSwapchainResize() for custom swapchain pipelines.
    // RenderTarget::resolve handles this automatically.
    enum class SurfaceFormatIntent
    {
        SDR,  // display-referred SDR; direct shader output, no output transform
        HDR,  // scene-linear workflow; requires getOutputTransformGLSL() + encodeOutput()
    };

    struct SurfaceFormatSelection
    {
        VkSurfaceFormatKHR format {};
        SurfaceFormatIntent requested = SurfaceFormatIntent::SDR;
        bool matchedIntent = false;
        bool isHdr = false;
    };

    struct VulkanDeviceConfig
    {
        // VK_NULL_HANDLE selects via selectPhysicalDevice().
        VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;

        // Swapchain surface formats in preference order (first supported match wins).
        // When empty, selectSurfaceFormat() uses surfaceFormatIntent and the built-in tier list.
        std::vector<VkSurfaceFormatKHR> preferredFormats;
        SurfaceFormatIntent surfaceFormatIntent = SurfaceFormatIntent::SDR;

        // Optional pNext for VkDeviceCreateInfo (feature structs, etc.).
        // When null, VulkanWindow enables Vulkan 1.3 dynamic rendering by default.
        const void* deviceCreateInfoPNext = nullptr;

        // Appended to requiredDeviceExtensions().
        std::vector<const char*> deviceExtensions;
    };

    // -------------------------------------------------------------------
    // VulkanWindow
    // -------------------------------------------------------------------

    class VulkanWindow : public Window
    {
    protected:
        VulkanContext& m_context;
        VkSurfaceKHR m_surface = VK_NULL_HANDLE;

        VkSurfaceFormatKHR m_surfaceFormat {};
        VkExtent2D m_swapchainExtent { 0, 0 };
        u32 m_swapchainGeneration = 0;

        std::unique_ptr<Swapchain> m_swapchain;
        VkCommandPool m_commandPool = VK_NULL_HANDLE;
        std::vector<VkCommandBuffer> m_commandBuffers;

        bool m_on_device_ready_called = false;

        void createSwapchainAndPool(const VulkanDeviceConfig* config);
        void destroyWindowResources();
        void allocateCommandBuffers();
        void ensureCommandBuffers();
        void presentInitialFrame();

    public:
        VulkanWindow(VulkanContext& context, int width, int height, u32 flags = 0,
                     const VulkanDeviceConfig* config = nullptr);
        ~VulkanWindow();

        operator VkInstance () const
        {
            return m_context.instance();
        }

        VulkanContext& context() { return m_context; }
        const VulkanContext& context() const { return m_context; }

        bool isDeviceReady() const
        {
            return m_context.isDeviceReady();
        }

        bool getPresentationSupport(VkPhysicalDevice physicalDevice, u32 queueFamilyIndex);

        VkInstance instance() const { return m_context.instance(); }
        VkSurfaceKHR surface() const { return m_surface; }
        VkPhysicalDevice physicalDevice() const { return m_context.physicalDevice(); }
        VkDevice device() const { return m_context.device(); }
        VkQueue graphicsQueue() const { return m_context.graphicsQueue(); }
        u32 graphicsQueueFamilyIndex() const { return m_context.graphicsQueueFamilyIndex(); }
        VkSurfaceFormatKHR surfaceFormat() const { return m_surfaceFormat; }
        VkExtent2D swapchainExtent() const { return m_swapchainExtent; }

        Swapchain& swapchain();
        const Swapchain& swapchain() const;

        VkCommandPool commandPool() const { return m_commandPool; }
        VkCommandBuffer commandBuffer(u32 imageIndex) const;

        u32 findMemoryType(u32 typeFilter, VkMemoryPropertyFlags properties) const
        {
            return m_context.findMemoryType(typeFilter, properties);
        }

        Swapchain::Frame beginDraw();

        void onEventLoopStarting() override;

        virtual void onDeviceReady();

        virtual void onSwapchainResize(VkExtent2D extent);

        void onResize(int width, int height) override;
    };

    VkPhysicalDevice selectPhysicalDevice(VkInstance instance);

    // Surface extensions required before any window/surface exists. The no-argument
    // form uses the process-global active window system (Window::getWindowSystem(),
    // resolving it if needed) so the instance and the window agree by construction.
    // The explicit overload is for callers that pin the system themselves.
    std::vector<const char*> requiredSurfaceExtensions();
    std::vector<const char*> requiredSurfaceExtensions(WindowSystem ws);
    std::vector<const char*> requiredDeviceExtensions();

    std::vector<VkLayerProperties>       getInstanceLayerProperties();
    std::vector<VkExtensionProperties>   getInstanceExtensionProperties(const char* layerName = nullptr);
    std::vector<VkPhysicalDevice>        getPhysicalDevices(VkInstance instance);
    std::vector<VkQueueFamilyProperties> getPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice physicalDevice);
    std::vector<VkExtensionProperties>   getDeviceExtensionProperties(VkPhysicalDevice physicalDevice);
    std::vector<VkSurfaceFormatKHR>      getSurfaceFormats(VkPhysicalDevice physicalDevice, VkSurfaceKHR surface);

    // Recommended (format, colorSpace) pairs in preference order for HDR and SDR tiers.
    std::vector<VkSurfaceFormatKHR> getRecommendedSurfaceFormats(SurfaceFormatIntent intent);
    void applyRecommendedSurfaceFormats(VulkanDeviceConfig& config, SurfaceFormatIntent intent);

    SurfaceFormatSelection selectSurfaceFormat(const std::vector<VkSurfaceFormatKHR>& available,
                                               SurfaceFormatIntent intent);
    // Resolve the original app preferences against the current window display.
    VkSurfaceFormatKHR selectWindowFormat(const std::vector<VkSurfaceFormatKHR>& available,
                                          SurfaceFormatIntent intent,
                                          const std::vector<VkSurfaceFormatKHR>& preferred,
                                          DisplayRange display);
    SurfaceFormatSelection selectSurfaceFormat(const std::vector<VkSurfaceFormatKHR>& available,
                                               bool hdr);
    SurfaceFormatSelection selectSurfaceFormat(VkPhysicalDevice physicalDevice,
                                               VkSurfaceKHR surface,
                                               SurfaceFormatIntent intent);

    void logSurfaceFormats(VkPhysicalDevice physicalDevice, VkSurfaceKHR surface,
                           const SurfaceFormatSelection* selected = nullptr);

    // Log formats for a live window using its bound swapchain format.
    void logSurfaceFormats(const VulkanWindow& window, SurfaceFormatIntent requested);

    std::string_view getString(VkPhysicalDeviceType deviceType);
    std::string_view getString(VkFormat format);
    std::string_view getString(VkColorSpaceKHR colorSpace);

} // namespace mango::vulkan

#include <mango/vulkan/render_target.hpp>
#include <mango/vulkan/framebuffer.hpp>
#include <mango/vulkan/font.hpp>
#include <mango/vulkan/staging_arena.hpp>
#include <mango/vulkan/texture_decoder.hpp>
#include <mango/vulkan/texture_compressor.hpp>
