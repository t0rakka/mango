/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/webgpu/render_target.hpp>
#include <mango/webgpu/webgpu.hpp>

namespace mango::webgpu
{
    namespace
    {
        using TF = wgpu::TextureFormat;
        constexpr auto shader = R"(
            struct Options { mode: u32, exposure: f32, headroom: f32, transfer: i32 }
            @group(0) @binding(0) var source: texture_2d<f32>;
            @group(0) @binding(1) var filtering: sampler;
            @group(0) @binding(2) var<uniform> opt: Options;
            struct Vertex { @builtin(position) pos: vec4f, @location(0) uv: vec2f }
            @vertex fn vs(@builtin(vertex_index) i: u32) -> Vertex {
                let uv = vec2f(f32((i << 1u) & 2u), f32(i & 2u));
                return Vertex(vec4f(uv * vec2f(2,-2) + vec2f(-1,1),0,1),uv);
            }
            fn tonemap(c: vec3f) -> vec3f {
                // Vulkan's photographic shoulder applies the same gain to all channels.
                if (opt.mode == 1u) {
                    let peak = max(c.r, max(c.g,c.b));
                    let knee = 0.75 * opt.headroom;
                    if (opt.headroom > 0 && peak > knee) {
                        let span = opt.headroom - knee;
                        let excess = peak - knee;
                        return c * ((knee + span * excess / (span + excess)) / peak);
                    }
                }
                if (opt.mode == 2u) { return c / (1 + c); }
                if (opt.mode == 3u) {
                    return saturate((c * (2.51*c + 0.03)) / (c * (2.43*c + 0.59) + 0.14));
                }
                return c;
            }
            @fragment fn fs(v: Vertex) -> @location(0) vec4f {
                let sampleColor = textureSample(source, filtering, v.uv);
                var c = tonemap(max(sampleColor.rgb * opt.exposure, vec3f(0)));
                if (opt.transfer > 0) {
                    c = select(1.055*pow(c,vec3f(1.0/2.4))-0.055,12.92*c,c<=vec3f(0.0031308));
                } else if (opt.transfer < 0) {
                    c = select(pow((c+0.055)/1.055,vec3f(2.4)),c/12.92,c<=vec3f(0.04045));
                }
                return vec4f(c, sampleColor.a);
            }
        )";
    }

    struct RenderTarget::Impl
    {
        wgpu::Device device;
        RenderTargetFormat type;
        wgpu::Texture texture;
        wgpu::TextureView view;
        wgpu::RenderPipeline pipeline;
        wgpu::BindGroup group;
        TF output = TF::Undefined;
        struct Params
        {
            u32 mode;
            float exposure, headroom;
            s32 transfer;
            bool operator==(const Params&) const = default;
        } params {};
    };

    RenderTarget::RenderTarget(const wgpu::Device& device, RenderTargetFormat type, u32 width, u32 height)
        : m(std::make_unique<Impl>())
    {
        m->device = device;
        m->type = type;
        resize(width, height);
    }

    RenderTarget::~RenderTarget() = default;
    RenderTarget::operator bool() const { return bool(m->view); }
    RenderTargetFormat RenderTarget::targetFormat() const { return m->type; }
    const wgpu::Texture& RenderTarget::image() const { return m->texture; }
    const wgpu::TextureView& RenderTarget::view() const { return m->view; }
    TF RenderTarget::format() const
    {
        return m->type == RenderTargetFormat::Float16 ? TF::RGBA16Float :
               m->type == RenderTargetFormat::SRGB8 ? TF::RGBA8UnormSrgb : TF::RGBA8Unorm;
    }

    void RenderTarget::resize(u32 width, u32 height)
    {
        using namespace wgpu;
        if (m->texture && width == m->texture.GetWidth() && height == m->texture.GetHeight())
            return;
        m->group = nullptr;
        m->texture = nullptr;
        m->view = nullptr;
        if (!width || !height)
            return;
        TextureDescriptor desc;
        desc.size = { width, height, 1 };
        desc.format = format();
        desc.usage = TextureUsage::RenderAttachment | TextureUsage::TextureBinding |
                     TextureUsage::CopySrc | TextureUsage::CopyDst;
        if (m->type != RenderTargetFormat::SRGB8)
            desc.usage |= TextureUsage::StorageBinding;
        m->texture = m->device.CreateTexture(&desc);
        m->view = m->texture.CreateView();
    }

    void RenderTarget::clear(const wgpu::CommandEncoder& encoder, wgpu::Color color)
    {
        if (!m->view)
            return;
        wgpu::RenderPassColorAttachment attachment;
        attachment.view = m->view;
        attachment.loadOp = wgpu::LoadOp::Clear;
        attachment.storeOp = wgpu::StoreOp::Store;
        attachment.clearValue = color;
        wgpu::RenderPassDescriptor pass;
        pass.colorAttachmentCount = 1;
        pass.colorAttachments = &attachment;
        encoder.BeginRenderPass(&pass).End();
    }

    void RenderTarget::resolve(const wgpu::CommandEncoder& encoder, const wgpu::TextureView& target,
                               TF output, OutputTransformOptions options)
    {
        using namespace wgpu;
        if (!m->view)
            return;
        if (m->output != output || !m->pipeline)
        {
            auto module = createShader(m->device, shader);
            ColorTargetState state;
            state.format = output;
            FragmentState fragment;
            fragment.module = module;
            fragment.entryPoint = "fs";
            fragment.targetCount = 1;
            fragment.targets = &state;
            RenderPipelineDescriptor desc;
            desc.vertex.module = module;
            desc.vertex.entryPoint = "vs";
            desc.fragment = &fragment;
            m->pipeline = m->device.CreateRenderPipeline(&desc);
            m->output = output;
            m->group = nullptr;
        }
        const bool srgb = output == TF::RGBA8UnormSrgb || output == TF::BGRA8UnormSrgb;
        const bool hdr = m->type == RenderTargetFormat::Float16;
        Impl::Params params { hdr ? u32(options.tonemap) : 0, hdr ? options.exposure : 1,
                              options.headroom, int(m->type != RenderTargetFormat::UNORM8) - int(srgb) };
        if (!m->group || m->params != params)
        {
            // Immutable per resolve so two different exposures can share one command buffer.
            m->params = params;
            SamplerDescriptor sampler;
            sampler.magFilter = sampler.minFilter = FilterMode::Linear;
            BindGroupEntry bindings[3];
            bindings[0].binding = 0;
            bindings[0].textureView = m->view;
            bindings[1].binding = 1;
            bindings[1].sampler = m->device.CreateSampler(&sampler);
            bindings[2].binding = 2;
            bindings[2].buffer = createBuffer(m->device, BufferUsage::Uniform, sizeof(params), &params);
            BindGroupDescriptor group;
            group.layout = m->pipeline.GetBindGroupLayout(0);
            group.entryCount = 3;
            group.entries = bindings;
            m->group = m->device.CreateBindGroup(&group);
        }
        RenderPassColorAttachment color;
        color.view = target;
        color.loadOp = LoadOp::Clear;
        color.storeOp = StoreOp::Store;
        RenderPassDescriptor desc;
        desc.colorAttachmentCount = 1;
        desc.colorAttachments = &color;
        auto pass = encoder.BeginRenderPass(&desc);
        pass.SetPipeline(m->pipeline);
        pass.SetBindGroup(0, m->group);
        pass.Draw(3);
        pass.End();
    }
}
