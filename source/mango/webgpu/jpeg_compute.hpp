/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <memory>
#include <string>
#include <vector>
#include "mipmap.hpp"

namespace mango::webgpu::detail
{
    // Only the unstuffed scan, tables and indexing information cross the bus.
    struct JpegScan
    {
        std::vector<u32> frame;
        std::vector<u32> words;
        u32 maxChunks = 0;

        bool prepare(ConstMemory input, const TextureInfo& info, std::string& reason);
    };

    // Asynchronous WebGPU callbacks retain this ticket, never the decoder.
    struct JpegTicket
    {
        wgpu::Texture image;
        std::string error;
        u64 elapsed_us = 0;
        u64 gpu_ns = 0;
        bool mapped = false;
        bool validated = false;
        std::function<void()> notify;

        void checkReady()
        {
            if (mapped && validated && notify)
                notify();
        }
    };

    class JpegCompute
    {
        enum Stage { Seed, Odd, Even, Prefix, Write, Local, Groups, Fixup, Idct, IdctSmall, Count };
        wgpu::Buffer m_buffers[7];
        wgpu::Texture m_storage;
        wgpu::QuerySet m_queries;
        wgpu::Buffer m_resolve;
        wgpu::BindGroupLayout m_layout;
        wgpu::ComputePipeline m_pipeline[Count];

        void initialize(const wgpu::Device& device);

    public:
        std::shared_ptr<JpegTicket> submit(const wgpu::Device& device, const JpegScan& scan,
                                           TextureMipmapMode mipmaps, MipGenerator& generator, bool profile);
    };
}
