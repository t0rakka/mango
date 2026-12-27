/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <mango/core/configure.hpp>
#include <mango/core/memory.hpp>
#include <mango/image/color.hpp>
#include <mango/vulkan/allocator.hpp>
#include <mango/vulkan/staging_arena.hpp>

namespace mango::vulkan
{

    class VulkanContext;

    // None keeps the base level. Clamp is the file-texture path: a linear blit
    // whose samples stay inside the image. Tile is the procedural path: a
    // triangle filter with both axes wrapped, because a blit cannot read the
    // texels past the edge. Tile's interior is a little wider than Clamp; the
    // border is where the two modes differ.
    enum class TextureMipmapMode
    {
        None,
        Clamp,
        Tile,
    };

    // Pipeline and views recorded by a Tile chain. Keep it alive until the
    // command buffer that generated the chain has retired. Clamp leaves it empty.
    class TextureMipChainKeep
    {
    public:
        TextureMipChainKeep() noexcept;
        ~TextureMipChainKeep();

        TextureMipChainKeep(TextureMipChainKeep&& other) noexcept;
        TextureMipChainKeep& operator = (TextureMipChainKeep&& other) noexcept;

        TextureMipChainKeep(const TextureMipChainKeep&) = delete;
        TextureMipChainKeep& operator = (const TextureMipChainKeep&) = delete;

    private:
        struct State;
        std::unique_ptr<State> m;

        friend class TextureCompressor;
        void retireViews();
        VkImageView levelView(u32 index) const;

        friend bool generateTextureMipChain(VkDevice device, VkCommandBuffer cmd, VkImage image,
            VkFormat format, u32 width, u32 height, u32 levels, TextureMipmapMode mode, TextureMipChainKeep& keep);
        friend bool drawTextureMipChain(VkDevice device, VkCommandBuffer cmd, VkImage image,
            VkFormat format, u32 width, u32 height, u32 levels, TextureMipChainKeep& keep,
            VkImageView baseView, TextureMipmapMode mode);
    };

    // -------------------------------------------------------------------
    // TextureDecoder
    // -------------------------------------------------------------------
    //
    // Decodes any image format mango can read into a sampled VkImage.
    //
    // TextureDecoder applies embedded ICC before generating mipmaps. RGBA8
    // matrix/TRC profiles use compute when possible, including CPU uploads.
    // Other profiles fall back to CPU color management or unchanged pixels.
    // ImageDecoder remains opt-in for color management.
    // decode() returns the planned format. The callback delivers the image and
    // its actual format after any fallback. Sampleable blocks upload directly.
    // BC, ETC/EAC and 2D ASTC use compute when sampling is unavailable or
    // generated mipmaps need a writable base. Basis prefers BC7/BC6H,
    // then ASTC, then ETC2 RGBA for LDR, subject to device support.
    // ImageDecoder handles unsupported paths,
    // orientation and swizzle transforms, and colour conversion on the CPU.
    // A JPEG that does not fit maxImageDimension2D stays on
    // the compute path and is decoded with a 4x4, 2x2, or DC-only iDCT (one half,
    // quarter, or eighth the frame). TextureInfo width and height are that
    // decoded size. Anything else too large is downscaled on the CPU.
    //
    // The coefficient buffer of a large frame can exceed maxStorageBufferRange.
    // Compute then addresses that buffer directly when the device was created
    // with bufferDeviceAddress enabled (Vulkan 1.3 requires the feature).
    // Otherwise the same reduced iDCT runs on the CPU and the fitted image is
    // uploaded. A compute failure takes that CPU path as well.
    //
    // The callback fires exactly once per handle from process(), on the thread
    // that calls process(). Status Ready means the image is in
    // VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL and safe to sample — that is the
    // gpujpeg READY moment (texture available), not when a swapchain frame shows
    // it. The callback is also the place to release anything the caller tied to
    // the decode (the compressed file memory, for example). The caller owns the
    // image and destroys it with Allocator::destroyImage() once the callback has
    // fired; after Failed or Cancelled the image holds undefined contents.
    //
    // decode(), cancel() and pending() are thread-safe. process() records and
    // submits GPU work on the queue given at construction, so call it from the
    // thread that owns that queue. The decoder never blocks the caller: the wake
    // hook signals that process() has work (a finished CPU decode or a retired
    // GPU job), so an event-driven loop can sleep until then.
    //
    // The compressed memory passed to decode() must stay valid until the
    // callback fires.

    enum class TextureStatus
    {
        Ready,
        Failed,
        Cancelled,
    };

    enum class TextureDecodePath
    {
        None,       // header failed: no image
        Compute,    // JPEG or block decompression on Vulkan compute
        Cpu,        // ImageDecoder + staging upload
        Upload,     // compressed blocks copied directly to a sampled image
    };

    struct TextureInfo
    {
        u32 width = 0;              // decoded texture size (JPEG iDCT reduction or CPU downscale)
        u32 height = 0;
        u32 source_width = 0;       // file dimensions
        u32 source_height = 0;

        VkFormat format = VK_FORMAT_UNDEFINED;          // view to sample. sRGB decodes to linear light
        VkFormat image_format = VK_FORMAT_UNDEFINED;    // image format. 8-bit sRGB is UNORM codes, mutable to format
        u32 levels = 1;                                 // mip chain length. 1 is the base level only

        bool linear = false;        // stored values are linear (format is not an _SRGB view)
        bool needs_tonemap = false; // scene-linear values can exceed display range
        image::ColorInfo color;     // source colour signalling
        bool storage = false;       // image supports compute storage writes
    };

    // Everything one decode did, for diagnostics and tuning. Times are wall
    // milliseconds measured from the decode() call.
    struct TextureReport
    {
        TextureDecodePath path = TextureDecodePath::None;
        std::string decoder;            // "jpeg-compute", "block-compute", "block-upload", "cpu"
        std::string fallback_reason;    // reason for taking a fallback path
        std::string source_format;      // e.g. "JPEG Baseline DCT 4:2:0", "RGBA16F"

        bool downscaled = false;

        bool icc_present = false;
        bool icc_applied = false;
        bool icc_compute = false;       // independent of the file decode path
        std::string icc_description;    // profile 'desc' tag
        std::string icc_handling;       // what was done with the profile

        bool color_transform = false;   // linearize() baked to scene-linear BT.709 fp16
        std::string color_source;       // e.g. "BT.709 sRGB", "BT.2020 PQ"
        bool hdr = false;               // float or HDR transfer content
        bool ultrahdr = false;          // JPEG gain map applied by the CPU decoder

        double header_ms = 0.0;         // decode(): header parse and colour plan
        double image_ms = 0.0;          // decode(): VkImage creation
        double prepare_ms = 0.0;        // JPEG preparation or block extraction/transcoding
        double decode_ms = 0.0;         // cpu: ImageDecoder::decode
        double convert_ms = 0.0;        // cpu: ICC conversion and linearize()
        double downscale_ms = 0.0;      // cpu: downscale
        double staging_ms = 0.0;        // cpu: copy into the staging buffer
        double compile_ms = 0.0;        // compute: pipelines this decode had to build first

        // compute: prepare_ms split
        double prepare_parse_ms = 0.0;      // JpegDecoder header parse + classify
        double prepare_extract_ms = 0.0;    // entropy segment extraction
        double prepare_unstuff_ms = 0.0;    // unstuff + chunk/segment tables
        double prepare_tables_ms = 0.0;     // Huffman tables
        double prepare_pipelines_ms = 0.0;  // pipeline lookup (includes compile_ms)
        double prepare_alloc_ms = 0.0;      // staging buffer allocation
        double prepare_upload_ms = 0.0;     // byteswap + copy into staging

        double worker_wait_ms = 0.0;    // JPEG queued → prepare worker
        double record_wait_ms = 0.0;    // compute prepared → owner starts recording
        double device_alloc_ms = 0.0;   // compute scratch growth during record
        double descriptor_ms = 0.0;     // binding compute resources, including lazy image backing
        double record_ms = 0.0;         // remaining command recording
        bool image_reused = false;      // consumed a previously returned output image
        double queue_submit_ms = 0.0;   // time inside the batch submit call
        double submit_ms = 0.0;         // decode() call to vkQueueSubmit (includes waiting for process())
        double gpu_ms = 0.0;            // GPU execution (timestamps, compute only)

        // When the VkImage is sampleable (fence). Comparable to gpujpeg READY:
        // wall time of the GPU work after submit, not when a frame presents it.
        // Many textures can be Ready before any of them is drawn.
        double ready_ms = 0.0;          // vkQueueSubmit → fence

        // When process() delivers the callback. Later than ready_ms when the
        // owner thread was busy (e.g. presenting); not a GPU metric.
        double visible_ms = 0.0;        // decode() call → callback

        size_t peak_host_bytes = 0;     // largest simultaneous CPU allocation for this decode
        size_t staging_bytes = 0;       // host-visible bytes used for the upload
        size_t staging_reserved_bytes = 0;  // compute: staging arena size after this prepare
        size_t image_bytes = 0;         // VkImage memory requirement

        // image::TextureCompression of the source blocks (or Basis transcode
        // target). Zero for ordinary pixels. block_format describes the blocks
        // staged for the GPU, and stays undefined for CPU-expanded pixels.
        // Upload samples them directly. Compute and Cpu sample decoded pixels.
        u32 block_compression = 0;
        VkFormat block_format = VK_FORMAT_UNDEFINED;
    };

    struct TextureResult
    {
        u64 handle = 0;
        TextureStatus status = TextureStatus::Failed;
        ImageAllocation image;
        TextureInfo info;
        TextureReport report;
        std::string error;
    };

    // Submits to the queue a decoder or compressor was given, in place of
    // vkQueueSubmit and with its arguments, for example under the application's
    // queue lock. Called on the thread that runs process() or the blocking call.
    // The hook must have called vkQueueSubmit with the given fence before it returns:
    // mango waits on that fence next, and a deferred submit hangs that wait.
    using QueueSubmit = std::function<VkResult(VkQueue queue, u32 submitCount, const VkSubmitInfo* submits, VkFence fence)>;

    struct TextureDecoderConfig
    {
        // JPEGs below this pixel count decode on the CPU, where they are already fast.
        u64 compute_min_pixels = 1024 * 1024;

        // Disable compute shaders. Native block uploads remain available.
        bool compute = true;

        // Compute shader variants compile in the background. By default a JPEG
        // whose variant is still compiling takes the CPU path (reported as
        // "compute pipelines compiling"), so no decode waits for the compiler.
        // Set true to wait instead, e.g. for benchmarking the compute path.
        bool wait_for_pipelines = false;

        // JPEG compute decodes recorded but not yet retired. Each owns a slot of device
        // buffers sized to the largest JPEG it has decoded (132 bytes per 8x8
        // block, roughly 75 MB for a 24 MP 4:2:0 frame). Default 6 matches the
        // throughput sweet spot on high-end GPUs (jpegbench / RTX 4090); beyond
        // that READY grows with little wall-time gain.
        int max_inflight_compute = 6;

        // Concurrent CPU decodes and compressed block preparation jobs.
        int max_concurrent_cpu = 2;

        // Host threads that classify JPEGs and run compute prepare() (entropy
        // extract, unstuff, tables, staging upload). Default 4 keeps the GPU
        // fed when max_inflight_compute is 6; set 1 to serialise prepare.
        int prepare_workers = 4;

        // Host-visible upload memory for JPEG compute decodes. initial_chunk is
        // reserved in the background at construction; the arena then stays
        // allocated until the decoder is destroyed or trimStaging(). At the
        // limit, preparation waits for retired decodes instead of growing.
        StagingArenaConfig staging;

        // Called from any thread when process() has new work. Must be thread-safe
        // and cheap (post an event, signal a condition variable).
        std::function<void()> wake;

        // Every submit to the queue goes through this when set; vkQueueSubmit otherwise.
        QueueSubmit submit;

        // Allow these image::SUPERCOMPRESS_* targets for native Basis uploads.
        // Restrict this for devices created with only some compression features
        // enabled. Zero forces the compute or CPU fallback for Basis textures.
        u32 native_basis_targets = ~0u;
    };

    class TextureDecoder : private NonCopyable
    {
    public:
        using Handle = u64;
        using Callback = std::function<void(const TextureResult& result)>;

        struct Texture
        {
            Handle handle = 0;      // 0 when the header failed; the callback does not fire
            // Empty until the callback: the VkImage is allocated at GPU record /
            // CPU upload time so cancelled/queued jobs do not pin full-frame memory.
            ImageAllocation image;
            TextureInfo info;
            std::string error;

            explicit operator bool () const
            {
                return handle != 0;
            }
        };

        // Defined in mango-vulkan (context.cpp); the codec library does not need VulkanContext
        TextureDecoder(VulkanContext& context, Allocator& allocator,
                       const TextureDecoderConfig& config = TextureDecoderConfig());

        TextureDecoder(VkPhysicalDevice physicalDevice, VkDevice device,
                       VkQueue queue, u32 queueFamilyIndex, Allocator& allocator,
                       const TextureDecoderConfig& config = TextureDecoderConfig());

        // Cancels everything, waits for in-flight work and fires the remaining
        // callbacks with Cancelled.
        ~TextureDecoder();

        // filename selects the decoder by extension (a bare ".jpg" works too).
        // Clamp and Tile allocate the full chain, decode the base level into it,
        // and build the rest in place. File mip chains (DDS, KTX, PVR) are not
        // uploaded; the base level is the only source. File textures want Clamp.
        Texture decode(ConstMemory memory, const std::string& filename, Callback callback,
                       TextureMipmapMode mipmaps = TextureMipmapMode::None);

        // The callback still fires, with Cancelled. CPU decodes stop early; GPU work
        // already submitted runs to completion before the callback.
        void cancel(Handle handle);

        // Owner thread: submit ready work, retire finished work, fire callbacks.
        void process();

        // Owner thread: process() until every decode has fired its callback.
        void wait();

        // Decodes whose callback has not fired yet.
        size_t pending() const;

        // Owner thread. Return a completed image and its info from this decoder
        // after all GPU users have retired and all views are destroyed.
        // Takes ownership. Keeps at most one single-level storage image for
        // a matching compute decode. Other images are destroyed immediately.
        void recycleImage(ImageAllocation image, const TextureInfo& info);

        // Compute upload memory: usage and reservation over the decoder lifetime.
        StagingArenaStats stagingStats() const;

        // Frees the staging chunks no decode is using.
        void trimStaging();

    private:
        struct Impl;
        std::unique_ptr<Impl> m;
    };

    // Sampled view in info.format. Use this (or chain VkImageViewUsageCreateInfo
    // with SAMPLED) for compute-decoded images: they carry STORAGE usage on a
    // mutable UNORM image that the _SRGB view format cannot express.
    VkImageView createTextureView(VkDevice device, const ImageAllocation& image, const TextureInfo& info);

    // Levels in a full 2D chain, including the base. 1x1 is one level.
    u32 textureLevelCount(u32 width, u32 height);

    // True when a LINEAR blit can read and write this optimal-tiling format.
    bool textureFormatCanBlit(VkPhysicalDevice physical, VkFormat format);

    // True when Tile can sample the image and draw the next mip into it.
    bool textureFormatCanDraw(VkPhysicalDevice physical, VkFormat format);

    // Level 0 is VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL. Levels 1..levels-1
    // are UNDEFINED. Every level is left SHADER_READ_ONLY_OPTIMAL.
    // Clamp needs TRANSFER_SRC, TRANSFER_DST, and a graphics queue.
    // Tile needs SAMPLED, COLOR_ATTACHMENT, `format` equal to the image format
    // (stored codes, not an sRGB view), and a graphics queue. `keep` outlives
    // the command buffer. None does nothing.
    bool generateTextureMipChain(VkDevice device, VkCommandBuffer cmd, VkImage image, VkFormat format,
        u32 width, u32 height, u32 levels, TextureMipmapMode mode, TextureMipChainKeep& keep);

    std::string_view getString(TextureStatus status);
    std::string_view getString(TextureDecodePath path);

} // namespace mango::vulkan
