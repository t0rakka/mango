/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/mango.hpp>

#include <condition_variable>
#include <limits>
#include <mutex>
#include <vector>

#if defined(__linux__)
    #include <fcntl.h>
    #include <sys/stat.h>
    #include <unistd.h>
#endif

using namespace mango;
using namespace mango::filesystem;
using namespace mango::image;

namespace
{

    constexpr int kProgressWidth = 40;
    constexpr u64 kProgressIntervalMs = 100; // ~10 updates / second
    const char* kFailureLogName = "bulk_decode_failures.txt";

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

    // Limits how many decode tasks run at once. Unbounded enqueue of large
    // bitmaps thrashes the allocator and the caches on big folders.
    struct InflightGate
    {
        explicit InflightGate(int limit)
            : m_limit(std::max(limit, 1))
        {
        }

        void acquire()
        {
            std::unique_lock lock(m_mutex);
            m_cv.wait(lock, [&] { return m_inflight < m_limit; });
            ++m_inflight;
        }

        void release()
        {
            {
                std::lock_guard lock(m_mutex);
                --m_inflight;
            }
            m_cv.notify_one();
        }

        int limit() const { return m_limit; }

    private:
        const int m_limit;
        int m_inflight = 0;
        std::mutex m_mutex;
        std::condition_variable m_cv;
    };

} // namespace

// -----------------------------------------------------------------
// pipelined image reader
// -----------------------------------------------------------------

struct State
{
    u64 total_bytes = 0; // sum of scanned file sizes (progress denominator)

    std::atomic<size_t> total_input_files { 0 };
    std::atomic<size_t> total_failed { 0 };
    std::atomic<size_t> total_input_bytes { 0 }; // successfully decoded payload
    std::atomic<u64> total_pixels { 0 };
    std::atomic<u64> processed_bytes { 0 };      // progress numerator (all completed files)
    std::atomic<u64> last_progress_ms { 0 };

    std::mutex failure_mutex;
    std::vector<std::string> failures;

    FileIndex index;
    ConcurrentQueue queue;

    void recordFailure(const std::string& filename, const std::string& reason)
    {
        total_failed++;
        std::lock_guard lock(failure_mutex);
        failures.push_back(fmt::format("{}: {}", filename, reason));
    }

    void tickProgress(bool force = false)
    {
        const u64 done = processed_bytes.load(std::memory_order_relaxed);
        const u64 now = Time::ms();
        u64 last = last_progress_ms.load(std::memory_order_relaxed);

        if (!force && done < total_bytes && now - last < kProgressIntervalMs)
            return;

        if (!last_progress_ms.compare_exchange_strong(last, now) && !force && done < total_bytes)
            return;

        printProgress(done, total_bytes);
    }

    void decode(ConstMemory memory, const std::string& filename, u64 file_size, bool multithread)
    {
        size_t input_bytes = 0;
        u64 pixels = 0;

        ImageDecoder decoder(memory, filename);
        if (!decoder.isDecoder())
        {
            recordFailure(filename, "no decoder");
        }
        else
        {
            ImageHeader header = decoder.header();
            if (!header || header.width <= 0 || header.height <= 0)
            {
                recordFailure(filename, header.info.empty() ? "bad header" : header.info);
            }
            else
            {
                // Thread-local scratch avoids per-image heap allocate/free churn.
                thread_local std::vector<u8> scratch;

                const Format& format = header.format;
                const size_t stride = size_t(header.width) * format.bytes();
                const size_t bytes = stride * size_t(header.height);
                if (scratch.size() < bytes)
                    scratch.resize(bytes);

                Surface surface(header.width, header.height, format, stride, scratch.data());

                ImageDecodeOptions options;
                options.simd = true;
                options.multithread = multithread;

                ImageDecodeStatus status = decoder.decode(surface, options);
                if (!status)
                {
                    recordFailure(filename, status.info.empty() ? "decode failed" : status.info);
                }
                else
                {
                    input_bytes = memory.size;
                    pixels = u64(header.width) * u64(header.height);
                }
            }
        }

        total_input_files++;
        total_input_bytes += input_bytes;
        total_pixels += pixels;
        // Count scanned size so progress tracks work even when decode fails.
        processed_bytes += file_size ? file_size : memory.size;
        tickProgress();
    }

    bool isImageFormat(const FileInfo& node, const std::string& format) const
    {
        std::string extension = mango::toLower(filesystem::getExtension(node.name));
        if (isImageDecoder(extension))
        {
            if (node.isDirectory())
            {
                return false;
            }

            return format.empty() ? true : extension == format;
        }

        return false;
    }

    void scan(const Path& path, const std::string& format)
    {
        for (auto node : path)
        {
            if (node.isDirectory() && !node.isContainer())
            {
                Path child(path, node.name);
                scan(child, format);
            }
            else if (isImageFormat(node, format))
            {
                FileInfo info;
                info.size = node.size;
                info.flags = node.flags;
                info.name = path.pathname() + node.name;
                index.files.push_back(info);
            }
        }
    }

    void prepareTotals()
    {
        // Largest first so heavy work starts early.
        std::sort(index.begin(), index.end(), [] (const FileInfo& a, const FileInfo& b)
        {
            return a.size > b.size;
        });

        total_bytes = 0;
        for (const auto& node : index)
            total_bytes += node.size;
    }

    void resetProgress()
    {
        processed_bytes = 0;
        last_progress_ms = 0;
        tickProgress(true);
    }

    // Pull every file into the page cache so the timed decode isn't disk-bound.
    void warmup(InflightGate& gate)
    {
        resetProgress();

        for (auto node : index)
        {
            const std::string filename = node.name;
            const u64 file_size = node.size;

            queue.enqueue([this, filename, file_size, &gate]
            {
                gate.acquire();

#if defined(__linux__)
                // Prefer a will-need hint + sequential page touch via mmap File.
                const int fd = ::open(filename.c_str(), O_RDONLY);
                if (fd >= 0)
                {
                    posix_fadvise(fd, 0, 0, POSIX_FADV_WILLNEED);
                    ::close(fd);
                }
#endif
                File file(filename);
                ConstMemory memory = file;
                // Touch one byte per page so the kernel actually faults it in.
                if (memory.address && memory.size)
                {
                    const u8* p = memory.address;
                    const u8* end = p + memory.size;
                    volatile u8 sink = 0;
                    for (; p < end; p += 4096)
                        sink = u8(sink + *p);
                    sink = u8(sink + end[-1]);
                    MANGO_UNREFERENCED(sink);
                }

                processed_bytes += file_size ? file_size : memory.size;
                tickProgress();
                gate.release();
            });
        }

        queue.wait();
        tickProgress(true);
        clearProgress();
    }

    void process(bool mmap, bool multithread, InflightGate& gate)
    {
        resetProgress();

        // Enqueue everything up front; the gate is taken inside the worker so the
        // main thread can reach wait() and help drain (acquire-before-enqueue
        // left main blocked on the cv while only a handful of tasks were live).
        for (auto node : index)
        {
            const std::string filename = node.name;
            const u64 file_size = node.size;

            if (mmap)
            {
                queue.enqueue([this, filename, file_size, multithread, &gate]
                {
                    gate.acquire();
                    File file(filename);
                    decode(file, filename, file_size, multithread);
                    gate.release();
                });
            }
            else
            {
                queue.enqueue([this, filename, file_size, multithread, &gate]
                {
                    gate.acquire();
                    InputFileStream file(filename);
                    Buffer buffer(file);
                    decode(buffer, filename, file_size, multithread);
                    gate.release();
                });
            }
        }
    }

    void wait()
    {
        queue.wait();
        tickProgress(true);
        clearProgress();
    }

    // Returns the log path when failures were written, empty otherwise.
    std::string writeFailureLog() const
    {
        if (failures.empty())
            return {};

        OutputFileStream file(kFailureLogName);
        for (const std::string& line : failures)
        {
            const std::string out = line + '\n';
            file.write(out.data(), out.size());
        }
        return kFailureLogName;
    }
};

void test(const std::string& folder, const std::string& format, bool mmap, bool multithread, int jobs, bool do_warmup)
{
    u64 time0 = Time::us();

    State state;

    Path path(folder);
    state.scan(path, format);

    u64 time1 = Time::us();
    printLine("Scanning: {:.3f} seconds ({} file{})",
        double(time1 - time0) / 1e6,
        state.index.size(),
        state.index.size() == 1 ? "" : "s");

    if (state.index.empty())
    {
        printLine("Nothing to decode.");
        return;
    }

    state.prepareTotals();
    InflightGate gate(jobs);

    if (do_warmup)
    {
        printLine("Warmup: faulting {} MB into page cache...", state.total_bytes >> 20);
        u64 warm0 = Time::us();
        state.warmup(gate);
        u64 warm1 = Time::us();
        printLine("Warmup: {:.3f} seconds", double(warm1 - warm0) / 1e6);
    }

    u64 time_decode0 = Time::us();
    state.process(mmap, multithread, gate);
    state.wait();
    u64 time_decode1 = Time::us();

    const size_t files = size_t(state.total_input_files);
    const size_t failed = size_t(state.total_failed);
    const size_t ok = files > failed ? files - failed : 0;
    const double seconds = double(time_decode1 - time_decode0) / 1e6;
    const double megapixels = double(u64(state.total_pixels)) / 1e6;
    const double files_per_s = seconds > 0.0 ? double(ok) / seconds : 0.0;
    const double mp_per_s = seconds > 0.0 ? megapixels / seconds : 0.0;

    const std::string failure_log = state.writeFailureLog();

    printLine("");
    printLine("{}", getSystemInfo());
    printLine("MMAP:   {}", mmap);
    printLine("MT:     {}", multithread);
    printLine("WARMUP: {}", do_warmup);
    if (gate.limit() >= std::numeric_limits<int>::max() / 2)
        printLine("JOBS:   unlimited");
    else
        printLine("JOBS:   {}", gate.limit());
    printLine("");

    printLine("Decoded {} files{} in {:.3f} seconds ({} MB -> {:.1f} MP).",
        ok,
        failed ? fmt::format(" ({} failed)", failed) : "",
        seconds,
        state.total_input_bytes >> 20,
        megapixels);
    printLine("  {:.1f} files/s, {:.1f} MP/s", files_per_s, mp_per_s);

    if (!failure_log.empty())
        printLine("Failures logged in \"{}\"", failure_log);

    printLine("");
}

// -----------------------------------------------------------------
// main
// -----------------------------------------------------------------

namespace
{

    struct BulkDecodeArgs
    {
        std::string pathname;
        std::string format;
        bool mmap = false;
        bool multithread = false;
        bool tracing = false;
        bool warmup = false;
        int jobs = 0;       // resolved after parse
        bool jobs_set = false;
    };

    void configureParser(const CommandLine& commands, BulkDecodeArgs& args)
    {
        commands.usage("[options] <folder>");

        commands.option("--format", "select specific format extension",
            [&](std::string_view value)
            {
                args.format = value;
            });

        commands.flag("--trace", "enable tracing",
            [&]()
            {
                args.tracing = true;
            });

        commands.flag("--info", "enable decoding diagnostic information",
            [&]()
            {
                printEnable(Print::Debug, true);
            });

        commands.flag("--mmap", "enable memory mapping (also lifts the default job cap)",
            [&]()
            {
                args.mmap = true;
            });

        commands.flag("--mt", "multi-threaded decode per image (also lifts the default job cap)",
            [&]()
            {
                args.multithread = true;
            });

        commands.flag("--warmup", "fault all files into page cache before the timed decode",
            [&]()
            {
                args.warmup = true;
            });

        commands.optionInt("--jobs", "max concurrent file decodes (0 = unlimited; default: min(hw,32), or unlimited with --mmap/--mt)",
            [&](int value)
            {
                args.jobs = std::max(value, 0);
                args.jobs_set = true;
            });

        commands.positional([&](std::string_view token)
        {
            args.pathname = token;
        });
    }

} // namespace

int main(int argc, const char* argv[])
{
    CommandLine commands(argc, argv);
    BulkDecodeArgs args;

    configureParser(commands, args);

    if (argc < 2)
    {
        commands.printHelp();
        return 1;
    }

    if (!commands.parse())
    {
        return 1;
    }

    if (args.pathname.empty())
    {
        printLine("Missing folder.");
        return 1;
    }

    // Path without a trailing slash lists nothing on some platforms.
    if (args.pathname.back() != '/' && args.pathname.back() != '\\')
        args.pathname.push_back('/');

    if (!args.jobs_set)
    {
        // Default: cap concurrency — unbounded in-flight bitmaps thrash
        // allocator/caches (~32 sweet spot on a 128-thread host).
        // --mmap / --mt want the old unbounded schedule so they can be compared.
        if (args.mmap || args.multithread)
            args.jobs = 0; // unlimited
        else
        {
            const int hw = int(std::max(1u, std::thread::hardware_concurrency()));
            args.jobs = std::min(hw, 32);
        }
    }

    // 0 = unlimited (gate limit is effectively infinite).
    if (args.jobs <= 0)
        args.jobs = std::numeric_limits<int>::max();

    std::unique_ptr<filesystem::OutputFileStream> output;

    if (args.tracing)
    {
        output = std::make_unique<filesystem::OutputFileStream>("result.trace");
        startTrace(output.get());
    }

    test(args.pathname, args.format, args.mmap, args.multithread, args.jobs, args.warmup);

    if (args.tracing)
    {
        stopTrace();
    }
}
