/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <array>
#include <numeric>
#include <cstdio>
#include <mango/core/timer.hpp>
#include <mango/image/surface.hpp>
#include <mango/webgpu/texture_decoder.hpp>
#include <mango/webgpu/texture_compressor.hpp>
#include <mango/webgpu/webgpu.hpp>
#include <mango/webgpu/render_target.hpp>
#include "jpeg_check.hpp"
#include "bc_check.hpp"
#include "codec_check.hpp"
#include "hdr_check.hpp"

using namespace mango;
using namespace mango::webgpu;

namespace
{
    enum class Demo { Jpeg, Png, Upload, JpegCheck, BcCheck, CodecCheck, Encode, Etc1s, Uastc, Hdr };
    constexpr Demo demo = Demo::MANGO_IMAGE_DEMO;

    constexpr auto shader = R"(
        override linearOutput: bool = false;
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
            if (linearOutput) { return vec4f(rgb, 1); }
            // Texture sampling and compositing are linear. The canvas is UNORM.
            let srgb = select(1.055 * pow(rgb, vec3f(1.0 / 2.4)) - 0.055,
                              12.92 * rgb, rgb <= vec3f(0.0031308));
            return vec4f(srgb, 1);
        }
    )";

    class ImageWindow : public WebGPUWindow
    {
        std::unique_ptr<RenderTarget> m_scene;
        bool preferHDR() const override { return demo == Demo::Hdr; }
        wgpu::RenderPipeline m_pipeline;
        wgpu::BindGroup m_group;
        u32 m_width = 0, m_height = 0;
        TextureDecoder::Handle m_request = 0;
        std::unique_ptr<TextureCompressor> m_compressor;
        std::unique_ptr<TextureDecoder> m_decoder;

        void display(const wgpu::Texture& texture, wgpu::FilterMode filter)
        {
            m_width = texture.GetWidth();
            m_height = texture.GetHeight();
            wgpu::SamplerDescriptor sampler;
            sampler.magFilter = sampler.minFilter = filter;
            if (texture.GetMipLevelCount() > 1)
                sampler.mipmapFilter = wgpu::MipmapFilterMode::Linear;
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

        static constexpr int sampleCount = 5;
        using Timings = std::array<double, sampleCount>;
        Timings m_ready, m_decode, m_stage;

        static double median(Timings values)
        {
            std::sort(values.begin(), values.end());
            return values[sampleCount / 2];
        }

        // Reuse the decoder and run one request at a time. Sample zero
        // primes the actual upload/compute path, including shader compilation.
        void benchmark(TextureDecodePath path, int run = 0, bool compare = false)
        {
            const bool gpu = path == TextureDecodePath::Compute;
            const char* name = gpu ? "GPU" : "CPU";
            if (!run)
            {
                m_decoder->cancel(m_request);
                std::printf("%s  Warming up…\n", name);
            }

            filesystem::File file("conquer.jpg");
            auto request = m_decoder->decode(file, "conquer.jpg",
                [this, path, run, compare, gpu, name, timer = Timer()](const TextureResult& result)
            {
                const double ready = timer.us() / 1000.0;
                if (result.status == TextureStatus::Cancelled)
                    return;
                m_request = 0;
                if (result.status == TextureStatus::Failed)
                {
                    onError(result.error);
                    return;
                }
                if (result.path != path)
                {
                    display(result.image, wgpu::FilterMode::Linear);
                    std::printf("%s  CPU fallback · %s\n", name, result.fallback.c_str());
                    return;
                }
                if (!run)
                {
                    display(result.image, wgpu::FilterMode::Linear);
                    std::printf("Warmup %s IMAGE: %.2f ms (excluded)\n", name, ready);
                    std::printf("%s  Measuring…\n", name);
                }
                else
                {
                    m_ready[run - 1] = ready;
                    m_decode[run - 1] = gpu ? result.gpu_ns / 1e6 : result.decode_us / 1000.0;
                    m_stage[run - 1] = (gpu ? result.prepare_us : result.upload_us) / 1000.0;
                }
                if (run < sampleCount)
                {
                    benchmark(path, run + 1, compare);
                    return;
                }

                display(result.image, wgpu::FilterMode::Linear);
                const double total = std::accumulate(m_ready.begin(), m_ready.end(), 0.0);
                const double rate = double(m_width) * m_height * sampleCount / (total * 1000.0);
                std::printf("%s IMAGE: %.2f ms  |  %.0f MP/s", name, median(m_ready), rate);
                if (const double decode = median(m_decode); decode > 0)
                    std::printf("  |  decode %.2f ms", decode);
                std::printf("  |  %s %.2f ms\n", gpu ? "prepare" : "upload submission", median(m_stage));
                if (compare)
                    benchmark(TextureDecodePath::Compute);
            }, path);
            m_request = request.handle;
            if (!request)
                onError(request.error);
        }

        void load(const std::string& filename, TextureDecodePath path = TextureDecodePath::Cpu)
        {
            m_decoder->cancel(m_request);
            filesystem::File file(filename);
            auto request = m_decoder->decode(file, filename, [this, filename, timer = Timer()](const TextureResult& result)
            {
                if (result.status == TextureStatus::Cancelled)
                    return;
                m_request = 0;
                if (result.status == TextureStatus::Failed)
                {
                    onError(result.error);
                    return;
                }
                if constexpr (demo == Demo::Encode)
                {
                    using TC = image::TextureCompression;
                    const auto format = result.image.GetFormat() == wgpu::TextureFormat::RGBA8UnormSrgb
                        ? TC::BC7_UNORM_SRGB : TC::BC7_UNORM;
                    if (auto bc = m_compressor->compress(result.image, format))
                    {
                        const double ready = timer.us() / 1000.0;
                        display(bc, wgpu::FilterMode::Linear);
                        std::printf("%s  %u x %u  |  READY %.2f ms  |  %s JPEG to BC7 · %u levels (queued)\n",
                            filename.c_str(), m_width, m_height, ready,
                            result.path == TextureDecodePath::Compute ? "GPU" : "CPU", bc.GetMipLevelCount());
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
                if constexpr (demo == Demo::Hdr)
                    std::printf("%s  |  ", isHDR() ? "extended HDR" : "photographic SDR");
                if (result.info.levels > 1)
                    std::printf("%u source levels  |  ", result.info.levels);
                if (result.path == TextureDecodePath::Decompress)
                    std::printf("GPU decompression to RGBA16Float\n");
                else if (result.path == TextureDecodePath::Blocks)
                {
                    using TC = image::TextureCompression;
                    const char* name = result.compression == TC::BC7_UNORM ? "BC7" :
                                       result.compression == TC::BC6H_UF16 ? "BC6H" :
                                       result.compression == TC::ASTC_UNORM_4x4 ? "ASTC 4x4" :
                                       result.compression == TC::ETC2_RGBA ? "ETC2" : "native blocks";
                    std::printf("%s  |  prepare %.2f ms  |  upload submission %.2f ms\n",
                        name, result.prepare_us / 1000.0, result.upload_us / 1000.0);
                }
                else
                {
                    std::printf("CPU decode %.2f ms  |  upload submission %.2f ms",
                        result.decode_us / 1000.0, result.upload_us / 1000.0);
                    if (!result.fallback.empty())
                        std::printf("  |  CPU fallback: %s", result.fallback.c_str());
                    std::printf("\n");
                }
            }, path, demo == Demo::Encode ? TextureMipmapMode::Clamp : TextureMipmapMode::Source);
            m_request = request.handle;
            if (!request)
                onError(request.error);
        }

        void pattern()
        {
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
            if constexpr (demo == Demo::Etc1s || demo == Demo::Uastc || demo == Demo::Hdr ||
                          demo == Demo::BcCheck || demo == Demo::CodecCheck || demo == Demo::Encode)
            {
                const TextureCapabilities caps(device());
                std::printf("WebGPU texture sampling: BC1-7 %s, ETC2/EAC %s, ASTC %s\n",
                    caps.bc ? "yes" : "no", caps.etc2 ? "yes" : "no", caps.astc ? "yes" : "no");
            }

            auto module = createShader(device(), shader);
            wgpu::ColorTargetState target;
            target.format = format();
            if constexpr (demo == Demo::Hdr)
            {
                m_scene = std::make_unique<RenderTarget>(device(), RenderTargetFormat::Float16, 0, 0);
                target.format = m_scene->format();
            }
            wgpu::FragmentState fragment;
            wgpu::ConstantEntry linear;
            linear.key = "linearOutput";
            linear.value = demo == Demo::Hdr;
            fragment.constantCount = 1;
            fragment.constants = &linear;
            fragment.module = module;
            fragment.entryPoint = "fs";
            fragment.targetCount = 1;
            fragment.targets = &target;
            wgpu::RenderPipelineDescriptor desc;
            desc.vertex.module = module;
            desc.vertex.entryPoint = "vs";
            desc.fragment = &fragment;
            m_pipeline = device().CreateRenderPipeline(&desc);
            if constexpr (demo == Demo::BcCheck || demo == Demo::CodecCheck || demo == Demo::Encode)
                m_compressor = std::make_unique<TextureCompressor>(device());
            if constexpr (demo != Demo::BcCheck && demo != Demo::Upload)
                m_decoder = std::make_unique<TextureDecoder>(device(), TextureDecoder::Scheduling::Automatic);

            if constexpr (demo == Demo::Upload)
                pattern();
            else if constexpr (demo == Demo::BcCheck)
            {
                bc_check::run(device(), *m_compressor);
#ifdef MANGO_CHECK_KTX2
                m_decoder = std::make_unique<TextureDecoder>(device(), TextureDecoder::Scheduling::Automatic);
                bc_check::sourceLevels(device(), *m_decoder, TextureDecodePath::Cpu);
                bc_check::sourceLevels(device(), *m_decoder, TextureDecodePath::Blocks);
                bc_check::sourceLevels(device(), *m_decoder, TextureDecodePath::Decompress);
#endif
            }
            else if constexpr (demo == Demo::CodecCheck)
                codec_check::run(device(), *m_compressor);
            else if constexpr (demo == Demo::JpegCheck)
            {
                auto check = std::make_shared<jpeg_check::Check>();
                check->device = device();
                check->run(*m_decoder);
            }
            else if constexpr (demo == Demo::Jpeg)
                benchmark(TextureDecodePath::Cpu, 0, true);
            else if constexpr (demo == Demo::Encode)
                load("conquer.jpg", TextureDecodePath::Compute);
            else if constexpr (demo == Demo::Png)
                load("ball.png");
            else if constexpr (demo == Demo::Etc1s)
                load("etc1s_red5.ktx2", TextureDecodePath::Compute);
            else if constexpr (demo == Demo::Uastc)
                load("uastc_piwelflower.ktx2", TextureDecodePath::Compute);
            else if constexpr (demo == Demo::Hdr)
            {
                hdr_check::check(device(), *m_decoder, 16, 10000);
                hdr_check::check(device(), *m_decoder, 18, 1000);
                load("uastc_hdr_entrance.ktx2", TextureDecodePath::Compute);
            }
        }

        bool onKey(std::string_view code, bool pressed, bool repeat) override
        {
            if (demo != Demo::Jpeg || !pressed || repeat || !m_decoder)
                return false;
            if (code == "Digit1")
                benchmark(TextureDecodePath::Cpu);
            else if (code == "Digit2")
                benchmark(TextureDecodePath::Compute);
            else
                return false;
            return true;
        }

        void onDraw(const wgpu::TextureView& target, double) override
        {
            wgpu::RenderPassColorAttachment color;
            if (m_scene)
                m_scene->resize(width(), height());
            color.view = m_scene ? m_scene->view() : target;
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
            if (m_scene)
            {
                OutputTransformOptions options;
                options.headroom = isHDR() ? 0.0f : 1.0f;
                m_scene->resolve(encoder, target, format(), options);
            }
            auto commands = encoder.Finish();
            queue().Submit(1, &commands);
        }
    };
}

int main()
{
    WebGPUWindow::run(std::make_shared<ImageWindow>());
}
