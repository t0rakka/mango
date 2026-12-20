/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <mango/mango.hpp>

using namespace mango;
using namespace mango::filesystem;

namespace
{

    // unit helpers
    constexpr u64 KB = 1 << 10;
    constexpr u64 MB = 1 << 20;
    constexpr u64 GB = 1 << 30;

    // configuration
    constexpr u64 large_block_size = 4 * MB;
    constexpr u64 small_file_max_size = 64 * KB;
    constexpr u64 small_block_size = 2 * MB;

    constexpr size_t store_threshold_default = 95; // percent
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

static
void alignPayload(OutputFileStream& output, u32 alignment)
{
    if (alignment <= 1)
        return;

    const u64 mask = u64(alignment) - 1;
    const u64 pad = (alignment - (output.offset() & mask)) & mask;
    if (pad == 0)
        return;

    std::vector<u8> zeros(size_t(pad), 0);
    output.write(zeros.data(), zeros.size());
}

static
void progress(u64 i, u64 N, int width)
{
    // fraction done
    double fraction = double(i + 1) / N;
    int filled = int(fraction * width);

    // {:=>{}}  = '=' fill, right-aligned, dynamic width (filled)
    // {: <{}}  = space fill, left-aligned, dynamic width (remainder)
    print("\r[{:=>{}}{: <{}}] {:5.1f}%\r", "", filled, "", width - filled, fraction * 100.0);
    std::fflush(stdout);
}

// ------------------------------------------------------------------------------------------
// indexing
// ------------------------------------------------------------------------------------------

struct State
{
    bool verbose { false };
    size_t total_bytes = 0;
    std::vector<FileInfo> files;
    std::vector<std::string> sources;
    std::vector<FileInfo> folders;
};

bool isCompressible(const std::string& filename, u64 size)
{
    if (Mapper::isCustomMapper(filename) || size > 2 * GB)
    {
        return false;
    }

    std::string extension = getExtension(filename);
    if (extension == ".jpg" || extension == ".jpeg" || extension == ".png")
    {
        return false;
    }

    return true;
}

void enumerate(const Path& path, const std::string& prefix, State& state, int depth)
{
    for (auto& node : path)
    {
        std::string filename = removePrefix(path.pathname() + node.name, prefix);

        // NOTE: Custom mappers appear twice in the index (file + "name/" container mount).
        // Store the container file only; skip the synthetic directory entry entirely.
        if (node.isDirectory())
        {
            if (node.isContainer())
            {
                continue;
            }

            if (state.verbose)
            {
                printLine(depth * 2, "+ {}", node.name);
            }

            enumerate(Path(path, node.name), prefix, state, depth + 1);
            state.folders.emplace_back(filename, 0, 0);
        }
        else
        {
            if (state.verbose)
            {
                printLine(depth * 2, "- {}", node.name);
            }

            state.files.emplace_back(filename, node.size, 0);
            state.sources.push_back(path.pathname() + node.name);
            state.total_bytes += node.size;
        }
    }
}

void addFile(State& state, const std::string& filename)
{
    const u64 size = getFileSize(filename);
    const std::string name(removePath(filename));

    state.files.emplace_back(name, size, 0);
    state.sources.push_back(filename);
    state.total_bytes += size;
}

void gatherInputs(State& state, const std::vector<std::string>& inputs)
{
    namespace fs = std::filesystem;

    for (const std::string& input : inputs)
    {
        const fs::path path(input);

        if (fs::is_directory(path))
        {
            std::string folder = input;
            if (!folder.empty() && folder.back() != '/')
            {
                folder += '/';
            }

            enumerate(Path(folder), folder, state, 0);
        }
        else if (fs::is_regular_file(path))
        {
            addFile(state, input);
        }
        else
        {
            MANGO_EXCEPTION("Not a file or directory: \"{}\".", input);
        }
    }
}

// ------------------------------------------------------------------------------------------
// compression
// ------------------------------------------------------------------------------------------

struct BlockMeta
{
    struct Source
    {
        std::string filename;
        u64 offset;
        u64 size;
    };

    u64 bytes { 0 };
    std::vector<Source> sources;

    bool store { false }; // store raw data as is, no compression
    bool written { false };

    size_t file_index { ~size_t(0) };
    u32 part_index { 0 };
    u32 part_count { 1 };

    void append(const Source& source)
    {
        sources.push_back(source);
        bytes += source.size;
    }
};

struct BlockManager
{
    std::vector<hbs::Block> blocks;
    std::vector<BlockMeta> meta;
    std::vector<hbs::File> files;

    void flush(BlockMeta& work)
    {
        if (!work.sources.empty())
        {
            blocks.push_back({});
            meta.push_back(work);
            work = BlockMeta();
        }
    }

    void segment(size_t file_index, u64 offset, u64 size)
    {
        const u32 block_index = u32(blocks.size());
        files[file_index].segments.push_back({ block_index, offset, size });
    }

    void segment(u64 offset, u64 size)
    {
        segment(files.size() - 1, offset, size);
    }

    u64 getTotalBytes() const
    {
        u64 total = 0;
        for (auto node : files)
        {
            total += node.size;
        }
        return total;
    }

    void appendStoreNoCompression(BlockMeta& work, const FileInfo& node)
    {
        segment(0, node.size);
        work.append({ node.name, 0, node.size });

        work.store = true;
        flush(work);

        hbs::Block& desc = blocks.back();
        const BlockMeta& stored = meta.back();
        desc.uncompressed = stored.bytes;
        desc.compressed = stored.bytes;
        desc.method = Compressor::NONE;
    }
};

struct FileGroup
{
    u32 part_count { 1 };
    u32 first_block_index { 0 };
    u32 completed { 0 };
    bool any_compressed { false };
    std::mutex mutex;
    std::vector<bool> pending_stored;
};

static
void readBlockSource(const BlockMeta& work, const std::unordered_map<std::string, std::string>& sources, Buffer& dest)
{
    u8* ptr = dest.data();

    for (const auto& segment : work.sources)
    {
        const auto iter = sources.find(segment.filename);
        if (iter == sources.end())
        {
            MANGO_EXCEPTION("Missing source for \"{}\".", segment.filename);
        }

        File file(iter->second);
        ConstMemory memory = ConstMemory(file).slice(segment.offset, segment.size);
        std::memcpy(ptr, memory.address, memory.size);
        ptr += memory.size;
    }
}

static
void printSmallFileBlockReport(const BlockManager& manager,
    const std::vector<size_t>& store_small_files)
{
    printLine("");
    printLine("=== Small file block layout (dev) ===");
    printLine("  small file max:  {:0.1f} KB", double(small_file_max_size) / KB);
    printLine("  merge block max: {:0.1f} MB", double(small_block_size) / MB);
    printLine("");

    size_t small_compressible_files = 0;
    u64 small_compressible_bytes = 0;
    u64 store_small_bytes = 0;

    for (size_t i = 0; i < manager.files.size(); ++i)
    {
        const auto& file = manager.files[i];
        if (file.size > small_file_max_size)
        {
            continue;
        }

        if (isCompressible(file.filename, file.size))
        {
            ++small_compressible_files;
            small_compressible_bytes += file.size;
        }
    }

    for (size_t file_index : store_small_files)
    {
        store_small_bytes += manager.files[file_index].size;
    }

    printLine("Small compressible files: {} ({:0.1f} MB)",
        small_compressible_files,
        small_compressible_bytes / double(MB));

    printLine("Small store-raw files:    {} ({:0.1f} MB, merged into 1 block at compress)",
        store_small_files.size(),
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

    for (size_t i = 0; i < manager.meta.size(); ++i)
    {
        const BlockMeta& block = manager.meta[i];
        const size_t count = block.sources.size();

        if (block.part_count > 1)
        {
            ++split_blocks;
            continue;
        }

        if (block.store)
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
            const u64 size = block.sources[0].size;

            if (size <= small_file_max_size && isCompressible(block.sources[0].filename, size))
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
            const BlockMeta& block = manager.meta[info.index];

            printLine("");
            printLine("  block {}: {:0.1f} KB, {} files",
                info.index,
                info.bytes / double(KB),
                info.file_count);

            for (const auto& source : block.sources)
            {
                printLine("    {:>7.1f}K  {}", source.size / double(KB), source.filename);
            }
        }
    }

    printLine("");
}

static
void compactBlocks(BlockManager& manager)
{
    std::vector<u32> remap(manager.blocks.size(), u32(-1));
    std::vector<hbs::Block> compact_blocks;
    std::vector<BlockMeta> compact_meta;

    for (size_t i = 0; i < manager.blocks.size(); ++i)
    {
        if (!manager.meta[i].written)
        {
            continue;
        }

        remap[i] = u32(compact_blocks.size());
        compact_blocks.push_back(manager.blocks[i]);
        compact_meta.push_back(manager.meta[i]);
    }

    for (auto& file : manager.files)
    {
        for (auto& segment : file.segments)
        {
            u32 block = segment.block;
            if (block >= remap.size() || remap[block] == u32(-1))
            {
                MANGO_EXCEPTION("[mango-compress] File \"{}\" references unwritten block {}.",
                    file.filename, block);
            }

            segment.block = remap[block];
        }
    }

    manager.blocks = std::move(compact_blocks);
    manager.meta = std::move(compact_meta);
}

static
void writeStoreNoCompression(const BlockMeta& work, const std::unordered_map<std::string, std::string>& sources, Stream& output)
{
    for (const auto& segment : work.sources)
    {
        const auto iter = sources.find(segment.filename);
        if (iter == sources.end())
        {
            MANGO_EXCEPTION("Missing source for \"{}\".", segment.filename);
        }

        File file(iter->second);
        output.write(file.data() + segment.offset, segment.size);
    }
}

void compress(State& state, const std::vector<std::string>& inputs, const std::string& archive, const std::string& compression, int level, size_t store_threshold, bool developer)
{
    Compressor compressor = getCompressor(compression);

    print("Scanning files to compress...");
    std::fflush(stdout);

    if (state.verbose)
    {
        printLine("");
    }

    u64 scan_time0 = Time::ms();

    gatherInputs(state, inputs);

    std::unordered_map<std::string, std::string> sources;
    sources.reserve(state.files.size());

    for (size_t i = 0; i < state.files.size(); ++i)
    {
        sources.emplace(state.files[i].name, state.sources[i]);
    }

    u64 scan_dt = Time::ms() - scan_time0;

    u64 total_files = state.files.size();
    if (!total_files)
    {
        printLine("[WARNING] Did not find anything to compress.");
        return;
    }

    replaceLine("Detected {} files ({:0.1f} MB) in {:0.2f} seconds",
        total_files,
        state.total_bytes / double(MB),
        scan_dt / 1000.0);

    // sort files by size
    std::sort(state.files.begin(), state.files.end(), [] (const FileInfo& a, const FileInfo& b)
    {
        return a.size > b.size;
    });

    BlockManager manager;
    BlockMeta work;
    std::vector<size_t> store_small_files;
    std::vector<std::unique_ptr<FileGroup>> file_groups;

    for (auto node : state.files)
    {
        manager.files.push_back({ node.name, node.size, 0 });
        file_groups.push_back(std::make_unique<FileGroup>());

        if (compressor.singleBlock)
        {
            manager.flush(work);
            if (!isCompressible(node.name, node.size))
                manager.appendStoreNoCompression(work, node);
            else
            {
                manager.segment(0, node.size);
                work.append({ node.name, 0, node.size });
                manager.flush(work);
            }
            continue;
        }

        if (!isCompressible(node.name, node.size))
        {
            if (node.size > small_file_max_size)
            {
                // one archive block per large file (mmap-friendly)
                manager.flush(work);
                manager.appendStoreNoCompression(work, node);
            }
            else
            {
                // defer to merged store-raw block; do not interrupt small compressible merge
                store_small_files.push_back(manager.files.size() - 1);
            }

            continue;
        }

        if (node.size > small_file_max_size)
        {
            if (node.size > large_block_size * 2)
            {
                size_t file_index = manager.files.size() - 1;
                u32 part_count = u32((node.size + large_block_size - 1) / large_block_size);

                FileGroup& group = *file_groups.back();
                group.part_count = part_count;
                group.first_block_index = u32(manager.blocks.size());
                group.pending_stored.resize(part_count, false);

                u32 part = 0;

                // split the file into multiple blocks
                for (u64 offset = 0; offset < node.size; offset += large_block_size)
                {
                    u64 size = std::min(large_block_size, node.size - offset);

                    work.file_index = file_index;
                    work.part_index = part++;
                    work.part_count = part_count;

                    manager.segment(offset, size);
                    work.append({ node.name, offset, size });
                    manager.flush(work);
                }
            }
            else
            {
                // compress the file as one block
                manager.segment(0, node.size);
                work.append({ node.name, 0, node.size });
                manager.flush(work);
            }
        }
        else
        {
            // merge small files into one block
            if (work.bytes >= small_block_size)
            {
                manager.flush(work);
            }

            manager.segment(work.bytes, node.size);
            work.append({ node.name, 0, node.size });
        }
    }

    manager.flush(work);

    if (!store_small_files.empty())
    {
        BlockMeta raw;
        raw.store = true;

        const u32 block_index = u32(manager.blocks.size());
        u64 offset = 0;

        for (size_t file_index : store_small_files)
        {
            const auto& file = manager.files[file_index];
            manager.files[file_index].segments.push_back({ block_index, offset, file.size });
            raw.append({ file.filename, 0, file.size });
            offset += file.size;
        }

        manager.blocks.push_back({});
        manager.meta.push_back(raw);
    }

    if (developer)
    {
        printSmallFileBlockReport(manager, store_small_files);
        return;
    }

    // compute checksums

    u64 checksum_time0 = Time::ms();

    ConcurrentQueue q;

    const u64 totalBytes = manager.getTotalBytes();
    std::atomic<u64> counterBytes { 0 };

    for (size_t i = 0; i < manager.files.size(); ++i)
    {
        q.enqueue([&, i] ()
        {
            auto& node = manager.files[i];
            File file(sources.at(node.filename));
            ConstMemory memory = file;

            constexpr size_t chunk_size = 64 * MB;

            u32 crc = 0;

            for (size_t offset = 0; offset < file.size(); offset += chunk_size)
            {
                size_t size = std::min(chunk_size, memory.size - offset);
                crc = crc32c(crc, memory.slice(offset, size));
                counterBytes += size;
            }

            node.checksum = crc;
        });
    }

    while (counterBytes < totalBytes)
    {
        progress(counterBytes, totalBytes, 42);
        mango::Sleep::ms(120);
    }

    q.wait();

    u64 checksum_time1 = Time::ms();
    u64 checksum_dt = checksum_time1 - checksum_time0;

    replaceLine("Calculated checksum for {:0.1f} MB in {:0.2f} seconds ({} MB/s)",
        totalBytes / double(MB),
        checksum_dt / 1000.0,
        totalBytes / (std::max(u64(1), checksum_dt) * 1024));
    printLine("");

    // create output stream

    OutputFileStream output(archive);
    LittleEndianStream str = output;

    // write identifier

    str.write32(filesystem::HBS_MAGIC0);

    // compress

    std::mutex mutex; // write serialization mutex

    u64 compress_time0 = Time::ms();

    auto commit_block = [&](size_t block_index, const u8* data, u64 size, u32 method, char glyph)
    {
        std::unique_lock<std::mutex> write_lock(mutex);

        hbs::Block& desc = manager.blocks[block_index];
        BlockMeta& block = manager.meta[block_index];

        alignPayload(output, compressor.alignment);
        desc.offset = output.offset();
        desc.uncompressed = block.bytes;
        desc.compressed = size;
        desc.method = method;
        output.write(data, size);
        block.written = true;

        print("{}", glyph);
        std::fflush(stdout);
    };

    auto commit_stored_block = [&](size_t block_index, char glyph)
    {
        std::unique_lock<std::mutex> write_lock(mutex);

        hbs::Block& desc = manager.blocks[block_index];
        BlockMeta& block = manager.meta[block_index];

        alignPayload(output, compressor.alignment);
        desc.offset = output.offset();
        desc.uncompressed = block.bytes;
        desc.compressed = block.bytes;
        desc.method = Compressor::NONE;
        writeStoreNoCompression(block, sources, output);
        block.written = true;

        print("{}", glyph);
        std::fflush(stdout);
    };

    auto flush_pending_stored = [&](FileGroup& group)
    {
        for (u32 i = 0; i < group.part_count; ++i)
        {
            if (!group.pending_stored[i])
            {
                continue;
            }

            commit_stored_block(group.first_block_index + i, 's');
            group.pending_stored[i] = false;
        }
    };

    auto fuse_stored_file = [&](FileGroup& group, size_t file_index)
    {
        hbs::Block& desc = manager.blocks[group.first_block_index];
        const u64 file_size = manager.files[file_index].size;

        {
            std::unique_lock<std::mutex> write_lock(mutex);

            alignPayload(output, compressor.alignment);
            desc.offset = output.offset();
            desc.uncompressed = file_size;
            desc.compressed = file_size;
            desc.method = Compressor::NONE;

            for (u32 i = 0; i < group.part_count; ++i)
            {
                writeStoreNoCompression(manager.meta[group.first_block_index + i], sources, output);
                print("s");
                std::fflush(stdout);
            }

            manager.meta[group.first_block_index].written = true;
        }

        for (u32 i = 1; i < group.part_count; ++i)
        {
            manager.meta[group.first_block_index + i].written = false;
            group.pending_stored[i] = false;
        }

        group.pending_stored[0] = false;

        manager.files[file_index].segments.clear();
        manager.files[file_index].segments.push_back({ group.first_block_index, 0, file_size });
    };

    for (size_t block_index = 0; block_index < manager.blocks.size(); ++block_index)
    {
        q.enqueue([&, block_index] ()
        {
            BlockMeta& block = manager.meta[block_index];

            if (block.store)
            {
                std::unique_lock<std::mutex> write_lock(mutex);

                hbs::Block& desc = manager.blocks[block_index];

                alignPayload(output, compressor.alignment);
                desc.offset = output.offset();
                desc.uncompressed = block.bytes;
                desc.compressed = block.bytes;
                desc.method = Compressor::NONE;

                writeStoreNoCompression(block, sources, output);
                block.written = true;

                print("s");
                std::fflush(stdout);
            }
            else
            {
                auto data = std::make_unique<Buffer>(block.bytes);
                readBlockSource(block, sources, *data);

                Memory uncompressed = *data;

                Memory compressed;
                Buffer dest;

                print(".");
                std::fflush(stdout);

                if (store_threshold > 0)
                {
                    size_t bound = compressor.bound(uncompressed.size);
                    dest.reset(bound);

                    compressed.size = compressor.compress(dest, uncompressed, level);
                    compressed.address = dest.data();
                }
                else
                {
                    compressed.address = data->data();
                    compressed.size = data->size();
                }

                const bool store = compressed.size > uncompressed.size * store_threshold / 100;
                const bool split_file = block.part_count > 1 && block.file_index != ~size_t(0);

                if (!split_file)
                {
                    if (store)
                    {
                        commit_stored_block(block_index, '+');
                    }
                    else
                    {
                        commit_block(block_index, compressed.address, compressed.size, compressor.method, '+');
                    }
                }
                else
                {
                    FileGroup& group = *file_groups[block.file_index];

                    if (!store)
                    {
                        {
                            std::lock_guard<std::mutex> lock(group.mutex);

                            if (!group.any_compressed)
                            {
                                group.any_compressed = true;
                                flush_pending_stored(group);
                            }
                        }

                        commit_block(block_index, compressed.address, compressed.size, compressor.method, '+');
                    }
                    else
                    {
                        std::lock_guard<std::mutex> lock(group.mutex);

                        if (group.any_compressed)
                        {
                            commit_stored_block(block_index, '+');
                        }
                        else
                        {
                            group.pending_stored[block.part_index] = true;

                            if (++group.completed == group.part_count)
                            {
                                fuse_stored_file(group, block.file_index);
                            }
                        }
                    }
                }
            }
        });
    }

    // synchronize
    q.wait();

    BlockMeta folder_work;

    for (auto node : state.folders)
    {
        manager.files.push_back({ node.name, 0 });
        folder_work.append({ node.name, 0, 0 });
    }

    if (!folder_work.sources.empty())
    {
        folder_work.written = true;
        manager.flush(folder_work);

        hbs::Block& folder_desc = manager.blocks.back();
        folder_desc.method = Compressor::NONE;
        alignPayload(output, compressor.alignment);
        folder_desc.offset = output.offset();
        folder_desc.compressed = 0;
        folder_desc.uncompressed = 0;
    }

    compactBlocks(manager);

    u64 compress_time1 = Time::ms();
    u64 compress_dt = compress_time1 - compress_time0;

    u64 total_compressed_bytes = output.offset();

    printLine("");
    printLine("");
    printLine("Compressed: {:0.1f} MB --> {:0.1f} MB ({:0.1f}%) in {:0.2f} seconds ({}-{}, {} MB/s)",
        state.total_bytes / double(MB),
        total_compressed_bytes / double(MB),
        total_compressed_bytes * 100.0 / state.total_bytes,
        double(compress_dt / 1000.0),
        compressor.name,
        level,
        state.total_bytes / (std::max(u64(1), compress_dt) * 1024));

    // write block data

    u64 block_data_offset = output.offset();
    hbs::writeBlockArray(str, manager.blocks);

    // write file data

    u64 file_data_offset = output.offset();
    hbs::writeFileArray(str, manager.files);

    // write index

    hbs::writeIndex(str, block_data_offset, file_data_offset);
}

    struct CompressArgs
    {
        std::vector<std::string> inputs;
        std::string output = "result.hbs";
        std::string method = "zstd";
        int level = 6;
        size_t store_threshold = store_threshold_default;
        bool developer = false;
        bool verbose = false;
    };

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

    State state;
    state.verbose = args.verbose;

    try
    {
        compress(state, args.inputs, args.output, args.method, args.level, args.store_threshold, args.developer);
    }
    catch (Exception& e)
    {
        printLine("{}", e.what());
        return 1;
    }

    return 0;
}
