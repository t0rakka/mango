/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <cstdio>
#include <cstdlib>
#include <mango/image/surface.hpp>
#include <mango/webgpu/texture_decoder.hpp>
#include <mango/webgpu/webgpu.hpp>

namespace mipmap_check
{
    using namespace mango;
    using namespace mango::webgpu;

    // Exercise odd extents, a single-row tail and the two boundary conditions.
    // Red and blue mark opposite columns. Green marks the first row.
    inline void run(const wgpu::Device& device)
    {
        using namespace wgpu;
        const image::Format format(32, image::Format::UNORM, image::Format::RGBA, 8, 8, 8, 8);
        image::Bitmap pattern(5, 3, format);
        for (int y = 0; y < 3; ++y)
        {
            for (int x = 0; x < 5; ++x)
            {
                auto p = pattern.address(x, y);
                p[0] = x == 0 ? 255 : 0;
                p[1] = y == 0 ? 255 : 0;
                p[2] = x == 4 ? 255 : 0;
                p[3] = 255;
            }
        }
        auto clamp = createTexture(device, pattern, TextureFormat::RGBA8Unorm, TextureMipmapMode::Clamp);
        auto tile = createTexture(device, pattern, TextureFormat::RGBA8Unorm, TextureMipmapMode::Tile);
        // Equal amounts of black and white average to 0.5 linear, or 188 sRGB.
        const u8 ramp[] = { 0, 0, 0, 0, 255, 255, 255, 255 };
        image::Surface pair(2, 1, format, 8, ramp);
        auto srgb = createTexture(device, pair, TextureFormat::RGBA8UnormSrgb, TextureMipmapMode::Clamp);
        constexpr size_t bytes = 7 * 4;
        auto read = createBuffer(device, BufferUsage::CopyDst | BufferUsage::MapRead, bytes);
        auto encoder = device.CreateCommandEncoder();
        TexelCopyBufferInfo dst;
        dst.buffer = read;
        auto copy = [&](const Texture& texture, u32 level, u32 width)
        {
            TexelCopyTextureInfo src;
            src.texture = texture;
            src.mipLevel = level;
            Extent3D size { width, 1, 1 };
            encoder.CopyTextureToBuffer(&src, &dst, &size);
            dst.layout.offset += width * 4;
        };
        copy(clamp, 1, 2);
        copy(clamp, 2, 1);
        copy(tile, 1, 2);
        copy(tile, 2, 1);
        copy(srgb, 1, 1);
        auto commands = encoder.Finish();
        device.GetQueue().Submit(1, &commands);
        read.MapAsync(MapMode::Read, 0, bytes, CallbackMode::AllowSpontaneous,
            [read](MapAsyncStatus status, StringView)
            {
                if (status != MapAsyncStatus::Success)
                {
                    std::fprintf(stderr, "Mipmap readback failed.\n");
                    return;
                }
                // Clamp samples X at 0.75 and 3.25. Tile's first footprint
                // has weights 0.75, 1.75, 2.25, 1.25, 0.25 starting at X=-1.
                constexpr u8 expected[bytes] = {
                    64,0,0,255, 0,0,64,255, 32,0,32,255,
                    71,85,31,255, 31,85,71,255, 51,85,51,255,
                    188,188,188,128
                };
                auto data = static_cast<const u8*>(read.GetConstMappedRange(0, bytes));
                for (size_t i = 0; i < bytes; ++i)
                {
                    if (std::abs(int(data[i]) - expected[i]) > 1)
                    {
                        std::fprintf(stderr, "Mipmap byte %zu expected %d, got %d.\n", i, expected[i], data[i]);
                        read.Unmap();
                        return;
                    }
                }
                read.Unmap();
                std::puts("Mipmap checks passed (Clamp, Tile, sRGB and alpha)");
            });
    }
}
