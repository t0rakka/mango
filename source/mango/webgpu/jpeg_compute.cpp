/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <cstring>
#include <mango/core/bits.hpp>
#include <mango/core/timer.hpp>
#include <mango/webgpu/webgpu.hpp>
#include "../jpeg/jpeg_compute_tables.hpp"
#include "jpeg_compute.hpp"
#include "jpeg_shader.hpp"

namespace mango::webgpu::detail
{
    namespace
    {
        using namespace image::jpeg::compute;

        // Scalar storage layout matches Frame in jpeg_compute.wgsl.
        struct Frame
        {
            u32 width, height, xmcu, nmcu;
            u32 xb, yb, bpm, nch;
            u32 segments, dc, ac, qt;
            s32 quant[256];
            TablesGpu tables;
        };

        // Reject oversubscribed DHTs before indexing the shared Vulkan LUT.
        bool validTable(const image::jpeg::HuffmanCodeTable& table)
        {
            int free = 1;
            int count = 0;
            for (int n : table.bits)
            {
                free = free * 2 - n;
                count += n;
                if (free <= 0 || count > 256)
                    return false;
            }
            return count > 0 && count == table.nvalues;
        }
    }

    bool JpegScan::prepare(ConstMemory input, const TextureInfo& info, std::string& reason)
    {
        auto reject = [&](const char* why)
        {
            reason = why;
            return false;
        };
        image::jpeg::JpegDecoder decoder(input);
        const auto& src = decoder.info();
        if (const char* why = classify(src))
            return reject(why);

        auto stream = decoder.extractEntropy(image::jpeg::EntropyExtract::Deferred);
        if (!stream.ok || stream.segments.empty() || !stream.scan.size)
            return reject("unsupported scan or restart layout");

        // Shorter walks expose more parallelism in one long scan. Restart
        // intervals already run independently and benefit from fewer boundaries.
        const u32 chunkBits = stream.segments.size() == 1 ? 512 : 1024;
        Frame h {};
        h.width = src.width;
        h.height = src.height;
        h.xmcu = src.xmcu;
        h.nmcu = src.xmcu * src.ymcu;
        h.xb = src.xblock;
        h.yb = src.yblock;
        h.bpm = stream.blocks_in_mcu;
        h.segments = u32(stream.segments.size());
        const u32 luma = h.xb * h.yb / 64;
        if (h.width != info.width || h.height != info.height ||
            h.bpm != luma + src.components - 1 || h.bpm > 6 ||
            (src.components == 1 && luma != 1) || h.segments > h.nmcu)
            return reject("unsupported MCU layout");

        // Bound both allocation and 32-bit bit cursors before packing.
        if (u64(h.nmcu) * h.bpm * 128 > (128u << 20) || stream.scan.size > (32u << 20))
            return reject("JPEG compute workspace limit");

        std::vector<u16> lut(8 * kLut);
        std::vector<u8> hv(8 * 256);
        bool present[8] {};
        for (const auto& t : stream.huffman)
        {
            if (unsigned(t.id) >= 4 || unsigned(t.cls) > 1 || !validTable(t))
                return reject("invalid Huffman table");
            const int slot = t.cls * 4 + t.id;
            if (present[slot])
                return reject("redefined Huffman table");
            buildSlot(t, !t.cls, lut, hv, h.tables, slot);
            present[slot] = true;
        }
        // WebAssembly and WebGPU buffers are little-endian.
        std::memcpy(h.tables.lut, lut.data(), sizeof(h.tables.lut));
        std::memcpy(h.tables.hv, hv.data(), sizeof(h.tables.hv));
        for (u32 b = 0; b < h.bpm; ++b)
        {
            const auto& block = stream.block[b];
            if (unsigned(block.component) != (b < luma ? 0 : b-luma+1) ||
                unsigned(block.dc) >= 4 || unsigned(block.ac) >= 4 ||
                !present[block.dc] || !present[block.ac + 4])
                return reject("unsupported scan order or missing table");
            int q = src.component[block.component].qt;
            if (unsigned(q) >= 4 || !src.quant[q] || src.quant_bits[q] != 8)
                return reject("unsupported quantization table");
            h.dc |= u32(block.dc) << (3*b);
            h.ac |= u32(block.ac+4) << (3*b);
            h.qt |= u32(q) << (2*b);
            std::copy_n(src.quant[q], 64, h.quant + q*64);
        }

        words.resize((stream.scan.size + 3) / 4 + 2);
        if (!decoder.packEntropy(stream, reinterpret_cast<u8*>(words.data())))
            return reject("invalid entropy segments");
        words.resize((stream.packed_bytes + 3) / 4 + 2);
        for (auto& word : words)
            word = byteswap(word);

        frame.resize(sizeof(h) / 4);
        std::vector<u32> segments;
        std::vector<u32> restart((h.nmcu + 31) / 32);
        u32 mcu = 0;
        for (const auto& segment : stream.segments)
        {
            if (!segment.packed_size || segment.mcus <= 0 || u32(segment.mcus) > h.nmcu - mcu)
                return reject("bad restart interval");
            const u32 first = h.nch;
            const u32 start = u32(segment.packed_offset * 8);
            const u32 end = start + u32(segment.packed_size * 8);
            const u32 limit = (mcu + segment.mcus)*h.bpm;
            for (u32 bit = start; bit < end; bit += chunkBits)
            {
                frame.insert(frame.end(), { bit, std::min(bit+chunkBits, end), u32(bit == start), limit });
                ++h.nch;
            }
            maxChunks = std::max(maxChunks, h.nch - first);
            segments.insert(segments.end(), { first, h.nch, mcu*h.bpm, limit });
            restart[mcu/32] |= 1u << (mcu%32);
            mcu += segment.mcus;
        }
        if (mcu != h.nmcu)
            return reject("incomplete MCU coverage");
        frame.insert(frame.end(), segments.begin(), segments.end());
        frame.insert(frame.end(), restart.begin(), restart.end());
        std::memcpy(frame.data(), &h, sizeof(h));
        return true;
    }

    void JpegCompute::initialize(const wgpu::Device& device)
    {
        using namespace wgpu;
        if (device.HasFeature(FeatureName::TimestampQuery))
        {
            QuerySetDescriptor queries;
            queries.type = QueryType::Timestamp;
            queries.count = 2;
            m_queries = device.CreateQuerySet(&queries);
            m_resolve = createBuffer(device, BufferUsage::QueryResolve | BufferUsage::CopySrc, 16);
        }
        BindGroupLayoutEntry bindings[8];
        for (u32 i = 0; i < 8; ++i)
        {
            bindings[i].binding = i;
            bindings[i].visibility = ShaderStage::Compute;
            if (i < 7)
                bindings[i].buffer.type = i < 2 ? BufferBindingType::ReadOnlyStorage : BufferBindingType::Storage;
        }
        bindings[7].storageTexture.access = StorageTextureAccess::WriteOnly;
        bindings[7].storageTexture.format = TextureFormat::RGBA8Unorm;
        bindings[7].storageTexture.viewDimension = TextureViewDimension::e2D;
        BindGroupLayoutDescriptor group;
        group.entryCount = 8;
        group.entries = bindings;
        m_layout = device.CreateBindGroupLayout(&group);

        PipelineLayoutDescriptor layout;
        layout.bindGroupLayoutCount = 1;
        layout.bindGroupLayouts = &m_layout;
        ComputePipelineDescriptor desc;
        desc.layout = device.CreatePipelineLayout(&layout);
        desc.compute.module = createShader(device, jpeg_shader);
        const char* names[Count] = { "seedWalk", "oddWalk", "evenWalk", "prefix", "writeBlocks",
                                    "dcLocal", "dcGroups", "dcWrite", "idct", "idctSmall" };
        for (int i = 0; i < Count; ++i)
        {
            desc.compute.entryPoint = names[i];
            m_pipeline[i] = device.CreateComputePipeline(&desc);
        }
    }

    std::shared_ptr<JpegTicket> JpegCompute::submit(const wgpu::Device& device, const JpegScan& scan,
                                                    TextureMipmapMode mipmaps, MipGenerator& generator, bool profile)
    {
        using namespace wgpu;
        auto ticket = std::make_shared<JpegTicket>();
        Frame h;
        std::memcpy(&h, scan.frame.data(), sizeof(h));
        const u32 blocks = h.nmcu*h.bpm;
        const u32 tiles = (h.nmcu+511)/512;
        const size_t sizes[] = { scan.frame.size()*4, scan.words.size()*4,
            h.nch*2*24, blocks*128, blocks*4, tiles*16, 8 };
        Limits limits;
        if (device.GetLimits(&limits) != wgpu::Status::Success ||
            limits.maxStorageBuffersPerShaderStage < 7 ||
            *std::max_element(std::begin(sizes), std::end(sizes)) > limits.maxStorageBufferBindingSize)
        {
            ticket->error = "WebGPU storage limits";
            ticket->validated = ticket->mapped = true;
            return ticket;
        }

        Timer timer;
        device.PushErrorScope(ErrorFilter::Validation);
        if (!m_layout)
            initialize(device);

        // A submission consumes all inputs and scratch before the next
        // queue write. Keep one workspace per decoder, including on cancellation.
        auto queue = device.GetQueue();
        auto encoder = device.CreateCommandEncoder();
        BindGroupEntry entries[8];
        for (u32 i = 0; i < 7; ++i)
        {
            auto& buffer = m_buffers[i];
            if (!buffer || buffer.GetSize() < sizes[i])
            {
                BufferUsage usage = BufferUsage::Storage | BufferUsage::CopyDst;
                if (i == 6)
                    usage |= BufferUsage::CopySrc;
                buffer = createBuffer(device, usage, sizes[i]);
            }
            entries[i].binding = i;
            entries[i].buffer = buffer;
            entries[i].size = sizes[i];
        }
        queue.WriteBuffer(m_buffers[0], 0, scan.frame.data(), sizes[0]);
        queue.WriteBuffer(m_buffers[1], 0, scan.words.data(), sizes[1]);
        // Only sparse coefficients, DC deltas and verification flags need
        // clearing. The walk and predictor passes overwrite their outputs.
        for (u32 i : { 3u, 4u, 6u })
            encoder.ClearBuffer(m_buffers[i], 0, sizes[i]);

        TextureDescriptor texture;
        texture.size = { h.width, h.height, 1 };
        texture.format = TextureFormat::RGBA8Unorm;
        texture.usage = TextureUsage::StorageBinding | TextureUsage::CopySrc;
        // Each submission copies into its own sRGB texture before the next
        // submission can overwrite the intermediate on the same queue.
        if (!m_storage || m_storage.GetWidth() != h.width || m_storage.GetHeight() != h.height)
            m_storage = device.CreateTexture(&texture);
        entries[7].binding = 7;
        entries[7].textureView = m_storage.CreateView();
        BindGroupDescriptor desc;
        desc.layout = m_layout;
        desc.entryCount = 8;
        desc.entries = entries;
        auto group = device.CreateBindGroup(&desc);

        ComputePassDescriptor passDesc;
        PassTimestampWrites timestamps;
        if (m_queries)
        {
            timestamps.querySet = m_queries;
            timestamps.beginningOfPassWriteIndex = 0;
            timestamps.endOfPassWriteIndex = 1;
            passDesc.timestampWrites = &timestamps;
        }
        auto pass = encoder.BeginComputePass(&passDesc);
        pass.SetBindGroup(0, group);
        auto dispatch = [&](Stage stage, u32 x, u32 y = 1)
        {
            pass.SetPipeline(m_pipeline[stage]);
            pass.DispatchWorkgroups(x, y);
        };
        const u32 groups = (h.nch+63)/64;
        dispatch(Seed, groups);
        // Each round fixes at least one more boundary per segment. Run
        // pairs so the prefix always reads bank zero. Verify after 24 rounds
        // even on long scans, falling back if speculative walks disagree.
        const u32 pairs = std::min(12u, scan.maxChunks / 2);
        for (u32 i = 0; i < pairs; ++i)
        {
            dispatch(Odd, groups);
            dispatch(Even, groups);
        }
        dispatch(Prefix, h.segments);
        dispatch(Write, groups);
        dispatch(Local, tiles);
        dispatch(Groups, 1);
        dispatch(Fixup, tiles);
        dispatch(h.bpm <= 3 ? IdctSmall : Idct, h.xmcu, h.nmcu/h.xmcu);
        pass.End();

        // The sampled texture keeps the same default sRGB view as a CPU upload.
        texture.format = profile ? TextureFormat::RGBA8Unorm : TextureFormat::RGBA8UnormSrgb;
        texture.usage = TextureUsage::TextureBinding | TextureUsage::CopyDst | TextureUsage::CopySrc;
        if (mipmaps != TextureMipmapMode::None)
        {
            texture.mipLevelCount = textureLevelCount(h.width, h.height);
            texture.usage |= TextureUsage::RenderAttachment;
        }
        ticket->image = device.CreateTexture(&texture);
        TexelCopyTextureInfo src, dst;
        src.texture = m_storage;
        dst.texture = ticket->image;
        encoder.CopyTextureToTexture(&src, &dst, &texture.size);
        if (texture.mipLevelCount > 1)
            generator.encode(device, encoder, ticket->image, mipmaps);

        const size_t bytes = m_queries ? 24 : 8;
        auto check = createBuffer(device, BufferUsage::MapRead | BufferUsage::CopyDst, bytes);
        if (m_queries)
        {
            encoder.ResolveQuerySet(m_queries, 0, 2, m_resolve, 0);
            encoder.CopyBufferToBuffer(m_resolve, 0, check, 8, 16);
        }
        encoder.CopyBufferToBuffer(entries[6].buffer, 0, check, 0, 8);
        auto commands = encoder.Finish();
        queue.Submit(1, &commands);
        device.PopErrorScope(CallbackMode::AllowSpontaneous,
            [ticket](PopErrorScopeStatus status, ErrorType type, StringView message)
            {
                if (status != PopErrorScopeStatus::Success || type != ErrorType::NoError)
                {
                    ticket->error = std::string_view(message);
                    if (ticket->error.empty())
                        ticket->error = "WebGPU JPEG validation failed";
                }
                ticket->validated = true;
                ticket->checkReady();
            });
        check.MapAsync(MapMode::Read, 0, bytes, CallbackMode::AllowSpontaneous,
            [ticket, check, timer, bytes, expected = h.segments](MapAsyncStatus result, StringView)
            {
                ticket->elapsed_us = timer.us();
                if (result == MapAsyncStatus::Success)
                {
                    const auto* flags = static_cast<const u32*>(check.GetConstMappedRange(0, 8));
                    if (ticket->error.empty() && (!flags || flags[0] != expected || flags[1]))
                        ticket->error = "JPEG entropy walk did not converge";
                    if (bytes == 24)
                    {
                        const auto* stamp = static_cast<const u64*>(check.GetConstMappedRange(8, 16));
                        if (stamp && stamp[1] > stamp[0])
                            ticket->gpu_ns = stamp[1] - stamp[0];
                    }
                    check.Unmap();
                }
                else if (ticket->error.empty())
                    ticket->error = "JPEG verification readback failed";
                ticket->mapped = true;
                ticket->checkReady();
            });
        return ticket;
    }
}
