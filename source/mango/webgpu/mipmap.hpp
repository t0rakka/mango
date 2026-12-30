/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <map>
#include <mango/webgpu/texture_decoder.hpp>

namespace mango::webgpu::detail
{
    // One cache per decoder/device. Each render pass samples only the
    // preceding level, so no temporary texture or CPU readback is needed.
    class MipGenerator
    {
        wgpu::ShaderModule m_shader;
        wgpu::Sampler m_linear;
        std::map<std::pair<wgpu::TextureFormat, TextureMipmapMode>, wgpu::RenderPipeline> m_pipelines;

    public:
        void encode(const wgpu::Device& device, const wgpu::CommandEncoder& encoder,
                    const wgpu::Texture& texture, TextureMipmapMode mode);
    };
}
