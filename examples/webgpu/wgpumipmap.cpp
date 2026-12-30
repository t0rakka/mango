/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/filesystem/file.hpp>
#include <mango/webgpu/texture_decoder.hpp>
#include <mango/webgpu/webgpu.hpp>
#include "../mipmap_demo.hpp"
#include "mipmap_check.hpp"

using namespace mango;
using namespace mango::webgpu;

namespace
{
    using mipmap_demo::Mode;
    constexpr auto shader = R"(
        struct Vertex {
            @builtin(position) position: vec4f,
            @location(0) uv: vec2f,
            @location(1) @interpolate(flat) blit: u32,
        }
        @group(0) @binding(0) var<uniform> matrices: array<mat4x4f, 12>;
        @group(0) @binding(1) var picture: texture_2d<f32>;
        @group(0) @binding(2) var filtering: sampler;

        @vertex fn vs(@location(0) position: vec3f, @location(1) uv: vec2f,
                      @builtin(instance_index) index: u32) -> Vertex {
            let p = matrices[index] * vec4f(position, 1);
            return Vertex(vec4f(p.x, -p.y, p.zw), uv, select(0u, 1u, index >= 9u));
        }

        @fragment fn fs(v: Vertex) -> @location(0) vec4f {
            let c = textureSample(picture, filtering, v.uv).rgb;
            if (v.blit != 0u) { return vec4f(c, 1); }
            let srgb = select(1.055 * pow(c, vec3f(1.0 / 2.4)) - 0.055,
                              12.92 * c, c <= vec3f(0.0031308));
            return vec4f(srgb, 1);
        }
    )";

    class MipmapWindow : public WebGPUWindow
    {
        wgpu::RenderPipeline m_pipeline;
        wgpu::Buffer m_vertices, m_indices, m_uniform;
        wgpu::TextureView m_depth;
        wgpu::TextureView m_scene;
        wgpu::BindGroup m_groups[3], m_ground[3], m_blit;
        Mode m_mode = Mode::Cubes;
        mipmap_demo::Animation m_animation;
        std::unique_ptr<TextureDecoder> m_decoder;

        wgpu::BindGroup groupFor(const wgpu::TextureView& view, const wgpu::SamplerDescriptor& sampler)
        {
            using namespace wgpu;
            BindGroupEntry entries[3];
            entries[0].binding = 0;
            entries[0].buffer = m_uniform;
            entries[1].binding = 1;
            entries[1].textureView = view;
            entries[2].binding = 2;
            entries[2].sampler = device().CreateSampler(&sampler);
            BindGroupDescriptor group;
            group.layout = m_pipeline.GetBindGroupLayout(0);
            group.entryCount = 3;
            group.entries = entries;
            return device().CreateBindGroup(&group);
        }

        void bind(const wgpu::Texture& texture)
        {
            using namespace wgpu;
            for (int i = 0; i < 3; ++i)
            {
                TextureViewDescriptor desc;
                desc.mipLevelCount = i == 0 ? 1 : texture.GetMipLevelCount();
                auto view = texture.CreateView(&desc);
                SamplerDescriptor sampler;
                sampler.magFilter = sampler.minFilter = FilterMode::Linear;
                sampler.mipmapFilter = MipmapFilterMode::Linear;
                sampler.maxAnisotropy = i == 2 ? 16 : 1;
                m_groups[i] = groupFor(view, sampler);

                sampler.addressModeU = sampler.addressModeV = AddressMode::Repeat;
                if (i == 0)
                    sampler.magFilter = sampler.minFilter = FilterMode::Nearest;
                m_ground[i] = groupFor(view, sampler);
            }
        }

        void onDeviceReady() override
        {
            using namespace wgpu;
            using mipmap_demo::Vertex;
            mipmap_check::run(device());
            std::vector<Vertex> vertices;
            std::vector<u16> indices;
            mipmap_demo::buildGeometry(vertices, indices);
            m_vertices = createBuffer(device(), BufferUsage::Vertex, vertices.size() * sizeof(Vertex), vertices.data());
            m_indices = createBuffer(device(), BufferUsage::Index, indices.size() * sizeof(u16), indices.data());
            m_uniform = createBuffer(device(), BufferUsage::Uniform | BufferUsage::CopyDst, 12 * sizeof(math::Matrix4x4));

            VertexAttribute attributes[2];
            attributes[0].format = VertexFormat::Float32x3;
            attributes[0].shaderLocation = 0;
            attributes[1].format = VertexFormat::Float32x2;
            attributes[1].shaderLocation = 1;
            attributes[1].offset = offsetof(Vertex, uv);
            VertexBufferLayout layout;
            layout.arrayStride = sizeof(Vertex);
            layout.attributeCount = 2;
            layout.attributes = attributes;

            auto module = createShader(device(), shader);
            ColorTargetState target;
            target.format = format();
            FragmentState fragment;
            fragment.module = module;
            fragment.entryPoint = "fs";
            fragment.targetCount = 1;
            fragment.targets = &target;
            DepthStencilState depth;
            depth.format = TextureFormat::Depth24Plus;
            depth.depthCompare = CompareFunction::Less;
            depth.depthWriteEnabled = true;
            RenderPipelineDescriptor desc;
            desc.vertex.module = module;
            desc.vertex.entryPoint = "vs";
            desc.vertex.bufferCount = 1;
            desc.vertex.buffers = &layout;
            desc.primitive.frontFace = FrontFace::CW;
            desc.primitive.cullMode = CullMode::Back;
            desc.depthStencil = &depth;
            desc.fragment = &fragment;
            m_pipeline = device().CreateRenderPipeline(&desc);

            m_decoder = std::make_unique<TextureDecoder>(device(), TextureDecoder::Scheduling::Automatic);
            filesystem::File file("encounter.png");
            auto request = m_decoder->decode(file, ".png", [this](const TextureResult& result)
            {
                if (result.status == TextureStatus::Failed)
                    onError(result.error);
                else if (result.status == TextureStatus::Ready)
                {
                    if (result.info.levels != 10 || result.image.GetMipLevelCount() != result.info.levels)
                        onError("Expected ten levels for encounter.png.");
                    else
                        bind(result.image);
                }
            }, TextureDecodePath::Cpu, TextureMipmapMode::Clamp);
            if (!request)
                onError(request.error);
        }

        bool onKey(std::string_view code, bool pressed, bool repeat) override
        {
            if (code == "Space")
            {
                m_animation.slow = pressed;
                return true;
            }
            if (!pressed || repeat)
                return false;
            if (code == "Digit1")
                m_mode = Mode::Cubes;
            else if (code == "Digit2")
                m_mode = Mode::Zoom;
            else if (code == "Digit3")
                m_mode = Mode::Ground;
            else if (code == "KeyF")
                toggleFullscreen();
            else
                return false;
            return true;
        }

        void onFocus(bool focused) override
        {
            if (!focused)
                m_animation.slow = false;
        }

        void onResize(u32 w, u32 h) override
        {
            wgpu::TextureDescriptor depth;
            depth.size = { w, h, 1 };
            depth.format = wgpu::TextureFormat::Depth24Plus;
            depth.usage = wgpu::TextureUsage::RenderAttachment;
            m_depth = device().CreateTexture(&depth).CreateView();
            wgpu::TextureDescriptor scene;
            scene.size = depth.size;
            scene.format = format();
            scene.usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::TextureBinding;
            m_scene = device().CreateTexture(&scene).CreateView();
            m_blit = groupFor(m_scene, wgpu::SamplerDescriptor {});
        }

        void onDraw(const wgpu::TextureView& target, double seconds) override
        {
            const float time = m_animation.advance(seconds);
            if (!m_groups[0])
                return;

            const bool zoom = m_mode == Mode::Zoom;
            const bool ground = m_mode == Mode::Ground;
            math::Matrix4x4 matrices[12];
            const float aspect = float(width()) / height();
            if (ground)
                matrices[0] = mipmap_demo::groundMatrix(time, aspect);
            else
            {
                for (int column = 0; column < 3; ++column)
                {
                    for (int row = 0; row < 3; ++row)
                        matrices[column * 3 + row] = mipmap_demo::cubeMatrix(column, row, time, aspect);
                    if (zoom)
                        matrices[9 + column] = mipmap_demo::zoomMatrix(column);
                }
            }
            queue().WriteBuffer(m_uniform, 0, matrices, sizeof(matrices[0]) * (ground ? 1 : zoom ? 12 : 9));

            wgpu::RenderPassColorAttachment color;
            color.view = zoom ? m_scene : target;
            color.loadOp = wgpu::LoadOp::Clear;
            color.storeOp = wgpu::StoreOp::Store;
            color.clearValue = { 0.06, 0.09, 0.15, 1 };
            wgpu::RenderPassDepthStencilAttachment depth;
            depth.view = m_depth;
            depth.depthLoadOp = wgpu::LoadOp::Clear;
            depth.depthStoreOp = wgpu::StoreOp::Discard;
            depth.depthClearValue = 1.0f;

            wgpu::RenderPassDescriptor desc;
            desc.colorAttachmentCount = 1;
            desc.colorAttachments = &color;
            desc.depthStencilAttachment = &depth;
            auto encoder = device().CreateCommandEncoder();
            for (int stage = 0; stage < (zoom ? 2 : 1); ++stage)
            {
                const bool blit = stage == 1;
                if (blit)
                    color.view = target;
                auto pass = encoder.BeginRenderPass(&desc);
                pass.SetPipeline(m_pipeline);
                pass.SetVertexBuffer(0, m_vertices);
                pass.SetIndexBuffer(m_indices, wgpu::IndexFormat::Uint16);
                for (u32 column = 0; column < 3; ++column)
                {
                    if (ground || blit)
                    {
                        auto rect = mipmap_demo::stripe(column, width(), height(), blit);
                        pass.SetScissorRect(rect.x, rect.y, rect.width, rect.height);
                        pass.SetBindGroup(0, blit ? m_blit : m_ground[column]);
                        pass.DrawIndexed(6, 1, blit ? mipmap_demo::zoomFirst : mipmap_demo::groundFirst, 0, blit ? 9 + column : 0);
                    }
                    else
                    {
                        pass.SetBindGroup(0, m_groups[column]);
                        pass.DrawIndexed(mipmap_demo::cubeIndices, 3, 0, 0, column * 3);
                    }
                }
                pass.End();
            }
            auto commands = encoder.Finish();
            queue().Submit(1, &commands);
        }
    };
}

int main()
{
    WebGPUWindow::run(std::make_shared<MipmapWindow>());
}
