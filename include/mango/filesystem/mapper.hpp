/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>
#include <mango/core/configure.hpp>
#include <mango/core/memory.hpp>
#include <mango/core/bits.hpp>
#include <mango/core/compress.hpp>
#include <mango/filesystem/hbs.hpp>

namespace mango::filesystem
{

    struct FileInfo
    {
        enum Flags : u32
        {
            Directory  = 0x00000001,
            Container  = 0x00000002,
            Compressed = 0x00000004,
            Encrypted  = 0x00000008,
        };

        std::string name;
        u64 size;
        u32 flags;
        u32 checksum;

        FileInfo();
        FileInfo(const std::string& name, u64 size, u32 flags = 0, u32 checksum = 0);
        ~FileInfo();

        bool isFile() const;
        bool isDirectory() const;
        bool isContainer() const;
        bool isCompressed() const;
        bool isEncrypted() const;
    };

    struct FileIndex
    {
        std::vector<FileInfo> files;

        void emplace(const std::string& name, u64 size, u32 flags, u32 checksum);
        void emplace(const std::string& name, u64 size, u32 flags);
        void emplace(const std::string& name);

        size_t size() const
        {
            return files.size();
        }

        bool empty() const
        {
            return files.empty();
        }

        void clear()
        {
            files.clear();
        }

        FileInfo& operator [] (size_t index)
        {
            return files[index];
        }

        const FileInfo& operator [] (size_t index) const
        {
            return files[index];
        }

        auto begin()
        {
            return files.begin();
        }

        auto end()
        {
            return files.end();
        }

        auto begin() const
        {
            return files.begin();
        }

        auto end() const
        {
            return files.end();
        }

        // Match files in this index against a glob pattern (* and ?).
        // Returns entry names for files only (directories are skipped).
        std::vector<std::string> matchFilenames(std::string_view pattern, bool case_sensitive = false) const;
    };

    // Byte range in an OS file: enough to mmap it or hand it to DirectStorage.
    struct FileRange
    {
        std::string filename;
        u64 offset = 0;
        u64 size = 0;
    };

    // How a file is stored, without mapping or decompressing it.
    struct FileMetadata
    {
        Compressor::Method method = Compressor::NONE; // NONE: stored as-is
        u64 compressed = 0;     // stored bytes
        u64 uncompressed = 0;   // bytes after decompression, same as FileInfo::size

        // The stored bytes in the root OS file. Empty filename when they exist
        // only in memory, e.g. inside a compressed or encrypted container.
        FileRange physical;

        // External code (mmap, DirectStorage, ...) can read the stored bytes
        // straight from the OS file; method tells what decodes them.
        bool isDirectStorage() const
        {
            return !physical.filename.empty();
        }
    };

    // current/total while a container or directory index is built.
    // total is 0 until the mapper knows the file count.
    using IndexCallback = std::function<void(u64 current, u64 total)>;

    class AbstractMapper : protected NonCopyable
    {
    public:
        AbstractMapper() = default;
        virtual ~AbstractMapper() = default;

        // interface
        virtual u64 getSize(const std::string& filename) const = 0;
        virtual bool isFile(const std::string& filename) const = 0;
        virtual void getIndex(FileIndex& index, const std::string& pathname) = 0;
        virtual void getIndex(FileIndex& index, const std::string& pathname, const IndexCallback& callback);
        virtual std::unique_ptr<VirtualMemory> map(const std::string& filename) = 0;

        // Describe a file without mapping it. Returns false when the stored bytes
        // are not one contiguous range with a method in Compressor::Method
        // (split, solid, encrypted, archive-specific codec). physical.offset is
        // relative to the parent memory unless physical.filename is set.
        virtual bool getMetadata(FileMetadata& metadata, const std::string& filename) const;
    };

    using MapperCreateFunc = AbstractMapper* (*)(ConstMemory parent, const std::string& password);

    void registerMapper(MapperCreateFunc create, const std::string& extension);
    bool isMapperRegistered(const std::string& extension);

    class Mapper : public AbstractMapper
    {
    protected:
        std::shared_ptr<Mapper> m_parent_mapper;
        std::vector<std::unique_ptr<VirtualMemory>> m_parent_memories;
        std::vector<std::unique_ptr<AbstractMapper>> m_mappers;
        AbstractMapper* m_current_mapper { nullptr };

        std::string m_basepath;
        std::string m_pathname;

        mutable FileIndex m_index;
        mutable bool m_index_is_dirty = true;
        IndexCallback m_index_callback;

        // OS file and offset of the memory m_current_mapper reads from;
        // empty filename when that memory is not stored as-is in an OS file
        std::string m_location_filename;
        u64 m_location_offset = 0;

        AbstractMapper* createFileMapper(const std::string& basepath);
        std::string parse(const std::string& pathname, const std::string& password);
        bool getEntryMetadata(FileMetadata& metadata, const std::string& name) const;

    public:
        Mapper(const std::string& pathname, const std::string& password);
        Mapper(const std::string& pathname, const IndexCallback& callback, const std::string& password = "");
        Mapper(std::shared_ptr<Mapper> mapper, const std::string& filename, const std::string& password);
        Mapper(ConstMemory memory, const std::string& extension, const std::string& password);
        Mapper(ConstMemory memory, const std::string& extension, const IndexCallback& callback, const std::string& password = "");
        ~Mapper();

        static bool isCustomMapper(const std::string& filename);

        const std::string& basepath() const;
        const std::string& pathname() const;

        const FileIndex& index() const;
        void setIndexCallback(IndexCallback callback);

        // interface
        u64 getSize(const std::string& filename) const override;
        bool isFile(const std::string& filename) const override;
        void getIndex(FileIndex& index, const std::string& pathname) override;
        void getIndex(FileIndex& index, const std::string& pathname, const IndexCallback& callback) override;
        std::unique_ptr<VirtualMemory> map(const std::string& filename) override;
        bool getMetadata(FileMetadata& metadata, const std::string& filename) const override;
    };

} // namespace mango::filesystem
