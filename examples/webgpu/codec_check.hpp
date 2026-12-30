/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mango/core/half.hpp>
#include <mango/image/surface.hpp>
#include <mango/webgpu/texture_compressor.hpp>
#include <mango/webgpu/texture_decoder.hpp>
#include <mango/webgpu/webgpu.hpp>

namespace codec_check
{
    using namespace mango;
    using namespace mango::webgpu;

    inline void run(const wgpu::Device& device, TextureCompressor& codec)
    {
        using namespace wgpu;
        using TC = image::TextureCompression;
        struct Case { const char* name; u32 format; int channels; };
        static constexpr Case cases[] = {
            { "BC1", TC::BC1_UNORM, 3 }, { "BC3", TC::BC3_UNORM, 4 },
            { "BC4", TC::BC4_UNORM, 1 }, { "BC5", TC::BC5_UNORM, 2 },
            { "BC6H", TC::BC6H_UF16, 3 }, { "BC7", TC::BC7_UNORM, 4 },
            { "ETC2", TC::ETC2_RGB, 3 }, { "ETC2 A1", TC::ETC2_RGB_ALPHA1, 3 },
            { "ETC2 A8", TC::ETC2_RGBA, 4 }, { "EAC R", TC::EAC_R11, 1 },
            { "EAC RG", TC::EAC_RG11, 2 }, { "EAC R signed", TC::EAC_SIGNED_R11, 1 },
            { "EAC RG signed", TC::EAC_SIGNED_RG11, 2 }, { "ASTC 4x4", TC::ASTC_UNORM_4x4, 4 }
        };
        constexpr u32 width = 64, height = 48;
        constexpr u32 count = std::size(cases);
        constexpr u32 blockBytes = 256 * (height / 4);
        constexpr u32 stride = blockBytes + width * height * 8;
        constexpr u32 bytes = stride * count + 16 * count;
        auto src = std::make_shared<image::Bitmap>(width, height,
            image::Format(32, image::Format::UNORM, image::Format::RGBA, 8,8,8,8));
        for (u32 y = 0; y < height; ++y)
            for (u32 x = 0; x < width; ++x)
                *src->address<image::Color>(x,y) = image::Color(x*4, y*5, (x+y)*2, 128+x*2);
        auto input = createTexture(device, *src);
        auto read = createBuffer(device, BufferUsage::CopyDst | BufferUsage::MapRead, bytes);
        QuerySet queries;
        if (device.HasFeature(FeatureName::TimestampQuery))
        {
            QuerySetDescriptor desc;
            desc.count = count * 2;
            desc.type = QueryType::Timestamp;
            queries = device.CreateQuerySet(&desc);
        }
        auto encoder = device.CreateCommandEncoder();
        for (u32 i = 0; i < count; ++i)
        {
            PassTimestampWrites timestamps;
            timestamps.querySet = queries;
            timestamps.beginningOfPassWriteIndex = 2*i;
            timestamps.endOfPassWriteIndex = 2*i+1;
            if (queries)
                codec.encodeBlocks(input, cases[i].format); // Warm up the pipeline.
            auto blocks = codec.encodeBlocks(input, cases[i].format, 0, queries ? &timestamps : nullptr);
            auto result = codec.decompress(blocks);
            if (!result)
            {
                std::printf("Codec check failed at %s\n", cases[i].name);
                return;
            }
            encoder.CopyBufferToBuffer(blocks.buffer, 0, read, i*stride, blockBytes);
            TexelCopyTextureInfo from;
            from.texture = result;
            TexelCopyBufferInfo to;
            to.buffer = read;
            to.layout.offset = i*stride + blockBytes;
            to.layout.bytesPerRow = width*8;
            Extent3D size { width, height, 1 };
            encoder.CopyTextureToBuffer(&from, &to, &size);
        }
        if (queries)
        {
            auto times = createBuffer(device, BufferUsage::QueryResolve | BufferUsage::CopySrc, count*16);
            encoder.ResolveQuerySet(queries, 0, count*2, times, 0);
            encoder.CopyBufferToBuffer(times, 0, read, stride*count, count*16);
        }
        auto commands = encoder.Finish();
        device.GetQueue().Submit(1, &commands);
        read.MapAsync(MapMode::Read, 0, bytes, CallbackMode::AllowSpontaneous,
            [src, read, queries](MapAsyncStatus status, StringView)
            {
                if (status != MapAsyncStatus::Success)
                {
                    std::puts("Codec readback failed");
                    return;
                }
                const auto* data = static_cast<const u8*>(read.GetConstMappedRange());
                const auto* times = reinterpret_cast<const u64*>(data + stride*count);
                int failures = 0;
                for (u32 i = 0; i < count; ++i)
                {
                    const TC tc(cases[i].format);
                    u8 packed[blockBytes];
                    const size_t pitch = width/4 * tc.bytes;
                    for (u32 y = 0; y < height/4; ++y)
                        std::memcpy(packed + y*pitch, data + i*stride + y*256, pitch);
                    const bool snorm = cases[i].format == TC::EAC_SIGNED_R11 || cases[i].format == TC::EAC_SIGNED_RG11;
                    image::Bitmap cpu(width, height, snorm ? tc.format : image::Format(64, image::Format::FLOAT16, image::Format::RGBA, 16,16,16,16));
                    const auto* gpu = reinterpret_cast<const float16*>(data + i*stride + blockBytes);
                    auto decoded = tc.decompress(cpu, ConstMemory(packed, pitch * (height/4)));
                    if (!decoded)
                    {
                        std::printf("%s CPU decode failed: %s\n", cases[i].name, decoded.info.c_str());
                        ++failures;
                        continue;
                    }
                    double error = 0, mse = 0;
                    for (u32 p = 0; p < width*height; ++p)
                    {
                        for (int c = 0; c < cases[i].channels; ++c)
                        {
                            const u32 index = 4*p+c;
                            const float value = gpu[index];
                            const float ref = snorm
                                ? reinterpret_cast<const s16*>(cpu.image)[p*cases[i].channels+c] / 32767.0f
                                : float(reinterpret_cast<const float16*>(cpu.image)[index]);
                            error += std::abs(value - ref);
                            const double diff = (snorm ? value * .5 + .5 : value) - src->image[index]/255.0;
                            mse += diff*diff;
                        }
                    }
                    const int samples = width*height*cases[i].channels;
                    error = error * 255 / samples;
                    const double psnr = -10 * std::log10(std::max(mse / samples, 1e-12));
                    const bool ok = error < 2 && psnr > 18;
                    failures += !ok;
                    std::printf("%s  %.1f dB  CPU delta %.3f  ", cases[i].name, psnr, error);
                    if (queries)
                        std::printf("encode %.3f ms  ", double(times[2*i+1]-times[2*i])/1e6);
                    std::puts(ok ? "OK" : "FAIL");
                }
                read.Unmap();
                std::printf("Codec checks: %d failed out of %u\n", failures, count);
            });
    }
}
