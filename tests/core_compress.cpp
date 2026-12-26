/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "core_test.hpp"

#include <cstring>
#include <functional>
#include <memory>

using namespace mango;
using mango::test::Case;
using mango::test::run_cases;

#define CHECK CORE_CHECK

// zlib:: encodes with zlib, or with libdeflate through deflate_zlib when zlib is off
#if defined(MANGO_ENABLE_ZLIB) || defined(MANGO_ENABLE_LIBDEFLATE)
    #define TEST_ZLIB_ENCODE
#endif

namespace
{

    bool mem_equal(ConstMemory a, ConstMemory b)
    {
        return a.size == b.size && std::memcmp(a.address, b.address, a.size) == 0;
    }

    bool roundtrip_block(
        size_t (*bound_fn)(size_t),
        CompressionStatus (*compress_fn)(Memory, ConstMemory, int),
        CompressionStatus (*decompress_fn)(Memory, ConstMemory),
        ConstMemory source,
        int level = 6)
    {
        Buffer compressed(bound_fn(source.size));

        CompressionStatus encoded = compress_fn(compressed, source, level);
        CHECK(encoded);
        if (source.size > 0)
        {
            CHECK(encoded.size > 0);
        }
        CHECK(encoded.size <= compressed.size());

        Buffer output(source.size);
        CompressionStatus decoded = decompress_fn(output, Memory(compressed, encoded.size));
        CHECK(decoded);
        CHECK(decoded.size == source.size);
        CHECK(mem_equal(source, output));

        return true;
    }

    void fill_pattern(Buffer& buffer)
    {
        for (size_t i = 0; i < buffer.size(); ++i)
        {
            buffer.data()[i] = u8((i * 131 + 17) ^ (i >> 3));
        }
    }

    bool roundtrip_buffer(
        size_t (*bound_fn)(size_t),
        CompressionStatus (*compress_fn)(Memory, ConstMemory, int),
        CompressionStatus (*decompress_fn)(Memory, ConstMemory),
        size_t size,
        int level = 6)
    {
        Buffer source(size);
        fill_pattern(source);
        return roundtrip_block(bound_fn, compress_fn, decompress_fn, source, level);
    }

    bool test_nocompress_roundtrip()
    {
        const u8 source_bytes[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 };
        ConstMemory source(source_bytes, sizeof(source_bytes));

        return roundtrip_block(nocompress::bound, nocompress::compress, nocompress::decompress, source);
    }

    // zlib stream of "mango mango mango inflate test 0123456789 mango mango"
    const u8 g_zlib_stream [] =
    {
        0x78, 0xda, 0xcb, 0x4d, 0xcc, 0x4b, 0xcf, 0x57, 0xc8, 0x45, 0x22, 0x33, 0xf3, 0xd2,
        0x72, 0x12, 0x4b, 0x52, 0x15, 0x4a, 0x52, 0x8b, 0x4b, 0x14, 0x0c, 0x0c, 0x8d, 0x8c,
        0x4d, 0x4c, 0xcd, 0xcc, 0x2d, 0x2c, 0x91, 0xd5, 0x00, 0x00, 0xf5, 0x57, 0x11, 0xeb,
    };

    const char g_zlib_text [] = "mango mango mango inflate test 0123456789 mango mango";

    bool test_zlib_decode_stream()
    {
        const size_t text_size = sizeof(g_zlib_text) - 1;
        ConstMemory stream(g_zlib_stream, sizeof(g_zlib_stream));

        Buffer output(text_size);
        CompressionStatus a = zlib::decompress(output, stream);
        CHECK(a);
        CHECK(a.size == text_size);
        CHECK(std::memcmp(output.data(), g_zlib_text, text_size) == 0);

        Buffer output2(text_size);
        CompressionStatus b = deflate_zlib::decompress(output2, stream);
        CHECK(b);
        CHECK(b.size == text_size);
        CHECK(std::memcmp(output2.data(), g_zlib_text, text_size) == 0);

        // raw deflate data between the 2 byte header and the 4 byte adler32
        Buffer output3(text_size);
        CompressionStatus c = deflate::decompress(output3, ConstMemory(g_zlib_stream + 2, sizeof(g_zlib_stream) - 6));
        CHECK(c);
        CHECK(c.size == text_size);
        CHECK(std::memcmp(output3.data(), g_zlib_text, text_size) == 0);

        // the stream followed by other data
        Buffer padded(sizeof(g_zlib_stream) + 16, 0x55);
        std::memcpy(padded.data(), g_zlib_stream, sizeof(g_zlib_stream));
        Buffer output4(text_size);
        size_t bytes_in = 0;
        CompressionStatus d = deflate_zlib::decompress_ex(output4, padded, bytes_in);
        CHECK(d);
        CHECK(d.size == text_size);
        CHECK(bytes_in == sizeof(g_zlib_stream));

        // truncated stream
        Buffer output5(text_size);
        CompressionStatus e = deflate_zlib::decompress(output5, ConstMemory(g_zlib_stream, sizeof(g_zlib_stream) / 2));
        CHECK(!e);

        return true;
    }

#if defined(TEST_ZLIB_ENCODE)

    bool test_zlib_roundtrip()
    {
        return roundtrip_buffer(zlib::bound, zlib::compress, zlib::decompress, 4096);
    }

#endif

#if defined(MANGO_ENABLE_ZSTD)

    bool test_zstd_roundtrip()
    {
        return roundtrip_buffer(zstd::bound, zstd::compress, zstd::decompress, 8192);
    }

#else

    bool test_zstd_disabled()
    {
        bool thrown = false;
        try
        {
            getCompressor(Compressor::ZSTD);
        }
        catch (const Exception&)
        {
            thrown = true;
        }
        CHECK(thrown);

        Buffer source(64);
        Buffer compressed(zstd::bound(source.size()));
        CHECK(!zstd::compress(compressed, source, 6));

        return true;
    }

#endif

#if defined(MANGO_ENABLE_LIBDEFLATE)

    bool test_deflate_roundtrip()
    {
        return roundtrip_buffer(deflate::bound, deflate::compress, deflate::decompress, 2048);
    }

#endif

    bool test_lzav_roundtrip()
    {
        return roundtrip_buffer(lzav::bound, lzav::compress, lzav::decompress, 16384);
    }

#if defined(MANGO_ENABLE_ZSTD)

    bool test_get_compressor_by_name()
    {
        Compressor zstd = getCompressor("zstd");
        CHECK(zstd.method == Compressor::ZSTD);
        CHECK(zstd.bound != nullptr);
        CHECK(zstd.compress != nullptr);
        CHECK(zstd.decompress != nullptr);

        Buffer source(512);
        fill_pattern(source);
        Buffer compressed(zstd.bound(source.size()));
        Buffer output(source.size());

        CompressionStatus encoded = zstd.compress(compressed, source, 4);
        CHECK(encoded);

        CompressionStatus decoded = zstd.decompress(output, Memory(compressed, encoded.size));
        CHECK(decoded);
        CHECK(mem_equal(source, output));

        return true;
    }

#endif

#if defined(MANGO_ENABLE_ZSTD) || defined(MANGO_ENABLE_LZ4)

    bool stream_roundtrip_chunks(
        const std::function<std::shared_ptr<StreamEncoder>(int)>& create_encoder,
        const std::function<std::shared_ptr<StreamDecoder>()>& create_decoder,
        ConstMemory source,
        size_t chunk_size)
    {
        auto encoder = create_encoder(4);
        auto decoder = create_decoder();
        CHECK(encoder != nullptr);
        CHECK(decoder != nullptr);

        Buffer compressed(encoder->bound(source.size) * 4);
        std::vector<size_t> compressed_sizes;
        std::vector<size_t> uncompressed_sizes;
        size_t compressed_offset = 0;

        for (size_t offset = 0; offset < source.size; offset += chunk_size)
        {
            const size_t bytes = std::min(chunk_size, source.size - offset);
            ConstMemory chunk(source.address + offset, bytes);
            Memory dest(compressed.data() + compressed_offset, compressed.size() - compressed_offset);

            const size_t written = encoder->encode(dest, chunk);
            CHECK(written > 0);

            compressed_sizes.push_back(written);
            uncompressed_sizes.push_back(bytes);
            compressed_offset += written;
        }

        Buffer output(source.size);
        size_t output_offset = 0;
        compressed_offset = 0;

        for (size_t i = 0; i < compressed_sizes.size(); ++i)
        {
            ConstMemory block(compressed.data() + compressed_offset, compressed_sizes[i]);
            Memory dest(output.data() + output_offset, uncompressed_sizes[i]);

            const size_t written = decoder->decode(dest, block);
            CHECK(written == uncompressed_sizes[i]);

            output_offset += written;
            compressed_offset += compressed_sizes[i];
        }

        CHECK(output_offset == source.size);
        CHECK(mem_equal(source, output));

        return true;
    }

    bool stream_incremental_decode(
        const std::function<std::shared_ptr<StreamEncoder>(int)>& create_encoder,
        const std::function<std::shared_ptr<StreamDecoder>()>& create_decoder,
        size_t chunk_size)
    {
        Buffer chunk_a(chunk_size);
        Buffer chunk_b(chunk_size);

        for (size_t i = 0; i < chunk_size; ++i)
        {
            chunk_a[i] = u8(i & 0xff);
            chunk_b[i] = u8((i * 7 + 13) & 0xff);
        }

        auto encoder = create_encoder(4);
        CHECK(encoder != nullptr);

        Buffer compressed(encoder->bound(chunk_size) * 2);
        std::vector<size_t> compressed_sizes;
        size_t compressed_offset = 0;

        for (ConstMemory chunk : { ConstMemory(chunk_a), ConstMemory(chunk_b) })
        {
            Memory dest(compressed.data() + compressed_offset, compressed.size() - compressed_offset);
            const size_t written = encoder->encode(dest, chunk);
            CHECK(written > 0);
            compressed_sizes.push_back(written);
            compressed_offset += written;
        }

        CHECK(compressed_sizes[0] != compressed_sizes[1] || !mem_equal(chunk_a, chunk_b));

        auto decoder = create_decoder();
        CHECK(decoder != nullptr);

        Buffer partial(chunk_size);
        ConstMemory first_block(compressed.data(), compressed_sizes[0]);
        CHECK(decoder->decode(partial, first_block) == chunk_size);
        CHECK(mem_equal(chunk_a, partial));

        Buffer tail(chunk_size);
        ConstMemory second_block(compressed.data() + compressed_sizes[0], compressed_sizes[1]);
        CHECK(decoder->decode(tail, second_block) == chunk_size);
        CHECK(mem_equal(chunk_b, tail));

        return true;
    }

    bool stream_stateful_encoding(
        const std::function<std::shared_ptr<StreamEncoder>(int)>& create_encoder,
        size_t chunk_size)
    {
        Buffer chunk(chunk_size, 0x42);

        auto encoder_a = create_encoder(4);
        auto encoder_b = create_encoder(4);
        CHECK(encoder_a != nullptr);
        CHECK(encoder_b != nullptr);

        Buffer compressed_a(encoder_a->bound(chunk_size));
        Buffer compressed_b(encoder_b->bound(chunk_size));

        const size_t bytes_a = encoder_a->encode(compressed_a, chunk);
        const size_t bytes_b = encoder_b->encode(compressed_b, chunk);

        CHECK(bytes_a > 0);
        CHECK(bytes_b > 0);

        Buffer prefix(16, 0x5a);
        auto encoder_prefixed = create_encoder(4);
        Buffer compressed_prefixed(encoder_prefixed->bound(chunk_size + prefix.size()));

        size_t offset = encoder_prefixed->encode(compressed_prefixed, prefix);
        offset += encoder_prefixed->encode(Memory(compressed_prefixed.data() + offset, compressed_prefixed.size() - offset), chunk);

        CHECK(offset != bytes_a);
        CHECK(std::memcmp(compressed_a.data(), compressed_prefixed.data(), std::min(bytes_a, offset)) != 0 ||
              bytes_a != offset);

        return true;
    }

#endif

    bool test_get_compressors_registry()
    {
        const std::vector<Compressor> compressors = getCompressors();
        CHECK(!compressors.empty());

        for (const Compressor& compressor : compressors)
        {
            CHECK(!compressor.name.empty());
            CHECK(compressor.bound != nullptr);
            CHECK(compressor.compress != nullptr);
            CHECK(compressor.decompress != nullptr);
        }

        Compressor zlib = getCompressor(Compressor::ZLIB);
        CHECK(zlib.method == Compressor::ZLIB);
        CHECK(zlib.name == "zlib");

        return true;
    }

#if defined(MANGO_ENABLE_ZSTD)

    bool test_zstd_stream_chunks()
    {
        const size_t chunk_size = 1024;
        Buffer source(chunk_size * 3);
        fill_pattern(source);

        return stream_roundtrip_chunks(zstd::createStreamEncoder, zstd::createStreamDecoder, source, chunk_size);
    }

    bool test_zstd_stream_variable_chunks()
    {
        Buffer source(6000);
        fill_pattern(source);

        auto encoder = zstd::createStreamEncoder(4);
        auto decoder = zstd::createStreamDecoder();
        CHECK(encoder != nullptr);
        CHECK(decoder != nullptr);

        const size_t chunk_sizes[] = { 512, 2048, 1024, 2424 };
        Buffer compressed(encoder->bound(source.size()) * 4);

        std::vector<size_t> compressed_sizes;
        std::vector<size_t> uncompressed_sizes;
        size_t compressed_offset = 0;
        size_t source_offset = 0;

        for (size_t chunk_size : chunk_sizes)
        {
            ConstMemory chunk(source.data() + source_offset, chunk_size);
            Memory dest(compressed.data() + compressed_offset, compressed.size() - compressed_offset);

            const size_t written = encoder->encode(dest, chunk);
            CHECK(written > 0);

            compressed_sizes.push_back(written);
            uncompressed_sizes.push_back(chunk_size);
            compressed_offset += written;
            source_offset += chunk_size;
        }

        Buffer output(source.size());
        size_t output_offset = 0;
        compressed_offset = 0;

        for (size_t i = 0; i < compressed_sizes.size(); ++i)
        {
            ConstMemory block(compressed.data() + compressed_offset, compressed_sizes[i]);
            Memory dest(output.data() + output_offset, uncompressed_sizes[i]);

            const size_t written = decoder->decode(dest, block);
            CHECK(written == uncompressed_sizes[i]);

            output_offset += written;
            compressed_offset += compressed_sizes[i];
        }

        CHECK(mem_equal(source, output));

        return true;
    }

    bool test_zstd_stream_incremental_decode()
    {
        return stream_incremental_decode(zstd::createStreamEncoder, zstd::createStreamDecoder, 1024);
    }

    bool test_zstd_stream_stateful_encoding()
    {
        return stream_stateful_encoding(zstd::createStreamEncoder, 1024);
    }

#endif

    bool test_packbits_literal_run()
    {
        const u8 packed[] = { 0x02, 'A', 'B', 'C' };
        u8 output_bytes[3] = {};

        bool ok = packbits_decompress(Memory(output_bytes, sizeof(output_bytes)), ConstMemory(packed, sizeof(packed)));
        CHECK(ok);
        CHECK(output_bytes[0] == 'A');
        CHECK(output_bytes[1] == 'B');
        CHECK(output_bytes[2] == 'C');

        return true;
    }

    bool test_packbits_repeat_run()
    {
        const u8 packed[] = { 0xfe, 0xaa };
        u8 output_bytes[3] = {};

        bool ok = packbits_decompress(Memory(output_bytes, sizeof(output_bytes)), ConstMemory(packed, sizeof(packed)));
        CHECK(ok);
        CHECK(output_bytes[0] == 0xaa);
        CHECK(output_bytes[1] == 0xaa);
        CHECK(output_bytes[2] == 0xaa);

        return true;
    }

    bool test_packbits_mixed()
    {
        const u8 packed[] = { 0x00, 0x11, 0xfe, 0x22, 0x00, 0x33 };
        u8 output_bytes[5] = {};

        bool ok = packbits_decompress(Memory(output_bytes, sizeof(output_bytes)), ConstMemory(packed, sizeof(packed)));
        CHECK(ok);
        CHECK(output_bytes[0] == 0x11);
        CHECK(output_bytes[1] == 0x22);
        CHECK(output_bytes[2] == 0x22);
        CHECK(output_bytes[3] == 0x22);
        CHECK(output_bytes[4] == 0x33);

        return true;
    }

    bool test_packbits_noop()
    {
        const u8 packed[] = { 0x80, 0x00, 0x42 };
        u8 output_bytes[1] = {};

        bool ok = packbits_decompress(Memory(output_bytes, sizeof(output_bytes)), ConstMemory(packed, sizeof(packed)));
        CHECK(ok);
        CHECK(output_bytes[0] == 0x42);

        return true;
    }

    bool test_packbits_overflow()
    {
        const u8 packed[] = { 0x02, 'A', 'B', 'C' };
        u8 output_bytes[2] = {};

        bool ok = packbits_decompress(Memory(output_bytes, sizeof(output_bytes)), ConstMemory(packed, sizeof(packed)));
        CHECK(!ok);

        return true;
    }

    bool test_empty_roundtrip()
    {
        ConstMemory source;

        CHECK(roundtrip_block(nocompress::bound, nocompress::compress, nocompress::decompress, source));
#if defined(TEST_ZLIB_ENCODE)
        CHECK(roundtrip_block(zlib::bound, zlib::compress, zlib::decompress, source));
#endif
#if defined(MANGO_ENABLE_ZSTD)
        CHECK(roundtrip_block(zstd::bound, zstd::compress, zstd::decompress, source));
#endif
#if defined(MANGO_ENABLE_LIBDEFLATE)
        CHECK(roundtrip_block(deflate::bound, deflate::compress, deflate::decompress, source));
#endif

        return true;
    }

#if defined(TEST_ZLIB_ENCODE) || defined(MANGO_ENABLE_ZSTD)

    bool test_tiny_roundtrip()
    {
        const u8 one[] = { 0x61 };
        const u8 three[] = { 0x61, 0x62, 0x63 };

#if defined(TEST_ZLIB_ENCODE)
        CHECK(roundtrip_block(zlib::bound, zlib::compress, zlib::decompress, ConstMemory(one, 1)));
        CHECK(roundtrip_block(zlib::bound, zlib::compress, zlib::decompress, ConstMemory(three, 3)));
#endif
#if defined(MANGO_ENABLE_ZSTD)
        CHECK(roundtrip_block(zstd::bound, zstd::compress, zstd::decompress, ConstMemory(one, 1)));
        CHECK(roundtrip_block(zstd::bound, zstd::compress, zstd::decompress, ConstMemory(three, 3)));
#endif

        return true;
    }

    bool test_compression_levels()
    {
        Buffer source(1024);
        fill_pattern(source);

#if defined(MANGO_ENABLE_ZSTD)
        CHECK(roundtrip_block(zstd::bound, zstd::compress, zstd::decompress, source, 0));
        CHECK(roundtrip_block(zstd::bound, zstd::compress, zstd::decompress, source, getCompressor(Compressor::ZSTD).levels().maximum));
#endif
#if defined(TEST_ZLIB_ENCODE)
        CHECK(roundtrip_block(zlib::bound, zlib::compress, zlib::decompress, source, 0));
        CHECK(roundtrip_block(zlib::bound, zlib::compress, zlib::decompress, source, getCompressor(Compressor::ZLIB).levels().maximum));
#endif

        return true;
    }

#endif

#if defined(MANGO_ENABLE_ZSTD)

    bool test_corrupt_input_fails()
    {
        Buffer source(256);
        fill_pattern(source);

        Compressor zstd = getCompressor("zstd");
        Buffer compressed(zstd.bound(source.size()));
        CompressionStatus encoded = zstd.compress(compressed, source, 6);
        CHECK(encoded);
        CHECK(encoded.size > 0);

        compressed[0] ^= 0xff;

        Buffer output(source.size());
        CompressionStatus decoded = zstd.decompress(output, Memory(compressed, encoded.size));
        if (decoded)
        {
            CHECK(!mem_equal(source, output));
        }

        return true;
    }

#endif

#if defined(MANGO_ENABLE_LZ4)

    bool test_lz4_roundtrip()
    {
        return roundtrip_buffer(lz4::bound, lz4::compress, lz4::decompress, 4096);
    }

    bool test_lz4_stream_chunks()
    {
        Buffer source(4096);
        fill_pattern(source);
        return stream_roundtrip_chunks(lz4::createStreamEncoder, lz4::createStreamDecoder, source, 512);
    }

    bool test_lz4_stream_incremental_decode()
    {
        return stream_incremental_decode(lz4::createStreamEncoder, lz4::createStreamDecoder, 512);
    }

    bool test_lz4_stream_stateful_encoding()
    {
        return stream_stateful_encoding(lz4::createStreamEncoder, 512);
    }

#endif

    bool test_lzma_threads()
    {
        for (const auto& codec : getCompressors())
        {
            if (codec.method != Compressor::LZMA && codec.method != Compressor::LZMA2)
                continue;
            Buffer source((5 << 20) + 71);
            for (size_t i = 0; i < source.size(); ++i)
                source.data()[i] = u8((i >> 12) ^ i);
            Buffer packed(codec.bound(source.size()));
            size_t pos = 0, consumed = 0;
            auto receive = [&](ConstMemory bytes, size_t input)
            {
                if (input < consumed || input > source.size() || bytes.size > packed.size() - pos)
                    return false;
                if (bytes.size)
                    std::memcpy(packed.data() + pos, bytes.address, bytes.size);
                pos += bytes.size;
                consumed = input;
                return true;
            };
            auto result = codec.compressChunks(source, receive, 6, 4096, 3);
            CHECK(result.success && consumed == source.size() && pos == result.size);
            Buffer decoded(source.size());
            CHECK(codec.decompress(decoded, {packed.data(), pos}));
            CHECK(mem_equal(source, decoded));
            CHECK(!codec.compressChunks(source, [](ConstMemory, size_t n) { return n < 65536; }, 6, 4096, 3));
        }
        return true;
    }

    bool test_lzma_levels()
    {
        // A repeat outside the fastest dictionary must be reachable at level 6.
        constexpr size_t distance = 192 * 1024;
        Buffer input(distance * 2);
        u32 seed = 42;
        for (size_t i = 0; i < distance; ++i)
        {
            seed = seed * 1664525u + 1013904223u;
            input.data()[i] = input.data()[i + distance] = u8(seed >> 24);
        }

        // MANGO_ENABLE_LZMA is private to mango-core.
        for (const auto& codec : getCompressors())
        {
            if (codec.method != Compressor::LZMA && codec.method != Compressor::LZMA2)
                continue;
            Buffer encoded(codec.bound(input.size()));
            Buffer output(input.size());
            size_t fast = 0;
            for (int level : { -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 })
            {
                auto result = codec.compress(encoded, input, level);
                CHECK(result.success);
                auto decoded = codec.decompress(output, Memory(encoded, result.size));
                CHECK(decoded.success && decoded.size == input.size());
                CHECK(mem_equal(input, output));
                if (level == -1)
                    fast = result.size;
                if (level == 0)
                    CHECK(result.size == fast);
                if (level >= 6)
                    CHECK(result.size < fast * 3 / 4);
            }
        }
        return true;
    }

    bool test_native_levels()
    {
        for (const auto& codec : getCompressors())
        {
#if !defined(MANGO_ENABLE_LIBDEFLATE)
            if (codec.method == Compressor::DEFLATE)
                continue;
#endif
#if !defined(TEST_ZLIB_ENCODE)
            if (codec.method == Compressor::ZLIB)
                continue;
#endif
            const auto levels = codec.levels();
            for (int level : {levels.minimum, levels.maximum})
                CHECK(roundtrip_buffer(codec.bound, codec.compress, codec.decompress, 8192, level));
        }
        return true;
    }

    bool test_compress_chunks()
    {
        Buffer source(1024 * 1024 + 17);
        u32 seed = 7;
        for (size_t i = 0; i < source.size(); ++i)
        {
            seed = seed * 1664525u + 1013904223u;
            source.data()[i] = u8(seed >> 24);
        }
        for (auto& codec : getCompressors())
        {
            const auto levels = codec.levels();
            CHECK(levels.minimum <= levels.maximum);
            CHECK(levels.clamp(levels.fast) == levels.fast);
            CHECK(levels.clamp(levels.balanced) == levels.balanced);
            CHECK(levels.clamp(levels.fastDecode) == levels.fastDecode);
            if (codec.method == Compressor::ZSTD)
                CHECK(levels.maximum >= 20 && levels.balanced == 2);
#if defined(MANGO_ENABLE_LIBDEFLATE)
            if (codec.method == Compressor::DEFLATE)
                CHECK(levels.maximum == 12);
#endif
            Buffer expected(codec.bound(source.size()));
            auto whole = codec.compress(expected, source, 3);
            // A decoder-only build can still register the method.
            if (!whole.success && codec.method == Compressor::DEFLATE)
                continue;
            CHECK(whole.success);
            size_t pos = 0, consumed = 0;
            bool incremental = false;
            auto receive = [&](ConstMemory bytes, size_t input)
            {
                if (input < consumed || input > source.size() || bytes.size > 997 ||
                    bytes.size > whole.size - pos)
                    return false;
                if (bytes.size && std::memcmp(expected.data() + pos, bytes.address, bytes.size))
                    return false;
                incremental |= input > 0 && input < source.size();
                pos += bytes.size;
                consumed = input;
                return true;
            };
            auto result = codec.compressChunks(source, receive, 3, 997);
            CHECK(result.success);
            CHECK(consumed == source.size() && pos == whole.size && result.size == pos);
            if (codec.supportsIncrementalOutput())
            {
                CHECK(incremental);
                Buffer exact(whole.size);
                auto fitted = codec.compress(exact, source, 3);
                CHECK(fitted.success && fitted.size == whole.size);
                CHECK(std::memcmp(exact.data(), expected.data(), whole.size) == 0);
                auto empty = codec.compressChunks({}, [](ConstMemory, size_t n) { return n == 0; });
                CHECK(empty.success);
                CHECK(!codec.compress(Memory(expected.data(), 1), source, 3).success);
                int calls = 0;
                auto cancel = [&](ConstMemory, size_t) { return ++calls < 2; };
                CHECK(!codec.compressChunks(source, cancel, 3, 997).success);
                CHECK(calls == 2);
                bool caught = false;
                try
                {
                    codec.compressChunks(source, [](ConstMemory, size_t) -> bool { throw 42; }, 3);
                }
                catch (int value)
                {
                    caught = value == 42;
                }
                CHECK(caught);
            }
            if (codec.method == Compressor::LZMA2)
            {
                std::vector<u8> zeros(1 << 20);
                size_t previous = 0;
                auto observe = [&](ConstMemory, size_t processed)
                {
                    if (processed < previous || processed - previous > 131072)
                        return false;
                    previous = processed;
                    return true;
                };
                CHECK(codec.compressChunks({zeros.data(), zeros.size()}, observe, 3).success);
                CHECK(previous == zeros.size());
            }
            CHECK(!codec.compressChunks(source, receive, 3, 0).success);
        }
        return true;
    }

    const Case g_cases [] =
    {
        { "nocompress roundtrip", test_nocompress_roundtrip },
        { "zlib decode stream", test_zlib_decode_stream },
#if defined(TEST_ZLIB_ENCODE)
        { "zlib roundtrip", test_zlib_roundtrip },
#endif
#if defined(MANGO_ENABLE_ZSTD)
        { "zstd roundtrip", test_zstd_roundtrip },
#else
        { "zstd disabled", test_zstd_disabled },
#endif
#if defined(MANGO_ENABLE_LIBDEFLATE)
        { "deflate roundtrip", test_deflate_roundtrip },
#endif
        { "native level endpoints", test_native_levels },
        { "chunked compression", test_compress_chunks },
        { "threaded lzma streams", test_lzma_threads },
        { "lzma and lzma2 levels", test_lzma_levels },
        { "lzav roundtrip", test_lzav_roundtrip },
#if defined(MANGO_ENABLE_ZSTD)
        { "get compressor by name", test_get_compressor_by_name },
#endif
        { "get compressors registry", test_get_compressors_registry },
#if defined(MANGO_ENABLE_ZSTD)
        { "zstd stream chunks", test_zstd_stream_chunks },
        { "zstd stream variable chunks", test_zstd_stream_variable_chunks },
        { "zstd stream incremental decode", test_zstd_stream_incremental_decode },
        { "zstd stream stateful encoding", test_zstd_stream_stateful_encoding },
#endif
        { "packbits literal run", test_packbits_literal_run },
        { "packbits repeat run", test_packbits_repeat_run },
        { "packbits mixed", test_packbits_mixed },
        { "packbits noop", test_packbits_noop },
        { "packbits overflow", test_packbits_overflow },
        { "empty roundtrip", test_empty_roundtrip },
#if defined(TEST_ZLIB_ENCODE) || defined(MANGO_ENABLE_ZSTD)
        { "tiny roundtrip", test_tiny_roundtrip },
        { "compression levels", test_compression_levels },
#endif
#if defined(MANGO_ENABLE_ZSTD)
        { "corrupt input fails", test_corrupt_input_fails },
#endif
#if defined(MANGO_ENABLE_LZ4)
        { "lz4 roundtrip", test_lz4_roundtrip },
        { "lz4 stream chunks", test_lz4_stream_chunks },
        { "lz4 stream incremental decode", test_lz4_stream_incremental_decode },
        { "lz4 stream stateful encoding", test_lz4_stream_stateful_encoding },
#endif
    };

} // namespace

int main(int argc, char* argv[])
{
    return run_cases("core_compress", g_cases, std::size(g_cases), argc, argv);
}
