/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <cstdio>
#include <mango/mango.hpp>

using namespace mango;
using namespace mango::filesystem;

namespace
{

    int g_failed = 0;

    void check(bool condition, const std::string& message)
    {
        if (!condition)
        {
            printLine(Print::Error, "FAILED: {}", message);
            ++g_failed;
        }
    }

    std::vector<u8> makeData(size_t size, u32 seed)
    {
        // compressible but not trivial: repeating words with a varying counter
        std::vector<u8> data(size);
        const char* words[] = { "mango ", "tile ", "stream ", "block ", "lane " };
        size_t i = 0;
        u32 counter = seed;
        while (i < size)
        {
            const char* word = words[(counter * 7 + i / 64) % 5];
            for (const char* c = word; *c && i < size; ++c)
                data[i++] = u8(*c);
            if (i < size)
                data[i++] = u8('0' + counter++ % 10);
        }
        return data;
    }

    bool equals(ConstMemory a, ConstMemory b)
    {
        return a.size == b.size && std::memcmp(a.address, b.address, a.size) == 0;
    }

    ConstMemory toMemory(const std::vector<u8>& data)
    {
        return ConstMemory(data.data(), data.size());
    }

    // Read the stored bytes the way external code would: straight from the OS
    // file, then decode them with the reported method.
    bool decodes(const FileMetadata& metadata, ConstMemory expected)
    {
        if (!metadata.isDirectStorage() || metadata.physical.size != metadata.compressed ||
            metadata.uncompressed != expected.size)
            return false;

        File file(metadata.physical.filename);
        ConstMemory whole = file;
        if (metadata.physical.offset + metadata.physical.size > whole.size)
            return false;

        ConstMemory stored = whole.slice(size_t(metadata.physical.offset), size_t(metadata.physical.size));
        if (metadata.method == Compressor::NONE)
            return equals(stored, expected);

        Compressor compressor = getCompressor(metadata.method);
        if (!compressor.decompress)
            return true; // codec not in this build; the range was checked above

        Buffer buffer(size_t(metadata.uncompressed));
        CompressionStatus status = compressor.decompress(buffer, stored);
        return status && status.size == expected.size && equals(buffer, expected);
    }

    // HBS archive writer for the tests: blocks are aligned to 4 KiB.
    class ArchiveBuilder
    {
    public:
        MemoryStream stream;
        std::vector<hbs::Block> blocks;
        std::vector<hbs::File> files;

        ArchiveBuilder()
        {
            LittleEndianStream s = stream;
            s.write32(HBS_MAGIC0);
        }

        u32 addBlock(const std::vector<u8>& data, Compressor::Method method)
        {
            const u64 pad = (4096 - (stream.offset() & 4095)) & 4095;
            std::vector<u8> zeros(size_t(pad), 0);
            stream.write(zeros.data(), zeros.size());

            hbs::Block block;
            block.offset = stream.offset();
            block.uncompressed = data.size();
            block.method = method;

            if (method == Compressor::NONE)
            {
                stream.write(data.data(), data.size());
                block.compressed = data.size();
            }
            else
            {
                Compressor compressor = getCompressor(method);
                Buffer buffer(compressor.bound(data.size()));
                CompressionStatus status = compressor.compress(buffer, toMemory(data), 6);
                stream.write(buffer.data(), status.size);
                block.compressed = status.size;
            }

            ConstMemory bytes = stream;
            block.checksum = crc32c(0, bytes.slice(block.offset, block.compressed));
            blocks.push_back(block);
            return u32(blocks.size() - 1);
        }

        void addFile(const std::string& name, u64 size, std::vector<hbs::File::Segment> segments)
        {
            files.push_back({ name, size, 0, segments });
        }

        std::vector<u8> finish()
        {
            LittleEndianStream s = stream;
            const u64 block_offset = stream.offset();
            hbs::writeBlockArray(s, blocks);
            const u64 file_offset = stream.offset();
            hbs::writeFileArray(s, files);
            ConstMemory bytes = stream;
            hbs::writeIndex(s, block_offset, file_offset, bytes.slice(block_offset, bytes.size - block_offset),
                            crc32c(0, bytes.slice(0, block_offset)));

            ConstMemory memory = stream;
            return std::vector<u8>(memory.address, memory.address + memory.size);
        }
    };

    void writeFile(const std::string& filename, const std::vector<u8>& data)
    {
        OutputFileStream output(filename);
        output.write(data.data(), data.size());
    }

    // Archives in tests/data: whatever an entry reports must be true.
    // expect: 1 must be direct storage, 0 must not be describable, -1 either.
    void checkArchive(const std::string& archive, const std::string& filename, int expect)
    {
        const std::string name = archive + "/" + filename;
        Path path("data/ziptest/" + archive + "/");
        FileMetadata metadata;
        const bool described = path.getMetadata(metadata, filename);

        if (expect == 1)
            check(described && metadata.isDirectStorage(), name + ": direct storage");
        if (expect == 0)
            check(!described, name + ": not describable");

        if (described)
        {
            File file(path, filename);
            check(decodes(metadata, file), name + ": physical range decodes to the file");
        }
    }

} // namespace

int main()
{
    const std::vector<u8> big = makeData(200000, 1);
    const std::vector<u8> alpha = makeData(5000, 3);
    const std::vector<u8> bravo = makeData(7000, 4);
    const std::vector<u8> split0 = makeData(3000, 5);
    const std::vector<u8> split1 = makeData(4000, 6);

    std::vector<u8> stored = alpha;
    stored.insert(stored.end(), bravo.begin(), bravo.end());

    // inner archive: one file per kind of block
    ArchiveBuilder builder;
    const u32 bigBlock = builder.addBlock(big, Compressor::DEFLATE);
    builder.addFile("big.bin", big.size(), { { bigBlock, 0, big.size() } });
    const u32 storedBlock = builder.addBlock(stored, Compressor::NONE);
    builder.addFile("small/a.txt", alpha.size(), { { storedBlock, 0, alpha.size() } });
    builder.addFile("small/b.txt", bravo.size(), { { storedBlock, alpha.size(), bravo.size() } });
    const u32 sharedBlock = builder.addBlock(stored, Compressor::DEFLATE);
    builder.addFile("shared/a.txt", alpha.size(), { { sharedBlock, 0, alpha.size() } });
    builder.addFile("shared/b.txt", bravo.size(), { { sharedBlock, alpha.size(), bravo.size() } });
    const u32 split0Block = builder.addBlock(split0, Compressor::NONE);
    const u32 split1Block = builder.addBlock(split1, Compressor::NONE);
    builder.addFile("split.bin", split0.size() + split1.size(),
        { { split0Block, 0, split0.size() }, { split1Block, split0.size(), split1.size() } });
    const std::vector<u8> inner = builder.finish();
    const std::vector<hbs::Block> innerBlocks = builder.blocks;

    // in-memory container: described, but no OS file behind it
    {
        Path path(toMemory(inner), ".hbs");
        FileMetadata metadata;

        check(path.getMetadata(metadata, "big.bin"), "memory: big.bin");
        check(metadata.method == Compressor::DEFLATE, "memory: big.bin method");
        check(metadata.compressed == innerBlocks[bigBlock].compressed, "memory: big.bin compressed size");
        check(metadata.uncompressed == big.size(), "memory: big.bin uncompressed size");
        check(!metadata.isDirectStorage() && metadata.physical.filename.empty(), "memory: big.bin is not direct storage");

        check(path.getMetadata(metadata, "small/b.txt"), "memory: small/b.txt");
        check(metadata.method == Compressor::NONE && !metadata.isDirectStorage(), "memory: small/b.txt is stored");

        check(!path.getMetadata(metadata, "shared/b.txt"), "memory: file in a shared compressed block is not describable");
        check(!path.getMetadata(metadata, "split.bin"), "memory: multi-block file is not describable");
        check(!path.getMetadata(metadata, "missing.bin"), "memory: missing file");
        check(!path.getMetadata(metadata, "small/"), "memory: folder");
    }

    const std::string innerName = "filesystem_metadata.hbs";
    writeFile(innerName, inner);

    // container on disk: ranges in the OS file
    {
        Path path(innerName + "/");
        FileMetadata metadata;

        check(path.getMetadata(metadata, "big.bin"), "disk: big.bin");
        check(metadata.isDirectStorage() && metadata.physical.filename == innerName, "disk: big.bin filename");
        check(metadata.physical.offset == innerBlocks[bigBlock].offset, "disk: big.bin offset");
        check(metadata.physical.size == innerBlocks[bigBlock].compressed, "disk: big.bin size");
        check(decodes(metadata, toMemory(big)), "disk: big.bin decodes");

        check(path.getMetadata(metadata, "small/b.txt"), "disk: small/b.txt");
        check(metadata.physical.offset == innerBlocks[storedBlock].offset + alpha.size(), "disk: small/b.txt offset");
        check(decodes(metadata, toMemory(bravo)), "disk: small/b.txt bytes");
    }

    // plain file: the whole OS file
    {
        Path path("");
        FileMetadata metadata;
        check(path.getMetadata(metadata, innerName), "plain: file");
        check(metadata.method == Compressor::NONE && metadata.physical.filename == innerName &&
              metadata.physical.offset == 0 && metadata.physical.size == inner.size(), "plain: range");
        check(metadata.compressed == inner.size() && metadata.uncompressed == inner.size(), "plain: size");
    }

    // inner archive stored as-is inside an outer archive: offsets compose
    ArchiveBuilder outerStored;
    const u32 innerStoredBlock = outerStored.addBlock(inner, Compressor::NONE);
    outerStored.addFile("inner.hbs", inner.size(), { { innerStoredBlock, 0, inner.size() } });
    const std::string outerStoredName = "filesystem_metadata_outer.hbs";
    writeFile(outerStoredName, outerStored.finish());

    {
        const u64 expected = outerStored.blocks[innerStoredBlock].offset + innerBlocks[bigBlock].offset;
        FileMetadata metadata;

        Path path(outerStoredName + "/inner.hbs/");
        check(path.getMetadata(metadata, "big.bin"), "nested stored: big.bin");
        check(metadata.physical.filename == outerStoredName && metadata.physical.offset == expected,
            "nested stored: range in the outer file");
        check(decodes(metadata, toMemory(big)), "nested stored: big.bin decodes");

        Path outer(outerStoredName + "/");
        Path child(outer, "inner.hbs/");
        check(child.getMetadata(metadata, "big.bin"), "nested stored via parent Path: big.bin");
        check(metadata.physical.filename == outerStoredName && metadata.physical.offset == expected,
            "nested stored via parent Path: range");
    }

    // inner archive compressed inside an outer archive: described, not direct storage
    ArchiveBuilder outerCompressed;
    const u32 innerCompressedBlock = outerCompressed.addBlock(inner, Compressor::DEFLATE);
    outerCompressed.addFile("inner.hbs", inner.size(), { { innerCompressedBlock, 0, inner.size() } });
    const std::string outerCompressedName = "filesystem_metadata_outer_compressed.hbs";
    writeFile(outerCompressedName, outerCompressed.finish());

    {
        Path path(outerCompressedName + "/inner.hbs/");
        FileMetadata metadata;
        check(path.getMetadata(metadata, "big.bin"), "nested compressed: big.bin");
        check(metadata.method == Compressor::DEFLATE, "nested compressed: method");
        check(!metadata.isDirectStorage(), "nested compressed: not direct storage");
    }

    std::remove(innerName.c_str());
    std::remove(outerStoredName.c_str());
    std::remove(outerCompressedName.c_str());

    // other mappers
    checkArchive("deflate.zip", "test.png", 1);
    checkArchive("bzip2.zip", "test.png", 1);
    checkArchive("lzma.zip", "test.png", 1);
    checkArchive("ppmd.zip", "test.png", 1);
    checkArchive("deflate64.zip", "test.png", 0);
    checkArchive("bzip2_crypto.zip", "test.png", 0);
    checkArchive("aes256.zip", "test.png", 0);
    // The single-file 7z stream has known sizes, but its LZMA properties
    // live in the archive header, outside the packed data.
    if (isMapperRegistered(".7z"))
    {
        Path path("data/ziptest/lzma.7z/");
        FileMetadata metadata;
        check(path.getMetadata(metadata, "test.png"), "lzma.7z/test.png: metadata");
        check(metadata.method == Compressor::LZMA, "lzma.7z/test.png: method");
        check(metadata.compressed == 804 && metadata.uncompressed == 990, "lzma.7z/test.png: sizes");
        check(!metadata.isDirectStorage() && metadata.physical.size == 0, "lzma.7z/test.png: no physical range");
    }
    checkArchive("normal.rar", "lorem-1.txt", -1);
    checkArchive("solid.rar", "lorem-2.txt", -1);
    checkArchive("test.hbs", "lorem-1.txt", -1);

    if (g_failed)
    {
        printLine(Print::Error, "{} test(s) failed.", g_failed);
        return 1;
    }

    printLine("filesystem_metadata: PASSED");
    return 0;
}
