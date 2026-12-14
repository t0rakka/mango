/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/mango.hpp>

#include <mutex>
#include <vector>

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
                Bitmap bitmap(header.width, header.height, header.format);

                ImageDecodeOptions options;
                options.simd = true;
                options.multithread = multithread;

                ImageDecodeStatus status = decoder.decode(bitmap, options);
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

    void process(bool mmap, bool multithread)
    {
        // Largest first so heavy work starts early.
        std::sort(index.begin(), index.end(), [] (const FileInfo& a, const FileInfo& b)
        {
            return a.size > b.size;
        });

        total_bytes = 0;
        for (const auto& node : index)
            total_bytes += node.size;

        processed_bytes = 0;
        last_progress_ms = 0;
        tickProgress(true);

        for (auto node : index)
        {
            const std::string filename = node.name;
            const u64 file_size = node.size;

            if (mmap)
            {
                queue.enqueue([this, filename, file_size, multithread]
                {
                    File file(filename);
                    decode(file, filename, file_size, multithread);
                });
            }
            else
            {
                queue.enqueue([this, filename, file_size, multithread]
                {
                    InputFileStream file(filename);
                    Buffer buffer(file);
                    decode(buffer, filename, file_size, multithread);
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

void test(const std::string& folder, const std::string& format, bool mmap, bool multithread)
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

    state.process(mmap, multithread);
    state.wait();

    u64 time2 = Time::us();

    const size_t files = size_t(state.total_input_files);
    const size_t failed = size_t(state.total_failed);
    const size_t ok = files > failed ? files - failed : 0;
    const double seconds = double(time2 - time1) / 1e6;
    const double megapixels = double(u64(state.total_pixels)) / 1e6;
    const double files_per_s = seconds > 0.0 ? double(ok) / seconds : 0.0;
    const double mp_per_s = seconds > 0.0 ? megapixels / seconds : 0.0;

    const std::string failure_log = state.writeFailureLog();

    printLine("");
    printLine("{}", getSystemInfo());
    printLine("MMAP: {}", mmap);
    printLine("MT:   {}", multithread);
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

        commands.flag("--mmap", "enable memory mapping",
            [&]()
            {
                args.mmap = true;
            });

        commands.flag("--mt", "enable multi-threaded decoding",
            [&]()
            {
                args.multithread = true;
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

    std::unique_ptr<filesystem::OutputFileStream> output;

    if (args.tracing)
    {
        output = std::make_unique<filesystem::OutputFileStream>("result.trace");
        startTrace(output.get());
    }

    test(args.pathname, args.format, args.mmap, args.multithread);

    if (args.tracing)
    {
        stopTrace();
    }
}
