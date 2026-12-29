/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <cmath>
#include <mango/webgpu/webgpu.hpp>

using namespace mango::webgpu;

namespace
{
    // Same 360 x 200 trace as examples/vulkan/wobble.cpp. One compute
    // invocation owns each phosphor cell, so decay needs no second copy.
    constexpr auto shader = R"(
        struct Frame {
            time: f32,
            decay: f32,
            viewport: vec2f,
        }
        @group(0) @binding(0) var<uniform> frame: Frame;
        @group(0) @binding(1) var<storage, read_write> cells: array<vec4f>;
        @group(0) @binding(2) var<storage, read> trace: array<vec4f>;

        fn wave(x: f32, amp: f32, freq: f32, a: f32, b: f32, phase: f32) -> f32 {
            let t = frame.time;
            let peak = amp * (0.55 + 0.45 * sin(t * a + phase));
            let rate = freq * (0.65 + 0.35 * cos(t * b));
            return peak * sin(x * rate + phase + t * 1.7);
        }

        fn phosphor(v: f32) -> vec3f {
            return v * vec3f(0.18 + 0.10*v, 1.12 + 0.12*v, 0.22);
        }

        @compute @workgroup_size(8, 8)
        fn update(@builtin(global_invocation_id) id: vec3u) {
            let x = f32(id.x);
            let y = f32(id.y);
            let t = frame.time;
            let center = 100.0 + wave(x,72,0.028,0.91,1.13,0)
                               + wave(x,38,0.051,1.37,0.84,1.2)
                               + wave(x,22,0.089,1.05,1.46,2.4)
                               + wave(x,14,0.137,1.62,0.73,3.8);
            let sweep = (t * 120.0) % 424.0 - 32.0;
            let glow = exp(-abs(x - sweep) * 0.035) * 0.42;
            let pulse = 0.80 + 0.20 * sin(t * 3.1 + x * 0.04);
            let d = y - trunc(center);
            let intensity = exp(-d*d*0.10) * pulse + glow * exp(-d*d*0.05);
            let i = id.y * 360 + id.x;
            var rgb = cells[i].rgb * frame.decay;
            if (intensity >= 0.01) {
                rgb += phosphor(intensity * (0.94 + 0.06 * sin(t * 1.3 + x * 0.02)));
            }
            cells[i] = vec4f(min(rgb,vec3f(4)),center);
        }

        @vertex fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
            let p = array(vec2f(-1,-1), vec2f(3,-1), vec2f(-1,3));
            return vec4f(p[i], 0, 1);
        }

        @fragment fn fs(@builtin(position) pos: vec4f) -> @location(0) vec4f {
            let size = vec2f(360,200);
            let scale = min(frame.viewport.x/size.x, frame.viewport.y/size.y);
            let p = floor((pos.xy - frame.viewport*0.5)/scale + size*0.5);
            if (any(p < vec2f(0)) || any(p >= size)) {
                return vec4f(0.003,0.014,0.01,1);
            }

            let cell = trace[u32(p.y)*360 + u32(p.x)];
            var color = vec3f(2,10,6)/255.0;
            if (p.y < cell.w) {
                // In the original gradient green is always the brightest channel.
                let v = p.y/max(cell.w,1.0);
                var g = mix(22.0,72.0,min(v*1.3,1.0));
                g = mix(g,210.0,max(0.0,(v-0.45)/0.55));
                g = mix(g,220.0,max(0.0,(v-0.72)/0.28)*0.4);
                color = phosphor(g/255.0 * (1.0 + 0.006*sin(frame.time*0.45)));
            }
            let d = p.y - cell.w;
            color += cell.rgb*0.82 + phosphor(exp(-d*d*0.85))*1.4;
            var grid = 0.0;
            if (any(p % vec2f(40,32) == vec2f(0))) {
                grid = 0.14;
            } else if (any(p % vec2f(20,16) == vec2f(0))) {
                grid = 0.06;
            }
            let pulse = 0.5 + 0.5*sin(frame.time*2 + dot(p,vec2f(0.02,0.03)));
            color += grid * vec3f(0.06*pulse,0.26+0.14*pulse,0.10+0.08*pulse);
            let uv = p/size*2 - 1;
            color *= (1.0 - 0.32*dot(uv,uv)) * select(1.0,0.93,p.y%2 == 1);
            color += exp(-dot(p,vec2f(0.004,0.006))) * vec3f(0.03,0.09,0.04);
            return vec4f(color,1);
        }
    )";

    class Wobble : public WebGPUWindow
    {
        struct Frame
        {
            float time, decay, width, height;
        };

        wgpu::Buffer m_frame;
        wgpu::Buffer m_cells;
        wgpu::ComputePipeline m_update;
        wgpu::RenderPipeline m_display;
        wgpu::BindGroup m_write;
        wgpu::BindGroup m_read;
        double m_last = 0;

        wgpu::BindGroup bindings(wgpu::BindGroupLayout layout, uint32_t binding)
        {
            wgpu::BindGroupEntry entries[2];
            entries[0].binding = 0;
            entries[0].buffer = m_frame;
            entries[1].binding = binding;
            entries[1].buffer = m_cells;
            wgpu::BindGroupDescriptor desc;
            desc.layout = layout;
            desc.entryCount = 2;
            desc.entries = entries;
            return device().CreateBindGroup(&desc);
        }

        void onDeviceReady() override
        {
            using namespace wgpu;
            m_frame = createBuffer(device(), BufferUsage::Uniform | BufferUsage::CopyDst, sizeof(Frame));
            m_cells = createBuffer(device(), BufferUsage::Storage, 360 * 200 * 4 * sizeof(float));

            auto module = createShader(device(), shader);
            ComputePipelineDescriptor compute;
            compute.compute.module = module;
            compute.compute.entryPoint = "update";
            m_update = device().CreateComputePipeline(&compute);
            m_write = bindings(m_update.GetBindGroupLayout(0), 1);

            ColorTargetState target;
            target.format = format();
            FragmentState fragment;
            fragment.module = module;
            fragment.entryPoint = "fs";
            fragment.targetCount = 1;
            fragment.targets = &target;
            RenderPipelineDescriptor desc;
            desc.vertex.module = module;
            desc.vertex.entryPoint = "vs";
            desc.fragment = &fragment;
            m_display = device().CreateRenderPipeline(&desc);
            m_read = bindings(m_display.GetBindGroupLayout(0), 2);
        }

        void onDraw(const wgpu::TextureView& target, double seconds) override
        {
            const float decay = std::pow(0.86f, float(seconds - m_last) * 60);
            m_last = seconds;
            Frame frame { float(seconds), decay, float(width()), float(height()) };
            queue().WriteBuffer(m_frame, 0, &frame, sizeof(frame));

            auto encoder = device().CreateCommandEncoder();
            auto update = encoder.BeginComputePass();
            update.SetPipeline(m_update);
            update.SetBindGroup(0, m_write);
            update.DispatchWorkgroups(360 / 8, 200 / 8);
            update.End();

            wgpu::RenderPassColorAttachment color;
            color.view = target;
            color.loadOp = wgpu::LoadOp::Clear;
            color.storeOp = wgpu::StoreOp::Store;
            wgpu::RenderPassDescriptor desc;
            desc.colorAttachmentCount = 1;
            desc.colorAttachments = &color;
            auto draw = encoder.BeginRenderPass(&desc);
            draw.SetPipeline(m_display);
            draw.SetBindGroup(0, m_read);
            draw.Draw(3);
            draw.End();
            auto commands = encoder.Finish();
            queue().Submit(1, &commands);
        }
    };
}

int main()
{
    WebGPUWindow::run(std::make_shared<Wobble>());
}
