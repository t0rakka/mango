/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <cmath>
#include <mango/math/math.hpp>
#include <mango/webgpu/webgpu.hpp>

using namespace mango;
using namespace mango::math;
using namespace mango::webgpu;

namespace
{
    constexpr auto shader = R"(
        struct Vertex {
            @builtin(position) position: vec4f,
            @location(0) color: vec3f,
        }
        @group(0) @binding(0) var<uniform> mvp: mat4x4f;

        @vertex fn vs(@location(0) position: vec3f, @location(1) color: vec3f) -> Vertex {
            // WGSL reads Mango's rows as columns. Undo perspectiveVK's Y flip.
            let p = mvp * vec4f(position, 1);
            return Vertex(vec4f(p.x, -p.y, p.zw), color);
        }

        @fragment fn fs(vertex: Vertex) -> @location(0) vec4f {
            return vec4f(vertex.color, 1);
        }
    )";

    struct Vertex
    {
        float position[3];
        float color[3];
    };

    constexpr Vertex vertices[] =
    {
        { { -1.0f, -1.0f, -1.0f }, { 1.0f, 0.0f, 0.0f } },
        { {  1.0f, -1.0f, -1.0f }, { 0.0f, 1.0f, 0.0f } },
        { {  1.0f,  1.0f, -1.0f }, { 0.0f, 0.0f, 1.0f } },
        { { -1.0f,  1.0f, -1.0f }, { 1.0f, 1.0f, 0.0f } },
        { { -1.0f, -1.0f,  1.0f }, { 1.0f, 0.0f, 1.0f } },
        { {  1.0f, -1.0f,  1.0f }, { 0.0f, 1.0f, 1.0f } },
        { {  1.0f,  1.0f,  1.0f }, { 1.0f, 1.0f, 1.0f } },
        { { -1.0f,  1.0f,  1.0f }, { 0.2f, 0.2f, 0.2f } },
    };

    constexpr u16 indices[] =
    {
        0, 1, 2, 2, 3, 0,
        1, 5, 6, 6, 2, 1,
        5, 4, 7, 7, 6, 5,
        4, 0, 3, 3, 7, 4,
        3, 2, 6, 6, 7, 3,
        4, 5, 1, 1, 0, 4,
    };

    class Cube : public WebGPUWindow
    {
        wgpu::Buffer m_vertices;
        wgpu::Buffer m_indices;
        wgpu::Buffer m_uniform;
        wgpu::BindGroup m_bindings;
        wgpu::RenderPipeline m_pipeline;
        wgpu::TextureView m_depth;
        Matrix4x4 m_projection;

        bool m_paused = false;
        bool m_dragging = false;
        double m_last = 0;
        double m_elapsed = 0;
        double m_x = 0, m_y = 0;
        float m_pitch = 0, m_yaw = 0;

        bool onKey(std::string_view code, bool pressed, bool repeat) override
        {
            if (code != "Space")
                return false;
            if (pressed && !repeat)
                m_paused = !m_paused;
            return true;
        }

        void onMouse(double x, double y, unsigned buttons) override
        {
            const bool dragging = buttons & 1;
            if (dragging && m_dragging)
            {
                m_yaw += float((x - m_x) * 6.28 / width());
                m_pitch += float((y - m_y) * 6.28 / height());
            }
            setCursorVisible(!dragging);
            m_dragging = dragging;
            m_x = x;
            m_y = y;
        }

        void onFocus(bool focused) override
        {
            if (!focused)
            {
                m_dragging = false;
                setCursorVisible(true);
            }
        }

        void onDeviceReady() override
        {
            using namespace wgpu;
            m_vertices = createBuffer(device(), BufferUsage::Vertex, sizeof(vertices), vertices);
            m_indices = createBuffer(device(), BufferUsage::Index, sizeof(indices), indices);
            m_uniform = createBuffer(device(), BufferUsage::Uniform | BufferUsage::CopyDst, sizeof(Matrix4x4));

            VertexAttribute attributes[2];
            attributes[0].format = VertexFormat::Float32x3;
            attributes[0].shaderLocation = 0;
            attributes[1].format = VertexFormat::Float32x3;
            attributes[1].shaderLocation = 1;
            attributes[1].offset = offsetof(Vertex, color);

            VertexBufferLayout layout;
            layout.arrayStride = sizeof(Vertex);
            layout.attributeCount = std::size(attributes);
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

            BindGroupEntry entry;
            entry.binding = 0;
            entry.buffer = m_uniform;
            entry.size = sizeof(Matrix4x4);
            BindGroupDescriptor group;
            group.layout = m_pipeline.GetBindGroupLayout(0);
            group.entryCount = 1;
            group.entries = &entry;
            m_bindings = device().CreateBindGroup(&group);
        }

        void onResize(uint32_t width, uint32_t height) override
        {
            wgpu::TextureDescriptor depth;
            depth.size = { width, height, 1 };
            depth.format = wgpu::TextureFormat::Depth24Plus;
            depth.usage = wgpu::TextureUsage::RenderAttachment;
            m_depth = device().CreateTexture(&depth).CreateView();

            const float aspect = float(width) / float(height);
            // Keep the cube's bounding sphere visible on the shorter axis.
            const float tangent = std::tan(0.52f);
            const float xfov = 2 * std::atan(tangent * std::max(aspect, 1.0f));
            const float yfov = 2 * std::atan(tangent / std::min(aspect, 1.0f));
            m_projection = Matrix4x4::perspectiveVK(xfov, yfov, 0.1f, 100.0f);
        }

        void onDraw(const wgpu::TextureView& target, double seconds) override
        {
            if (!m_paused && !m_dragging)
                m_elapsed += std::min(seconds - m_last, 0.1);
            m_last = seconds;
            const float time = float(m_elapsed);
            const Matrix4x4 model = Matrix4x4::rotateXYZ(time + m_pitch, time * 1.22f + m_yaw, time * 0.30f);
            const Matrix4x4 view = Matrix4x4::translate(0.0f, 0.0f, -4.0f);
            const Matrix4x4 mvp = model * view * m_projection;
            queue().WriteBuffer(m_uniform, 0, &mvp, sizeof(mvp));

            wgpu::RenderPassColorAttachment color;
            color.view = target;
            color.loadOp = wgpu::LoadOp::Clear;
            color.storeOp = wgpu::StoreOp::Store;
            color.clearValue = { 0.1, 0.14, 0.23, 1.0 };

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
            auto pass = encoder.BeginRenderPass(&desc);
            pass.SetPipeline(m_pipeline);
            pass.SetBindGroup(0, m_bindings);
            pass.SetVertexBuffer(0, m_vertices);
            pass.SetIndexBuffer(m_indices, wgpu::IndexFormat::Uint16);
            pass.DrawIndexed(std::size(indices));
            pass.End();
            auto commands = encoder.Finish();
            queue().Submit(1, &commands);
        }
    };
}

int main()
{
    WebGPUWindow::run(std::make_shared<Cube>());
}
