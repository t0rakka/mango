/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/vulkan/texture_compressor.hpp>

#include <algorithm>
#include <deque>
#include <mutex>
#include <utility>

#include "compress/astc_arm_compute.hpp"
#include "compress/astc_niepp_compute.hpp"
#include "compress/bc1_compute.hpp"
#include "compress/bc4_compute.hpp"
#include "compress/bc6h_compute.hpp"
#include "compress/bc7_compute.hpp"
#include "compress/eac_compute.hpp"
#include "compress/eac_rg_compute.hpp"
#include "compress/etc2_a1_compute.hpp"
#include "compress/block_image.hpp"
#include "compress/etc2_compute.hpp"
#include "compress/etc2_rgba_compute.hpp"

namespace mango::vulkan
{

    namespace
    {

        struct AstcFootprint
        {
            int w = 0;
            int h = 0;
            bool srgb = false;
        };

        bool astcFootprint(VkFormat format, AstcFootprint& out)
        {
            struct Entry { VkFormat format; int w, h; bool srgb; };
            static const Entry kTable[] =
            {
                { VK_FORMAT_ASTC_4x4_UNORM_BLOCK,    4,  4, false },
                { VK_FORMAT_ASTC_5x4_UNORM_BLOCK,    5,  4, false },
                { VK_FORMAT_ASTC_5x5_UNORM_BLOCK,    5,  5, false },
                { VK_FORMAT_ASTC_6x5_UNORM_BLOCK,    6,  5, false },
                { VK_FORMAT_ASTC_6x6_UNORM_BLOCK,    6,  6, false },
                { VK_FORMAT_ASTC_8x5_UNORM_BLOCK,    8,  5, false },
                { VK_FORMAT_ASTC_8x6_UNORM_BLOCK,    8,  6, false },
                { VK_FORMAT_ASTC_8x8_UNORM_BLOCK,    8,  8, false },
                { VK_FORMAT_ASTC_10x5_UNORM_BLOCK,  10,  5, false },
                { VK_FORMAT_ASTC_10x6_UNORM_BLOCK,  10,  6, false },
                { VK_FORMAT_ASTC_10x8_UNORM_BLOCK,  10,  8, false },
                { VK_FORMAT_ASTC_10x10_UNORM_BLOCK, 10, 10, false },
                { VK_FORMAT_ASTC_12x10_UNORM_BLOCK, 12, 10, false },
                { VK_FORMAT_ASTC_12x12_UNORM_BLOCK, 12, 12, false },
                { VK_FORMAT_ASTC_4x4_SRGB_BLOCK,     4,  4, true },
                { VK_FORMAT_ASTC_5x4_SRGB_BLOCK,     5,  4, true },
                { VK_FORMAT_ASTC_5x5_SRGB_BLOCK,     5,  5, true },
                { VK_FORMAT_ASTC_6x5_SRGB_BLOCK,     6,  5, true },
                { VK_FORMAT_ASTC_6x6_SRGB_BLOCK,     6,  6, true },
                { VK_FORMAT_ASTC_8x5_SRGB_BLOCK,     8,  5, true },
                { VK_FORMAT_ASTC_8x6_SRGB_BLOCK,     8,  6, true },
                { VK_FORMAT_ASTC_8x8_SRGB_BLOCK,     8,  8, true },
                { VK_FORMAT_ASTC_10x5_SRGB_BLOCK,   10,  5, true },
                { VK_FORMAT_ASTC_10x6_SRGB_BLOCK,   10,  6, true },
                { VK_FORMAT_ASTC_10x8_SRGB_BLOCK,   10,  8, true },
                { VK_FORMAT_ASTC_10x10_SRGB_BLOCK,  10, 10, true },
                { VK_FORMAT_ASTC_12x10_SRGB_BLOCK,  12, 10, true },
                { VK_FORMAT_ASTC_12x12_SRGB_BLOCK,  12, 12, true },
            };
            for (const Entry& e : kTable)
            {
                if (e.format == format)
                {
                    out = { e.w, e.h, e.srgb };
                    return true;
                }
            }
            return false;
        }

        VkFormat astc4x4(bool srgb)
        {
            return srgb ? VK_FORMAT_ASTC_4x4_SRGB_BLOCK : VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
        }

        const std::vector<VkFormat>& supportedFormatList()
        {
            static const std::vector<VkFormat> formats =
            {
                VK_FORMAT_BC1_RGB_UNORM_BLOCK,
                VK_FORMAT_BC1_RGB_SRGB_BLOCK,
                VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
                VK_FORMAT_BC1_RGBA_SRGB_BLOCK,
                VK_FORMAT_BC3_UNORM_BLOCK,
                VK_FORMAT_BC3_SRGB_BLOCK,
                VK_FORMAT_BC4_UNORM_BLOCK,
                VK_FORMAT_BC5_UNORM_BLOCK,
                VK_FORMAT_BC6H_UFLOAT_BLOCK,
                VK_FORMAT_BC7_UNORM_BLOCK,
                VK_FORMAT_BC7_SRGB_BLOCK,
                VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK,
                VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK,
                VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK,
                VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK,
                VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,
                VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK,
                VK_FORMAT_EAC_R11_UNORM_BLOCK,
                VK_FORMAT_EAC_R11_SNORM_BLOCK,
                VK_FORMAT_EAC_R11G11_UNORM_BLOCK,
                VK_FORMAT_EAC_R11G11_SNORM_BLOCK,
                VK_FORMAT_ASTC_4x4_UNORM_BLOCK,
                VK_FORMAT_ASTC_4x4_SRGB_BLOCK,
                VK_FORMAT_ASTC_5x4_UNORM_BLOCK,
                VK_FORMAT_ASTC_5x4_SRGB_BLOCK,
                VK_FORMAT_ASTC_5x5_UNORM_BLOCK,
                VK_FORMAT_ASTC_5x5_SRGB_BLOCK,
                VK_FORMAT_ASTC_6x5_UNORM_BLOCK,
                VK_FORMAT_ASTC_6x5_SRGB_BLOCK,
                VK_FORMAT_ASTC_6x6_UNORM_BLOCK,
                VK_FORMAT_ASTC_6x6_SRGB_BLOCK,
                VK_FORMAT_ASTC_8x5_UNORM_BLOCK,
                VK_FORMAT_ASTC_8x5_SRGB_BLOCK,
                VK_FORMAT_ASTC_8x6_UNORM_BLOCK,
                VK_FORMAT_ASTC_8x6_SRGB_BLOCK,
                VK_FORMAT_ASTC_8x8_UNORM_BLOCK,
                VK_FORMAT_ASTC_8x8_SRGB_BLOCK,
                VK_FORMAT_ASTC_10x5_UNORM_BLOCK,
                VK_FORMAT_ASTC_10x5_SRGB_BLOCK,
                VK_FORMAT_ASTC_10x6_UNORM_BLOCK,
                VK_FORMAT_ASTC_10x6_SRGB_BLOCK,
                VK_FORMAT_ASTC_10x8_UNORM_BLOCK,
                VK_FORMAT_ASTC_10x8_SRGB_BLOCK,
                VK_FORMAT_ASTC_10x10_UNORM_BLOCK,
                VK_FORMAT_ASTC_10x10_SRGB_BLOCK,
                VK_FORMAT_ASTC_12x10_UNORM_BLOCK,
                VK_FORMAT_ASTC_12x10_SRGB_BLOCK,
                VK_FORMAT_ASTC_12x12_UNORM_BLOCK,
                VK_FORMAT_ASTC_12x12_SRGB_BLOCK,
            };
            return formats;
        }

        bool isSupported(VkFormat format)
        {
            const std::vector<VkFormat>& formats = supportedFormatList();
            return std::find(formats.begin(), formats.end(), format) != formats.end();
        }

        bool canRenderFormat(VkPhysicalDevice physical, VkFormat format)
        {
            return isSupported(format) && sampledBlockImageSupported(physical, format);
        }

        int refinePasses(CompressEffort effort)
        {
            return effort == CompressEffort::Fast ? 0 : 1;
        }

        template <typename CodecResult>
        CompressResult pack(u64 handle, const CodecResult& codec, ImageAllocation image, VkImageView view,
                            VkFormat written, VkFormat requested, u32 width, u32 height)
        {
            CompressResult result;
            result.handle = handle;
            result.requested = requested;
            result.format = written;
            result.width = width;
            result.height = height;
            result.encode_ms = codec.encode_ms;
            result.error = codec.error;
            if (codec.success && image)
            {
                result.status = TextureStatus::Ready;
                result.image = image;
                result.view = view;
            }
            else
            {
                result.status = TextureStatus::Failed;
                if (result.error.empty())
                    result.error = "encode failed";
            }
            return result;
        }

    } // namespace

    struct TextureCompressor::Impl
    {
        VkPhysicalDevice physical = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        VkQueue queue = VK_NULL_HANDLE;
        u32 family = 0;
        Allocator& allocator;
        TextureCompressorConfig config;
        VkCommandPool pool = VK_NULL_HANDLE;

        Bc1Compute bc1;
        Bc4Compute bc4;
        Bc6hCompute bc6h;
        Bc7Compute bc7;
        Etc2Compute etc2;
        Etc2A1Compute etc2a1;
        Etc2RgbaCompute etc2rgba;
        EacCompute eac;
        EacRgCompute eacrg;
        AstcNieppCompute astcFast;
        AstcArmCompute astcHigh;

        bool bc1Ready = false;
        bool bc4Ready = false;
        bool bc6hReady = false;
        bool bc7Ready = false;
        bool etc2Ready = false;
        bool etc2a1Ready = false;
        bool etc2rgbaReady = false;
        bool eacReady = false;
        bool eacrgReady = false;
        bool astcFastReady = false;
        bool astcHighReady = false;

        struct Job
        {
            CompressRequest request;
            TextureCompressor::Callback callback;
            u64 handle = 0;
            bool cancelled = false;
        };

        mutable std::mutex mutex;
        std::deque<Job> queueJobs;
        u64 nextHandle = 1;
        bool processing = false;

        Impl(VkPhysicalDevice physical, VkDevice device, VkQueue queue, u32 family,
             Allocator& allocator, const TextureCompressorConfig& config)
            : physical(physical)
            , device(device)
            , queue(queue)
            , family(family)
            , allocator(allocator)
            , config(config)
        {
            VkCommandPoolCreateInfo info
            {
                .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                .queueFamilyIndex = family,
            };
            vkCreateCommandPool(device, &info, nullptr, &pool);
        }

        ~Impl()
        {
            astcHigh.destroy();
            astcFast.destroy();
            eacrg.destroy();
            eac.destroy();
            etc2rgba.destroy();
            etc2a1.destroy();
            etc2.destroy();
            bc7.destroy();
            bc6h.destroy();
            bc4.destroy();
            bc1.destroy();
            if (pool)
                vkDestroyCommandPool(device, pool, nullptr);
        }

        template <typename Codec>
        bool ensure(Codec& codec, bool& ready, const char* name, std::string& error)
        {
            if (ready)
                return true;
            if (!codec.create(physical, device, queue, pool, allocator, error))
            {
                if (error.empty())
                    error = std::string(name) + " pipeline failed";
                return false;
            }
            ready = true;
            return true;
        }

        CompressResult run(const Job& job)
        {
            const CompressRequest& req = job.request;
            CompressResult failed;
            failed.handle = job.handle;
            failed.requested = req.format;
            failed.width = req.width;
            failed.height = req.height;
            failed.status = TextureStatus::Failed;

            if (!req.source || !req.sourceView || req.width == 0 || req.height == 0)
            {
                failed.error = "compress: source image, view, and size are required";
                return failed;
            }
            if (!isSupported(req.format))
            {
                failed.error = "compress: format is not supported";
                return failed;
            }

            VkFormat written = req.format;
            AstcFootprint foot;
            const bool astc = astcFootprint(req.format, foot);
            if (astc && req.effort == CompressEffort::Fast)
                written = astc4x4(foot.srgb);
            if (astc && req.effort == CompressEffort::High &&
                AstcArmCompute::sizeIndex(foot.w, foot.h) < 0)
            {
                failed.error = "compress: ASTC footprint is not supported at High effort";
                return failed;
            }

            ImageAllocation image;
            VkImageView view = VK_NULL_HANDLE;
            const int effort = refinePasses(req.effort);
            std::string error;

            auto failCodec = [&] (const std::string& message)
            {
                failed.error = message;
                return failed;
            };

            switch (written)
            {
                case VK_FORMAT_BC1_RGB_UNORM_BLOCK:
                case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
                case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
                case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
                {
                    if (!ensure(bc1, bc1Ready, "BC1", error))
                        return failCodec(error);
                    const bool punch = written == VK_FORMAT_BC1_RGBA_UNORM_BLOCK ||
                                       written == VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
                    Bc1ComputeEncodeResult codec = bc1.encodeFromImage(
                        req.source, req.sourceView, req.width, req.height, punch, effort,
                        written, &image, &view, nullptr, 0);
                    return pack(job.handle, codec, image, view, written, req.format, req.width, req.height);
                }
                case VK_FORMAT_BC3_UNORM_BLOCK:
                case VK_FORMAT_BC3_SRGB_BLOCK:
                {
                    if (!ensure(bc4, bc4Ready, "BC3", error))
                        return failCodec(error);
                    Bc4ComputeEncodeResult codec = bc4.encodeFromImage(
                        Bc4Mode::BC3, req.source, req.sourceView, req.width, req.height,
                        0, effort, written, &image, &view, nullptr, 0);
                    return pack(job.handle, codec, image, view, written, req.format, req.width, req.height);
                }
                case VK_FORMAT_BC4_UNORM_BLOCK:
                {
                    if (!ensure(bc4, bc4Ready, "BC4", error))
                        return failCodec(error);
                    Bc4ComputeEncodeResult codec = bc4.encodeFromImage(
                        Bc4Mode::BC4, req.source, req.sourceView, req.width, req.height,
                        0, effort, written, &image, &view, nullptr, 0);
                    return pack(job.handle, codec, image, view, written, req.format, req.width, req.height);
                }
                case VK_FORMAT_BC5_UNORM_BLOCK:
                {
                    if (!ensure(bc4, bc4Ready, "BC5", error))
                        return failCodec(error);
                    Bc4ComputeEncodeResult codec = bc4.encodeFromImage(
                        Bc4Mode::BC5, req.source, req.sourceView, req.width, req.height,
                        0, effort, written, &image, &view, nullptr, 0);
                    return pack(job.handle, codec, image, view, written, req.format, req.width, req.height);
                }
                case VK_FORMAT_BC6H_UFLOAT_BLOCK:
                {
                    if (!ensure(bc6h, bc6hReady, "BC6H", error))
                        return failCodec(error);
                    Bc6hComputeEncodeResult codec = bc6h.encodeFromImage(
                        req.source, req.sourceView, req.width, req.height,
                        written, &image, &view, nullptr, 0);
                    return pack(job.handle, codec, image, view, written, req.format, req.width, req.height);
                }
                case VK_FORMAT_BC7_UNORM_BLOCK:
                case VK_FORMAT_BC7_SRGB_BLOCK:
                {
                    if (!ensure(bc7, bc7Ready, "BC7", error))
                        return failCodec(error);
                    Bc7ComputeEncodeResult codec = bc7.encodeFromImage(
                        req.source, req.sourceView, req.width, req.height,
                        written, &image, &view, nullptr, 0);
                    return pack(job.handle, codec, image, view, written, req.format, req.width, req.height);
                }
                case VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK:
                case VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK:
                {
                    if (!ensure(etc2, etc2Ready, "ETC2", error))
                        return failCodec(error);
                    Etc2ComputeEncodeResult codec = etc2.encodeFromImage(
                        req.source, req.sourceView, req.width, req.height,
                        written, &image, &view, nullptr, 0);
                    return pack(job.handle, codec, image, view, written, req.format, req.width, req.height);
                }
                case VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK:
                case VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK:
                {
                    if (!ensure(etc2a1, etc2a1Ready, "ETC2 A1", error))
                        return failCodec(error);
                    Etc2A1ComputeEncodeResult codec = etc2a1.encodeFromImage(
                        req.source, req.sourceView, req.width, req.height,
                        written, &image, &view, nullptr, 0);
                    return pack(job.handle, codec, image, view, written, req.format, req.width, req.height);
                }
                case VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK:
                case VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK:
                {
                    if (!ensure(etc2rgba, etc2rgbaReady, "ETC2 RGBA", error))
                        return failCodec(error);
                    Etc2RgbaComputeEncodeResult codec = etc2rgba.encodeFromImage(
                        req.source, req.sourceView, req.width, req.height,
                        written, &image, &view, nullptr, 0);
                    return pack(job.handle, codec, image, view, written, req.format, req.width, req.height);
                }
                case VK_FORMAT_EAC_R11_UNORM_BLOCK:
                case VK_FORMAT_EAC_R11_SNORM_BLOCK:
                {
                    if (!ensure(eac, eacReady, "EAC", error))
                        return failCodec(error);
                    const u32 signedMode = written == VK_FORMAT_EAC_R11_SNORM_BLOCK ? 1u : 0u;
                    EacComputeEncodeResult codec = eac.encodeFromImage(
                        req.source, req.sourceView, req.width, req.height, 0, signedMode,
                        written, &image, &view, nullptr, 0);
                    return pack(job.handle, codec, image, view, written, req.format, req.width, req.height);
                }
                case VK_FORMAT_EAC_R11G11_UNORM_BLOCK:
                case VK_FORMAT_EAC_R11G11_SNORM_BLOCK:
                {
                    if (!ensure(eacrg, eacrgReady, "EAC RG", error))
                        return failCodec(error);
                    const u32 signedMode = written == VK_FORMAT_EAC_R11G11_SNORM_BLOCK ? 1u : 0u;
                    EacRgComputeEncodeResult codec = eacrg.encodeFromImage(
                        req.source, req.sourceView, req.width, req.height, signedMode,
                        written, &image, &view, nullptr, 0);
                    return pack(job.handle, codec, image, view, written, req.format, req.width, req.height);
                }
                default:
                    break;
            }

            if (!astc)
                return failCodec("compress: format is not supported");

            if (req.effort == CompressEffort::Fast)
            {
                if (!ensure(astcFast, astcFastReady, "ASTC", error))
                    return failCodec(error);
                AstcNieppComputeEncodeResult codec = astcFast.encodeFromImage(
                    req.source, req.sourceView, req.width, req.height,
                    written, &image, &view, nullptr, 0);
                return pack(job.handle, codec, image, view, written, req.format, req.width, req.height);
            }

            if (!ensure(astcHigh, astcHighReady, "ASTC", error))
                return failCodec(error);
            AstcArmComputeEncodeResult codec = astcHigh.encodeFromImage(
                req.source, req.sourceView, req.width, req.height,
                foot.w, foot.h, 0, written, &image, &view, nullptr, 0);
            return pack(job.handle, codec, image, view, written, req.format, req.width, req.height);
        }

        void process()
        {
            Job job;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (processing || queueJobs.empty())
                    return;
                job = std::move(queueJobs.front());
                queueJobs.pop_front();
                processing = true;
            }

            CompressResult result;
            if (job.cancelled)
            {
                result.handle = job.handle;
                result.requested = job.request.format;
                result.status = TextureStatus::Cancelled;
                result.width = job.request.width;
                result.height = job.request.height;
            }
            else
            {
                result = run(job);
            }

            if (job.callback)
                job.callback(result);

            std::lock_guard<std::mutex> lock(mutex);
            processing = false;
        }
    };

    TextureCompressor::TextureCompressor(VulkanContext& context, Allocator& allocator, const TextureCompressorConfig& config)
        : m(std::make_unique<Impl>(context.physicalDevice(), context.device(), context.graphicsQueue(),
                                   context.graphicsQueueFamilyIndex(), allocator, config))
    {
    }

    TextureCompressor::TextureCompressor(VkPhysicalDevice physicalDevice, VkDevice device,
                                         VkQueue queue, u32 queueFamilyIndex, Allocator& allocator,
                                         const TextureCompressorConfig& config)
        : m(std::make_unique<Impl>(physicalDevice, device, queue, queueFamilyIndex, allocator, config))
    {
    }

    TextureCompressor::~TextureCompressor() = default;

    bool TextureCompressor::canEncode(VkFormat format) const
    {
        return isSupported(format);
    }

    std::vector<VkFormat> TextureCompressor::encodeFormats() const
    {
        return supportedFormatList();
    }

    bool TextureCompressor::canRender(VkFormat format) const
    {
        return canRenderFormat(m->physical, format);
    }

    std::vector<VkFormat> TextureCompressor::renderFormats() const
    {
        std::vector<VkFormat> formats;
        for (VkFormat format : encodeFormats())
        {
            if (canRender(format))
                formats.push_back(format);
        }
        return formats;
    }

    CompressResult TextureCompressor::compress(const CompressRequest& request, Callback callback)
    {
        CompressResult queued;
        queued.requested = request.format;
        queued.width = request.width;
        queued.height = request.height;
        queued.status = TextureStatus::Failed;

        {
            std::lock_guard<std::mutex> lock(m->mutex);
            Impl::Job job;
            job.request = request;
            job.callback = std::move(callback);
            job.handle = m->nextHandle++;
            queued.handle = job.handle;
            m->queueJobs.push_back(std::move(job));
        }

        if (m->config.wake)
            m->config.wake();
        return queued;
    }

    CompressResult TextureCompressor::compressSync(const CompressRequest& request)
    {
        CompressResult done;
        bool ready = false;
        compress(request, [&] (const CompressResult& result)
        {
            done = result;
            ready = true;
        });
        while (!ready)
            process();
        return done;
    }

    void TextureCompressor::cancel(Handle handle)
    {
        std::lock_guard<std::mutex> lock(m->mutex);
        for (Impl::Job& job : m->queueJobs)
        {
            if (job.handle == handle)
                job.cancelled = true;
        }
    }

    void TextureCompressor::process()
    {
        m->process();
    }

    void TextureCompressor::wait()
    {
        while (pending())
            process();
    }

    bool TextureCompressor::pending() const
    {
        std::lock_guard<std::mutex> lock(m->mutex);
        return !m->queueJobs.empty() || m->processing;
    }

} // namespace mango::vulkan
