/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <map>
#include <mango/image/decoder.hpp>
#include <webgpu/webgpu_cpp.h>

namespace mango::webgpu
{
    struct BlockTarget
    {
        u32 compression = image::TextureCompression::NONE; // ImageDecodeOptions::compression
        wgpu::TextureFormat format = wgpu::TextureFormat::Undefined;
        explicit operator bool() const { return format != wgpu::TextureFormat::Undefined; }
    };

    // Snapshot of features enabled on the device, independent of adapter support.
    struct TextureCapabilities
    {
        bool bc = false;
        bool etc2 = false;
        bool astc = false;

        TextureCapabilities() = default;
        explicit TextureCapabilities(const wgpu::Device& device);
        wgpu::TextureFormat blockFormat(u32 compression) const;
        u32 preferredEncoding(wgpu::TextureFormat source) const;
        bool canEncode(u32 compression) const;
        u32 basisTargets() const;
        BlockTarget select(const image::ImageHeader& header) const;
    };

    // Row pitch is in bytes. Raw block buffers do not require hardware sampling support.
    struct BlockBuffer
    {
        wgpu::Buffer buffer;
        u32 compression = 0;
        u32 width = 0, height = 0, pitch = 0;
    };

    // Encode every supplied mip level on the GPU. The returned texture is ready for later
    // submissions on the same queue. Null indicates unsupported input.
    class TextureCompressor : private NonCopyable
    {
        wgpu::Device m_device;
        TextureCapabilities m_caps;
        wgpu::ShaderModule m_shader;
        std::map<u32, wgpu::ComputePipeline> m_pipelines;
        wgpu::Buffer m_scratch;
        std::map<u32, wgpu::ComputePipeline> m_decoders;
        void dispatch(const wgpu::CommandEncoder& encoder, const wgpu::Texture& source, u32 level,
                      const BlockBuffer& dst, const wgpu::PassTimestampWrites* timestamps = nullptr);

    public:
        explicit TextureCompressor(const wgpu::Device& device);
        // Raw encode operates on one level. Decompression produces linear RGBA16Float.
        static bool canEncodeBlocks(u32 compression);
        static bool canDecodeBlocks(u32 compression);
        BlockBuffer encodeBlocks(const wgpu::Texture& source, u32 compression, u32 level = 0,
                                 const wgpu::PassTimestampWrites* timestamps = nullptr);
        wgpu::Texture decompress(const BlockBuffer& source);
        bool decodeBlocks(const wgpu::CommandEncoder& encoder, const BlockBuffer& source,
                          const wgpu::Texture& dst, u32 level, bool srgb = false);
        wgpu::Texture compress(const wgpu::Texture& source, u32 compression = image::TextureCompression::NONE);
    };
}
