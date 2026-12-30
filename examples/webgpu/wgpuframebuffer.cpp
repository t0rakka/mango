/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <cmath>
#include <numbers>
#include <mango/webgpu/framebuffer.hpp>
#include <mango/webgpu/webgpu.hpp>
#include "framebuffer_check.hpp"

using namespace mango;
using namespace mango::webgpu;

namespace
{
    // The fixed trim in wheel.svg uses a 1024 x 576 viewBox. Draw at twice
    // that resolution so every palette slot occupies exactly seven texels.
    void drawIndices(const image::Surface& surface)
    {
        constexpr double sectors = 256 / (2 * std::numbers::pi);
        for (int y = 0; y < surface.height; ++y)
        {
            auto row = surface.address(0, y);
            for (int x = 0; x < surface.width; ++x)
            {
                if (y >= 960)
                    row[x] = u8(std::clamp((x - 128) / 7, 0, 255));
                else
                {
                    // Center sector zero under the pointer, increasing clockwise.
                    const double angle = std::atan2(x + 0.5 - 1024, 484 - y - 0.5);
                    row[x] = u8(std::lround(angle * sectors));
                }
            }
        }
    }

    image::Palette spectrum()
    {
        image::Palette colors(256);
        for (int i = 0; i < 256; ++i)
        {
            auto channel = [i](float offset)
            {
                const float hue = std::fmod(i * (6.0f / 256) + offset, 6.0f);
                const float v = std::clamp(std::abs(hue - 3) - 1, 0.0f, 1.0f);
                return u8(40 + v * (i % 2 ? 178 : 215));
            };
            colors[i] = image::Color(channel(0), channel(4), channel(2), 255);
        }
        // One bright marker makes it easy to follow a single slot around the wrap.
        colors[0] = image::Color(255, 255, 255, 255);
        return colors;
    }

    class PaletteWheel : public WebGPUWindow
    {
        std::unique_ptr<Framebuffer> fb;
        const image::Palette colors = spectrum();
        int phase = 0;
        bool paused = false;
        bool linear = false;
        double time = 0, last = 0;

        void onDeviceReady() override
        {
            framebuffer_check::run(device());
            fb = std::make_unique<Framebuffer>(device(), format(), 2048, 1152, Framebuffer::RGBA_PALETTE);
            drawIndices(fb->lock());
            fb->unlock();
            fb->setPalette(colors);
        }

        bool onKey(std::string_view code, bool down, bool repeat) override
        {
            if (!down || repeat)
                return false;
            if (code == "Space")
                paused = !paused;
            else if (code == "KeyB")
                linear = !linear;
            else if (code == "KeyF")
                toggleFullscreen();
            else
                return false;
            return true;
        }

        void onDraw(const wgpu::TextureView& target, double seconds) override
        {
            if (!paused)
            {
                time += std::min(seconds - last, 0.1);
                const int next = int(time * 32) % 256;
                if (next != phase)
                {
                    phase = next;
                    image::Palette rotated(256);
                    for (int i = 0; i < 256; ++i)
                        rotated[(i + phase) % 256] = colors[i];
                    fb->setPalette(rotated);
                }
            }
            last = seconds;
            fb->present(target, width(), height(), linear ? Framebuffer::FILTER_BILINEAR : Framebuffer::FILTER_NEAREST);
        }
    };
}

int main()
{
    WebGPUWindow::run(std::make_shared<PaletteWheel>());
}
