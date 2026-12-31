/*
    Mango pointer example. Drag the marker outside the window, or lock the
    pointer and move continuously. The OS cursor stays free until L is pressed.
*/
#include <algorithm>
#include <cmath>
#ifdef __EMSCRIPTEN__
#include <mango/webgpu/framebuffer.hpp>
#include <mango/webgpu/webgpu.hpp>
#include <emscripten/emscripten.h>
using Base = mango::webgpu::WebGPUWindow;
#else
#define MANGO_IMPLEMENT_MAIN
#include <mango/mango.hpp>
#include <mango/vulkan/framebuffer.hpp>
using Base = mango::vulkan::VulkanFramebuffer;
#endif

using namespace mango;

class PointerDemo : public Base
{
    static constexpr int w = 640, h = 360;
    double x = w / 2, y = h / 2;
    bool dragging = false;

    void status(const char* mode)
    {
#ifdef __EMSCRIPTEN__
        EM_ASM({ document.querySelector('#mode').textContent = UTF8ToString($0); }, mode);
#else
        setTitle(std::string("Mango | Drag to capture | L lock | Esc release | ") + mode);
#endif
    }

    void onPointerLockChanged(PointerLockState state, PointerLockReason reason) override
    {
        dragging = false;
        if (state == PointerLockState::Locked) status("Relative motion");
        else if (state == PointerLockState::Pending) status("Waiting for lock");
        else if (reason == PointerLockReason::Denied) status("Lock denied");
        else if (reason == PointerLockReason::Unsupported) status("Lock unavailable");
        else status("Free cursor");
    }

    void onFocus(bool focused) override
    {
        if (!focused)
        {
            dragging = false;
            status("Free cursor");
        }
    }

    void onMouseRelative(double dx, double dy) override
    {
        x = std::fmod(std::fmod(x + dx, w) + w, w);
        y = std::fmod(std::fmod(y + dy, h) + h, h);
    }

    void drag(double px, double py, bool down, int width, int height)
    {
        if (getPointerLockState() != PointerLockState::Unlocked) return;
        if (down != dragging)
        {
            dragging = down;
            setMouseCapture(down);
            status(isMouseCaptured() ? "Drag captured" : "Free cursor");
        }
        if (!dragging || !width || !height) return;
        double scale = std::min(double(width) / w, double(height) / h);
        x = std::clamp((px - width * .5) / scale + w * .5, 0., w - 1.);
        y = std::clamp((py - height * .5) / scale + h * .5, 0., h - 1.);
    }

    void paint(const image::Surface& surface)
    {
        image::Color accent = isPointerLocked() ? image::Color(255,172,78,255) :
                              dragging ? image::Color(125,242,205,255) : image::Color(141,185,253,255);
        for (int j = 0; j < h; ++j)
        {
            auto* row = surface.address<image::Color>(0, j);
            for (int i = 0; i < w; ++i)
            {
                int dx = i - int(x), dy = j - int(y);
                int r = dx * dx + dy * dy;
                bool grid = i % 40 == 0 || (j + 20) % 40 == 0;
                bool cross = (std::abs(dx) < 2 || std::abs(dy) < 2) && r >= 400 && r < 900;
                row[i] = cross || r < 25 || (r >= 169 && r < 256) ? accent :
                         grid ? image::Color(39,56,75,255) : image::Color(14,22,34,255);
            }
        }
    }

#ifdef __EMSCRIPTEN__
    std::unique_ptr<webgpu::Framebuffer> fb;

    void onDeviceReady() override
    {
        fb = std::make_unique<webgpu::Framebuffer>(device(), format(), w, h);
        status("Free cursor");
    }

    bool onKey(std::string_view code, bool down, bool repeat) override
    {
        if (!down || repeat || code != "KeyL") return false;
        requestPointerLock();
        return true;
    }

    void onMouse(double px, double py, unsigned buttons) override
    {
        drag(px, py, buttons & 1, width(), height());
    }

    void onDraw(const wgpu::TextureView& target, double) override
    {
        paint(fb->lock());
        fb->unlock();
        fb->present(target, width(), height(), webgpu::Framebuffer::FILTER_NEAREST);
    }
#else
    void onKeyPress(Keycode key, u32) override
    {
        if (key == KEYCODE_L) requestPointerLock();
        if (key == KEYCODE_ESC) requestQuit();
    }

    void onMouseClick(int px, int py, MouseButton button, int count) override
    {
        auto size = getWindowSize();
        if (button == MOUSEBUTTON_LEFT) drag(px, py, count != 0, size.x, size.y);
    }

    void onMouseMove(int px, int py) override
    {
        auto size = getWindowSize();
        drag(px, py, dragging, size.x, size.y);
    }

    void onFrame(const FrameInfo&) override
    {
        paint(lock());
        unlock();
        present(FILTER_NEAREST);
    }

public:
    explicit PointerDemo(vulkan::VulkanContext& context) : Base(context, w, h) { status("Free cursor"); }
#endif
};

#ifdef __EMSCRIPTEN__
int main()
{
    Base::run(std::make_shared<PointerDemo>());
}
#else
int mangoMain(const CommandLine&)
{
    using namespace mango::vulkan;
    VkApplicationInfo app { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "Pointer", .apiVersion = VK_MAKE_VERSION(1, 3, 0) };
    Instance instance(app, {}, requiredSurfaceExtensions());
    VulkanContext context(instance);
    PointerDemo demo(context);
    EventLoop loop;
    loop.attach(demo);
    loop.run();
    return 0;
}
#endif
