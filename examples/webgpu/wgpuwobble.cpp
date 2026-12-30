/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "../wobble.hpp"
#include <mango/webgpu/webgpu.hpp>
#include <emscripten/emscripten.h>

using namespace mango;
using namespace mango::webgpu;

namespace
{
    // Match VulkanFramebuffer's nearest sampling, SDR tone map and sRGB output.
    constexpr auto shader = R"(
        struct Vertex {
            @builtin(position) position: vec4f,
            @location(0) uv: vec2f,
        }
        @vertex fn vs(@builtin(vertex_index) i: u32) -> Vertex {
            let uv = vec2f(f32((i << 1u) & 2u), f32(i & 2u));
            return Vertex(vec4f(uv * vec2f(2,-2) + vec2f(-1,1),0,1),uv);
        }
        @group(0) @binding(0) var<storage, read> pixels: array<vec4f>;
        @fragment fn fs(v: Vertex) -> @location(0) vec4f {
            let xy = min(vec2u(v.uv * vec2f(512,288)),vec2u(511,287));
            let hdr = max(pixels[xy.y*512u+xy.x].rgb,vec3f(0));
            let c = hdr / (1.0+hdr);
            let srgb = select(1.055*pow(c,vec3f(1.0/2.4))-0.055,12.92*c,c<=vec3f(0.0031308));
            return vec4f(srgb,1);
        }
    )";

    class Wobble : public WebGPUWindow
    {
        wobble::Renderer renderer;
        image::Bitmap frame { wobble::width, wobble::height, image::Format(128, image::Format::FLOAT32,
            image::Format::RGBA, 32,32,32,32) };
        wgpu::Buffer pixels;
        wgpu::BindGroup group;
        wgpu::RenderPipeline pipeline;
        double last = 0, time = 0;
        int scene = 0;
        bool cycle = true, paused = false, dirty = true;

        void onDeviceReady() override
        {
            using namespace wgpu;
            pixels = createBuffer(device(), BufferUsage::Storage | BufferUsage::CopyDst, frame.stride * frame.height);
            auto module = createShader(device(), shader);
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
            pipeline = device().CreateRenderPipeline(&desc);
            BindGroupEntry entry;
            entry.buffer = pixels;
            BindGroupDescriptor bindings;
            bindings.layout = pipeline.GetBindGroupLayout(0);
            bindings.entryCount = 1;
            bindings.entries = &entry;
            group = device().CreateBindGroup(&bindings);
        }

        bool onKey(std::string_view code, bool down, bool repeat) override
        {
            if (!down || repeat)
                return false;
            if (code == "Space")
                paused = !paused;
            else if (code == "KeyF")
                EM_ASM({ if (document.fullscreenElement) document.exitFullscreen(); else document.documentElement.requestFullscreen(); });
            else if (code == "KeyA")
            {
                cycle = !cycle;
                if (cycle)
                    time = 0;
            }
            else
            {
                if (code == "ArrowLeft") scene = (scene+2)%3;
                else if (code == "ArrowRight") scene = (scene+1)%3;
                else if (code == "Digit1") scene = 0;
                else if (code == "Digit2") scene = 1;
                else if (code == "Digit3") scene = 2;
                else return false;
                cycle = false;
                time = 0;
            }
            dirty = true;
            return true;
        }

        void onDraw(const wgpu::TextureView& target, double seconds) override
        {
            if (!paused)
                time += seconds - last;
            last = seconds;
            if (cycle && time >= 16)
            {
                scene = (scene+1)%3;
                time = 0;
                dirty = true;
            }
            if (dirty)
                EM_ASM({ document.title = 'Wobble · ' + UTF8ToString($0) + ($1 ? ' · Paused' : $2 ? ' · Auto' : ""); },
                    wobble::scenes[scene].name, paused, cycle);
            if (!paused || dirty)
            {
                float fade = cycle && !paused ? wobble::saturate(float(std::min(time,16-time))*2) : 1;
                renderer.render(frame, scene, float(time), fade);
                queue().WriteBuffer(pixels, 0, frame.image, frame.stride * frame.height);
                dirty = false;
            }
            wgpu::RenderPassColorAttachment color;
            color.view = target;
            color.loadOp = wgpu::LoadOp::Clear;
            color.storeOp = wgpu::StoreOp::Store;
            color.clearValue = { 0,0,0,1 };
            wgpu::RenderPassDescriptor desc;
            desc.colorAttachmentCount = 1;
            desc.colorAttachments = &color;
            auto encoder = device().CreateCommandEncoder();
            auto pass = encoder.BeginRenderPass(&desc);
            float scale = std::min(float(width())/wobble::width, float(height())/wobble::height);
            float w = wobble::width*scale, h = wobble::height*scale;
            pass.SetViewport((width()-w)/2, (height()-h)/2, w, h, 0, 1);
            pass.SetPipeline(pipeline);
            pass.SetBindGroup(0,group);
            pass.Draw(3);
            pass.End();
            auto commands = encoder.Finish();
            queue().Submit(1,&commands);
        }
    };
}

int main()
{
    WebGPUWindow::run(std::make_shared<Wobble>());
}
