/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include "../image/icc.hpp"
#include "mipmap.hpp"

namespace mango::webgpu::detail
{
    class IccCompute
    {
        wgpu::ComputePipeline pipeline;

    public:
        wgpu::Texture apply(const wgpu::Device& device, const wgpu::Texture& source,
                            const image::detail::IccTable& table, TextureMipmapMode mode,
                            MipGenerator& generator);
    };
}
