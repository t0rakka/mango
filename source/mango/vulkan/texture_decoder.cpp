/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <future>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include <mango/core/half.hpp>
#include <mango/core/print.hpp>
#include <mango/core/thread.hpp>
#include <mango/core/timer.hpp>
#include <mango/image/bicubic.hpp>
#include <mango/image/decoder.hpp>
#include <mango/image/inspect.hpp>
#include <mango/image/jpeg.hpp>
#include <mango/image/surface.hpp>
#include <mango/vulkan/compiler.hpp>
#include <mango/vulkan/texture_decoder.hpp>
#include <mango/vulkan/vulkan_api.hpp>

#include "jpeg_compute.hpp"
#include "icc_compute.hpp"
#include "decompress/block_compute.hpp"
#include "queue_submitter.hpp"

namespace mango::vulkan
{

namespace
{

using image::Bitmap;
using image::detail::IccMode;
using image::ColorInfo;
using image::ColorPrimaries;
using image::Format;
using image::ImageDecoder;
using image::ImageHeader;
using image::Surface;
using image::TextureCompression;
using image::TransferFunction;

double elapsedMs(u64 t0)
{
    return double(Time::us() - t0) / 1000.0;
}

// ---------------------------------------------------------------------------
// colour plan (iFap classifyColor)
// ---------------------------------------------------------------------------

Format formatU8()  { return Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8); }
Format formatU16() { return Format(64, Format::UNORM, Format::RGBA, 16, 16, 16, 16); }
Format formatF16() { return Format(64, Format::FLOAT16, Format::RGBA, 16, 16, 16, 16); }
Format formatF32() { return Format(128, Format::FLOAT32, Format::RGBA, 32, 32, 32, 32); }

Format decodeBitmapFormat(const ImageHeader& header)
{
    // Palette/indexed sources decode into RGBA; mango resolves the palette on
    // decode when the destination format does not match the file format.
    if (header.format.isIndexed())
        return header.format.bits > 8 ? formatU16() : formatU8();

    if (header.format.isFloat())
        return header.format.bits > 64 ? formatF32() : formatF16();

    if (header.format.bits > 32)
        return formatU16();

    return formatU8();
}

// Basis uses UNORM transcode IDs for both linear and sRGB data.
// Keep alpha for LDR and match the HDR source's ASTC footprint.
struct BasisTarget
{
    u32 flag;
    u32 compression;
    VkFormat linear;
    VkFormat srgb;
};
constexpr BasisTarget basisTargets[] = {
    { image::SUPERCOMPRESS_BC7_UNORM, TextureCompression::BC7_UNORM,
        VK_FORMAT_BC7_UNORM_BLOCK, VK_FORMAT_BC7_SRGB_BLOCK },
    { image::SUPERCOMPRESS_ASTC_RGBA_4x4, TextureCompression::ASTC_UNORM_4x4,
        VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_FORMAT_ASTC_4x4_SRGB_BLOCK },
    { image::SUPERCOMPRESS_ETC2_RGBA, TextureCompression::ETC2_RGBA,
        VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK },
    { image::SUPERCOMPRESS_BC6H_UF16, TextureCompression::BC6H_UF16,
        VK_FORMAT_BC6H_UFLOAT_BLOCK, VK_FORMAT_UNDEFINED },
    { image::SUPERCOMPRESS_ASTC_HDR_4x4, TextureCompression::ASTC_FLOAT_4x4,
        VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK, VK_FORMAT_UNDEFINED },
    { image::SUPERCOMPRESS_ASTC_HDR_6x6, TextureCompression::ASTC_FLOAT_6x6,
        VK_FORMAT_ASTC_6x6_SFLOAT_BLOCK, VK_FORMAT_UNDEFINED },
};

struct ColorPlan
{
    VkFormat format = VK_FORMAT_R8G8B8A8_SRGB;  // sampled texture format
    Format bitmap_format = formatU8();          // CPU decode layout
    bool convert = false;                       // linearize() to scene-linear BT.709 fp16
};

// Fast paths keep BT.709 sRGB/linear content in a format the sampler decodes;
// everything else (other primaries, exact chromaticities, PQ/HLG, explicit
// gamma) is baked to scene-linear BT.709 fp16. ICC conversion targets
// sRGB codes for RGBA8 and precedes linearization for high precision.
ColorPlan classifyColor(const ImageHeader& header, bool has_icc)
{
    const ColorInfo& color = header.color;
    const bool is_float = header.format.isFloat();

    ColorPlan plan;

    ColorPrimaries prim = color.primaries;
    if (color.has_chromaticities)
    {
        prim = image::identifyPrimaries(color.white, color.red, color.green, color.blue);
    }

    TransferFunction transfer = color.transfer;
    if (transfer == TransferFunction::Unspecified)
    {
        // Containers such as PVR signal the transfer separately from the block layout.
        const bool linear = is_float || (header.compression && TextureCompression(header.compression).isLinear());
        transfer = linear ? TransferFunction::Linear : TransferFunction::sRGB;
    }

    const bool explicit_gamma = color.gamma != 0.0f;
    const bool bt709 = prim == ColorPrimaries::BT709;

    if (bt709 && !has_icc && !explicit_gamma)
    {
        if (transfer == TransferFunction::Linear)
        {
            if (is_float)
            {
                const bool wide = header.format.bits > 64;
                plan.format = wide ? VK_FORMAT_R32G32B32A32_SFLOAT : VK_FORMAT_R16G16B16A16_SFLOAT;
                plan.bitmap_format = wide ? formatF32() : formatF16();
            }
            else if (header.format.bits > 32)
            {
                plan.convert = true;
                plan.format = VK_FORMAT_R16G16B16A16_SFLOAT;
                plan.bitmap_format = formatU16();
            }
            else
            {
                plan.format = VK_FORMAT_R8G8B8A8_UNORM;
                plan.bitmap_format = decodeBitmapFormat(header);
            }
            return plan;
        }

        if (transfer == TransferFunction::sRGB && !is_float)
        {
            if (header.format.bits > 32)
            {
                plan.convert = true;
                plan.format = VK_FORMAT_R16G16B16A16_SFLOAT;
                plan.bitmap_format = formatU16();
            }
            else
            {
                plan.format = VK_FORMAT_R8G8B8A8_SRGB;
                plan.bitmap_format = decodeBitmapFormat(header);
            }
            return plan;
        }
    }

    if (has_icc)
    {
        if (is_float)
        {
            plan.format = VK_FORMAT_R16G16B16A16_SFLOAT;
            plan.bitmap_format = formatF16();
        }
        else if (header.format.bits > 32)
        {
            plan.convert = true;
            plan.format = VK_FORMAT_R16G16B16A16_SFLOAT;
            plan.bitmap_format = formatU16();
        }
        else
        {
            plan.format = VK_FORMAT_R8G8B8A8_SRGB;
            plan.bitmap_format = decodeBitmapFormat(header);
        }
        return plan;
    }

    plan.convert = true;
    plan.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    plan.bitmap_format = decodeBitmapFormat(header);
    return plan;
}

bool isHdrContent(const ImageHeader& header, const ColorPlan& plan)
{
    if (header.format.isFloat() || header.linear)
        return true;

    TransferFunction transfer = header.color.transfer;
    if (transfer == TransferFunction::Unspecified)
        transfer = TransferFunction::sRGB;

    if (transfer == TransferFunction::PQ || transfer == TransferFunction::HLG)
        return true;

    if (header.compression != TextureCompression::NONE)
        return false;

    if (plan.convert && header.format.bits > 32)
        return transfer == TransferFunction::Linear;

    return false;
}

// ---------------------------------------------------------------------------
// report strings
// ---------------------------------------------------------------------------

std::string primariesName(ColorPrimaries p)
{
    switch (p)
    {
        case ColorPrimaries::BT709: return "BT.709";
        case ColorPrimaries::BT470M: return "BT.470M";
        case ColorPrimaries::BT601_625: return "BT.601-625";
        case ColorPrimaries::BT601_525: return "BT.601-525";
        case ColorPrimaries::BT2020: return "BT.2020";
        case ColorPrimaries::SMPTE428: return "XYZ";
        case ColorPrimaries::DCI_P3: return "DCI-P3";
        case ColorPrimaries::DisplayP3: return "Display P3";
        case ColorPrimaries::AdobeRGB: return "Adobe RGB";
        case ColorPrimaries::ACES_AP0: return "ACES AP0";
        case ColorPrimaries::ACES_AP1: return "ACES AP1";
        default: return "unspecified";
    }
}

std::string transferName(TransferFunction t)
{
    switch (t)
    {
        case TransferFunction::BT709: return "BT.709";
        case TransferFunction::Gamma22: return "gamma 2.2";
        case TransferFunction::Gamma28: return "gamma 2.8";
        case TransferFunction::Linear: return "linear";
        case TransferFunction::sRGB: return "sRGB";
        case TransferFunction::PQ: return "PQ";
        case TransferFunction::HLG: return "HLG";
        default: return "unspecified";
    }
}

std::string colorSourceName(const ColorInfo& color)
{
    std::string s = primariesName(color.primaries);
    if (color.has_chromaticities)
    {
        const ColorPrimaries id = image::identifyPrimaries(color.white, color.red, color.green, color.blue);
        s = id == ColorPrimaries::Unspecified ? std::string("custom chromaticities") : primariesName(id) + " (chromaticities)";
    }
    s += " ";
    s += transferName(color.transfer);
    if (color.gamma != 0.0f)
        s += fmt::format(" gamma {:.3f}", color.gamma);
    return s;
}

std::string formatName(const Format& format)
{
    if (format.isIndexed())
        return "indexed";

    const char* type = format.isFloat() ? "float" : "integer";
    std::string s = fmt::format("{}-bit {}", format.bits, type);
    if (format.isLuminance())
        s += " luminance";
    return s;
}

std::string lowerExtension(const std::string& filename)
{
    const size_t dot = filename.find_last_of('.');
    std::string ext = dot == std::string::npos ? filename : filename.substr(dot);
    for (char& c : ext)
        c = char(std::tolower(u8(c)));
    return ext;
}

bool isJpegExtension(const std::string& ext)
{
    return ext == ".jpg" || ext == ".jpeg" || ext == ".jpe" || ext == ".jfif" || ext == ".jfi";
}

u32 readBE32(const u8* p)
{
    return (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | u32(p[3]);
}

// The profile's 'desc' tag: textDescriptionType in ICC v2, multiLocalizedUnicodeType in v4.
std::string iccDescription(ConstMemory icc)
{
    if (icc.size < 132)
        return {};

    const u8* base = icc.address;
    const u32 count = readBE32(base + 128);
    for (u32 i = 0; i < count; ++i)
    {
        const size_t entry = 132 + size_t(i) * 12;
        if (entry + 12 > icc.size)
            break;

        if (std::memcmp(base + entry, "desc", 4) != 0)
            continue;

        const size_t offset = readBE32(base + entry + 4);
        const size_t size = readBE32(base + entry + 8);
        if (offset > icc.size || size > icc.size - offset || size < 12)
            return {};

        const u8* tag = base + offset;
        std::string text;

        if (std::memcmp(tag, "desc", 4) == 0)
        {
            const size_t n = std::min<size_t>(readBE32(tag + 8), size - 12);
            for (size_t k = 0; k < n && tag[12 + k]; ++k)
                text += char(tag[12 + k]);
        }
        else if (std::memcmp(tag, "mluc", 4) == 0 && size >= 28)
        {
            const u32 records = readBE32(tag + 8);
            if (records > 0)
            {
                const size_t length = readBE32(tag + 20);
                const size_t start = readBE32(tag + 24);
                if (start <= size && length <= size - start)
                {
                    for (size_t k = 0; k + 1 < length; k += 2)
                    {
                        const u16 c = u16((tag[start + k] << 8) | tag[start + k + 1]);
                        if (!c)
                            break;
                        text += c < 128 ? char(c) : '?';
                    }
                }
            }
        }

        while (!text.empty() && (text.back() == ' ' || text.back() == '\0'))
            text.pop_back();
        return text;
    }

    return {};
}

// ---------------------------------------------------------------------------
// downscale
// ---------------------------------------------------------------------------

// Smallest of 1, 2, 4, 8 such that ceil(width/factor) and ceil(height/factor)
// fit in max_dimension. 0 when even a DC-only decode (factor 8) does not fit.
// A factor of 4 puts any legal JPEG (65535 on a side) inside a 16K texture.
u32 jpegReduction(u32 width, u32 height, u32 max_dimension)
{
    if (max_dimension == 0)
        return 1;
    const u32 factors[] = { 1u, 2u, 4u, 8u };
    for (u32 factor : factors)
    {
        const u32 w = (width + factor - 1u) / factor;
        const u32 h = (height + factor - 1u) / factor;
        if (w <= max_dimension && h <= max_dimension && w > 0 && h > 0)
            return factor;
    }
    return 0;
}

void computeDownscaleDimensions(u32 width, u32 height, u32 max_dimension, u32& out_width, u32& out_height)
{
    out_width = width;
    out_height = height;

    if (width <= max_dimension && height <= max_dimension)
        return;

    const double scale = std::min(double(max_dimension) / double(width),
                                  double(max_dimension) / double(height));
    out_width = std::clamp(u32(double(width) * scale), 1u, max_dimension);
    out_height = std::clamp(u32(double(height) * scale), 1u, max_dimension);
}

template <typename T>
float loadComponent(const T& v)
{
    return float(v);
}

template <typename T>
T storeComponent(float v)
{
    return T(v);
}

template <>
u16 storeComponent<u16>(float v)
{
    return u16(std::clamp(v + 0.5f, 0.0f, 65535.0f));
}

// Box filter with fractional edge coverage on 4-channel pixels.
template <typename T>
void areaDownscale(const Surface& dest, const Surface& source)
{
    const double sx = double(source.width) / double(dest.width);
    const double sy = double(source.height) / double(dest.height);

    ConcurrentQueue q;

    const int block = 16;
    for (int y0 = 0; y0 < dest.height; y0 += block)
    {
        const int y1 = std::min(dest.height, y0 + block);
        q.enqueue([=, &dest, &source]
        {
            std::vector<float> acc(size_t(dest.width) * 4);

            for (int y = y0; y < y1; ++y)
            {
                const double fy0 = y * sy;
                const double fy1 = (y + 1) * sy;
                const int iy0 = int(fy0);
                const int iy1 = std::min(source.height, int(std::ceil(fy1)));

                std::fill(acc.begin(), acc.end(), 0.0f);

                for (int iy = iy0; iy < iy1; ++iy)
                {
                    const float wy = float(std::min(fy1, double(iy + 1)) - std::max(fy0, double(iy)));
                    const T* src = reinterpret_cast<const T*>(source.address(0, iy));

                    for (int x = 0; x < dest.width; ++x)
                    {
                        const double fx0 = x * sx;
                        const double fx1 = (x + 1) * sx;
                        const int ix0 = int(fx0);
                        const int ix1 = std::min(source.width, int(std::ceil(fx1)));

                        float r = 0.0f, g = 0.0f, b = 0.0f, a = 0.0f;
                        for (int ix = ix0; ix < ix1; ++ix)
                        {
                            const float wx = float(std::min(fx1, double(ix + 1)) - std::max(fx0, double(ix)));
                            const T* p = src + size_t(ix) * 4;
                            r += loadComponent(p[0]) * wx;
                            g += loadComponent(p[1]) * wx;
                            b += loadComponent(p[2]) * wx;
                            a += loadComponent(p[3]) * wx;
                        }

                        float* o = acc.data() + size_t(x) * 4;
                        o[0] += r * wy;
                        o[1] += g * wy;
                        o[2] += b * wy;
                        o[3] += a * wy;
                    }
                }

                const float scale = float(1.0 / (sx * sy));
                T* dst = reinterpret_cast<T*>(dest.address(0, y));
                for (int i = 0; i < dest.width * 4; ++i)
                {
                    dst[i] = storeComponent<T>(acc[i] * scale);
                }
            }
        });
    }

    q.wait();
}

void downscaleSurface(const Surface& dest, const Surface& source)
{
    const Format& format = source.format;
    if (format.bits == 32 && !format.isFloat())
    {
        image::u32_bicubic_blit(dest, source, 0.0f, 0.0f, float(source.width), float(source.height));
    }
    else if (format.type == Format::FLOAT16)
    {
        areaDownscale<float16>(dest, source);
    }
    else if (format.type == Format::FLOAT32)
    {
        areaDownscale<float>(dest, source);
    }
    else
    {
        areaDownscale<u16>(dest, source);
    }
}

size_t surfaceBytes(const Surface& s)
{
    return size_t(s.width) * size_t(s.height) * size_t(s.format.bytes());
}

} // namespace

// ---------------------------------------------------------------------------
// Impl
// ---------------------------------------------------------------------------

struct TextureDecoder::Impl
{
    enum class Path
    {
        Cpu,
        JpegCompute,
        Blocks,
    };

    struct Job
    {
        Handle handle = 0;
        Callback callback;
        ConstMemory memory;
        std::string extension;

        std::unique_ptr<ImageDecoder> decoder;
        ImageHeader header;
        ColorPlan plan;
        bool downscale = false;
        int reduce = 1;                 // JPEG iDCT reduction, 1/2/4/8. 0 = does not fit, CPU scales.
        bool jpeg = false;
        TextureMipmapMode mipmaps = TextureMipmapMode::None;
        TextureMipChainKeep mip_keep;
        std::string compute_reason;        // set when a JPEG cannot take compute before parsing

        ImageAllocation image;
        TextureInfo info;
        TextureReport report;
        TextureStatus status = TextureStatus::Failed;
        std::string error;
        std::atomic<bool> cancelled { false };
        u64 start_us = 0;
        u64 queued_us = 0;
        u64 prepared_us = 0;
        u64 submit_us = 0; // set at vkQueueSubmit; ready_ms is fence − this

        Path path = Path::Cpu;

        detail::BlockPlan blocks;
        TextureInfo cpu_info;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE;

        // CPU pixels or compressed blocks
        BufferAllocation staging;
        u32 staging_bytes_per_pixel = 0;
        std::future<void> future;

        // JPEG compute path
        std::unique_ptr<detail::JpegComputeJob> compute;
        VkImageView storage_view = VK_NULL_HANDLE;
        detail::IccBinding icc;
        IccMode icc_mode = IccMode::Pending;

        // owner thread
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        // Shared across a multi-CB vkQueueSubmit batch; only the owner returns
        // the fence to the free list (must be the last job waited in the batch).
        bool fence_owner = false;
        bool submitted = false;
    };

    using JobPtr = std::shared_ptr<Job>;

    std::unique_ptr<detail::BlockCompute> m_blocks;
    std::unique_ptr<detail::IccCompute> m_icc;
    u32 m_max_storage_range = 0;
    VkPhysicalDevice m_physical_device;
    VkDevice m_device;
    bool m_graphics = false;
    VkQueue m_queue;
    u32 m_queue_family;
    Allocator& m_allocator;
    TextureDecoderConfig m_config;
    QueueSubmitter m_submitter;

    u32 m_max_dimension = 0;
    bool m_storage_supported = false;
    std::unique_ptr<StagingArena> m_staging;
    std::future<void> m_staging_reserve;
    std::unique_ptr<detail::JpegCompute> m_compute;

    ImageAllocation m_spare;
    u32 m_spare_width = 0;
    u32 m_spare_height = 0;

    // owner thread resources
    VkCommandPool m_command_pool = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> m_free_cmds;
    std::vector<VkFence> m_free_fences;

    mutable std::mutex m_mutex;
    std::condition_variable m_worker_cv;
    std::condition_variable m_waiter_cv;
    std::condition_variable m_owner_cv;
    u64 m_owner_signal = 0;
    bool m_stop = false;

    Handle m_next_handle = 0;
    std::unordered_map<Handle, JobPtr> m_jobs;
    std::deque<JobPtr> m_prepare;       // worker: JPEG classification + compute prep
    std::deque<JobPtr> m_cpu_waiting;   // CPU decodes not started yet
    int m_cpu_running = 0;
    std::deque<JobPtr> m_ready;         // owner: needs submit
    std::deque<JobPtr> m_inflight;      // waiter: submitted, in fence order
    std::deque<JobPtr> m_finished;      // owner: retire + callback

    std::vector<std::thread> m_workers;
    std::thread m_waiter;

    Impl(VkPhysicalDevice physicalDevice, VkDevice device, VkQueue queue, u32 family,
         Allocator& allocator, const TextureDecoderConfig& config)
        : m_physical_device(physicalDevice)
        , m_device(device)
        , m_queue(queue)
        , m_queue_family(family)
        , m_allocator(allocator)
        , m_config(config)
        , m_submitter(device, queue, config.submit)
    {
        m_config.max_inflight_compute = std::max(m_config.max_inflight_compute, 1);
        m_config.max_concurrent_cpu = std::max(m_config.max_concurrent_cpu, 1);
        m_config.prepare_workers = std::max(m_config.prepare_workers, 1);

        VkPhysicalDeviceProperties props = {};
        vkGetPhysicalDeviceProperties(physicalDevice, &props);
        m_max_dimension = props.limits.maxImageDimension2D;

        u32 family_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &family_count, nullptr);
        std::vector<VkQueueFamilyProperties> families(family_count);
        vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &family_count, families.data());
        m_graphics = family < family_count && (families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT);

        const bool compute = config.compute && family < family_count &&
            (families[family].queueFlags & VK_QUEUE_COMPUTE_BIT);
        if (compute)
        {
            VkFormatProperties format {};
            vkGetPhysicalDeviceFormatProperties(physicalDevice, VK_FORMAT_R8G8B8A8_UNORM, &format);
            if (format.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)
                m_icc = std::make_unique<detail::IccCompute>(device, allocator);
            m_blocks = std::make_unique<detail::BlockCompute>(device);
            m_max_storage_range = props.limits.maxStorageBufferRange;
        }

        VkCommandPoolCreateInfo pool_info =
        {
            .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT | VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
            .queueFamilyIndex = family,
        };
        vkCreateCommandPool(m_device, &pool_info, nullptr, &m_command_pool);

        if (compute)
        {
            m_staging = std::make_unique<StagingArena>(allocator, m_config.staging);
            m_compute = std::make_unique<detail::JpegCompute>(physicalDevice, device, allocator,
                *m_staging, m_config.max_inflight_compute);
            m_storage_supported = m_compute->supported();
            if (!m_storage_supported)
            {
                m_compute.reset();
                m_staging.reset();
            }
            else
            {
                // The first chunk costs tens of ms on some drivers; keep it off the first decode.
                m_staging_reserve = std::async(std::launch::async, [this]
                {
                    m_staging->reserve(m_config.staging.initial_chunk);
                });
            }
        }

        m_workers.reserve(size_t(m_config.prepare_workers));
        for (int i = 0; i < m_config.prepare_workers; ++i)
            m_workers.emplace_back([this] { workerMain(); });
        m_waiter = std::thread([this] { waiterMain(); });
    }

    ~Impl()
    {
        {
            std::lock_guard lock(m_mutex);
            for (auto& it : m_jobs)
            {
                cancelLocked(*it.second);
            }
        }

        wait();

        {
            std::lock_guard lock(m_mutex);
            m_stop = true;
        }
        m_worker_cv.notify_all();
        m_waiter_cv.notify_all();
        for (std::thread& worker : m_workers)
            worker.join();
        m_waiter.join();

        for (VkFence fence : m_free_fences)
            vkDestroyFence(m_device, fence, nullptr);

        if (m_command_pool)
            vkDestroyCommandPool(m_device, m_command_pool, nullptr);

        if (m_staging_reserve.valid())
            m_staging_reserve.wait();
        m_compute.reset();
        m_allocator.destroyImage(m_spare);
        m_staging.reset();
    }

    StagingArenaStats stagingStats() const
    {
        return m_staging ? m_staging->stats() : StagingArenaStats();
    }

    void trimStaging()
    {
        if (m_staging)
            m_staging->trim();
    }

    void notifyOwner()
    {
        {
            std::lock_guard lock(m_mutex);
            ++m_owner_signal;
        }
        m_owner_cv.notify_all();
        if (m_config.wake)
            m_config.wake();
    }

    void cancelLocked(Job& job)
    {
        job.cancelled = true;
        if (job.decoder)
            job.decoder->cancel();
    }

    // -----------------------------------------------------------------------
    // decode (any thread)
    // -----------------------------------------------------------------------

    Texture decode(ConstMemory memory, const std::string& filename, Callback callback, TextureMipmapMode mipmaps)
    {
        Texture texture;

        // Warm the mapping before header parse / prepare touch it (page faults
        // otherwise land inside unstuff_ms on cold corpora).
        if (memory.address && memory.size)
        {
#if defined(MANGO_PLATFORM_WINDOWS)
            WIN32_MEMORY_RANGE_ENTRY entry = {};
            entry.VirtualAddress = const_cast<void*>(static_cast<const void*>(memory.address));
            entry.NumberOfBytes = SIZE_T(memory.size);
            PrefetchVirtualMemory(GetCurrentProcess(), 1, &entry, 0);
#else
            volatile const u8* p = memory.address;
            const u8* end = memory.address + memory.size;
            for (; p < end; p += 4096)
                (void)*p;
            if (memory.size)
                (void)*(end - 1);
#endif
        }

        const u64 t0 = Time::us();
        auto job = std::make_shared<Job>();
        job->start_us = t0;
        job->callback = std::move(callback);
        job->memory = memory;
        job->extension = lowerExtension(filename);
        // Content wins over the filename. A PICT saved as .jpg is not a JPEG
        // stream, and the reduced-iDCT path must not size the decode from it.
        const std::string detected = image::detectImageFormatExtension(memory);
        job->jpeg = detected == ".jpg" || (detected.empty() && isJpegExtension(job->extension));
        job->mipmaps = mipmaps;

        job->decoder = std::make_unique<ImageDecoder>(memory, filename);
        if (!job->decoder->isDecoder())
        {
            texture.error = "unsupported format: " + job->extension;
            return texture;
        }

        ImageHeader& header = job->header;
        header = job->decoder->header();
        if (!header || header.width <= 0 || header.height <= 0)
        {
            texture.error = header.info.empty() ? std::string("header parse failed") : header.info;
            return texture;
        }

        const ConstMemory icc = job->decoder->icc();
        ColorPlan& plan = job->plan;
        // The UltraHDR profile belongs to the SDR base. Its decoded pixels
        // already contain the gain map in the signalled linear primaries.
        const bool avif = detected == ".avif" || (detected.empty() && job->extension == ".avif");
        const bool gain_map = (job->jpeg || avif) && header.format.isFloat();
        plan = classifyColor(header, icc.size > 0 && !gain_map);

        TextureReport& report = job->report;
        TextureInfo& info = job->info;

        info.source_width = u32(header.width);
        info.source_height = u32(header.height);
        // An 8-bit sRGB JPEG is fitted with a 4x4 / 2x2 / DC iDCT, on the
        // compute path when that is available and on the CPU path otherwise.
        // Other files keep the CPU scaler.
        const bool jpeg_fit = job->jpeg
            && !header.format.isFloat()
            && plan.format == VK_FORMAT_R8G8B8A8_SRGB
            && !plan.convert;
        job->reduce = 1;
        if (jpeg_fit)
        {
            const u32 factor = jpegReduction(info.source_width, info.source_height, m_max_dimension);
            if (factor == 0)
            {
                computeDownscaleDimensions(info.source_width, info.source_height, m_max_dimension, info.width, info.height);
                job->downscale = true;
                job->reduce = 0;
            }
            else
            {
                job->reduce = int(factor);
                info.width = (info.source_width + factor - 1u) / factor;
                info.height = (info.source_height + factor - 1u) / factor;
                job->downscale = factor > 1u;
            }
        }
        else
        {
            computeDownscaleDimensions(info.source_width, info.source_height, m_max_dimension, info.width, info.height);
            job->downscale = info.width != info.source_width || info.height != info.source_height;
        }

        info.format = plan.format;
        // 8-bit sRGB is stored as codes in a UNORM image, with an sRGB view on
        // top. JPEG compute already did this (the storage image cannot be sRGB).
        // The CPU path used to create the image as sRGB, so the only sample was
        // linear light and an sRGB block format encoded that light a second time.
        info.image_format = plan.format == VK_FORMAT_R8G8B8A8_SRGB
            ? VK_FORMAT_R8G8B8A8_UNORM
            : plan.format;
        if (mipmaps != TextureMipmapMode::None)
        {
            if (!m_graphics)
            {
                texture.error = "mipmaps need a graphics queue";
                return texture;
            }
            if (mipmaps == TextureMipmapMode::Clamp && !textureFormatCanBlit(m_physical_device, info.image_format))
            {
                texture.error = "image format cannot be blitted for mipmaps";
                return texture;
            }
            if (mipmaps == TextureMipmapMode::Tile && !textureFormatCanDraw(m_physical_device, info.image_format))
            {
                texture.error = "image format cannot be drawn for tiled mipmaps";
                return texture;
            }
            info.levels = textureLevelCount(info.width, info.height);
        }
        info.linear = plan.convert || plan.format != VK_FORMAT_R8G8B8A8_SRGB;
        info.needs_tonemap = isHdrContent(header, plan);
        info.color = header.color;

        std::string ext = job->extension.size() > 1 ? job->extension.substr(1) : job->extension;
        for (char& c : ext)
            c = char(std::toupper(u8(c)));
        report.source_format = ext + " " + formatName(header.format);
        report.downscaled = job->downscale;
        report.icc_present = icc.size > 0;
        if (report.icc_present)
        {
            report.icc_description = iccDescription(icc);
            report.icc_handling = gain_map ? "SDR base profile, gain map already applied" : "unavailable";
        }
        report.color_transform = plan.convert;
        report.color_source = colorSourceName(header.color);
        // Source metadata is independent of the output format. Linear LDR
        // textures and signed channel data can also use float working images.
        if (header.compression && (header.compression & 0xff) != TextureCompression::PACKED)
            report.block_compression = header.compression;
        report.hdr = header.color.transfer == TransferFunction::PQ ||
            header.color.transfer == TransferFunction::HLG ||
            (header.supercompression & image::SUPERCOMPRESS_BASISU_UASTC_HDR) ||
            (report.block_compression ? (report.block_compression & TextureCompression::FLOAT) != 0
                                      : header.format.isFloat());

        report.ultrahdr = gain_map;

        if (job->jpeg)
        {
            const u64 pixels = u64(header.width) * u64(header.height);
            if (!m_config.compute)
                job->compute_reason = "compute disabled";
            else if (!m_storage_supported)
                job->compute_reason = "device lacks RGBA8 storage images";
            else if (report.ultrahdr)
                job->compute_reason = "UltraHDR gain map";
            else if (plan.format != VK_FORMAT_R8G8B8A8_SRGB || plan.convert)
                job->compute_reason = "colour plan needs CPU (" + report.color_source + ")";
            else if (job->reduce == 0)
                job->compute_reason = "exceeds maxImageDimension2D";
            else if (pixels < m_config.compute_min_pixels)
                job->compute_reason = fmt::format("below {:.2f} MP", double(m_config.compute_min_pixels) / 1e6);

            info.storage = job->compute_reason.empty();
        }

        if (report.icc_present && m_icc && info.format == VK_FORMAT_R8G8B8A8_SRGB)
            info.storage = true;
        if (!job->jpeg)
            planBlocks(*job);
        report.header_ms = elapsedMs(t0);

        // Estimate only — the VkImage is allocated in ensureImage() at record/submit
        // time. Allocating here pinned ~1 GB per job for every prepare/CPU-wait entry
        // and blew past any client memory budget on 16k folders.
        const size_t bpp = info.format == VK_FORMAT_R16G16B16A16_SFLOAT ? 8u
            : info.format == VK_FORMAT_R32G32B32A32_SFLOAT ? 16u : 4u;
        report.image_bytes = job->blocks.bytes && job->blocks.native()
            ? job->blocks.bytes : size_t(info.width) * size_t(info.height) * bpp;

        {
            std::lock_guard lock(m_mutex);
            job->handle = ++m_next_handle;
            m_jobs[job->handle] = job;
            texture.info = info;

            if (job->jpeg)
            {
                job->queued_us = Time::us();
                m_prepare.push_back(job);
                m_worker_cv.notify_one();
            }
            else
            {
                startCpuLocked(job);
            }
        }

        // image stays empty until Ready/Failed; clients must use the callback.
        texture.handle = job->handle;
        return texture;
    }

    // Prefer a sampleable block format before considering compute expansion.
    void planBlocks(Job& job)
    {
        const auto& header = job.header;
        if (job.downscale || header.block_transform || job.report.icc_present ||
            (header.color.primaries != ColorPrimaries::BT709 && header.color.primaries != ColorPrimaries::Unspecified) ||
            (header.color.transfer != TransferFunction::Linear && header.color.transfer != TransferFunction::sRGB &&
             header.color.transfer != TransferFunction::Unspecified) || header.color.gamma != 0)
            return;

        auto& info = job.info;
        constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        VkImageFormatProperties props;
        auto canUpload = [&](VkFormat format)
        {
            return job.mipmaps == TextureMipmapMode::None &&
                vkGetPhysicalDeviceImageFormatProperties(m_physical_device, format, VK_IMAGE_TYPE_2D,
                    VK_IMAGE_TILING_OPTIMAL, usage, 0, &props) == VK_SUCCESS &&
                props.maxExtent.width >= info.width && props.maxExtent.height >= info.height;
        };

        u32 compression = header.compression;
        VkFormat source = VK_FORMAT_UNDEFINED;
        bool native = false;
        const u32 targets = header.supercompression;
        const bool basis = targets & (image::SUPERCOMPRESS_BASISU_ETC1S |
            image::SUPERCOMPRESS_BASISU_UASTC | image::SUPERCOMPRESS_BASISU_UASTC_HDR);
        if (basis)
        {
            for (const auto& candidate : basisTargets)
            {
                if (!(targets & candidate.flag))
                    continue;
                const VkFormat format = header.linear ? candidate.linear : candidate.srgb;
                if (format == VK_FORMAT_UNDEFINED)
                    continue;
                native = (m_config.native_basis_targets & candidate.flag) && canUpload(format);
                // Remember the first target for compute if none can be sampled.
                if (native || source == VK_FORMAT_UNDEFINED)
                {
                    compression = candidate.compression;
                    source = format;
                }
                if (native)
                    break;
            }
        }
        else if (compression)
        {
            source = compression == TextureCompression::ETC1_RGB
                ? VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK : VkFormat(TextureCompression(compression).vulkan);
        }
        const bool astc_hdr = source >= VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK && source <= VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK;
        if (!astc_hdr && (source < VK_FORMAT_BC1_RGB_UNORM_BLOCK || source > VK_FORMAT_ASTC_12x12_SRGB_BLOCK))
            return;

        if (!basis)
            native = canUpload(source);
        TextureCompression tc(compression);
        const size_t bytes = size_t(tc.getBlocksX(header.width)) * tc.getBlocksY(header.height) * tc.bytes;
        const bool srgb = basis ? !header.linear : !tc.isLinear();
        const bool hdr = astc_hdr || source == VK_FORMAT_BC6H_UFLOAT_BLOCK || source == VK_FORMAT_BC6H_SFLOAT_BLOCK;
        // Keep the CPU colour plan if the block view would apply the wrong transfer.
        if (header.compression && !hdr && header.color.transfer != TransferFunction::Unspecified &&
            srgb != (header.color.transfer == TransferFunction::sRGB))
            return;

        VkFormat output = source;
        if (!native)
        {
            if (!m_blocks || bytes > m_max_storage_range)
                return;
            const bool fp = hdr || (source >= VK_FORMAT_BC4_UNORM_BLOCK && source <= VK_FORMAT_BC5_SNORM_BLOCK)
                || (source >= VK_FORMAT_EAC_R11_UNORM_BLOCK && source <= VK_FORMAT_EAC_R11G11_SNORM_BLOCK);
            output = fp ? VK_FORMAT_R16G16B16A16_SFLOAT :
                srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
            const VkFormat storage = fp ? output : VK_FORMAT_R8G8B8A8_UNORM;
            if (vkGetPhysicalDeviceImageFormatProperties(m_physical_device, storage, VK_IMAGE_TYPE_2D,
                    VK_IMAGE_TILING_OPTIMAL, usage | VK_IMAGE_USAGE_STORAGE_BIT, 0, &props) != VK_SUCCESS ||
                (job.mipmaps == TextureMipmapMode::Clamp && !textureFormatCanBlit(m_physical_device, storage)) ||
                (job.mipmaps == TextureMipmapMode::Tile && !textureFormatCanDraw(m_physical_device, storage)))
                return;
        }

        job.cpu_info = info;
        job.blocks = { compression, source, output, bytes };
        info.format = output;
        info.image_format = output == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM : output;
        info.storage = !job.blocks.native();
        info.linear = !srgb;
        info.needs_tonemap = hdr;
        job.report.color_transform = false;
    }

    void fallbackBlocks(Job& job)
    {
        job.info = job.cpu_info;
        job.blocks = {};
        job.pipeline = VK_NULL_HANDLE;
        job.report.color_transform = job.plan.convert;
        job.report.fallback_reason = job.error.empty() ? "block upload unavailable" : job.error;
        job.error.clear();
    }

    enum class StageResult { Ready, Fallback, Failed };

    StageResult stageBlocks(Job& job)
    {
        auto& report = job.report;
        const auto& blocks = job.blocks;
        if (!blocks.native())
        {
            const u64 start = Time::us();
            job.pipeline = m_blocks->prepare(blocks, job.error);
            report.compile_ms = elapsedMs(start);
            if (!job.pipeline)
                return StageResult::Fallback;
        }
        image::ImageDecodeOptions options;
        options.compression = blocks.compression;
        const u64 start = Time::us();
        ConstMemory data = job.decoder->memory(0, 0, 0, options);
        report.prepare_ms = elapsedMs(start);
        if (!data.address)
            return StageResult::Fallback;
        if (data.size < blocks.bytes)
        {
            job.error = "missing or truncated compressed texture level";
            return StageResult::Failed;
        }

        const u64 t = Time::us();
        auto usage = blocks.native() ? VK_BUFFER_USAGE_TRANSFER_SRC_BIT : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        job.staging = m_allocator.createBuffer(blocks.bytes, usage, MemoryUsage::Upload, true);
        if (!job.staging || !job.staging.mapped)
        {
            m_allocator.destroyBuffer(job.staging);
            job.staging = {};
            return StageResult::Fallback;
        }
        std::memcpy(job.staging.mapped, data.address, blocks.bytes);
        m_allocator.flush(job.staging.allocation, 0, blocks.bytes);
        report.staging_ms = elapsedMs(t);
        report.staging_bytes = blocks.bytes;
        report.peak_host_bytes = blocks.bytes;
        job.path = Path::Blocks;
        report.path = blocks.native() ? TextureDecodePath::Upload : TextureDecodePath::Compute;
        report.decoder = blocks.native() ? "block-upload" : "block-compute";
        return StageResult::Ready;
    }

    // Create the output VkImage on first use (GPU record or CPU upload record).
    // Cancelled jobs that never reach recordJob never allocate.
    bool ensureImage(Job& job)
    {
        if (job.image)
            return true;

        const u64 t0 = Time::us();
        VkFormat view_formats[2] = { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB };
        VkImageFormatListCreateInfo format_list =
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
            .viewFormatCount = 2,
            .pViewFormats = view_formats,
        };

        VkImageCreateInfo image_info =
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = job.info.image_format,
            .extent = { job.info.width, job.info.height, 1 },
            .mipLevels = job.info.levels,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                | (job.mipmaps == TextureMipmapMode::Tile ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VkImageUsageFlags(0)),
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        };

        // Same image for both decoders: UNORM codes, mutable sRGB view. Compute
        // also needs storage usage, which an sRGB format cannot carry.
        if (job.info.format == VK_FORMAT_R8G8B8A8_SRGB)
        {
            image_info.pNext = &format_list;
            image_info.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
            if (job.info.storage)
                image_info.flags |= VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
        }

        if (job.info.storage)
            image_info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;

        if (m_spare && job.path == Path::JpegCompute && job.info.levels == 1 &&
            job.info.width == m_spare_width && job.info.height == m_spare_height)
        {
            job.image = m_spare;
            job.report.image_reused = true;
            m_spare = {};
        }
        else
        {
            // Evict before allocating a differently sized frame.
            if (m_spare)
            {
                m_allocator.destroyImage(m_spare);
                m_spare = {};
            }
            job.image = m_allocator.createImage(image_info, MemoryUsage::GpuOnly);
        }
        if (!job.image)
        {
            job.error = fmt::format("image allocation failed ({} x {})", job.info.width, job.info.height);
            return false;
        }

        VkMemoryRequirements requirements = {};
        vkGetImageMemoryRequirements(m_device, job.image.image, &requirements);
        job.report.image_bytes = size_t(requirements.size);
        job.report.image_ms += elapsedMs(t0);
        return true;
    }

    void cancel(Handle handle)
    {
        std::lock_guard lock(m_mutex);
        auto it = m_jobs.find(handle);
        if (it != m_jobs.end())
        {
            cancelLocked(*it->second);
        }
    }

    size_t pending() const
    {
        std::lock_guard lock(m_mutex);
        return m_jobs.size();
    }

    // -----------------------------------------------------------------------
    // worker: JPEG classification and compute preparation
    // -----------------------------------------------------------------------

    void workerMain()
    {
        for (;;)
        {
            JobPtr job;
            {
                std::unique_lock lock(m_mutex);
                m_worker_cv.wait(lock, [this] { return m_stop || !m_prepare.empty(); });
                if (m_prepare.empty())
                    return;
                job = std::move(m_prepare.front());
                m_prepare.pop_front();
            }

            if (job->cancelled)
            {
                finish(job, TextureStatus::Cancelled);
                continue;
            }

            job->report.worker_wait_ms = elapsedMs(job->queued_us);
            prepareJpeg(*job);
            job->prepared_us = Time::us();

            if (job->path == Path::JpegCompute)
            {
                {
                    std::lock_guard lock(m_mutex);
                    m_ready.push_back(job);
                }
                notifyOwner();
            }
            else
            {
                std::lock_guard lock(m_mutex);
                startCpuLocked(job);
            }
        }
    }

    // Called on a worker, before committing to GPU-only JPEG pixels or
    // discarding CPU pixels. A failed binding must leave the CPU route open.
    void prepareIcc(Job& job)
    {
        job.icc_mode = IccMode::Cpu;
        if (!m_icc || job.info.format != VK_FORMAT_R8G8B8A8_SRGB ||
            job.header.premultiplied || job.header.format.isPreMultiplied())
            return;
        try
        {
            job.icc_mode = m_icc->prepare(job.icc, job.decoder->icc());
            if (job.icc_mode == IccMode::Unavailable)
                job.report.icc_handling = "skipped, invalid profile or ICC support disabled";
            if (job.icc_mode == IccMode::Compute)
            {
                job.info.storage = true;
                return;
            }
        }
        catch (const std::exception&)
        {
            // Profile or shader setup failed. The CPU still has the source.
        }
        m_icc->release(job.icc);
    }

    bool applyCpuIcc(Job& job, const Surface& surface)
    {
        const u64 start = Time::us();
        bool applied = false;
        try
        {
            applied = image::transformToSRGB(surface, job.decoder->icc(),
                job.header.premultiplied || job.header.format.isPreMultiplied());
        }
        catch (const std::exception&)
        {
            // Color management is optional. Preserve the decoded image.
        }
        job.report.convert_ms += elapsedMs(start);
        job.report.icc_applied = applied;
        job.report.icc_compute = false;
        job.report.icc_handling = applied ? "CPU to sRGB" : "skipped, no usable ICC transform";
        return applied;
    }

    void prepareJpeg(Job& job)
    {
        const u64 t0 = Time::us();

        image::jpeg::JpegDecoder decoder(job.memory);
        const image::jpeg::JpegInfo& jinfo = decoder.info();

        TextureReport& report = job.report;
        if (jinfo.valid)
        {
            report.source_format = "JPEG " + jinfo.encoding;
            if (!jinfo.chroma.empty())
                report.source_format += " " + jinfo.chroma;
            if (jinfo.restart_intervals)
                report.source_format += " DRI";
            if (jinfo.mango1)
                report.source_format += " Mango1";
        }

        const char* reason = detail::JpegCompute::classify(jinfo);
        report.prepare_parse_ms = elapsedMs(t0);
        if (reason)
        {
            report.fallback_reason = reason;
        }
        else if (!job.compute_reason.empty())
        {
            report.fallback_reason = job.compute_reason;
        }
        else
        {
            if (report.icc_present)
            {
                prepareIcc(job);
                if (job.icc_mode == IccMode::Cpu)
                {
                    report.fallback_reason = "ICC needs CPU pixels";
                    report.prepare_ms = elapsedMs(t0);
                    return;
                }
            }
            auto compute = std::make_unique<detail::JpegComputeJob>();
            std::string error;
            // Huge frames must not fall back to CPU while shaders compile: that
            // allocates a full host bitmap on top of the eventual VkImage (~2 GB
            // for 16k²) and is what pages extreme/ folders to death.
            const u64 pixels = u64(job.info.source_width) * u64(job.info.source_height);
            const bool wait = m_config.wait_for_pipelines || pixels >= 8ull * 1000ull * 1000ull;
            const bool prepared = m_compute->prepare(decoder, *compute, wait, std::max(job.reduce, 1), error);
            if (job.reduce > 1)
                report.source_format += fmt::format(" 1/{}", job.reduce);
            report.prepare_extract_ms = compute->extract_ms;
            report.prepare_unstuff_ms = compute->unstuff_ms;
            report.prepare_tables_ms = compute->tables_ms;
            report.prepare_pipelines_ms = compute->pipelines_ms;
            report.prepare_alloc_ms = compute->alloc_ms;
            report.prepare_upload_ms = compute->upload_ms;
            report.staging_reserved_bytes = size_t(m_staging->stats().reserved_bytes);
            if (prepared)
            {
                job.compute = std::move(compute);
                job.path = Path::JpegCompute;
                report.compile_ms = job.compute->compile_ms;
                report.staging_bytes = job.compute->staging_bytes;
                report.peak_host_bytes = job.compute->staging_bytes;
            }
            else
            {
                report.fallback_reason = error;
            }
        }

        report.prepare_ms = elapsedMs(t0);
    }

    // -----------------------------------------------------------------------
    // CPU decode
    // -----------------------------------------------------------------------

    void startCpuLocked(const JobPtr& job)
    {
        if (m_cpu_running < m_config.max_concurrent_cpu)
        {
            ++m_cpu_running;
            launchCpuLocked(job);
        }
        else
        {
            m_cpu_waiting.push_back(job);
        }
    }

    void launchCpuLocked(const JobPtr& job)
    {
        // The task holds a raw pointer: the future lives in the job, and a task
        // dropping the last reference would destroy its own future.
        Job* raw = job.get();
        raw->future = std::async(std::launch::async, [this, raw]
        {
            runCpu(*raw);

            std::lock_guard lock(m_mutex);
            --m_cpu_running;
            if (!m_cpu_waiting.empty())
            {
                JobPtr next = std::move(m_cpu_waiting.front());
                m_cpu_waiting.pop_front();
                ++m_cpu_running;
                launchCpuLocked(next);
            }
        });
    }

    // Every exit hands self over with std::move so this task never holds the
    // last reference to its own job.
    void runCpu(Job& job)
    {
        JobPtr self;
        {
            std::lock_guard lock(m_mutex);
            self = m_jobs.at(job.handle);
        }

        if (job.cancelled)
        {
            finish(std::move(self), TextureStatus::Cancelled);
            return;
        }

        job.path = Path::Cpu;
        TextureReport& report = job.report;
        if (job.blocks.bytes)
        {
            StageResult result = StageResult::Fallback;
            try
            {
                result = stageBlocks(job);
            }
            catch (const std::exception& e)
            {
                job.error = e.what();
            }
            if (result == StageResult::Failed)
            {
                finish(std::move(self), TextureStatus::Failed);
                return;
            }
            if (result == StageResult::Ready)
            {
                readyForUpload(std::move(self));
                return;
            }
            fallbackBlocks(job);
        }
        report.path = TextureDecodePath::Cpu;
        report.decoder = "cpu";

        const ImageHeader& header = job.header;
        const ColorPlan& plan = job.plan;
        size_t live = 0;
        size_t peak = 0;
        auto track = [&] (ptrdiff_t delta)
        {
            live = size_t(ptrdiff_t(live) + delta);
            peak = std::max(peak, live);
        };

        u64 t = Time::us();
        std::unique_ptr<Bitmap> bitmap;
        image::ImageDecodeStatus status;
        image::ImageDecodeOptions options;
        const bool jpeg_idct = job.jpeg && (job.reduce == 2 || job.reduce == 4 || job.reduce == 8);
        if (jpeg_idct)
        {
            options.jpeg_idct_scale = job.reduce;
            if (report.source_format.find(" 1/") == std::string::npos)
                report.source_format += fmt::format(" 1/{}", job.reduce);
        }
        try
        {
            const int bw = jpeg_idct ? int(job.info.width) : int(header.width);
            const int bh = jpeg_idct ? int(job.info.height) : int(header.height);
            bitmap = std::make_unique<Bitmap>(bw, bh, plan.bitmap_format);
            track(ptrdiff_t(surfaceBytes(*bitmap)));
            status = job.decoder->decode(*bitmap, options);
        }
        catch (const std::exception& e)
        {
            status.setError(e.what());
        }
        report.decode_ms = elapsedMs(t);

        if (job.cancelled)
        {
            finish(std::move(self), TextureStatus::Cancelled);
            return;
        }

        if (!status)
        {
            job.error = status.info.empty() ? std::string("decode failed") : status.info;
            finish(std::move(self), TextureStatus::Failed);
            return;
        }

        std::unique_ptr<Bitmap> current = std::move(bitmap);

        // Downscale before linearize: the bake then runs on the small image.
        // A JPEG iDCT scale already wrote the fitted size. Other formats still scale here.
        if (job.downscale && !jpeg_idct)
        {
            t = Time::us();
            auto scaled = std::make_unique<Bitmap>(int(job.info.width), int(job.info.height), current->format);
            track(ptrdiff_t(surfaceBytes(*scaled)));
            downscaleSurface(*scaled, *current);
            track(-ptrdiff_t(surfaceBytes(*current)));
            current = std::move(scaled);
            report.downscale_ms = elapsedMs(t);
        }

        bool srgb = false;
        if (report.icc_present && !report.ultrahdr)
        {
            // Some decoders consume a source-space profile (e.g. CMYK JPEG).
            if (!job.decoder->icc().size)
            {
                report.icc_handling = "handled by file decoder";
                if (m_icc)
                    m_icc->release(job.icc);
            }
            else
            {
                if (job.icc_mode == IccMode::Pending)
                    prepareIcc(job);
                if (job.icc_mode == IccMode::Cpu)
                    srgb = applyCpuIcc(job, *current);
            }
            if (!job.icc.set && !job.image)
                job.info.storage = false;
        }

        if (plan.convert || (srgb && current->format.isFloat()))
        {
            t = Time::us();
            auto linear = std::make_unique<Bitmap>(current->width, current->height, formatF16());
            track(ptrdiff_t(surfaceBytes(*linear)));
            ColorInfo color = header.color;
            if (srgb)
            {
                color = {};
                color.primaries = ColorPrimaries::BT709;
                color.transfer = TransferFunction::sRGB;
            }
            image::linearize(*linear, *current, color);
            report.color_transform = true;
            track(-ptrdiff_t(surfaceBytes(*current)));
            current = std::move(linear);
            report.convert_ms += elapsedMs(t);
        }

        if (job.cancelled)
        {
            finish(std::move(self), TextureStatus::Cancelled);
            return;
        }

        t = Time::us();
        const size_t bpp = size_t(current->format.bytes());
        const size_t row = size_t(current->width) * bpp;
        const size_t bytes = row * size_t(current->height);
        job.staging = m_allocator.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, MemoryUsage::Upload, true);
        if (!job.staging || !job.staging.mapped)
        {
            if (job.staging)
                m_allocator.destroyBuffer(job.staging);
            job.staging = {};
            job.error = fmt::format("staging allocation failed ({} bytes)", bytes);
            finish(std::move(self), TextureStatus::Failed);
            return;
        }
        track(ptrdiff_t(bytes));

        u8* dst = static_cast<u8*>(job.staging.mapped);
        if (current->stride == row)
        {
            std::memcpy(dst, current->image, bytes);
        }
        else
        {
            for (int y = 0; y < current->height; ++y)
                std::memcpy(dst + size_t(y) * row, current->address(0, y), row);
        }
        m_allocator.flush(job.staging.allocation, 0, bytes);
        job.staging_bytes_per_pixel = u32(bpp);
        current.reset();

        report.staging_ms = elapsedMs(t);
        report.staging_bytes = bytes;
        report.peak_host_bytes = peak;
        readyForUpload(std::move(self));
    }

    void readyForUpload(JobPtr self)
    {
        {
            std::lock_guard lock(m_mutex);
            m_ready.push_back(std::move(self));
        }
        notifyOwner();
    }

    // Terminal state without GPU work: goes straight to the callback queue.
    void finish(JobPtr job, TextureStatus status)
    {
        job->status = status;
        {
            std::lock_guard lock(m_mutex);
            m_finished.push_back(std::move(job));
        }
        notifyOwner();
    }

    // -----------------------------------------------------------------------
    // waiter: blocks on the oldest fence
    // -----------------------------------------------------------------------

    void waiterMain()
    {
        for (;;)
        {
            JobPtr job;
            {
                std::unique_lock lock(m_mutex);
                m_waiter_cv.wait(lock, [this] { return m_stop || !m_inflight.empty(); });
                if (m_inflight.empty())
                    return;
                job = m_inflight.front();
            }

            VkResult result = vkWaitForFences(m_device, 1, &job->fence, VK_TRUE, 1000ull * 1000ull * 1000ull);
            if (result == VK_TIMEOUT)
                continue;

            if (result != VK_SUCCESS)
            {
                job->error = fmt::format("vkWaitForFences: {}", getString(result));
                job->status = TextureStatus::Failed;
            }
            else
            {
                job->status = job->cancelled ? TextureStatus::Cancelled : TextureStatus::Ready;
            }
            // VkImage usable — same moment as gpujpeg READY. Not the callback,
            // not a swapchain present.
            job->report.ready_ms = job->submit_us
                ? double(Time::us() - job->submit_us) / 1000.0
                : elapsedMs(job->start_us);

            {
                std::lock_guard lock(m_mutex);
                m_inflight.pop_front();
                m_finished.push_back(job);
            }
            notifyOwner();
        }
    }

    // -----------------------------------------------------------------------
    // owner thread
    // -----------------------------------------------------------------------

    VkCommandBuffer acquireCommandBuffer()
    {
        if (!m_free_cmds.empty())
        {
            VkCommandBuffer cmd = m_free_cmds.back();
            m_free_cmds.pop_back();
            vkResetCommandBuffer(cmd, 0);
            return cmd;
        }

        VkCommandBufferAllocateInfo info =
        {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = m_command_pool,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(m_device, &info, &cmd);
        return cmd;
    }

    VkFence acquireFence()
    {
        if (!m_free_fences.empty())
        {
            VkFence fence = m_free_fences.back();
            m_free_fences.pop_back();
            vkResetFences(m_device, 1, &fence);
            return fence;
        }

        VkFenceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        VkFence fence = VK_NULL_HANDLE;
        vkCreateFence(m_device, &info, nullptr, &fence);
        return fence;
    }

    void recordUpload(VkCommandBuffer cmd, Job& job)
    {
        VkImageMemoryBarrier to_dst =
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = 0,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = job.image.image,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &to_dst);

        VkBufferImageCopy region =
        {
            .bufferOffset = 0,
            .bufferRowLength = 0,
            .bufferImageHeight = 0,
            .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .imageOffset = { 0, 0, 0 },
            .imageExtent = { job.info.width, job.info.height, 1 },
        };
        vkCmdCopyBufferToImage(cmd, job.staging.buffer, job.image.image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

        VkImageMemoryBarrier to_read =
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = job.image.image,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            0, 0, nullptr, 0, nullptr, 1, &to_read);
    }

    // Record a primary command buffer; queue submit is batched in process().
    bool recordJob(Job& job)
    {
        // A CPU upload may still lose storage support late (allocation or
        // view creation). Its mapped staging buffer is the last CPU copy.
        auto fallback = [&]
        {
            m_icc->release(job.icc);
            const size_t stride = size_t(job.info.width) * 4;
            Surface pixels(int(job.info.width), int(job.info.height), formatU8(), stride, job.staging.mapped);
            if (applyCpuIcc(job, pixels))
                m_allocator.flush(job.staging.allocation, 0, stride * job.info.height);
        };
        if (!ensureImage(job))
        {
            if (job.path != Path::Cpu || !job.icc.set)
                return false;
            fallback();
            job.info.storage = false;
            job.error.clear();
            if (!ensureImage(job))
                return false;
        }

        if (job.path == Path::JpegCompute || job.pipeline || job.icc.set)
        {
            VkImageViewUsageCreateInfo usage =
            {
                .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,
                .usage = VK_IMAGE_USAGE_STORAGE_BIT,
            };
            VkImageViewCreateInfo view_info =
            {
                .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                .pNext = &usage,
                .image = job.image.image,
                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                .format = job.info.image_format,
                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
            };
            if (vkCreateImageView(m_device, &view_info, nullptr, &job.storage_view) != VK_SUCCESS)
            {
                job.storage_view = VK_NULL_HANDLE;
                if (job.path != Path::Cpu || !job.icc.set)
                {
                    job.error = "storage view creation failed";
                    return false;
                }
                fallback();
            }
        }

        job.cmd = acquireCommandBuffer();
        if (!job.cmd)
        {
            job.error = "command buffer allocation failed";
            return false;
        }

        VkCommandBufferBeginInfo begin =
        {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        vkBeginCommandBuffer(job.cmd, &begin);

        if (job.path == Path::JpegCompute)
        {
            if (!m_compute->record(job.cmd, *job.compute, job.image.image, job.storage_view, job.error))
            {
                vkEndCommandBuffer(job.cmd);
                return false;
            }
        }
        else if (job.pipeline)
        {
            if (!m_blocks->record(job.cmd, job.pipeline, job.blocks, job.staging.buffer,
                    job.image.image, job.storage_view, job.info.width, job.info.height, job.pool))
            {
                vkEndCommandBuffer(job.cmd);
                return false;
            }
        }
        else
        {
            recordUpload(job.cmd, job);
        }

        if (job.icc.set)
        {
            m_icc->record(job.cmd, job.icc, job.image.image, job.storage_view, job.info.width, job.info.height);
            job.report.icc_handling = "compute to sRGB";
            job.report.icc_applied = true;
            job.report.icc_compute = true;
        }

        if (job.info.levels > 1 && !generateTextureMipChain(m_device, job.cmd, job.image.image, job.info.image_format,
                job.info.width, job.info.height, job.info.levels, job.mipmaps, job.mip_keep))
        {
            job.error = "mipmap generation failed";
            vkEndCommandBuffer(job.cmd);
            return false;
        }

        vkEndCommandBuffer(job.cmd);
        return true;
    }

    void retire(Job& job)
    {
        if (job.path == Path::JpegCompute && job.compute)
        {
            if (job.submitted)
                job.report.gpu_ms = m_compute->gpuMilliseconds(*job.compute);
            m_compute->release(*job.compute);
            job.compute.reset();
        }

        if (job.storage_view)
        {
            vkDestroyImageView(m_device, job.storage_view, nullptr);
            job.storage_view = VK_NULL_HANDLE;
        }

        if (job.staging)
        {
            m_allocator.destroyBuffer(job.staging);
            job.staging = {};
        }

        // An unsubmitted fence or command buffer goes back as-is; both are reset on reuse.
        if (job.cmd)
        {
            // Drop recorded references before the tile pipeline goes away.
            vkResetCommandBuffer(job.cmd, 0);
            m_free_cmds.push_back(job.cmd);
            job.cmd = VK_NULL_HANDLE;
        }
        job.mip_keep = {};
        if (m_icc)
            m_icc->release(job.icc);
        if (job.pool)
        {
            vkDestroyDescriptorPool(m_device, job.pool, nullptr);
            job.pool = VK_NULL_HANDLE;
        }

        if (job.fence)
        {
            // Shared batch fence: only the owner returns it after every waiter
            // in the batch has observed the signal.
            if (job.fence_owner)
                m_free_fences.push_back(job.fence);
            job.fence = VK_NULL_HANDLE;
            job.fence_owner = false;
        }
    }

    void fire(const JobPtr& job)
    {
        if (job->path == Path::JpegCompute)
        {
            job->report.path = TextureDecodePath::Compute;
            job->report.decoder = "jpeg-compute";
        }

        if (job->report.ready_ms == 0.0)
            job->report.ready_ms = job->submit_us
                ? double(Time::us() - job->submit_us) / 1000.0
                : elapsedMs(job->start_us);
        job->report.visible_ms = elapsedMs(job->start_us);

        if (job->blocks.bytes && job->status == TextureStatus::Ready)
        {
            job->report.block_compression = job->blocks.compression;
            job->report.block_format = job->blocks.source;
        }

        TextureResult result;
        result.handle = job->handle;
        result.status = job->status;
        result.image = job->image;
        result.info = job->info;
        result.report = job->report;
        result.error = job->error;

        {
            // cancel() reaches the decoder under the same lock.
            std::lock_guard lock(m_mutex);
            job->decoder.reset();
            m_jobs.erase(job->handle);
        }

        if (job->callback)
            job->callback(result);
    }

    void process()
    {
        std::deque<JobPtr> finished;
        std::deque<JobPtr> ready;
        {
            std::lock_guard lock(m_mutex);
            finished.swap(m_finished);
            ready.swap(m_ready);
        }

        // Retire first: it frees compute slots for the submits below.
        for (JobPtr& job : finished)
        {
            retire(*job);
            fire(job);
        }

        std::deque<JobPtr> blocked;
        // Cap each vkQueueSubmit so one process() tick cannot dump hundreds of
        // CBs onto the queue (inflight slots already bound concurrency).
        const size_t batch_limit = size_t(std::max(m_config.max_inflight_compute, 1));
        std::vector<JobPtr> batch;
        std::vector<VkCommandBuffer> batch_cmds;
        batch.reserve(std::min(ready.size(), batch_limit));
        batch_cmds.reserve(batch.capacity());

        auto flushBatch = [&] ()
        {
            if (batch.empty())
                return;

            VkFence fence = acquireFence();
            if (!fence)
            {
                for (JobPtr& job : batch)
                {
                    job->error = "fence allocation failed";
                    job->status = TextureStatus::Failed;
                    retire(*job);
                    fire(job);
                }
                batch.clear();
                batch_cmds.clear();
                return;
            }

            VkSubmitInfo submit_info =
            {
                .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                .commandBufferCount = u32(batch_cmds.size()),
                .pCommandBuffers = batch_cmds.data(),
            };
            const u64 submit_start = Time::us();
            VkResult result = m_submitter.submit(submit_info, fence);
            const u64 submit_us = Time::us();
            if (result != VK_SUCCESS)
            {
                m_free_fences.push_back(fence);
                for (JobPtr& job : batch)
                {
                    job->error = fmt::format("vkQueueSubmit: {}", getString(result));
                    job->status = TextureStatus::Failed;
                    retire(*job);
                    fire(job);
                }
            }
            else
            {
                for (size_t i = 0; i < batch.size(); ++i)
                {
                    Job& job = *batch[i];
                    job.fence = fence;
                    job.fence_owner = (i + 1 == batch.size());
                    job.submitted = true;
                    job.submit_us = submit_us;
                    job.report.queue_submit_ms = double(submit_us - submit_start) / 1000.0;
                    job.report.submit_ms = elapsedMs(job.start_us);
                }
                {
                    std::lock_guard lock(m_mutex);
                    for (JobPtr& job : batch)
                        m_inflight.push_back(job);
                }
                m_waiter_cv.notify_one();
            }
            batch.clear();
            batch_cmds.clear();
        };

        for (JobPtr& job : ready)
        {
            if (job->cancelled)
            {
                job->status = TextureStatus::Cancelled;
                retire(*job);
                fire(job);
                continue;
            }

            if (job->path == Path::JpegCompute && job->compute->slot < 0 && !m_compute->acquire(*job->compute))
            {
                blocked.push_back(job);
                continue;
            }

            const u64 record_start = Time::us();
            if (job->path == Path::JpegCompute)
                job->report.record_wait_ms = double(record_start - job->prepared_us) / 1000.0;
            if (!recordJob(*job))
            {
                if (job->path == Path::Blocks && !job->cancelled)
                {
                    retire(*job);
                    m_allocator.destroyImage(job->image);
                    job->image = {};
                    fallbackBlocks(*job);
                    // The staging task takes m_mutex on exit. Join it before
                    // replacing its future under that lock.
                    job->future.wait();
                    std::lock_guard lock(m_mutex);
                    startCpuLocked(job);
                    continue;
                }
                // Compute can still fail after prepare, for example when the
                // coefficient address is unavailable. The reduced CPU decode
                // writes the same fitted image, so the frame still completes.
                if (job->path == Path::JpegCompute && !job->cancelled)
                {
                    if (job->compute)
                    {
                        m_compute->release(*job->compute);
                        job->compute.reset();
                    }
                    if (job->storage_view)
                    {
                        vkDestroyImageView(m_device, job->storage_view, nullptr);
                        job->storage_view = VK_NULL_HANDLE;
                    }
                    if (job->cmd)
                    {
                        vkResetCommandBuffer(job->cmd, 0);
                        m_free_cmds.push_back(job->cmd);
                        job->cmd = VK_NULL_HANDLE;
                    }
                    if (job->icc.set && !job->image)
                    {
                        m_icc->release(job->icc);
                        job->icc_mode = IccMode::Cpu;
                    }
                    job->report.fallback_reason = job->error.empty()
                        ? "compute record failed" : job->error;
                    job->error.clear();
                    job->path = Path::Cpu;
                    std::lock_guard lock(m_mutex);
                    startCpuLocked(job);
                    continue;
                }

                job->status = TextureStatus::Failed;
                retire(*job);
                fire(job);
                continue;
            }

            auto& report = job->report;
            if (job->compute)
            {
                report.device_alloc_ms = job->compute->device_alloc_ms;
                report.descriptor_ms = job->compute->descriptor_ms;
            }
            report.record_ms = std::max(0.0, elapsedMs(record_start) - report.image_ms
                - report.device_alloc_ms - report.descriptor_ms);
            batch.push_back(job);
            batch_cmds.push_back(job->cmd);
            if (batch.size() >= batch_limit)
                flushBatch();
        }
        flushBatch();

        if (!blocked.empty())
        {
            std::lock_guard lock(m_mutex);
            m_ready.insert(m_ready.begin(), blocked.begin(), blocked.end());
        }
    }

    void wait()
    {
        for (;;)
        {
            u64 signal;
            {
                std::lock_guard lock(m_mutex);
                signal = m_owner_signal;
            }

            process();

            std::unique_lock lock(m_mutex);
            if (m_jobs.empty())
                return;

            m_owner_cv.wait(lock, [&] { return m_owner_signal != signal; });
        }
    }
};

// ---------------------------------------------------------------------------
// TextureDecoder
// ---------------------------------------------------------------------------

TextureDecoder::TextureDecoder(VkPhysicalDevice physicalDevice, VkDevice device,
                               VkQueue queue, u32 queueFamilyIndex, Allocator& allocator,
                               const TextureDecoderConfig& config)
    : m(std::make_unique<Impl>(physicalDevice, device, queue, queueFamilyIndex, allocator, config))
{
}

TextureDecoder::~TextureDecoder()
{
}

TextureDecoder::Texture TextureDecoder::decode(ConstMemory memory, const std::string& filename, Callback callback, TextureMipmapMode mipmaps)
{
    return m->decode(memory, filename, std::move(callback), mipmaps);
}

void TextureDecoder::recycleImage(ImageAllocation image, const TextureInfo& info)
{
    if (!image)
        return;
    if (!info.storage || info.format != VK_FORMAT_R8G8B8A8_SRGB || info.levels != 1 || info.image_format != VK_FORMAT_R8G8B8A8_UNORM)
    {
        m->m_allocator.destroyImage(image);
        return;
    }
    m->m_allocator.destroyImage(m->m_spare);
    m->m_spare = image;
    m->m_spare_width = info.width;
    m->m_spare_height = info.height;
}

void TextureDecoder::cancel(Handle handle)
{
    m->cancel(handle);
}

void TextureDecoder::process()
{
    m->process();
}

void TextureDecoder::wait()
{
    m->wait();
}

size_t TextureDecoder::pending() const
{
    return m->pending();
}

StagingArenaStats TextureDecoder::stagingStats() const
{
    return m->stagingStats();
}

void TextureDecoder::trimStaging()
{
    m->trimStaging();
}

VkImageView createTextureView(VkDevice device, const ImageAllocation& image, const TextureInfo& info)
{
    VkImageViewUsageCreateInfo usage =
    {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT,
    };
    VkImageViewCreateInfo view_info =
    {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .pNext = &usage,
        .image = image.image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = info.format,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, info.levels ? info.levels : 1u, 0, 1 },
    };

    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(device, &view_info, nullptr, &view) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    return view;
}

u32 textureLevelCount(u32 width, u32 height)
{
    u32 levels = 1;
    while (width > 1 || height > 1)
    {
        width = std::max(1u, width >> 1);
        height = std::max(1u, height >> 1);
        ++levels;
    }
    return levels;
}

bool textureFormatCanBlit(VkPhysicalDevice physical, VkFormat format)
{
    VkFormatProperties props = {};
    vkGetPhysicalDeviceFormatProperties(physical, format, &props);
    const VkFormatFeatureFlags need =
        VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    return (props.optimalTilingFeatures & need) == need;
}

bool textureFormatCanDraw(VkPhysicalDevice physical, VkFormat format)
{
    VkFormatProperties props = {};
    vkGetPhysicalDeviceFormatProperties(physical, format, &props);
    const VkFormatFeatureFlags need =
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    return (props.optimalTilingFeatures & need) == need;
}

namespace
{

    const char* kTileVertex = R"(#version 450
        void main()
        {
            vec2 corner = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
            gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
        }
    )";

    // Triangle filter. A blit never reads past the edge, so the taps that fall
    // outside wrap to the other side. Successive levels halve, so the support
    // stays inside a few texels.
    const char* kTileFragment = R"(#version 450
        layout(binding = 0) uniform sampler2D srcTex;
        layout(push_constant) uniform Push
        {
            ivec4 size;
            int tiled;
        } pc;
        layout(location = 0) out vec4 outColor;

        int wrapi(int i, int n)
        {
            return i - n * int(floor(float(i) / float(n)));
        }

        void main()
        {
            ivec2 dst = ivec2(gl_FragCoord.xy);
            int srcW = pc.size.x;
            int srcH = pc.size.y;
            int dstW = pc.size.z;
            int dstH = pc.size.w;
            if (dst.x >= dstW || dst.y >= dstH)
                discard;

            float radiusX = float(srcW) / float(dstW);
            float radiusY = float(srcH) / float(dstH);
            float px = (float(dst.x) + 0.5) * radiusX - 0.5;
            float py = (float(dst.y) + 0.5) * radiusY - 0.5;
            int cx = int(floor(px));
            int cy = int(floor(py));

            // Match a linear blit from a sampled-only source, including
            // formats without hardware linear filtering.
            if (pc.tiled == 0)
            {
                ivec2 a = clamp(ivec2(cx, cy), ivec2(0), pc.size.xy - 1);
                ivec2 b = clamp(ivec2(cx, cy) + 1, ivec2(0), pc.size.xy - 1);
                vec2 t = fract(vec2(px, py));
                outColor = mix(mix(texelFetch(srcTex, a, 0), texelFetch(srcTex, ivec2(b.x, a.y), 0), t.x),
                               mix(texelFetch(srcTex, ivec2(a.x, b.y), 0), texelFetch(srcTex, b, 0), t.x), t.y);
                return;
            }

            vec4 sum = vec4(0.0);
            float weight = 0.0;
            for (int dy = -6; dy <= 6; ++dy)
            {
                int y = cy + dy;
                float wy = radiusY - abs(float(y) - py);
                if (wy <= 0.0)
                    continue;
                int sy = wrapi(y, srcH);
                for (int dx = -6; dx <= 6; ++dx)
                {
                    int x = cx + dx;
                    float wx = radiusX - abs(float(x) - px);
                    if (wx <= 0.0)
                        continue;
                    sum += texelFetch(srcTex, ivec2(wrapi(x, srcW), sy), 0) * (wx * wy);
                    weight += wx * wy;
                }
            }
            outColor = weight > 0.0 ? sum / weight : vec4(0.0);
        }
    )";

    struct TileSpirv
    {
        std::vector<u32> vertex;
        std::vector<u32> fragment;
        std::string error;
    };

    const TileSpirv& tileSpirv()
    {
        static const TileSpirv spirv = []
        {
            TileSpirv compiled;
            Compiler compiler;
            Shader vertex = compiler.compile(kTileVertex, ShaderStage::Vertex);
            Shader fragment = compiler.compile(kTileFragment, ShaderStage::Fragment);
            if (!vertex || !fragment)
            {
                compiled.error = vertex.log + fragment.log;
                return compiled;
            }
            compiled.vertex = std::move(vertex.spirv);
            compiled.fragment = std::move(fragment.spirv);
            return compiled;
        }();
        return spirv;
    }

} // namespace

struct TextureMipChainKeep::State
{
    VkDevice device = VK_NULL_HANDLE;
    VkFormat target = VK_FORMAT_UNDEFINED;
    bool createPipeline(VkFormat format);
    VkSampler sampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkShaderModule vertex = VK_NULL_HANDLE;
    VkShaderModule fragment = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    std::vector<VkImageView> views;

    ~State()
    {
        if (device == VK_NULL_HANDLE)
            return;
        for (VkImageView view : views)
            if (view)
                vkDestroyImageView(device, view, nullptr);
        if (pool)
            vkDestroyDescriptorPool(device, pool, nullptr);
        if (pipeline)
            vkDestroyPipeline(device, pipeline, nullptr);
        if (pipeline_layout)
            vkDestroyPipelineLayout(device, pipeline_layout, nullptr);
        if (set_layout)
            vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
        if (vertex)
            vkDestroyShaderModule(device, vertex, nullptr);
        if (fragment)
            vkDestroyShaderModule(device, fragment, nullptr);
        if (sampler)
            vkDestroySampler(device, sampler, nullptr);
    }
};

TextureMipChainKeep::TextureMipChainKeep() noexcept = default;

TextureMipChainKeep::~TextureMipChainKeep() = default;

TextureMipChainKeep::TextureMipChainKeep(TextureMipChainKeep&& other) noexcept = default;

TextureMipChainKeep& TextureMipChainKeep::operator = (TextureMipChainKeep&& other) noexcept = default;

void TextureMipChainKeep::retireViews()
{
    if (!m)
        return;
    for (auto view : m->views)
        vkDestroyImageView(m->device, view, nullptr);
    m->views.clear();
    if (m->pool)
    {
        vkDestroyDescriptorPool(m->device, m->pool, nullptr);
        m->pool = VK_NULL_HANDLE;
    }
}

VkImageView TextureMipChainKeep::levelView(u32 index) const
{
    return m && index < m->views.size() ? m->views[index] : VK_NULL_HANDLE;
}

bool TextureMipChainKeep::State::createPipeline(VkFormat format)
{
    const TileSpirv& spirv = tileSpirv();
    if (!spirv.error.empty() || spirv.vertex.empty() || spirv.fragment.empty())
    {
        printLine(Print::Error, "tiled mipmap shader: {}", spirv.error);
        return false;
    }

    target = format;
    vertex = Compiler::createShaderModule(device, spirv.vertex);
    fragment = Compiler::createShaderModule(device, spirv.fragment);
    if (!vertex || !fragment)
        return false;

    VkSamplerCreateInfo sampler_info =
    {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_NEAREST,
        .minFilter = VK_FILTER_NEAREST,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    if (vkCreateSampler(device, &sampler_info, nullptr, &sampler) != VK_SUCCESS)
        return false;

    VkDescriptorSetLayoutBinding binding =
    {
        .binding = 0,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = 1,
        .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
    };
    VkDescriptorSetLayoutCreateInfo set_layout_info =
    {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &binding,
    };
    if (vkCreateDescriptorSetLayout(device, &set_layout_info, nullptr, &set_layout) != VK_SUCCESS)
        return false;

    VkPushConstantRange push_range =
    {
        .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
        .offset = 0,
        .size = sizeof(int) * 5,
    };
    VkPipelineLayoutCreateInfo layout_info =
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &set_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push_range,
    };
    if (vkCreatePipelineLayout(device, &layout_info, nullptr, &pipeline_layout) != VK_SUCCESS)
        return false;

    VkPipelineShaderStageCreateInfo stages[2] =
    {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vertex, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fragment, .pName = "main" },
    };
    VkPipelineVertexInputStateCreateInfo vertex_input = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo assembly =
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    VkPipelineViewportStateCreateInfo viewport = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1 };
    VkDynamicState dynamics[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dynamic =
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2,
        .pDynamicStates = dynamics,
    };
    VkPipelineRasterizationStateCreateInfo raster =
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE,
        .lineWidth = 1.0f,
    };
    VkPipelineMultisampleStateCreateInfo multisample =
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    VkPipelineColorBlendAttachmentState blend =
    {
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
    };
    VkPipelineColorBlendStateCreateInfo blending =
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &blend,
    };
    VkPipelineRenderingCreateInfo rendering =
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &format,
    };
    VkGraphicsPipelineCreateInfo pipeline_info =
    {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rendering,
        .stageCount = 2,
        .pStages = stages,
        .pVertexInputState = &vertex_input,
        .pInputAssemblyState = &assembly,
        .pViewportState = &viewport,
        .pRasterizationState = &raster,
        .pMultisampleState = &multisample,
        .pColorBlendState = &blending,
        .pDynamicState = &dynamic,
        .layout = pipeline_layout,
    };
    if (vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &pipeline) != VK_SUCCESS)
        return false;

    return true;
}

bool drawTextureMipChain(VkDevice device, VkCommandBuffer cmd, VkImage image, VkFormat format,
    u32 width, u32 height, u32 levels, TextureMipChainKeep& keep,
    VkImageView baseView, TextureMipmapMode mode)
{
    if (device == VK_NULL_HANDLE || format == VK_FORMAT_UNDEFINED)
        return false;

    auto state = std::move(keep.m);
    if (!state || state->device != device || state->target != format)
    {
        state = std::make_unique<TextureMipChainKeep::State>();
        state->device = device;
        if (!state->createPipeline(format))
            return false;
    }

    const u32 set_count = levels - 1;
    VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, set_count };
    VkDescriptorPoolCreateInfo pool_info =
    {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = set_count,
        .poolSizeCount = 1,
        .pPoolSizes = &pool_size,
    };
    if (vkCreateDescriptorPool(device, &pool_info, nullptr, &state->pool) != VK_SUCCESS)
        return false;

    std::vector<VkDescriptorSetLayout> layouts(set_count, state->set_layout);
    std::vector<VkDescriptorSet> sets(set_count);
    VkDescriptorSetAllocateInfo alloc =
    {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = state->pool,
        .descriptorSetCount = set_count,
        .pSetLayouts = layouts.data(),
    };
    if (vkAllocateDescriptorSets(device, &alloc, sets.data()) != VK_SUCCESS)
        return false;

    auto make_view = [&] (u32 level) -> VkImageView
    {
        VkImageViewCreateInfo view_info =
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = format,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, level, 1, 0, 1 },
        };
        VkImageView view = VK_NULL_HANDLE;
        if (vkCreateImageView(device, &view_info, nullptr, &view) != VK_SUCCESS)
            return VK_NULL_HANDLE;
        state->views.push_back(view);
        return view;
    };

    auto barrier = [&] (u32 level, VkAccessFlags src_access, VkAccessFlags dst_access,
                        VkImageLayout old_layout, VkImageLayout new_layout,
                        VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage)
    {
        VkImageMemoryBarrier image_barrier =
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = src_access,
            .dstAccessMask = dst_access,
            .oldLayout = old_layout,
            .newLayout = new_layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, level, 1, 0, 1 },
        };
        vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &image_barrier);
    };

    u32 src_w = width;
    u32 src_h = height;
    for (u32 level = 1; level < levels; ++level)
    {
        const u32 dst_w = std::max(1u, src_w >> 1);
        const u32 dst_h = std::max(1u, src_h >> 1);
        // With an external base view, the temporary image starts at half resolution.
        const u32 dstLevel = baseView ? level - 1 : level;
        VkImageView src_view = level == 1 ? (baseView ? baseView : make_view(0)) : state->views.back();
        VkImageView dst_view = make_view(dstLevel);
        if (!src_view || !dst_view)
        {
            keep.m = std::move(state);
            return false;
        }

        VkDescriptorImageInfo image_info =
        {
            .sampler = state->sampler,
            .imageView = src_view,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };
        VkWriteDescriptorSet write =
        {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = sets[level - 1],
            .dstBinding = 0,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &image_info,
        };
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);

        barrier(dstLevel, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

        VkRenderingAttachmentInfo color =
        {
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = dst_view,
            .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        };
        VkRenderingInfo rendering =
        {
            .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .renderArea = { .extent = { dst_w, dst_h } },
            .layerCount = 1,
            .colorAttachmentCount = 1,
            .pColorAttachments = &color,
        };
        vkCmdBeginRendering(cmd, &rendering);
        VkViewport view = { 0.0f, 0.0f, float(dst_w), float(dst_h), 0.0f, 1.0f };
        VkRect2D scissor = { { 0, 0 }, { dst_w, dst_h } };
        vkCmdSetViewport(cmd, 0, 1, &view);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, state->pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, state->pipeline_layout, 0, 1, &sets[level - 1], 0, nullptr);
        const int push[5] = { int(src_w), int(src_h), int(dst_w), int(dst_h), mode == TextureMipmapMode::Tile };
        vkCmdPushConstants(cmd, state->pipeline_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), push);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);

        barrier(dstLevel, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);

        src_w = dst_w;
        src_h = dst_h;
    }

    keep.m = std::move(state);
    return true;
}

bool generateTextureMipChain(VkDevice device, VkCommandBuffer cmd, VkImage image, VkFormat format,
    u32 width, u32 height, u32 levels, TextureMipmapMode mode, TextureMipChainKeep& keep)
{
    MANGO_UNREFERENCED(device);
    MANGO_UNREFERENCED(format);
    keep = {};
    if (mode == TextureMipmapMode::None || !cmd || !image || levels <= 1)
        return true;

    if (mode == TextureMipmapMode::Tile)
        return drawTextureMipChain(device, cmd, image, format, width, height, levels, keep, VK_NULL_HANDLE, mode);

    auto range = [] (u32 level, u32 count) -> VkImageSubresourceRange
    {
        return { VK_IMAGE_ASPECT_COLOR_BIT, level, count, 0, 1 };
    };
    auto barrier = [&] (u32 level, u32 count, VkAccessFlags src_access, VkAccessFlags dst_access,
                        VkImageLayout old_layout, VkImageLayout new_layout,
                        VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage)
    {
        VkImageMemoryBarrier image_barrier =
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = src_access,
            .dstAccessMask = dst_access,
            .oldLayout = old_layout,
            .newLayout = new_layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange = range(level, count),
        };
        vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &image_barrier);
    };

    barrier(0, 1,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT,
        VK_ACCESS_TRANSFER_READ_BIT,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

    u32 src_w = width;
    u32 src_h = height;
    for (u32 level = 1; level < levels; ++level)
    {
        const u32 dst_w = std::max(1u, src_w >> 1);
        const u32 dst_h = std::max(1u, src_h >> 1);

        barrier(level, 1,
            0, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

        VkImageBlit blit = {};
        blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 0, 1 };
        blit.srcOffsets[1] = { s32(src_w), s32(src_h), 1 };
        blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1 };
        blit.dstOffsets[1] = { s32(dst_w), s32(dst_h), 1 };
        vkCmdBlitImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

        barrier(level, 1,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

        src_w = dst_w;
        src_h = dst_h;
    }

    barrier(0, levels,
        VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    return true;
}

std::string_view getString(TextureStatus status)
{
    switch (status)
    {
        case TextureStatus::Ready: return "Ready";
        case TextureStatus::Failed: return "Failed";
        case TextureStatus::Cancelled: return "Cancelled";
    }
    return "?";
}

std::string_view getString(TextureDecodePath path)
{
    switch (path)
    {
        case TextureDecodePath::None: return "none";
        case TextureDecodePath::Compute: return "compute";
        case TextureDecodePath::Cpu: return "cpu";
        case TextureDecodePath::Upload: return "upload";
    }
    return "?";
}

} // namespace mango::vulkan
