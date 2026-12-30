/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <atomic>
#include <list>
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
#include <mango/webgpu/texture_compressor.hpp>
#include "jpeg_compute.hpp"
#include "mipmap.hpp"

namespace mango::webgpu
{
    namespace
    {
        const image::Format rgba(32, image::Format::UNORM, image::Format::RGBA, 8, 8, 8, 8);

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

    bool uploadTexture(const wgpu::Queue& queue, const wgpu::Texture& texture,
                       const image::Surface& source, u32 x, u32 y)
    {
        if (!queue || !texture || !source.image || source.width <= 0 || source.height <= 0 ||
            !source.format.bytes() || (source.format.isIndexed() && !source.palette) ||
            !supported(texture.GetFormat()) || texture.GetDimension() != wgpu::TextureDimension::e2D ||
            texture.GetSampleCount() != 1 || !(texture.GetUsage() & wgpu::TextureUsage::CopyDst) ||
            u64(x) + source.width > texture.GetWidth() || u64(y) + source.height > texture.GetHeight())
            return false;

        // A flipped Surface represents a negative row step in its unsigned stride.
        const size_t pitch = std::min(source.stride, size_t(0) - source.stride);
        if (pitch < size_t(source.width) * source.format.bytes())
            return false;

        const auto& pixels = pixelFormat(texture.GetFormat());
        if (source.format != pixels || source.stride != pitch || pitch > UINT32_MAX)
        {
            image::Bitmap packed(source, pixels);
            return uploadTexture(queue, texture, packed, x, y);
        }

        // WriteTexture accepts unaligned rows. A subview need not have padding
        // after its last pixel, so do not pass stride * height as the byte count.
        const u64 bytes = u64(source.height - 1) * pitch + u64(source.width) * pixels.bytes();
        if (bytes > SIZE_MAX)
            return false;

        wgpu::TexelCopyTextureInfo dest;
        dest.texture = texture;
        dest.origin = { x, y, 0 };
        wgpu::TexelCopyBufferLayout layout;
        layout.bytesPerRow = u32(pitch);
        wgpu::Extent3D size { u32(source.width), u32(source.height), 1 };
        queue.WriteTexture(&dest, source.image, size_t(bytes), &layout, &size);
        return true;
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
        if (mipmaps != TextureMipmapMode::None)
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
            std::unique_ptr<image::Bitmap> bitmap;
            BlockTarget target;
            TextureMipmapMode mipmaps = TextureMipmapMode::None;
            ConstMemory blocks; // owned by decoder or input until WriteTexture returns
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
                blocks = decoder.memory(0, 0, 0, options);
                result.prepare_us = timer.us();
                image::TextureCompression tc(target.compression);
                u64 bytes = tc.getBlockBytes(result.info.width, result.info.height);
                if (!blocks.address || blocks.size < bytes)
                {
                    result.fallback = "compressed level unavailable";
                    blocks = {};
                    return false;
                }
                // WebGPU has only the RGBA interpretation of BC1. Selector
                // three in a three-color RGB block must stay opaque black.
                using TC = image::TextureCompression;
                if (target.compression == TC::BC1_UNORM || target.compression == TC::BC1_UNORM_SRGB)
                {
                    for (size_t i = 0; i < bytes; i += 8)
                    {
                        const u8* b = blocks.address + i;
                        if (littleEndian::uload16(b) <= littleEndian::uload16(b+2))
                        {
                            u32 selectors = littleEndian::uload32(b+4);
                            if (selectors & (selectors >> 1) & 0x55555555u)
                            {
                                blocks = {};
                                result.fallback = "opaque BC1 black selector";
                                return false;
                            }
                        }
                    }
                }
                blocks.size = size_t(bytes);
                return true;
            }

            void uploadBlocks(const wgpu::Device& device)
            {
                Timer timer;
                const image::TextureCompression tc(target.compression);
                wgpu::TextureDescriptor desc;
                desc.size = { result.info.width, result.info.height, 1 };
                desc.format = target.format;
                desc.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst | wgpu::TextureUsage::CopySrc;
                result.image = device.CreateTexture(&desc);
                wgpu::TexelCopyTextureInfo dst;
                dst.texture = result.image;
                wgpu::TexelCopyBufferLayout layout;
                layout.bytesPerRow = tc.getBlocksX(result.info.width) * tc.bytes;
                device.GetQueue().WriteTexture(&dst, blocks.address, blocks.size, &layout, &desc.size);
                result.info.format = target.format;
                result.compression = target.compression;
                result.path = TextureDecodePath::Blocks;
                result.status = TextureStatus::Ready;
                result.upload_us = timer.us();
            }

            void run()
            {
                if (cancelled || (scan && prepareScan()) || (target && prepareBlocks()))
                    return;

                Timer timer;
                const auto& info = result.info;
                bitmap = std::make_unique<image::Bitmap>(info.width, info.height, pixelFormat(info.format));
                image::ImageDecodeOptions options;
                options.multithread = false; // parallelize requests, not nested codec work
                auto status = decoder.decode(*bitmap, options);
                result.decode_us = timer.us();
                if (!status)
                {
                    bitmap.reset();
                    result.error = status.info;
                }
            }
        };

        wgpu::Device device;
        detail::JpegCompute compute;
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
        if (path != TextureDecodePath::Cpu &&
            ((header.supercompression & image::SUPERCOMPRESS_BASISU_UASTC_HDR) ||
             header.compression == image::TextureCompression::BC6H_UF16 ||
             header.compression == image::TextureCompression::BC6H_SF16))
        {
            if (u64(header.width) * header.height * 8 > SIZE_MAX)
            {
                texture.handle = 0;
                texture.error = "Oversized HDR texture.";
                return texture;
            }
            texture.info.format = wgpu::TextureFormat::RGBA16Float;
        }
        job->mipmaps = mipmaps;
        if (mipmaps != TextureMipmapMode::None)
            texture.info.levels = textureLevelCount(texture.info.width, texture.info.height);
        job->result.handle = texture.handle;
        job->result.info = texture.info;
        if (path == TextureDecodePath::Blocks ||
            (path == TextureDecodePath::Compute && (header.compression || header.supercompression)))
        {
            if (mipmaps == TextureMipmapMode::None)
                job->target = m->capabilities.select(header);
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
                    job->ticket = compute.submit(device, *job->scan, job->mipmaps, generator);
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
                if (job->blocks.address)
                    job->uploadBlocks(device);
                else if (job->bitmap)
                {
                    Timer timer;
                    result.image = createTexture(device, *job->bitmap, result.info.format, job->mipmaps, generator);
                    result.upload_us = timer.us();
                    if (result.image)
                        result.status = TextureStatus::Ready;
                    else
                        result.error = "Texture upload failed.";
                }
            }
            job->callback(result);
            if (!job->cancelled)
                return;
        }
    }
}
