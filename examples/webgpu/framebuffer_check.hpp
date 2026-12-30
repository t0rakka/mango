/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <cstdio>
#include <iterator>
#include <mango/webgpu/framebuffer.hpp>
#include <mango/webgpu/webgpu.hpp>

namespace framebuffer_check
{
    using namespace mango;
    using namespace mango::webgpu;

    // Magnify a red, green, blue row to 6x2 with one black row on each side.
    // The second output pixel interpolates 75% red and 25% green.
    inline void run(const wgpu::Device& device)
    {
        using namespace wgpu;
        using FB = Framebuffer;
        constexpr FB::BufferMode modes[] = {
            FB::RGBA_DIRECT, FB::BGRA_DIRECT, FB::RGBA_FLOAT, FB::BGRA_FLOAT,
            FB::RGBA_PALETTE, FB::BGRA_PALETTE
        };
        TextureDescriptor desc;
        desc.size = { 6, 4, 1 };
        desc.format = TextureFormat::RGBA8Unorm;
        desc.usage = TextureUsage::RenderAttachment | TextureUsage::CopySrc;
        auto target = device.CreateTexture(&desc);
        auto view = target.CreateView();
        constexpr size_t bytes = std::size(modes) * 2 * 32;
        auto read = createBuffer(device, BufferUsage::CopyDst | BufferUsage::MapRead, bytes);
        TexelCopyBufferInfo dst;
        dst.buffer = read;
        for (auto mode : modes)
        {
            FB fb(device, desc.format, 3, 1, mode);
            const bool bgra = mode == FB::BGRA_DIRECT || mode == FB::BGRA_FLOAT || mode == FB::BGRA_PALETTE;
            auto surface = fb.lock();
            image::Palette palette(256);
            for (int x = 0; x < 3; ++x)
            {
                const int channel = bgra ? 2 - x : x;
                image::Color color(0, 0, 0, 255);
                color[channel] = 255;
                if (surface.palette)
                {
                    const u8 index = u8(255 - x * 71);
                    *surface.address(x, 0) = index;
                    palette[index] = color;
                }
                else if (fb.isFloat())
                {
                    auto p = surface.address<float>(x, 0);
                    p[0] = p[1] = p[2] = p[3] = 0;
                    p[channel] = 4;
                }
                else
                    *surface.address<image::Color>(x, 0) = color;
            }
            fb.unlock();
            fb.setPalette(palette);
            fb.setExposure(0.5f);
            for (auto filter : { FB::FILTER_NEAREST, FB::FILTER_BILINEAR })
            {
                auto encoder = device.CreateCommandEncoder();
                fb.encode(encoder, view, 6, 4, filter);
                TexelCopyTextureInfo src;
                src.texture = target;
                Extent3D row { 6, 1, 1 };
                src.origin.y = 1;
                encoder.CopyTextureToBuffer(&src, &dst, &row);
                dst.layout.offset += 24;
                row.width = 1;
                for (u32 y : { 0u, 3u })
                {
                    src.origin.y = y;
                    encoder.CopyTextureToBuffer(&src, &dst, &row);
                    dst.layout.offset += 4;
                }
                auto commands = encoder.Finish();
                device.GetQueue().Submit(1, &commands);
            }
        }
        read.MapAsync(MapMode::Read, 0, bytes, CallbackMode::AllowSpontaneous,
            [read](MapAsyncStatus status, StringView)
            {
                if (status != MapAsyncStatus::Success)
                {
                    std::fprintf(stderr, "Framebuffer readback failed.\n");
                    return;
                }
                auto p = static_cast<const u8*>(read.GetConstMappedRange());
                int failures = 0;
                for (int mode = 0; mode < 6; ++mode)
                {
                    const bool hdr = mode == FB::RGBA_FLOAT || mode == FB::BGRA_FLOAT;
                    for (int linear = 0; linear < 2; ++linear, p += 32)
                    {
                        const int peak = hdr ? 170 : 255;
                        const int red = linear ? (hdr ? 153 : 191) : peak;
                        const int green = linear ? (hdr ? 85 : 64) : 0;
                        auto matches = [p](int x, int r, int g, int b)
                        {
                            auto c = p + x * 4;
                            return c[0] == r && c[1] == g && c[2] == b && c[3] == 255;
                        };
                        if (!matches(0, peak, 0, 0) || !matches(1, red, green, 0) ||
                            !matches(5, 0, 0, peak) || !matches(6, 0, 0, 0) || !matches(7, 0, 0, 0))
                        {
                            std::fprintf(stderr, "Framebuffer mismatch: mode %d, linear %d\n", mode, linear);
                            ++failures;
                        }
                    }
                }
                read.Unmap();
                std::printf("Framebuffer checks: %d failed out of 12\n", failures);
            });
    }
}
