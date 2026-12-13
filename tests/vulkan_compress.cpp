/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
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

static void test(VkInstance instance, VkPhysicalDevice physical, VkDevice device, u32 family)
{
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);
    Allocator allocator(instance, physical, device, VK_API_VERSION_1_3);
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
    VkCommandPoolCreateInfo poolInfo { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family };
    VkCommandPool pool;
    CHECK(vkCreateCommandPool(device, &poolInfo, nullptr, &pool) == VK_SUCCESS);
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

        // Test-only readback of the returned image, independent of Blocks.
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
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image.image.image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, image.levels, 0, 1 },
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &barrier);
        vkCmdCopyImageToBuffer(cmd, image.image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, bytes.buffer,
            image.levels, regions.data());
        VkMemoryBarrier host { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
            0, 1, &host, 0, nullptr, 0, nullptr);
        CHECK(vkEndCommandBuffer(cmd) == VK_SUCCESS);
        VkSubmitInfo submit { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
        CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS);
        CHECK(vkQueueWaitIdle(queue) == VK_SUCCESS);
        allocator.invalidate(bytes.allocation, 0, size);
        CHECK(std::memcmp(bytes.mapped, file.blocks.data(), size) == 0);
        allocator.destroyBuffer(bytes);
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
        if (props.apiVersion < VK_API_VERSION_1_3 || !supported.textureCompressionBC)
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
            VkPhysicalDeviceVulkan13Features features { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                .dynamicRendering = VK_TRUE };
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
