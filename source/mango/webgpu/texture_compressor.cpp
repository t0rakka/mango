/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <mango/webgpu/texture_compressor.hpp>
#include <mango/webgpu/webgpu.hpp>
#include "bc_shader.hpp"
#include "decode_bc.hpp"
#include "decode_bptc.hpp"
#include "decode_etc.hpp"
#include "decode_astc.hpp"
#include "encode_etc2.hpp"
#include "encode_etc2_a1.hpp"
#include "encode_etc2_rgba.hpp"
#include "encode_eac.hpp"
#include "encode_eac_rg.hpp"
#include "encode_astc_niepp.hpp"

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

    static const char* mobileEncoder(u32 compression)
    {
        switch (compression)
        {
            case TC::ETC2_RGB: case TC::ETC2_SRGB: return detail::encode_etc2;
            case TC::ETC2_RGB_ALPHA1: case TC::ETC2_SRGB_ALPHA1: return detail::encode_etc2_a1;
            case TC::ETC2_RGBA: case TC::ETC2_SRGB_ALPHA8: return detail::encode_etc2_rgba;
            case TC::EAC_R11: case TC::EAC_SIGNED_R11: return detail::encode_eac;
            case TC::EAC_RG11: case TC::EAC_SIGNED_RG11: return detail::encode_eac_rg;
            case TC::ASTC_UNORM_4x4: case TC::ASTC_SRGB_4x4: return detail::encode_astc_niepp;
            default: return nullptr;
        }
    }

    u32 TextureCapabilities::preferredEncoding(TF source) const
    {
        if (source != TF::RGBA8Unorm && source != TF::RGBA8UnormSrgb)
            return TC::NONE;
        const bool srgb = source == TF::RGBA8UnormSrgb;
        if (bc) return srgb ? TC::BC7_UNORM_SRGB : TC::BC7_UNORM;
        if (astc) return srgb ? TC::ASTC_SRGB_4x4 : TC::ASTC_UNORM_4x4;
        if (etc2) return srgb ? TC::ETC2_SRGB_ALPHA8 : TC::ETC2_RGBA;
        return TC::NONE;
    }

    bool TextureCapabilities::canEncode(u32 compression) const
    {
        return blockFormat(compression) != TF::Undefined && TextureCompressor::canEncodeBlocks(compression);
    }

    bool TextureCompressor::canEncodeBlocks(u32 compression)
    {
        return encoderMode(compression) || mobileEncoder(compression);
    }

    static u32 blockFormatID(u32 compression)
    {
        return compression == TC::ETC1_RGB ? 147 : TC(compression).vulkan;
    }

    bool TextureCompressor::canDecodeBlocks(u32 compression)
    {
        const u32 fmt = blockFormatID(compression);
        return (fmt >= 131 && fmt <= 184) || (fmt >= 1000066000 && fmt <= 1000066013);
    }

    TextureCompressor::TextureCompressor(const wgpu::Device& device)
        : m_device(device), m_caps(device)
    {
    }

    void TextureCompressor::dispatch(const wgpu::CommandEncoder& encoder, const wgpu::Texture& source,
                                     u32 level, const BlockBuffer& dst, const wgpu::PassTimestampWrites* timestamps)
    {
        using namespace wgpu;
        const auto compression = dst.compression;
        const TC tc(compression);
        const auto mobile = mobileEncoder(compression);
        auto& pipeline = m_pipelines[compression];
        if (!pipeline)
        {
            if (!mobile && !m_shader)
                m_shader = createShader(m_device, detail::bc_shader);
            ConstantEntry constants[3];
            constants[0].key = "mode";
            constants[0].value = encoderMode(compression);
            constants[1].key = "srgb";
            constants[1].value = !tc.isLinear();
            constants[2].key = "punch";
            constants[2].value = compression == TC::BC1_UNORM_ALPHA || compression == TC::BC1_UNORM_ALPHA_SRGB;
            ComputePipelineDescriptor desc;
            desc.compute.module = mobile ? createShader(m_device, mobile) : m_shader;
            desc.compute.entryPoint = mobile ? "main" : "encode";
            desc.compute.constantCount = mobile ? 0 : 3;
            desc.compute.constants = constants;
            pipeline = m_device.CreateComputePipeline(&desc);
        }

        TextureViewDescriptor view;
        view.baseMipLevel = level;
        view.mipLevelCount = 1;
        const u32 bx = (dst.width + 3) / 4;
        const u32 by = (dst.height + 3) / 4;
        BindGroupEntry bindings[3];
        bindings[0].binding = 0;
        bindings[0].textureView = source.CreateView(&view);
        bindings[1].binding = 1;
        bindings[1].buffer = dst.buffer;
        if (mobile)
        {
            const bool sign = compression == TC::EAC_SIGNED_R11 || compression == TC::EAC_SIGNED_RG11;
            const u32 params[] = { dst.width, dst.height, bx, dst.pitch / tc.bytes, sign, !tc.isLinear(), 0, 0 };
            bindings[2].binding = 2;
            bindings[2].buffer = createBuffer(m_device, BufferUsage::Uniform, sizeof(params), params);
        }
        BindGroupDescriptor group;
        group.layout = pipeline.GetBindGroupLayout(0);
        group.entryCount = mobile ? 3 : 2;
        group.entries = bindings;
        ComputePassDescriptor passInfo;
        passInfo.timestampWrites = timestamps;
        auto pass = encoder.BeginComputePass(&passInfo);
        pass.SetPipeline(pipeline);
        pass.SetBindGroup(0, m_device.CreateBindGroup(&group));
        pass.DispatchWorkgroups((bx + 7) / 8, (by + 7) / 8);
        pass.End();
    }

    static bool validInput(const wgpu::Texture& source)
    {
        using namespace wgpu;
        if (!source || source.GetDimension() != TextureDimension::e2D ||
            source.GetDepthOrArrayLayers() != 1 || source.GetSampleCount() != 1 ||
            !(source.GetUsage() & TextureUsage::TextureBinding))
            return false;
        const TF format = source.GetFormat();
        return format == TF::RGBA8Unorm || format == TF::RGBA8UnormSrgb || format == TF::RGBA16Float;
    }

    BlockBuffer TextureCompressor::encodeBlocks(const wgpu::Texture& source, u32 compression, u32 level,
                                                 const wgpu::PassTimestampWrites* timestamps)
    {
        using namespace wgpu;
        if (!validInput(source) || level >= source.GetMipLevelCount() || !canEncodeBlocks(compression))
            return {};
        const u32 w = std::max(1u, source.GetWidth() >> level);
        const u32 h = std::max(1u, source.GetHeight() >> level);
        const u32 pitch = (((w + 3) / 4 * TC(compression).bytes + 255) / 256) * 256;
        const u64 bytes = u64(pitch) * ((h + 3) / 4);
        Limits limits;
        if (m_device.GetLimits(&limits) != wgpu::Status::Success ||
            bytes > limits.maxStorageBufferBindingSize || bytes > limits.maxBufferSize)
            return {};
        BlockBuffer result { createBuffer(m_device, BufferUsage::Storage | BufferUsage::CopySrc, bytes),
                             compression, w, h, pitch };
        auto encoder = m_device.CreateCommandEncoder();
        dispatch(encoder, source, level, result, timestamps);
        auto commands = encoder.Finish();
        m_device.GetQueue().Submit(1, &commands);
        return result;
    }

    bool TextureCompressor::decodeBlocks(const wgpu::CommandEncoder& encoder, const BlockBuffer& src,
                                         const wgpu::Texture& dst, u32 level, bool srgb)
    {
        using namespace wgpu;
        if (!canDecodeBlocks(src.compression) || !src.buffer || !dst || !encoder ||
            !(src.buffer.GetUsage() & BufferUsage::Storage) || !(dst.GetUsage() & TextureUsage::StorageBinding) ||
            dst.GetFormat() != TF::RGBA16Float || level >= dst.GetMipLevelCount() ||
            dst.GetDimension() != TextureDimension::e2D || dst.GetDepthOrArrayLayers() != 1 ||
            std::max(1u, dst.GetWidth() >> level) != src.width || std::max(1u, dst.GetHeight() >> level) != src.height)
            return false;
        const TC tc(src.compression);
        const u64 bytes = u64(src.pitch) * tc.getBlocksY(src.height);
        Limits limits;
        if (src.pitch % tc.bytes || src.pitch < u32(tc.getBlocksX(src.width) * tc.bytes) ||
            src.buffer.GetSize() < bytes || m_device.GetLimits(&limits) != wgpu::Status::Success ||
            bytes > limits.maxStorageBufferBindingSize)
            return false;
        const u32 fmt = blockFormatID(src.compression);
        const u32 family = fmt <= 142 ? 0 : fmt <= 146 ? 1 : fmt <= 156 ? 2 : 3;
        auto& pipeline = m_decoders[family];
        if (!pipeline)
        {
            const char* shaders[] = { detail::decode_bc, detail::decode_bptc, detail::decode_etc, detail::decode_astc };
            ComputePipelineDescriptor desc;
            desc.compute.module = createShader(m_device, shaders[family]);
            desc.compute.entryPoint = "main";
            pipeline = m_device.CreateComputePipeline(&desc);
        }
        TextureViewDescriptor view;
        view.baseMipLevel = level;
        view.mipLevelCount = 1;
        const u32 params[] = { fmt, u32(tc.bytes / 4), u32(tc.width), u32(tc.height), src.pitch / tc.bytes, srgb || !tc.isLinear() };
        BindGroupEntry bindings[3];
        bindings[0].binding = 0;
        bindings[0].buffer = src.buffer;
        bindings[0].size = bytes;
        bindings[1].binding = 1;
        bindings[1].textureView = dst.CreateView(&view);
        bindings[2].binding = 2;
        bindings[2].buffer = createBuffer(m_device, BufferUsage::Uniform, sizeof(params), params);
        BindGroupDescriptor group;
        group.layout = pipeline.GetBindGroupLayout(0);
        group.entryCount = 3;
        group.entries = bindings;
        auto pass = encoder.BeginComputePass();
        pass.SetPipeline(pipeline);
        pass.SetBindGroup(0, m_device.CreateBindGroup(&group));
        pass.DispatchWorkgroups((src.width + 7) / 8, (src.height + 7) / 8);
        pass.End();
        return true;
    }

    wgpu::Texture TextureCompressor::decompress(const BlockBuffer& src)
    {
        using namespace wgpu;
        Limits limits;
        if (!src.width || !src.height || !src.buffer || m_device.GetLimits(&limits) != wgpu::Status::Success ||
            src.width > limits.maxTextureDimension2D || src.height > limits.maxTextureDimension2D)
            return {};
        TextureDescriptor desc;
        desc.size = { src.width, src.height, 1 };
        desc.format = TF::RGBA16Float;
        desc.usage = TextureUsage::TextureBinding | TextureUsage::StorageBinding | TextureUsage::CopySrc;
        auto texture = m_device.CreateTexture(&desc);
        auto encoder = m_device.CreateCommandEncoder();
        if (!decodeBlocks(encoder, src, texture, 0))
            return {};
        auto commands = encoder.Finish();
        m_device.GetQueue().Submit(1, &commands);
        return texture;
    }

    wgpu::Texture TextureCompressor::compress(const wgpu::Texture& source, u32 compression)
    {
        using namespace wgpu;
        if (!validInput(source))
            return {};
        if (compression == TC::NONE)
            compression = m_caps.preferredEncoding(source.GetFormat());
        if (!m_caps.canEncode(compression))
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

        if (!m_scratch || m_scratch.GetSize() < bytes)
            m_scratch = createBuffer(m_device, BufferUsage::Storage | BufferUsage::CopySrc, size_t(bytes));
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
        for (u32 level = 0; level < desc.mipLevelCount; ++level)
        {
            const u32 w = std::max(1u, width >> level);
            const u32 h = std::max(1u, height >> level);
            const u32 bx = (w + 3) / 4;
            const u32 by = (h + 3) / 4;
            src.layout.bytesPerRow = (bx * tc.bytes + 255) & ~255u;
            dispatch(encoder, source, level, { m_scratch, compression, w, h, src.layout.bytesPerRow });
            dst.mipLevel = level;
            Extent3D extent { bx * 4, by * 4, 1 };
            encoder.CopyBufferToTexture(&src, &dst, &extent);
        }
        auto commands = encoder.Finish();
        m_device.GetQueue().Submit(1, &commands);
        return dst.texture;
    }
}
