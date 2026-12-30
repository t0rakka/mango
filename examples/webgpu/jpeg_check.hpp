/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#ifdef MANGO_CHECK_ICC
#include <lcms2.h>
#include <mango/image/color.hpp>
#endif
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mango/core/buffer.hpp>
#include <mango/filesystem/file.hpp>
#include <mango/image/surface.hpp>
#include <mango/webgpu/webgpu.hpp>
#include <mango/webgpu/texture_decoder.hpp>

namespace jpeg_check
{
    using namespace mango;
    using namespace mango::webgpu;

    // Compare the actual texture bytes before filtering, presentation or scaling.
    struct Check : std::enable_shared_from_this<Check>
    {
        wgpu::Device device;
        unsigned pending = 1; // Keep the batch open during synchronous rejections.
        unsigned failures = 0;

        void finish(bool ok)
        {
            failures += !ok;
            if (--pending == 0)
                std::printf("JPEG checks: %u failed\n", failures);
        }

        void compare(const char* name, const wgpu::Texture& texture, const std::shared_ptr<image::Bitmap>& reference)
        {
            const u32 pitch = (reference->width*4 + 255) & ~255u;
            const size_t size = pitch * reference->height;
            auto buffer = createBuffer(device, wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::MapRead, size);
            wgpu::TexelCopyTextureInfo src;
            src.texture = texture;
            wgpu::TexelCopyBufferInfo dst;
            dst.buffer = buffer;
            dst.layout.bytesPerRow = pitch;
            wgpu::Extent3D extent { u32(reference->width), u32(reference->height), 1 };
            auto encoder = device.CreateCommandEncoder();
            encoder.CopyTextureToBuffer(&src, &dst, &extent);
            auto commands = encoder.Finish();
            device.GetQueue().Submit(1, &commands);
            buffer.MapAsync(wgpu::MapMode::Read, 0, size, wgpu::CallbackMode::AllowSpontaneous,
                [self = shared_from_this(), name, buffer, reference, size, pitch](wgpu::MapAsyncStatus result, wgpu::StringView)
                {
                    if (result != wgpu::MapAsyncStatus::Success)
                    {
                        self->finish(false);
                        return;
                    }
                    auto pixels = static_cast<const u8*>(buffer.GetConstMappedRange(0, size));
                    int peak = 0;
                    u64 sum = 0;
                    for (int y = 0; y < reference->height; ++y)
                    {
                        auto row = reference->address(0, y);
                        for (int x = 0; x < reference->width * 4; ++x)
                        {
                            int diff = std::abs(int(pixels[y*pitch+x]) - row[x]);
                            peak = std::max(peak, diff);
                            sum += diff;
                        }
                    }
                    buffer.Unmap();
                    std::printf("%s: peak %d, mean %.3f\n", name, peak,
                        double(sum) / (reference->width * reference->height * 4));
                    // Vulkan and the scalar decoder round YCbCr conversion differently.
                    self->finish(peak <= 2);
                });
        }

        void add(TextureDecoder& decoder, const char* name, ConstMemory input, bool fallback = false,
                 TextureMipmapMode mipmaps = TextureMipmapMode::None)
        {
            ++pending;
            image::ImageDecodeOptions options;
            options.simd = false;
            options.multithread = false;
            image::Format format(32, image::Format::UNORM, image::Format::RGBA, 8, 8, 8, 8);
            auto reference = std::make_shared<image::Bitmap>(input, ".jpg", format, options);
            const u32 levels = mipmaps == TextureMipmapMode::None ? 1 :
                textureLevelCount(reference->width, reference->height);
            auto request = decoder.decode(input, ".jpg",
                [self = shared_from_this(), reference, name, fallback, levels](const TextureResult& r)
            {
                if (r.status != TextureStatus::Ready || (r.path == TextureDecodePath::Cpu) != fallback)
                {
                    std::printf("%s: unexpected result %s %s\n", name, r.error.c_str(), r.fallback.c_str());
                    self->finish(false);
                }
                else if (r.info.levels != levels || r.image.GetMipLevelCount() != levels)
                {
                    std::printf("%s: expected %u mip levels\n", name, levels);
                    self->finish(false);
                }
                else if (fallback)
                {
                    std::printf("%s: CPU fallback (%s)\n", name, r.fallback.c_str());
                    self->finish(true);
                }
                else
                    self->compare(name, r.image, reference);
            }, TextureDecodePath::Compute, mipmaps);
            if (!request)
                finish(false);
            else if (request.info.levels != levels)
                ++failures;
        }

        void run(TextureDecoder& decoder)
        {
            add(decoder, "4:4:4", filesystem::File("conquer.jpg"));
            add(decoder, "gray", filesystem::File("gray_huff_seq_rst0.jpg"));
            add(decoder, "4:2:0 + mips", filesystem::File("color_huff_seq_rst0.jpg"),
                false, TextureMipmapMode::Clamp);
            add(decoder, "progressive + mips", filesystem::File("color_huff_prog_rst0.jpg"),
                true, TextureMipmapMode::Clamp);
            add(decoder, "partial-row restart", filesystem::File("color_huff_seq_rst1.jpg"), true);

            // Odd extents, multiple restart segments, and more than one DC tile.
            image::Bitmap test(353, 273, image::Format(24, image::Format::UNORM, image::Format::RGB, 8, 8, 8));
            for (int y = 0; y < test.height; ++y)
            {
                auto p = test.address(0, y);
                for (int x = 0; x < test.width; ++x)
                {
                    *p++ = u8(x*7);
                    *p++ = u8(y*3);
                    *p++ = u8(x+y);
                }
            }
            for (auto mode : { image::SubSampling::MCU_16x8, image::SubSampling::MCU_8x16, image::SubSampling::MCU_16x16 })
            {
                MemoryStream bytes;
                image::ImageEncodeOptions opts;
                opts.multithread = false;
                opts.subsampling = mode;
                if (!test.save(bytes, ".jpg", opts))
                {
                    ++failures;
                    continue;
                }
                add(decoder, mode == image::SubSampling::MCU_16x8 ? "restart 4:2:2" :
                             mode == image::SubSampling::MCU_8x16 ? "restart 4:4:0" : "restart 4:2:0", bytes);
            }
#ifdef MANGO_CHECK_ICC
            testProfile(decoder, false);
            testProfile(decoder, true);
#endif
            finish(true);
        }

#ifdef MANGO_CHECK_ICC
        void testProfile(TextureDecoder& decoder, bool gray)
        {
            // Linear sRGB mid-gray should become roughly 137 after the transfer curve.
            cmsCIExyY white { .3127, .329, 1 };
            cmsCIExyYTRIPLE primaries { { .64, .33, 1 }, { .30, .60, 1 }, { .15, .06, 1 } };
            auto curve = cmsBuildGamma(nullptr, 1);
            cmsToneCurve* curves[] = { curve, curve, curve };
            auto profile = gray ? cmsCreateGrayProfile(&white, curve) : cmsCreateRGBProfile(&white, &primaries, curves);
            cmsFreeToneCurve(curve);
            if (!profile)
            {
                ++failures;
                return;
            }
            cmsUInt32Number size = 0;
            cmsSaveProfileToMem(profile, nullptr, &size);
            Buffer icc(size);
            cmsSaveProfileToMem(profile, icc.data(), &size);
            cmsCloseProfile(profile);
            image::Bitmap test(353, 273, gray ? image::LuminanceFormat(8, image::Format::UNORM, 8, 0)
                                              : image::Format(24, image::Format::UNORM, image::Format::RGB, 8,8,8));
            for (int y = 0; y < test.height; ++y)
                std::fill_n(test.address(0, y), test.width * test.format.bytes(), 64);
            MemoryStream bytes;
            image::ImageEncodeOptions opts;
            opts.multithread = false;
            opts.icc = icc;
            if (test.save(bytes, ".jpg", opts))
            {
                auto reference = std::make_shared<image::Bitmap>(bytes, ".jpg",
                    image::Format(32, image::Format::UNORM, image::Format::RGBA, 8,8,8,8));
                if (!image::transformToSRGB(*reference, icc) || std::abs(int(reference->image[0])-137) > 1)
                    ++failures;
                for (auto path : { TextureDecodePath::Cpu, TextureDecodePath::Compute })
                {
                    if (gray && path == TextureDecodePath::Cpu)
                        continue;
                    ++pending;
                    auto request = decoder.decode(bytes, ".jpg",
                        [self = shared_from_this(), reference, path, gray](const TextureResult& r)
                    {
                        if (r.status != TextureStatus::Ready || !r.icc_applied || r.icc_compute == gray ||
                            r.path != (gray ? TextureDecodePath::Cpu : path) || r.image.GetMipLevelCount() != textureLevelCount(353, 273))
                            self->finish(false);
                        else
                            self->compare(gray ? "Gray ICC fallback" : path == TextureDecodePath::Cpu ? "CPU JPEG + ICC" : "GPU JPEG + ICC",
                                          r.image, reference);
                    }, path, TextureMipmapMode::Clamp);
                    if (!request)
                        finish(false);
                }
            }
            else
                ++failures;
        }
#endif
    };
}
