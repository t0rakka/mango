/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_set>
#include <mango/mango.hpp>
#include <mango/filesystem/hbs.hpp>

namespace mango::filesystem::hbs
{

    // ----------------------------------------------------------------------------
    // HBS format
    // ----------------------------------------------------------------------------

    namespace
    {
        std::vector<File> readFileRecords(ConstMemory memory, const std::function<void(u64, u64)>& callback)
        {
            LittleEndianConstPointer p = memory.address;
            const u8* end = memory.address + memory.size;

            auto require = [&] (u64 bytes)
            {
                const u8* current = p;
                if (bytes > u64(end - current))
                    MANGO_EXCEPTION("[hbs] Incorrect file array.");
            };

            constexpr u64 min_record_size = 20;
            constexpr u64 segment_size = 20;

            require(sizeof(u32));
            u32 count = p.read32();
            require(count * min_record_size);

            std::vector<File> files;
            files.reserve(count);

            if (callback)
                callback(0, count);

            for (u32 i = 0; i < count; ++i)
            {
                File file;

                require(sizeof(u32));
                u32 length = p.read32();
                require(length + min_record_size - sizeof(u32));
                const u8* ptr = p;
                file.filename.assign(reinterpret_cast<const char*>(ptr), length);
                p += length;

                file.size = p.read64();
                file.checksum = p.read32();

                u32 num_segments = p.read32();
                require(num_segments * segment_size);
                file.segments.reserve(num_segments);

                for (u32 j = 0; j < num_segments; ++j)
                {
                    File::Segment segment;
                    segment.block = p.read32();
                    segment.offset = p.read64();
                    segment.size = p.read64();
                    file.segments.push_back(segment);
                }

                files.push_back(std::move(file));
                if (callback)
                    callback(i + 1, count);
            }

            return files;
        }

    } // namespace

    void writeBlockArray(LittleEndianStream& output, const std::vector<Block>& blocks)
    {
        u32 count = u32(blocks.size());

        output.write32(filesystem::HBS_MAGIC1);
        output.write32(filesystem::HBS_VERSION);
        output.write32(count);
    
        for (auto &block : blocks)
        {
            output.write64(block.offset);
            output.write64(block.compressed);
            output.write64(block.uncompressed);
            output.write32(block.method);
            output.write32(block.checksum);
        }
    }

    void writeFileArray(LittleEndianStream& output, const std::vector<File>& files)
    {
        // write file data into temporary buffer

        MemoryStream temp;
        LittleEndianStream stream = temp;

        u32 count = u32(files.size());
        stream.write32(count);

        for (auto &file : files)
        {
            const std::string& filename = file.filename;
            u32 length = u32(filename.length());

            stream.write32(length);
            stream.write(filename.c_str(), length);

            stream.write64(file.size);
            stream.write32(file.checksum);
            stream.write32(u32(file.segments.size()));

            for (auto &segment : file.segments)
            {
                stream.write32(segment.block);
                stream.write64(segment.offset);
                stream.write64(segment.size);
            }
        }

        // compress the temporary buffer

        size_t bound = zstd::bound(temp.size());
        Buffer compressed(bound);

        CompressionStatus status = zstd::compress(compressed, temp, 8);
        if (!status)
        {
            MANGO_EXCEPTION("[hbs] {}", status.info);
        }

        // write compressed buffer

        output.write32(filesystem::HBS_MAGIC2);
        output.write32(filesystem::HBS_VERSION);

        output.write64(u64(status.size)); // compressed size
        output.write64(u64(temp.size())); // uncompressed size
        output.write(compressed, status.size);
    }

    void writeIndex(LittleEndianStream& output, u64 block_offset, u64 file_offset,
                    ConstMemory tables, u32 payload_crc)
    {
        // Keep the locator at EOF. Legacy readers check its magic before offsets.
        u8 footer[32];
        LittleEndianPointer p = footer;
        p.write32(payload_crc);
        p.write32(0);
        p.write32(filesystem::HBS_MAGIC4);
        p.write32(filesystem::HBS_VERSION);
        p.write64(block_offset);
        p.write64(file_offset);
        u32 crc = crc32c(0, tables);
        crc = crc32c(crc, ConstMemory(footer, 4));
        crc = crc32c(crc, ConstMemory(footer + 8, 24));
        littleEndian::ustore32(footer + 4, crc);
        output.write(footer, sizeof(footer));
    }

    struct WireFormat
    {
        u32 magic;
        u64 footer_size;
        u64 block_stride;
        bool checksums;
    };

    static WireFormat wireFormat(u32 version)
    {
        switch (version)
        {
            case HBS_VERSION_1_0: return { HBS_MAGIC3, 24, 28, false };
            case HBS_VERSION_1_1: return { HBS_MAGIC4, 32, 32, true };
            default: MANGO_EXCEPTION("[hbs] Unsupported version {:#x}.", version);
        }
    }

    std::vector<Block> readBlockArray(ConstMemory memory)
    {
        if (memory.size < 12)
            MANGO_EXCEPTION("[hbs] Truncated table.");
        LittleEndianConstPointer p = memory.address;

        u32 magic1 = p.read32();
        if (magic1 != filesystem::HBS_MAGIC1)
        {
            MANGO_EXCEPTION("[hbs] Incorrect block identifier ({:#x}).", magic1);
        }

        u32 version = p.read32();
        const auto format = wireFormat(version);

        u32 count = p.read32();

        constexpr u64 header_size = 12;
        if (memory.size != header_size + count * format.block_stride)
        {
            MANGO_EXCEPTION("[hbs] Incorrect block array size.");
        }

        std::vector<Block> blocks;
        blocks.reserve(count);

        for (u32 i = 0; i < count; ++i)
        {
            Block block;
            block.offset = p.read64();
            block.compressed = p.read64();
            block.uncompressed = p.read64();
            block.method = p.read32();
            if (format.checksums)
                block.checksum = p.read32();
            blocks.push_back(block);
        }

        return blocks;
    }

    std::vector<File> readFileArray(ConstMemory memory)
    {
        return readFileArray(memory, {});
    }

    std::vector<File> readFileArray(ConstMemory memory, const std::function<void(u64, u64)>& callback)
    {
        if (memory.size < 24)
            MANGO_EXCEPTION("[hbs] Truncated table.");
        LittleEndianConstPointer p = memory.address;

        u32 magic2 = p.read32();
        if (magic2 != filesystem::HBS_MAGIC2)
        {
            MANGO_EXCEPTION("[hbs] Incorrect file identifier ({:#x}).", magic2);
        }

        u32 version = p.read32();
        wireFormat(version);

        u64 compressed = p.read64();
        u64 uncompressed = p.read64();

        constexpr u64 header_size = 24;
        if (memory.size < header_size || compressed != memory.size - header_size)
        {
            MANGO_EXCEPTION("[hbs] Incorrect file array size.");
        }

        ConstMemory source(p, compressed);
        Buffer temp(uncompressed);

        CompressionStatus status = zstd::decompress(temp, source);
        if (!status || status.size != uncompressed)
        {
            MANGO_EXCEPTION("[hbs] Incorrect compressed file array.");
        }

        return readFileRecords(temp, callback);
    }

    // ----------------------------------------------------------------------------
    // helpers for reader and writer
    // ----------------------------------------------------------------------------

    namespace
    {

        // Checksum in pieces which stay in the cache. This is also below the size
        // where crc32c() starts to use more threads; the callers are already parallel.
        constexpr u64 checksum_chunk_size = u64(256) << 10;

        constexpr u64 write_chunk_size = u64(4) << 20;

        // Regular-file read() cannot be aborted from another thread. Keep each
        // request small so a cancel is observed at the next chunk boundary.
        constexpr u64 cancel_io_chunk_size = checksum_chunk_size;

        u32 checksum(u32 crc, const u8* data, u64 size)
        {
            while (size > 0)
            {
                const u64 bytes = std::min(size, checksum_chunk_size);
                crc = crc32c(crc, ConstMemory(data, size_t(bytes)));
                data += bytes;
                size -= bytes;
            }

            return crc;
        }

        // Calls task(index) from the thread pool and update() periodically from this thread. When
        // a task throws, stop is set and the exception is thrown from here: the tasks should return
        // early when stop is set.
        template <typename Task, typename Update>
        void runTasks(const char* name, size_t count, std::atomic<bool>& stop, Task task, Update update)
        {
            std::atomic<size_t> tasks_done { 0 };
            std::mutex mutex;
            std::exception_ptr error;

            {
                ConcurrentQueue q(name);

                for (size_t i = 0; i < count; ++i)
                {
                    q.enqueue([&, i]
                    {
                        try
                        {
                            task(i);
                        }
                        catch (...)
                        {
                            std::lock_guard<std::mutex> lock(mutex);
                            if (!error)
                                error = std::current_exception();
                            stop = true;
                        }

                        ++tasks_done;
                    });
                }

                for (u32 tick = 0; tasks_done < count; ++tick)
                {
                    if (tick % 4 == 0)
                        update();

                    // Participate in the work. This is required for progress when called from
                    // a ThreadPool task, or when the pool does not have any workers.
                    q.steal();
                    Sleep::ms(10);
                }

                q.wait();
            }

            if (error)
                std::rethrow_exception(error);
        }

    } // namespace

    // ----------------------------------------------------------------------------
    // reader
    // ----------------------------------------------------------------------------

    namespace
    {

        constexpr u64 index_size = 24;

        // Segment is either a whole block, which is a part of the file, or a part of a block
        // which is shared with other files. The offset has different meaning in these cases.
        struct SegmentRange
        {
            u64 file_offset = 0;
            u64 block_offset = 0;

            SegmentRange(const File& file, const File::Segment& segment, const Block& block)
            {
                if (file.segments.size() > 1 || segment.size == block.uncompressed)
                    file_offset = segment.offset;
                else
                    block_offset = segment.offset;
            }
        };

        // Filenames are UTF-8. Constructing std::filesystem::path from std::string would decode them
        // with the active code page on Windows: use the same conversion as File and FileStream do, so
        // that every operation is for the same file.
        std::filesystem::path toNativePath(const std::string& filename)
        {
#if defined(MANGO_PLATFORM_WINDOWS)
            return std::filesystem::path(u16_fromBytes(filename));
#else
            return std::filesystem::path(filename);
#endif
        }

        // Filenames from the caller. The conversion drops malformed bytes, which would silently
        // be some other file. Other platforms do not have encoding for the filenames.
        void requireValidFilename(const std::string& filename)
        {
#if defined(MANGO_PLATFORM_WINDOWS)
            if (!is_utf8(filename))
                MANGO_EXCEPTION("[hbs] Filename \"{}\" is not valid UTF-8.", filename);
#else
            MANGO_UNREFERENCED(filename);
#endif
        }

        bool isNotFound(const std::error_code& error)
        {
#if defined(MANGO_PLATFORM_WINDOWS)
            // The generic condition can also cover invalid names and unreachable network paths
            return error == std::error_code(ERROR_FILE_NOT_FOUND, std::system_category()) ||
                   error == std::error_code(ERROR_PATH_NOT_FOUND, std::system_category());
#else
            return error == std::errc::no_such_file_or_directory ||
                   error == std::errc::not_a_directory;
#endif
        }

        std::string getErrorMessage(const std::error_code& error)
        {
            std::string message = error.message();

#if defined(MANGO_PLATFORM_WINDOWS)
            // The system messages are localized and encoded with the active code page
            const int length = int(message.length());
            const int count = ::MultiByteToWideChar(CP_ACP, 0, message.data(), length, nullptr, 0);
            if (count > 0)
            {
                std::wstring temp(size_t(count), 0);
                ::MultiByteToWideChar(CP_ACP, 0, message.data(), length, temp.data(), count);
                message = u16_toBytes(temp);
            }
#endif

            return fmt::format("{} (error {})", message, error.value());
        }

        void createFolder(const std::string& folder)
        {
            std::error_code error;
            std::filesystem::create_directories(toNativePath(folder), error);
            if (error)
                MANGO_EXCEPTION("[hbs] Creating folder \"{}\" failed: {}", folder, getErrorMessage(error));
        }

        // The files must be inside the destination folder. This must inspect the native path: the
        // conversion can change what the name means.
        bool isSafeFilename(const std::string& filename)
        {
            const std::filesystem::path path = toNativePath(filename);
            if (path.empty() || path.has_root_path())
                return false;

            return std::none_of(path.begin(), path.end(), [] (const std::filesystem::path& name)
            {
                return name == "..";
            });
        }

        struct ReadTaskScope
        {
            ReadObserver& observer;
            size_t block;

            ReadTaskScope(ReadObserver& observer, size_t block)
                : observer(observer)
                , block(block)
            {
                observer.onTaskBegin(block);
            }

            ~ReadTaskScope()
            {
                observer.onTaskEnd(block);
            }
        };

        // Logical order may differ from physical write order. Reuse block
        // checksums and read only the header and padding from the mapping.
        bool payloadMatches(const Archive& archive, const std::vector<u32>* actual,
                            ReadObserver& observer)
        {
            std::vector<size_t> ordered;
            ordered.reserve(archive.blocks.size());
            for (size_t i = 0; i < archive.blocks.size(); ++i)
                if (archive.blocks[i].compressed)
                    ordered.push_back(i);
            std::sort(ordered.begin(), ordered.end(), [&](size_t a, size_t b)
            {
                return archive.blocks[a].offset < archive.blocks[b].offset;
            });

            u32 crc = 0;
            u64 offset = 0;
            auto gap = [&](u64 end)
            {
                if (end < offset)
                    MANGO_EXCEPTION("[hbs] Overlapping blocks.");
                while (offset < end)
                {
                    if (observer.isCancelled())
                        MANGO_EXCEPTION("Cancelled.");
                    const u64 bytes = std::min(cancel_io_chunk_size, end - offset);
                    crc = checksum(crc, archive.memory.address + offset, bytes);
                    offset += bytes;
                }
            };
            for (size_t i : ordered)
            {
                const auto& block = archive.blocks[i];
                gap(block.offset);
                crc = crc32c_combine(crc, actual ? (*actual)[i] : block.checksum, size_t(block.compressed));
                offset += block.compressed;
            }
            gap(archive.memory.size - archive.index_bytes);
            return crc == archive.payload_crc;
        }

        class Reader
        {
        protected:
            struct Use
            {
                size_t file;
                size_t segment;
                SegmentRange range;
                u64 size;
            };

            struct SplitFile
            {
                std::mutex mutex;
                std::unique_ptr<OutputFileStream> output;
                size_t segments_left = 0;
            };

            const Archive& m_archive;
            const bool m_extract;
            const bool m_checksum;
            const bool m_check_blocks;
            std::string m_destination;
            ReadObserver& m_observer;

            std::vector<std::vector<Use>> m_uses; // for each block
            std::vector<std::vector<u32>> m_checksums; // for each file and segment
            std::vector<std::unique_ptr<SplitFile>> m_split_files; // null when the file is not split
            std::vector<u8> m_failed_blocks; // could not be decompressed

            std::atomic<bool> m_stop { false };
            std::atomic<u64> m_bytes { 0 };

            bool stopped() const
            {
                return m_stop || m_observer.isCancelled();
            }

            void write(OutputFileStream& output, ConstMemory memory)
            {
                for (u64 offset = 0; offset < memory.size && !stopped(); offset += write_chunk_size)
                {
                    const u64 bytes = std::min(write_chunk_size, u64(memory.size) - offset);
                    if (output.write(memory.address + offset, bytes) != bytes)
                        MANGO_EXCEPTION("[hbs] Writing \"{}\" failed.", output.filename());

                    m_bytes += bytes;
                }
            }

            void writeSegment(const Use& use, ConstMemory memory)
            {
                const std::string filename = m_destination + m_archive.files[use.file].filename;

                SplitFile* split = m_split_files[use.file].get();
                if (!split)
                {
                    OutputFileStream output(filename);
                    write(output, memory);
                    return;
                }

                std::lock_guard<std::mutex> lock(split->mutex);

                // The file is open only when it is being written: there is a limit for open files
                if (!split->output)
                    split->output = std::make_unique<OutputFileStream>(filename);

                split->output->seek(s64(use.range.file_offset), Stream::SeekMode::Begin);
                write(*split->output, memory);

                if (--split->segments_left == 0)
                    split->output.reset();
            }

            bool decompress(Buffer& buffer, const Block& block, ConstMemory memory) const
            {
                // Throws when the compressor is not included in the build
                const Compressor compressor = getCompressor(Compressor::Method(block.method));

                buffer.reset(size_t(block.uncompressed));
                if (!buffer.data())
                    MANGO_EXCEPTION("[hbs] Out of memory ({} bytes).", block.uncompressed);

                return compressor.decompress(buffer, memory).success;
            }

            void task(size_t index)
            {
                ReadTaskScope scope(m_observer, index);

                const Block& block = m_archive.blocks[index];
                ConstMemory memory(m_archive.memory.address + block.offset, size_t(block.compressed));
                Buffer buffer;

                if (m_check_blocks && block.method != Compressor::NONE)
                {
                    u32 crc = 0;
                    const u8* data = memory.address;
                    u64 left = memory.size;
                    while (left)
                    {
                        if (stopped())
                            return;
                        const u64 bytes = std::min(left, checksum_chunk_size);
                        crc = crc32c(crc, ConstMemory(data, size_t(bytes)));
                        data += bytes;
                        left -= bytes;
                    }
                    if (crc != block.checksum)
                    {
                        m_failed_blocks[index] = 1;
                        m_bytes += block.uncompressed;
                        m_observer.onBlock(index);
                        return;
                    }
                }
                if (!block.uncompressed)
                {
                    memory = ConstMemory();
                }
                else if (block.method != Compressor::NONE)
                {
                    if (!decompress(buffer, block, memory))
                    {
                        m_failed_blocks[index] = 1;
                        m_bytes += block.uncompressed;
                        m_observer.onBlock(index);
                        return;
                    }

                    memory = buffer;
                }

                u32 raw_crc = 0;
                u64 covered = 0;
                const bool check_raw = m_check_blocks &&
                                       block.method == Compressor::NONE;
                for (const Use& use : m_uses[index])
                {
                    if (stopped())
                        return;

                    const ConstMemory segment = use.size ?
                        memory.slice(size_t(use.range.block_offset), size_t(use.size)) : ConstMemory();

                    if (m_checksum)
                    {
                        const u32 crc = checksum(0, segment.address, segment.size);
                        m_checksums[use.file][use.segment] = crc;
                        if (check_raw && covered == use.range.block_offset)
                        {
                            raw_crc = crc32c_combine(raw_crc, crc, segment.size);
                            covered += segment.size;
                        }
                    }

                    if (m_extract)
                        writeSegment(use, segment);
                    else
                        m_bytes += use.size;
                }

                if (check_raw)
                {
                    // The writer normally packs segments in file order. Other
                    // layouts may leave gaps or present them out of order.
                    if (covered != block.compressed)
                        raw_crc = checksum(0, memory.address, memory.size);
                    if (raw_crc != block.checksum)
                        m_failed_blocks[index] = 1;
                }
                m_observer.onBlock(index);
            }

            void createFolders() const
            {
                std::unordered_set<std::string> folders { m_destination };

                for (const auto& file : m_archive.files)
                {
                    const std::string filename = m_destination + file.filename;
                    const std::string folder = file.segments.empty() ? filename : getPath(filename);
                    if (!folder.empty() && folders.insert(folder).second)
                        createFolder(folder);
                }
            }

            void getErrors(ReadResult& result) const
            {
                for (size_t i = 0; i < m_archive.files.size(); ++i)
                {
                    const File& file = m_archive.files[i];

                    bool failed = false;
                    u32 crc = 0;

                    for (size_t j = 0; j < file.segments.size(); ++j)
                    {
                        const auto& segment = file.segments[j];
                        failed |= m_failed_blocks[segment.block] != 0;
                        crc = crc32c_combine(crc, m_checksums[i][j], size_t(segment.size));
                    }

                    // zero: the archive does not have a checksum for the file
                    if (failed)
                        result.errors.push_back({ i, 0 });
                    else if (m_checksum && file.checksum && file.checksum != crc)
                        result.errors.push_back({ i, crc });
                }
            }

        public:
            Reader(const Archive& archive, bool checksum, ReadObserver& observer, const std::string* destination)
                : m_archive(archive)
                , m_extract(destination != nullptr)
                , m_checksum(checksum)
                , m_check_blocks(checksum && wireFormat(archive.version).checksums)
                , m_observer(observer)
                , m_uses(archive.blocks.size())
                , m_checksums(archive.files.size())
                , m_split_files(archive.files.size())
                , m_failed_blocks(archive.blocks.size(), 0)
            {
                if (destination)
                {
                    requireValidFilename(*destination);
                    m_destination = *destination;
                    if (!m_destination.empty() && m_destination.back() != '/')
                        m_destination += '/';
                }

                for (size_t i = 0; i < archive.files.size(); ++i)
                {
                    const File& file = archive.files[i];

                    if (m_extract && !isSafeFilename(file.filename))
                        MANGO_EXCEPTION("[hbs] Filename \"{}\" is not inside the destination folder.", file.filename);

                    m_checksums[i].resize(file.segments.size(), 0);

                    for (size_t j = 0; j < file.segments.size(); ++j)
                    {
                        const auto& segment = file.segments[j];
                        const SegmentRange range(file, segment, archive.blocks[segment.block]);
                        m_uses[segment.block].push_back({ i, j, range, segment.size });
                    }

                    if (file.segments.size() > 1)
                    {
                        m_split_files[i] = std::make_unique<SplitFile>();
                        m_split_files[i]->segments_left = file.segments.size();
                    }
                }
            }

            ReadResult run()
            {
                const u64 time0 = Time::ms();
                ReadResult result;

                for (const auto& file : m_archive.files)
                {
                    ++(file.segments.empty() ? result.folders : result.files);
                    result.bytes += file.size;
                }

                if (m_extract)
                {
                    if (!m_destination.empty())
                        createFolder(m_destination);
                    createFolders();
                }

                auto update = [&]
                {
                    m_observer.onUpdate(m_bytes, result.bytes);
                };

                runTasks("hbs.read", m_archive.blocks.size(), m_stop, [this] (size_t i)
                {
                    if (!stopped())
                        task(i);
                }, update);

                if (m_observer.isCancelled())
                    MANGO_EXCEPTION("Cancelled.");

                update();
                getErrors(result);
                if (m_check_blocks && result.errors.empty())
                {
                    if (std::find(m_failed_blocks.begin(), m_failed_blocks.end(), 1) != m_failed_blocks.end())
                        MANGO_EXCEPTION("[hbs] Block checksum mismatch.");
                    if (!payloadMatches(m_archive, nullptr, m_observer))
                        MANGO_EXCEPTION("[hbs] Payload checksum mismatch.");
                }

                result.read_ms = Time::ms() - time0;
                return result;
            }
        };

    } // namespace

    Archive readArchive(ConstMemory memory, const std::function<void(u64, u64)>& callback)
    {
        if (memory.size < index_size + sizeof(u32))
            MANGO_EXCEPTION("[hbs] The archive is too small.");

        const u8* locator = memory.address + memory.size - index_size;
        LittleEndianConstPointer p = memory.address;
        if (p.read32() != HBS_MAGIC0)
            MANGO_EXCEPTION("[hbs] Incorrect archive identifier.");

        p = locator;
        const u32 magic = p.read32();
        const u32 version = p.read32();
        const auto format = wireFormat(version);
        if (magic != format.magic)
            MANGO_EXCEPTION("[hbs] Incorrect index identifier.");

        const u64 footer_size = format.footer_size;
        if (memory.size < footer_size + 4)
            MANGO_EXCEPTION("[hbs] Truncated footer.");
        const u64 index_offset = memory.size - footer_size;
        const u64 block_offset = p.read64();
        const u64 file_offset = p.read64();
        if (block_offset < 4 || block_offset > file_offset || file_offset > index_offset ||
            file_offset - block_offset < 12 || index_offset - file_offset < 24)
            MANGO_EXCEPTION("[hbs] Incorrect index.");

        Archive archive;
        archive.version = version;
        if (format.checksums)
        {
            archive.payload_crc = littleEndian::uload32(locator - 8);
            const u32 expected = littleEndian::uload32(locator - 4);
            u32 crc = crc32c(0, memory.slice(block_offset, index_offset - block_offset + 4));
            crc = crc32c(crc, ConstMemory(locator, 24));
            if (crc != expected)
                MANGO_EXCEPTION("[hbs] Index checksum mismatch.");
        }
        if (littleEndian::uload32(memory.address + block_offset + 4) != version ||
            littleEndian::uload32(memory.address + file_offset + 4) != version)
            MANGO_EXCEPTION("[hbs] Inconsistent table versions.");

        archive.memory = memory;
        archive.blocks = readBlockArray(memory.slice(size_t(block_offset), size_t(file_offset - block_offset)));
        archive.files = readFileArray(memory.slice(size_t(file_offset), size_t(index_offset - file_offset)), callback);
        archive.index_bytes = memory.size - block_offset;

        auto isInside = [] (u64 offset, u64 size, u64 limit)
        {
            return offset <= limit && size <= limit - offset;
        };

        for (const auto& block : archive.blocks)
        {
            if (block.offset < 4 || !isInside(block.offset, block.compressed, block_offset) ||
                (block.method == Compressor::NONE && block.compressed != block.uncompressed))
            {
                MANGO_EXCEPTION("[hbs] Incorrect block (offset: {}, compressed: {}, uncompressed: {}).",
                    block.offset, block.compressed, block.uncompressed);
            }
        }

        for (const auto& file : archive.files)
        {
            u64 size = 0;

            for (const auto& segment : file.segments)
            {
                bool success = segment.block < archive.blocks.size();
                if (success)
                {
                    const Block& block = archive.blocks[segment.block];
                    const SegmentRange range(file, segment, block);
                    success = range.file_offset == size && isInside(range.block_offset, segment.size, block.uncompressed);
                }

                if (!success)
                    MANGO_EXCEPTION("[hbs] Incorrect segment in file \"{}\".", file.filename);

                size += segment.size;
            }

            if (size != file.size)
                MANGO_EXCEPTION("[hbs] Incorrect size of file \"{}\".", file.filename);
        }

        return archive;
    }

    ReadResult extractArchive(const Archive& archive, const std::string& destination,
                              const ReadOptions& options, ReadObserver* observer)
    {
        ReadObserver default_observer;
        return Reader(archive, options.checksum, observer ? *observer : default_observer, &destination).run();
    }

    ReadResult verifyArchive(const Archive& archive, ReadObserver* observer)
    {
        ReadObserver default_observer;
        return Reader(archive, true, observer ? *observer : default_observer, nullptr).run();
    }

    StoredResult verifyStoredArchive(const Archive& archive, ReadObserver* observer)
    {
        if (!archive.supportsStoredVerification())
            MANGO_EXCEPTION("[hbs] Stored verification requires HBS 1.1.");

        ReadObserver fallback;
        ReadObserver& target = observer ? *observer : fallback;
        const u64 total = archive.memory.size;
        const size_t count = archive.blocks.size();
        struct Part
        {
            size_t block;
            u64 offset;
            size_t size;
            u32 crc = 0;
        };
        // A single mapped file may be many GiB. Divide the work without
        // changing block boundaries in the archive or allocating output buffers.
        std::vector<Part> parts;
        std::vector<std::atomic<size_t>> remaining(count);
        for (size_t i = 0; i < count; ++i)
        {
            if (target.isCancelled())
                MANGO_EXCEPTION("Cancelled.");
            const auto& block = archive.blocks[i];
            const size_t first = parts.size();
            u64 offset = 0;
            do
            {
                const size_t size = size_t(std::min(cancel_io_chunk_size, block.compressed - offset));
                parts.push_back({ i, block.offset + offset, size });
                offset += size;
            }
            while (offset < block.compressed);
            remaining[i] = parts.size() - first;
        }

        std::atomic<bool> stop { false };
        std::atomic<u64> done { archive.index_bytes };
        runTasks("hbs.verifyStored", parts.size(), stop, [&](size_t index)
        {
            if (stop || target.isCancelled())
                return;
            auto& part = parts[index];
            ReadTaskScope scope(target, part.block);
            part.crc = checksum(0, archive.memory.address + part.offset, part.size);
            done += part.size;
            if (--remaining[part.block] == 0)
                target.onBlock(part.block);
        }, [&] { target.onUpdate(done, total); });

        if (target.isCancelled())
            MANGO_EXCEPTION("Cancelled.");
        std::vector<u32> actual(count);
        for (const auto& part : parts)
            actual[part.block] = crc32c_combine(actual[part.block], part.crc, part.size);

        StoredResult result;
        result.payload_match = payloadMatches(archive, &actual, target);
        for (size_t i = 0; i < count; ++i)
            if (actual[i] != archive.blocks[i].checksum)
                result.damaged_blocks.push_back(i);

        if (!result.damaged_blocks.empty())
        {
            for (size_t i = 0; i < archive.files.size(); ++i)
            {
                for (const auto& segment : archive.files[i].segments)
                {
                    if (actual[segment.block] != archive.blocks[segment.block].checksum)
                    {
                        result.affected_files.push_back(i);
                        break;
                    }
                }
            }
        }
        if (target.isCancelled())
            MANGO_EXCEPTION("Cancelled.");
        target.onUpdate(total, total);
        return result;
    }

    // ----------------------------------------------------------------------------
    // writer
    // ----------------------------------------------------------------------------

    namespace
    {

        // Calls func(begin, end) in parallel; func must not throw
        template <typename Func>
        void parallelRanges(size_t count, Func func)
        {
            constexpr size_t range = 1024;

            ConcurrentQueue q("hbs.files");
            for (size_t begin = 0; begin < count; begin += range)
            {
                q.enqueue([=] { func(begin, std::min(count, begin + range)); });
            }
            q.wait();
        }

        void enumerate(Inputs& inputs, const Path& path, const std::string& prefix, const GatherCallback& callback)
        {
            for (const auto& node : path)
            {
                std::string name = removePrefix(path.pathname() + node.name, prefix);

                if (node.isDirectory())
                {
                    // Containers are in the index twice: file and "name/" mount. Only the file is archived.
                    if (node.isContainer())
                        continue;

                    enumerate(inputs, Path(path, node.name), prefix, callback);
                    inputs.folders.push_back(name);
                }
                else
                {
                    inputs.files.push_back({ name, path.pathname() + node.name, node.size });
                    inputs.bytes += node.size;

                    if (callback)
                        callback(inputs, inputs.files.size(), 0);
                }
            }
        }

        class Writer
        {
        protected:
            struct SplitFile
            {
                struct Part
                {
                    u32 checksum = 0;
                    bool pending = false;
                    std::unique_ptr<Buffer> compressed;
                };

                std::mutex mutex;
                std::vector<Part> parts;
                size_t first_block = 0;
                size_t pending_count = 0;
                u64 saved = 0;
                bool committed = false;
            };

            struct TaskScope
            {
                Writer& writer;
                size_t block;

                TaskScope(Writer& writer, size_t block)
                    : writer(writer)
                    , block(block)
                {
                    writer.m_observer.onTaskBegin(block);
                }

                ~TaskScope()
                {
                    writer.m_observer.onTaskEnd(block);
                }
            };

            const Layout& m_layout;
            const Compressor m_compressor;
            const int m_level;
            const size_t m_store_threshold;
            WriteObserver& m_observer;
            InputObserver* const m_input;

            // The write lock covers the output, its offset, block descriptions and written flags.
            std::mutex m_write_mutex;
            OutputFileStream m_output;
            u64 m_offset = 0;
            u64 m_input_bytes = 0;
            u64 m_payload_bytes = 0;
            u64 m_reported_bytes = 0;
            u32 m_crc = 0; // physical write order, independent of layout order
            static constexpr size_t pending_limit = 64 << 20;
            std::atomic<size_t> m_pending_bytes { 0 };
            std::vector<Block> m_blocks;
            std::vector<u8> m_written;
            std::vector<std::pair<u64, size_t>> m_streams; // deferred raw writes by size and block index
            std::optional<u64> m_next_update; // only set on the calling thread after workers finish

            std::vector<File> m_files;
            std::vector<std::filesystem::file_time_type> m_times; // of the source files, before reading them
            std::vector<std::unique_ptr<SplitFile>> m_split_files; // null when the file is not split

            std::atomic<bool> m_stop { false };

            // Bound concurrent source reads so cancel waits for a handful of
            // in-flight chunks, not one blocking request per worker thread.
            static constexpr int io_limit = 8;
            std::mutex m_io_mutex;
            std::condition_variable m_io_cv;
            int m_io_active = 0;

            bool beginIo()
            {
                std::unique_lock lock(m_io_mutex);
                while (m_io_active >= io_limit && !stopped())
                    m_io_cv.wait_for(lock, std::chrono::milliseconds(10));
                if (stopped())
                    return false;
                ++m_io_active;
                return true;
            }

            void endIo()
            {
                std::lock_guard lock(m_io_mutex);
                --m_io_active;
                m_io_cv.notify_one();
            }

            struct IoScope
            {
                Writer& writer;
                bool held;

                explicit IoScope(Writer& writer)
                    : writer(writer)
                    , held(writer.beginIo())
                {
                }

                ~IoScope()
                {
                    if (held)
                        writer.endIo();
                }

                explicit operator bool() const
                {
                    return held;
                }
            };

            // source

            static std::string getStatusError(const std::string& filename, const std::error_code& error)
            {
#if defined(MANGO_PLATFORM_WINDOWS)
                if (isNotFound(error) && !is_utf8(filename))
                    return fmt::format("[hbs] Filename \"{}\" is not valid UTF-8.", filename);
#endif
                if (isNotFound(error))
                    return fmt::format("Tree modified during compression: \"{}\" was removed.", filename);

                return fmt::format("[hbs] Reading the status of \"{}\" failed: {}", filename, getErrorMessage(error));
            }

            // Returns an error message if the file is not the same as when the layout was made, or
            // when that can't be determined. The message is empty when nothing has changed.
            std::string getChange(size_t index, std::optional<SourceChange>* change = nullptr) const
            {
                const InputFile& file = m_layout.files[index];
                const std::filesystem::path path = toNativePath(file.source);

                std::error_code error;
                auto statusError = [&]
                {
                    if (change && isNotFound(error))
                        *change = SourceChange { file.source, SourceChange::Kind::Removed, "file removed" };
                    return getStatusError(file.source, error);
                };
                const auto time = std::filesystem::last_write_time(path, error);
                if (error)
                    return statusError();

                const u64 size = std::filesystem::file_size(path, error);
                const bool has_size = !error;

                // Sockets and such do not have a size, they are archived as empty files
                if (!has_size && (file.size > 0 || isNotFound(error)))
                    return statusError();

                const bool resized = has_size && size != file.size;
                const bool retimed = time != m_times[index];
                if (resized || retimed)
                {
                    std::string reason;
                    if (resized)
                    {
                        reason = fmt::format("size changed from {} to {} bytes", file.size, size);
                        if (retimed)
                            reason += ", timestamp changed";
                    }
                    else
                    {
                        reason = "timestamp changed";
                    }
                    if (change)
                        *change = SourceChange { file.source, SourceChange::Kind::Modified, reason };
                    return fmt::format("Tree modified during compression: \"{}\" was modified ({}).", file.source, reason);
                }

                return {};
            }

            void recordTimes()
            {
                std::mutex mutex;
                std::string failure;
                parallelRanges(m_times.size(), [&] (size_t begin, size_t end)
                {
                    std::error_code error;
                    for (size_t i = begin; i < end; ++i)
                    {
                        if (stopped())
                            return;
                        const auto& source = m_layout.files[i].source;
                        m_times[i] = std::filesystem::last_write_time(toNativePath(source), error);
                        if (error)
                        {
                            std::lock_guard lock(mutex);
                            failure = getStatusError(source, error);
                            break;
                        }
                    }
                });
                if (stopped())
                    MANGO_EXCEPTION("Cancelled.");
                if (!failure.empty())
                    MANGO_EXCEPTION("{}", failure);
            }

            u64 checkFiles(const ChangeReview& review) const
            {
                std::mutex mutex;
                std::vector<SourceChange> changes;
                std::string failure;
                std::string first;

                parallelRanges(m_times.size(), [&] (size_t begin, size_t end)
                {
                    for (size_t i = begin; i < end; ++i)
                    {
                        if (m_observer.isCancelled())
                            return;
                        std::optional<SourceChange> change;
                        const auto message = getChange(i, &change);
                        if (message.empty())
                            continue;

                        std::lock_guard lock(mutex);
                        if (!change)
                            failure = message;
                        else if (review)
                            changes.push_back(std::move(*change));
                        if (first.empty())
                            first = message;
                    }
                });

                if (m_observer.isCancelled())
                    MANGO_EXCEPTION("Cancelled.");
                if (!failure.empty())
                    MANGO_EXCEPTION("{}", failure);
                if (first.empty())
                    return 0;

                const u64 start = Time::ms();
                if (m_observer.isCancelled() || changes.empty() || !review(changes))
                    MANGO_EXCEPTION("{}", first);
                return Time::ms() - start;
            }

            [[noreturn]] void throwReadError(size_t index) const
            {
                const std::string change = getChange(index);
                if (!change.empty())
                    MANGO_EXCEPTION("{}", change);

                MANGO_EXCEPTION("[hbs] Reading \"{}\" failed.", m_layout.files[index].source);
            }

            InputFileStream openStream(const LayoutBlock::Source& source) const
            {
                try
                {
                    return InputFileStream(m_layout.files[source.file].source);
                }
                catch (const Exception&)
                {
                    throwReadError(source.file);
                }
            }

            bool readSource(const LayoutBlock::Source& source, u8* dest)
            {
                if (!source.size)
                    return true;
                if (stopped())
                    return false;

                InputFileStream file = openStream(source);
                if (source.offset && file.seek(s64(source.offset), Stream::SeekMode::Begin) != source.offset)
                    throwReadError(source.file);

                u64 done = 0;
                while (done < source.size)
                {
                    if (stopped())
                        return false;

                    const u64 bytes = std::min(cancel_io_chunk_size, source.size - done);
                    IoScope io(*this);
                    if (!io)
                        return false;
                    if (file.read(dest + done, bytes) != bytes)
                        throwReadError(source.file);
                    done += bytes;
                }

                return true;
            }

            void setChecksum(const LayoutBlock& block, const LayoutBlock::Source& source, u32 crc)
            {
                if (block.kind == LayoutBlock::Kind::Split)
                    m_split_files[source.file]->parts[block.part_index].checksum = crc;
                else
                    m_files[source.file].checksum = crc;
            }

            bool readBlock(Buffer& buffer, const LayoutBlock& block)
            {
                u8* dest = buffer.data();

                // Reading is much faster than copying from a memory mapped file when the file is not
                // in the OS cache: bounded sequential reads avoid per-page mapping faults.
                for (const auto& source : block.sources)
                {
                    if (!source.size)
                        continue;

                    if (!readSource(source, dest))
                        return false;

                    // The checksum is computed from the data that goes into the archive
                    setChecksum(block, source, checksum(0, dest, source.size));
                    dest += source.size;
                }

                return true;
            }

            // output; the caller owns the write lock

            void write(const void* data, u64 size)
            {
                if (m_output.write(data, size) != size)
                    MANGO_EXCEPTION("[hbs] Writing \"{}\" failed.", m_output.filename());

                m_offset += size;
            }

            void accountWrite(u64 input, u64 payload, bool complete = false)
            {
                m_input_bytes += input;
                m_payload_bytes += payload;
                if (m_input_bytes - m_reported_bytes >= write_chunk_size || (complete && m_input_bytes != m_reported_bytes))
                {
                    m_reported_bytes = m_input_bytes;
                    m_observer.onWriteProgress(m_input_bytes, m_payload_bytes);
                }
            }

            void beginBlock(size_t index, u64 uncompressed, u64 compressed, u32 method)
            {
                const u64 alignment = std::max(u32(1), m_compressor.alignment);
                const u64 padding = (alignment - m_offset % alignment) % alignment;
                if (padding)
                {
                    const std::vector<u8> zeros(size_t(padding), 0);
                    write(zeros.data(), padding);
                    m_crc = crc32c(m_crc, ConstMemory(zeros.data(), zeros.size()));
                }

                m_blocks[index] = { m_offset, compressed, uncompressed, method };
                m_written[index] = 1;
            }

            void finishBlock(size_t index, u32 crc)
            {
                // Small blocks can still be slow (for example LZMA or many
                // tiny source files). Flush progress at each block boundary.
                accountWrite(0, 0, true);
                auto& block = m_blocks[index];
                block.checksum = crc;
                m_crc = crc32c_combine(m_crc, crc, size_t(block.compressed));
            }

            u32 rawChecksum(const LayoutBlock& block) const
            {
                if (block.kind == LayoutBlock::Kind::Split)
                    return m_split_files[block.sources.front().file]->parts[block.part_index].checksum;

                u32 crc = 0;
                for (const auto& source : block.sources)
                    crc = crc32c_combine(crc, m_files[source.file].checksum, size_t(source.size));
                return crc;
            }

            bool copySources(const LayoutBlock& block)
            {
                for (const auto& source : block.sources)
                {
                    // Deferred raw parts are reread. The user may accept a changed
                    // source, so the first read's checksum is no longer authoritative.
                    if (!copySourceWithChecksum(block, source))
                        return false;
                }
                return true;
            }

            bool copySourceWithChecksum(const LayoutBlock& block, const LayoutBlock::Source& source)
            {
                u32 crc = 0;

                if (source.size)
                {
                    if (stopped())
                        return false;

                    InputFileStream file = openStream(source);
                    if (source.offset && file.seek(s64(source.offset), Stream::SeekMode::Begin) != source.offset)
                        throwReadError(source.file);

                    Buffer buffer(size_t(std::min(cancel_io_chunk_size, source.size)));
                    u64 done = 0;
                    while (done < source.size)
                    {
                        if (stopped())
                            return false;

                        const u64 bytes = std::min(u64(buffer.size()), source.size - done);
                        IoScope io(*this);
                        if (!io)
                            return false;
                        if (file.read(buffer.data(), bytes) != bytes)
                            throwReadError(source.file);

                        crc = checksum(crc, buffer.data(), bytes);
                        write(buffer.data(), bytes);
                        accountWrite(bytes, bytes);
                        if (m_next_update && Time::ms() >= *m_next_update)
                        {
                            m_observer.onUpdate();
                            m_next_update = Time::ms() + 40;
                        }
                        // Deferred raw split parts already ran through compressBlock.
                        if (m_input && block.kind == LayoutBlock::Kind::Stored)
                            m_input->onInput(bytes);
                        done += bytes;
                    }
                }

                setChecksum(block, source, crc);
                return true;
            }

            // blocks

            void commitData(size_t index, ConstMemory data, u32 method)
            {
                const u64 bytes = m_layout.blocks[index].bytes;
                const u32 crc = method == Compressor::NONE ? rawChecksum(m_layout.blocks[index])
                                                           : checksum(0, data.address, data.size);

                {
                    std::lock_guard<std::mutex> lock(m_write_mutex);
                    beginBlock(index, bytes, data.size, method);
                    if (method == Compressor::NONE && data.size > write_chunk_size)
                    {
                        for (size_t offset = 0; offset < data.size; offset += write_chunk_size)
                        {
                            if (stopped())
                                return;
                            const size_t size = std::min<size_t>(write_chunk_size, data.size - offset);
                            write(data.address + offset, size);
                            accountWrite(size, size);
                            if (m_input && m_layout.blocks[index].kind == LayoutBlock::Kind::Stored)
                                m_input->onInput(size);
                        }
                    }
                    else
                    {
                        write(data.address, data.size);
                        accountWrite(bytes, data.size);
                        if (m_input && bytes && m_layout.blocks[index].kind == LayoutBlock::Kind::Stored)
                            m_input->onInput(bytes);
                    }
                    finishBlock(index, crc);
                }

                m_observer.onBlock(index, bytes, data.size, method == Compressor::NONE ?
                    WriteObserver::Result::Stored : WriteObserver::Result::Compressed);
            }

            void storeBlock(size_t index)
            {
                const LayoutBlock& block = m_layout.blocks[index];

                // Read and checksum bounded blocks concurrently. Large raw files
                // remain contiguous and stream through a single I/O buffer.
                m_observer.onStage(index, WriteObserver::Stage::Read);
                if (stopped())
                    return;
                if (block.kind == LayoutBlock::Kind::Stored && block.bytes && block.bytes <= split_block_size)
                {
                    Buffer source(size_t(block.bytes));
                    if (!readBlock(source, block) || stopped())
                        return;
                    m_observer.onStage(index, WriteObserver::Stage::Write);
                    commitData(index, source, Compressor::NONE);
                    return;
                }

                m_observer.onStage(index, WriteObserver::Stage::Write);

                {
                    std::lock_guard<std::mutex> lock(m_write_mutex);
                    beginBlock(index, block.bytes, block.bytes, Compressor::NONE);
                    if (!copySources(block))
                        return;
                    finishBlock(index, rawChecksum(block));
                }

                m_observer.onBlock(index, block.bytes, block.bytes, WriteObserver::Result::Stored);
            }

            // Reserve only the encoded bytes, never the compressor's worst-case
            // allocation. All speculative files share the same bounded budget.
            bool reservePending(size_t bytes)
            {
                size_t used = m_pending_bytes.load();
                while (bytes <= pending_limit - used)
                {
                    if (m_pending_bytes.compare_exchange_weak(used, used + bytes))
                        return true;
                }
                return false;
            }

            void releasePending(SplitFile::Part& part)
            {
                if (part.compressed)
                {
                    const size_t size = part.compressed->size();
                    part.compressed.reset();
                    m_pending_bytes -= size;
                }
            }

            // The caller holds split.mutex. Once the file has saved enough bytes,
            // later raw blocks cannot undo those savings. Budget pressure also
            // commits the split layout rather than blocking any worker.
            void commitSplit(SplitFile& split)
            {
                split.committed = true;
                for (size_t i = 0; i < split.parts.size(); ++i)
                {
                    auto& part = split.parts[i];
                    if (!part.pending)
                        continue;
                    if (stopped())
                        return;

                    const size_t index = split.first_block + i;
                    if (part.compressed)
                    {
                        commitData(index, *part.compressed, m_compressor.method);
                        releasePending(part);
                    }
                    else
                    {
                        // This part has already dropped its source buffer. Queue
                        // the layout range instead of rereading under both locks.
                        std::lock_guard<std::mutex> lock(m_write_mutex);
                        m_streams.emplace_back(m_layout.blocks[index].bytes, index);
                    }
                }
            }

            void fuseParts(SplitFile& split, size_t file)
            {
                const u64 size = m_files[file].size;
                {
                    std::lock_guard<std::mutex> lock(m_write_mutex);
                    beginBlock(split.first_block, size, size, Compressor::NONE);
                    u32 crc = 0;
                    for (size_t i = 0; i < split.parts.size(); ++i)
                    {
                        if (stopped())
                            return;
                        const auto& block = m_layout.blocks[split.first_block + i];
                        if (!copySources(block))
                            return;
                        crc = crc32c_combine(crc, split.parts[i].checksum, size_t(block.bytes));
                    }
                    finishBlock(split.first_block, crc);
                }

                m_files[file].segments = { { u32(split.first_block), 0, size } };
                m_observer.onBlock(split.first_block, m_layout.blocks[split.first_block].bytes, size, WriteObserver::Result::Stored);
                for (size_t i = 1; i < split.parts.size(); ++i)
                {
                    const size_t index = split.first_block + i;
                    m_observer.onBlock(index, m_layout.blocks[index].bytes, 0, WriteObserver::Result::Fused);
                }
            }

            void compressBlock(size_t index)
            {
                const LayoutBlock& block = m_layout.blocks[index];

                m_observer.onStage(index, WriteObserver::Stage::Read);

                Buffer source(size_t(block.bytes));
                if (!readBlock(source, block))
                    return;

                Buffer dest;
                ConstMemory compressed;
                bool store = true;

                if (m_store_threshold > 0)
                {
                    m_observer.onStage(index, WriteObserver::Stage::Compress);

                    dest.reset(m_compressor.bound(source.size()));
                    const auto status = m_compressor.compress(dest, source, m_level);

                    // a block which fails to compress can always be stored
                    store = !status.success || status.size > source.size() * m_store_threshold / 100;
                    compressed = ConstMemory(dest.data(), status.size);
                }

                if (stopped())
                    return;

                m_observer.onStage(index, WriteObserver::Stage::Write);

                if (m_input && source.size())
                    m_input->onInput(source.size());

                if (block.kind != LayoutBlock::Kind::Split)
                {
                    if (store)
                        commitData(index, source, Compressor::NONE);
                    else
                        commitData(index, compressed, m_compressor.method);
                    return;
                }

                const size_t file = block.sources[0].file;
                SplitFile& split = *m_split_files[file];

                {
                    std::lock_guard<std::mutex> lock(split.mutex);

                    if (!split.committed)
                    {
                        const u64 size = m_files[file].size;
                        const u64 required = size - size * m_store_threshold / 100;
                        if (!store)
                            split.saved += block.bytes - compressed.size;

                        const bool last = split.pending_count + 1 == split.parts.size();
                        if (!store && split.saved >= required)
                            commitSplit(split);
                        else if (last)
                        {
                            // No further parts can arrive. Give the trial buffers
                            // back immediately and defer only the raw copy.
                            for (auto& part : split.parts)
                                releasePending(part);
                            m_observer.onStage(index, WriteObserver::Stage::Wait);
                            std::lock_guard<std::mutex> write_lock(m_write_mutex);
                            m_streams.emplace_back(size, split.first_block);
                            return;
                        }
                        else if (!store && !reservePending(compressed.size))
                            commitSplit(split);
                        else
                        {
                            auto& part = split.parts[block.part_index];
                            part.pending = true;
                            ++split.pending_count;
                            if (!store)
                                part.compressed = std::make_unique<Buffer>(compressed);
                            m_observer.onStage(index, WriteObserver::Stage::Wait);
                            return;
                        }
                    }
                }

                // Once the split is permanent, both buffers are still live.
                // Write the chosen representation now, including raw fallback.
                if (store)
                    commitData(index, source, Compressor::NONE);
                else
                    commitData(index, compressed, m_compressor.method);
            }

            void task(size_t index)
            {
                TaskScope scope(*this, index);

                if (m_layout.blocks[index].kind == LayoutBlock::Kind::Stored)
                    storeBlock(index);
                else
                    compressBlock(index);
            }

            bool stopped() const
            {
                return m_stop || m_observer.isCancelled();
            }

            // index

            void combineChecksums()
            {
                for (size_t i = 0; i < m_split_files.size(); ++i)
                {
                    const SplitFile* split = m_split_files[i].get();
                    if (!split)
                        continue;

                    u32 crc = 0;
                    for (size_t part = 0; part < split->parts.size(); ++part)
                    {
                        const u64 bytes = m_layout.blocks[split->first_block + part].bytes;
                        crc = crc32c_combine(crc, split->parts[part].checksum, size_t(bytes));
                    }

                    m_files[i].checksum = crc;
                }
            }

            // Remove blocks which were fused into the first block of the file
            void compactBlocks()
            {
                constexpr u32 unused = ~u32(0);
                std::vector<u32> remap(m_blocks.size(), unused);
                std::vector<Block> blocks;

                for (size_t i = 0; i < m_blocks.size(); ++i)
                {
                    if (m_written[i])
                    {
                        remap[i] = u32(blocks.size());
                        blocks.push_back(m_blocks[i]);
                    }
                }

                for (auto& file : m_files)
                {
                    for (auto& segment : file.segments)
                    {
                        segment.block = remap[segment.block];
                        if (segment.block == unused)
                            MANGO_EXCEPTION("[hbs] File \"{}\" references a block that was not written.", file.filename);
                    }
                }

                m_blocks = std::move(blocks);
            }

            void writeIndexData()
            {
                combineChecksums();
                compactBlocks();

                for (const auto& folder : m_layout.folders)
                {
                    m_files.push_back({ folder, 0, 0, {} });
                }

                if (!m_layout.folders.empty())
                {
                    m_blocks.push_back({ m_offset, 0, 0, Compressor::NONE });
                }

                MemoryStream temp;
                LittleEndianStream stream = temp;

                const u64 block_offset = m_offset;
                hbs::writeBlockArray(stream, m_blocks);

                const u64 file_offset = m_offset + temp.size();
                hbs::writeFileArray(stream, m_files);
                hbs::writeIndex(stream, block_offset, file_offset, temp, m_crc);
                m_crc = crc32c(m_crc, temp);

                write(temp.data(), temp.size());
            }

        public:
            Writer(const std::string& archive, const Layout& layout, const WriteOptions& options, WriteObserver& observer)
                : m_layout(layout)
                , m_compressor(getCompressor(options.method))
                , m_level(options.level == -1 ? m_compressor.levels().balanced : m_compressor.levels().clamp(options.level))
                , m_store_threshold(m_compressor.method == Compressor::NONE ||
                    (m_compressor.method == Compressor::ZSTD && !m_level) ? 0 : std::min<size_t>(100, options.store_threshold))
                , m_observer(observer)
                , m_input(dynamic_cast<InputObserver*>(&observer))
                , m_output(archive)
                , m_blocks(layout.blocks.size())
                , m_written(layout.blocks.size(), 0)
                , m_times(layout.files.size())
                , m_split_files(layout.files.size())
            {
                m_files.reserve(layout.files.size() + layout.folders.size());
                for (const auto& file : layout.files)
                {
                    m_files.push_back({ file.name, file.size, 0, {} });
                }

                for (size_t i = 0; i < layout.blocks.size(); ++i)
                {
                    const LayoutBlock& block = layout.blocks[i];
                    u64 offset = 0;

                    for (const auto& source : block.sources)
                    {
                        const bool is_split = block.kind == LayoutBlock::Kind::Split;
                        m_files[source.file].segments.push_back({ u32(i), is_split ? source.offset : offset, source.size });
                        offset += source.size;
                    }

                    if (block.kind == LayoutBlock::Kind::Split && block.part_index == 0)
                    {
                        auto split = std::make_unique<SplitFile>();
                        split->parts.resize(block.part_count);
                        split->first_block = i;
                        m_split_files[block.sources[0].file] = std::move(split);
                    }
                }

                // The stream does not report if the file was opened, the first write does
                u8 magic[4];
                LittleEndianPointer p = magic;
                p.write32(HBS_MAGIC0);
                write(magic, sizeof(magic));
                m_crc = crc32c(0, ConstMemory(magic, sizeof(magic)));
            }

            void run(WriteResult& result, const ChangeReview& review)
            {
                const u64 time0 = Time::ms();
                m_observer.onPhase(WriteObserver::Phase::Write);

                recordTimes();

                // A contiguous stream owns the output for its entire length.
                // Merely enqueueing it last could still stall in-flight encoders.
                std::vector<size_t> ready;
                ready.reserve(m_layout.blocks.size());
                for (size_t i = 0; i < m_layout.blocks.size(); ++i)
                {
                    const auto& block = m_layout.blocks[i];
                    if (block.kind == LayoutBlock::Kind::Stored && block.bytes > split_block_size)
                        m_streams.emplace_back(block.bytes, i);
                    else
                        ready.push_back(i);
                }

                runTasks("hbs.write", ready.size(), m_stop, [this, &ready] (size_t i)
                {
                    if (!stopped())
                        task(ready[i]);
                },
                [this]
                {
                    m_observer.onUpdate();
                });

                if (m_observer.isCancelled())
                    MANGO_EXCEPTION("Cancelled.");

                // Pending raw parts come before large contiguous files. Equal
                // sizes sort by layout index, keeping consecutive ranges together.
                std::sort(m_streams.begin(), m_streams.end());
                m_next_update = 0;
                for (const auto& stream : m_streams)
                {
                    const size_t index = stream.second;
                    if (stopped())
                        break;
                    const auto& block = m_layout.blocks[index];
                    TaskScope scope(*this, index);
                    if (block.kind == LayoutBlock::Kind::Split)
                    {
                        const size_t file = block.sources.front().file;
                        auto& split = *m_split_files[file];
                        if (!split.committed)
                        {
                            m_observer.onStage(index, WriteObserver::Stage::Write);
                            fuseParts(split, file);
                            continue;
                        }
                    }
                    storeBlock(index);
                }

                if (m_observer.isCancelled())
                    MANGO_EXCEPTION("Cancelled.");

                const u64 review_ms = checkFiles(review);
                if (m_observer.isCancelled())
                    MANGO_EXCEPTION("Cancelled.");

                m_observer.onUpdate();
                m_observer.onPhase(WriteObserver::Phase::Index);
                writeIndexData();

                result.files = m_layout.files.size();
                result.folders = m_layout.folders.size();
                result.blocks = m_blocks.size();
                result.bytes_in = m_layout.bytes;
                result.bytes_out = m_offset;
                result.archive_crc = m_crc;
                result.write_ms = Time::ms() - time0 - review_ms;
            }
        };

    } // namespace

    // inputs

    Inputs gatherInputs(const std::vector<std::string>& paths, const GatherCallback& callback)
    {
        Inputs inputs;

        IndexCallback index_callback;
        if (callback)
        {
            index_callback = [&] (u64 current, u64 total)
            {
                callback(inputs, current, total);
            };
        }

        for (const std::string& input : paths)
        {
            requireValidFilename(input);

            std::error_code error;
            const std::filesystem::file_status status = std::filesystem::status(toNativePath(input), error);
            if (error && !isNotFound(error))
                MANGO_EXCEPTION("[hbs] Reading the status of \"{}\" failed: {}", input, getErrorMessage(error));

            if (std::filesystem::is_directory(status))
            {
                std::string folder = input;
                if (folder.back() != '/')
                    folder += '/';

                enumerate(inputs, Path(folder, index_callback), folder, callback);
            }
            else if (std::filesystem::is_regular_file(status))
            {
                // This is a native path. A mapper rooted at "./" would prepend
                // its base to absolute paths and can silently return zero.
                const u64 size = std::filesystem::file_size(toNativePath(input), error);
                if (error)
                    MANGO_EXCEPTION("[hbs] Reading the size of \"{}\" failed: {}", input, getErrorMessage(error));
                inputs.files.push_back({ std::string(removePath(input)), input, size });
                inputs.bytes += size;
            }
            else
            {
                MANGO_EXCEPTION("Not a file or directory: \"{}\".", input);
            }
        }

        return inputs;
    }

    // options

    bool isStoredByDefault(const std::string& filename, u64 size)
    {
        MANGO_UNREFERENCED(size);

        const std::string extension = getExtension(filename);
        return extension == ".jpg" || extension == ".jpeg" || extension == ".png" ||
               Mapper::isCustomMapper(filename);
    }

    // layout

    Layout planLayout(Inputs inputs, const WriteOptions& options)
    {
        using Kind = LayoutBlock::Kind;

        const Compressor codec = getCompressor(options.method);
        const bool single_block = codec.singleBlock;
        // A raw file never needs a split-file savings decision or a second read.
        const bool store_all = codec.method == Compressor::NONE || !options.store_threshold ||
            (codec.method == Compressor::ZSTD && options.level == 0);

        Layout layout;
        layout.files = std::move(inputs.files);
        layout.folders = std::move(inputs.folders);
        layout.bytes = inputs.bytes;

        std::sort(layout.files.begin(), layout.files.end(), [] (const InputFile& a, const InputFile& b)
        {
            return a.size > b.size;
        });

        auto append = [&] (Kind kind, size_t file, u64 size)
        {
            LayoutBlock block;
            block.kind = kind;
            block.bytes = size;
            block.sources.push_back({ file, 0, size });
            layout.blocks.push_back(std::move(block));
        };

        auto merge = [] (LayoutBlock& block, size_t file, u64 size)
        {
            block.sources.push_back({ file, 0, size });
            block.bytes += size;
        };

        LayoutBlock merged;
        merged.kind = Kind::Merged;

        LayoutBlock merged_stored;
        merged_stored.kind = Kind::Stored;

        // The files are sorted by size: small files are after all of the larger ones
        for (size_t i = 0; i < layout.files.size(); ++i)
        {
            const InputFile& file = layout.files[i];
            const bool is_small = file.size <= small_file_size;
            const bool is_stored = store_all || file.size > max_compressed_file_size ||
                (options.isStored && options.isStored(file.name, file.size));

            if (is_stored)
            {
                // larger files are in a block of their own, which can be memory mapped
                if (is_small && !single_block)
                {
                    if (merged_stored.bytes + file.size > merge_block_size)
                    {
                        layout.blocks.push_back(std::move(merged_stored));
                        merged_stored = LayoutBlock();
                        merged_stored.kind = Kind::Stored;
                    }
                    merge(merged_stored, i, file.size);
                }
                else
                    append(Kind::Stored, i, file.size);
            }
            else if (single_block)
            {
                append(is_small ? Kind::Merged : Kind::Single, i, file.size);
            }
            else if (is_small)
            {
                if (merged.bytes >= merge_block_size)
                {
                    layout.blocks.push_back(std::move(merged));
                    merged = LayoutBlock();
                    merged.kind = Kind::Merged;
                }

                merge(merged, i, file.size);
            }
            else if (file.size > split_block_size * 2)
            {
                const u32 part_count = u32((file.size + split_block_size - 1) / split_block_size);

                for (u32 part = 0; part < part_count; ++part)
                {
                    const u64 offset = part * split_block_size;

                    LayoutBlock block;
                    block.kind = Kind::Split;
                    block.bytes = std::min(split_block_size, file.size - offset);
                    block.sources.push_back({ i, offset, block.bytes });
                    block.part_index = part;
                    block.part_count = part_count;
                    layout.blocks.push_back(std::move(block));
                }
            }
            else
            {
                append(Kind::Single, i, file.size);
            }
        }

        if (!merged.sources.empty())
            layout.blocks.push_back(std::move(merged));

        if (!merged_stored.sources.empty())
            layout.blocks.push_back(std::move(merged_stored));

        return layout;
    }

    // write

    WriteResult writeArchive(const std::string& archive, const Layout& layout,
                             const WriteOptions& options, WriteObserver* observer)
    {
        return writeArchive(archive, layout, options, observer, {});
    }

    WriteResult writeArchive(const std::string& archive, const Layout& layout,
                             const WriteOptions& options, WriteObserver* observer,
                             const ChangeReview& review)
    {
        namespace fs = std::filesystem;

        requireValidFilename(archive);
        const fs::path archive_path = toNativePath(archive);

        // Renaming would replace a file which is write protected
        std::error_code error;
        const fs::file_status status = fs::status(archive_path, error);
        if (fs::exists(status) && (status.permissions() & fs::perms::owner_write) == fs::perms::none)
            MANGO_EXCEPTION("[hbs] \"{}\" is write protected.", archive);

        // The archive gets its name when it is complete: a failure or cancel does not leave an
        // unusable file behind, or destroy an existing archive.
        const std::string partial = archive + ".partial";
        const fs::path partial_path = toNativePath(partial);

        WriteObserver default_observer;
        WriteResult result;

        try
        {
            {
                Writer writer(partial, layout, options, observer ? *observer : default_observer);
                writer.run(result, review);
            }

            if (options.verifyWrite)
            {
                // Close the writer first. Compare against what we intended to write,
                // never against a checksum read from the same potentially bad file.
                const u64 total = result.bytes_out;
                auto update = [&](u64 done)
                {
                    if (!options.verifyWrite(done, total) || (observer && observer->isCancelled()))
                        MANGO_EXCEPTION("Cancelled.");
                };
                update(0);
                InputFileStream file(partial);
                if (file.size() != total)
                    MANGO_EXCEPTION("[hbs] Readback size mismatch.");

                constexpr u64 readback_chunk_size = u64(256) << 10;
                Buffer buffer(size_t(std::min<u64>(readback_chunk_size, std::max<u64>(total, 1))));
                u32 crc = 0;
                for (u64 done = 0; done < total; )
                {
                    const size_t bytes = size_t(std::min<u64>(total - done, buffer.size()));
                    if (file.read(buffer.data(), bytes) != bytes)
                        MANGO_EXCEPTION("[hbs] Readback of \"{}\" failed.", partial);
                    crc = crc32c(crc, ConstMemory(buffer.data(), bytes));
                    done += bytes;
                    update(done);
                }
                if (crc != result.archive_crc)
                    MANGO_EXCEPTION("[hbs] Readback checksum mismatch.");
            }

            // Cancellation can arrive while serializing the index, even when
            // readback is disabled. Publish only after the final check.
            if (observer && observer->isCancelled())
                MANGO_EXCEPTION("Cancelled.");
            fs::rename(partial_path, archive_path, error);
            if (error)
                MANGO_EXCEPTION("[hbs] Writing \"{}\" failed: {}", archive, getErrorMessage(error));
        }
        catch (...)
        {
            fs::remove(partial_path, error);
            throw;
        }

        return result;
    }

    WriteResult writeArchive(const std::string& archive, const std::vector<std::string>& paths,
                             const WriteOptions& options, WriteObserver* observer)
    {
        return writeArchive(archive, paths, options, observer, {});
    }

    WriteResult writeArchive(const std::string& archive, const std::vector<std::string>& paths,
                             const WriteOptions& options, WriteObserver* observer,
                             const ChangeReview& review)
    {
        WriteObserver default_observer;
        WriteObserver& target = observer ? *observer : default_observer;

        const u64 time0 = Time::ms();
        target.onPhase(WriteObserver::Phase::Gather);

        Inputs inputs = gatherInputs(paths, [&] (const Inputs& current_inputs, u64 current, u64 total)
        {
            target.onGather(current_inputs, current, total);
            if (target.isCancelled())
                MANGO_EXCEPTION("Cancelled.");
        });

        if (inputs.files.empty())
            MANGO_EXCEPTION("Did not find anything to compress.");

        target.onGather(inputs, inputs.files.size(), inputs.files.size());
        const u64 gather_ms = Time::ms() - time0;

        target.onPhase(WriteObserver::Phase::Plan);
        const Layout layout = planLayout(std::move(inputs), options);
        target.onLayout(layout);

        if (target.isCancelled())
            MANGO_EXCEPTION("Cancelled.");

        WriteResult result = writeArchive(archive, layout, options, &target, review);
        result.gather_ms = gather_ms;
        return result;
    }

} // namespace mango::filesystem::hbs
