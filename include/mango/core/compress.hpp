/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2024 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <functional>
#include <string>
#include <vector>
#include <memory>
#include <mango/core/configure.hpp>
#include <mango/core/exception.hpp>
#include <mango/core/memory.hpp>

namespace mango
{

    // -----------------------------------------------------------------------
    // stream compression
    // -----------------------------------------------------------------------

    // WARNING! The memory allocation is caller's responsibility; use bound()
    // to get conservative estimate for destination size - the bound is
    // guaranteed to be sufficient.

    // The stream compression interface is abstraction for a stateful block compressor.
    // Each call to encode() will compress a block which can be decoded. The unique
    // feature is that the compressor and decompressor are stateful; the compressor
    // keeps track of what it had compressed before so that data can be compressed
    // efficiently in smaller chunks, which can be decoded individually. The caller
    // is responsible for transmitting the compressed block size - that is NOT part of
    // the protocol. This information is required so that the decompressor can allocate
    // enough memory for the decompressed data. The compressed blocks MUST be decompressed
    // at the same order they were compressed - this is a state machine with two end points:
    // the sender and receiver.

    // This API is useful for transmitting compressed realtime data stream over high latency,
    // low bandwidth connection.

    class StreamEncoder
    {
    public:
        StreamEncoder() {}
        virtual ~StreamEncoder() {}
        virtual size_t bound(size_t size) const = 0;
        virtual size_t encode(Memory dest, ConstMemory source) = 0;
    };

    class StreamDecoder
    {
    public:
        StreamDecoder() {}
        virtual ~StreamDecoder() {}
        virtual size_t decode(Memory dest, ConstMemory source) = 0;
    };

    namespace lz4
    {
        // The stateful LZ4 stream uses acceleration, not the block HC levels.
        std::shared_ptr<StreamEncoder> createStreamEncoder(int level = 4);
        std::shared_ptr<StreamDecoder> createStreamDecoder();
    }

    namespace zstd
    {
        std::shared_ptr<StreamEncoder> createStreamEncoder(int level = 2);
        std::shared_ptr<StreamDecoder> createStreamDecoder();
    }

    // -----------------------------------------------------------------------
    // memory block compression
    // -----------------------------------------------------------------------

    // WARNING!
    // The memory allocation is caller's responsibility;
    // use bound() to get a conservative estimate for the destination size.

    // Native block levels. Compressor::levels() reports the inclusive range
    // and recommended fast, balanced and fast-decode settings. Use maximum
    // for the strongest search. Ratios and decode speed depend on the input.
    //
    // none 0 copies bytes. LZAV and LZFSE have one mode, also numbered 0.
    // Zstd 0 selects Store in archives (native default for direct Zstd calls).
    //   Typical Zstd strategies for inputs above 256 KiB (see zstd clevels.h).
    //   1 fast, 2 fast with larger tables (balanced), 3 double-fast (upstream
    //   default), 4 double-fast with larger tables, 5 greedy, 6 lazy, 7 deeper
    //   lazy, 8 two-step lazy, 9 wider window, 10/11 deeper two-step search,
    //   12 larger tables, 13/14/15 binary-tree lazy with increasing search,
    //   16 optimal parsing, 17 wider optimal search, 18 ultra, 19 two-pass
    //   ultra, 20/21/22 progressively larger windows. 22 is the maximum.
    // LZ4 1 fast (balanced), 2..9 native HC search (9 HC default),
    //   10/11/12 optimal parsing with increasing effort.
    // zlib 0 stored blocks, 1/2/3 fast, 4/5/6 lazy (6 balanced), 7/8/9 dense.
    // libdeflate 0 stored blocks, 1..5 fast, 6 balanced, 7..9 stronger,
    //   10/11/12 expensive near-optimal parsing.
    // bzip2 1..9 select 100..900 kB blocks in 100 kB steps, 6 balanced.
    // LZMA and LZMA2 use SDK levels. 0/1/2/3/4 fast parsing with
    //   64 KiB/256 KiB/1 MiB/4 MiB/16 MiB dictionaries, 5 balanced (32 MiB),
    //   6 normal (64 MiB), 7/8/9 longer matches. Cap dictionaries at 64 MiB
    //   and reduce them for small inputs. SDK presets can coincide at the cap.
    // PPMd8 2..16 select the context order directly, 6 balanced. Model memory
    //   starts at 8 MiB and grows 8 MiB per order, up to 120 MiB.

    struct CompressionLevels
    {
        int minimum;
        int maximum;
        int fast;
        int balanced;
        int fastDecode;

        constexpr int clamp(int level) const
        {
            return level < minimum ? minimum : level > maximum ? maximum : level;
        }
    };

    struct CompressionStatus : Status
    {
        size_t size = 0;

        operator size_t () const
        {
            return size;
        }
    };

    namespace nocompress
    {
        size_t bound(size_t size);
        CompressionStatus compress(Memory dest, ConstMemory source, int level = 0);
        CompressionStatus decompress(Memory dest, ConstMemory source);
    }

    namespace lz4
    {
        size_t bound(size_t size);
        CompressionStatus compress(Memory dest, ConstMemory source, int level = 1);
        CompressionStatus decompress(Memory dest, ConstMemory source);
    }

    namespace zstd
    {
        size_t bound(size_t size);
        CompressionStatus compress(Memory dest, ConstMemory source, int level = 2);
        CompressionStatus decompress(Memory dest, ConstMemory source);
    }

    namespace zlib
    {
        size_t bound(size_t size);
        CompressionStatus compress(Memory dest, ConstMemory source, int level = 6);
        CompressionStatus decompress(Memory dest, ConstMemory source);
    }

    namespace bzip2
    {
        size_t bound(size_t size);
        CompressionStatus compress(Memory dest, ConstMemory source, int level = 6);
        CompressionStatus decompress(Memory dest, ConstMemory source);
    }

    namespace lzfse
    {
        size_t bound(size_t size);
        CompressionStatus compress(Memory dest, ConstMemory source, int level = 0);
        CompressionStatus decompress(Memory dest, ConstMemory source);
    }

    namespace lzma
    {
        size_t bound(size_t size);
        CompressionStatus compress(Memory dest, ConstMemory source, int level = 5);
        CompressionStatus decompress(Memory dest, ConstMemory source);
    }

    namespace lzma2
    {
        size_t bound(size_t size);
        CompressionStatus compress(Memory dest, ConstMemory source, int level = 5);
        CompressionStatus decompress(Memory dest, ConstMemory source);
    }

    namespace ppmd8
    {
        size_t bound(size_t size);
        CompressionStatus compress(Memory dest, ConstMemory source, int level = 6);
        CompressionStatus decompress(Memory dest, ConstMemory source);
    }

    namespace deflate
    {
        size_t bound(size_t size);
        CompressionStatus compress(Memory dest, ConstMemory source, int level = 6);
        CompressionStatus decompress(Memory dest, ConstMemory source);
    }

    namespace deflate_zlib
    {
        size_t bound(size_t size);
        CompressionStatus compress(Memory dest, ConstMemory source, int level = 6);
        CompressionStatus decompress(Memory dest, ConstMemory source);

        // decompress() for a zlib stream followed by other data: bytes_in receives
        // the size of the zlib stream (header and adler32 included).
        CompressionStatus decompress_ex(Memory dest, ConstMemory source, size_t& bytes_in);
    }

    namespace deflate_gzip
    {
        size_t bound(size_t size);
        CompressionStatus compress(Memory dest, ConstMemory source, int level = 6);
        CompressionStatus decompress(Memory dest, ConstMemory source);
    }

    namespace deflate64
    {
        CompressionStatus decompress(Memory dest, ConstMemory source);
    }

    namespace lzav
    {
        size_t bound(size_t size);
        CompressionStatus compress(Memory dest, ConstMemory source, int level = 0);
        CompressionStatus decompress(Memory dest, ConstMemory source);
    }

    // -----------------------------------------------------------------------
    // Compressor
    // -----------------------------------------------------------------------

    // Optional API to give compressors a name; the compression functions
    // can be used as-is but this allows to enumerate them or ask them by name.

    // A single encoded stream delivered in order on the calling thread.
    // Append each transient span before returning. Bytes consumed is cumulative,
    // and a progress-only notification has an empty span. False cancels encoding.
    // Discard all output on failure. Chunk boundaries are not decode boundaries.
    using CompressionCallback = std::function<bool(ConstMemory bytes, size_t consumed)>;

    struct Compressor
    {
        enum Method
        {
            NONE = 0,
            // required
            ZSTD,
            ZLIB,
            DEFLATE,
            DEFLATE_ZLIB,
            DEFLATE_GZIP,
            LZAV,
            // optional
            BZIP2,
            LZ4,
            LZFSE,
            LZMA,
            LZMA2,
            PPMD8,
        } method = NONE;
        std::string name;

        size_t (*bound)(size_t size) = nullptr;
        CompressionStatus (*compress)(Memory dest, ConstMemory source, int level) = nullptr;
        CompressionStatus (*decompress)(Memory dest, ConstMemory source) = nullptr;

        CompressionLevels levels() const;

        // Native incremental output avoids a full compressed temporary. Other
        // encoders finish into a temporary first, then deliver bounded slices.
        bool supportsIncrementalOutput() const;
        // Omitted level (-1) selects levels().balanced.
        CompressionStatus compressChunks(ConstMemory source, const CompressionCallback& commit,
                                         int level = -1, size_t maxChunkSize = 128 * 1024) const;

        // Opt in to SDK threads (LZMA: match finder, LZMA2: independent
        // blocks). Other codecs ignore the hint. Calls to commit are serialized
        // but may originate on SDK workers. Block boundaries can affect ratio.
        CompressionStatus compressChunks(ConstMemory source, const CompressionCallback& commit,
                                         int level, size_t maxChunkSize, unsigned threads) const;

        // HBS (Hierarchical Block Storage) layout
        u32 alignment = 1; // alignment is the alignment of the blocks in the file.
        bool singleBlock = false; // singleBlock is one file per block: no merge with neighbours and no split of a large file.
    };

    std::vector<Compressor> getCompressors();
    Compressor getCompressor(Compressor::Method method);
    Compressor getCompressor(const std::string& name);

    // -----------------------------------------------------------------------
    // packbits decompressor
    // -----------------------------------------------------------------------

    bool packbits_decompress(Memory output, ConstMemory input);

} // namespace mango
