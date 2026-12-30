/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <mango/core/memory.hpp>
#include <webgpu/webgpu_cpp.h>

namespace mango::image
{
    class Surface;
}

namespace mango::webgpu
{
    // Clamp uses linear filtering. Tile wraps a triangle filter around both axes.
    // Source keeps the supplied levels, which is one level for a Surface.
    enum class TextureMipmapMode { None, Clamp, Tile, Source };
    u32 textureLevelCount(u32 width, u32 height);

    // Base level, 2D RGBA8Unorm, RGBA8UnormSrgb or RGBA16Float. The source can be released
    // on return. Use a Surface subrectangle to select part of a larger image.
    bool uploadTexture(const wgpu::Queue& queue, const wgpu::Texture& texture,
                       const image::Surface& source, u32 x = 0, u32 y = 0);
    wgpu::Texture createTexture(const wgpu::Device& device, const image::Surface& source,
                                wgpu::TextureFormat format = wgpu::TextureFormat::RGBA8Unorm,
                                TextureMipmapMode mipmaps = TextureMipmapMode::None);

    enum class TextureStatus { Ready, Failed, Cancelled };

    // Compute prefers native blocks, then GPU decompression. Decompress forces
    // block compute for validation. Blocks requests native sampling only.
    // Unsupported sources fall back to CPU pixels.
    enum class TextureDecodePath { Cpu, Compute, Blocks, Decompress };

    struct TextureInfo
    {
        u32 width = 0;
        u32 height = 0;
        wgpu::TextureFormat format = wgpu::TextureFormat::Undefined;
        u32 levels = 1;
    };

    struct TextureResult
    {
        u64 handle = 0;
        TextureStatus status = TextureStatus::Failed;
        wgpu::Texture image;
        TextureInfo info;
        std::string error;
        TextureDecodePath path = TextureDecodePath::Cpu;
        std::string fallback;
        bool icc_present = false;
        bool icc_applied = false;
        bool icc_compute = false;
        u32 compression = 0; // image::TextureCompression for block uploads
        u64 prepare_us = 0; // JPEG scan preparation or compressed level extraction
        u64 compute_us = 0; // device setup through asynchronous validation readback
        u64 gpu_ns = 0; // compute pass timestamps, zero if unavailable
        u64 decode_us = 0;
        u64 upload_us = 0; // allocation and queue write on the CPU, not GPU completion
    };

    // Call all methods on the device owner thread. Ready means the upload is
    // queued, so later submissions on the same queue can sample the texture.
    class TextureDecoder : private NonCopyable
    {
    public:
        using Handle = u64;
        using Callback = std::function<void(const TextureResult&)>;

        struct Texture
        {
            Handle handle = 0;
            TextureInfo info;
            std::string error;

            explicit operator bool () const { return handle != 0; }
        };

        // Automatic posts work and callbacks to the owner event loop as
        // soon as they are ready. Manual leaves scheduling to process().
        enum class Scheduling { Manual, Automatic };
        explicit TextureDecoder(const wgpu::Device& device, Scheduling scheduling = Scheduling::Manual);
        ~TextureDecoder();

        // Copies compressed input and parses the header immediately. A zero
        // handle reports an error without scheduling a callback. Accepted jobs
        // fire once, including cancellations when the decoder is destroyed.
        // Clamp and Tile regenerate from level zero, bypassing native blocks.
        // Source preserves the file's levels on both block and CPU paths.
        Texture decode(ConstMemory memory, const std::string& filename, Callback callback,
                       TextureDecodePath path = TextureDecodePath::Cpu,
                       TextureMipmapMode mipmaps = TextureMipmapMode::None);
        void cancel(Handle handle);
        // Pump once per frame. Without pthreads one CPU decode runs inline per call.
        void process();
        size_t pending() const;

    private:
        struct Impl;
        std::shared_ptr<Impl> m;
    };
}
