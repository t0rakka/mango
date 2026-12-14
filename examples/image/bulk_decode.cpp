/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/mango.hpp>

using namespace mango;
using namespace mango::filesystem;
using namespace mango::image;

// -----------------------------------------------------------------
// pipelined image reader
// -----------------------------------------------------------------

struct State
{
    std::atomic<size_t> total_input_files { 0 };
    std::atomic<size_t> total_failed { 0 };
    std::atomic<size_t> total_input_bytes { 0 };
    std::atomic<u64> total_pixels { 0 };

    FileIndex index;

    ConcurrentQueue queue;

    void decode(ConstMemory memory, const std::string& filename, bool multithread)
    {
        size_t input_bytes = 0;
        u64 pixels = 0;

        u64 time0 = Time::us();

        ImageDecoder decoder(memory, filename);
        if (decoder.isDecoder())
        {
            ImageHeader header = decoder.header();
            if (!header || header.width <= 0 || header.height <= 0)
            {
                printLine("  ERROR: \"{}\" ({})", filename,
                    header.info.empty() ? "bad header" : header.info);
                total_failed++;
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
                    printLine("  ERROR: \"{}\" ({})", filename, status.info);
                    total_failed++;
                }
                else
                {
                    input_bytes = memory.size;
                    pixels = u64(header.width) * u64(header.height);
                }
            }
        }
        else
        {
            total_failed++;
        }

        u64 time1 = Time::us();

        total_input_files++;
        total_input_bytes += input_bytes;
        total_pixels += pixels;

        printLine("Decoded: \"{}\" ({} KB -> {} KB) : {:.3f} ms.",
            filename, input_bytes >> 10, (pixels * 4) >> 10, double(time1 - time0) / 1000.0);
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
            else
            {
                if (isImageFormat(node, format))
                {
                    FileInfo info;

                    info.size = node.size;
                    info.flags = node.flags;
                    info.name = path.pathname() + node.name;

                    index.files.push_back(info);
                }
            }
        }
    }

    void process(bool mmap, bool multithread)
    {
        // sort files by size; the largest decoding tasks should start first
        std::sort(index.begin(), index.end(), [] (const FileInfo& a, const FileInfo& b)
        {
            return a.size > b.size;
        });

        for (auto node : index)
        {
            const std::string& filename = node.name;

            if (mmap)
            {
                queue.enqueue([this, filename, multithread]
                {
                    File file(filename);
                    decode(file, filename, multithread);
                });
            }
            else
            {
                queue.enqueue([this, filename, multithread]
                {
                    InputFileStream file(filename);
                    Buffer buffer(file);
                    decode(buffer, filename, multithread);
                });
            }
        }
    }

    void wait()
    {
        queue.wait();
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
    printLine("");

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
