/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <vector>
#include <algorithm>
#include <string_view>
#include <mango/core/string.hpp>
#include <mango/filesystem/mapper.hpp>
#include <mango/filesystem/path.hpp>

namespace mango::filesystem
{

    // -----------------------------------------------------------------
    // extension registry
    // -----------------------------------------------------------------

    AbstractMapper* createMapperZIP(ConstMemory parent, const std::string& password);
    AbstractMapper* createMapperRAR(ConstMemory parent, const std::string& password);
    AbstractMapper* createMapperHBS(ConstMemory parent, const std::string& password);
    AbstractMapper* createMapperISO(ConstMemory parent, const std::string& password);
    AbstractMapper* createMapper7Z(ConstMemory parent, const std::string& password);

    struct MapperExtension
    {
        MapperCreateFunc create;
        std::string extension;

        MapperExtension(MapperCreateFunc func, const std::string& extension)
            : create(func)
            , extension(extension + "/")
        {
        }
    };

    static
    std::vector<MapperExtension> makeBuiltinMappers()
    {
        std::vector<MapperExtension> extensions;
        extensions.emplace_back(createMapperZIP, ".zip");
        extensions.emplace_back(createMapperZIP, ".cbz");
        extensions.emplace_back(createMapperZIP, ".apk");
        extensions.emplace_back(createMapperZIP, ".zipx");
        extensions.emplace_back(createMapperZIP, ".pk3");
        extensions.emplace_back(createMapperHBS, ".hbs");
        extensions.emplace_back(createMapperRAR, ".rar");
        extensions.emplace_back(createMapperRAR, ".cbr");
        extensions.emplace_back(createMapperISO, ".iso");
#if defined(MANGO_ENABLE_LZMA)
        extensions.emplace_back(createMapper7Z, ".7z");
        extensions.emplace_back(createMapper7Z, ".cb7");
#endif
        return extensions;
    }

    static std::vector<MapperExtension> g_extensions = makeBuiltinMappers();

    static const MapperExtension* findMapperExtension(const std::string& extension);

    void registerMapper(MapperCreateFunc create, const std::string& extension)
    {
        g_extensions.emplace_back(create, toLower(extension));
    }

    bool isMapperRegistered(const std::string& extension)
    {
        return findMapperExtension(toLower(extension)) != nullptr;
    }

    static
    const MapperExtension* findMapperExtension(const std::string& extension)
    {
        for (const auto& node : g_extensions)
        {
            std::string_view node_extension(node.extension);
            node_extension.remove_suffix(1); // remove trailing '/'

            if (extension == node_extension)
            {
                return &node;
            }
        }

        return nullptr;
    }

    // -----------------------------------------------------------------
    // FileInfo
    // -----------------------------------------------------------------

    FileInfo::FileInfo()
        : size(0)
        , flags(0)
    {
    }

    FileInfo::FileInfo(const std::string& name, u64 size, u32 flags, u32 checksum)
        : name(name)
        , size(size)
        , flags(flags)
        , checksum(checksum)
    {
    }

    FileInfo::~FileInfo()
    {
    }

    bool FileInfo::isFile() const
    {
        return (flags & Directory) == 0;
    }

    bool FileInfo::isDirectory() const
    {
        return (flags & Directory) != 0;
    }

    bool FileInfo::isContainer() const
    {
        return (flags & Container) != 0;
    }

    bool FileInfo::isCompressed() const
    {
        return (flags & Compressed) != 0;
    }

    bool FileInfo::isEncrypted() const
    {
        return (flags & Encrypted) != 0;
    }

    // -----------------------------------------------------------------
    // AbstractMapper
    // -----------------------------------------------------------------

    bool AbstractMapper::getMetadata(FileMetadata& metadata, const std::string& filename) const
    {
        MANGO_UNREFERENCED(metadata);
        MANGO_UNREFERENCED(filename);
        return false;
    }

    // -----------------------------------------------------------------
    // FileIndex
    // -----------------------------------------------------------------

    void FileIndex::emplace(const std::string& name, u64 size, u32 flags, u32 checksum)
    {
        if (!name.empty())
        {
            files.emplace_back(name, size, flags, checksum);

            const bool isFile = (flags & FileInfo::Directory) == 0;
            const bool isContainer = (flags & FileInfo::Container) != 0;

            if (isFile && !isContainer && name.back() != '/' && Mapper::isCustomMapper(name))
            {
                // file is a container; add it into the index again
                files.emplace_back(name + "/", 0, flags | FileInfo::Directory | FileInfo::Container);
            }
        }
    }

    void FileIndex::emplace(const std::string& name, u64 size, u32 flags)
    {
        u32 checksum = 0;
        emplace(name, size, flags, checksum);
    }

    void FileIndex::emplace(const std::string& name)
    {
        int flags = 0;

        if (Mapper::isCustomMapper(name))
        {
            flags |= FileInfo::Container;
        }
        else if (name.back() == '/')
        {
            flags |= FileInfo::Directory;
        }

        u64 size = 0; // not required
        files.emplace_back(name, size, flags);
    }

    std::vector<std::string> FileIndex::matchFilenames(std::string_view pattern, bool case_sensitive) const
    {
        std::vector<std::string> matched;
        matched.reserve(files.size());

        std::string pattern_storage;

        if (!case_sensitive)
        {
            pattern_storage = toLower(pattern);
            pattern = pattern_storage;
        }

        for (const FileInfo& info : files)
        {
            if (!info.isFile())
            {
                continue;
            }

            if (case_sensitive)
            {
                if (!isMatch(info.name, pattern))
                {
                    continue;
                }
            }
            else
            {
                if (!isMatch(toLower(info.name), pattern))
                {
                    continue;
                }
            }

            matched.push_back(info.name);
        }

        return matched;
    }

    // -----------------------------------------------------------------
    // Mapper
    // -----------------------------------------------------------------

    namespace
    {
        thread_local IndexCallback t_index_callback;
    }

    const IndexCallback& mapperIndexCallback()
    {
        return t_index_callback;
    }

    void AbstractMapper::getIndex(FileIndex& index, const std::string& pathname, const IndexCallback& callback)
    {
        getIndex(index, pathname);
        if (callback)
            callback(index.size(), index.size());
    }

    Mapper::Mapper(const std::string& pathname, const std::string& password)
    {
        // parse and create mappers
        m_pathname = pathname;
        m_basepath = parse(pathname, password);
    }

    Mapper::Mapper(const std::string& pathname, const IndexCallback& callback, const std::string& password)
        : m_index_callback(callback)
    {
        t_index_callback = callback;
        m_pathname = pathname;
        m_basepath = parse(pathname, password);
        t_index_callback = {};
    }

    Mapper::Mapper(std::shared_ptr<Mapper> mapper, const std::string& pathname, const std::string& password)
    {
        // use parent's mapper
        m_parent_mapper = mapper;
        m_current_mapper = mapper->m_current_mapper;
        m_location_filename = mapper->m_location_filename;
        m_location_offset = mapper->m_location_offset;
        m_index_callback = mapper->m_index_callback;

        // parse and create mappers
        m_pathname = mapper->m_pathname + pathname;
        m_basepath = parse(mapper->m_basepath + pathname, password);
    }

    Mapper::Mapper(ConstMemory memory, const std::string& extension, const std::string& password)
    {
        std::string ext = toLower(extension);
        const MapperExtension* node = findMapperExtension(ext);
        if (node)
        {
            AbstractMapper* mapper = node->create(memory, password);
            m_mappers.emplace_back(mapper);
            m_current_mapper = mapper;
            m_pathname = "@memory" + extension + "/";
        }
    }

    Mapper::Mapper(ConstMemory memory, const std::string& extension, const IndexCallback& callback, const std::string& password)
        : m_index_callback(callback)
    {
        t_index_callback = callback;
        std::string ext = toLower(extension);
        const MapperExtension* node = findMapperExtension(ext);
        if (node)
        {
            AbstractMapper* mapper = node->create(memory, password);
            m_mappers.emplace_back(mapper);
            m_current_mapper = mapper;
            m_pathname = "@memory" + extension + "/";
        }
        t_index_callback = {};
    }

    void Mapper::setIndexCallback(IndexCallback callback)
    {
        m_index_callback = std::move(callback);
    }

    Mapper::~Mapper()
    {
    }

    std::string Mapper::parse(const std::string& pathname, const std::string& password)
    {
        if (!m_current_mapper)
        {
            m_current_mapper = createFileMapper("");
        }

        std::string lowercase = toLower(pathname);
        std::string_view remain = lowercase;

        size_t offset = 0;

        for ( ; offset < pathname.length(); )
        {
            AbstractMapper* mapper = nullptr;

            for (const auto& node : g_extensions)
            {
                size_t n = remain.find(node.extension);
                if (n != std::string::npos)
                {
                    // update string position to skip extension (example: ".zip/")
                    n += node.extension.length();

                    // resolve container filename (example: "foo/bar/data.zip")
                    std::string container = pathname.substr(offset, n - 1);

                    if (m_current_mapper->isFile(container))
                    {
                        std::unique_ptr<VirtualMemory> memory = m_current_mapper->map(container);

                        // The nested container stays addressable in the OS file only
                        // when it is stored there as-is.
                        FileMetadata location;
                        const bool stored = getEntryMetadata(location, container) &&
                            location.method == Compressor::NONE && location.isDirectStorage();
                        m_location_filename = stored ? location.physical.filename : std::string();
                        m_location_offset = stored ? location.physical.offset : 0;

                        mapper = node.create(*memory, password);
                        m_parent_memories.push_back(std::move(memory));
                        m_mappers.emplace_back(mapper);
                        m_current_mapper = mapper;

                        offset += n;
                        remain.remove_prefix(n);
                        break;
                    }
                }
            }

            if (!mapper)
            {
                // no containers detected in remaining pathname
                break;
            }
        }

        return pathname.substr(offset);
    }

    bool Mapper::isCustomMapper(const std::string& filename)
    {
        const std::string extension = toLower(getExtension(filename));
        const MapperExtension* node = findMapperExtension(extension);
        return node != nullptr;
    }

    const std::string& Mapper::basepath() const
    {
        return m_basepath;
    }

    const std::string& Mapper::pathname() const
    {
        return m_pathname;
    }

    const FileIndex& Mapper::index() const
    {
        if (m_index_is_dirty)
        {
            m_index.clear();
            if (m_current_mapper)
            {
                if (m_index_callback)
                    m_current_mapper->getIndex(m_index, m_basepath, m_index_callback);
                else
                    m_current_mapper->getIndex(m_index, m_basepath);
            }
            m_index_is_dirty = false;
        }
        return m_index;
    }

    u64 Mapper::getSize(const std::string& filename) const
    {
        if (!m_current_mapper)
            return 0;

        // Match map(): FileMapper stores an empty root; logical files are under m_basepath.
        return m_current_mapper->getSize(m_basepath + filename);
    }

    bool Mapper::isFile(const std::string& filename) const
    {
        if (!m_current_mapper)
            return false;

        return m_current_mapper->isFile(m_basepath + filename);
    }

    void Mapper::getIndex(FileIndex& index, const std::string& pathname)
    {
        if (!m_current_mapper)
            return;

        if (m_index_callback)
            m_current_mapper->getIndex(index, pathname, m_index_callback);
        else
            m_current_mapper->getIndex(index, pathname);
    }

    void Mapper::getIndex(FileIndex& index, const std::string& pathname, const IndexCallback& callback)
    {
        if (!m_current_mapper)
            return;

        m_current_mapper->getIndex(index, pathname, callback);
    }

    std::unique_ptr<VirtualMemory> Mapper::map(const std::string& filename)
    {
        if (!m_current_mapper)
            return nullptr;

        return m_current_mapper->map(m_basepath + filename);
    }

    bool Mapper::getEntryMetadata(FileMetadata& metadata, const std::string& name) const
    {
        metadata = FileMetadata();

        if (!m_current_mapper || !m_current_mapper->getMetadata(metadata, name))
            return false;

        if (!metadata.isDirectStorage())
        {
            // physical.offset is relative to the container memory
            if (m_location_filename.empty() || metadata.physical.size != metadata.compressed)
            {
                metadata.physical = FileRange();
            }
            else
            {
                metadata.physical.filename = m_location_filename;
                metadata.physical.offset += m_location_offset;
            }
        }

        return true;
    }

    bool Mapper::getMetadata(FileMetadata& metadata, const std::string& filename) const
    {
        return getEntryMetadata(metadata, m_basepath + filename);
    }

} // namespace mango::filesystem
