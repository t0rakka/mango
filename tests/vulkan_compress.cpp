/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/core/buffer.hpp>
#include <mango/core/half.hpp>
#include <mango/filesystem/filesystem.hpp>
#include <mango/image/image.hpp>
#include <mango/vulkan/texture_compressor.hpp>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cstdlib>

using namespace mango;
using namespace mango::vulkan;

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); std::exit(1); } } while (0)

static void testJpeg(VkPhysicalDevice physical, VkDevice device, VkQueue queue, u32 family, Allocator& allocator)
{
    using namespace mango::image;
    ImageEncoder encoder(".jpg");
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physical, &props);
    if (!encoder.isEncoder() || props.limits.maxPerStageDescriptorStorageBuffers < 16)
        return;

    // Noise gives a multi-megabyte Mango1 scan with independent MCU rows.
    auto makeJpeg = [&](MemoryStream& file, int size)
    {
        Bitmap bitmap(size, size, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));
        u32 seed = 42;
        for (int y = 0; y < size; ++y)
        {
            u8* row = bitmap.address(0, y);
            for (int x = 0; x < size * 4; ++x)
            {
                seed = seed * 1664525u + 1013904223u;
                row[x] = u8(seed >> 24);
            }
        }
        ImageEncodeOptions options;
        options.quality = 0.99f;
        CHECK(encoder.encode(file, bitmap, options));
    };
    MemoryStream large, small;
    makeJpeg(large, 1536);
    makeJpeg(small, 128);
    CHECK(large.size() > 2 * 1024 * 1024);
    TextureDecoderConfig config;
    config.compute_min_pixels = 0;
    config.wait_for_pipelines = true;
    TextureDecoder decoder(physical, device, queue, family, allocator, config);
    auto decode = [&](ConstMemory bytes, bool cancel = false)
    {
        TextureResult result;
        auto job = decoder.decode(bytes, ".jpg", [&](const TextureResult& value) { result = value; });
        CHECK(job);
        if (cancel)
            decoder.cancel(job.handle);
        decoder.wait();
        CHECK(result.handle == job.handle);
        CHECK(result.status == (cancel ? TextureStatus::Cancelled : TextureStatus::Ready));
        return result;
    };

    auto first = decode(large);
    CHECK(first.report.path == TextureDecodePath::Compute && !first.report.image_reused);
    CHECK(!first.report.block_compression && first.report.block_format == VK_FORMAT_UNDEFINED);
    decoder.recycleImage(first.image, first.info);
    auto cancelled = decode(large, true);
    CHECK(!cancelled.image);
    auto second = decode(large);
    CHECK(second.report.image_reused && second.image.image == first.image.image);
    decoder.recycleImage(second.image, second.info);
    auto resized = decode(small);
    CHECK(!resized.report.image_reused && resized.info.width == 128);
    allocator.destroyImage(resized.image);
}

static std::vector<u8> readback(VkDevice device, VkQueue queue, Allocator& allocator, VkCommandPool pool,
                                VkImage image, size_t size, const std::vector<VkBufferImageCopy>& regions)
{
    auto bytes = allocator.createBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::Readback, true);
    CHECK(bytes.mapped);
    VkCommandBufferAllocateInfo alloc { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cmd;
    CHECK(vkAllocateCommandBuffers(device, &alloc, &cmd) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK(vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS);
    VkImageMemoryBarrier barrier {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, u32(regions.size()), 0, 1 },
    };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr, 0, nullptr, 1, &barrier);
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, bytes.buffer,
        u32(regions.size()), regions.data());
    VkMemoryBarrier host { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &host, 0, nullptr, 0, nullptr);
    CHECK(vkEndCommandBuffer(cmd) == VK_SUCCESS);
    VkSubmitInfo submit { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS);
    CHECK(vkQueueWaitIdle(queue) == VK_SUCCESS);
    allocator.invalidate(bytes.allocation, 0, size);
    std::vector<u8> result(size);
    std::memcpy(result.data(), bytes.mapped, size);
    allocator.destroyBuffer(bytes);
    vkFreeCommandBuffers(device, pool, 1, &cmd);
    return result;
}

// A small RGB matrix profile with linear TRCs, so treating the samples
// as already sRGB is a large, measurable error. All offsets are big endian.
static std::vector<u8> linearProfile()
{
    std::vector<u8> data(312);
    auto put = [&](int pos, u32 v) { bigEndian::ustore32(data.data() + pos, v); };
    put(0, u32(data.size()));
    put(8, 0x02100000);
    std::memcpy(data.data() + 12, "mntrRGB XYZ ", 12);
    std::memcpy(data.data() + 36, "acsp", 4);
    const u32 xyz[][3] =
    {
        { 63190, 65536, 54061 }, { 28579, 14582, 913 },
        { 25236, 46981, 6364 }, { 9375, 3973, 46784 },
    };
    for (int c = 0; c < 3; ++c)
        put(68 + 4 * c, xyz[0][c]);
    put(128, 7);
    constexpr char tags[] = "wtptrXYZgXYZbXYZrTRCgTRCbTRC";
    for (int i = 0; i < 7; ++i)
    {
        const int entry = 132 + i * 12;
        const int offset = 216 + std::min(i, 4) * 20;
        std::memcpy(data.data() + entry, tags + 4 * i, 4);
        put(entry + 4, offset);
        put(entry + 8, i < 4 ? 20 : 12);
        std::memcpy(data.data() + offset, i < 4 ? "XYZ " : "curv", 4);
        if (i < 4)
            for (int c = 0; c < 3; ++c)
                put(offset + 8 + 4 * c, xyz[i][c]);
    }
    return data;
}

static void testIcc(VkPhysicalDevice physical, VkDevice device, VkQueue queue, u32 family,
                    Allocator& allocator, VkCommandPool pool)
{
    using namespace mango::image;
    constexpr int w = 137, h = 75;
    const Format rgba(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);
    Bitmap source(w, h, rgba);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            source.address<Color>(0, y)[x] = Color(u8(2*x), u8(y*3), u8(x+y), u8(x^y));

    const auto profile = linearProfile();
    const ConstMemory icc(profile.data(), profile.size());
    const u8 invalid[140] {};
    VkFormatProperties props;
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &props);
    for (bool compute : { false, true })
    {
        TextureDecoderConfig config;
        config.compute = compute;
        config.compute_min_pixels = 0;
        config.wait_for_pipelines = true;
        TextureDecoder decoder(physical, device, queue, family, allocator, config);
        for (const char* ext : { ".png", ".jpg" })
        {
            ImageEncoder encoder(ext);
            if (!encoder.isEncoder())
                continue;
            const bool png = !std::strcmp(ext, ".png");
            auto decode = [&](ConstMemory tag, bool valid)
            {
                MemoryStream file;
                ImageEncodeOptions options;
                options.icc = tag;
                CHECK(encoder.encode(file, source, options));
                ImageDecoder raw(file, ext);
                Bitmap pixels(w, h, rgba);
                CHECK(raw.decode(pixels));
                if (png)
                    CHECK(!std::memcmp(pixels.image, source.image, w * h * 4));

                TextureResult result;
                auto mode = png && valid && textureFormatCanBlit(physical, VK_FORMAT_R8G8B8A8_UNORM)
                    ? TextureMipmapMode::Clamp : TextureMipmapMode::None;
                CHECK(decoder.decode(file, ext, [&](const TextureResult& value) { result = value; }, mode));
                decoder.wait();
                CHECK(result.status == TextureStatus::Ready);
                CHECK(result.report.icc_present == bool(tag.size));
                CHECK(result.report.icc_applied == valid);
                CHECK(result.report.icc_compute == (valid && compute &&
                    (props.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)));
                VkBufferImageCopy region {
                    .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                    .imageExtent = { w, h, 1 },
                };
                std::vector<VkBufferImageCopy> regions { region };
                size_t size = w * h * 4;
                if (mode == TextureMipmapMode::Clamp)
                {
                    region.bufferOffset = size;
                    region.imageSubresource.mipLevel = 1;
                    region.imageExtent = { w / 2, h / 2, 1 };
                    regions.push_back(region);
                    size += (w / 2) * (h / 2) * 4;
                }
                auto bytes = readback(device, queue, allocator, pool, result.image.image, size, regions);
                if (mode == TextureMipmapMode::Clamp)
                {
                    // R near x=32 starts around 64 and encodes to about 137.
                    // The generated mip must contain the converted value too.
                    CHECK(bytes[w * h * 4 + 16 * 4] > 120);
                    bytes.resize(w * h * 4);
                }
                allocator.destroyImage(result.image);
                return bytes;
            };

            // Compare both transforms on identical decoded pixels, isolating
            // JPEG IDCT and chroma upsampling differences from color management.
            auto bytes = decode({}, false);
            if (png)
                CHECK(decode(ConstMemory(invalid, sizeof(invalid)), false) == bytes);
            Surface reference(w, h, rgba, w * 4, bytes.data());
#if defined(MANGO_ENABLE_LCMS2)
            CHECK(transformToSRGB(reference, icc));
            CHECK(reference.address<Color>(0, 0)[32].r > 120);
            auto tagged = decode(icc, true);
            for (size_t i = 0; i < bytes.size(); ++i)
                CHECK(std::abs(int(tagged[i]) - bytes[i]) <= (i % 4 == 3 ? 0 : 1));
#else
            CHECK(!transformToSRGB(reference, icc));
            CHECK(decode(icc, false) == bytes);
#endif
        }
    }
}

// One tightly packed KTX2 level, with the payload aligned to 16 bytes.
static std::vector<u8> makeKtx2(VkFormat format, u32 width, u32 height, const std::vector<u8>& blocks)
{
    const u32 header[28] =
    {
        0x58544bab, 0xbb303220, 0x0a1a0a0d, u32(format), 1, width, height, 0, 0, 1, 1, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 112, 0, u32(blocks.size()), 0, u32(blocks.size()), 0,
    };
    std::vector<u8> data(sizeof(header) + blocks.size());
    std::memcpy(data.data(), header, sizeof(header));
    std::memcpy(data.data() + sizeof(header), blocks.data(), blocks.size());
    return data;
}

static void testBlocks(VkPhysicalDevice physical, VkDevice device, VkQueue queue, u32 family, Allocator& allocator,
                       VkCommandPool pool)
{
    using namespace mango::image;
    constexpr u32 w = 37, h = 13;
    TextureDecoder decoder(physical, device, queue, family, allocator);

    // PVR v3 uses the same PVRTC2 block layout for linear and sRGB data.
    if (isImageDecoder(".pvr"))
    {
        for (u32 format : { 4u, 5u }) // PVRTC2 2 bpp, 4 bpp
        for (u32 srgb : { 0u, 1u })
        {
            const u32 header[] = { 0x03525650, 0, format, 0, srgb, 0, 16, 16, 1, 1, 1, 1, 0 };
            std::vector<u8> file(sizeof(header) + (format == 4 ? 64 : 128));
            std::memcpy(file.data(), header, sizeof(header));
            TextureResult result;
            CHECK(decoder.decode(ConstMemory(file.data(), file.size()), ".pvr",
                [&](const TextureResult& value) { result = value; }));
            decoder.wait();
            CHECK(result.status == TextureStatus::Ready);
            CHECK(result.info.color.transfer == (srgb ? TransferFunction::sRGB : TransferFunction::Linear));
            CHECK(result.info.format == (srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM));
            CHECK(result.info.linear == !srgb);
            allocator.destroyImage(result.image);
        }
    }

#ifdef MANGO_KTX2_DATA
    // Exercise devices with fewer compression families even on GPUs supporting all three.
    constexpr u32 astc = SUPERCOMPRESS_ASTC_RGBA_4x4 | SUPERCOMPRESS_ASTC_HDR_4x4 | SUPERCOMPRESS_ASTC_HDR_6x6;
    for (u32 mask : { ~0u, astc, u32(SUPERCOMPRESS_ETC2_RGBA), 0u })
    {
        TextureDecoderConfig config;
        config.native_basis_targets = mask;
        TextureDecoder basis(physical, device, queue, family, allocator, config);
        for (const char* path : { "etc1s_red5.ktx2", "uastc_piwelflower.ktx2", "uastc_hdr_entrance.ktx2" })
        {
            filesystem::File file(std::string(MANGO_KTX2_DATA) + path);
            ImageDecoder reference(file, ".ktx2");
            const auto header = reference.header();
            CHECK(header);
            const bool hdr = header.supercompression & SUPERCOMPRESS_BASISU_UASTC_HDR;
            if (hdr && mask == SUPERCOMPRESS_ETC2_RGBA)
                continue;
            const auto supported = [&](VkFormat format)
            {
                VkImageFormatProperties props;
                return vkGetPhysicalDeviceImageFormatProperties(physical, format, VK_IMAGE_TYPE_2D,
                    VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, &props) == VK_SUCCESS;
            };
            const VkFormat bc = hdr ? VK_FORMAT_BC6H_UFLOAT_BLOCK : VK_FORMAT_BC7_SRGB_BLOCK;
            const VkFormat astcFormat = !hdr ? VK_FORMAT_ASTC_4x4_SRGB_BLOCK :
                header.supercompression & SUPERCOMPRESS_ASTC_HDR_4x4 ?
                VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK : VK_FORMAT_ASTC_6x6_SFLOAT_BLOCK;
            VkFormat expected = VK_FORMAT_UNDEFINED;
            if (mask == ~0u && supported(bc))
                expected = bc;
            else if ((mask & astc) && supported(astcFormat))
                expected = astcFormat;
            else if (!hdr && (mask & SUPERCOMPRESS_ETC2_RGBA) && supported(VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK))
                expected = VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK;

            TextureResult result;
            auto job = basis.decode(file, ".ktx2", [&](const TextureResult& value) { result = value; });
            CHECK(job);
            basis.wait();
            CHECK(result.status == TextureStatus::Ready);
            CHECK(result.info.needs_tonemap == hdr && result.report.hdr == hdr);
            CHECK(result.info.linear == hdr);
            if (expected == VK_FORMAT_UNDEFINED)
            {
                CHECK(result.report.path == TextureDecodePath::Compute);
                CHECK(result.report.block_format == bc);
            }
            else
            {
                CHECK(result.report.path == TextureDecodePath::Upload);
                CHECK(job.info.format == expected && result.info.format == expected);
                CHECK(result.report.block_format == expected);
                ImageDecodeOptions options;
                options.compression = result.report.block_compression;
                auto blocks = reference.memory(0, 0, 0, options);
                CHECK(blocks.address && blocks.size == result.report.staging_bytes);
                VkBufferImageCopy region { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                    .imageExtent = { result.info.width, result.info.height, 1 } };
                auto bytes = readback(device, queue, allocator, pool, result.image.image, blocks.size, {region});
                CHECK(!std::memcmp(bytes.data(), blocks.address, blocks.size));
            }
            allocator.destroyImage(result.image);
        }
    }
#endif
    for (VkFormat format : { VK_FORMAT_BC1_RGB_UNORM_BLOCK, VK_FORMAT_BC1_RGBA_SRGB_BLOCK,
                             VK_FORMAT_BC2_UNORM_BLOCK, VK_FORMAT_BC3_SRGB_BLOCK, VK_FORMAT_BC4_SNORM_BLOCK,
                             VK_FORMAT_BC4_UNORM_BLOCK, VK_FORMAT_BC5_SNORM_BLOCK, VK_FORMAT_BC5_UNORM_BLOCK,
                             VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK, VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK,
                             VK_FORMAT_BC6H_UFLOAT_BLOCK, VK_FORMAT_BC7_UNORM_BLOCK, VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,
                             VK_FORMAT_EAC_R11G11_UNORM_BLOCK, VK_FORMAT_EAC_R11_SNORM_BLOCK,
                             VK_FORMAT_EAC_R11_UNORM_BLOCK, VK_FORMAT_EAC_R11G11_SNORM_BLOCK, VK_FORMAT_BC6H_SFLOAT_BLOCK,
                             VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_FORMAT_ASTC_6x5_SRGB_BLOCK,
                             VK_FORMAT_ASTC_8x8_UNORM_BLOCK, VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK })
    {
        TextureCompression tc(static_cast<mango::vulkan::TextureFormat>(format));
        std::vector<u8> blocks(tc.getBlockBytes(w, h));
        u32 seed = 7;
        for (auto& byte : blocks)
        {
            seed = seed * 1664525u + 1013904223u;
            byte = u8(seed >> 24);
        }
        if (format == VK_FORMAT_BC7_UNORM_BLOCK)
        {
            for (size_t j = 0; j < blocks.size() / 16; ++j)
                blocks[j * 16] = u8((blocks[j * 16] | 1) << (j % 8));
        }
        if (format == VK_FORMAT_BC6H_UFLOAT_BLOCK || format == VK_FORMAT_BC6H_SFLOAT_BLOCK)
        {
            constexpr u8 modes[] = { 0,1,2,6,10,14,18,22,26,30,3,7,11,15 };
            for (size_t j = 0; j < sizeof(modes); ++j)
                blocks[j * 16] = (blocks[j * 16] & 0xe0) | modes[j];
        }
        if (format >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK)
        {
            if (!tc.encodeSurface)
                continue;
            Bitmap src(w, h, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));
            for (u32 j = 0; j < w * h * 4; ++j)
                src.image[j] = u8(j * 43 + j / 7);
            CHECK(tc.compress(Memory(blocks.data(), blocks.size()), src));
        }
        auto file = makeKtx2(format, w, h, blocks);
        ConstMemory data(file.data(), file.size());
        ImageDecoder reference(data, ".ktx2");
        if (!reference.isDecoder())
            return;
        if (format == VK_FORMAT_BC1_RGB_UNORM_BLOCK)
        {
            TextureDecoderConfig config;
            config.compute = false;
            TextureDecoder cpu(physical, device, queue, family, allocator, config);
            TextureResult result;
            auto callback = [&](const TextureResult& value) { result = value; };
            CHECK(cpu.decode(data, ".ktx2", callback, TextureMipmapMode::Clamp));
            cpu.wait();
            CHECK(result.status == TextureStatus::Ready && result.report.path == TextureDecodePath::Cpu);
            CHECK(result.report.block_compression == TextureCompression::BC1_UNORM);
            CHECK(result.report.block_format == VK_FORMAT_UNDEFINED && !result.report.hdr);
            allocator.destroyImage(result.image);
            auto job = decoder.decode(data, ".ktx2", callback);
            CHECK(job);
            decoder.cancel(job.handle);
            decoder.wait();
            CHECK(result.status == TextureStatus::Cancelled && !result.image);

            auto truncated = makeKtx2(format, w, h, std::vector<u8>(blocks.size() - 1));
            CHECK(decoder.decode(ConstMemory(truncated.data(), truncated.size()), ".ktx2", callback));
            decoder.wait();
            CHECK(result.status == TextureStatus::Failed && !result.image);
        }
        for (auto mode : { TextureMipmapMode::None, TextureMipmapMode::Clamp, TextureMipmapMode::Tile })
        {
            TextureResult result;
            auto job = decoder.decode(data, ".ktx2", [&](const TextureResult& value) { result = value; }, mode);
            if (!job) std::fprintf(stderr, "%s\n", job.error.c_str());
            CHECK(job);
            decoder.wait();
            if (!result.report.fallback_reason.empty())
                std::fprintf(stderr, "%s\n", result.report.fallback_reason.c_str());
            CHECK(result.status == TextureStatus::Ready);
            CHECK(result.report.staging_bytes == blocks.size());
            CHECK(result.report.block_compression == reference.header().compression);
            CHECK(result.report.block_format == format);
            CHECK(result.report.hdr == bool(result.report.block_compression & TextureCompression::FLOAT));
            VkImageView view = createTextureView(device, result.image, result.info);
            CHECK(view);
            vkDestroyImageView(device, view, nullptr);
            bool native = result.report.path == TextureDecodePath::Upload;
            CHECK(native || result.report.path == TextureDecodePath::Compute);
            if (mode == TextureMipmapMode::None)
            {
                VkFormatProperties props;
                vkGetPhysicalDeviceFormatProperties(physical, format, &props);
                CHECK(native == bool(props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT));
                if (native)
                    CHECK(result.info.format == format);
            }
            if (mode != TextureMipmapMode::None)
                CHECK(!native && result.info.levels == 6);
            bool fp = result.info.image_format == VK_FORMAT_R16G16B16A16_SFLOAT;
            size_t size = native ? blocks.size() : w * h * (fp ? 8 : 4);
            VkBufferImageCopy region { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                       .imageExtent = { w, h, 1 } };
            auto bytes = readback(device, queue, allocator, pool, result.image.image, size, {region});
            if (native)
                CHECK(bytes == blocks);
            else if (fp)
            {
                const bool eac = format >= VK_FORMAT_EAC_R11_UNORM_BLOCK && format <= VK_FORMAT_EAC_R11G11_SNORM_BLOCK;
                const bool snorm = format == VK_FORMAT_EAC_R11_SNORM_BLOCK || format == VK_FORMAT_EAC_R11G11_SNORM_BLOCK;
                const u32 channels = format <= VK_FORMAT_EAC_R11_SNORM_BLOCK ? 1 : 2;
                Bitmap bitmap(w, h, eac ? tc.format : Format(64, Format::FLOAT16, Format::RGBA, 16, 16, 16, 16));
                CHECK(reference.decode(bitmap));
                for (u32 j = 0; j < w * h * 4; ++j)
                {
                    float cpu;
                    if (eac)
                    {
                        // Compare in native R16/RG16, with Vulkan defaults for absent channels.
                        const u8* pixel = bitmap.address(j / 4 % w, j / 4 / w);
                        cpu = j % 4 == 3 ? 1.0f : 0.0f;
                        if (j % 4 < channels)
                            cpu = snorm ? reinterpret_cast<const s16*>(pixel)[j % 4] / 32767.0f
                                        : reinterpret_cast<const u16*>(pixel)[j % 4] / 65535.0f;
                    }
                    else
                    {
                        cpu = reinterpret_cast<Half*>(bitmap.image)[j];
                    }
                    float gpu = reinterpret_cast<Half*>(bytes.data())[j];
                    if (!(std::abs(cpu - gpu) <= 0.002f * std::max(1.0f, std::abs(cpu))))
                    {
                        std::fprintf(stderr, "format %d value %u GPU %f CPU %f\n", format, j, gpu, cpu);
                        CHECK(false);
                    }
                }
            }
            else
            {
                Bitmap bitmap(w, h, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));
                CHECK(reference.decode(bitmap));
                for (u32 j = 0; j < bytes.size(); ++j)
                {
                    const int cpu = bitmap.address(0, j / (w * 4))[j % (w * 4)];
                    if (std::abs(int(bytes[j]) - cpu) > 2)
                    {
                        std::fprintf(stderr, "format %d byte %u GPU %u CPU %d\n", format, j, bytes[j], cpu);
                        CHECK(false);
                    }
                }
            }
            allocator.destroyImage(result.image);
        }
    }
}

static void test(VkInstance instance, VkPhysicalDevice physical, VkDevice device, u32 family)
{
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);
    Allocator allocator(instance, physical, device, VK_API_VERSION_1_3);
    VkCommandPoolCreateInfo poolInfo { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family };
    VkCommandPool pool;
    CHECK(vkCreateCommandPool(device, &poolInfo, nullptr, &pool) == VK_SUCCESS);
    testIcc(physical, device, queue, family, allocator, pool);
    testBlocks(physical, device, queue, family, allocator, pool);
    VkPhysicalDeviceFeatures supported;
    vkGetPhysicalDeviceFeatures(physical, &supported);
    if (!supported.textureCompressionBC)
    {
        vkDestroyCommandPool(device, pool, nullptr);
        return;
    }
    testJpeg(physical, device, queue, family, allocator);
    int submissions = 0;
    TextureCompressorConfig config;
    config.submit = [&](VkQueue q, u32 n, const VkSubmitInfo* infos, VkFence fence)
    {
        submissions += n;
        return vkQueueSubmit(q, n, infos, fence);
    };
    TextureCompressor compressor(physical, device, queue, family, allocator, config);
    auto encode = [&](const CompressRequest& request)
    {
        submissions = 0;
        auto result = compressor.compress(request);
        if (!result)
            std::fprintf(stderr, "%s\n", result.error.c_str());
        CHECK(result && submissions == 1);
        return result;
    };
    auto release = [&](CompressResult& result)
    {
        vkDestroyImageView(device, result.view, nullptr);
        allocator.destroyImage(result.image);
    };

    // Start from a single-level sampled image. Non-square, odd dimensions
    // exercise partial blocks and levels smaller than the block footprint.
    constexpr u32 w = 37, h = 13;
    std::vector<u8> pixels(w * h * 4);
    for (u32 i = 0; i < pixels.size(); ++i)
        pixels[i] = u8(i * 43 + i / 7);
    CompressRequest req;
    req.width = w;
    req.height = h;
    req.format = VK_FORMAT_BC1_RGB_UNORM_BLOCK;
    req.pixelFormat = VK_FORMAT_R8G8B8A8_UNORM;
    req.pixels = pixels.data();
    auto base = encode(req);
    CHECK(base.levels == 1 && base.view && base.blocks.empty());
    req.pixels = nullptr;
    req.source = base.image.image;
    req.sourceView = base.view;
    std::vector<u8> clamp;
    for (auto mode : { TextureMipmapMode::Clamp, TextureMipmapMode::Tile })
    {
        req.mipmaps = mode;
        req.output = CompressOutput::Image;
        auto image = encode(req);
        CHECK(image.view && image.blocks.empty() && image.levels == 6);
        req.output = CompressOutput::Blocks;
        auto file = encode(req);
        CHECK(!file.image && !file.view && file.levels == image.levels);
        std::vector<VkBufferImageCopy> regions;
        u64 size = 0;
        for (u32 level = 0; level < image.levels; ++level)
        {
            const u32 x = std::max(1u, w >> level);
            const u32 y = std::max(1u, h >> level);
            regions.push_back({ .bufferOffset = size, .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1 },
                                .imageExtent = { x, y, 1 } });
            size += ((x + 3) / 4) * ((y + 3) / 4) * 8;
        }
        CHECK(size == file.blocks.size());
        if (mode == TextureMipmapMode::Clamp)
            clamp = file.blocks;
        else
        {
            CHECK(std::memcmp(clamp.data(), file.blocks.data(), regions[1].bufferOffset) == 0);
            CHECK(clamp != file.blocks);
        }

        CHECK(readback(device, queue, allocator, pool, image.image.image, size, regions) == file.blocks);
        release(image);
    }
    vkDestroyCommandPool(device, pool, nullptr);
    req.sourceLinear = true;
    req.format = VK_FORMAT_BC3_SRGB_BLOCK;
    req.pixelFormat = VK_FORMAT_R8G8B8A8_SRGB;
    req.output = CompressOutput::Image;
    auto srgb = encode(req);
    CHECK(srgb.levels == 6 && srgb.view);
    release(srgb);
    release(base);

    // Four solid quadrants survive BC1 exactly. The final 1x1 mip must
    // average to half intensity in both modes. Decode its BC4 selector.
    std::vector<u8> checker(8 * 8 * 4);
    for (u32 y = 0; y < 8; ++y)
        for (u32 x = 0; x < 8; ++x)
            std::memset(checker.data() + 4 * (y * 8 + x), (x < 4) == (y < 4) ? 255 : 0, 4);
    CompressRequest pattern;
    pattern.format = VK_FORMAT_BC1_RGB_UNORM_BLOCK;
    pattern.pixelFormat = VK_FORMAT_R8G8B8A8_UNORM;
    pattern.width = pattern.height = 8;
    pattern.pixels = checker.data();
    auto input = encode(pattern);
    pattern.pixels = nullptr;
    pattern.source = input.image.image;
    pattern.sourceView = input.view;
    pattern.format = VK_FORMAT_BC4_UNORM_BLOCK;
    pattern.output = CompressOutput::Blocks;
    for (auto mode : { TextureMipmapMode::Clamp, TextureMipmapMode::Tile })
    {
        pattern.mipmaps = mode;
        auto file = encode(pattern);
        CHECK(file.levels == 4 && file.blocks.size() == 56);
        const u8* block = file.blocks.data() + 48;
        int a = block[0], b = block[1], index = block[2] & 7;
        int steps = a > b ? 7 : 5;
        int value = index < 2 ? block[index] : index > steps ? (index == 6 ? 0 : 255)
            : ((steps + 1 - index) * a + (index - 1) * b) / steps;
        CHECK(value >= 125 && value <= 130);
    }
    // The device BC7 dispatch packs all grids. Host Tile records one
    // dispatch per level. Both see the same opaque black/white texels.
    for (u32 i = 3; i < checker.size(); i += 4)
        checker[i] = 255;
    pattern.format = VK_FORMAT_BC7_UNORM_BLOCK;
    for (auto effort : { CompressEffort::Fast, CompressEffort::High })
    {
        pattern.effort = effort;
        auto reference = pattern;
        reference.source = VK_NULL_HANDLE;
        reference.sourceView = VK_NULL_HANDLE;
        reference.pixels = checker.data();
        CHECK(encode(pattern).blocks == encode(reference).blocks);
    }
    release(input);

    // All encoders use the same batched output path, including the sRGB
    // conversion pass and the multi-pass ASTC workspace.
    req.source = VK_NULL_HANDLE;
    req.sourceView = VK_NULL_HANDLE;
    req.pixels = pixels.data();
    req.pixelFormat = VK_FORMAT_R8G8B8A8_UNORM;
    req.output = CompressOutput::Blocks;
    CHECK(encode(req).levels == 6);
    req.mipmaps = TextureMipmapMode::Clamp;
    req.sourceLinear = true;
    for (auto format : { VK_FORMAT_BC3_SRGB_BLOCK, VK_FORMAT_BC4_UNORM_BLOCK, VK_FORMAT_BC5_UNORM_BLOCK,
                         VK_FORMAT_BC6H_UFLOAT_BLOCK, VK_FORMAT_BC7_UNORM_BLOCK,
                         VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK, VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK,
                         VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, VK_FORMAT_EAC_R11_UNORM_BLOCK,
                         VK_FORMAT_EAC_R11G11_UNORM_BLOCK, VK_FORMAT_ASTC_6x6_UNORM_BLOCK })
    {
        req.format = format;
        auto file = encode(req);
        CHECK(file.levels == 6 && !file.blocks.empty());
    }
    req.effort = CompressEffort::Fast;
    CHECK(encode(req).format == VK_FORMAT_ASTC_4x4_UNORM_BLOCK);
}

int main()
{
    VkApplicationInfo app { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
#ifdef __APPLE__
    const char* portability = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
    info.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    info.enabledExtensionCount = 1;
    info.ppEnabledExtensionNames = &portability;
#endif
    VkInstance instance;
    if (vkCreateInstance(&info, nullptr, &instance) != VK_SUCCESS)
        return 77;
    u32 count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance, &count, devices.data());
    for (auto physical : devices)
    {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(physical, &props);
        VkPhysicalDeviceFeatures supported;
        vkGetPhysicalDeviceFeatures(physical, &supported);
        if (props.apiVersion < VK_API_VERSION_1_3)
            continue;
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
        for (u32 family = 0; family < count; ++family)
        {
            constexpr auto flags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
            if ((families[family].queueFlags & flags) != flags)
                continue;
            float priority = 1;
            VkDeviceQueueCreateInfo queue { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
            VkPhysicalDeviceVulkan13Features supported13 { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
            VkPhysicalDeviceFeatures2 query { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &supported13 };
            vkGetPhysicalDeviceFeatures2(physical, &query);
            VkPhysicalDeviceVulkan12Features features12 {
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .bufferDeviceAddress = VK_TRUE };
            VkPhysicalDeviceVulkan13Features features { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                .pNext = &features12,
                .textureCompressionASTC_HDR = supported13.textureCompressionASTC_HDR, .dynamicRendering = VK_TRUE };
            VkDeviceCreateInfo create { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &features,
                .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue, .pEnabledFeatures = &supported };
#ifdef __APPLE__
            const char* subset = "VK_KHR_portability_subset";
            create.enabledExtensionCount = 1;
            create.ppEnabledExtensionNames = &subset;
#endif
            VkDevice device;
            if (vkCreateDevice(physical, &create, nullptr, &device) != VK_SUCCESS)
                continue;
            test(instance, physical, device, family);
            vkDestroyDevice(device, nullptr);
            vkDestroyInstance(instance, nullptr);
            return 0;
        }
    }
    vkDestroyInstance(instance, nullptr);
    return 77;
}
