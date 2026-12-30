/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <algorithm>
#include <cmath>
#include <memory>
#include <mango/core/half.hpp>
#include <cstdio>
#include <mango/image/surface.hpp>
#include <mango/webgpu/texture_compressor.hpp>
#include <mango/webgpu/texture_decoder.hpp>
#include <mango/webgpu/webgpu.hpp>

namespace bc_check
{
    using namespace mango;
    using namespace mango::webgpu;
    using TC = image::TextureCompression;
    using TF = wgpu::TextureFormat;

    inline bool selection()
    {
        TextureCapabilities caps;
        image::ImageHeader h;
        h.width = 12;
        h.height = 8;
        h.supercompression = image::SUPERCOMPRESS_BASISU_UASTC | image::SUPERCOMPRESS_BC7_UNORM |
            image::SUPERCOMPRESS_ASTC_RGBA_4x4 | image::SUPERCOMPRESS_ETC2_RGBA;
        if (caps.select(h) || caps.canEncode(TC::BC7_UNORM))
            return false;
        caps.etc2 = true;
        if (caps.select(h).format != TF::ETC2RGBA8UnormSrgb ||
            caps.preferredEncoding(TF::RGBA8UnormSrgb) != TC::ETC2_SRGB_ALPHA8 ||
            !caps.canEncode(TC::EAC_SIGNED_RG11) || caps.canEncode(TC::ASTC_UNORM_4x4))
            return false;
        caps.astc = true;
        if (caps.select(h).format != TF::ASTC4x4UnormSrgb ||
            caps.preferredEncoding(TF::RGBA8Unorm) != TC::ASTC_UNORM_4x4 ||
            !caps.canEncode(TC::ASTC_SRGB_4x4) || caps.canEncode(TC::ASTC_UNORM_6x6))
            return false;
        caps.bc = true;
        if (caps.select(h).format != TF::BC7RGBAUnormSrgb || caps.canEncode(TC::BC6H_SF16))
            return false;
        h.supercompression = 0;
        h.compression = TC::BC5_SNORM;
        if (caps.select(h).format != TF::BC5RGSnorm || caps.canEncode(h.compression))
            return false;
        h.compression = TC::NONE;
        h.linear = true;
        h.supercompression = image::SUPERCOMPRESS_BASISU_UASTC_HDR | image::SUPERCOMPRESS_BC6H_UF16;
        if (caps.select(h).format != TF::BC6HRGBUfloat)
            return false;
        h.width = 11;
        if (caps.select(h))
            return false;
        h.width = 12;
        h.block_transform = true;
        return !caps.select(h);
    }

    // Minimal 4x4 BC1 KTX2. Red, green and blue cannot result from downsampling
    // the red base. All three physical extents occupy one block.
    inline void sourceLevels(const wgpu::Device& device, TextureDecoder& decoder, TextureDecodePath path)
    {
        using namespace wgpu;
        u8 file[176] = { 0xab, 'K', 'T', 'X', ' ', '2', '0', 0xbb, 13, 10, 26, 10 };
        file[12] = 131; // VK_FORMAT_BC1_RGB_UNORM_BLOCK
        file[16] = file[36] = 1;
        file[20] = file[24] = 4;
        file[40] = 3;
        static constexpr u16 colors[] = { 0xf800, 0x07e0, 0x001f };
        for (u32 level = 0; level < 3; ++level)
        {
            u8* entry = file + 80 + level * 24;
            entry[0] = u8(168 - 8 * level);
            entry[8] = entry[16] = 8;
            littleEndian::ustore16(file + entry[0], colors[level]);
        }

        const bool expanded = path == TextureDecodePath::Decompress;
        const bool blocks = path == TextureDecodePath::Blocks && TextureCapabilities(device).bc;
        auto request = decoder.decode(ConstMemory(file, sizeof(file)), ".ktx2", [device, blocks, expanded](const TextureResult& result)
        {
            if (result.status != TextureStatus::Ready || result.info.levels != 3 ||
                (expanded && result.path != TextureDecodePath::Decompress) ||
                result.image.GetMipLevelCount() != 3 || (result.path == TextureDecodePath::Blocks) != blocks)
            {
                std::printf("KTX2 source levels failed: %s %s\n", result.error.c_str(), result.fallback.c_str());
                return;
            }

            auto read = createBuffer(device, BufferUsage::CopyDst | BufferUsage::MapRead, 24);
            auto encoder = device.CreateCommandEncoder();
            TexelCopyTextureInfo src;
            src.texture = result.image;
            TexelCopyBufferInfo dst;
            dst.buffer = read;
            const u32 side = blocks ? 4 : 1;
            const Extent3D size { side, side, 1 };
            for (u32 level = 0; level < 3; ++level)
            {
                src.mipLevel = level;
                dst.layout.offset = level * 8;
                encoder.CopyTextureToBuffer(&src, &dst, &size);
            }
            auto commands = encoder.Finish();
            device.GetQueue().Submit(1, &commands);
            read.MapAsync(MapMode::Read, 0, 24, CallbackMode::AllowSpontaneous,
                [read, blocks, expanded](MapAsyncStatus status, StringView)
                {
                    bool ok = status == MapAsyncStatus::Success;
                    if (ok)
                    {
                        const auto* data = static_cast<const u8*>(read.GetConstMappedRange());
                        for (u32 level = 0; level < 3; ++level, data += 8)
                            ok &= blocks ? littleEndian::uload16(data) == colors[level]
                                         : expanded ? littleEndian::uload64(data) == (0x3c00000000000000ull | (0x3c00ull << (16 * level)))
                                         : littleEndian::uload32(data) == (0xff000000u | (255u << (8 * level)));
                        read.Unmap();
                    }
                    std::printf("KTX2 source levels (%s): %s\n", blocks ? "blocks" : expanded ? "compute" : "pixels", ok ? "passed" : "failed");
                });
        }, path, TextureMipmapMode::Source);
        if (!request || request.info.levels != 3)
            std::printf("KTX2 source level count failed: %s\n", request.error.c_str());
    }

    // Sample the compressed results through WebGPU's own decoder. A 12x8
    // image exercises two padded rows and a partially occupied workgroup.
    inline void run(const wgpu::Device& device, TextureCompressor& compressor)
    {
        using namespace wgpu;
        if (!selection())
        {
            std::puts("BC target selection failed");
            return;
        }
        if (!TextureCapabilities(device).bc)
        {
            std::puts("BC target selection passed, BC sampling unavailable");
            return;
        }

        static constexpr u32 formats[] = {
            TC::BC1_UNORM, TC::BC1_UNORM_SRGB, TC::BC1_UNORM_ALPHA, TC::BC1_UNORM_ALPHA_SRGB,
            TC::BC2_UNORM, TC::BC2_UNORM_SRGB, TC::BC3_UNORM, TC::BC3_UNORM_SRGB,
            TC::BC4_UNORM, TC::BC5_UNORM, TC::BC6H_UF16, TC::BC7_UNORM, TC::BC7_UNORM_SRGB
        };
        static constexpr size_t stride = (12*8 + 3)*4*sizeof(float);
        static constexpr size_t bytes = std::size(formats)*stride;
        auto read = createBuffer(device, BufferUsage::CopyDst | BufferUsage::MapRead, bytes);
        auto out = createBuffer(device, BufferUsage::Storage | BufferUsage::CopySrc, stride);
        ComputePipelineDescriptor desc;
        desc.compute.module = createShader(device, R"(
            @group(0) @binding(0) var tex: texture_2d<f32>;
            @group(0) @binding(1) var<storage, read_write> samples: array<vec4f>;
            @compute @workgroup_size(12,8)
            fn check(@builtin(local_invocation_id) id: vec3u) {
                samples[id.y*12u+id.x] = textureLoad(tex,id.xy,0);
                // Probe the last logical texel of each padded level.
                if id.y == 0u && id.x < 3u {
                    let level = id.x + 1u;
                    samples[96u + id.x] = textureLoad(tex, textureDimensions(tex, level) - 1u, level);
                }
            }
        )");
        desc.compute.entryPoint = "check";
        auto pipeline = device.CreateComputePipeline(&desc);
        auto reference = std::make_shared<image::Bitmap>(12,8,
            image::Format(32, image::Format::UNORM, image::Format::RGBA, 8,8,8,8));
        for (u32 y = 0; y < 8; ++y)
        {
            for (u32 x = 0; x < 12; ++x)
            {
                auto p = reference->address(x,y);
                p[0] = (x+y)%2 ? 255 : 0;
                p[1] = 255-p[0];
                p[2] = (x/4+y/4)*80;
                p[3] = p[0];
            }
        }
        auto input = createTexture(device, *reference, TF::RGBA8Unorm, TextureMipmapMode::Clamp);
        image::Bitmap hdr(12, 8, image::Format(64, image::Format::FLOAT16, image::Format::RGBA, 16,16,16,16));
        for (int i = 0; i < 96; ++i)
        {
            auto src = reference->address(i%12, i/12);
            auto dst = reinterpret_cast<float16*>(hdr.address(i%12, i/12));
            for (int c = 0; c < 3; ++c)
                dst[c] = src[c] * (4.0f / 255.0f);
            dst[3] = 1.0f;
        }
        auto hdrInput = createTexture(device, hdr, TF::RGBA16Float, TextureMipmapMode::Clamp);
        for (size_t n = 0; n < std::size(formats); ++n)
        {
            auto texture = compressor.compress(formats[n] == TC::BC6H_UF16 ? hdrInput : input, formats[n]);
            if (!texture || texture.GetMipLevelCount() != 4 ||
                texture.GetFormat() != TextureCapabilities(device).blockFormat(formats[n]))
            {
                std::printf("BC output format failed at %zu\n", n);
                return;
            }
            BindGroupEntry bindings[2];
            bindings[0].binding = 0;
            bindings[0].textureView = texture.CreateView();
            bindings[1].binding = 1;
            bindings[1].buffer = out;
            BindGroupDescriptor group;
            group.layout = pipeline.GetBindGroupLayout(0);
            group.entryCount = 2;
            group.entries = bindings;
            auto encoder = device.CreateCommandEncoder();
            auto pass = encoder.BeginComputePass();
            pass.SetPipeline(pipeline);
            pass.SetBindGroup(0,device.CreateBindGroup(&group));
            pass.DispatchWorkgroups(1);
            pass.End();
            encoder.CopyBufferToBuffer(out,0,read,n*stride,stride);
            auto commands = encoder.Finish();
            device.GetQueue().Submit(1,&commands);
        }
        read.MapAsync(MapMode::Read,0,bytes,CallbackMode::AllowSpontaneous,
            [read, reference](MapAsyncStatus status, StringView)
            {
                if (status != MapAsyncStatus::Success)
                {
                    std::puts("BC readback failed");
                    return;
                }
                auto src = static_cast<const float*>(read.GetConstMappedRange(0,bytes));
                unsigned failures = 0;
                for (u32 fmt : formats)
                {
                    float peak = 0;
                    const bool punch = fmt == TC::BC1_UNORM_ALPHA || fmt == TC::BC1_UNORM_ALPHA_SRGB;
                    const bool opaque = fmt == TC::BC1_UNORM || fmt == TC::BC1_UNORM_SRGB ||
                        fmt == TC::BC4_UNORM || fmt == TC::BC5_UNORM || fmt == TC::BC6H_UF16;
                    for (int i = 0; i < 96; ++i)
                    {
                        auto p = reference->address(i%12,i/12);
                        for (int c = 0; c < 4; ++c)
                        {
                            float expected = p[c]/255.0f;
                            if ((punch && !p[3]) || (fmt == TC::BC4_UNORM && c > 0) || (fmt == TC::BC5_UNORM && c > 1))
                                expected = 0;
                            if (opaque && c == 3)
                                expected = 1;
                            float v = *src++;
                            if (fmt == TC::BC6H_UF16 && c < 3)
                                v *= 0.25f;
                            peak = std::isfinite(v) ? std::max(peak, std::abs(v-expected)) : 1;
                        }
                    }
                    // Each reduced level averages the red checkerboard.
                    // BC1 punch-through may quantize half alpha to transparent.
                    for (int level = 1; level < 4; ++level, src += 4)
                    {
                        if (punch && src[3] == 0)
                            continue;
                        const float r = fmt == TC::BC6H_UF16 ? src[0] * 0.25f : src[0];
                        peak = std::isfinite(r) ? std::max(peak, std::abs(r - 0.5f)) : 1;
                    }
                    if (peak > 0.045f)
                    {
                        std::printf("BC format %x peak error %.4f\n",fmt,peak);
                        ++failures;
                    }
                }
                read.Unmap();
                std::puts("Checked mip levels 12x8, 6x4, 3x2 and 1x1");
                std::printf("BC checks: %u failed out of %zu\n",failures,std::size(formats));
            });
    }
}
