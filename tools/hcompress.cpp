/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <array>
#include <cstdio>
#include <mango/mango.hpp>

using namespace mango;
using namespace mango::filesystem;

namespace
{

    // unit helpers
    constexpr u64 KB = 1 << 10;
    constexpr u64 MB = 1 << 20;

    static constexpr int status_line_width = 60;

} // namespace

/*

~/data/code/ 9981 files (4927.9 MB)

------------------------------------------------------------------------------------------

zip:    deflate-9
        942 MB  

real    7m52.331s
user    7m50.543s
sys     0m1.208s

------------------------------------------------------------------------------------------

7z:     -m0=lzma2 -mx9 -ms=on
        568 MB

real    3m6.777s
user    47m19.115s
sys     0m12.374s

------------------------------------------------------------------------
method:  lzma2-10   bzip2-10     zstd-5    miniz-6    lzfse-5     zstd-1
------------------------------------------------------------------------
size:      667 MB     830 MB     827 MB     944 MB     943 MB     918 MB
speed:    56 MB/s   260 MB/s   562 MB/s   624 MB/s   979 MB/s  4038 MB/s

real:      87.8 s     18.9 s      8.8 s      7.9 s     5.0 s       1.2 s
user:    1682.3 s    367.2 s    169.8 s    154.7 s     90.1 s     18.5 s
sys:       18.7 s      4.9 s      2.3 s      1.7 s      3.6 s      3.7 s
-------------------------------------------------------------------------

*/

template <typename... T>
static void replaceLine(fmt::format_string<T...> fmt, T&&... args)
{
    print("\r{:<{}}\n", fmt::format(fmt, std::forward<T>(args)...), status_line_width);
    std::fflush(stdout);
}

// ------------------------------------------------------------------------------------------
// reports
// ------------------------------------------------------------------------------------------

static
void printInputs(const hbs::Inputs& inputs)
{
    std::vector<std::string> names = inputs.folders;
    for (const auto& file : inputs.files)
    {
        names.push_back(file.name);
    }

    // The names of folders end with '/': sorting puts the contents after the folder
    std::sort(names.begin(), names.end());

    for (const auto& name : names)
    {
        const bool is_folder = name.back() == '/';
        const size_t last = is_folder ? name.length() - 1 : name.length();
        const int depth = int(std::count(name.begin(), name.begin() + last, '/'));
        const size_t start = depth ? name.rfind('/', last - 1) + 1 : 0;

        printLine(depth * 2, "{} {}", is_folder ? '+' : '-', name.substr(start));
    }
}

static
void printSmallFileBlockReport(const hbs::Layout& layout)
{
    printLine("");
    printLine("=== Small file block layout (dev) ===");
    printLine("  small file max:  {:0.1f} KB", double(hbs::small_file_size) / KB);
    printLine("  merge block max: {:0.1f} MB", double(hbs::merge_block_size) / MB);
    printLine("");

    size_t small_compressible_files = 0;
    u64 small_compressible_bytes = 0;
    size_t store_small_files = 0;
    u64 store_small_bytes = 0;

    for (const auto& block : layout.blocks)
    {
        for (const auto& source : block.sources)
        {
            if (layout.files[source.file].size > hbs::small_file_size)
            {
                continue;
            }

            if (block.kind == hbs::LayoutBlock::Kind::Stored)
            {
                ++store_small_files;
                store_small_bytes += source.size;
            }
            else
            {
                ++small_compressible_files;
                small_compressible_bytes += source.size;
            }
        }
    }

    printLine("Small compressible files: {} ({:0.1f} MB)",
        small_compressible_files,
        small_compressible_bytes / double(MB));

    printLine("Small store-raw files:    {} ({:0.1f} MB, merged into 1 block at compress)",
        store_small_files,
        store_small_bytes / double(MB));

    printLine("");

    struct MergeBlockInfo
    {
        u32 index;
        u64 bytes;
        size_t file_count;
        u64 min_file;
        u64 max_file;
    };

    std::vector<MergeBlockInfo> merge_blocks;
    size_t single_small_blocks = 0;
    size_t large_single_blocks = 0;
    size_t split_blocks = 0;
    size_t store_blocks = 0;

    std::array<size_t, 6> files_per_block_histogram {}; // 1, 2-4, 5-9, 10-19, 20-49, 50+

    auto histogram_bucket = [] (size_t count) -> size_t
    {
        if (count <= 1) return 0;
        if (count <= 4) return 1;
        if (count <= 9) return 2;
        if (count <= 19) return 3;
        if (count <= 49) return 4;
        return 5;
    };

    for (size_t i = 0; i < layout.blocks.size(); ++i)
    {
        const hbs::LayoutBlock& block = layout.blocks[i];
        const size_t count = block.sources.size();

        if (block.kind == hbs::LayoutBlock::Kind::Split)
        {
            ++split_blocks;
            continue;
        }

        if (block.kind == hbs::LayoutBlock::Kind::Stored)
        {
            ++store_blocks;
            continue;
        }

        if (count > 1)
        {
            u64 min_file = ~u64(0);
            u64 max_file = 0;

            for (const auto& source : block.sources)
            {
                min_file = std::min(min_file, source.size);
                max_file = std::max(max_file, source.size);
            }

            merge_blocks.push_back({
                u32(i),
                block.bytes,
                count,
                min_file,
                max_file,
            });

            ++files_per_block_histogram[histogram_bucket(count)];
        }
        else if (count == 1)
        {
            if (block.sources[0].size <= hbs::small_file_size)
            {
                ++single_small_blocks;
                ++files_per_block_histogram[0];
            }
            else
            {
                ++large_single_blocks;
            }
        }
    }

    std::sort(merge_blocks.begin(), merge_blocks.end(), [] (const MergeBlockInfo& a, const MergeBlockInfo& b)
    {
        return a.file_count > b.file_count;
    });

    printLine("Blocks (pre-compress, pre store-small merge):");
    printLine("  merged small-file blocks:  {}", merge_blocks.size());
    printLine("  lone small-file blocks:    {}", single_small_blocks);
    printLine("  large single-file blocks:  {}", large_single_blocks);
    printLine("  split-file part blocks:    {}", split_blocks);
    printLine("  other store-raw blocks:    {}", store_blocks);
    printLine("");

    printLine("Files per merged block:");
    printLine("    1 file:   {}", files_per_block_histogram[0]);
    printLine("    2-4:      {}", files_per_block_histogram[1]);
    printLine("    5-9:      {}", files_per_block_histogram[2]);
    printLine("   10-19:     {}", files_per_block_histogram[3]);
    printLine("   20-49:     {}", files_per_block_histogram[4]);
    printLine("   50+:       {}", files_per_block_histogram[5]);
    printLine("");

    if (!merge_blocks.empty())
    {
        u64 total_merge_bytes = 0;
        size_t total_merge_files = 0;

        for (const auto& info : merge_blocks)
        {
            total_merge_bytes += info.bytes;
            total_merge_files += info.file_count;
        }

        printLine("Merged blocks: {:0.1f} MB total, {:.1f} files/block avg",
            total_merge_bytes / double(MB),
            double(total_merge_files) / merge_blocks.size());

        printLine("");
        printLine("  {:>5}  {:>8}  {:>5}  {:>8} - {:>8}  files",
            "block", "size", "files", "min", "max");

        const size_t show = std::min(merge_blocks.size(), size_t(32));

        for (size_t i = 0; i < show; ++i)
        {
            const auto& info = merge_blocks[i];

            printLine("  {:>5}  {:>7.1f}K  {:>5}  {:>7.1f}K - {:>7.1f}K",
                info.index,
                info.bytes / double(KB),
                info.file_count,
                info.min_file / double(KB),
                info.max_file / double(KB));
        }

        if (merge_blocks.size() > show)
        {
            printLine("  ... {} more merged blocks", merge_blocks.size() - show);
        }

        printLine("");
        printLine("Largest merged blocks (by file count):");

        for (size_t i = 0; i < std::min(merge_blocks.size(), size_t(8)); ++i)
        {
            const auto& info = merge_blocks[i];
            const hbs::LayoutBlock& block = layout.blocks[info.index];

            printLine("");
            printLine("  block {}: {:0.1f} KB, {} files",
                info.index,
                info.bytes / double(KB),
                info.file_count);

            for (const auto& source : block.sources)
            {
                printLine("    {:>7.1f}K  {}", source.size / double(KB), layout.files[source.file].name);
            }
        }
    }

    printLine("");
}

// ------------------------------------------------------------------------------------------
// compression
// ------------------------------------------------------------------------------------------

//  . compressing block
//  + wrote compressed block
//  s stored block without compression
class ConsoleObserver : public hbs::WriteObserver
{
protected:
    static void glyph(char c)
    {
        print("{}", c);
        std::fflush(stdout);
    }

public:
    void onStage(size_t block, Stage stage) override
    {
        MANGO_UNREFERENCED(block);

        if (stage == Stage::Compress)
        {
            glyph('.');
        }
    }

    void onBlock(size_t block, u64 uncompressed, u64 compressed, Result result) override
    {
        MANGO_UNREFERENCED(block);
        MANGO_UNREFERENCED(uncompressed);
        MANGO_UNREFERENCED(compressed);

        glyph(result == Result::Compressed ? '+' : 's');
    }
};

    struct CompressArgs
    {
        std::vector<std::string> inputs;
        std::string output = "result.hbs";
        std::string method = "zstd";
        int level = 6;
        size_t store_threshold = 95;
        bool developer = false;
        bool verbose = false;
    };

    void compress(const CompressArgs& args)
    {
        hbs::WriteOptions options;
        options.method = args.method;
        options.level = args.level;
        options.store_threshold = args.store_threshold;

        const Compressor compressor = getCompressor(options.method);

        print("Scanning files to compress...");
        std::fflush(stdout);

        const u64 scan_time0 = Time::ms();
        hbs::Inputs inputs = hbs::gatherInputs(args.inputs);
        const u64 scan_time1 = Time::ms();

        if (args.verbose)
        {
            printLine("");
            printInputs(inputs);
        }

        if (inputs.files.empty())
        {
            printLine("[WARNING] Did not find anything to compress.");
            return;
        }

        replaceLine("Detected {} files ({:0.1f} MB) in {:0.2f} seconds",
            inputs.files.size(),
            inputs.bytes / double(MB),
            (scan_time1 - scan_time0) / 1000.0);

        const hbs::Layout layout = hbs::planLayout(std::move(inputs), options);

        if (args.developer)
        {
            printSmallFileBlockReport(layout);
            return;
        }

        printLine("");

        ConsoleObserver observer;
        hbs::WriteResult result;

        try
        {
            auto review = [](const std::vector<hbs::SourceChange>& changes)
            {
                printLine("");
                std::fflush(stdout);
                fmt::print(stderr, "[WARNING] Automatically accepting {} source change(s). "
                    "Keeping the bytes already read, which may span multiple revisions.\n", changes.size());
                for (const auto& change : changes)
                {
                    const bool removed = change.kind == hbs::SourceChange::Kind::Removed;
                    fmt::print(stderr, "  {}: {} ({})\n", removed ? "Removed" : "Modified", change.filename, change.reason);
                }
                return true;
            };
            result = hbs::writeArchive(args.output, layout, options, &observer, review);
        }
        catch (...)
        {
            // the message goes below the progress
            printLine("");
            printLine("");
            throw;
        }

        printLine("");
        printLine("");
        printLine("Compressed: {:0.1f} MB --> {:0.1f} MB ({:0.1f}%) in {:0.2f} seconds ({}-{}, {} MB/s)",
            result.bytes_in / double(MB),
            result.bytes_out / double(MB),
            result.bytes_out * 100.0 / std::max(u64(1), result.bytes_in),
            result.write_ms / 1000.0,
            compressor.name,
            args.level,
            result.bytes_in / (std::max(u64(1), result.write_ms) * 1024));
    }

    void printBanner()
    {
        printLine("");
        printLine("HBS Compression Tool version 0.5.6");
        printLine("Copyright (C) 2018-2026 Fapware, inc. All rights reserved.");
        printLine("");
    }

    void printCompressors()
    {
        printLine("Compression methods:");
        print("  ");
        const char* separator = "";
        for (const Compressor& compressor : getCompressors())
        {
            print("{}{}", separator, compressor.name);
            separator = " ";
        }
        printLine("");
        printLine("");
    }

    void configureParser(const CommandLine& commands, CompressArgs& args)
    {
        commands.usage("[options] <files...>");

        commands.option("--output", "output archive filename",
            [&](std::string_view value)
            {
                args.output = value;
            });

        commands.option("--method", "compression method (default: zstd)",
            [&](std::string_view value)
            {
                args.method = value;
            });

        commands.optionInt("--level", "compression level 0..10 (default: 6)",
            [&](int value)
            {
                args.level = value;
            });

        commands.flag("--store", "store incompressible data uncompressed",
            [&]()
            {
                args.store_threshold = 0;
            });

        commands.flag("--verbose", "verbose output",
            [&]()
            {
                args.verbose = true;
            });

        commands.flag("--developer", "print layout diagnostics and exit",
            [&]()
            {
                args.developer = true;
            });

        commands.positional([&](std::string_view token)
        {
            args.inputs.emplace_back(token);
        });
    }

// ------------------------------------------------------------------------------------------
// main
// ------------------------------------------------------------------------------------------

int main(int argc, const char* argv[])
{
    CompressArgs args;

    CommandLine commands(argc, argv);
    configureParser(commands, args);

    if (argc < 2)
    {
        printBanner();
        commands.printHelp();
        printCompressors();
        return 0;
    }

    if (!commands.parse())
    {
        return 1;
    }

    if (args.inputs.empty())
    {
        printLine("No input files or folders.");
        return 1;
    }

    try
    {
        compress(args);
    }
    catch (std::exception& e)
    {
        printLine("{}", e.what());
        return 1;
    }

    return 0;
}
