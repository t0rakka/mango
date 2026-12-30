/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <cmath>
#include <cstdio>
#include <mango/core/buffer.hpp>
#include <mango/core/crc32.hpp>
#include <mango/core/half.hpp>
#include <mango/image/surface.hpp>
#include <mango/webgpu/texture_decoder.hpp>
#include <mango/webgpu/webgpu.hpp>

namespace hdr_check
{
    using namespace mango;
    using namespace mango::webgpu;

    // Tag a white PNG as BT.2020 with the specified cICP transfer. Max code
    // value represents 10000 nits for PQ and nominal 1000 nits for HLG.
    inline void check(const wgpu::Device& device, TextureDecoder& decoder, u8 transfer, float nits)
    {
        image::Bitmap white(1, 1, image::Format(32, image::Format::UNORM, image::Format::RGBA, 8,8,8,8));
        *white.address<image::Color>(0, 0) = image::Color(255,255,255,255);
        MemoryStream png;
        if (!white.save(png, ".png") || png.size() < 33)
        {
            std::fprintf(stderr, "HDR test PNG encoding failed.\n");
            return;
        }
        u8 chunk[] = { 0,0,0,4, 'c','I','C','P', 9,transfer,0,1, 0,0,0,0 };
        bigEndian::ustore32(chunk + 12, crc32(0, ConstMemory(chunk + 4, 8)));
        Buffer input;
        input.append(png.data(), 33); // signature and IHDR
        input.append(chunk, sizeof(chunk));
        input.append(png.data() + 33, png.size() - 33);
        auto request = decoder.decode(input, ".png", [device, nits](const TextureResult& r)
        {
            using namespace wgpu;
            if (r.status != TextureStatus::Ready || r.info.format != TextureFormat::RGBA16Float)
            {
                std::fprintf(stderr, "HDR texture conversion failed.\n");
                return;
            }
            auto read = createBuffer(device, BufferUsage::MapRead | BufferUsage::CopyDst, 8);
            auto encoder = device.CreateCommandEncoder();
            TexelCopyTextureInfo src;
            src.texture = r.image;
            TexelCopyBufferInfo dst;
            dst.buffer = read;
            Extent3D size { 1, 1, 1 };
            encoder.CopyTextureToBuffer(&src, &dst, &size);
            auto commands = encoder.Finish();
            device.GetQueue().Submit(1, &commands);
            read.MapAsync(MapMode::Read, 0, 8, CallbackMode::AllowSpontaneous,
                [read, nits](MapAsyncStatus status, StringView)
                {
                    bool ok = status == MapAsyncStatus::Success;
                    if (ok)
                    {
                        auto p = static_cast<const float16*>(read.GetConstMappedRange());
                        for (int c = 0; c < 3; ++c)
                            ok &= std::abs(float(p[c]) * 203 / nits - 1) < .003f;
                        ok &= float(p[3]) == 1;
                        read.Unmap();
                    }
                    if (!ok)
                        std::fprintf(stderr, "HDR white level mismatch at %.0f nits.\n", nits);
                    else
                        std::printf("HDR white level %.0f nits passed\n", nits);
                });
        }, TextureDecodePath::Compute, TextureMipmapMode::Clamp);
        if (!request)
            std::fprintf(stderr, "HDR request failed: %s\n", request.error.c_str());
    }
}
