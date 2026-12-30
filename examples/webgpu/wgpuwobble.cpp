/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "../wobble.hpp"
#include <mango/webgpu/webgpu.hpp>
#include <mango/webgpu/framebuffer.hpp>
#include <emscripten/emscripten.h>

using namespace mango;
using namespace mango::webgpu;

namespace
{
    class Wobble : public WebGPUWindow
    {
        wobble::Renderer renderer;
        std::unique_ptr<Framebuffer> framebuffer;
        double last = 0, time = 0;
        int scene = 0;
        bool cycle = true, paused = false, dirty = true;

        void onDeviceReady() override
        {
            framebuffer = std::make_unique<Framebuffer>(device(), format(), wobble::width, wobble::height,
                                                         Framebuffer::RGBA_FLOAT);
        }

        bool onKey(std::string_view code, bool down, bool repeat) override
        {
            if (!down || repeat)
                return false;
            if (code == "Space")
                paused = !paused;
            else if (code == "KeyF")
                toggleFullscreen();
            else if (code == "KeyA")
            {
                cycle = !cycle;
                if (cycle)
                    time = 0;
            }
            else
            {
                if (code == "ArrowLeft") scene = (scene+2)%3;
                else if (code == "ArrowRight") scene = (scene+1)%3;
                else if (code == "Digit1") scene = 0;
                else if (code == "Digit2") scene = 1;
                else if (code == "Digit3") scene = 2;
                else return false;
                cycle = false;
                time = 0;
            }
            dirty = true;
            return true;
        }

        void onDraw(const wgpu::TextureView& target, double seconds) override
        {
            if (!paused)
                time += seconds - last;
            last = seconds;
            if (cycle && time >= 16)
            {
                scene = (scene+1)%3;
                time = 0;
                dirty = true;
            }
            if (dirty)
                EM_ASM({ document.title = 'Wobble · ' + UTF8ToString($0) + ($1 ? ' · Paused' : $2 ? ' · Auto' : ""); },
                    wobble::scenes[scene].name, paused, cycle);
            if (!paused || dirty)
            {
                float fade = cycle && !paused ? wobble::saturate(float(std::min(time,16-time))*2) : 1;
                renderer.render(framebuffer->lock(), scene, float(time), fade);
                framebuffer->unlock();
                dirty = false;
            }
            framebuffer->present(target, width(), height());
        }
    };
}

int main()
{
    WebGPUWindow::run(std::make_shared<Wobble>());
}
