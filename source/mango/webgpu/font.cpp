/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/webgpu/font.hpp>
#include <mango/webgpu/webgpu.hpp>

#include "../font/batch.hpp"
#include "font_shader.hpp"

namespace mango::webgpu
{
    namespace
    {
        // Keep the CPU copy so growing an atlas never requires GPU readback.
        template <typename T>
        struct Atlas
        {
            std::vector<T> data;
            wgpu::Buffer buffer;
            size_t uploaded = 0;

            void upload(const wgpu::Device& device)
            {
                const size_t bytes = data.size() * sizeof(T);
                if (bytes == uploaded)
                    return;
                if (!buffer || buffer.GetSize() < bytes)
                {
                    buffer = createBuffer(device, wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopyDst,
                                          std::max<size_t>(65536, std::bit_ceil(bytes)));
                    uploaded = 0;
                }
                device.GetQueue().WriteBuffer(buffer, uploaded, data.data() + uploaded / sizeof(T), bytes - uploaded);
                uploaded = bytes;
            }
        };

        struct Batch
        {
            wgpu::Buffer instances;
            wgpu::Buffer viewport;
        };
    }

    struct FontRenderer::Backend : font::TextRenderer::Impl
    {
        wgpu::Device device;
        wgpu::RenderPipeline pipeline;
        Atlas<font::GpuContourHeader> contours;
        Atlas<float> points;
        std::vector<Batch> batches;

        Backend(const wgpu::Device& dev, wgpu::TextureFormat format)
            : device(dev)
        {
            auto shader = createShader(device, fontShader);
            wgpu::BlendState blend;
            blend.color.srcFactor = wgpu::BlendFactor::SrcAlpha;
            blend.color.dstFactor = wgpu::BlendFactor::OneMinusSrcAlpha;
            blend.alpha.srcFactor = wgpu::BlendFactor::One;
            blend.alpha.dstFactor = wgpu::BlendFactor::OneMinusSrcAlpha;
            wgpu::ColorTargetState color;
            color.format = format;
            color.blend = &blend;
            wgpu::FragmentState fragment;
            fragment.module = shader;
            fragment.entryPoint = "fs";
            fragment.targetCount = 1;
            fragment.targets = &color;
            wgpu::RenderPipelineDescriptor desc;
            desc.vertex.module = shader;
            desc.vertex.entryPoint = "vs";
            desc.primitive.topology = wgpu::PrimitiveTopology::TriangleStrip;
            desc.fragment = &fragment;
            pipeline = device.CreateRenderPipeline(&desc);
        }

        font::GlyphAtlasSlot appendGlyphToAtlas(const font::GlyphGpuData& glyph) override
        {
            font::GlyphAtlasSlot slot { u32(contours.data.size()), u32(glyph.contours.size()) };
            for (auto contour : glyph.contours)
            {
                contour.curve_offset += u32(points.data.size() / 6);
                contours.data.push_back(contour);
            }
            points.data.insert(points.data.end(), glyph.curve_data.begin(), glyph.curve_data.end());
            return slot;
        }

        void draw(const wgpu::CommandEncoder& encoder, const wgpu::TextureView& target, u32 width, u32 height)
        {
            contours.upload(device);
            points.upload(device);

            // Queue writes precede submission. Give each layer in the same
            // command buffer separate storage until the caller submits it.
            if (encodesInFrame == batches.size())
                batches.emplace_back();
            Batch& batch = batches[encodesInFrame++];
            const size_t bytes = pendingInstances.size() * sizeof(font::GpuGlyphInstance);
            if (!batch.instances || batch.instances.GetSize() < bytes)
                batch.instances = createBuffer(device, wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopyDst,
                                               std::bit_ceil(bytes));
            const float size[] = { float(width), float(height) };
            if (!batch.viewport)
                batch.viewport = createBuffer(device, wgpu::BufferUsage::Uniform | wgpu::BufferUsage::CopyDst, sizeof(size));
            auto queue = device.GetQueue();
            queue.WriteBuffer(batch.instances, 0, pendingInstances.data(), bytes);
            queue.WriteBuffer(batch.viewport, 0, size, sizeof(size));

            wgpu::BindGroupEntry entries[4];
            entries[0].buffer = contours.buffer;
            entries[1].buffer = points.buffer;
            entries[2].buffer = batch.instances;
            entries[3].buffer = batch.viewport;
            for (u32 i = 0; i < 4; ++i)
                entries[i].binding = i;
            wgpu::BindGroupDescriptor group;
            group.layout = pipeline.GetBindGroupLayout(0);
            group.entryCount = 4;
            group.entries = entries;

            wgpu::RenderPassColorAttachment attachment;
            attachment.view = target;
            attachment.loadOp = wgpu::LoadOp::Load;
            attachment.storeOp = wgpu::StoreOp::Store;
            wgpu::RenderPassDescriptor desc;
            desc.colorAttachmentCount = 1;
            desc.colorAttachments = &attachment;
            auto pass = encoder.BeginRenderPass(&desc);
            pass.SetPipeline(pipeline);
            pass.SetBindGroup(0, device.CreateBindGroup(&group));
            pass.Draw(4, u32(pendingInstances.size()));
            pass.End();
        }
    };

    FontRenderer::FontRenderer(const wgpu::Device& device, wgpu::TextureFormat format)
    {
        m_impl = std::make_unique<Backend>(device, format);
    }

    void FontRenderer::resize(u32, u32 height)
    {
        m_impl->targetHeight = height;
    }

    void FontRenderer::encode(const wgpu::CommandEncoder& encoder, const wgpu::TextureView& target,
                              u32 width, u32 height)
    {
        resize(width, height);
        if (!m_impl->pendingInstances.empty() && width && height)
            static_cast<Backend*>(m_impl.get())->draw(encoder, target, width, height);
        m_impl->pendingInstances.clear();
        m_impl->pendingRects.clear();
    }
} // namespace mango::webgpu
