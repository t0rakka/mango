/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <webgpu/webgpu_cpp.h>
#include <mango/window/pointer.hpp>

namespace mango::webgpu
{
    // One browser canvas. The asynchronous requests and animation loop retain
    // the window until initialization fails, recovery is declined or quit is requested.
    class WebGPUWindow : public PointerInput
    {
    public:
        virtual ~WebGPUWindow() = default;
        static void run(std::shared_ptr<WebGPUWindow> window, std::string selector = "#canvas");
        void requestQuit() { m_running = false; }

        // Like Window, affect only the client area and leave input uncaptured.
        void setCursorVisible(bool visible);
        bool isCursorVisible() const { return m_cursorVisible && !isPointerLocked(); }
        bool supportsPointerLock() const override;
        float getContentScale() const { return m_contentScale; }
        void toggleFullscreen();

    protected:
        const wgpu::Device& device() const { return m_device; }
        const wgpu::Queue& queue() const { return m_queue; }
        wgpu::TextureFormat format() const { return m_config.format; }
        uint32_t width() const { return m_config.width; }
        uint32_t height() const { return m_config.height; }

        // Opt in before device creation. The browser and display must both support HDR.
        virtual bool preferHDR() const { return false; }
        bool isHDR() const { return format() == wgpu::TextureFormat::RGBA16Float; }

        virtual void onDeviceReady() = 0;
        // Called between frames. Release device-owned resources and return true
        // to request a fresh adapter. onDeviceReady() will run again on success.
        virtual bool onDeviceLost(std::string_view) { return false; }
        virtual void onResize(uint32_t, uint32_t) {}
        virtual void onDraw(const wgpu::TextureView& target, double seconds) = 0;
        // Return true to suppress the browser default for this physical key.
        virtual bool onKey(std::string_view /* code */, bool /* pressed */, bool /* repeat */) { return false; }
        // Canvas backing pixels and the DOM buttons mask. Leaving the canvas releases all buttons.
        virtual void onMouse(double /* x */, double /* y */, unsigned /* buttons */) {}
        virtual void onError(std::string_view message);

    private:
        std::string m_selector;
        wgpu::Instance m_instance;
        wgpu::Surface m_surface;
        wgpu::Device m_device;
        wgpu::Queue m_queue;
        wgpu::SurfaceConfiguration m_config;
        uint32_t m_limit = 0;
        double m_start = -1;
        bool m_running = false;
        bool m_lost = false;
        std::string m_lossMessage;
        bool m_cursorVisible = true;
        float m_contentScale = 1.0f;

        bool captureMouse(bool enable) override;
        void beginPointerLock() override;
        void endPointerLock() override;
        void applyCursor(bool visible);

        void setInputCallbacks(bool enable);
        void fail(std::string_view message);
        bool draw(double now);
        static void requestAdapter(std::shared_ptr<WebGPUWindow> window);
        static void requestDevice(std::shared_ptr<WebGPUWindow> window, wgpu::Adapter adapter);
        static bool frame(double now, void* data);
    };

    wgpu::ShaderModule createShader(const wgpu::Device& device, std::string_view wgsl);
    wgpu::Buffer createBuffer(const wgpu::Device& device, wgpu::BufferUsage usage,
                              size_t size, const void* initialData = nullptr);

} // namespace mango::webgpu
