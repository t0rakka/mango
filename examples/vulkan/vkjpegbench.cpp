/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#define MANGO_IMPLEMENT_MAIN
#include <mango/core/core.hpp>
#include <mango/filesystem/filesystem.hpp>
#include <mango/image/image.hpp>
#include <mango/vulkan/vulkan.hpp>

using namespace mango;
using namespace mango::filesystem;
using namespace mango::vulkan;

namespace
{

struct Args
{
    std::string root;
    bool info = false;
    bool validate = false;
    bool verbose = false;
    bool cpu = false;              // force CPU path
    bool wait_pipelines = true;    // default on for compute timing honesty
    float min_mp = 0.0f;           // 0 = send every JPEG to compute when enabled
    int inflight = 6;              // max_inflight_compute (TextureDecoder default)
    int cpu_jobs = 0;              // max_concurrent_cpu (0 = auto from HW threads)
    int count = 1;                 // repeat the whole set
    int depth = 64;                // target in-flight decodes (submit window)
    int staging_mb = 0;            // staging arena limit (0 = default)
};

struct FileEntry
{
    std::string path;
    u64 size = 0;
};

struct Failure
{
    std::string path;
    std::string reason;
};

struct Stats
{
    std::mutex mutex;

    size_t submitted = 0;
    size_t ready = 0;
    size_t failed = 0;
    size_t cancelled = 0;

    size_t compute = 0;
    size_t cpu = 0;

    double sum_ready_ms = 0.0;
    double sum_gpu_ms = 0.0;
    double sum_decode_ms = 0.0;
    double sum_prepare_ms = 0.0;
    double sum_prepare_parse_ms = 0.0;
    double sum_prepare_extract_ms = 0.0;
    double sum_prepare_unstuff_ms = 0.0;
    double sum_prepare_tables_ms = 0.0;
    double sum_prepare_pipelines_ms = 0.0;
    double sum_prepare_alloc_ms = 0.0;
    double sum_prepare_upload_ms = 0.0;
    double sum_megapixels = 0.0;
    u64 sum_image_bytes = 0;

    double min_ready_ms = 1e300;
    double max_ready_ms = 0.0;

    std::vector<Failure> failures;
};

std::string megabytes(size_t bytes)
{
    return fmt::format("{:.1f} MB", double(bytes) / (1024.0 * 1024.0));
}

bool isJpegName(std::string_view name)
{
    const std::string ext = mango::toLower(std::string(filesystem::getExtension(name)));
    return ext == ".jpg" || ext == ".jpeg" || ext == ".jpe" || ext == ".jfif";
}

void collectJpegs(const Path& path, std::vector<FileEntry>& out)
{
    for (auto node : path)
    {
        if (node.isDirectory() && !node.isContainer())
        {
            collectJpegs(Path(path, node.name), out);
            continue;
        }
        if (node.isDirectory())
            continue;
        if (!isJpegName(node.name))
            continue;

        FileEntry entry;
        entry.path = path.pathname() + node.name;
        entry.size = node.size;
        out.push_back(std::move(entry));
    }
}

constexpr int kProgressWidth = 40;
constexpr u64 kProgressIntervalMs = 100; // ~10 updates / second

void printProgress(u64 done, u64 total)
{
    if (!total)
    {
        print("\r[{: <{}}]   0.0%\r", "", kProgressWidth);
        std::fflush(stdout);
        return;
    }

    const double fraction = std::min(1.0, double(done) / double(total));
    const int filled = (done >= total) ? kProgressWidth
                                      : std::min(kProgressWidth - 1, int(fraction * kProgressWidth));
    print("\r[{:=>{}}{: <{}}] {:5.1f}%\r",
        "", filled, "", kProgressWidth - filled, fraction * 100.0);
    std::fflush(stdout);
}

void clearProgress()
{
    print("\r{: <{}}\r", "", kProgressWidth + 10);
    std::fflush(stdout);
}

} // namespace

// ------------------------------------------------------------------------------
// Headless TextureDecoder stress bench — no window, no swapchain, no event loop.
// ------------------------------------------------------------------------------

class JpegBench
{
    const Args& m_args;
    std::vector<FileEntry> m_files;

    Allocator& m_allocator;
    std::unique_ptr<TextureDecoder> m_decoder;

    struct Inflight
    {
        std::unique_ptr<File> file;
        std::string path;
        u64 size = 0;
    };

    // Compressed bytes must stay alive until the TextureDecoder callback.
    std::unordered_map<TextureDecoder::Handle, Inflight> m_inflight;

    size_t m_next = 0;             // next file index to submit
    size_t m_total_jobs = 0;       // files * count
    size_t m_completed = 0;
    u64 m_total_bytes = 0;         // scanned file sizes * count
    std::atomic<u64> m_processed_bytes { 0 };
    std::atomic<u64> m_last_progress_ms { 0 };

    Stats m_stats;
    u64 m_t0_us = 0;

public:
    JpegBench(VulkanContext& context, Allocator& allocator, const Args& args, std::vector<FileEntry> files)
        : m_args(args)
        , m_files(std::move(files))
        , m_allocator(allocator)
    {
        const int repeats = std::max(m_args.count, 1);
        m_total_jobs = m_files.size() * size_t(repeats);
        for (const FileEntry& entry : m_files)
            m_total_bytes += entry.size;
        m_total_bytes *= u64(repeats);

        TextureDecoderConfig config;
        config.compute = !m_args.cpu;
        config.compute_min_pixels = u64(double(m_args.min_mp) * 1e6);
        config.wait_for_pipelines = m_args.wait_pipelines;
        config.max_inflight_compute = std::max(m_args.inflight, 1);
        config.max_concurrent_cpu = std::max(m_args.cpu_jobs, 1);
        if (m_args.staging_mb > 0)
        {
            config.staging.limit = VkDeviceSize(m_args.staging_mb) << 20;
            config.staging.initial_chunk = std::min(config.staging.initial_chunk, config.staging.limit);
        }
        // Headless: process() is polled on this thread; wake is optional.
        config.wake = nullptr;

        m_decoder = std::make_unique<TextureDecoder>(context, m_allocator, config);

        VkPhysicalDeviceProperties props {};
        vkGetPhysicalDeviceProperties(context.physicalDevice(), &props);

        printLine("device     : {}", props.deviceName);
        printLine("files      : {} JPEG(s), {}, count {}, total jobs {}",
            m_files.size(), megabytes(size_t(m_total_bytes / std::max(m_args.count, 1))),
            std::max(m_args.count, 1), m_total_jobs);
        printLine("decoder    : compute={} min_mp={:.2f} wait_pipelines={} inflight={} cpu_jobs={} depth={}",
            config.compute ? "on" : "off",
            m_args.min_mp,
            config.wait_for_pipelines,
            config.max_inflight_compute,
            config.max_concurrent_cpu,
            m_args.depth);
        printLine("");
    }

    ~JpegBench()
    {
        m_decoder.reset();
        m_inflight.clear();
    }

    void run()
    {
        m_processed_bytes = 0;
        m_last_progress_ms = 0;
        tickProgress(true);
        m_t0_us = Time::us();

        while (m_next < m_total_jobs || m_decoder->pending() > 0)
        {
            pump();
            m_decoder->process();
            tickProgress();
        }

        tickProgress(true);
        clearProgress();
        finish();
    }

private:
    void tickProgress(bool force = false)
    {
        if (m_args.verbose)
            return;

        const u64 done = m_processed_bytes.load(std::memory_order_relaxed);
        const u64 now = Time::ms();
        u64 last = m_last_progress_ms.load(std::memory_order_relaxed);

        if (!force && done < m_total_bytes && now - last < kProgressIntervalMs)
            return;

        if (!m_last_progress_ms.compare_exchange_strong(last, now) && !force && done < m_total_bytes)
            return;

        printProgress(done, m_total_bytes);
    }

    void noteBytes(u64 bytes)
    {
        m_processed_bytes += bytes;
        tickProgress();
    }

    void pump()
    {
        const size_t depth = size_t(std::max(m_args.depth, 1));
        while (m_next < m_total_jobs && m_decoder->pending() < depth)
            submitOne();
    }

    void submitOne()
    {
        const size_t job = m_next++;
        const FileEntry& entry = m_files[job % m_files.size()];

        auto file = std::make_unique<File>(entry.path);
        ConstMemory memory = *file;
        if (!memory.size)
        {
            recordFailure(entry.path, "empty file / unreadable");
            noteBytes(entry.size);
            ++m_completed;
            return;
        }

        TextureDecoder::Texture texture = m_decoder->decode(memory, entry.path,
            [this] (const TextureResult& result)
            {
                onDecoded(result);
            });

        if (!texture)
        {
            recordFailure(entry.path,
                texture.error.empty() ? "decode() rejected (header/format)" : texture.error);
            noteBytes(entry.size);
            ++m_completed;
            return;
        }

        Inflight slot;
        slot.file = std::move(file);
        slot.path = entry.path;
        slot.size = entry.size;
        m_inflight[texture.handle] = std::move(slot);

        {
            std::lock_guard lock(m_stats.mutex);
            ++m_stats.submitted;
        }
    }

    void onDecoded(const TextureResult& result)
    {
        std::string path;
        u64 size = 0;
        auto it = m_inflight.find(result.handle);
        if (it != m_inflight.end())
        {
            path = it->second.path;
            size = it->second.size;
            m_inflight.erase(it);
        }

        {
            std::lock_guard lock(m_stats.mutex);

            if (result.status == TextureStatus::Ready)
            {
                ++m_stats.ready;
                const TextureReport& r = result.report;
                const TextureInfo& info = result.info;
                const double mp = double(info.source_width) * double(info.source_height) / 1e6;

                m_stats.sum_ready_ms += r.ready_ms;
                m_stats.sum_gpu_ms += r.gpu_ms;
                m_stats.sum_prepare_ms += r.prepare_ms;
                m_stats.sum_decode_ms += r.decode_ms + r.convert_ms + r.downscale_ms;
                m_stats.sum_megapixels += mp;
                m_stats.sum_image_bytes += r.image_bytes;
                m_stats.min_ready_ms = std::min(m_stats.min_ready_ms, r.ready_ms);
                m_stats.max_ready_ms = std::max(m_stats.max_ready_ms, r.ready_ms);

                if (r.path == TextureDecodePath::Compute)
                {
                    ++m_stats.compute;
                    m_stats.sum_prepare_parse_ms += r.prepare_parse_ms;
                    m_stats.sum_prepare_extract_ms += r.prepare_extract_ms;
                    m_stats.sum_prepare_unstuff_ms += r.prepare_unstuff_ms;
                    m_stats.sum_prepare_tables_ms += r.prepare_tables_ms;
                    m_stats.sum_prepare_pipelines_ms += r.prepare_pipelines_ms;
                    m_stats.sum_prepare_alloc_ms += r.prepare_alloc_ms;
                    m_stats.sum_prepare_upload_ms += r.prepare_upload_ms;
                }
                else if (r.path == TextureDecodePath::Cpu)
                    ++m_stats.cpu;

                if (m_args.verbose)
                {
                    clearProgress();
                    const std::string name = path.empty() ? std::string("?") : path;
                    printLine("READY {:>6.2f} ms  {:>5.1f} MP  {:<8}  {}{}",
                        r.ready_ms, mp, getString(r.path),
                        filesystem::removePath(name),
                        r.fallback_reason.empty() ? "" : " [" + r.fallback_reason + "]");
                }
            }
            else if (result.status == TextureStatus::Cancelled)
            {
                ++m_stats.cancelled;
            }
        }

        if (result.status != TextureStatus::Ready && result.status != TextureStatus::Cancelled)
        {
            const std::string reason = result.error.empty()
                ? std::string(getString(result.status))
                : result.error;
            recordFailure(path.empty() ? "?" : path, reason);
        }

        // The benchmark never samples the texture. Return it at the fence.
        if (result.image && m_decoder && result.status == TextureStatus::Ready)
            m_decoder->recycleImage(result.image, result.info);
        else if (result.image)
            m_allocator.destroyImage(result.image);

        noteBytes(size);
        ++m_completed;
    }

    void recordFailure(const std::string& path, const std::string& reason)
    {
        Failure failure { path, reason };
        {
            std::lock_guard lock(m_stats.mutex);
            ++m_stats.failed;
            m_stats.failures.push_back(failure);
        }
        clearProgress();
        printLine("FAIL: {} ({})", path, reason);
    }

    void finish()
    {
        const u64 t1_us = Time::us();
        const double wall_ms = double(t1_us - m_t0_us) / 1000.0;
        const double wall_s = wall_ms / 1000.0;

        std::lock_guard lock(m_stats.mutex);
        const size_t ok = m_stats.ready;
        const double avg_ready = ok ? m_stats.sum_ready_ms / double(ok) : 0.0;
        const double ips = wall_s > 0.0 ? double(ok) / wall_s : 0.0;
        const double mps = wall_s > 0.0 ? m_stats.sum_megapixels / wall_s : 0.0;

        std::string summary = fmt::format(
            "==================================================\n"
            "jpegbench  (TextureDecoder stress, headless)\n"
            "  wall       : {:.3f} seconds\n"
            "  jobs       : submitted={} ready={} failed={} cancelled={}\n"
            "  paths      : compute={} cpu={}\n"
            "  READY avg  : {:.2f} ms  (min {:.2f}, max {:.2f})\n",
            wall_s,
            m_stats.submitted, m_stats.ready, m_stats.failed, m_stats.cancelled,
            m_stats.compute, m_stats.cpu,
            avg_ready,
            ok ? m_stats.min_ready_ms : 0.0,
            ok ? m_stats.max_ready_ms : 0.0);

        if (m_stats.compute)
        {
            const double n = double(m_stats.compute);
            summary += fmt::format("  GPU avg    : {:.2f} ms  (compute timestamps)\n",
                m_stats.sum_gpu_ms / n);
            summary += fmt::format("  prepare avg: {:.2f} ms  (host, per compute job)\n",
                m_stats.sum_prepare_ms / n);
            summary += fmt::format(
                "    parse {:.2f}  extract {:.2f}  unstuff {:.2f}  tables {:.2f}\n"
                "    pipelines {:.2f}  alloc {:.2f}  upload {:.2f}\n",
                m_stats.sum_prepare_parse_ms / n,
                m_stats.sum_prepare_extract_ms / n,
                m_stats.sum_prepare_unstuff_ms / n,
                m_stats.sum_prepare_tables_ms / n,
                m_stats.sum_prepare_pipelines_ms / n,
                m_stats.sum_prepare_alloc_ms / n,
                m_stats.sum_prepare_upload_ms / n);
        }
        if (m_stats.cpu)
        {
            summary += fmt::format("  CPU decode : {:.2f} ms avg (decode+convert+downscale)\n",
                m_stats.sum_decode_ms / double(std::max(m_stats.cpu, size_t(1))));
        }

        const StagingArenaStats staging = m_decoder->stagingStats();
        summary += fmt::format(
            "  throughput : {:.1f} images/s, {:.0f} MP/s  ({:.1f} MP total)\n"
            "  image mem  : {} total allocations (destroyed on Ready)\n"
            "  staging    : {} reserved in {} chunk(s) ({} ReBAR), peak use {}, {} chunk allocation(s), {} wait(s)\n"
            "  peak RSS   : {}\n",
            ips, mps, m_stats.sum_megapixels,
            megabytes(size_t(m_stats.sum_image_bytes)),
            megabytes(size_t(staging.reserved_bytes)), staging.chunks, staging.device_local_chunks,
            megabytes(size_t(staging.peak_used_bytes)), staging.chunk_allocations, staging.waits,
            megabytes(processPeakBytes()));

        if (!m_stats.failures.empty())
        {
            summary += fmt::format("  failures   : {}\n", m_stats.failures.size());
            for (const Failure& failure : m_stats.failures)
            {
                summary += fmt::format("    - {}  ({})\n",
                    failure.path, failure.reason);
            }
        }

        summary += "==================================================\n";

        printLine("{}", summary);
    }
};

// ------------------------------------------------------------------------------

int mangoMain(const mango::CommandLine& commands)
{
#if defined(WIN32)
    // WinMain already tried AttachConsole(parent). If that failed (no parent
    // console), open our own so the throughput summary is always visible.
    if (AllocConsole())
    {
        FILE* fp = nullptr;
        freopen_s(&fp, "CONOUT$", "w", stdout);
        freopen_s(&fp, "CONOUT$", "w", stderr);
        freopen_s(&fp, "CONIN$", "r", stdin);
        setvbuf(stdout, nullptr, _IONBF, 0);
        setvbuf(stderr, nullptr, _IONBF, 0);
    }
#endif

    Args args;

    commands.usage("[options] <folder>");
    commands.flag("--info", "enable verbose mango info output", [&] { args.info = true; });
    commands.flag("--validate", "enable Khronos validation layer", [&] { args.validate = true; });
    commands.flag("--verbose", "print one line per Ready", [&] { args.verbose = true; });
    commands.flag("--cpu", "force CPU ImageDecoder path (no JPEG compute)", [&] { args.cpu = true; });
    commands.flag("--no-wait", "CPU-fallback while compute pipelines compile",
        [&] { args.wait_pipelines = false; });
    commands.optionFloat("--min-mp", "smallest JPEG (megapixels) for compute (default 0 = all)",
        [&] (float value) { args.min_mp = std::max(value, 0.0f); });
    commands.optionInt("--inflight", "TextureDecoder max_inflight_compute (default 6)",
        [&] (int value) { args.inflight = std::max(value, 1); });
    commands.optionInt("--cpu-jobs", "TextureDecoder max_concurrent_cpu (default: HW/2, clamped 2..16)",
        [&] (int value) { args.cpu_jobs = std::max(value, 1); });
    commands.optionInt("--depth", "submit window: keep this many decodes pending (default 64)",
        [&] (int value) { args.depth = std::max(value, 1); });
    commands.optionInt("--count", "repeat the whole folder N times (default 1)",
        [&] (int value) { args.count = std::max(value, 1); });
    commands.optionInt("--staging-limit", "staging arena limit in MB (default 256)",
        [&] (int value) { args.staging_mb = std::max(value, 1); });
    commands.positional([&] (std::string_view token)
    {
        if (args.root.empty())
            args.root = std::string(token);
    });

    if (!commands.parse())
        return 1;

    if (args.root.empty())
    {
        printLine("usage: jpegbench [options] <folder>");
        printLine("  Recursively loads every JPEG under <folder> into vulkan::TextureDecoder");
        printLine("  and measures READY throughput (headless — no window / swapchain).");
        printLine("");
        printLine("  tuning:");
        printLine("    --inflight N   compute slots (default 6; ~75 MB @ 24 MP each)");
        printLine("    --cpu-jobs N   concurrent CPU decodes");
        printLine("    --depth N      how many decodes to keep pending");
        printLine("    --cpu          force CPU path");
        printLine("    --min-mp F     compute threshold in megapixels (0 = all JPEGs)");
        printLine("    --no-wait      allow CPU fallback while shaders compile");
        printLine("    --count N      replay the set");
        printLine("    --staging-limit MB  staging arena limit");
        printLine("    --verbose      per-image READY lines");
        return 1;
    }

    if (args.info)
        printEnable(Print::Info, true);

    if (args.cpu_jobs <= 0)
    {
        const int hw = int(std::max(std::thread::hardware_concurrency(), 2u));
        args.cpu_jobs = std::clamp(hw / 2, 2, 16);
    }

    std::vector<FileEntry> files;
    {
        std::string root = args.root;
        if (!root.empty() && root.back() != '/' && root.back() != '\\')
            root.push_back('/');
        collectJpegs(Path(root), files);
    }

    if (files.empty())
    {
        printLine("No JPEG files under \"{}\"", args.root);
        return 1;
    }

    // Largest first — keeps the compute slots busy with real work early.
    std::sort(files.begin(), files.end(), [] (const FileEntry& a, const FileEntry& b)
    {
        return a.size > b.size;
    });

    u64 bytes = 0;
    for (const FileEntry& f : files)
        bytes += f.size;
    printLine("scan      : {} JPEG(s), {} under \"{}\"",
        files.size(), megabytes(size_t(bytes)), args.root);

    std::vector<const char*> layers;
    if (args.validate)
        layers.push_back("VK_LAYER_KHRONOS_validation");

    // No surface / WSI extensions — this bench never presents.
    std::vector<const char*> extensions;

    VkApplicationInfo applicationInfo =
    {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "jpegbench",
        .applicationVersion = 1,
        .pEngineName = "mango",
        .engineVersion = 1,
        .apiVersion = VK_MAKE_VERSION(1, 3, 0),
    };

    Instance instance(applicationInfo, layers, extensions);
    VulkanContext context(instance);
    context.initialize();
    if (!context.isDeviceReady())
    {
        printLine("Failed to create a headless Vulkan device.");
        return 1;
    }

    Allocator allocator(instance, context.physicalDevice(), context.device(), VK_API_VERSION_1_3);
    JpegBench bench(context, allocator, args, std::move(files));
    bench.run();

    return 0;
}
