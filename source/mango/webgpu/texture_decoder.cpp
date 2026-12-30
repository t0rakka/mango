/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <atomic>
#include <list>
#include <mango/core/buffer.hpp>
#include <mango/core/thread.hpp>
#include <mango/core/timer.hpp>
#include <mango/image/surface.hpp>
#include <mango/webgpu/texture_decoder.hpp>

namespace mango::webgpu
{
    namespace
    {
        const image::Format rgba(32, image::Format::UNORM, image::Format::RGBA, 8, 8, 8, 8);

        bool supported(wgpu::TextureFormat format)
        {
            return format == wgpu::TextureFormat::RGBA8Unorm ||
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

        if (source.format != rgba || source.stride != pitch || pitch > UINT32_MAX)
        {
            image::Bitmap packed(source, rgba);
            return uploadTexture(queue, texture, packed, x, y);
        }

        // WriteTexture accepts unaligned rows. A subview need not have padding
        // after its last pixel, so do not pass stride * height as the byte count.
        const u64 bytes = u64(source.height - 1) * pitch + u64(source.width) * 4;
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

    wgpu::Texture createTexture(const wgpu::Device& device, const image::Surface& source,
                                wgpu::TextureFormat format)
    {
        if (!supported(format) || !fits(device, source.width, source.height))
            return {};

        wgpu::TextureDescriptor desc;
        desc.size = { u32(source.width), u32(source.height), 1 };
        desc.format = format;
        desc.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
        auto texture = device.CreateTexture(&desc);
        if (!uploadTexture(device.GetQueue(), texture, source))
            return {};
        return texture;
    }

    struct TextureDecoder::Impl
    {
        struct Job
        {
            Buffer input;
            image::ImageDecoder decoder;
            Callback callback;
            TextureResult result;
            std::unique_ptr<image::Bitmap> bitmap;
            std::atomic<bool> cancelled { false };
            std::atomic<bool> done { false };

            Job(ConstMemory memory, const std::string& filename, Callback callback)
                : input(memory), decoder(input, filename), callback(std::move(callback))
            {
            }

            void run()
            {
                if (cancelled)
                    return;

                Timer timer;
                const auto& info = result.info;
                bitmap = std::make_unique<image::Bitmap>(info.width, info.height, rgba);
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
        Handle next = 1;
        std::list<std::unique_ptr<Job>> jobs;
        ConcurrentQueue workers { "webgpu.textures" };
        bool closing = false;
    };

    TextureDecoder::TextureDecoder(const wgpu::Device& device)
        : m(std::make_unique<Impl>())
    {
        m->device = device;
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

    TextureDecoder::Texture TextureDecoder::decode(ConstMemory memory, const std::string& filename, Callback callback)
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
        job->result.handle = texture.handle;
        job->result.info = texture.info;
        m->jobs.push_back(std::move(job));
#if defined(__EMSCRIPTEN_PTHREADS__)
        m->workers.enqueue([ptr = m->jobs.back().get()]
        {
            ptr->run();
            ptr->done.store(true, std::memory_order_release);
        });
#endif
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
        // Retire one upload per frame. A callback can submit or cancel jobs.
        while (!m->jobs.empty())
        {
            auto it = m->jobs.begin();
#if defined(__EMSCRIPTEN_PTHREADS__)
            it = std::find_if(it, m->jobs.end(), [](const auto& job)
            {
                return job->done.load(std::memory_order_acquire);
            });
            if (it == m->jobs.end())
                return;
#endif
            auto job = std::move(*it);
            m->jobs.erase(it);
            auto& result = job->result;
            if (job->cancelled)
            {
                result.status = TextureStatus::Cancelled;
                result.error.clear();
            }
            else
            {
#if !defined(__EMSCRIPTEN_PTHREADS__)
                job->run();
#endif
                if (job->bitmap)
                {
                    Timer timer;
                    result.image = createTexture(m->device, *job->bitmap, result.info.format);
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
