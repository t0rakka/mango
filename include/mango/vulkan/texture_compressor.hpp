/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <functional>
#include <string>
#include <vector>

#include <mango/core/configure.hpp>
#include <mango/vulkan/texture_decoder.hpp>

namespace mango::vulkan
{

    // One instance compresses every format it supports. The block format is the
    // VkFormat; there is no separate name table.
    //
    // compress() queues work and returns immediately. process() runs the encode
    // on the calling thread (the same thread that owns the queue) and invokes
    // the callback once the image is SHADER_READ_ONLY_OPTIMAL. compressSync()
    // waits for that one image.
    //
    // sourceLinear: the sampled values are linear light when true, and stored
    // codes when false. Fill it from TextureInfo.linear, and sample the stored
    // format (TextureInfo.image_format) when the decoder's view would decode
    // those codes in hardware.

    enum class CompressEffort
    {
        Fast, // ASTC: niepp, always 4x4 of the requested UNORM/SRGB family
        High, // ASTC: arm, effort 0, the requested footprint
    };

    struct CompressRequest
    {
        VkFormat format = VK_FORMAT_UNDEFINED;
        CompressEffort effort = CompressEffort::High;
        u32 width = 0;
        u32 height = 0;

        VkImage source = VK_NULL_HANDLE;
        VkImageView sourceView = VK_NULL_HANDLE;
        bool sourceLinear = false;
    };

    struct CompressResult
    {
        u64 handle = 0;
        TextureStatus status = TextureStatus::Failed;
        ImageAllocation image;
        VkImageView view = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;     // image that is Ready
        VkFormat requested = VK_FORMAT_UNDEFINED;  // what the caller asked for
        u32 width = 0;
        u32 height = 0;
        double encode_ms = 0.0;
        std::string error;

        explicit operator bool() const
        {
            return status == TextureStatus::Ready && image.image != VK_NULL_HANDLE;
        }
    };

    struct TextureCompressorConfig
    {
        // Called when a queued encode is waiting for process().
        std::function<void()> wake;
    };

    class TextureCompressor : public NonCopyable
    {
    public:
        using Handle = u64;
        using Callback = std::function<void(const CompressResult&)>;

        TextureCompressor(VulkanContext& context, Allocator& allocator, const TextureCompressorConfig& config = {});
        TextureCompressor(VkPhysicalDevice physicalDevice, VkDevice device,
                          VkQueue queue, u32 queueFamilyIndex, Allocator& allocator,
                          const TextureCompressorConfig& config = {});
        ~TextureCompressor();

        // Format the encoders can write. Independent of what this device can sample.
        bool canEncode(VkFormat format) const;
        std::vector<VkFormat> encodeFormats() const;

        // encodeFormats() this device can sample, in the same order.
        bool canRender(VkFormat format) const;
        std::vector<VkFormat> renderFormats() const;

        // Queues one image. The returned handle is valid until the callback.
        CompressResult compress(const CompressRequest& request, Callback callback);

        // Blocks until this image is Ready or Failed. process() must not be
        // running on another thread.
        CompressResult compressSync(const CompressRequest& request);

        void cancel(Handle handle);
        void process();
        void wait();
        bool pending() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> m;
    };

} // namespace mango::vulkan
