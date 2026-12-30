/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <mango/webgpu/texture_compressor.hpp>
#include <mango/webgpu/webgpu.hpp>
#include "bc_shader.hpp"

namespace mango::webgpu
{
    using TC = image::TextureCompression;
    using TF = wgpu::TextureFormat;

    TextureCapabilities::TextureCapabilities(const wgpu::Device& device)
    {
        using F = wgpu::FeatureName;
        bc = device && device.HasFeature(F::TextureCompressionBC);
        etc2 = device && device.HasFeature(F::TextureCompressionETC2);
        astc = device && device.HasFeature(F::TextureCompressionASTC);
    }

    TF TextureCapabilities::blockFormat(u32 compression) const
    {
        switch (compression)
        {
            case TC::BC1_UNORM: return bc ? TF::BC1RGBAUnorm : TF::Undefined;
            case TC::BC1_UNORM_SRGB: return bc ? TF::BC1RGBAUnormSrgb : TF::Undefined;
            case TC::BC1_UNORM_ALPHA: return bc ? TF::BC1RGBAUnorm : TF::Undefined;
            case TC::BC1_UNORM_ALPHA_SRGB: return bc ? TF::BC1RGBAUnormSrgb : TF::Undefined;
            case TC::BC2_UNORM: return bc ? TF::BC2RGBAUnorm : TF::Undefined;
            case TC::BC2_UNORM_SRGB: return bc ? TF::BC2RGBAUnormSrgb : TF::Undefined;
            case TC::BC3_UNORM: return bc ? TF::BC3RGBAUnorm : TF::Undefined;
            case TC::BC3_UNORM_SRGB: return bc ? TF::BC3RGBAUnormSrgb : TF::Undefined;
            case TC::BC4_UNORM: return bc ? TF::BC4RUnorm : TF::Undefined;
            case TC::BC4_SNORM: return bc ? TF::BC4RSnorm : TF::Undefined;
            case TC::BC5_UNORM: return bc ? TF::BC5RGUnorm : TF::Undefined;
            case TC::BC5_SNORM: return bc ? TF::BC5RGSnorm : TF::Undefined;
            case TC::BC6H_UF16: return bc ? TF::BC6HRGBUfloat : TF::Undefined;
            case TC::BC6H_SF16: return bc ? TF::BC6HRGBFloat : TF::Undefined;
            case TC::BC7_UNORM: return bc ? TF::BC7RGBAUnorm : TF::Undefined;
            case TC::BC7_UNORM_SRGB: return bc ? TF::BC7RGBAUnormSrgb : TF::Undefined;
            case TC::ETC1_RGB: return etc2 ? TF::ETC2RGB8Unorm : TF::Undefined;
            case TC::ETC2_RGB: return etc2 ? TF::ETC2RGB8Unorm : TF::Undefined;
            case TC::ETC2_SRGB: return etc2 ? TF::ETC2RGB8UnormSrgb : TF::Undefined;
            case TC::ETC2_RGB_ALPHA1: return etc2 ? TF::ETC2RGB8A1Unorm : TF::Undefined;
            case TC::ETC2_SRGB_ALPHA1: return etc2 ? TF::ETC2RGB8A1UnormSrgb : TF::Undefined;
            case TC::ETC2_RGBA: return etc2 ? TF::ETC2RGBA8Unorm : TF::Undefined;
            case TC::ETC2_SRGB_ALPHA8: return etc2 ? TF::ETC2RGBA8UnormSrgb : TF::Undefined;
            case TC::EAC_R11: return etc2 ? TF::EACR11Unorm : TF::Undefined;
            case TC::EAC_SIGNED_R11: return etc2 ? TF::EACR11Snorm : TF::Undefined;
            case TC::EAC_RG11: return etc2 ? TF::EACRG11Unorm : TF::Undefined;
            case TC::EAC_SIGNED_RG11: return etc2 ? TF::EACRG11Snorm : TF::Undefined;
            case TC::ASTC_UNORM_4x4: return astc ? TF::ASTC4x4Unorm : TF::Undefined;
            case TC::ASTC_SRGB_4x4: return astc ? TF::ASTC4x4UnormSrgb : TF::Undefined;
            case TC::ASTC_UNORM_5x4: return astc ? TF::ASTC5x4Unorm : TF::Undefined;
            case TC::ASTC_SRGB_5x4: return astc ? TF::ASTC5x4UnormSrgb : TF::Undefined;
            case TC::ASTC_UNORM_5x5: return astc ? TF::ASTC5x5Unorm : TF::Undefined;
            case TC::ASTC_SRGB_5x5: return astc ? TF::ASTC5x5UnormSrgb : TF::Undefined;
            case TC::ASTC_UNORM_6x5: return astc ? TF::ASTC6x5Unorm : TF::Undefined;
            case TC::ASTC_SRGB_6x5: return astc ? TF::ASTC6x5UnormSrgb : TF::Undefined;
            case TC::ASTC_UNORM_6x6: return astc ? TF::ASTC6x6Unorm : TF::Undefined;
            case TC::ASTC_SRGB_6x6: return astc ? TF::ASTC6x6UnormSrgb : TF::Undefined;
            case TC::ASTC_UNORM_8x5: return astc ? TF::ASTC8x5Unorm : TF::Undefined;
            case TC::ASTC_SRGB_8x5: return astc ? TF::ASTC8x5UnormSrgb : TF::Undefined;
            case TC::ASTC_UNORM_8x6: return astc ? TF::ASTC8x6Unorm : TF::Undefined;
            case TC::ASTC_SRGB_8x6: return astc ? TF::ASTC8x6UnormSrgb : TF::Undefined;
            case TC::ASTC_UNORM_8x8: return astc ? TF::ASTC8x8Unorm : TF::Undefined;
            case TC::ASTC_SRGB_8x8: return astc ? TF::ASTC8x8UnormSrgb : TF::Undefined;
            case TC::ASTC_UNORM_10x5: return astc ? TF::ASTC10x5Unorm : TF::Undefined;
            case TC::ASTC_SRGB_10x5: return astc ? TF::ASTC10x5UnormSrgb : TF::Undefined;
            case TC::ASTC_UNORM_10x6: return astc ? TF::ASTC10x6Unorm : TF::Undefined;
            case TC::ASTC_SRGB_10x6: return astc ? TF::ASTC10x6UnormSrgb : TF::Undefined;
            case TC::ASTC_UNORM_10x8: return astc ? TF::ASTC10x8Unorm : TF::Undefined;
            case TC::ASTC_SRGB_10x8: return astc ? TF::ASTC10x8UnormSrgb : TF::Undefined;
            case TC::ASTC_UNORM_10x10: return astc ? TF::ASTC10x10Unorm : TF::Undefined;
            case TC::ASTC_SRGB_10x10: return astc ? TF::ASTC10x10UnormSrgb : TF::Undefined;
            case TC::ASTC_UNORM_12x10: return astc ? TF::ASTC12x10Unorm : TF::Undefined;
            case TC::ASTC_SRGB_12x10: return astc ? TF::ASTC12x10UnormSrgb : TF::Undefined;
            case TC::ASTC_UNORM_12x12: return astc ? TF::ASTC12x12Unorm : TF::Undefined;
            case TC::ASTC_SRGB_12x12: return astc ? TF::ASTC12x12UnormSrgb : TF::Undefined;
            default: return TF::Undefined;
        }
    }

    u32 TextureCapabilities::basisTargets() const
    {
        using namespace image;
        u32 mask = 0;
        if (bc)
            mask |= SUPERCOMPRESS_BC1_UNORM | SUPERCOMPRESS_BC3_UNORM | SUPERCOMPRESS_BC4_UNORM |
                    SUPERCOMPRESS_BC5_UNORM | SUPERCOMPRESS_BC7_UNORM | SUPERCOMPRESS_BC6H_UF16;
        if (etc2)
            mask |= SUPERCOMPRESS_ETC1_RGB | SUPERCOMPRESS_ETC2_RGBA | SUPERCOMPRESS_EAC_R11 | SUPERCOMPRESS_EAC_RG11;
        if (astc)
            mask |= SUPERCOMPRESS_ASTC_RGBA_4x4;
        return mask;
    }

    BlockTarget TextureCapabilities::select(const image::ImageHeader& h) const
    {
        using namespace image;
        if (!h || h.block_transform || h.width <= 0 || h.height <= 0)
            return {};

        // WebGPU requires a block-aligned base extent. Keep the logical size
        // and sampler coordinates intact by falling back on unaligned images.
        auto target = [&](u32 compression, u32 view) -> BlockTarget
        {
            auto format = blockFormat(view);
            if (format == TF::Undefined)
                return {};
            TC tc(compression);
            if (tc.width <= 0 || tc.height <= 0 || tc.bytes <= 0 || h.width % tc.width || h.height % tc.height)
                return {};
            return { compression, format };
        };

        // Basis consumes linear transcode IDs even for sRGB payloads.
        const u32 mask = h.supercompression & basisTargets();
        if (h.supercompression & SUPERCOMPRESS_BASISU_UASTC_HDR)
        {
            if (h.linear && (mask & SUPERCOMPRESS_BC6H_UF16))
                return target(TC::BC6H_UF16, TC::BC6H_UF16);
            return {};
        }
        if (h.supercompression & (SUPERCOMPRESS_BASISU_ETC1S | SUPERCOMPRESS_BASISU_UASTC))
        {
            if (mask & SUPERCOMPRESS_BC7_UNORM)
                return target(TC::BC7_UNORM, h.linear ? TC::BC7_UNORM : TC::BC7_UNORM_SRGB);
            if (mask & SUPERCOMPRESS_ASTC_RGBA_4x4)
                return target(TC::ASTC_UNORM_4x4, h.linear ? TC::ASTC_UNORM_4x4 : TC::ASTC_SRGB_4x4);
            if (mask & SUPERCOMPRESS_ETC2_RGBA)
                return target(TC::ETC2_RGBA, h.linear ? TC::ETC2_RGBA : TC::ETC2_SRGB_ALPHA8);
            if (mask & SUPERCOMPRESS_BC3_UNORM)
                return target(TC::BC3_UNORM, h.linear ? TC::BC3_UNORM : TC::BC3_UNORM_SRGB);
            if (!h.alpha && (mask & SUPERCOMPRESS_BC1_UNORM))
                return target(TC::BC1_UNORM, h.linear ? TC::BC1_UNORM : TC::BC1_UNORM_SRGB);
            return {};
        }
        return target(h.compression, h.compression);
    }

    static u32 encoderMode(u32 compression)
    {
        switch (compression)
        {
            case TC::BC1_UNORM: case TC::BC1_UNORM_SRGB:
            case TC::BC1_UNORM_ALPHA: case TC::BC1_UNORM_ALPHA_SRGB: return 1;
            case TC::BC2_UNORM: case TC::BC2_UNORM_SRGB: return 2;
            case TC::BC3_UNORM: case TC::BC3_UNORM_SRGB: return 3;
            case TC::BC4_UNORM: return 4;
            case TC::BC5_UNORM: return 5;
            case TC::BC6H_UF16: return 6;
            case TC::BC7_UNORM: case TC::BC7_UNORM_SRGB: return 7;
            default: return 0;
        }
    }

    u32 TextureCapabilities::preferredEncoding(TF source) const
    {
        if (!bc)
            return TC::NONE;
        switch (source)
        {
            case TF::RGBA8Unorm: return TC::BC7_UNORM;
            case TF::RGBA8UnormSrgb: return TC::BC7_UNORM_SRGB;
            default: return TC::NONE; // HDR requires an explicit choice to discard alpha and sign.
        }
    }

    bool TextureCapabilities::canEncode(u32 compression) const
    {
        return bc && encoderMode(compression) != 0;
    }

    TextureCompressor::TextureCompressor(const wgpu::Device& device)
        : m_device(device), m_caps(device)
    {
    }

    wgpu::Texture TextureCompressor::compress(const wgpu::Texture& source, u32 compression)
    {
        using namespace wgpu;
        if (!source || source.GetDimension() != TextureDimension::e2D ||
            source.GetDepthOrArrayLayers() != 1 || source.GetSampleCount() != 1 ||
            !(source.GetUsage() & TextureUsage::TextureBinding))
            return {};
        const TF input = source.GetFormat();
        if (compression == TC::NONE)
            compression = m_caps.preferredEncoding(input);
        if (!m_caps.canEncode(compression))
            return {};
        if (input != TF::RGBA8Unorm && input != TF::RGBA8UnormSrgb && input != TF::RGBA16Float)
            return {};

        const u32 width = source.GetWidth();
        const u32 height = source.GetHeight();
        if (width % 4 || height % 4)
            return {};
        const TC tc(compression);
        const u32 pitch = ((width / 4 * tc.bytes + 255) / 256) * 256;
        const u64 bytes = u64(pitch) * (height / 4);
        Limits limits;
        if (m_device.GetLimits(&limits) != wgpu::Status::Success ||
            bytes > limits.maxStorageBufferBindingSize || bytes > limits.maxBufferSize)
            return {};

        auto& pipeline = m_pipelines[compression];
        if (!pipeline)
        {
            if (!m_shader)
                m_shader = createShader(m_device, detail::bc_shader);
            ConstantEntry constants[3];
            constants[0].key = "mode";
            constants[0].value = encoderMode(compression);
            constants[1].key = "srgb";
            constants[1].value = !tc.isLinear();
            constants[2].key = "punch";
            constants[2].value = compression == TC::BC1_UNORM_ALPHA || compression == TC::BC1_UNORM_ALPHA_SRGB;
            ComputePipelineDescriptor desc;
            desc.compute.module = m_shader;
            desc.compute.entryPoint = "encode";
            desc.compute.constantCount = 3;
            desc.compute.constants = constants;
            pipeline = m_device.CreateComputePipeline(&desc);
        }

        if (!m_scratch || m_scratch.GetSize() < bytes)
            m_scratch = createBuffer(m_device, BufferUsage::Storage | BufferUsage::CopySrc, size_t(bytes));
        BindGroupEntry bindings[2];
        bindings[0].binding = 0;
        bindings[1].binding = 1;
        bindings[1].buffer = m_scratch;
        bindings[1].size = bytes;
        BindGroupDescriptor group;
        group.layout = pipeline.GetBindGroupLayout(0);
        group.entryCount = 2;
        group.entries = bindings;

        auto encoder = m_device.CreateCommandEncoder();
        TextureDescriptor desc;
        desc.size = { width, height, 1 };
        desc.format = m_caps.blockFormat(compression);
        desc.mipLevelCount = source.GetMipLevelCount();
        desc.usage = TextureUsage::TextureBinding | TextureUsage::CopyDst | TextureUsage::CopySrc;
        TexelCopyTextureInfo dst;
        dst.texture = m_device.CreateTexture(&desc);
        TexelCopyBufferInfo src;
        src.buffer = m_scratch;
        TextureViewDescriptor view;
        view.mipLevelCount = 1;
        for (u32 level = 0; level < desc.mipLevelCount; ++level)
        {
            // Physical BC copy extents include the padded last block, even
            // when the logical mip is just 1x1. Reuse scratch after each copy.
            const u32 bx = (std::max(1u, width >> level) + 3) / 4;
            const u32 by = (std::max(1u, height >> level) + 3) / 4;
            view.baseMipLevel = level;
            bindings[0].textureView = source.CreateView(&view);
            auto pass = encoder.BeginComputePass();
            pass.SetPipeline(pipeline);
            pass.SetBindGroup(0, m_device.CreateBindGroup(&group));
            pass.DispatchWorkgroups((bx + 7) / 8, (by + 7) / 8);
            pass.End();

            dst.mipLevel = level;
            src.layout.bytesPerRow = (bx * tc.bytes + 255) & ~255u;
            Extent3D extent { bx * 4, by * 4, 1 };
            encoder.CopyBufferToTexture(&src, &dst, &extent);
        }
        auto commands = encoder.Finish();
        m_device.GetQueue().Submit(1, &commands);
        return dst.texture;
    }
}
