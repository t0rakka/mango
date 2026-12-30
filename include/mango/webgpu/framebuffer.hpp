/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <mango/image/surface.hpp>
#include <webgpu/webgpu_cpp.h>

namespace mango::webgpu
{
    // Fixed-resolution CPU surface presented to a single-sample UNORM target.
    class Framebuffer : private NonCopyable
    {
    public:
        enum BufferMode
        {
            RGBA_DIRECT, BGRA_DIRECT,
            RGBA_FLOAT, BGRA_FLOAT,
            RGBA_PALETTE, BGRA_PALETTE,
        };

        enum Filter { FILTER_NEAREST, FILTER_BILINEAR };

        Framebuffer(const wgpu::Device& device, wgpu::TextureFormat targetFormat,
                    int width, int height, BufferMode mode = RGBA_DIRECT);

        int contentWidth() const { return m_bitmap.width; }
        int contentHeight() const { return m_bitmap.height; }
        bool isFloat() const { return m_mode == RGBA_FLOAT || m_mode == BGRA_FLOAT; }
        void setExposure(float exposure) { m_exposure = exposure; }
        float exposure() const { return m_exposure; }

        // lock() borrows CPU memory. unlock() queues an upload. Indexed surfaces
        // also accept palette-only updates between frames without another upload.
        image::Surface lock() { return m_bitmap; }
        void unlock();
        void setPalette(const image::Palette& palette);

        // Scale to fit, clearing any bars to black. Submit an encoded frame
        // before changing its pixels, palette or presentation parameters.
        void encode(const wgpu::CommandEncoder& encoder, const wgpu::TextureView& target,
                    u32 width, u32 height, Filter filter = FILTER_NEAREST);
        void present(const wgpu::TextureView& target, u32 width, u32 height,
                     Filter filter = FILTER_NEAREST);

    private:
        wgpu::Device m_device;
        BufferMode m_mode;
        image::Bitmap m_bitmap;
        wgpu::Texture m_pixels;
        wgpu::Buffer m_settings;
        wgpu::RenderPipeline m_pipeline;
        wgpu::BindGroup m_group;
        float m_exposure = 1;
        float m_lastExposure = 1;
        Filter m_lastFilter = FILTER_NEAREST;
    };
}
