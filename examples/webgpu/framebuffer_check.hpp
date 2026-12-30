/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <cstdio>
#include <cmath>
#include <mango/core/half.hpp>
#include <iterator>
#include <mango/webgpu/framebuffer.hpp>
#include <mango/webgpu/render_target.hpp>
#include <mango/webgpu/webgpu.hpp>

namespace framebuffer_check
{
    using namespace mango;
    using namespace mango::webgpu;

    // Check both outputs on SDR machines too. Preserve alpha and verify that
    // the photographic shoulder scales green by the same gain as red.
    inline void checkResolve(const wgpu::Device& device)
    {
        using namespace wgpu;
        RenderTarget scene(device, RenderTargetFormat::Float16, 2, 2);
        RenderTarget sdr(device, RenderTargetFormat::UNORM8, 1, 1);
        RenderTarget extended(device, RenderTargetFormat::Float16, 1, 1);
        RenderTarget srgb(device, RenderTargetFormat::SRGB8, 1, 1);
        auto read = createBuffer(device, BufferUsage::CopyDst | BufferUsage::MapRead, 16);
        auto encoder = device.CreateCommandEncoder();
        auto sample = [&](const RenderTarget& target, u32 offset, OutputTransformOptions options)
        {
            scene.resolve(encoder, target.view(), target.format(), options);
            TexelCopyTextureInfo src;
            src.texture = target.image();
            TexelCopyBufferInfo dst;
            dst.buffer = read;
            dst.layout.offset = offset;
            Extent3D size { 1, 1, 1 };
            encoder.CopyTextureToBuffer(&src, &dst, &size);
        };
        scene.clear(encoder, { 2, .5, 0, .5 });
        sample(sdr, 0, {});
        sample(srgb, 4, {});
        sample(extended, 8, { .headroom = 0 });
        auto commands = encoder.Finish();
        device.GetQueue().Submit(1, &commands);
        read.MapAsync(MapMode::Read, 0, 16, CallbackMode::AllowSpontaneous,
            [read](MapAsyncStatus status, StringView)
            {
                bool ok = status == MapAsyncStatus::Success;
                if (ok)
                {
                    auto p = static_cast<const u8*>(read.GetConstMappedRange());
                    for (int i : { 0, 4 })
                        ok &= std::abs(p[i] - 250) <= 1 && std::abs(p[i+1] - 134) <= 1 &&
                              p[i+2] == 0 && std::abs(p[i+3] - 128) <= 1;
                    auto hdr = reinterpret_cast<const float16*>(p + 8);
                    ok &= std::abs(float(hdr[0]) - 1.353f) < .003f && std::abs(float(hdr[1]) - .735f) < .003f &&
                          float(hdr[2]) == 0 && float(hdr[3]) == .5f;
                    read.Unmap();
                }
                std::printf("SDR, sRGB and extended resolve: %s\n", ok ? "passed" : "failed");
            });
    }

    // Magnify a red, green, blue row to 6x2 with one black row on each side.
    // The second output pixel interpolates 75% red and 25% green.
    inline void run(const wgpu::Device& device)
    {
        using namespace wgpu;
        checkResolve(device);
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
        RenderTarget scene(device, RenderTargetFormat::UNORM8, 6, 4);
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
                fb.encode(encoder, scene.view(), 6, 4, filter);
                scene.resolve(encoder, view, desc.format);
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
