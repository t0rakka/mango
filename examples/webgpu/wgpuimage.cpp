/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <cstdio>
#include <emscripten/emscripten.h>
#include <mango/core/timer.hpp>
#include <mango/image/surface.hpp>
#include <mango/webgpu/texture_decoder.hpp>
#include <mango/webgpu/texture_compressor.hpp>
#include <mango/webgpu/webgpu.hpp>
#include "jpeg_check.hpp"
#include "bc_check.hpp"

using namespace mango;
using namespace mango::webgpu;

namespace
{
    constexpr auto shader = R"(
        struct Vertex {
            @builtin(position) position: vec4f,
            @location(0) uv: vec2f,
        }
        @vertex fn vs(@builtin(vertex_index) i: u32) -> Vertex {
            let uv = vec2f(f32((i << 1u) & 2u), f32(i & 2u));
            return Vertex(vec4f(uv * vec2f(2, -2) + vec2f(-1, 1), 0, 1), uv);
        }

        @group(0) @binding(0) var picture: texture_2d<f32>;
        @group(0) @binding(1) var filtering: sampler;

        @fragment fn fs(v: Vertex) -> @location(0) vec4f {
            let pixel = textureSample(picture, filtering, v.uv);
            let tile = vec2u(v.position.xy) / 16u;
            let gray = select(0.08, 0.16, ((tile.x + tile.y) & 1u) != 0u);
            let rgb = mix(vec3f(gray), pixel.rgb, pixel.a);
            // Texture sampling and compositing are linear. The canvas is UNORM.
            let srgb = select(1.055 * pow(rgb, vec3f(1.0 / 2.4)) - 0.055,
                              12.92 * rgb, rgb <= vec3f(0.0031308));
            return vec4f(srgb, 1);
        }
    )";

    class ImageWindow : public WebGPUWindow
    {
        wgpu::RenderPipeline m_pipeline;
        wgpu::BindGroup m_group;
        u32 m_width = 0, m_height = 0;
        TextureDecoder::Handle m_request = 0;
        std::unique_ptr<TextureCompressor> m_compressor;
        std::unique_ptr<TextureDecoder> m_decoder;
        std::shared_ptr<jpeg_check::Check> m_check;

        void display(const wgpu::Texture& texture, wgpu::FilterMode filter)
        {
            m_width = texture.GetWidth();
            m_height = texture.GetHeight();
            wgpu::SamplerDescriptor sampler;
            sampler.magFilter = sampler.minFilter = filter;
            wgpu::BindGroupEntry entries[2];
            entries[0].binding = 0;
            entries[0].textureView = texture.CreateView();
            entries[1].binding = 1;
            entries[1].sampler = device().CreateSampler(&sampler);
            wgpu::BindGroupDescriptor group;
            group.layout = m_pipeline.GetBindGroupLayout(0);
            group.entryCount = 2;
            group.entries = entries;
            m_group = device().CreateBindGroup(&group);
        }

        void load(const std::string& filename, TextureDecodePath path = TextureDecodePath::Cpu, bool encode = false)
        {
            m_decoder->cancel(m_request);
            filesystem::File file(filename);
            auto request = m_decoder->decode(file, filename, [this, filename, encode, timer = Timer()](const TextureResult& result)
            {
                if (result.status == TextureStatus::Cancelled)
                    return;
                m_request = 0;
                if (result.status == TextureStatus::Failed)
                {
                    onError(result.error);
                    return;
                }
                if (encode)
                {
                    if (auto bc = m_compressor->compress(result.image))
                    {
                        const double ready = timer.us() / 1000.0;
                        display(bc, wgpu::FilterMode::Linear);
                        std::printf("%s  %u x %u  |  READY %.2f ms  |  %s JPEG to BC7 (queued)\n",
                            filename.c_str(), m_width, m_height, ready,
                            result.path == TextureDecodePath::Compute ? "GPU" : "CPU");
                    }
                    else
                    {
                        display(result.image, wgpu::FilterMode::Linear);
                        std::puts("BC7 encoding unavailable, keeping RGBA8");
                    }
                    return;
                }
                const double ready = timer.us() / 1000.0;
                display(result.image, wgpu::FilterMode::Linear);
                std::printf("%s  %u x %u  |  READY %.2f ms  |  ", filename.c_str(), m_width, m_height, ready);
                if (result.path == TextureDecodePath::Blocks)
                {
                    using TC = image::TextureCompression;
                    const char* name = result.compression == TC::BC7_UNORM ? "BC7" :
                                       result.compression == TC::BC6H_UF16 ? "BC6H" :
                                       result.compression == TC::ASTC_UNORM_4x4 ? "ASTC 4x4" :
                                       result.compression == TC::ETC2_RGBA ? "ETC2" : "native blocks";
                    std::printf("%s  |  prepare %.2f ms  |  upload submission %.2f ms\n",
                        name, result.prepare_us / 1000.0, result.upload_us / 1000.0);
                }
                else if (result.path == TextureDecodePath::Compute)
                {
                    std::printf("GPU JPEG  |  ");
                    if (result.gpu_ns)
                        std::printf("decode %.2f ms  |  ", result.gpu_ns / 1e6);
                    std::printf("prepare %.2f ms  |  setup to readback %.2f ms\n",
                        result.prepare_us / 1000.0, result.compute_us / 1000.0);
                }
                else
                {
                    std::printf("CPU decode %.2f ms  |  upload submission %.2f ms",
                        result.decode_us / 1000.0, result.upload_us / 1000.0);
                    if (!result.fallback.empty())
                        std::printf("  |  CPU fallback: %s", result.fallback.c_str());
                    std::printf("\n");
                }
            }, path);
            m_request = request.handle;
            if (!request)
                onError(request.error);
        }

        void pattern()
        {
            m_decoder->cancel(m_request);
            m_request = 0;
            // Five pixels in a padded row, then a flipped BGR patch in the center.
            image::Bitmap base(5, 2, image::Format(32, image::Format::UNORM, image::Format::RGBA, 8, 8, 8, 8), 32);
            base.clear(1, 1, 1, 1);
            auto texture = createTexture(device(), base);
            const u8 pixels[] = {
                255,255,0, 255,0,255, 0,255,255,
                0,0,255,   0,255,0,   255,0,0
            };
            image::Surface patch(3, 2, image::Format(24, image::Format::UNORM, image::Format::BGR, 8, 8, 8), 9, pixels);
            image::Surface flipped(patch, true);
            if (!uploadTexture(queue(), texture, flipped, 1, 0) || uploadTexture(queue(), texture, patch, 3, 0))
            {
                onError("Partial texture upload check failed.");
                return;
            }
            display(texture, wgpu::FilterMode::Nearest);
            std::puts("Upload check  |  RGB above CMY, white edges");
        }

        void onDeviceReady() override
        {
            auto module = createShader(device(), shader);
            wgpu::ColorTargetState target;
            target.format = format();
            wgpu::FragmentState fragment;
            fragment.module = module;
            fragment.entryPoint = "fs";
            fragment.targetCount = 1;
            fragment.targets = &target;
            wgpu::RenderPipelineDescriptor desc;
            desc.vertex.module = module;
            desc.vertex.entryPoint = "vs";
            desc.fragment = &fragment;
            m_pipeline = device().CreateRenderPipeline(&desc);
            m_compressor = std::make_unique<TextureCompressor>(device());
            const TextureCapabilities caps(device());
            std::printf("WebGPU texture sampling: BC1-7 %s, ETC2/EAC %s, ASTC %s\n",
                caps.bc ? "yes" : "no", caps.etc2 ? "yes" : "no", caps.astc ? "yes" : "no");
            m_decoder = std::make_unique<TextureDecoder>(device(), TextureDecoder::Scheduling::Automatic);
            const int key = EM_ASM_INT({ return Module.initialTest; });
            if (!onKey("Digit" + std::to_string(key), true, false))
                load("conquer.jpg");
        }

        bool onKey(std::string_view code, bool pressed, bool repeat) override
        {
            if (!pressed || repeat)
                return false;
            if (code == "Digit0")
                load("conquer.jpg", TextureDecodePath::Compute, true);
            else if (code == "Digit1")
                load("conquer.jpg");
            else if (code == "Digit2")
                load("conquer.jpg", TextureDecodePath::Compute);
            else if (code == "Digit3")
                load("ball.png");
            else if (code == "Digit4")
                pattern();
            else if (code == "Digit5")
            {
                if (!m_check || !m_check->pending)
                {
                    m_check = std::make_shared<jpeg_check::Check>();
                    m_check->device = device();
                    m_check->run(*m_decoder);
                }
            }
#if defined(IMAGE_FORMAT_KTX2)
            else if (code == "Digit6")
                load("etc1s_red5.ktx2", TextureDecodePath::Blocks);
            else if (code == "Digit7")
                load("uastc_piwelflower.ktx2", TextureDecodePath::Blocks);
            else if (code == "Digit8")
                load("uastc_hdr_entrance.ktx2", TextureDecodePath::Blocks);
#endif
            else if (code == "Digit9")
                bc_check::run(device(), *m_compressor);
            else
                return false;
            return true;
        }

        void onDraw(const wgpu::TextureView& target, double) override
        {
            wgpu::RenderPassColorAttachment color;
            color.view = target;
            color.loadOp = wgpu::LoadOp::Clear;
            color.storeOp = wgpu::StoreOp::Store;
            color.clearValue = { 0.04, 0.06, 0.09, 1 };
            wgpu::RenderPassDescriptor desc;
            desc.colorAttachmentCount = 1;
            desc.colorAttachments = &color;
            auto encoder = device().CreateCommandEncoder();
            auto pass = encoder.BeginRenderPass(&desc);
            if (m_group)
            {
                float scale = std::min(float(width()) / m_width, float(height()) / m_height);
                float w = m_width * scale;
                float h = m_height * scale;
                pass.SetViewport((width() - w) / 2, (height() - h) / 2, w, h, 0, 1);
                pass.SetPipeline(m_pipeline);
                pass.SetBindGroup(0, m_group);
                pass.Draw(3);
            }
            pass.End();
            auto commands = encoder.Finish();
            queue().Submit(1, &commands);
        }
    };
}

int main()
{
    WebGPUWindow::run(std::make_shared<ImageWindow>());
}
