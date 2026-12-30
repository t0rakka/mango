/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <bit>
#include <mango/webgpu/webgpu.hpp>
#include "mipmap.hpp"

namespace mango::webgpu
{
    u32 textureLevelCount(u32 width, u32 height)
    {
        return std::bit_width(std::max({ 1u, width, height }));
    }

    namespace
    {
        constexpr auto shader = R"(
            @group(0) @binding(0) var source: texture_2d<f32>;
            @group(0) @binding(1) var linearSampler: sampler;

            @vertex fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
                return vec4f(f32(i & 1u) * 4.0 - 1.0, f32(i & 2u) * 2.0 - 1.0, 0, 1);
            }

            @fragment fn downsample(@builtin(position) p: vec4f) -> @location(0) vec4f {
                let dst = max(textureDimensions(source) / 2u, vec2u(1));
                return textureSampleLevel(source, linearSampler, p.xy / vec2f(dst), 0);
            }

            // Same wrapped triangle filter as Vulkan. A halved dimension
            // has a source/destination ratio of at most three (3 -> 1).
            @fragment fn tile(@builtin(position) p: vec4f) -> @location(0) vec4f {
                let src = vec2i(textureDimensions(source));
                let radius = vec2f(src) / vec2f(max(src / 2, vec2i(1)));
                let center = p.xy * radius - 0.5;
                let start = vec2i(floor(center - radius)) + 1;
                let end = vec2i(ceil(center + radius));
                var sum = vec4f(0);
                var weight = 0.0;
                for (var y = start.y; y < end.y; y++) {
                    let wy = radius.y - abs(f32(y) - center.y);
                    for (var x = start.x; x < end.x; x++) {
                        let w = wy * (radius.x - abs(f32(x) - center.x));
                        let pos = (vec2i(x, y) + src) % src;
                        sum += textureLoad(source, pos, 0) * w;
                        weight += w;
                    }
                }
                return sum / weight;
            }
        )";
    }

    void detail::MipGenerator::encode(const wgpu::Device& device, const wgpu::CommandEncoder& encoder,
                                      const wgpu::Texture& texture, TextureMipmapMode mode)
    {
        using namespace wgpu;
        const bool tiled = mode == TextureMipmapMode::Tile;
        auto& pipeline = m_pipelines[{ texture.GetFormat(), mode }];
        if (!pipeline)
        {
            if (!m_shader)
                m_shader = createShader(device, shader);
            if (!tiled && !m_linear)
            {
                SamplerDescriptor sampler;
                sampler.minFilter = sampler.magFilter = FilterMode::Linear;
                m_linear = device.CreateSampler(&sampler);
            }

            ColorTargetState target;
            target.format = texture.GetFormat();
            FragmentState fragment;
            fragment.module = m_shader;
            fragment.entryPoint = tiled ? "tile" : "downsample";
            fragment.targetCount = 1;
            fragment.targets = &target;
            RenderPipelineDescriptor desc;
            desc.vertex.module = m_shader;
            desc.vertex.entryPoint = "vs";
            desc.fragment = &fragment;
            pipeline = device.CreateRenderPipeline(&desc);
        }

        BindGroupEntry bindings[2];
        bindings[0].binding = 0;
        bindings[1].binding = 1;
        bindings[1].sampler = m_linear;
        BindGroupDescriptor group;
        group.layout = pipeline.GetBindGroupLayout(0);
        group.entryCount = tiled ? 1 : 2;
        group.entries = bindings;

        RenderPassColorAttachment color;
        color.loadOp = LoadOp::Clear;
        color.storeOp = StoreOp::Store;
        RenderPassDescriptor passDesc;
        passDesc.colorAttachmentCount = 1;
        passDesc.colorAttachments = &color;
        TextureViewDescriptor view;
        view.mipLevelCount = 1;
        color.view = texture.CreateView(&view);
        const u32 levels = texture.GetMipLevelCount();
        for (u32 level = 1; level < levels; ++level)
        {
            bindings[0].textureView = color.view;
            view.baseMipLevel = level;
            color.view = texture.CreateView(&view);
            auto pass = encoder.BeginRenderPass(&passDesc);
            pass.SetPipeline(pipeline);
            pass.SetBindGroup(0, device.CreateBindGroup(&group));
            pass.Draw(3);
            pass.End();
        }
    }
}
