/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <cmath>
#include <mango/webgpu/framebuffer.hpp>
#include <mango/webgpu/webgpu.hpp>
#include "framebuffer_check.hpp"

using namespace mango;
using namespace mango::webgpu;

namespace
{
    // A fixed 8-bit image. Only the palette moves after the first frame.
    constexpr int horizon = 102;

    void landscape(const image::Surface& surface)
    {
        u32 seed = 113;
        for (int y = 0; y < surface.height; ++y)
        {
            auto row = surface.address(0, y);
            for (int x = 0; x < surface.width; ++x)
            {
                const int dx = x - surface.width / 2;
                const int dy = y - 69;
                seed = seed * 1664525u + 1013904223u;
                if (y < horizon)
                {
                    row[x] = y;
                    if (y < 62 && (seed >> 24) == 0)
                        row[x] = 104 + (seed >> 19 & 15);
                    if (dx * dx + dy * dy < 39 * 39 && (y < 63 || y % 7 > (y - 63) / 12))
                        row[x] = 120 + y - 30;
                    for (int layer = 0; layer < 3; ++layer)
                    {
                        const float u = x + layer * 57.0f;
                        const float ridge = 0.65f + 0.21f * std::sin(u * 0.085f) +
                            0.11f * std::sin(u * 0.23f) + 0.03f * std::sin(u * 0.97f);
                        if (y >= horizon - (std::abs(dx) * 0.30f + 10 - layer * 8) * ridge)
                            row[x] = 200 + layer;
                    }
                }
                else
                {
                    const int depth = y - horizon + 1;
                    const float distance = 320.0f / depth;
                    const int lane = std::abs(dx) % depth;
                    const bool line = std::min(lane, depth - lane) <= 1;
                    row[x] = line ? 203 : 204 + int(distance * 32) % 32;
                    if (std::abs(dx) < depth)
                    {
                        row[x] = 252;
                        if (std::abs(dx) >= depth - 2)
                            row[x] = 236 + int(distance * 8) % 16;
                        else if (std::abs(dx) <= depth / 28)
                            row[x] = 204 + int(distance * 32) % 32;
                    }
                }
            }
        }
    }

    image::Palette sunset(float time)
    {
        image::Palette palette(256);
        for (int i = 0; i < horizon; ++i)
        {
            float t = float(i) / horizon;
            palette[i] = image::Color(13 + 210*t*t, 10 + 42*t, 44 + 115*t, 255);
        }
        for (int i = 0; i < 16; ++i)
        {
            int v = int(170 + 80 * std::sin(i + time * 3));
            palette[104 + i] = image::Color(v, v, 255, 255);
            palette[236 + i] = ((i + int(time * 16)) & 8) ? image::Color(255, 67, 151, 255)
                                                         : image::Color(255, 208, 180, 255);
        }
        for (int i = 0; i < 80; ++i)
            palette[120 + i] = image::Color(255, 242 - i * 2, 103 + i / 2, 255);
        palette[200] = image::Color(116, 46, 151, 255);
        palette[201] = image::Color(62, 33, 115, 255);
        palette[202] = image::Color(26, 19, 70, 255);
        palette[203] = image::Color(34, 145, 221, 255);
        for (int i = 0; i < 32; ++i)
        {
            const int phase = (i + int(time * 64)) & 31;
            const float glow = std::exp(-0.45f * std::min(phase, 32 - phase));
            palette[204 + i] = image::Color(14 + 21*glow, 17 + 160*glow, 57 + 198*glow, 255);
        }
        palette[252] = image::Color(9, 8, 34, 255);
        return palette;
    }

    class Sunset : public WebGPUWindow
    {
        std::unique_ptr<Framebuffer> fb;
        bool paused = false;
        bool linear = false;
        double time = 0, last = 0;

        void onDeviceReady() override
        {
            framebuffer_check::run(device());
            fb = std::make_unique<Framebuffer>(device(), format(), 320, 180, Framebuffer::RGBA_PALETTE);
            landscape(fb->lock());
            fb->unlock();
            fb->setPalette(sunset(0));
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
                fb->setPalette(sunset(float(time)));
            }
            last = seconds;
            fb->present(target, width(), height(), linear ? Framebuffer::FILTER_BILINEAR : Framebuffer::FILTER_NEAREST);
        }
    };
}

int main()
{
    WebGPUWindow::run(std::make_shared<Sunset>());
}
