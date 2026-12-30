/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <memory>
#include <mango/core/memory.hpp>
#include <webgpu/webgpu_cpp.h>

namespace mango::webgpu
{
    enum class RenderTargetFormat { UNORM8, SRGB8, Float16 };
    enum class TonemapMode { None, Photographic, Reinhard, Aces };

    struct OutputTransformOptions
    {
        TonemapMode tonemap = TonemapMode::Photographic;
        float exposure = 1;
        float headroom = 1; // 1 for SDR, 0 to preserve the extended range
    };

    // UNORM8 carries display codes. SRGB8 and Float16 accept linear shaders.
    // WebGPU handles transitions between attachment, storage and sampling passes.
    class RenderTarget : private NonCopyable
    {
    public:
        RenderTarget(const wgpu::Device& device, RenderTargetFormat format, u32 width, u32 height);
        ~RenderTarget();
        void resize(u32 width, u32 height);
        explicit operator bool() const;
        RenderTargetFormat targetFormat() const;
        wgpu::TextureFormat format() const;
        const wgpu::Texture& image() const;
        const wgpu::TextureView& view() const;
        void clear(const wgpu::CommandEncoder& encoder, wgpu::Color color);
        // Scale to the full destination. Output is encoded for an sRGB canvas
        // (UNORM or extended RGBA16Float) or an sRGB attachment.
        void resolve(const wgpu::CommandEncoder& encoder, const wgpu::TextureView& target,
                     wgpu::TextureFormat output, OutputTransformOptions options = {});

    private:
        struct Impl;
        std::unique_ptr<Impl> m;
    };
}
