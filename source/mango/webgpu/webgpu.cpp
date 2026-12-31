/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>
#include <mango/webgpu/webgpu.hpp>

namespace mango::webgpu
{
    void WebGPUWindow::onError(std::string_view message)
    {
        std::fprintf(stderr, "WebGPU: %.*s\n", int(message.size()), message.data());
    }

    void WebGPUWindow::applyCursor(bool visible)
    {
        EM_ASM({
            const canvas = document.querySelector(UTF8ToString($0));
            if (!canvas) return;
            if (!$1) {
                canvas.mangoPreviousCursor = canvas.style.cursor;
                canvas.style.cursor = 'none';
            } else if (canvas.mangoPreviousCursor !== undefined) {
                canvas.style.cursor = canvas.mangoPreviousCursor;
                delete canvas.mangoPreviousCursor;
            }
        }, m_selector.c_str(), visible);
    }

    void WebGPUWindow::setCursorVisible(bool visible)
    {
        if (m_cursorVisible == visible)
            return;
        m_cursorVisible = visible;
        if (m_device && m_running)
            applyCursor(visible);
    }

    // Each canvas owns its listeners. A cancelled request can still succeed
    // asynchronously, so keep its cleanup alive without retaining a C++ window.
    EM_JS_DEPS(mango_pointer_deps, "$getWasmTableEntry");
    EM_JS(void, mango_pointer_setup, (const char* selector, void* handle, uintptr_t notify), {
        const canvas = document.querySelector(UTF8ToString(selector));
        const events = new AbortController();
        const options = {signal: events.signal};
        const send = code => {
            if (!events.signal.aborted) getWasmTableEntry(notify)(handle, code);
        };
        let wanted = false, pending = false, locked = false;
        const fail = () => {
            if (!pending) return;
            pending = false;
            if (wanted) {
                wanted = false;
                send(2);
            }
        };
        function request() {
            if (!wanted || pending || locked || document.hidden) return;
            if (navigator.userActivation && !navigator.userActivation.isActive) return;
            pending = true;
            try {
                const result = canvas.requestPointerLock();
                if (result) result.catch(fail);
            } catch (_) { fail(); }
        }
        // Capture phase lets the game consume or stop propagation of the event.
        const gesture = {capture:true, signal:events.signal};
        canvas.addEventListener('keydown', e => {
            if (!e.repeat && e.code !== 'Escape') request();
        }, gesture);
        canvas.addEventListener('mousedown', request, gesture);
        canvas.addEventListener('pointerdown', e => {
            if (e.pointerType === 'mouse') canvas.mangoPointer.id = e.pointerId;
        }, gesture);
        canvas.addEventListener('lostpointercapture', e => {
            if (e.pointerId === canvas.mangoPointer.id) send(3);
        }, options);
        // A tab switch need not cause the canvas itself to lose DOM focus.
        window.addEventListener('blur', () => send(4), options);
        document.addEventListener('visibilitychange', () => {
            if (document.hidden) send(4);
        }, options);
        document.addEventListener('pointerlockerror', fail, options);
        document.addEventListener('pointerlockchange', () => {
            if (document.pointerLockElement === canvas) {
                if (!pending && !locked) return;
                pending = false;
                if (!wanted) {
                    document.exitPointerLock();
                    return;
                }
                locked = true;
                send(1);
            } else if (locked) {
                locked = wanted = false;
                send(0);
            }
        }, options);
        canvas.mangoPointer = {
            request() { wanted = true; request(); },
            release() {
                wanted = locked = false;
                if (document.pointerLockElement === canvas) document.exitPointerLock();
            },
            dispose() {
                this.release();
                if (pending) {
                    // Neither callback here references the departed window.
                    const cleanup = () => {
                        document.removeEventListener('pointerlockchange', cleanup);
                        document.removeEventListener('pointerlockerror', cleanup);
                        if (!canvas.mangoPointer && document.pointerLockElement === canvas)
                            document.exitPointerLock();
                    };
                    document.addEventListener('pointerlockchange', cleanup);
                    document.addEventListener('pointerlockerror', cleanup);
                }
                events.abort();
                delete canvas.mangoPointer;
            }
        };
    });

    bool WebGPUWindow::supportsPointerLock() const
    {
        return EM_ASM_INT({
            const canvas = document.querySelector(UTF8ToString($0));
            return !!(canvas && canvas.requestPointerLock);
        }, m_selector.c_str());
    }

    bool WebGPUWindow::captureMouse(bool enable)
    {
        return EM_ASM_INT({
            const canvas = document.querySelector(UTF8ToString($0));
            const id = canvas.mangoPointer?.id;
            if (id === undefined) return !$1;
            try {
                if ($1) canvas.setPointerCapture(id);
                else canvas.releasePointerCapture(id);
                return !$1 || canvas.hasPointerCapture(id);
            } catch (_) { return !$1; }
        }, m_selector.c_str(), enable);
    }

    void WebGPUWindow::beginPointerLock()
    {
        EM_ASM({ document.querySelector(UTF8ToString($0)).mangoPointer?.request(); }, m_selector.c_str());
    }

    void WebGPUWindow::endPointerLock()
    {
        EM_ASM({ document.querySelector(UTF8ToString($0)).mangoPointer?.release(); }, m_selector.c_str());
    }

    void WebGPUWindow::toggleFullscreen()
    {
        EM_ASM({
            if (document.fullscreenElement)
                document.exitFullscreen();
            else
                document.documentElement.requestFullscreen();
        });
    }

    void WebGPUWindow::setInputCallbacks(bool enable)
    {
        const char* canvas = m_selector.c_str();
        if (enable)
        {
            auto notify = +[](void* data, int code) {
                auto* window = static_cast<WebGPUWindow*>(data);
                switch (code)
                {
                    case 0: window->unlockPointer(PointerLockReason::Lost); break;
                    case 1: window->pointerLocked(); break;
                    case 2: window->unlockPointer(PointerLockReason::Denied); break;
                    case 3: window->captureLost(); break;
                    case 4:
                        window->setMouseCapture(false);
                        window->unlockPointer(PointerLockReason::FocusLost);
                        break;
                }
            };
            mango_pointer_setup(canvas, this, reinterpret_cast<uintptr_t>(notify));
            if (getPointerLockState() == PointerLockState::Pending)
                beginPointerLock();
        }
        else
        {
            setMouseCapture(false);
            releasePointerLock();
            EM_ASM({ document.querySelector(UTF8ToString($0))?.mangoPointer?.dispose(); }, canvas);
        }
        auto key = +[](int type, const EmscriptenKeyboardEvent* event, void* data)
        {
            auto window = static_cast<WebGPUWindow*>(data);
            return window->onKey(event->code, type == EMSCRIPTEN_EVENT_KEYDOWN, event->repeat);
        };
        auto mouse = +[](int type, const EmscriptenMouseEvent* event, void* data)
        {
            auto window = static_cast<WebGPUWindow*>(data);
            if (type == EMSCRIPTEN_EVENT_MOUSELEAVE && (window->isPointerLocked() || window->isMouseCaptured()))
                return false;
            if (type == EMSCRIPTEN_EVENT_MOUSEMOVE && window->isPointerLocked())
            {
                window->onMouseRelative(event->movementX, event->movementY);
                return false;
            }
            double w = 0, h = 0;
            emscripten_get_element_css_size(window->m_selector.c_str(), &w, &h);
            if (w > 0 && h > 0)
            {
                window->onMouse(event->targetX * double(window->width()) / w,
                                event->targetY * double(window->height()) / h,
                                type == EMSCRIPTEN_EVENT_MOUSELEAVE ? 0 : event->buttons);
            }
            return false;
        };
        auto focus = +[](int type, const EmscriptenFocusEvent*, void* data)
        {
            static_cast<WebGPUWindow*>(data)->pointerFocus(type == EMSCRIPTEN_EVENT_FOCUS);
            return false;
        };

        emscripten_set_keydown_callback(canvas, this, false, enable ? key : nullptr);
        emscripten_set_keyup_callback(canvas, this, false, enable ? key : nullptr);
        emscripten_set_mousedown_callback(canvas, this, false, enable ? mouse : nullptr);
        emscripten_set_mouseup_callback(canvas, this, false, enable ? mouse : nullptr);
        emscripten_set_mousemove_callback(canvas, this, false, enable ? mouse : nullptr);
        emscripten_set_mouseleave_callback(canvas, this, false, enable ? mouse : nullptr);
        emscripten_set_focus_callback(canvas, this, false, enable ? focus : nullptr);
        emscripten_set_blur_callback(canvas, this, false, enable ? focus : nullptr);
    }

    void WebGPUWindow::fail(std::string_view message)
    {
        requestQuit();
        onError(message);
    }

    void WebGPUWindow::run(std::shared_ptr<WebGPUWindow> window, std::string selector)
    {
        if (!window || window->m_instance)
            return;

        if (!EM_ASM_INT({ return !!navigator.gpu; }))
        {
            window->fail("WebGPU unavailable. Use localhost or HTTPS and a WebGPU browser.");
            return;
        }

        window->m_running = true;
        window->m_selector = std::move(selector);
        window->m_instance = wgpu::CreateInstance();
        requestAdapter(std::move(window));
    }

    void WebGPUWindow::requestAdapter(std::shared_ptr<WebGPUWindow> window)
    {
        wgpu::RequestAdapterOptions options;
        window->m_instance.RequestAdapter(&options, wgpu::CallbackMode::AllowSpontaneous,
            [window](wgpu::RequestAdapterStatus status, wgpu::Adapter adapter, wgpu::StringView reason)
            {
                if (status != wgpu::RequestAdapterStatus::Success)
                    window->fail(reason);
                else if (window->m_running)
                    requestDevice(window, std::move(adapter));
            });
    }

    void WebGPUWindow::requestDevice(std::shared_ptr<WebGPUWindow> window, wgpu::Adapter adapter)
    {
        wgpu::EmscriptenSurfaceSourceCanvasHTMLSelector canvas;
        canvas.selector = window->m_selector.c_str();
        wgpu::SurfaceDescriptor surface;
        surface.nextInChain = &canvas;
        window->m_surface = window->m_instance.CreateSurface(&surface);

        wgpu::SurfaceCapabilities caps;
        if (!window->m_surface || window->m_surface.GetCapabilities(adapter, &caps) != wgpu::Status::Success ||
            !caps.formatCount)
        {
            window->fail("Cannot create a WebGPU surface for this canvas.");
            return;
        }
        window->m_config.format = caps.formats[0];
        if (window->preferHDR() &&
            std::find(caps.formats, caps.formats + caps.formatCount, wgpu::TextureFormat::RGBA16Float) != caps.formats + caps.formatCount &&
            EM_ASM_INT({
            return window.matchMedia('(dynamic-range: high)').matches &&
                   typeof GPUCanvasContext.prototype.getConfiguration === 'function';
        }))
        {
            window->m_config.format = wgpu::TextureFormat::RGBA16Float;
        }
        window->m_config.alphaMode = wgpu::CompositeAlphaMode::Opaque;

        wgpu::DeviceDescriptor desc;
        using Feature = wgpu::FeatureName;
        const Feature optional[] = { Feature::TimestampQuery, Feature::TextureCompressionBC,
                                     Feature::TextureCompressionETC2, Feature::TextureCompressionASTC };
        Feature enabled[std::size(optional)];
        for (auto feature : optional)
        {
            if (adapter.HasFeature(feature))
                enabled[desc.requiredFeatureCount++] = feature;
        }
        desc.requiredFeatures = enabled;
        desc.SetDeviceLostCallback(wgpu::CallbackMode::AllowSpontaneous,
            [weak = std::weak_ptr(window)](const wgpu::Device& device, wgpu::DeviceLostReason, wgpu::StringView message)
            {
                if (auto owner = weak.lock(); owner && owner->m_running && device &&
                    device.Get() == owner->m_device.Get())
                {
                    owner->m_lost = true;
                    owner->m_lossMessage = std::string_view(message);
                }
            });
        desc.SetUncapturedErrorCallback([](const wgpu::Device&, wgpu::ErrorType, wgpu::StringView message)
        {
            std::string_view text(message);
            std::fprintf(stderr, "WebGPU: %.*s\n", int(text.size()), text.data());
        });
        adapter.RequestDevice(&desc, wgpu::CallbackMode::AllowSpontaneous,
            [window](wgpu::RequestDeviceStatus status, wgpu::Device device, wgpu::StringView reason)
            {
                if (status != wgpu::RequestDeviceStatus::Success)
                {
                    window->fail(reason);
                    return;
                }
                if (!window->m_running)
                    return;

                wgpu::Limits limits;
                if (device.GetLimits(&limits) != wgpu::Status::Success)
                {
                    window->fail("Cannot query WebGPU device limits.");
                    return;
                }
                window->m_limit = limits.maxTextureDimension2D;
                window->m_device = device;
                window->m_config.device = device;
                window->m_queue = device.GetQueue();
                window->m_contentScale = float(emscripten_get_device_pixel_ratio());
                if (!window->m_cursorVisible)
                    window->applyCursor(false);
                window->onDeviceReady();
                window->setInputCallbacks(true);
                emscripten_request_animation_frame_loop(frame, new std::shared_ptr<WebGPUWindow>(window));
            });
    }

    bool WebGPUWindow::frame(double now, void* data)
    {
        auto owner = static_cast<std::shared_ptr<WebGPUWindow>*>(data);
        auto& window = **owner;
        if (window.m_running && !window.m_lost && window.draw(now))
            return true;

        window.setInputCallbacks(false);
        window.applyCursor(true);
        window.m_surface.Unconfigure();
        if (window.m_running && window.m_lost)
        {
            if (window.onDeviceLost(window.m_lossMessage))
            {
                window.m_config = {};
                window.m_surface = nullptr;
                window.m_queue = nullptr;
                window.m_device = nullptr;
                window.m_lost = false;
                requestAdapter(*owner);
            }
            else
                window.fail(window.m_lossMessage);
        }
        delete owner;
        return false;
    }

    bool WebGPUWindow::draw(double now)
    {
        double width, height;
        if (emscripten_get_element_css_size(m_selector.c_str(), &width, &height) != EMSCRIPTEN_RESULT_SUCCESS)
        {
            fail("Canvas is missing.");
            return false;
        }
        if (width <= 0 || height <= 0)
            return true;

        // Configure sets the canvas backing dimensions. CSS sets its display size.
        double scale = std::min(emscripten_get_device_pixel_ratio(), m_limit / std::max(width, height));
        m_contentScale = float(scale);
        uint32_t w = std::max(1u, uint32_t(std::round(width * scale)));
        uint32_t h = std::max(1u, uint32_t(std::round(height * scale)));
        if (w != m_config.width || h != m_config.height)
        {
            m_config.width = w;
            m_config.height = h;
            wgpu::SurfaceColorManagement color;
            if (isHDR())
            {
                color.colorSpace = wgpu::PredefinedColorSpace::SRGB;
                color.toneMappingMode = wgpu::ToneMappingMode::Extended;
                m_config.nextInChain = &color;
            }
            m_surface.Configure(&m_config);
            m_config.nextInChain = nullptr;
            onResize(w, h);
        }

        wgpu::SurfaceTexture frame;
        m_surface.GetCurrentTexture(&frame);
        using Status = wgpu::SurfaceGetCurrentTextureStatus;
        switch (frame.status)
        {
            case Status::Timeout:
                return true;
            case Status::Outdated:
                m_config.width = 0;
                return true;
            case Status::SuccessOptimal:
            case Status::SuccessSuboptimal:
                break;
            default:
                fail("Failed to acquire the canvas texture.");
                return false;
        }

        if (m_start < 0)
            m_start = now;
        // The browser presents automatically when the animation callback returns.
        onDraw(frame.texture.CreateView(), (now - m_start) * 0.001);
        return m_running;
    }

    wgpu::ShaderModule createShader(const wgpu::Device& device, std::string_view wgsl)
    {
        wgpu::ShaderSourceWGSL source;
        source.code = wgsl;
        wgpu::ShaderModuleDescriptor desc;
        desc.nextInChain = &source;
        return device.CreateShaderModule(&desc);
    }

    wgpu::Buffer createBuffer(const wgpu::Device& device, wgpu::BufferUsage usage,
                              size_t size, const void* initialData)
    {
        wgpu::BufferDescriptor desc;
        desc.size = (size + 3) & ~size_t(3);
        desc.usage = usage;
        desc.mappedAtCreation = initialData != nullptr;
        auto buffer = device.CreateBuffer(&desc);
        if (initialData)
        {
            void* mapped = buffer.GetMappedRange();
            if (!mapped)
                return nullptr;
            std::memcpy(mapped, initialData, size);
            buffer.Unmap();
        }
        return buffer;
    }

} // namespace mango::webgpu
