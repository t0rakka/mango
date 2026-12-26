/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2025 Twilight Finland 3D Oy Ltd. All rights reserved.
*/

#include <algorithm>
#include <exception>
#include <mutex>
#include <vector>

#include <mango/core/compress.hpp>
#include <mango/core/exception.hpp>
#include <mango/core/buffer.hpp>
#include <mango/core/bits.hpp>
#include <mango/core/endian.hpp>
#include <mango/core/pointer.hpp>
#include <mango/math/math.hpp>

#include <mango/core/adler32.hpp>

#if defined(MANGO_ENABLE_ZLIB)
    #include <zlib.h>
#endif

#if defined(MANGO_ENABLE_LIBDEFLATE)
    #include <libdeflate.h>
#endif

#include <inflatelib.h>

#include "../../external/lzav/lzav.h"

#if defined(MANGO_ENABLE_ZSTD)
    #define ZSTD_DISABLE_DEPRECATE_WARNINGS
    #include <zstd.h>
#endif

#if defined(MANGO_ENABLE_LZ4)
    #include <lz4.h>
    #include <lz4hc.h>
#endif

#if defined(MANGO_ENABLE_LZFSE)
    #include "../../external/lzfse/lzfse.h"
#endif

#if defined(MANGO_ENABLE_LZMA)
    #include "../../external/lzma/Alloc.h"
    #include "../../external/lzma/LzmaDec.h"
    #include "../../external/lzma/LzmaEnc.h"
    #include "../../external/lzma/Lzma2Dec.h"
    #include "../../external/lzma/Lzma2Enc.h"
    #include "../../external/lzma/Ppmd8.h"
#endif

#if defined(MANGO_ENABLE_BZIP2)
    #include <bzlib.h>
#endif

namespace mango
{
namespace
{
    // Do not unwind through a C codec. Finish releasing its state before
    // propagating an exception from the caller's sink.
    struct Output
    {
        const CompressionCallback* commit = nullptr;
        size_t limit = size_t(-1);
        unsigned threads = 1;
        Memory dest;
        u8 overflow = 0;
        size_t consumed = 0;
        CompressionStatus status;
        std::exception_ptr exception;

        explicit Output(Memory memory) : dest(memory) {}
        Output(const CompressionCallback& callback, size_t maxSize) : commit(&callback), limit(maxSize) {}

        // For pull-style codecs the caller's buffer is the output window.
        // One spare byte lets codecs finish a precisely full destination
        // without writing past it. emit() rejects any actual overflow.
        Memory window(Buffer& scratch)
        {
            if (commit)
                return {scratch.data(), scratch.size()};
            return dest.size ? dest : Memory(&overflow, 1);
        }

        bool emit(ConstMemory bytes, size_t input) noexcept
        {
            if (!status.success)
                return false;
            if (!bytes.size && input == consumed)
                return true;
            consumed = input;
            if (!commit)
            {
                if (bytes.size > dest.size)
                {
                    status.setError("Insufficient compression output buffer.");
                    return false;
                }
                if (bytes.size)
                {
                    if (bytes.address != dest.address)
                        std::memcpy(dest.address, bytes.address, bytes.size);
                    dest.address += bytes.size;
                    dest.size -= bytes.size;
                    status.size += bytes.size;
                }
                return true;
            }
            do
            {
                const size_t n = std::min(bytes.size, limit);
                try
                {
                    if (!(*commit)({bytes.address, n}, consumed))
                    {
                        status.setError("Compression cancelled.");
                        return false;
                    }
                }
                catch (...)
                {
                    exception = std::current_exception();
                    status.success = false;
                    return false;
                }
                status.size += n;
                if (n == bytes.size)
                    break;
                bytes.address += n;
                bytes.size -= n;
            } while (true);
            return true;
        }

        CompressionStatus finish(size_t size)
        {
            if (status.success)
                emit({}, size);
            if (exception)
                std::rethrow_exception(exception);
            return status;
        }
    };

    using Encoder = void (*)(Output&, ConstMemory, int);

    CompressionStatus toBuffer(Encoder encode, Memory dest, ConstMemory source, int level)
    {
        Output out(dest);
        encode(out, source, level);
        return out.finish(source.size);
    }
}


// ----------------------------------------------------------------------------
// nocompress
// ----------------------------------------------------------------------------

namespace nocompress
{

    size_t bound(size_t size)
    {
        return size;
    }

    static void encode(Output& out, ConstMemory source, int)
    {
        for (size_t pos = 0; pos < source.size;)
        {
            size_t n = std::min(source.size - pos, out.limit);
            if (!out.emit({source.address + pos, n}, pos + n))
                return;
            pos += n;
        }
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        return toBuffer(encode, dest, source, level);
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        std::memcpy(dest.address, source.address, source.size);

        CompressionStatus status;
        status.size = source.size;
        return status;
    }

} // namespace nocompress

// ----------------------------------------------------------------------------
// lz4
// ----------------------------------------------------------------------------

#if defined(MANGO_ENABLE_LZ4)

namespace lz4
{

    size_t bound(size_t size)
    {
        const int s = int(size);
        return LZ4_compressBound(s);
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        const int source_size = int(source.size);
        const int dest_size = int(dest.size);

        CompressionStatus status;

        if (level <= 1)
            status.size = LZ4_compress_fast(source.cast<const char>(), dest.cast<char>(), source_size, dest_size, 1);
        else
            status.size = LZ4_compress_HC(source.cast<const char>(), dest.cast<char>(), source_size, dest_size,
                                          std::min(level, LZ4HC_CLEVEL_MAX));

        if (!status.size || status.size > dest.size)
        {
            status.setError("[lz4] compression failed.");
        }

        return status;
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        CompressionStatus status;

        int result = LZ4_decompress_safe(source.cast<const char>(), dest.cast<char>(), int(source.size), int(dest.size));
        if (result < 0)
        {
            status.setError("[lz4] decompression failed.");
        }
        else
        {
            status.size = size_t(result);
        }

        return status;
    }

    // stream

    class StreamEncoderLZ4 : public StreamEncoder
    {
    protected:
        LZ4_stream_t* m_stream;
        int m_acceleration;

        char m_buffer[1024 * 128];
        size_t m_offset { 0 };

    public:
        StreamEncoderLZ4(int level)
            : m_acceleration(level)
        {
            m_stream = LZ4_createStream();
        }

        ~StreamEncoderLZ4()
        {
            LZ4_freeStream(m_stream);
        }

        size_t bound(size_t size) const
        {
            const int s = int(size);
            return LZ4_compressBound(s);
        }

        size_t encode(Memory dest, ConstMemory source)
        {
            size_t written = 0;

            for (; source.size > 0;)
            {
                size_t block_size = std::min(size_t(1024 * 64), source.size);

                if (m_offset + block_size > 1024 * 128)
                {
                    m_offset = 0;
                }

                char* temp = m_buffer + m_offset;
                m_offset += block_size;

                std::memcpy(temp, source.address, block_size);
                source.address += block_size;
                source.size -= block_size;

                char* dst = dest.cast<char>();
                int bytes = LZ4_compress_fast_continue(m_stream, temp, dst, int(block_size), int(dest.size), m_acceleration);

                dest.address += bytes;
                dest.size -= bytes;

                written += bytes;
            }

            return written;
        }
    };

    class StreamDecoderLZ4 : public StreamDecoder
    {
    protected:
        LZ4_streamDecode_t* m_stream;

        char m_buffer[1024 * 128];
        size_t m_offset { 0 };

    public:
        StreamDecoderLZ4()
        {
            m_stream = LZ4_createStreamDecode();
        }

        ~StreamDecoderLZ4()
        {
            LZ4_freeStreamDecode(m_stream);
        }

        size_t decode(Memory dest, ConstMemory source)
        {
            size_t written = 0;

            for (; dest.size > 0;)
            {
                size_t block_size = std::min(size_t(1024 * 64), dest.size);

                if (m_offset + block_size > 1024 * 128)
                {
                    m_offset = 0;
                }

                char* temp = m_buffer + m_offset;
                m_offset += block_size;

                const char* src = reinterpret_cast<const char *>(source.address);
                int bytes = LZ4_decompress_safe_continue(m_stream, src, temp, int(source.size), int(block_size));

                source.address += bytes;
                source.size -= bytes;

                std::memcpy(dest.address, temp, block_size);
                dest.address += block_size;
                dest.size -= block_size;

                written += block_size;
            }

            return written;
        }
    };

    std::shared_ptr<StreamEncoder> createStreamEncoder(int level)
    {
        return std::make_shared<StreamEncoderLZ4>(level);
    }

    std::shared_ptr<StreamDecoder> createStreamDecoder()
    {
        return std::make_shared<StreamDecoderLZ4>();
    }

} // namespace lz4

#endif

// ----------------------------------------------------------------------------
// zstd
// ----------------------------------------------------------------------------

namespace zstd
{

#if defined(MANGO_ENABLE_ZSTD)

    size_t bound(size_t size)
    {
        // compression is faster when it has more temporary buffer
        const size_t turbo = 1024 * 128;
        return ZSTD_compressBound(size) + turbo;
    }

    static int compressionLevel(int level)
    {
        return math::clamp(level, 0, ZSTD_maxCLevel());
    }

    static void encode(Output& out, ConstMemory source, int level)
    {
        if (!source.size)
            return;
        std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> ctx(ZSTD_createCCtx(), ZSTD_freeCCtx);
        if (!ctx)
        {
            out.status.setError("[zstd] memory allocation failed");
            return;
        }
        size_t result = ZSTD_CCtx_setParameter(ctx.get(), ZSTD_c_compressionLevel, compressionLevel(level));
        if (!ZSTD_isError(result))
            result = ZSTD_CCtx_setPledgedSrcSize(ctx.get(), source.size);
        Buffer scratch(2 * ZSTD_CStreamOutSize());
        ZSTD_inBuffer input {source.address, 0, 0};
        while (!ZSTD_isError(result))
        {
            input.size += std::min(source.size - input.size, 2 * ZSTD_CStreamInSize());
            auto window = out.window(scratch);
            ZSTD_outBuffer output {window.address, window.size, 0};
            const bool last = input.size == source.size;
            result = ZSTD_compressStream2(ctx.get(), &output, &input, last ? ZSTD_e_end : ZSTD_e_continue);
            if (ZSTD_isError(result))
                break;
            if (!out.emit({window.address, output.pos}, input.pos) || (last && !result))
                return;
        }
        out.status.setError("[zstd] {}", ZSTD_getErrorName(result));
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        // Whole blocks (including HBS) already have contiguous input and output.
        // Keep the streaming work buffers and incremental commits in compressChunks.
        CompressionStatus status;
        if (source.size)
        {
            const size_t result = ZSTD_compress(dest.address, dest.size, source.address, source.size,
                                                compressionLevel(level));
            if (ZSTD_isError(result))
                status.setError("[zstd] {}", ZSTD_getErrorName(result));
            else
                status.size = result;
        }
        return status;
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        size_t x = ZSTD_decompress((void*)dest.address, dest.size,
                                   source.address, source.size);

        CompressionStatus status;

        if (ZSTD_isError(x))
        {
            status.setError("[zstd] {}", ZSTD_getErrorName(x));
        }
        else
        {
            status.size = x;
        }

        return status;
    }

    // stream

    class StreamEncoderZSTD : public StreamEncoder
    {
    protected:
        ZSTD_CStream* z;

    public:
        StreamEncoderZSTD(int level)
        {
            level = compressionLevel(level);
            z = ZSTD_createCStream();
            ZSTD_initCStream(z, level);
        }

        ~StreamEncoderZSTD()
        {
            ZSTD_freeCStream(z);
        }

        size_t bound(size_t size) const
        {
            // compression is faster when it has more temporary buffer
            const size_t turbo = 1024 * 128;
            return ZSTD_compressBound(size) + turbo;
        }

        size_t encode(Memory dest, ConstMemory source)
        {
            ZSTD_inBuffer input;

            input.src = source.address;
            input.size = source.size;
            input.pos = 0;

            ZSTD_outBuffer output;

            output.dst = dest.address;
            output.size = dest.size;
            output.pos = 0;

            for (; input.pos < input.size;)
            {
                ZSTD_compressStream(z, &output, &input);
            }

            ZSTD_flushStream(z, &output);

            return output.pos;
        }
    };

    class StreamDecoderZSTD : public StreamDecoder
    {
    protected:
        ZSTD_DStream* z;

    public:
        StreamDecoderZSTD()
        {
            z = ZSTD_createDStream();
            ZSTD_initDStream(z);
        }

        ~StreamDecoderZSTD()
        {
            ZSTD_freeDStream(z);
        }

        size_t decode(Memory dest, ConstMemory source)
        {
            ZSTD_inBuffer input;

            input.src = source.address;
            input.size = source.size;
            input.pos = 0;

            ZSTD_outBuffer output;

            output.dst = dest.address;
            output.size = dest.size;
            output.pos = 0;

            for (; input.pos < input.size;)
            {
                ZSTD_decompressStream(z, &output, &input);
            }

            return output.pos;
        }
    };

    std::shared_ptr<StreamEncoder> createStreamEncoder(int level)
    {
        return std::make_shared<StreamEncoderZSTD>(level);
    }

    std::shared_ptr<StreamDecoder> createStreamDecoder()
    {
        return std::make_shared<StreamDecoderZSTD>();
    }

#else

    // LIBRARY_ZSTD=OFF: the API stays, every call reports that ZSTD is not available.

    size_t bound(size_t size)
    {
        return size;
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        MANGO_UNREFERENCED(dest);
        MANGO_UNREFERENCED(source);
        MANGO_UNREFERENCED(level);
        CompressionStatus status;
        status.setError("[zstd] support is not enabled.");
        return status;
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        MANGO_UNREFERENCED(dest);
        MANGO_UNREFERENCED(source);
        CompressionStatus status;
        status.setError("[zstd] support is not enabled.");
        return status;
    }

    std::shared_ptr<StreamEncoder> createStreamEncoder(int level)
    {
        MANGO_UNREFERENCED(level);
        MANGO_EXCEPTION("[zstd] support is not enabled.");
    }

    std::shared_ptr<StreamDecoder> createStreamDecoder()
    {
        MANGO_EXCEPTION("[zstd] support is not enabled.");
    }

#endif // defined(MANGO_ENABLE_ZSTD)

} // namespace zstd

// ----------------------------------------------------------------------------
// bzip2
// ----------------------------------------------------------------------------

#if defined(MANGO_ENABLE_BZIP2)

namespace bzip2
{

    size_t bound(size_t size)
    {
        return size + (size / 100) + 600;
    }

    static void encode(Output& out, ConstMemory source, int level)
    {
        Buffer scratch(out.commit ? 128 * 1024 : 0);
        bz_stream stream {};
        if (BZ2_bzCompressInit(&stream, math::clamp(level, 1, 9), 0, 30) != BZ_OK)
        {
            out.status.setError("[bzip2] encoder initialization failed");
            return;
        }
        size_t pos = 0;
        for (;;)
        {
            const size_t n = std::min<size_t>(source.size - pos, 256 * 1024);
            stream.next_in = n ? reinterpret_cast<char*>(const_cast<u8*>(source.address + pos)) : nullptr;
            stream.avail_in = unsigned(n);
            auto window = out.window(scratch);
            const unsigned capacity = unsigned(std::min<size_t>(window.size, UINT32_MAX));
            stream.next_out = reinterpret_cast<char*>(window.address);
            stream.avail_out = capacity;
            const bool last = pos + n == source.size;
            const int result = BZ2_bzCompress(&stream, last ? BZ_FINISH : BZ_RUN);
            if (result != BZ_STREAM_END && result != BZ_RUN_OK && result != BZ_FINISH_OK)
            {
                out.status.setError("[bzip2] compression failed ({})", result);
                break;
            }
            pos += n - stream.avail_in;
            if (!out.emit({window.address, capacity - stream.avail_out}, pos) || result == BZ_STREAM_END)
                break;
        }
        BZ2_bzCompressEnd(&stream);
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        return toBuffer(encode, dest, source, level);
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        if (source.size > UINT32_MAX || dest.size > UINT32_MAX)
        {
            CompressionStatus status;
            status.setError("[bzip2] Input or output exceeds 32-bit limit required by bzip2.");
            return status;
        }

        bz_stream strm {};
        strm.bzalloc = nullptr;
        strm.bzfree = nullptr;
        strm.opaque = nullptr;

        CompressionStatus status;

        int x = BZ2_bzDecompressInit(&strm, 0, 0);
        if (x != BZ_OK)
        {
            status.setError("[bzip2] BZ2_bzDecompressInit() failed.");
            return status;
        }

        strm.next_in = const_cast<char*>(source.cast<const char>());
        strm.avail_in = static_cast<unsigned int>(source.size);
        strm.next_out = dest.cast<char>();
        strm.avail_out = static_cast<unsigned int>(dest.size);

        for (;;)
        {
            x = BZ2_bzDecompress(&strm);
            if (x == BZ_STREAM_END)
                break;
            if (x == BZ_OK)
                continue;
            BZ2_bzDecompressEnd(&strm);
            status.setError("[bzip2] decompression failed.");
            return status;
        }

        BZ2_bzDecompressEnd(&strm);
        status.size = size_t(strm.next_out - dest.cast<char>());
        return status;
    }

} // namespace bzip2

#endif

// ----------------------------------------------------------------------------
// zlib
// ----------------------------------------------------------------------------

namespace zlib
{

#if defined(MANGO_ENABLE_ZLIB)

    static
    const char* get_error_string(int result)
    {
        const char* error = nullptr;
        switch (result)
        {
            default:
            case Z_OK:
                break;
            case Z_MEM_ERROR:
                error = "Z_MEM_ERROR";
                break;
            case Z_BUF_ERROR:
                error = "Z_BUF_ERROR";
                break;
            case Z_STREAM_ERROR:
                error = "Z_STREAM_ERROR";
                break;
        }
        return error;
    }

    size_t bound(size_t size)
    {
        return uLong(::compressBound(uLong(size)));
    }

    static void encode(Output& out, ConstMemory source, int level)
    {
        Buffer scratch(out.commit ? 128 * 1024 : 0);
        z_stream stream {};
        if (deflateInit(&stream, math::clamp(level, 0, 9)) != Z_OK)
        {
            out.status.setError("[zlib] encoder initialization failed");
            return;
        }
        size_t pos = 0;
        for (;;)
        {
            const size_t n = std::min<size_t>(source.size - pos, 256 * 1024);
            stream.next_in = n ? reinterpret_cast<Bytef*>(const_cast<u8*>(source.address + pos)) : nullptr;
            stream.avail_in = unsigned(n);
            auto window = out.window(scratch);
            const unsigned capacity = unsigned(std::min<size_t>(window.size, UINT32_MAX));
            stream.next_out = reinterpret_cast<Bytef*>(window.address);
            stream.avail_out = capacity;
            const bool last = pos + n == source.size;
            const int result = ::deflate(&stream, last ? Z_FINISH : Z_NO_FLUSH);
            if (result != Z_STREAM_END && result != Z_OK)
            {
                out.status.setError("[zlib] compression failed ({})", result);
                break;
            }
            pos += n - stream.avail_in;
            if (!out.emit({window.address, capacity - stream.avail_out}, pos) || result == Z_STREAM_END)
                break;
        }
        deflateEnd(&stream);
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        return toBuffer(encode, dest, source, level);
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        uLongf sourceLen = uLongf(source.size);
        uLongf destLen = uLongf(dest.size);

        int result = uncompress2(dest.address, &destLen, source.address, &sourceLen);
        const char* error = get_error_string(result);

        CompressionStatus status;

        if (error)
        {
            status.setError("[zlib] {}.", error);
        }
        else
        {
            status.size = size_t(destLen);
        }

        return status;
    }

#else

    // LIBRARY_ZLIB=OFF: the zlib stream format is handled by deflate_zlib.

    size_t bound(size_t size)
    {
        return deflate_zlib::bound(size);
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        return deflate_zlib::compress(dest, source, level);
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        return deflate_zlib::decompress(dest, source);
    }

#endif // defined(MANGO_ENABLE_ZLIB)

} // namespace zlib

// ----------------------------------------------------------------------------
// lzfse
// ----------------------------------------------------------------------------

#if defined(MANGO_ENABLE_LZFSE)

namespace lzfse
{

    size_t bound(size_t size)
    {
        // conservative estimate
        return 1024 + size;
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        MANGO_UNREFERENCED(level);

        const size_t scratch_size = lzfse_encode_scratch_size();
        Buffer scratch(scratch_size);
        size_t written = lzfse_encode_buffer(dest.address, dest.size, source, source.size, scratch);

        CompressionStatus status;
        status.size = written;
        return status;
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        const size_t scratch_size = lzfse_decode_scratch_size();
        Buffer scratch(scratch_size);
        size_t written = lzfse_decode_buffer(dest.address, dest.size, source, source.size, scratch);

        CompressionStatus status;
        status.size = written;
        return status;
    }

} // namespace lzfse

#endif

// ----------------------------------------------------------------------------
// lzma
// ----------------------------------------------------------------------------

#if defined(MANGO_ENABLE_LZMA)

namespace lzma
{

    static const char* get_error_string(SRes result)
    {
        const char* error = nullptr;
        if (result != SZ_OK)
        {
            switch (result)
            {
                case SZ_ERROR_DATA: error = "data error"; break;
                case SZ_ERROR_MEM: error = "memory allocation failed"; break;
                case SZ_ERROR_UNSUPPORTED: error = "unsupported properties"; break;
                case SZ_ERROR_INPUT_EOF: error = "insufficient input"; break;
                default: error = "undefined error"; break;
            }
        }
        return error;
    }

    size_t bound(size_t size)
    {
        // NOTE: conservative estimate since the lzma-sdk
        //       cannot provide more accurate value.
        return (size * 3) / 2 + 1024 * 16;
    }

    static void configure(CLzmaEncProps& props, int level, size_t size)
    {
        props.level = math::clamp(level, 0, 9);
        props.reduceSize = size;
        LzmaEncProps_Normalize(&props);
        props.dictSize = std::min<UInt32>(props.dictSize, 64u << 20);
        props.numThreads = 1;
    }

    struct Streams : ISeqInStream, ISeqOutStream, ICompressProgress
    {
        Output& out;
        mutable ConstMemory input;
        // The SDK can write a completed block while another reports progress.
        mutable std::mutex sink;

        Streams(Output& output, ConstMemory source)
            : out(output), input(source)
        {
            Read = [](ISeqInStreamPtr p, void* dest, size_t* size) -> SRes
            {
                auto& memory = static_cast<const Streams*>(p)->input;
                *size = std::min(*size, memory.size);
                if (*size)
                {
                    std::memcpy(dest, memory.address, *size);
                    memory.address += *size;
                    memory.size -= *size;
                }
                return SZ_OK;
            };
            Write = [](ISeqOutStreamPtr p, const void* src, size_t size) -> size_t
            {
                auto& streams = *static_cast<const Streams*>(p);
                std::lock_guard lock(streams.sink);
                auto& output = streams.out;
                return output.emit({static_cast<const u8*>(src), size}, output.consumed) ? size : 0;
            };
            Progress = [](ICompressProgressPtr p, UInt64 input, UInt64) -> SRes
            {
                auto& streams = *static_cast<const Streams*>(p);
                std::lock_guard lock(streams.sink);
                // Keep output flowing immediately, coalesce progress-only calls.
                if (input >= streams.out.consumed && input - streams.out.consumed < 64 * 1024)
                    return SZ_OK;
                return streams.out.emit({}, size_t(input)) ? SZ_OK : SZ_ERROR_PROGRESS;
            };
        }
    };

    static void encode(Output& out, ConstMemory source, int level)
    {
        CLzmaEncProps props;
        LzmaEncProps_Init(&props);
        configure(props, level, source.size);
        props.numThreads = out.threads > 1 ? 2 : 1;
        auto encoder = LzmaEnc_Create(&g_Alloc);
        if (!encoder)
        {
            out.status.setError("[lzma] memory allocation failed");
            return;
        }

        Streams streams(out, source);
        SRes result = LzmaEnc_SetProps(encoder, &props);
        Byte header[LZMA_PROPS_SIZE];
        size_t size = sizeof(header);
        if (result == SZ_OK)
            result = LzmaEnc_WriteProperties(encoder, header, &size);
        if (result == SZ_OK && out.emit({header, size}, 0))
        {
            LzmaEnc_SetDataSize(encoder, source.size);
            result = LzmaEnc_Encode(encoder, &streams, &streams, &streams, &g_Alloc, &g_Alloc);
        }
        LzmaEnc_Destroy(encoder, &g_Alloc, &g_Alloc);
        if (result != SZ_OK && out.status.success)
            out.status.setError("[lzma] {}", get_error_string(result));
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        return toBuffer(encode, dest, source, level);
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        // read props header
        const u8* prop = source.address;
        source.address += LZMA_PROPS_SIZE;
        source.size -= LZMA_PROPS_SIZE;

        SizeT destLen = dest.size;
        SizeT srcLen = source.size;

        ELzmaStatus st;
        SRes result = LzmaDecode(dest.address, &destLen, source.address, &srcLen,
            prop, LZMA_PROPS_SIZE, LZMA_FINISH_ANY, &st, &g_Alloc);

        CompressionStatus status;

        const char* error = get_error_string(result);
        if (error)
        {
            status.setError("[lzma] {}", error);
        }
        else
        {
            status.size = size_t(destLen);
        }

        return status;
    }

} // namespace lzma

#endif

// ----------------------------------------------------------------------------
// lzma2
// ----------------------------------------------------------------------------

#if defined(MANGO_ENABLE_LZMA)

namespace lzma2
{

    size_t bound(size_t size)
    {
        return lzma::bound(size);
    }

    static void encode(Output& out, ConstMemory source, int level)
    {
        CLzma2EncProps props;
        Lzma2EncProps_Init(&props);
        lzma::configure(props.lzmaProps, level, source.size);
        props.numTotalThreads = int(out.threads);
        if (out.threads > 1 && source.size > (1u << 20))
        {
            // Balance blocks across the requested workers. Rounding each
            // share to whole MiB leaves workers idle just above a multiple.
            // Limit dictionary resets on small inputs with a 1 MiB floor.
            constexpr size_t mib = 1u << 20;
            const size_t share = (source.size - 1) / out.threads + 1;
            props.blockSize = std::clamp(share, mib, 32 * mib);
        }
        else if (out.threads > 1)
        {
            props.lzmaProps.numThreads = 2;
            props.numTotalThreads = 2;
        }

        auto encoder = Lzma2Enc_Create(&g_Alloc, &g_Alloc);
        if (!encoder)
        {
            out.status.setError("[lzma2] memory allocation failed");
            return;
        }
        lzma::Streams streams(out, source);
        SRes result = Lzma2Enc_SetProps(encoder, &props);
        if (result == SZ_OK)
        {
            Byte property = Lzma2Enc_WriteProperties(encoder);
            if (out.emit({&property, 1}, 0))
                result = Lzma2Enc_Encode2(encoder, &streams, nullptr, nullptr,
                                          nullptr, source.size ? source.address : &property, source.size, &streams);
        }
        Lzma2Enc_Destroy(encoder);
        if (result != SZ_OK && out.status.success)
            out.status.setError("[lzma2] {}", lzma::get_error_string(result));
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        return toBuffer(encode, dest, source, level);
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        // read props header
        Byte prop = source.address[0];
        source.address++;
        source.size--;

        SizeT destLen = dest.size;
        SizeT srcLen = source.size;

        ELzmaStatus st;
        SRes result = Lzma2Decode(dest.address, &destLen, source.address, &srcLen,
            prop, LZMA_FINISH_ANY, &st, &g_Alloc);

        CompressionStatus status;

        const char* error = lzma::get_error_string(result);
        if (error)
        {
            status.setError("[lzma2] {}", error);
        }
        else
        {
            status.size = size_t(destLen);
        }

        return status;
    }

} // namespace lzma2

#endif

// ----------------------------------------------------------------------------
// ppmd8
// ----------------------------------------------------------------------------

#if defined(MANGO_ENABLE_LZMA)

namespace ppmd8
{

    struct OutputStreamPPMD8 : IByteOut
    {
        Output& out;
        Buffer buffer {128 * 1024};
        size_t offset = 0;
        size_t pos = 0;

        explicit OutputStreamPPMD8(Output& output) : out(output)
        {
            Write = [](IByteOutPtr p, Byte b)
            {
                auto& stream = *const_cast<OutputStreamPPMD8*>(static_cast<const OutputStreamPPMD8*>(p));
                stream.buffer.data()[stream.offset++] = b;
                if (stream.offset == stream.buffer.size())
                    stream.flush();
            };
        }

        void flush()
        {
            out.emit({buffer.data(), offset}, pos);
            offset = 0;
        }
    };

    struct InputStreamPPMD8 : IByteIn
    {
        ConstMemory memory;
        size_t offset;

        InputStreamPPMD8(ConstMemory memory)
            : memory(memory)
            , offset(0)
        {
            Read = read_byte;
        }

        static u8 read_byte(const IByteIn *p)
        {
            InputStreamPPMD8* stream = (InputStreamPPMD8 *) p;
            u8 value = 0;
            if (stream->offset < stream->memory.size)
            {
                value = stream->memory.address[stream->offset++];
            }
            return value;
        }
    };

    size_t bound(size_t size)
    {
        return lzma::bound(size);
    }

    static void encode(Output& out, ConstMemory source, int level)
    {
        const u16 order = u16(math::clamp(level, 2, 16));
        const u16 memory = (order - 1) * 8;
        const u16 header = ((memory - 1) << 4) | (order - 1);
        const u8 bytes[] = {u8(header), u8(header >> 8)};
        if (!out.emit({bytes, 2}, 0))
            return;

        CPpmd8 ppmd;
        OutputStreamPPMD8 stream(out);
        ppmd.Stream.Out = &stream;
        Ppmd8_Construct(&ppmd);
        if (!Ppmd8_Alloc(&ppmd, memory << 20, &g_Alloc))
        {
            out.status.setError("[PPMd] allocation failed");
            return;
        }
        Ppmd8_Init_RangeEnc(&ppmd);
        Ppmd8_Init(&ppmd, order, 0);
        while (stream.pos < source.size && out.status.success)
        {
            Ppmd8_EncodeSymbol(&ppmd, source.address[stream.pos++]);
            if (stream.pos % 131072 == 0)
                stream.flush();
        }
        if (out.status.success)
        {
            Ppmd8_EncodeSymbol(&ppmd, -1);
            Ppmd8_Flush_RangeEnc(&ppmd);
            stream.flush();
        }
        Ppmd8_Free(&ppmd, &g_Alloc);
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        return toBuffer(encode, dest, source, level);
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        // read 2 byte header
        LittleEndianConstPointer p = source.address;
        u16 header = p.read16();
        source.address += 2;
        source.size -= 2;

        // parse header
        u16 opt_order = (header & 0x000f) + 1;
        u16 opt_mem = ((header & 0x0ff0) >> 4) + 1;
        u16 opt_restore = ((header & 0xf000) >> 12);

        CPpmd8 ppmd;

        InputStreamPPMD8 stream(source);
        ppmd.Stream.In = &stream;

        Ppmd8_Construct(&ppmd);
        Ppmd8_Alloc(&ppmd, opt_mem << 20, &g_Alloc);
        Ppmd8_Init_RangeDec(&ppmd);
        Ppmd8_Init(&ppmd, opt_order, opt_restore);

        size_t offset = 0;
        for ( ;; )
        {
            int c = Ppmd8_DecodeSymbol(&ppmd);
            if (c < 0 || offset >= dest.size)
                break;
            dest.address[offset++] = u8(c);
        }

        CompressionStatus status;

        if (!Ppmd8_RangeDec_IsFinishedOK(&ppmd))
        {
            status.setError("[PPMd] decoding error.");
        }

        status.size = offset;
        return status;
    }

} // namespace ppmd

#endif

// ----------------------------------------------------------------------------
// inflatelib
// ----------------------------------------------------------------------------

namespace
{

    using InflateFunc = int (INFLATELIB_CALLCONV *)(inflatelib_stream*);

    // Decodes a raw Deflate or Deflate64 stream; consumed input bytes go to *bytes_in.
    CompressionStatus inflatelib_decompress(Memory dest, ConstMemory source, InflateFunc inflate_func, const char* name, size_t* bytes_in = nullptr)
    {
        inflatelib_stream stream = {};

        CompressionStatus status;

        if (inflatelib_init(&stream) < INFLATELIB_OK)
        {
            status.setError("[{}] initialization failed.", name);
            return status;
        }

        stream.next_in = source.address;
        stream.avail_in = source.size;
        stream.next_out = dest.address;
        stream.avail_out = dest.size;

        int result = INFLATELIB_OK;
        while (result != INFLATELIB_EOF)
        {
            const uintmax_t total_in = stream.total_in;
            const uintmax_t total_out = stream.total_out;

            result = inflate_func(&stream);
            if (result < INFLATELIB_OK)
            {
                const char* error = stream.error_msg ? stream.error_msg : "decompression failed";
                status.setError("[{}] {}.", name, error);
                break;
            }

            if (result != INFLATELIB_EOF && stream.total_in == total_in && stream.total_out == total_out)
            {
                if (stream.avail_out == 0)
                {
                    status.setError("[{}] insufficient output space.", name);
                }
                else
                {
                    status.setError("[{}] unexpected end of input.", name);
                }
                break;
            }
        }

        inflatelib_destroy(&stream);

        status.size = size_t(stream.total_out);
        if (bytes_in)
        {
            *bytes_in = size_t(stream.total_in);
        }

        return status;
    }

#if !defined(MANGO_ENABLE_LIBDEFLATE)

    // Worst case for stored blocks: 5 header bytes per 65535 byte block, plus slack.
    size_t stored_deflate_bound(size_t size)
    {
        return size + ((size + 65534) / 65535) * 5 + 64;
    }

#endif

} // namespace

// ----------------------------------------------------------------------------
// deflate
// ----------------------------------------------------------------------------

namespace deflate
{

#if defined(MANGO_ENABLE_LIBDEFLATE)

    static
    const char* get_error_string(libdeflate_result result)
    {
        const char* error = nullptr; // default: no error
        switch (result)
        {
            default:
            case LIBDEFLATE_SUCCESS:
                break;
            case LIBDEFLATE_BAD_DATA:
                error = "Bad data";
                break;
            case LIBDEFLATE_SHORT_OUTPUT:
                error = "Short output";
                break;
            case LIBDEFLATE_INSUFFICIENT_SPACE:
                error = "Insufficient space";
                break;
        }
        return error;
    }

    size_t bound(size_t size)
    {
        return libdeflate_deflate_compress_bound(nullptr, size);
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        level = math::clamp(level, 0, 12);

        libdeflate_compressor* compressor = libdeflate_alloc_compressor(level);
        size_t bytes_out = libdeflate_deflate_compress(compressor, source, source.size, dest, dest.size);
        libdeflate_free_compressor(compressor);

        CompressionStatus status;
        if (!bytes_out)
        {
            // libdeflate returns 0 when the output buffer is too small
            status.setError("[deflate] Insufficient space.");
        }
        status.size = bytes_out;
        return status;
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        libdeflate_decompressor* decompressor = libdeflate_alloc_decompressor();

        size_t bytes_out = 0;
        libdeflate_result result = libdeflate_deflate_decompress(decompressor, source, source.size, dest, dest.size, &bytes_out);
        libdeflate_free_decompressor(decompressor);

        CompressionStatus status;

        const char* error = deflate::get_error_string(result);
        if (error)
        {
            status.setError("[deflate] {}.", error);
        }

        status.size = bytes_out;
        return status;
    }

#else

    // LIBRARY_DEFLATE=OFF: decode with inflatelib, no encoder.

    size_t bound(size_t size)
    {
        return stored_deflate_bound(size);
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        MANGO_UNREFERENCED(dest);
        MANGO_UNREFERENCED(source);
        MANGO_UNREFERENCED(level);
        CompressionStatus status;
        status.setError("[deflate] compression is not enabled.");
        return status;
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        return inflatelib_decompress(dest, source, inflatelib_inflate, "deflate");
    }

#endif // defined(MANGO_ENABLE_LIBDEFLATE)

} // namespace deflate

// ----------------------------------------------------------------------------
// deflate_zlib
// ----------------------------------------------------------------------------

namespace deflate_zlib
{

#if defined(MANGO_ENABLE_LIBDEFLATE)

    size_t bound(size_t size)
    {
        return libdeflate_zlib_compress_bound(nullptr, size);
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        level = math::clamp(level, 0, 12);

        libdeflate_compressor* compressor = libdeflate_alloc_compressor(level);
        size_t bytes_out = libdeflate_zlib_compress(compressor, source, source.size, dest, dest.size);
        libdeflate_free_compressor(compressor);

        CompressionStatus status;
        if (!bytes_out)
        {
            // libdeflate returns 0 when the output buffer is too small
            status.setError("[deflate.zlib] Insufficient space.");
        }
        status.size = bytes_out;
        return status;
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        libdeflate_decompressor* decompressor = libdeflate_alloc_decompressor();

        size_t bytes_out = 0;
        libdeflate_result result = libdeflate_zlib_decompress(decompressor, source, source.size, dest, dest.size, &bytes_out);
        libdeflate_free_decompressor(decompressor);

        CompressionStatus status;

        const char* error = deflate::get_error_string(result);
        if (error)
        {
            status.setError("[deflate.zlib] {}.", error);
        }

        status.size = bytes_out;
        return status;
    }

    CompressionStatus decompress_ex(Memory dest, ConstMemory source, size_t& bytes_in)
    {
        libdeflate_decompressor* decompressor = libdeflate_alloc_decompressor();

        size_t bytes_out = 0;
        bytes_in = 0;
        libdeflate_result result = libdeflate_zlib_decompress_ex(decompressor, source, source.size, dest, dest.size, &bytes_in, &bytes_out);
        libdeflate_free_decompressor(decompressor);

        CompressionStatus status;

        const char* error = deflate::get_error_string(result);
        if (error)
        {
            status.setError("[deflate.zlib] {}.", error);
        }

        status.size = bytes_out;
        return status;
    }

#else

    // LIBRARY_DEFLATE=OFF: encode with zlib when it is enabled; decode with inflatelib.

    size_t bound(size_t size)
    {
#if defined(MANGO_ENABLE_ZLIB)
        return zlib::bound(size);
#else
        return stored_deflate_bound(size) + 6; // zlib header and adler32
#endif
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
#if defined(MANGO_ENABLE_ZLIB)
        return zlib::compress(dest, source, level);
#else
        MANGO_UNREFERENCED(dest);
        MANGO_UNREFERENCED(source);
        MANGO_UNREFERENCED(level);
        CompressionStatus status;
        status.setError("[deflate.zlib] compression is not enabled.");
        return status;
#endif
    }

    CompressionStatus decompress_ex(Memory dest, ConstMemory source, size_t& bytes_in)
    {
        CompressionStatus status;
        bytes_in = 0;

        // zlib header (RFC 1950): CM = 8, CINFO <= 7, no preset dictionary, header check
        if (source.size < 6)
        {
            status.setError("[deflate.zlib] Bad data.");
            return status;
        }

        const u32 cmf = source.address[0];
        const u32 flg = source.address[1];

        if ((cmf & 0x0f) != 8 || (cmf >> 4) > 7 || (flg & 0x20) != 0 || ((cmf << 8) | flg) % 31 != 0)
        {
            status.setError("[deflate.zlib] Bad data.");
            return status;
        }

        size_t deflate_bytes = 0;
        ConstMemory deflate_data = source.slice(2);
        status = inflatelib_decompress(dest, deflate_data, inflatelib_inflate, "deflate.zlib", &deflate_bytes);
        if (!status)
        {
            return status;
        }

        if (deflate_data.size - deflate_bytes < 4)
        {
            status.setError("[deflate.zlib] Bad data.");
            return status;
        }

        const u32 expected = bigEndian::uload32(deflate_data.address + deflate_bytes);
        if (adler32(1, ConstMemory(dest.address, status.size)) != expected)
        {
            status.setError("[deflate.zlib] Bad data.");
            return status;
        }

        bytes_in = 2 + deflate_bytes + 4;
        return status;
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        size_t bytes_in = 0;
        return decompress_ex(dest, source, bytes_in);
    }

#endif // defined(MANGO_ENABLE_LIBDEFLATE)

} // namespace deflate_zlib

// ----------------------------------------------------------------------------
// deflate_gzip
// ----------------------------------------------------------------------------

namespace deflate_gzip
{

#if defined(MANGO_ENABLE_LIBDEFLATE)

    size_t bound(size_t size)
    {
        return libdeflate_gzip_compress_bound(nullptr, size);
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        level = math::clamp(level, 0, 12);

        libdeflate_compressor* compressor = libdeflate_alloc_compressor(level);
        size_t bytes_out = libdeflate_gzip_compress(compressor, source, source.size, dest, dest.size);
        libdeflate_free_compressor(compressor);

        CompressionStatus status;
        if (!bytes_out)
        {
            // libdeflate returns 0 when the output buffer is too small
            status.setError("[deflate.gzip] Insufficient space.");
        }
        status.size = bytes_out;
        return status;
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        libdeflate_decompressor* decompressor = libdeflate_alloc_decompressor();

        size_t bytes_out = 0;
        libdeflate_result result = libdeflate_gzip_decompress(decompressor, source, source.size, dest, dest.size, &bytes_out);
        libdeflate_free_decompressor(decompressor);

        CompressionStatus status;

        const char* error = deflate::get_error_string(result);
        if (error)
        {
            status.setError("[deflate.gzip] {}.", error);
        }

        status.size = bytes_out;
        return status;
    }

#else

    // LIBRARY_DEFLATE=OFF: gzip is not supported.

    size_t bound(size_t size)
    {
        return stored_deflate_bound(size) + 18; // gzip header and trailer
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        MANGO_UNREFERENCED(dest);
        MANGO_UNREFERENCED(source);
        MANGO_UNREFERENCED(level);
        CompressionStatus status;
        status.setError("[deflate.gzip] support is not enabled.");
        return status;
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        MANGO_UNREFERENCED(dest);
        MANGO_UNREFERENCED(source);
        CompressionStatus status;
        status.setError("[deflate.gzip] support is not enabled.");
        return status;
    }

#endif // defined(MANGO_ENABLE_LIBDEFLATE)

} // namespace deflate_gzip

// ----------------------------------------------------------------------------
// deflate64
// ----------------------------------------------------------------------------

namespace deflate64
{

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        return inflatelib_decompress(dest, source, inflatelib_inflate64, "deflate64");
    }

} // namespace deflate64

// ----------------------------------------------------------------------------
// lzav
// ----------------------------------------------------------------------------

namespace lzav
{

    size_t bound(size_t size)
    {
        return size_t(lzav_compress_bound(int(size)));
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        MANGO_UNREFERENCED(level);

        CompressionStatus status;

        status.size = size_t(lzav_compress_default(source.address, dest.address, int(source.size), int(dest.size)));
        if (!status.size && source.size > 0)
        {
            status.setError("[lzav] compression failed.");
        }

        return status;
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        CompressionStatus status;

        int bytes_out = lzav_decompress(source.address, dest.address, int(source.size), int(dest.size));
        if (bytes_out < 0)
        {
            status.setError("[lzav] decompression failed.");
        }

        status.size = size_t(bytes_out);
        return status;
    }

} // namespace lzav

    static Encoder incrementalEncoder(Compressor::Method method)
    {
        switch (method)
        {
            case Compressor::NONE: return nocompress::encode;
#if defined(MANGO_ENABLE_ZSTD)
            case Compressor::ZSTD: return zstd::encode;
#endif
#if defined(MANGO_ENABLE_ZLIB)
            case Compressor::ZLIB: return zlib::encode;
#endif
#if defined(MANGO_ENABLE_BZIP2)
            case Compressor::BZIP2: return bzip2::encode;
#endif
#if defined(MANGO_ENABLE_LZMA)
            case Compressor::LZMA: return lzma::encode;
            case Compressor::LZMA2: return lzma2::encode;
            case Compressor::PPMD8: return ppmd8::encode;
#endif
            default: return nullptr;
        }
    }

    CompressionLevels Compressor::levels() const
    {
        // Inclusive minimum, maximum, fast encode, balanced, fast decode.
        switch (method)
        {
#if defined(MANGO_ENABLE_ZSTD)
            case ZSTD: return {0, ZSTD_maxCLevel(), 1, 2, 2};
#endif
            case LZ4: return {1, 12, 1, 1, 1};
            case ZLIB:
#if defined(MANGO_ENABLE_ZLIB)
                return {0, 9, 1, 6, 3};
#elif defined(MANGO_ENABLE_LIBDEFLATE)
                return {0, 12, 1, 6, 3};
#else
                return {0, 0, 0, 0, 0};
#endif
            case DEFLATE:
            case DEFLATE_ZLIB:
            case DEFLATE_GZIP:
#if defined(MANGO_ENABLE_LIBDEFLATE)
                return {0, 12, 1, 6, 3};
#else
                return {0, 0, 0, 0, 0};
#endif
            case BZIP2: return {1, 9, 1, 6, 1};
            case LZMA:
            case LZMA2: return {0, 9, 0, 5, 1};
            case PPMD8: return {2, 16, 2, 6, 2};
            default: return {0, 0, 0, 0, 0};
        }
    }

    bool Compressor::supportsIncrementalOutput() const
    {
        return compress && incrementalEncoder(method);
    }

    CompressionStatus Compressor::compressChunks(ConstMemory source, const CompressionCallback& commit,
                                                 int level, size_t maxChunkSize) const
    {
        return compressChunks(source, commit, level, maxChunkSize, 1);
    }

    CompressionStatus Compressor::compressChunks(ConstMemory source, const CompressionCallback& commit,
                                                 int level, size_t maxChunkSize, unsigned threads) const
    {
        if (level == -1)
            level = levels().balanced;
        Output out {commit, maxChunkSize};
        out.threads = std::clamp(threads, 1u, 32u);
        if (!commit || !maxChunkSize || !compress || !bound)
            out.status.setError("Invalid compressor or output callback.");
        else if (auto encode = incrementalEncoder(method))
            encode(out, source, level);
        else
        {
            Buffer buffer(bound(source.size));
            auto result = compress(buffer, source, level);
            if (!result.success)
                return result;
            if (result.size > buffer.size())
                out.status.setError("Invalid compressed size.");
            else
                out.emit({buffer.data(), result.size}, source.size);
        }
        return out.finish(source.size);
    }

    const std::vector<Compressor> g_compressors =
    {
        { Compressor::NONE,         "none",         nocompress::bound,   nocompress::compress,   nocompress::decompress },
        // required
#if defined(MANGO_ENABLE_ZSTD)
        { Compressor::ZSTD,         "zstd",         zstd::bound,         zstd::compress,         zstd::decompress },
#endif
        { Compressor::ZLIB,         "zlib",         zlib::bound,         zlib::compress,         zlib::decompress },
        { Compressor::DEFLATE,      "deflate",      deflate::bound,      deflate::compress,      deflate::decompress },
        /* These are not listed on purpose; they exist for zlib compatibility but not for public API usage
        { Compressor::DEFLATE_ZLIB, "deflate.zlib", deflate_zlib::bound, deflate_zlib::compress, deflate_zlib::decompress },
        { Compressor::DEFLATE_GZIP, "deflate.gzip", deflate_gzip::bound, deflate_gzip::compress, deflate_gzip::decompress },
        */
        { Compressor::LZAV,         "lzav",         lzav::bound,         lzav::compress,         lzav::decompress },
        // optional
#if defined(MANGO_ENABLE_BZIP2)
        { Compressor::BZIP2,        "bzip2",        bzip2::bound,        bzip2::compress,        bzip2::decompress },
#endif
#if defined(MANGO_ENABLE_LZ4)
        { Compressor::LZ4,          "lz4",          lz4::bound,          lz4::compress,          lz4::decompress },
#endif
#if defined(MANGO_ENABLE_LZFSE)
        { Compressor::LZFSE,        "lzfse",        lzfse::bound,        lzfse::compress,        lzfse::decompress },
#endif
#if defined(MANGO_ENABLE_LZMA)
        { Compressor::LZMA,         "lzma",         lzma::bound,         lzma::compress,         lzma::decompress },
        { Compressor::LZMA2,        "lzma2",        lzma2::bound,        lzma2::compress,        lzma2::decompress },
        { Compressor::PPMD8,        "ppmd8",        ppmd8::bound,        ppmd8::compress,        ppmd8::decompress },
#endif
    };

    std::vector<Compressor> getCompressors()
    {
        return g_compressors;
    }

    Compressor getCompressor(Compressor::Method method)
    {
        Compressor compressor;

        auto i = std::find_if(g_compressors.begin(), g_compressors.end(),[&] (const Compressor& compressor)
        {
            return method == compressor.method;
        });

        if (i != g_compressors.end())
        {
            compressor = *i;
        }
        else
        {
            MANGO_EXCEPTION("[WARNING] Incorrect compressor (\"{}\").", int(method));
        }

        return compressor;
    }

    Compressor getCompressor(const std::string& name)
    {
        Compressor compressor;

        auto i = std::find_if(g_compressors.begin(), g_compressors.end(),[&] (const Compressor& compressor)
        {
            return name == compressor.name;
        });

        if (i != g_compressors.end())
        {
            compressor = *i;
        }
        else
        {
            MANGO_EXCEPTION("[WARNING] Incorrect compressor (\"{}\").", name);
        }

        return compressor;
    }

    // ----------------------------------------------------------------------------
    // packbits
    // ----------------------------------------------------------------------------

    bool packbits_decompress(Memory output, ConstMemory input)
    {
        while (output.size > 0 && input.size > 0)
        {
            u8 byte = *input.address++;
            --input.size;

            if (byte == 0x80)
            {
                continue;
            }

            int code = s8(byte);

            if (code >= 0)
            {
                int length = 1 + code;

                if (size_t(length) > output.size || size_t(length) > input.size)
                {
                    return false;
                }

                std::memcpy(output.address, input.address, length);

                output.address += length;
                input.address += length;
                output.size -= length;
                input.size -= length;
            }
            else
            {
                int length = 1 - code;

                if (size_t(length) > output.size || input.size < 1)
                {
                    return false;
                }

                u8 value = *input.address++;
                std::memset(output.address, value, length);
                output.address += length;
                input.size -= 1;
                output.size -= length;
            }
        }

        return output.size == 0;
    }

} // namespace mango
