/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <atomic>
#include <list>
#include <vector>
#include <emscripten/promise.h>
#if defined(__EMSCRIPTEN_PTHREADS__)
#include <emscripten/proxying.h>
#include <pthread.h>
#endif
#include <mango/core/buffer.hpp>
#include <mango/core/thread.hpp>
#include <mango/core/timer.hpp>
#include <mango/image/surface.hpp>
#include <mango/webgpu/texture_decoder.hpp>
#include <mango/webgpu/webgpu.hpp>
#include <mango/webgpu/texture_compressor.hpp>
#include "jpeg_compute.hpp"
#include "mipmap.hpp"
#include "icc.hpp"

namespace mango::webgpu
{
    namespace
    {
        const image::Format rgba(32, image::Format::UNORM, image::Format::RGBA, 8, 8, 8, 8);

        const image::Format rgba16(64, image::Format::UNORM, image::Format::RGBA, 16, 16, 16, 16);
        const image::Format rgba16f(64, image::Format::FLOAT16, image::Format::RGBA, 16, 16, 16, 16);

        const image::Format& pixelFormat(wgpu::TextureFormat format)
        {
            return format == wgpu::TextureFormat::RGBA16Float ? rgba16f : rgba;
        }

        bool supported(wgpu::TextureFormat format)
        {
            return format == wgpu::TextureFormat::RGBA16Float ||
                   format == wgpu::TextureFormat::RGBA8Unorm ||
                   format == wgpu::TextureFormat::RGBA8UnormSrgb;
        }

        bool fits(const wgpu::Device& device, int width, int height)
        {
            wgpu::Limits limits;
            return device && width > 0 && height > 0 &&
                   device.GetLimits(&limits) == wgpu::Status::Success &&
                   u32(width) <= limits.maxTextureDimension2D &&
                   u32(height) <= limits.maxTextureDimension2D &&
                   u64(width) * height * 4 <= SIZE_MAX;
        }
    }

    static bool uploadLevel(const wgpu::Queue& queue, const wgpu::Texture& texture,
                       const image::Surface& source, u32 x, u32 y, u32 level)
    {
        if (!queue || !texture || !source.image || source.width <= 0 || source.height <= 0 ||
            !source.format.bytes() || (source.format.isIndexed() && !source.palette) ||
            !supported(texture.GetFormat()) || texture.GetDimension() != wgpu::TextureDimension::e2D ||
            texture.GetSampleCount() != 1 || !(texture.GetUsage() & wgpu::TextureUsage::CopyDst) ||
            level >= texture.GetMipLevelCount() ||
            u64(x) + source.width > std::max(1u, texture.GetWidth() >> level) ||
            u64(y) + source.height > std::max(1u, texture.GetHeight() >> level))
            return false;

        // A flipped Surface represents a negative row step in its unsigned stride.
        const size_t pitch = std::min(source.stride, size_t(0) - source.stride);
        if (pitch < size_t(source.width) * source.format.bytes())
            return false;

        const auto& pixels = pixelFormat(texture.GetFormat());
        if (source.format != pixels || source.stride != pitch || pitch > UINT32_MAX)
        {
            image::Bitmap packed(source, pixels);
            return uploadLevel(queue, texture, packed, x, y, level);
        }

        // WriteTexture accepts unaligned rows. A subview need not have padding
        // after its last pixel, so do not pass stride * height as the byte count.
        const u64 bytes = u64(source.height - 1) * pitch + u64(source.width) * pixels.bytes();
        if (bytes > SIZE_MAX)
            return false;

        wgpu::TexelCopyTextureInfo dest;
        dest.texture = texture;
        dest.mipLevel = level;
        dest.origin = { x, y, 0 };
        wgpu::TexelCopyBufferLayout layout;
        layout.bytesPerRow = u32(pitch);
        wgpu::Extent3D size { u32(source.width), u32(source.height), 1 };
        queue.WriteTexture(&dest, source.image, size_t(bytes), &layout, &size);
        return true;
    }

    bool uploadTexture(const wgpu::Queue& queue, const wgpu::Texture& texture,
                       const image::Surface& source, u32 x, u32 y)
    {
        return uploadLevel(queue, texture, source, x, y, 0);
    }

    static wgpu::Texture createTexture(const wgpu::Device& device, const image::Surface& source,
                                       wgpu::TextureFormat format, TextureMipmapMode mipmaps,
                                       detail::MipGenerator& generator)
    {
        if (!supported(format) || !fits(device, source.width, source.height))
            return {};

        wgpu::TextureDescriptor desc;
        desc.size = { u32(source.width), u32(source.height), 1 };
        desc.format = format;
        desc.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
        if (mipmaps == TextureMipmapMode::Clamp || mipmaps == TextureMipmapMode::Tile)
        {
            desc.mipLevelCount = textureLevelCount(desc.size.width, desc.size.height);
            desc.usage |= wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::CopySrc;
        }
        auto texture = device.CreateTexture(&desc);
        if (!uploadTexture(device.GetQueue(), texture, source))
            return {};
        if (desc.mipLevelCount > 1)
        {
            auto encoder = device.CreateCommandEncoder();
            generator.encode(device, encoder, texture, mipmaps);
            auto commands = encoder.Finish();
            device.GetQueue().Submit(1, &commands);
        }
        return texture;
    }

    wgpu::Texture createTexture(const wgpu::Device& device, const image::Surface& source,
                                wgpu::TextureFormat format, TextureMipmapMode mipmaps)
    {
        detail::MipGenerator generator;
        return createTexture(device, source, format, mipmaps, generator);
    }

    struct TextureDecoder::Impl : std::enable_shared_from_this<TextureDecoder::Impl>
    {
        struct Job
        {
            Buffer input;
            image::ImageDecoder decoder;
            Callback callback;
            TextureResult result;
            std::vector<std::unique_ptr<image::Bitmap>> bitmaps;
            BlockTarget target;
            bool decompress = false;
            bool srgbBlocks = false;
            bool cpuProfile = false;
            bool linearize = false;
            std::unique_ptr<image::detail::IccTable> profile;
            TextureMipmapMode mipmaps = TextureMipmapMode::None;
            std::vector<ConstMemory> blocks;
            std::vector<std::unique_ptr<Buffer>> savedBlocks;
            std::unique_ptr<detail::JpegScan> scan;
            std::shared_ptr<detail::JpegTicket> ticket;
            std::atomic<bool> cancelled { false };
            std::atomic<bool> done { false };
            bool inlineScan = false;

            Job(ConstMemory memory, const std::string& filename, Callback callback)
                : input(memory), decoder(input, filename), callback(std::move(callback))
            {
            }

            bool prepareScan()
            {
                Timer timer;
                bool ok = scan->prepare(input, result.info, result.fallback);
                result.prepare_us = timer.us();
                if (!ok)
                    scan.reset();
                return ok;
            }

            bool prepareBlocks()
            {
                Timer timer;
                image::ImageDecodeOptions options;
                options.compression = target.compression;
                const image::TextureCompression tc(target.compression);
                const u32 count = mipmaps == TextureMipmapMode::None ? result.info.levels : 1;
                for (u32 level = 0; level < count; ++level)
                {
                    if (cancelled)
                        return true;
                    auto data = decoder.memory(level, 0, 0, options);
                    const u64 bytes = tc.getBlockBytes(std::max(1u, result.info.width >> level),
                                                       std::max(1u, result.info.height >> level));
                    if (!validBlocks(data, bytes))
                    {
                        blocks.clear();
                        savedBlocks.clear();
                        return false;
                    }
                    data.size = size_t(bytes);
                    // A subsequent memory() call can replace the transcoder's scratch buffer.
                    if (level + 1 < result.info.levels)
                    {
                        savedBlocks.push_back(std::make_unique<Buffer>(data));
                        data = *savedBlocks.back();
                    }
                    blocks.push_back(data);
                }
                result.prepare_us = timer.us();
                return true;
            }

            bool validBlocks(ConstMemory data, u64 bytes)
            {
                if (!data.address || data.size < bytes)
                {
                    result.fallback = "compressed level unavailable";
                    return false;
                }
                // WebGPU has only the RGBA interpretation of BC1. Selector
                // three in a three-color RGB block must stay opaque black.
                using TC = image::TextureCompression;
                if (!decompress && (target.compression == TC::BC1_UNORM || target.compression == TC::BC1_UNORM_SRGB))
                {
                    for (size_t i = 0; i < bytes; i += 8)
                    {
                        const u8* b = data.address + i;
                        if (littleEndian::uload16(b) <= littleEndian::uload16(b+2))
                        {
                            u32 selectors = littleEndian::uload32(b+4);
                            if (selectors & (selectors >> 1) & 0x55555555u)
                            {
                                result.fallback = "opaque BC1 black selector";
                                return false;
                            }
                        }
                    }
                }
                return true;
            }

            bool expand(const wgpu::Device& device, TextureCompressor& codec, detail::MipGenerator& generator)
            {
                using namespace wgpu;
                using TC = image::TextureCompression;
                const TC tc(target.compression);
                TextureDescriptor desc;
                desc.size = { result.info.width, result.info.height, 1 };
                desc.format = TextureFormat::RGBA16Float;
                desc.mipLevelCount = result.info.levels;
                desc.usage = TextureUsage::StorageBinding | TextureUsage::TextureBinding | TextureUsage::CopySrc;
                if (mipmaps != TextureMipmapMode::None)
                    desc.usage |= TextureUsage::RenderAttachment;
                auto output = device.CreateTexture(&desc);
                auto encoder = device.CreateCommandEncoder();
                for (u32 i = 0; i < blocks.size(); ++i)
                {
                    const u32 w = std::max(1u, result.info.width >> i);
                    const u32 h = std::max(1u, result.info.height >> i);
                    auto data = createBuffer(device, BufferUsage::Storage, blocks[i].size, blocks[i].address);
                    BlockBuffer block { data, target.compression, w, h, u32(tc.getBlocksX(w) * tc.bytes) };
                    if (!codec.decodeBlocks(encoder, block, output, i, srgbBlocks))
                        return false;
                }
                if (mipmaps != TextureMipmapMode::None && result.info.levels > 1)
                    generator.encode(device, encoder, output, mipmaps);
                auto commands = encoder.Finish();
                device.GetQueue().Submit(1, &commands);
                result.image = output;
                result.info.format = desc.format;
                result.compression = target.compression;
                result.path = TextureDecodePath::Decompress;
                result.status = TextureStatus::Ready;
                return true;
            }

            void uploadBlocks(const wgpu::Device& device)
            {
                Timer timer;
                const image::TextureCompression tc(target.compression);
                wgpu::TextureDescriptor desc;
                desc.size = { result.info.width, result.info.height, 1 };
                desc.format = target.format;
                desc.mipLevelCount = result.info.levels;
                desc.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst | wgpu::TextureUsage::CopySrc;
                result.image = device.CreateTexture(&desc);
                wgpu::TexelCopyTextureInfo dst;
                dst.texture = result.image;
                for (u32 level = 0; level < blocks.size(); ++level)
                {
                    dst.mipLevel = level;
                    const u32 bx = tc.getBlocksX(std::max(1u, result.info.width >> level));
                    const u32 by = tc.getBlocksY(std::max(1u, result.info.height >> level));
                    wgpu::TexelCopyBufferLayout layout;
                    layout.bytesPerRow = bx * tc.bytes;
                    const wgpu::Extent3D size { bx * tc.width, by * tc.height, 1 };
                    device.GetQueue().WriteTexture(&dst, blocks[level].address, blocks[level].size, &layout, &size);
                }
                result.info.format = target.format;
                result.compression = target.compression;
                result.path = TextureDecodePath::Blocks;
                result.status = TextureStatus::Ready;
                result.upload_us = timer.us();
            }

            wgpu::Texture uploadPixels(const wgpu::Device& device, detail::MipGenerator& generator)
            {
                const auto format = profile ? wgpu::TextureFormat::RGBA8Unorm : result.info.format;
                if (bitmaps.size() == 1)
                    return createTexture(device, *bitmaps.front(), format,
                                         profile ? TextureMipmapMode::None : mipmaps, generator);

                wgpu::TextureDescriptor desc;
                desc.size = { result.info.width, result.info.height, 1 };
                desc.format = format;
                desc.mipLevelCount = result.info.levels;
                desc.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst | wgpu::TextureUsage::CopySrc;
                auto texture = device.CreateTexture(&desc);
                for (u32 level = 0; level < bitmaps.size(); ++level)
                    if (!uploadLevel(device.GetQueue(), texture, *bitmaps[level], 0, 0, level))
                        return {};
                return texture;
            }

            void run()
            {
                if (cancelled || (scan && prepareScan()) || (target && prepareBlocks()))
                    return;

                Timer timer;
                const auto& info = result.info;
                image::ImageDecodeOptions options;
                options.multithread = false; // parallelize requests, not nested codec work
                const u32 count = mipmaps == TextureMipmapMode::None ? info.levels : 1;
                const auto header = decoder.header();
                const auto& layout = linearize && !header.format.isFloat() ? rgba16 : pixelFormat(info.format);
                for (u32 level = 0; level < count && !cancelled; ++level)
                {
                    auto bitmap = std::make_unique<image::Bitmap>(std::max(1u, info.width >> level),
                        std::max(1u, info.height >> level), layout);
                    auto status = decoder.decode(*bitmap, options, level);
                    if (!status)
                    {
                        bitmaps.clear();
                        result.error = status.info;
                        break;
                    }
                    if (cpuProfile)
                    {
                        // CMYK JPEG may have consumed the profile during decode.
                        auto icc = decoder.icc();
                        if (icc.size && !image::transformToSRGB(*bitmap, icc, header.premultiplied))
                        {
                            result.error = "Unable to apply embedded ICC profile.";
                            bitmaps.clear();
                            return;
                        }
                        result.icc_applied = true;
                    }
                    if (linearize)
                    {
                        auto color = header.color;
                        if (result.icc_applied)
                        {
                            color = {};
                            color.transfer = image::TransferFunction::sRGB;
                        }
                        auto linear = std::make_unique<image::Bitmap>(bitmap->width, bitmap->height, rgba16f);
                        image::linearize(*linear, *bitmap, color);
                        bitmap = std::move(linear);
                    }
                    bitmaps.push_back(std::move(bitmap));
                }
                result.decode_us = timer.us();
            }
        };

        wgpu::Device device;
        detail::JpegCompute compute;
        detail::IccCompute icc;
        std::unique_ptr<TextureCompressor> codec;
        detail::MipGenerator generator;
        TextureCapabilities capabilities;
        Handle next = 1;
        std::list<std::unique_ptr<Job>> jobs;
        ConcurrentQueue workers { "webgpu.textures" };
        bool closing = false;

        Scheduling scheduling = Scheduling::Manual;
#if defined(__EMSCRIPTEN_PTHREADS__)
        pthread_t owner = pthread_self();
#endif

        void process();

        // Post one turn per completed stage. A weak reference lets destruction
        // cancel jobs even when the browser still has events queued for them.
        void wake()
        {
            if (scheduling == Scheduling::Manual)
                return;
#if defined(__EMSCRIPTEN_PTHREADS__)
            if (!pthread_equal(owner, pthread_self()))
            {
                static emscripten::ProxyingQueue events;
                events.proxyAsync(owner, [weak = weak_from_this()]
                {
                    if (auto self = weak.lock(); self && !self->closing)
                        self->process();
                });
                return;
            }
#endif
            // A resolved promise runs after the current browser callback
            // returns, without waiting for another animation frame.
            auto ready = emscripten_promise_create();
            auto turn = emscripten_promise_then(ready, [](void**, void* data, void*)
            {
                std::unique_ptr<std::weak_ptr<Impl>> weak(static_cast<std::weak_ptr<Impl>*>(data));
                if (auto self = weak->lock(); self && !self->closing)
                    self->process();
                return EM_PROMISE_FULFILL;
            }, nullptr, new std::weak_ptr<Impl>(weak_from_this()));
            emscripten_promise_resolve(ready, EM_PROMISE_FULFILL, nullptr);
            emscripten_promise_destroy(turn);
            emscripten_promise_destroy(ready);
        }

        void schedule(std::unique_ptr<Job> job)
        {
            jobs.push_back(std::move(job));
#if defined(__EMSCRIPTEN_PTHREADS__)
            auto ptr = jobs.back().get();
            // For short scans the worker round trip can cost several frames
            // under browser input prioritization. Keep CPU fallback on the pool.
            ptr->inlineScan = scheduling == Scheduling::Automatic && ptr->scan && ptr->input.size() <= (1u << 20);
            if (ptr->inlineScan)
            {
                ptr->done = true;
                wake();
                return;
            }
            ptr->done = false;
            workers.enqueue([this, ptr]
            {
                ptr->run();
                ptr->done.store(true, std::memory_order_release);
                wake();
            });
#else
            wake();
#endif
        }
    };

    TextureDecoder::TextureDecoder(const wgpu::Device& device, Scheduling scheduling)
        : m(std::make_shared<Impl>())
    {
        m->device = device;
        m->capabilities = TextureCapabilities(device);
        m->scheduling = scheduling;
    }

    TextureDecoder::~TextureDecoder()
    {
        m->closing = true;
        for (auto& job : m->jobs)
        {
            job->cancelled = true;
            job->decoder.cancel();
        }
        m->workers.wait();
        process();
    }

    TextureDecoder::Texture TextureDecoder::decode(ConstMemory memory, const std::string& filename, Callback callback,
                                                   TextureDecodePath path, TextureMipmapMode mipmaps)
    {
        Texture texture;
        if (m->closing || !memory.address || !memory.size || !callback)
        {
            texture.error = "Missing texture data or callback, or decoder is closing.";
            return texture;
        }

        auto job = std::make_unique<Impl::Job>(memory, filename, std::move(callback));
        const auto header = job->decoder.header();
        if (!header || !fits(m->device, header.width, header.height))
        {
            texture.error = header ? "Invalid or oversized texture." : header.info;
            return texture;
        }

        texture.handle = m->next++;
        texture.info = { u32(header.width), u32(header.height),
            header.linear ? wgpu::TextureFormat::RGBA8Unorm : wgpu::TextureFormat::RGBA8UnormSrgb };
        using image::ColorPrimaries;
        using image::TransferFunction;
        const auto& color = header.color;
        const auto primaries = color.has_chromaticities
            ? image::identifyPrimaries(color.white, color.red, color.green, color.blue) : color.primaries;
        const bool wide = primaries != ColorPrimaries::BT709 &&
                          (primaries != ColorPrimaries::Unspecified || color.has_chromaticities);
        const bool highPrecision = !header.compression && !header.supercompression && header.format.bits > 32;
        const bool hdr = color.transfer == TransferFunction::PQ || color.transfer == TransferFunction::HLG;
        const bool floating = header.format.isFloat();
        auto icc = job->decoder.icc();
        job->result.icc_present = icc.size != 0;
        // Match Vulkan's scene-linear BT.709 working space for wide gamut,
        // high precision and explicit transfer curves. Gain-map JPEG has
        // already applied its SDR base profile when delivering float pixels.
        const bool gainMap = floating && memory.size >= 2 && memory.address[0] == 0xff && memory.address[1] == 0xd8;
        if (icc.size && !gainMap && !hdr)
        {
            using namespace image::detail;
            auto table = std::make_unique<IccTable>();
            const auto mode = buildIccTable(*table, icc);
            if (mode == IccMode::Compute && !header.premultiplied && !highPrecision && !floating)
                job->profile = std::move(table);
            else if (mode == IccMode::Cpu || mode == IccMode::Compute)
                job->cpuProfile = true;
        }
        const bool managed = job->profile || job->cpuProfile;
        job->linearize = managed ? highPrecision || floating :
            wide || color.gamma != 0 || (highPrecision && !floating) ||
            (color.transfer != TransferFunction::Unspecified && color.transfer != TransferFunction::Linear &&
             (color.transfer != TransferFunction::sRGB || floating));
        if (managed)
            texture.info.format = wgpu::TextureFormat::RGBA8UnormSrgb;
        if (job->linearize || floating || (header.supercompression & image::SUPERCOMPRESS_BASISU_UASTC_HDR) ||
            header.compression == image::TextureCompression::BC6H_UF16 ||
            header.compression == image::TextureCompression::BC6H_SF16)
        {
            if (u64(header.width) * header.height * (job->linearize ? 16 : 8) > SIZE_MAX)
            {
                texture.handle = 0;
                texture.error = "Oversized HDR texture.";
                return texture;
            }
            texture.info.format = wgpu::TextureFormat::RGBA16Float;
        }
        if (mipmaps == TextureMipmapMode::Source)
        {
            texture.info.levels = u32(std::max(1, header.levels));
            if (texture.info.levels > textureLevelCount(texture.info.width, texture.info.height))
            {
                texture.handle = 0;
                texture.error = "Too many source mip levels.";
                return texture;
            }
            // No GPU generation. Single-level sources retain the usual fast paths.
            mipmaps = TextureMipmapMode::None;
        }
        job->mipmaps = mipmaps;
        if (mipmaps != TextureMipmapMode::None)
            texture.info.levels = textureLevelCount(texture.info.width, texture.info.height);
        if (job->linearize || job->cpuProfile || (job->profile && (header.compression || header.supercompression)) ||
            (floating && !header.compression && !header.supercompression))
        {
            if (path != TextureDecodePath::Cpu)
                job->result.fallback = managed ? "ICC profile requires CPU pixels" : "scene-linear CPU conversion";
            path = TextureDecodePath::Cpu;
        }
        job->result.handle = texture.handle;
        job->result.info = texture.info;
        if (path == TextureDecodePath::Blocks || path == TextureDecodePath::Decompress ||
            (path == TextureDecodePath::Compute && (header.compression || header.supercompression)))
        {
            if (path != TextureDecodePath::Decompress && mipmaps == TextureMipmapMode::None)
                job->target = m->capabilities.select(header);
            if (!job->target && path != TextureDecodePath::Blocks && !header.block_transform)
            {
                using TC = image::TextureCompression;
                u32 compression = header.compression;
                if (header.supercompression & image::SUPERCOMPRESS_BASISU_UASTC_HDR)
                    compression = TC::BC6H_UF16;
                else if (header.supercompression & (image::SUPERCOMPRESS_BASISU_ETC1S | image::SUPERCOMPRESS_BASISU_UASTC))
                    compression = TC::BC7_UNORM;
                if (compression && TextureCompressor::canDecodeBlocks(compression))
                {
                    job->decompress = true;
                    job->srgbBlocks = !header.linear;
                    job->target = { compression, wgpu::TextureFormat::RGBA16Float };
                }
            }
            if (job->target)
                texture.info.format = job->target.format;
            else if (mipmaps != TextureMipmapMode::None)
                job->result.fallback = "generating mipmaps from decoded pixels";
            else
                job->result.fallback = "no compatible native block format or extent";
        }
        else if (path == TextureDecodePath::Compute)
        {
            if (memory.size >= 2 && memory.address[0] == 0xff && memory.address[1] == 0xd8 && !header.linear)
                job->scan = std::make_unique<detail::JpegScan>();
            else
                job->result.fallback = "requires an 8-bit JPEG";
        }
        m->schedule(std::move(job));
        return texture;
    }

    void TextureDecoder::cancel(Handle handle)
    {
        for (auto& job : m->jobs)
        {
            if (job->result.handle == handle)
            {
                job->cancelled = true;
                job->decoder.cancel();
                break;
            }
        }
    }

    size_t TextureDecoder::pending() const
    {
        return m->jobs.size();
    }

    void TextureDecoder::process()
    {
        m->process();
    }

    void TextureDecoder::Impl::process()
    {
        // Retire one upload per call. A callback can submit or cancel jobs.
        while (!jobs.empty())
        {
            auto it = std::find_if(jobs.begin(), jobs.end(), [](const auto& job)
            {
#if defined(__EMSCRIPTEN_PTHREADS__)
                if (!job->done.load(std::memory_order_acquire))
                    return false;
#endif
                return job->cancelled || !job->ticket || (job->ticket->mapped && job->ticket->validated);
            });
            if (it == jobs.end())
                return;
            auto job = std::move(*it);
            jobs.erase(it);
            auto& result = job->result;
            if (job->cancelled)
            {
                result.status = TextureStatus::Cancelled;
                result.error.clear();
            }
            else if (job->ticket)
            {
                result.gpu_ns = job->ticket->gpu_ns;
                result.compute_us = job->ticket->elapsed_us;
                if (!job->ticket->error.empty())
                {
                    result.fallback = job->ticket->error;
                    job->ticket.reset();
                    schedule(std::move(job));
                    return;
                }
                result.image = job->ticket->image;
                result.status = TextureStatus::Ready;
                result.path = TextureDecodePath::Compute;
            }
            else
            {
#if defined(__EMSCRIPTEN_PTHREADS__)
                if (job->inlineScan && !job->prepareScan())
                {
                    schedule(std::move(job));
                    return;
                }
#else
                job->run();
#endif
                if (job->scan)
                {
                    job->ticket = compute.submit(device, *job->scan,
                        job->profile ? TextureMipmapMode::None : job->mipmaps, generator, bool(job->profile));
                    if (scheduling == Scheduling::Automatic)
                    {
                        job->ticket->notify = [weak = weak_from_this()]
                        {
                            if (auto self = weak.lock())
                                self->wake();
                        };
                        job->ticket->checkReady();
                    }
                    job->scan.reset();
                    jobs.push_back(std::move(job));
                    return;
                }
                if (!job->blocks.empty() && job->decompress)
                {
                    if (!codec)
                        codec = std::make_unique<TextureCompressor>(device);
                    Timer timer;
                    if (!job->expand(device, *codec, generator))
                    {
                        job->blocks.clear();
                        job->savedBlocks.clear();
                        job->target = {};
                        result.fallback = "block compute unavailable";
                        schedule(std::move(job));
                        return;
                    }
                    result.upload_us = timer.us();
                }
                else if (!job->blocks.empty())
                    job->uploadBlocks(device);
                else if (!job->bitmaps.empty())
                {
                    Timer timer;
                    result.image = job->uploadPixels(device, generator);
                    result.upload_us = timer.us();
                    if (result.image)
                        result.status = TextureStatus::Ready;
                    else
                        result.error = "Texture upload failed.";
                }
            }
            if (result.status == TextureStatus::Ready && job->profile)
            {
                result.image = icc.apply(device, result.image, *job->profile, job->mipmaps, generator);
                result.icc_compute = result.icc_applied = true;
            }
            job->callback(result);
            if (!job->cancelled)
                return;
        }
    }
}
