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
    // VkFormat; there is no separate name table. The encode samples a source
    // VkImage and writes compressed blocks. Two callers use that:
    //
    //   Image  — render on this device. The source is a VkImage already in
    //            SHADER_READ_ONLY_OPTIMAL, or host pixels uploaded for the encode.
    //            The result is a sampleable image in that layout. canRender must
    //            hold for the format that is written.
    //            The caller owns the image and destroys the view and the allocation.
    //   Blocks — store a file. The source is host pixels, uploaded for the encode
    //            and discarded, or a VkImage. The result is the compressed block
    //            bytes, tightly packed, in file order. canEncode is enough; this
    //            device does not have to sample the format. The bytes are what
    //            would have been copied into the image. Copy them out of the
    //            callback. Host pixels stay valid until the callback returns.
    //
    // compress() with a callback queues work and returns immediately. process()
    // runs the encode on the calling thread (the same thread that owns the queue)
    // and invokes the callback. compress() without a callback blocks until the
    // result is Ready or Failed.
    //
    // sourceLinear: the values the encoder reads are linear light when true,
    // and stored codes when false. An sRGB view decodes to linear light, so
    // pass true for that view, or pass a UNORM view of the stored codes
    // (TextureInfo.image_format) with false. Host pixels use the same flag
    // for the values in the buffer.
    //
    // An sRGB block stores codes. When sourceLinear is true the compressor
    // applies the sRGB OETF and encodes those codes, so a later sRGB sample
    // returns the original linear light. When the target is not an sRGB block,
    // linear values are quantized into the block as stored numbers: an 8-bit
    // UNORM target then bands in the darks.
    //
    // ASTC Fast encodes RGBA (CEM 12) and keeps alpha. ASTC High encodes RGB
    // (CEM 8 and 9); every texel decodes with alpha 1. Neither writes
    // luminance-alpha (CEM 4 and 5).

    enum class CompressEffort
    {
        Fast, // ASTC: niepp, always 4x4, RGBA endpoints; BC7: mode 6
        High, // ASTC: arm, effort 0, the requested footprint, RGB only; BC7: bc7f all modes
    };

    // How encoders weigh channel errors. Perceptual suits color images.
    // Uniform treats each channel as independent data: normal maps, packed
    // roughness / metalness / occlusion. Affects BC6H, BC7 Fast and ETC1/ETC2;
    // the others (BC1-BC5, BC7 High, EAC, ASTC) are uniform already.
    enum class CompressMetric
    {
        Perceptual,
        Uniform,
    };

    // Where the compressed blocks go.
    enum class CompressOutput
    {
        Image,  // sampleable VkImage on this device
        Blocks, // host bytes for a file
    };

    struct CompressRequest
    {
        VkFormat format = VK_FORMAT_UNDEFINED;
        CompressEffort effort = CompressEffort::High;
        CompressMetric metric = CompressMetric::Perceptual;
        CompressOutput output = CompressOutput::Image;
        u32 width = 0;
        u32 height = 0;

        // Device feed. SHADER_READ_ONLY_OPTIMAL. Leave null to use pixels.
        VkImage source = VK_NULL_HANDLE;
        VkImageView sourceView = VK_NULL_HANDLE;
        bool sourceLinear = false;

        // Generate the uncompressed chain from level zero before encoding.
        // Clamp uses linear filtering. Tile wraps the filter across edges.
        // A device source needs only a sampled base view. Set pixelFormat to
        // a drawable working format, usually the view format or RGBA16F.
        // Both modes require graphics and compute. Device feeds and host
        // Tile use dynamic rendering.
        // Image returns a full-chain view. Blocks packs levels largest first.
        TextureMipmapMode mipmaps = TextureMipmapMode::None;

        // Host feed. Tightly packed rows when stride is 0. pixelFormat is the
        // uncompressed format those bytes are stored in.
        const u8* pixels = nullptr;
        u64 stride = 0;
        VkFormat pixelFormat = VK_FORMAT_UNDEFINED;

        // Optional matching UNORM view of an sRGB device source. Filter
        // through sourceView in linear light and encode the original codes.
        VkImageView sourceCodeView = VK_NULL_HANDLE;
    };

    struct CompressResult
    {
        u64 handle = 0;
        TextureStatus status = TextureStatus::Failed;
        ImageAllocation image;
        VkImageView view = VK_NULL_HANDLE;
        std::vector<u8> blocks;                    // Blocks output, file order
        VkFormat format = VK_FORMAT_UNDEFINED;     // image that is Ready
        VkFormat requested = VK_FORMAT_UNDEFINED;  // what the caller asked for
        u32 width = 0;
        u32 height = 0;
        u32 levels = 1;
        double encode_ms = 0.0; // submit through fence, including mip generation and output copy
        std::string error;

        explicit operator bool() const
        {
            if (status != TextureStatus::Ready)
                return false;
            return image.image != VK_NULL_HANDLE || !blocks.empty();
        }
    };

    struct TextureCompressorConfig
    {
        // Called when a queued encode is waiting for process().
        std::function<void()> wake;

        // Every submit to the queue goes through this when set; vkQueueSubmit otherwise.
        // An encode waits on a fence of its own submit, not on the whole queue.
        QueueSubmit submit;
    };

    class TextureCompressor : public NonCopyable
    {
    public:
        using Handle = u64;
        using Callback = std::function<void(const CompressResult&)>;

        // Defined in mango-vulkan (context.cpp); the codec library does not need VulkanContext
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

        // Blocking. Runs the encode on this thread and returns when the result
        // is Ready or Failed. process() must not be running on another thread.
        CompressResult compress(const CompressRequest& request);

        void cancel(Handle handle);
        void process();
        void wait();
        bool pending() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> m;
    };

} // namespace mango::vulkan
