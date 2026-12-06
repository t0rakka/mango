/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2025 Twilight Finland 3D Oy Ltd. All rights reserved.
*/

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

#if defined(MANGO_ENABLE_ISAL)
    // Why you have to be like that.. on Windows we assume VCPKG packaging for others BREW/APT
    #if defined(MANGO_PLATFORM_WINDOWS)
        #include <isal/igzip_lib.h>
    #else
        #include <isa-l/igzip_lib.h>
    #endif
#endif

namespace mango
{

// ----------------------------------------------------------------------------
// nocompress
// ----------------------------------------------------------------------------

namespace nocompress
{

    size_t bound(size_t size)
    {
        return size;
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        MANGO_UNREFERENCED(level);

        std::memcpy(dest.address, source.address, source.size);

        CompressionStatus status;
        status.size = source.size;
        return status;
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

        level = math::clamp(level, 0, 10);

        if (level > 6)
        {
            const int compression_level = 1 + (level - 7) * 5;
            status.size = LZ4_compress_HC(source.cast<const char>(), dest.cast<char>(), source_size, dest_size, compression_level);
        }
        else
        {
            const int acceleration = 19 - level * 3;
            status.size = LZ4_compress_fast(source.cast<const char>(), dest.cast<char>(), source_size, dest_size, acceleration);
        }

	    if (status.size > dest.size)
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

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        CompressionStatus status;

        // zstd compress does not support encoding of empty source
        if (source.size)
        {
            level = math::clamp(level * 2, 1, 20);

            const size_t x = ZSTD_compress(dest.address, dest.size,
                                        source.address, source.size, level);

            if (ZSTD_isError(x))
            {
                status.setError("[zstd] {}", ZSTD_getErrorName(x));
            }

            status.size = x;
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
            level = math::clamp(level * 2, 1, 20);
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

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        if (source.size > UINT32_MAX || dest.size > UINT32_MAX)
        {
            CompressionStatus status;
            status.setError("[bzip2] Input or output exceeds 32-bit limit required by bzip2.");
            return status;
        }

        const int blockSize100k = math::clamp(level, 1, 9);

        bz_stream strm {};
        strm.bzalloc = nullptr;
        strm.bzfree = nullptr;
        strm.opaque = nullptr;

        CompressionStatus status;

        int x = BZ2_bzCompressInit(&strm, blockSize100k, 0, 30);
        if (x != BZ_OK)
        {
            status.setError("[bzip2] BZ2_bzCompressInit() failed.");
            return status;
        }

        strm.next_in = const_cast<char*>(source.cast<const char>());
        strm.avail_in = static_cast<unsigned int>(source.size);
        strm.next_out = dest.cast<char>();
        strm.avail_out = static_cast<unsigned int>(dest.size);

        for (;;)
        {
            x = BZ2_bzCompress(&strm, BZ_FINISH);
            if (x == BZ_STREAM_END)
                break;
            if (x == BZ_FINISH_OK)
                continue;
            BZ2_bzCompressEnd(&strm);
            status.setError("[bzip2] compression failed.");
            return status;
        }

        BZ2_bzCompressEnd(&strm);
        status.size = dest.size - strm.avail_out;
        return status;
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

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        level = math::clamp(level, 0, 9);

        uLongf destLen = uLongf(dest.size);

        int result = ::compress2(dest.address, &destLen, source.address, uLong(source.size), level);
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

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        CLzmaEncProps props;
        LzmaEncProps_Init(&props);

        level = math::clamp(level - 1, 0, 9);

        props.level = level; // [0, 9] (default: 5)
        props.dictSize = 2048 << level; // use (1 << N) or (3 << N). 4 KB < dictSize <= 128 MB
        props.lc = 3; // [0, 8] (default: 3)
        props.lp = 0; // [0, 4] (default: 0)
        props.pb = 2; // [0, 4] (default: 2)
        props.fb = 32; // [5, 273] (default: 32)
        props.numThreads = 1;

        u8* start = dest.address;

        // write the 5 byte props header before compressed data
        u8* props_output = dest.address;
        SizeT props_output_size = LZMA_PROPS_SIZE;
        dest.address += LZMA_PROPS_SIZE;
        dest.size -= LZMA_PROPS_SIZE;

        SizeT dest_length = dest.size;
        SizeT source_length = source.size;

        SRes result = LzmaEncode(
            dest.address, &dest_length, source.address, source_length,
            &props, props_output, &props_output_size, 0,
            nullptr, &g_Alloc, &g_Alloc);

        CompressionStatus status;

        const char* error = get_error_string(result);
        if (error)
        {
            status.setError("[lzma] {}", error);
        }

        status.size = dest.address + dest_length - start;
        return status;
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

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        CLzma2EncProps props;
        Lzma2EncProps_Init(&props);
        Lzma2EncProps_Normalize(&props);

        level = math::clamp(level, 0, 10);

        CLzma2EncHandle encoder = Lzma2Enc_Create(&g_Alloc, &g_Alloc);

        Lzma2Enc_SetProps(encoder, &props);
        Byte p = Lzma2Enc_WriteProperties(encoder);

        u8* start = dest.address;

        // write props header
        dest.address[0] = p;
        dest.address++;
        dest.size--;

        Byte *outBuf = dest.address;
        size_t outBufSize = dest.size;

        const Byte *inData = source.address;
        size_t inDataSize = source.size;

        SRes result = Lzma2Enc_Encode2(encoder,
            nullptr, outBuf, &outBufSize,
            nullptr, inData, inDataSize, nullptr);

        Lzma2Enc_Destroy(encoder);

        CompressionStatus status;

        const char* error = lzma::get_error_string(result);
        if (error)
        {
            status.setError("[lzma2] {}", error);
        }

        status.size = dest.address + outBufSize - start;
        return status;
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
        Memory memory;
        size_t offset;

        OutputStreamPPMD8(Memory memory)
            : memory(memory)
            , offset(0)
        {
            Write = write_byte;
        }

        static void write_byte(const IByteOut *p, Byte b)
        {
            OutputStreamPPMD8* stream = (OutputStreamPPMD8 *) p;
            if (stream->offset < stream->memory.size)
            {
                stream->memory.address[stream->offset++] = b;
            }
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

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        u8* start = dest.address;

        level = math::clamp(level, 0, 10);

        // encoding parameters
        u16 opt_order = level + 2; // 2..16
        u16 opt_mem = 8 + level * 12; // 1..256 MB
        u16 opt_restore = 0; // 0..2 (only restore mode 0 works reliably)

        // compute header
        u16 header = (opt_restore << 12) | ((opt_mem - 1) << 4) | (opt_order - 1);

        // write header
        LittleEndianPointer p = dest.address;
        p.write16(header);
        dest.address += 2;
        dest.size -= 2;

        CPpmd8 ppmd;

        OutputStreamPPMD8 stream(dest);
        ppmd.Stream.Out = &stream;

        Ppmd8_Construct(&ppmd);
        Ppmd8_Alloc(&ppmd, opt_mem << 20, &g_Alloc);
        Ppmd8_Init_RangeEnc(&ppmd);
        Ppmd8_Init(&ppmd, opt_order, 0);

        for (size_t i = 0; i < source.size; ++i)
        {
            Ppmd8_EncodeSymbol(&ppmd, source.address[i]);
        }

        Ppmd8_EncodeSymbol(&ppmd, -1); // EndMark
        Ppmd8_Flush_RangeEnc(&ppmd);
        Ppmd8_Free(&ppmd, &g_Alloc);

        CompressionStatus status;
        status.size = stream.memory.address + stream.offset - start;
        return status;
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
        level = math::clamp(level, 1, 10);
        if (level >= 8) level = (level * 12) / 10;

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
        level = math::clamp(level, 1, 10);
        if (level >= 8) level = (level * 12) / 10;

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
        level = math::clamp(level, 1, 10);
        if (level >= 8) level = (level * 12) / 10;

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

// ----------------------------------------------------------------------------
// isal
// ----------------------------------------------------------------------------

namespace isal
{

#if defined(MANGO_ENABLE_ISAL)

    size_t bound(size_t size)
    {
        // ISAL has no bound API; stateless docs say max expansion is input + stored
        // block header(s). Raw DEFLATE worst-case bound matches libdeflate.
        const size_t safety_margin = 2048;
        return deflate::bound(size) + safety_margin;
    }

    CompressionStatus compress(Memory dest, ConstMemory source, int level)
    {
        isal_zstream stream;
        isal_deflate_stateless_init(&stream);

        stream.next_in = const_cast<u8*>(source.address);
        stream.avail_in = u32(source.size);
        stream.next_out = dest.address;
        stream.avail_out = u32(dest.size);

        size_t level_buffer_size = 0;
        stream.level = 0;

        switch (level)
        {
            case 0:
            case 1:
            case 2:
                stream.level = 0;
                level_buffer_size = ISAL_DEF_LVL0_DEFAULT;
                break;

            case 3:
            case 4:
            case 5:
                stream.level = 1;
                level_buffer_size = ISAL_DEF_LVL1_DEFAULT;
                break;

            case 6:
            case 7:
            case 8:
                stream.level = 2;
                level_buffer_size = ISAL_DEF_LVL2_DEFAULT;
                break;

            case 9:
            case 10:
                stream.level = 3;
                level_buffer_size = ISAL_DEF_LVL3_DEFAULT;
                break;
        }

        Buffer temp(level_buffer_size);

        stream.level_buf_size = static_cast<uint32_t>(temp.size());
        stream.level_buf = temp.data();

        CompressionStatus status;

        int s = isal_deflate_stateless(&stream);

        const char* error = nullptr;
        switch (s)
        {
            case COMP_OK:
                status.size = stream.total_out;
                break;

            case INVALID_FLUSH:
                error = "INVALID_FLUSH.";
                break;
            case ISAL_INVALID_LEVEL:
                error = "ISAL_INVALID_LEVEL.";
                break;
            case ISAL_INVALID_LEVEL_BUF:
                error = "ISAL_INVALID_LEVEL_BUF.";
                break;
            case STATELESS_OVERFLOW:
                error = "STATELESS_OVERFLOW.";
                break;
            default:
                error = "UNDEFINED.";
                break;
        }

        if (error)
        {
            status.setError(error);
        }

        return status;
    }

    CompressionStatus decompress(Memory dest, ConstMemory source)
    {
        inflate_state state;

        isal_inflate_init(&state);

        state.next_out = dest.address;
        state.avail_out = u32(dest.size);
        state.next_in = const_cast<u8*>(source.address);
        state.avail_in = u32(source.size);

        CompressionStatus status;

        int s = isal_inflate_stateless(&state);

        const char* error = nullptr;
        switch (s)
        {
            case ISAL_DECOMP_OK:
                status.size = state.total_out;
                break;

            case ISAL_END_INPUT:
                error = "ISAL_END_INPUT.";
                break;
            case ISAL_NEED_DICT:
                error = "ISAL_NEED_DICT.";
                break;
            case ISAL_OUT_OVERFLOW:
                error = "ISAL_OUT_OVERFLOW.";
                break;
            case ISAL_INVALID_BLOCK:
                error = "ISAL_INVALID_BLOCK.";
                break;
            case ISAL_INVALID_SYMBOL:
                error = "ISAL_INVALID_SYMBOL.";
                break;
            case ISAL_INVALID_LOOKBACK:
                error = "ISAL_INVALID_LOOKBACK.";
                break;
            case ISAL_INVALID_WRAPPER:
                error = "ISAL_INVALID_WRAPPER.";
                break;
            case ISAL_UNSUPPORTED_METHOD:
                error = "ISAL_UNSUPPORTED_METHOD.";
                break;
            case ISAL_INCORRECT_CHECKSUM:
                error = "ISAL_INCORRECT_CHECKSUM.";
                break;
            default:
                error = "UNDEFINED.";
                break;
        }

        if (error)
        {
            status.setError(error);
        }

        return status;
    }

#endif

} // namespace isal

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
#if defined(MANGO_ENABLE_ISAL)
        { Compressor::ISAL,          "isal",        isal::bound,         isal::compress,         isal::decompress },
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
