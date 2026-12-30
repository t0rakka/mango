/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/webgpu/font.hpp>
#include <mango/webgpu/render_target.hpp>
#include <mango/webgpu/webgpu.hpp>
#include "../font_sample.hpp"

using namespace mango;
using namespace mango::webgpu;

namespace
{
    class FontWindow : public WebGPUWindow
    {
        std::unique_ptr<RenderTarget> scene;
        std::unique_ptr<FontRenderer> renderer;
        std::unique_ptr<font_demo::Sample> sample;
        double previous = 0;

        void onDeviceReady() override
        {
            scene = std::make_unique<RenderTarget>(device(), RenderTargetFormat::UNORM8, 0, 0);
            renderer = std::make_unique<FontRenderer>(device(), scene->format());
            sample = std::make_unique<font_demo::Sample>(*renderer, "data/fonts/GreatVibes-Regular.ttf");
        }

        void onResize(u32 w, u32 h) override
        {
            scene->resize(w, h);
            renderer->resize(w, h);
        }

        bool onKey(std::string_view code, bool pressed, bool repeat) override
        {
            if (!pressed || repeat || !sample)
                return false;
            if (code == "KeyS")
                sample->cycleUiScale();
            else if (code == "KeyF")
                toggleFullscreen();
            else
                return false;
            return true;
        }

        void onDraw(const wgpu::TextureView& target, double seconds) override
        {
            sample->update(seconds, seconds - previous, getContentScale());
            previous = seconds;
            const u64 start = Time::us();
            sample->buildText();
            sample->m_queueTimeMs = float(Time::us() - start) / 1000;

            auto encoder = device().CreateCommandEncoder();
            scene->clear(encoder, { 0.1, 0.14, 0.23, 1 });
            const u64 encode = Time::us();
            renderer->encode(encoder, scene->view(), width(), height());
            scene->resolve(encoder, target, format());
            sample->m_encodeTimeMs = float(Time::us() - encode) / 1000;
            auto commands = encoder.Finish();
            queue().Submit(1, &commands);
        }
    };
}

int main()
{
    WebGPUWindow::run(std::make_shared<FontWindow>());
}
