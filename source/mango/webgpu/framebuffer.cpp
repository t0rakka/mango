/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <mango/core/exception.hpp>
#include <mango/webgpu/framebuffer.hpp>
#include <mango/webgpu/webgpu.hpp>

namespace mango::webgpu
{
    namespace
    {
        // Integer loads keep float32 and indexed filtering available without
        // float32-filterable. Resolve the palette before interpolating colors.
        constexpr auto shader = R"(
            struct Settings {
                exposure: f32,
                linear: u32,
                bgra: u32,
                mode: u32,
                palette: array<vec4u, 64>,
            }
            @group(0) @binding(0) var pixels: texture_2d<u32>;
            @group(0) @binding(1) var<uniform> settings: Settings;

            struct Vertex {
                @builtin(position) position: vec4f,
                @location(0) uv: vec2f,
            }
            @vertex fn vs(@builtin(vertex_index) i: u32) -> Vertex {
                let uv = vec2f(f32((i << 1u) & 2u), f32(i & 2u));
                return Vertex(vec4f(uv * vec2f(2,-2) + vec2f(-1,1),0,1),uv);
            }

            fn loadPixel(p: vec2i) -> vec4f {
                let last = vec2i(textureDimensions(pixels)) - 1;
                let data = textureLoad(pixels, clamp(p, vec2i(0), last), 0);
                if (settings.mode == 1u) {
                    return bitcast<vec4f>(data);
                }
                if (settings.mode == 2u) {
                    return unpack4x8unorm(settings.palette[data.x >> 2u][data.x & 3u]);
                }
                return unpack4x8unorm(data.x);
            }

            fn samplePixel(p: vec2f) -> vec4f {
                if (settings.linear == 0u) {
                    return loadPixel(vec2i(p));
                }
                let base = vec2i(floor(p - 0.5));
                let f = fract(p - 0.5);
                let a = mix(loadPixel(base), loadPixel(base + vec2i(1,0)), f.x);
                let b = mix(loadPixel(base + vec2i(0,1)), loadPixel(base + vec2i(1,1)), f.x);
                return mix(a, b, f.y);
            }

            @fragment fn fs(v: Vertex) -> @location(0) vec4f {
                let c = samplePixel(v.uv * vec2f(textureDimensions(pixels)));
                let color = select(c, c.bgra, settings.bgra != 0u);
                if (settings.mode == 1u) {
                    // VulkanFramebuffer's SDR resolve goes directly to UNORM.
                    let hdr = max(color.rgb, vec3f(0)) * settings.exposure;
                    return vec4f(hdr / (1.0 + hdr), 1);
                }
                return color;
            }
        )";

        struct Presentation
        {
            float exposure;
            u32 linear;
        };

        struct Settings
        {
            Presentation presentation;
            u32 bgra;
            u32 mode;
        };
        static_assert(sizeof(Settings) == 16);

        image::Format pixelFormat(const wgpu::Device& device, int width, int height, Framebuffer::BufferMode mode)
        {
            wgpu::Limits limits;
            if (!device || device.GetLimits(&limits) != wgpu::Status::Success ||
                width <= 0 || height <= 0 || u32(width) > limits.maxTextureDimension2D ||
                u32(height) > limits.maxTextureDimension2D)
                MANGO_EXCEPTION("[WebGPU] Invalid framebuffer size {} x {}.", width, height);

            using F = image::Format;
            switch (mode)
            {
                case Framebuffer::RGBA_DIRECT: return F(32, F::UNORM, F::RGBA, 8,8,8,8);
                case Framebuffer::BGRA_DIRECT: return F(32, F::UNORM, F::BGRA, 8,8,8,8);
                case Framebuffer::RGBA_FLOAT: return F(128, F::FLOAT32, F::RGBA, 32,32,32,32);
                case Framebuffer::BGRA_FLOAT: return F(128, F::FLOAT32, F::BGRA, 32,32,32,32);
                case Framebuffer::RGBA_PALETTE:
                case Framebuffer::BGRA_PALETTE: return image::IndexedFormat(8);
            }
            MANGO_EXCEPTION("[WebGPU] Invalid framebuffer mode.");
        }
    }

    Framebuffer::Framebuffer(const wgpu::Device& device, wgpu::TextureFormat targetFormat,
                             int width, int height, BufferMode mode)
        : m_device(device)
        , m_mode(mode)
        , m_bitmap(width, height, pixelFormat(device, width, height, mode))
    {
        using namespace wgpu;
        TextureDescriptor texture;
        texture.size = { u32(width), u32(height), 1 };
        texture.format = isFloat() ? TextureFormat::RGBA32Uint :
                         m_bitmap.palette ? TextureFormat::R8Uint : TextureFormat::R32Uint;
        texture.usage = TextureUsage::TextureBinding | TextureUsage::CopyDst;
        m_pixels = device.CreateTexture(&texture);

        m_settings = createBuffer(device, BufferUsage::Uniform | BufferUsage::CopyDst,
                                  sizeof(Settings) + 256 * sizeof(image::Color));
        const bool bgra = mode == BGRA_DIRECT || mode == BGRA_FLOAT || mode == BGRA_PALETTE;
        Settings settings { { m_exposure, 0 }, u32(bgra), isFloat() ? 1u : m_bitmap.palette ? 2u : 0u };
        device.GetQueue().WriteBuffer(m_settings, 0, &settings, sizeof(settings));

        auto module = createShader(device, shader);
        ColorTargetState target;
        target.format = targetFormat;
        FragmentState fragment;
        fragment.module = module;
        fragment.entryPoint = "fs";
        fragment.targetCount = 1;
        fragment.targets = &target;
        RenderPipelineDescriptor desc;
        desc.vertex.module = module;
        desc.vertex.entryPoint = "vs";
        desc.fragment = &fragment;
        m_pipeline = device.CreateRenderPipeline(&desc);

        BindGroupEntry entries[2];
        entries[0].binding = 0;
        entries[0].textureView = m_pixels.CreateView();
        entries[1].binding = 1;
        entries[1].buffer = m_settings;
        BindGroupDescriptor group;
        group.layout = m_pipeline.GetBindGroupLayout(0);
        group.entryCount = 2;
        group.entries = entries;
        m_group = device.CreateBindGroup(&group);
    }

    void Framebuffer::setPalette(const image::Palette& palette)
    {
        if (m_bitmap.palette)
        {
            *m_bitmap.palette = palette;
            m_device.GetQueue().WriteBuffer(m_settings, sizeof(Settings), palette.color, sizeof(palette.color));
        }
    }

    void Framebuffer::unlock()
    {
        wgpu::TexelCopyTextureInfo dst;
        dst.texture = m_pixels;
        wgpu::TexelCopyBufferLayout layout;
        layout.bytesPerRow = u32(m_bitmap.stride);
        wgpu::Extent3D size { u32(contentWidth()), u32(contentHeight()), 1 };
        m_device.GetQueue().WriteTexture(&dst, m_bitmap.image, m_bitmap.stride * m_bitmap.height, &layout, &size);
        if (m_bitmap.palette)
            setPalette(*m_bitmap.palette);
    }

    void Framebuffer::encode(const wgpu::CommandEncoder& encoder, const wgpu::TextureView& target,
                             u32 width, u32 height, Filter filter)
    {
        if (!width || !height)
            return;
        if (m_exposure != m_lastExposure || filter != m_lastFilter)
        {
            m_lastExposure = m_exposure;
            m_lastFilter = filter;
            Presentation presentation { m_exposure, u32(filter == FILTER_BILINEAR) };
            m_device.GetQueue().WriteBuffer(m_settings, 0, &presentation, sizeof(presentation));
        }

        wgpu::RenderPassColorAttachment color;
        color.view = target;
        color.loadOp = wgpu::LoadOp::Clear;
        color.storeOp = wgpu::StoreOp::Store;
        color.clearValue = { 0, 0, 0, 1 };
        wgpu::RenderPassDescriptor desc;
        desc.colorAttachmentCount = 1;
        desc.colorAttachments = &color;
        auto pass = encoder.BeginRenderPass(&desc);
        const float scale = std::min(float(width) / contentWidth(), float(height) / contentHeight());
        const float w = std::min(float(width), contentWidth() * scale);
        const float h = std::min(float(height), contentHeight() * scale);
        pass.SetViewport((width - w) / 2, (height - h) / 2, w, h, 0, 1);
        pass.SetPipeline(m_pipeline);
        pass.SetBindGroup(0, m_group);
        pass.Draw(3);
        pass.End();
    }

    void Framebuffer::present(const wgpu::TextureView& target, u32 width, u32 height, Filter filter)
    {
        auto encoder = m_device.CreateCommandEncoder();
        encode(encoder, target, width, height, filter);
        auto commands = encoder.Finish();
        m_device.GetQueue().Submit(1, &commands);
    }
}
