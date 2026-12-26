/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <functional>
#include <string>
#include <vector>
#include <mango/core/configure.hpp>
#include <mango/core/stream.hpp>
#include <mango/core/bits.hpp>

namespace mango::filesystem
{

    // ----------------------------------------------------------------------------
    // HBS format
    // ----------------------------------------------------------------------------

    /*

    --------------------------------------------------------------------------
    File Format Types:
    --------------------------------------------------------------------------

    Type[]:
        u32         count
        Type        data[count]

    Block:
        u64         offset
        u64         compressed
        u64         uncompressed
        u32         compression method
        u32         CRC32C of stored block bytes (1.1+)

    Segment:
        u32         block index
        u64         offset
        u64         size

    File:
        char[]      filename
        u64         size
        u32         checksum
        Segment[]   segments

    --------------------------------------------------------------------------
    File Format Structure:
    --------------------------------------------------------------------------

    Compressed block data:
        u32         magic: hbs0
        u8[]        data     <-- written by the compressor, a raw binary blob w/o specific size or structure

    Block Info Array:
        u32         magic: hbs1
        u32         version
        block[]     blocks

    File Info Array:
        u32         magic: hbs2
        u32         version
        u64         compressed size (file array)
        u64         uncmpressed size (file array)
        File[]      files (compressed with zstd)

    Index:
        u32         CRC32C of everything preceding the tables, including padding (1.1+)
        u32         CRC32C of both tables and footer excluding this field (1.1+)
        u32         magic: hbs4 (hbs3 in 1.0)
        u32         version
        u64         offset to block info array
        u64         offset to file info array
    */

    // major = high byte, minor = low byte (1.0 -> 0x0100)
    // Freeze each wire version. Keep the final 24-byte locator at EOF and add
    // explicit reader cases before enabling a new writer. Never guess a layout.
    constexpr u32 HBS_VERSION_1_0 = 0x0100;
    constexpr u32 HBS_VERSION_1_1 = 0x0101;
    constexpr u32 HBS_VERSION = HBS_VERSION_1_1;

    enum : u32
    {
        HBS_MAGIC0 = u32_mask('h', 'b', 's', '0'),
        HBS_MAGIC1 = u32_mask('h', 'b', 's', '1'),
        HBS_MAGIC2 = u32_mask('h', 'b', 's', '2'),
        HBS_MAGIC3 = u32_mask('h', 'b', 's', '3'),
        HBS_MAGIC4 = u32_mask('h', 'b', 's', '4'),
    };

    namespace hbs
    {
        struct Block
        {
            u64 offset;
            u64 compressed;
            u64 uncompressed;
            u32 method;
            u32 checksum = 0;
        };

        struct File
        {
            struct Segment
            {
                u32 block;
                u64 offset;
                u64 size;
            };

            std::string filename;
            u64 size;
            u32 checksum;
            std::vector<Segment> segments;
        };

        void writeBlockArray(LittleEndianStream& output, const std::vector<Block>& blocks);
        void writeFileArray(LittleEndianStream& output, const std::vector<File>& files);
        void writeIndex(LittleEndianStream& output, u64 block_offset, u64 file_offset,
                        ConstMemory tables, u32 payload_crc);

        std::vector<Block> readBlockArray(ConstMemory memory);
        std::vector<File> readFileArray(ConstMemory memory);
        std::vector<File> readFileArray(ConstMemory memory, const std::function<void(u64, u64)>& callback);
    }

} // namespace mango::filesystem

namespace mango::filesystem::hbs
{

    // ----------------------------------------------------------------------------
    // reader
    // ----------------------------------------------------------------------------

    // Verify and extract archives. Use Path and File to access individual files.
    //
    //     File file("photos.hbs");
    //     hbs::Archive archive = hbs::readArchive(file);
    //     hbs::ReadResult result = hbs::extractArchive(archive, "/data/photos");
    //     if (!result.errors.empty()) ...

    struct Archive
    {
        ConstMemory memory;        // must stay valid as long as the archive is used
        std::vector<Block> blocks;
        std::vector<File> files;   // folders do not have segments
        u64 index_bytes = 0;
        u32 version = HBS_VERSION_1_0;
        u32 payload_crc = 0;

        bool supportsStoredVerification() const { return version == HBS_VERSION_1_1; }
    };

    // Reads the index. Throws if it is not valid: the functions below can trust the archive.
    Archive readArchive(ConstMemory memory, const std::function<void(u64, u64)>& callback = {});

    struct ReadResult
    {
        struct Error
        {
            size_t file;  // index to Archive::files
            u32 checksum; // checksum of the data, zero when it could not be decompressed
        };

        std::vector<Error> errors; // files with incorrect contents
        u64 files = 0;
        u64 folders = 0;
        u64 bytes = 0;
        u64 read_ms = 0;
    };

    // All methods are optional and must not throw.
    class ReadObserver
    {
    public:
        virtual ~ReadObserver() = default;

        // Called periodically from the thread that called extractArchive() or verifyArchive()
        virtual void onUpdate(u64 bytes, u64 total_bytes) { (void) bytes; (void) total_bytes; }

        // Called from worker threads, concurrently. "block" is index to Archive::blocks.
        // onTaskBegin() and onTaskEnd() are a pair in the same thread, onBlock() is called
        // between them when the block is completed.
        virtual void onTaskBegin(size_t block) { (void) block; }
        virtual void onTaskEnd(size_t block) { (void) block; }
        virtual void onBlock(size_t block) { (void) block; }

        // Called from any thread. The functions throw after this returns true.
        virtual bool isCancelled() const { return false; }
    };

    struct ReadOptions
    {
        bool checksum = true; // compare the checksums of the extracted files
    };

    // Files with incorrect contents are in ReadResult::errors. Throws mango::Exception on
    // other failures (for example, when writing fails) or cancel; the files which have been
    // extracted are not removed.
    ReadResult extractArchive(const Archive& archive, const std::string& destination,
                              const ReadOptions& options = {}, ReadObserver* observer = nullptr);

    ReadResult verifyArchive(const Archive& archive, ReadObserver* observer = nullptr);

    struct StoredResult
    {
        bool payload_match = false;
        std::vector<size_t> damaged_blocks; // indices into Archive::blocks
        std::vector<size_t> affected_files; // files referencing at least one damaged block

        bool passed() const { return payload_match && damaged_blocks.empty(); }
    };

    // Use a freshly read Archive so its index has been validated. Checks stored
    // bytes and alignment gaps without reconstructing files. Progress counts
    // archive bytes. A large block can have multiple concurrent task pairs
    // but receives just one onBlock notification.
    StoredResult verifyStoredArchive(const Archive& archive, ReadObserver* observer = nullptr);

    // ----------------------------------------------------------------------------
    // writer
    // ----------------------------------------------------------------------------

    // Any tool that wants to create .hbs archives can use this: the minimal use is one call.
    //
    //     hbs::writeArchive("photos.hbs", { "/data/photos" });
    //
    // Progress, statistics and cancellation go through hbs::WriteObserver. The individual
    // steps (gatherInputs, planLayout, writeArchive) are public for tools which want to
    // inspect or modify the result of a step before the next one.

    // Files larger than split_block_size * 2 are split into split_block_size blocks.
    // Files up to small_file_size are merged into shared blocks of about merge_block_size.
    constexpr u64 split_block_size = u64(4) << 20;
    constexpr u64 small_file_size = u64(64) << 10;
    constexpr u64 merge_block_size = u64(2) << 20;

    // Larger files are always stored; a compressed block is processed in memory.
    constexpr u64 max_compressed_file_size = u64(2) << 30;

    // inputs

    struct InputFile
    {
        std::string name;   // name in the archive
        std::string source; // filename the data is read from
        u64 size = 0;
    };

    struct Inputs
    {
        std::vector<InputFile> files;
        std::vector<std::string> folders;
        u64 bytes = 0;
    };

    // current / total are the progress inside the folder being indexed, or
    // files found so far / 0 when the total is not known.
    using GatherCallback = std::function<void(const Inputs& inputs, u64 current, u64 total)>;

    // Paths are files or folders. Names in the archive are relative to each folder.
    Inputs gatherInputs(const std::vector<std::string>& paths, const GatherCallback& callback = {});

    // options

    // Containers, .jpg and .png
    bool isStoredByDefault(const std::string& filename, u64 size);

    struct SourceChange
    {
        enum class Kind { Modified, Removed };
        std::string filename;
        Kind kind;
        // Observations from the final metadata check. Equal sizes do not imply equal contents.
        std::string reason;
    };

    // Called on the writing thread only when all reads succeeded but sources
    // changed. Accepting keeps the bytes read, potentially from mixed revisions.
    using ChangeReview = std::function<bool(const std::vector<SourceChange>&)>;

    struct WriteOptions
    {
        std::string method = "zstd";
        int level = -1; // Compressor::levels().balanced. Zstd 0 and none store raw bytes.

        // A block is stored when it compresses to more than this percentage of
        // the original size. Zero stores everything. For split files the same
        // target is applied to total savings while pending compressed parts fit
        // in a shared 64 MiB budget per writer. Otherwise fall back to per-block decisions.
        size_t store_threshold = 95;

        // Selects files which are stored without trying to compress them.
        std::function<bool(const std::string& filename, u64 size)> isStored = isStoredByDefault;

        // If set, read back the closed partial file before publishing it. Return
        // false to cancel. Progress includes the header, padding and index.
        std::function<bool(u64 done, u64 total)> verifyWrite;
    };

    // layout

    struct LayoutBlock
    {
        enum class Kind
        {
            Single, // one file
            Split,  // one part of a large file
            Merged, // small files
            Stored, // one or more files, not compressed
        };

        struct Source
        {
            size_t file; // index to Layout::files
            u64 offset;
            u64 size;
        };

        Kind kind = Kind::Single;
        u64 bytes = 0;
        std::vector<Source> sources;
        u32 part_index = 0;
        u32 part_count = 1;
    };

    struct Layout
    {
        std::vector<InputFile> files; // largest first
        std::vector<std::string> folders;
        std::vector<LayoutBlock> blocks;
        u64 bytes = 0;
    };

    Layout planLayout(Inputs inputs, const WriteOptions& options = {});

    // observer

    // All methods are optional and must not throw.
    class WriteObserver
    {
    public:
        enum class Phase
        {
            Gather,
            Plan,
            Write,
            Index,
        };

        enum class Stage
        {
            Read,
            Compress,
            Write,
            Wait, // part of a split file, waiting for the other parts
        };

        enum class Result
        {
            Compressed,
            Stored,
            Fused, // part of a split file, stored in the block of the first part
        };

        virtual ~WriteObserver() = default;

        // Called from the thread that called writeArchive(). The layout is valid until it returns.
        virtual void onPhase(Phase phase) { (void) phase; }
        virtual void onGather(const Inputs& inputs, u64 current, u64 total) { (void) inputs; (void) current; (void) total; }
        virtual void onLayout(const Layout& layout) { (void) layout; }
        virtual void onUpdate() {} // periodically in Phase::Write

        // Called from worker threads, concurrently. "block" is index to Layout::blocks.
        // onTaskBegin() and onTaskEnd() are a pair in the same thread. onBlock() is called
        // once for every block, but NOT always from the task of that block: parts of a
        // split file can be resolved by the task of another part.
        virtual void onTaskBegin(size_t block) { (void) block; }
        virtual void onTaskEnd(size_t block) { (void) block; }
        virtual void onStage(size_t block, Stage stage) { (void) block; (void) stage; }
        virtual void onBlock(size_t block, u64 uncompressed, u64 compressed, Result result)
        {
            (void) block; (void) uncompressed; (void) compressed; (void) result;
        }

        // Called from any thread. writeArchive() throws after this returns true.
        virtual bool isCancelled() const { return false; }

        // Cumulative input and payload bytes committed so far, excluding padding
        // and index. Large raw and fused blocks report partial progress before
        // onBlock. Serialized under the write lock: keep this callback short.
        virtual void onWriteProgress(u64 input, u64 payload) { (void) input; (void) payload; }
    };

    // Optional live throughput, separate from committed bytes. Workers report
    // deltas concurrently, once per input byte even if a split file is fused.
    class InputObserver : public WriteObserver
    {
    public:
        virtual void onInput(u64 bytes) = 0;
    };

    // write

    struct WriteResult
    {
        u64 files = 0;
        u64 folders = 0;
        u64 blocks = 0;     // blocks in the archive, after fusing
        u64 bytes_in = 0;
        u64 bytes_out = 0;  // archive size
        u64 gather_ms = 0;
        u64 write_ms = 0;   // read + checksum + compress + write
        u32 archive_crc = 0; // expected CRC32C of the complete serialized archive
    };

    // Writes to "<archive>.partial", which is renamed when complete. Throws mango::Exception on
    // failure or cancel; the incomplete file is removed and an existing archive is not modified.
    //
    // Unless a ChangeReview approves the final check, it is an error if any of the files is removed or modified
    // before all of them have been read. Files which are added meanwhile are not archived.
    WriteResult writeArchive(const std::string& archive, const Layout& layout,
                             const WriteOptions& options = {}, WriteObserver* observer = nullptr);
    WriteResult writeArchive(const std::string& archive, const Layout& layout,
                             const WriteOptions& options, WriteObserver* observer,
                             const ChangeReview& review);

    WriteResult writeArchive(const std::string& archive, const std::vector<std::string>& paths,
                             const WriteOptions& options = {}, WriteObserver* observer = nullptr);
    WriteResult writeArchive(const std::string& archive, const std::vector<std::string>& paths,
                             const WriteOptions& options, WriteObserver* observer,
                             const ChangeReview& review);

} // namespace mango::filesystem::hbs
