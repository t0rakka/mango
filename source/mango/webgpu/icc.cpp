/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <mango/webgpu/webgpu.hpp>
#include "icc.hpp"

namespace mango::webgpu::detail
{
    wgpu::Texture IccCompute::apply(const wgpu::Device& device, const wgpu::Texture& source,
                                    const image::detail::IccTable& table, TextureMipmapMode mode,
                                    MipGenerator& generator)
    {
        using namespace wgpu;
        if (!pipeline)
        {
            ComputePipelineDescriptor desc;
            desc.compute.module = createShader(device, R"(
                @group(0) @binding(0) var pixels: texture_2d<f32>;
                @group(0) @binding(1) var<storage, read> lut: array<vec4f,768>;
                @group(0) @binding(2) var outputImage: texture_storage_2d<rgba8unorm,write>;
                @compute @workgroup_size(16,8)
                fn convert(@builtin(global_invocation_id) id: vec3u) {
                    if any(id.xy >= textureDimensions(pixels)) { return; }
                    let pixel = textureLoad(pixels, id.xy, 0);
                    let code = vec3u(round(pixel.rgb * 255));
                    let c = saturate(lut[code.r].rgb + lut[256u+code.g].rgb + lut[512u+code.b].rgb);
                    let srgb = select(1.055*pow(c,vec3f(1.0/2.4))-0.055,12.92*c,c<=vec3f(0.0031308));
                    textureStore(outputImage, id.xy, vec4f(srgb,pixel.a));
                }
            )");
            desc.compute.entryPoint = "convert";
            pipeline = device.CreateComputePipeline(&desc);
        }

        TextureDescriptor desc;
        desc.size = { source.GetWidth(), source.GetHeight(), 1 };
        desc.format = TextureFormat::RGBA8Unorm;
        desc.usage = TextureUsage::StorageBinding | TextureUsage::CopySrc;
        auto scratch = device.CreateTexture(&desc);
        desc.format = TextureFormat::RGBA8UnormSrgb;
        desc.usage = TextureUsage::TextureBinding | TextureUsage::CopyDst | TextureUsage::CopySrc;
        desc.mipLevelCount = source.GetMipLevelCount();
        if (mode != TextureMipmapMode::None)
        {
            desc.mipLevelCount = textureLevelCount(desc.size.width, desc.size.height);
            desc.usage |= TextureUsage::RenderAttachment;
        }
        auto result = device.CreateTexture(&desc);
        BindGroupEntry entries[3];
        entries[0].binding = 0;
        entries[1].binding = 1;
        entries[1].buffer = createBuffer(device, BufferUsage::Storage, sizeof(table), &table);
        entries[2].binding = 2;
        entries[2].textureView = scratch.CreateView();
        BindGroupDescriptor group;
        group.layout = pipeline.GetBindGroupLayout(0);
        group.entryCount = 3;
        group.entries = entries;
        auto encoder = device.CreateCommandEncoder();
        for (u32 level = 0; level < source.GetMipLevelCount(); ++level)
        {
            TextureViewDescriptor view;
            view.baseMipLevel = level;
            view.mipLevelCount = 1;
            entries[0].textureView = source.CreateView(&view);
            Extent3D size { std::max(1u, desc.size.width >> level), std::max(1u, desc.size.height >> level), 1 };
            auto pass = encoder.BeginComputePass();
            pass.SetPipeline(pipeline);
            pass.SetBindGroup(0, device.CreateBindGroup(&group));
            pass.DispatchWorkgroups((size.width + 15) / 16, (size.height + 7) / 8);
            pass.End();
            TexelCopyTextureInfo src, dst;
            src.texture = scratch;
            dst.texture = result;
            dst.mipLevel = level;
            encoder.CopyTextureToTexture(&src, &dst, &size);
        }
        if (mode != TextureMipmapMode::None && desc.mipLevelCount > 1)
            generator.encode(device, encoder, result, mode);
        auto commands = encoder.Finish();
        device.GetQueue().Submit(1, &commands);
        return result;
    }
}
