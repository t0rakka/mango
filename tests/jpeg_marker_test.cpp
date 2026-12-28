/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "core_test.hpp"

#include <mango/image/jpeg.hpp>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace mango;
using namespace mango::image;

using mango::test::Case;
using mango::test::run_cases;

#define CHECK CORE_CHECK

namespace
{

    ImageHeader open_header(const u8* data, size_t size)
    {
        ConstMemory memory(data, size);
        ImageDecoder decoder(memory, "sample.jpg");
        return decoder.header();
    }

    bool header_rejects(const u8* data, size_t size)
    {
        ImageHeader header = open_header(data, size);
        CHECK(!header);
        return true;
    }

    bool test_truncated_dqt()
    {
        // SOI, DQT length 3 (one payload byte). The 64 table entries are absent.
        const u8 data[] = { 0xff, 0xd8, 0xff, 0xdb, 0x00, 0x03, 0x00, 0xff, 0xd9 };
        return header_rejects(data, sizeof(data));
    }

    bool test_dqt_length_past_eof()
    {
        // Length claims 67 bytes; four payload bytes follow the length word.
        const u8 data[] = { 0xff, 0xd8, 0xff, 0xdb, 0x00, 0x43, 0x00, 0x01, 0x02, 0x03 };
        return header_rejects(data, sizeof(data));
    }

    bool test_truncated_sof()
    {
        const u8 data[] = { 0xff, 0xd8, 0xff, 0xc0, 0x00, 0x08, 0x08, 0x00 };
        return header_rejects(data, sizeof(data));
    }

    bool test_short_app2()
    {
        // APP2 payload is 6 bytes. The ICC identifier is 12.
        const u8 data[] =
        {
            0xff, 0xd8, 0xff, 0xe2, 0x00, 0x08,
            0x49, 0x43, 0x43, 0x5f, 0x50, 0x52,
            0xff, 0xd9
        };
        ImageHeader header = open_header(data, sizeof(data));
        CHECK(header.width == 0);
        return true;
    }

    bool test_entropy_boundaries()
    {
        const Format rgba(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);
        Bitmap bitmap(1025, 73, rgba);
        u32 seed = 42;
        for (int y = 0; y < bitmap.height; ++y)
        {
            for (int x = 0; x < bitmap.width * 4; ++x)
            {
                seed = seed * 1664525u + 1013904223u;
                bitmap.image[y * bitmap.stride + x] = u8(seed >> 24);
            }
        }

        MemoryStream encoded;
        ImageEncoder encoder("jpg");
        ImageEncodeOptions options;
        options.quality = 0.96f;
        CHECK(encoder.encode(encoded, bitmap, options));
        ConstMemory jpg = encoded;
        MemoryStream serial_stream;
        options.multithread = false;
        CHECK(encoder.encode(serial_stream, bitmap, options));
        CHECK(serial_stream.size() == jpg.size);
        CHECK(std::memcmp(serial_stream.data(), jpg.address, jpg.size) == 0);

        // Compare direct reads with independently unstuffed restart rows.
        Bitmap serial(bitmap.width, bitmap.height, rgba);
        Bitmap parallel(bitmap.width, bitmap.height, rgba);
        ImageDecodeOptions decode;
        decode.multithread = false;
        CHECK(ImageDecoder(jpg, "serial.jpg").decode(serial, decode));
        decode.multithread = true;
        CHECK(ImageDecoder(jpg, "parallel.jpg").decode(parallel, decode));
        for (int y = 0; y < bitmap.height; ++y)
        {
            CHECK(std::memcmp(serial.image + y * serial.stride,
                              parallel.image + y * parallel.stride, bitmap.width * 4) == 0);
        }

        // Move both stuffed bytes and the terminating marker across vector lanes.
        jpeg::JpegDecoder decoder(jpg);
        for (int offset = 0; offset < 32; ++offset)
        {
            std::vector<u8> expected;
            std::vector<u8> input;
            for (int i = 0; i < 64 + offset; ++i)
            {
                const u8 byte = (i == offset || i == offset + 24 || i == offset + 25) ? 0xff : u8(i);
                expected.push_back(byte);
                input.push_back(byte);
                if (byte == 0xff)
                    input.push_back(0);
            }
            input.insert(input.end(), { 0xff, 0xd9 });
            input.resize(input.size() + 32, 0x42);
            jpeg::EntropyStream stream;
            stream.ok = true;
            stream.scan = ConstMemory(input.data(), input.size());
            stream.segments.resize(1);
            std::vector<u8> output(input.size() + 1, 0xa5);
            CHECK(decoder.packEntropy(stream, output.data()));
            CHECK(stream.packed_bytes == expected.size());
            CHECK(std::memcmp(output.data(), expected.data(), expected.size()) == 0);
            CHECK(output.back() == 0xa5);
        }
        return true;
    }

    // ------------------------------------------------------------------------
    // Parser invariants over libjpeg-turbo fixtures (tests/data/jpeg): one image
    // per set, encoded Huffman/arithmetic x sequential/progressive x DRI 0/1/5.
    // The entropy coding differs, the quantized coefficients do not.
    // ------------------------------------------------------------------------

    const char* const fixture_sets[] = { "color", "gray" };
    const char* const fixture_modes[] =
    {
        "huff_seq_rst0", "huff_seq_rst1", "huff_seq_rst5",
        "huff_prog_rst0", "huff_prog_rst1", "huff_prog_rst5",
        "arith_seq_rst0", "arith_seq_rst1", "arith_seq_rst5",
        "arith_prog_rst0", "arith_prog_rst1", "arith_prog_rst5",
    };

    std::vector<u8> load_fixture(const std::string& set, const char* mode)
    {
        filesystem::InputFileStream file("data/jpeg/" + set + "_" + mode + ".jpg");
        Buffer buffer(file);
        ConstMemory memory = buffer;
        return std::vector<u8>(memory.address, memory.address + memory.size);
    }

    struct Decoded
    {
        bool ok = false;
        std::vector<u8> pixels;
    };

    Decoded decode_pixels(const std::vector<u8>& jpg, bool multithread, int idct_scale = 1)
    {
        Decoded result;
        ConstMemory memory(jpg.data(), jpg.size());
        ImageDecoder decoder(memory, "fixture.jpg");
        ImageHeader header = decoder.header();
        if (!header || header.width <= 0 || header.height <= 0 || header.width * header.height > (1 << 20))
            return result;

        const int scale = (idct_scale == 2 || idct_scale == 4 || idct_scale == 8) ? idct_scale : 1;
        const int width = (header.width + scale - 1) / scale;
        const int height = (header.height + scale - 1) / scale;

        const Format rgba(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);
        Bitmap bitmap(width, height, rgba);
        std::memset(bitmap.image, 0, bitmap.stride * bitmap.height);

        ImageDecodeOptions options;
        options.multithread = multithread;
        options.jpeg_idct_scale = scale;
        result.ok = bool(decoder.decode(bitmap, options));

        for (int y = 0; y < bitmap.height; ++y)
        {
            const u8* row = bitmap.image + y * bitmap.stride;
            result.pixels.insert(result.pixels.end(), row, row + bitmap.width * 4);
        }
        return result;
    }

    // Insert `count` 0xff fill bytes in front of every marker (T.81 B.1.1.2).
    std::vector<u8> insert_fill(const std::vector<u8>& in, int count)
    {
        std::vector<u8> out(in.begin(), in.begin() + 2);
        size_t i = 2;
        while (i + 1 < in.size())
        {
            if (in[i] == 0xff && in[i + 1] != 0x00 && in[i + 1] != 0xff)
            {
                const u8 code = in[i + 1];
                out.insert(out.end(), count, 0xff);
                size_t size = 2;
                if (code != 0xd9 && (code < 0xd0 || code > 0xd7))
                    size += (size_t(in[i + 2]) << 8) | in[i + 3];
                out.insert(out.end(), in.begin() + i, in.begin() + i + size);
                i += size;
                continue;
            }
            out.push_back(in[i++]);
        }
        out.insert(out.end(), in.begin() + i, in.end());
        return out;
    }

    bool test_entropy_invariance()
    {
        for (const char* set : fixture_sets)
        {
            Decoded golden = decode_pixels(load_fixture(set, fixture_modes[0]), false);
            CHECK(golden.ok);

            for (const char* mode : fixture_modes)
            {
                const std::vector<u8> jpg = load_fixture(set, mode);
                for (bool multithread : { false, true })
                {
                    Decoded decoded = decode_pixels(jpg, multithread);
                    if (!decoded.ok || decoded.pixels != golden.pixels)
                    {
                        printLine("    {}_{} (multithread: {})", set, mode, multithread);
                        CHECK(decoded.ok);
                        CHECK(decoded.pixels == golden.pixels);
                    }
                }
            }
        }
        return true;
    }

    bool test_reduced_idct()
    {
        // Same quantized coefficients, different entropy. A reduced iDCT must
        // match the sequential baseline for every scale, including progressive.
        for (const char* set : fixture_sets)
        {
            for (int scale : { 2, 4, 8 })
            {
                Decoded golden = decode_pixels(load_fixture(set, fixture_modes[0]), false, scale);
                CHECK(golden.ok);

                for (const char* mode : fixture_modes)
                {
                    const std::vector<u8> jpg = load_fixture(set, mode);
                    for (bool multithread : { false, true })
                    {
                        Decoded decoded = decode_pixels(jpg, multithread, scale);
                        if (!decoded.ok || decoded.pixels != golden.pixels)
                        {
                            printLine("    {}_{} scale {} (multithread: {})", set, mode, scale, multithread);
                            CHECK(decoded.ok);
                            CHECK(decoded.pixels == golden.pixels);
                        }
                    }
                }
            }
        }
        return true;
    }

    bool test_fill_bytes()
    {
        for (const char* set : fixture_sets)
        {
            for (const char* mode : fixture_modes)
            {
                const std::vector<u8> jpg = load_fixture(set, mode);
                const Decoded clean = decode_pixels(jpg, false);
                CHECK(clean.ok);

                for (int count : { 1, 2, 7 })
                {
                    for (bool multithread : { false, true })
                    {
                        Decoded filled = decode_pixels(insert_fill(jpg, count), multithread);
                        if (!filled.ok || filled.pixels != clean.pixels)
                        {
                            printLine("    {}_{} (fill: {}, multithread: {})", set, mode, count, multithread);
                            CHECK(filled.ok);
                            CHECK(filled.pixels == clean.pixels);
                        }
                    }
                }
            }
        }
        return true;
    }

    bool test_truncation()
    {
        // Every prefix must terminate without faulting; results are not checked.
        for (const char* set : fixture_sets)
        {
            for (const char* mode : fixture_modes)
            {
                const std::vector<u8> jpg = load_fixture(set, mode);
                for (size_t size = 0; size < jpg.size(); ++size)
                {
                    std::vector<u8> prefix(jpg.begin(), jpg.begin() + size);
                    decode_pixels(prefix, (size & 7) == 0);
                }
            }
        }
        return true;
    }

    bool test_corruption()
    {
        // Overwrite bytes with 0xff (marker-like) or random values; decoding
        // must terminate without faulting.
        u32 seed = 0x9e3779b9;
        for (const char* set : fixture_sets)
        {
            for (const char* mode : fixture_modes)
            {
                const std::vector<u8> jpg = load_fixture(set, mode);
                for (int trial = 0; trial < 256; ++trial)
                {
                    std::vector<u8> data = jpg;
                    for (int n = 0; n <= trial % 4; ++n)
                    {
                        seed = seed * 1664525u + 1013904223u;
                        const size_t pos = seed % data.size();
                        seed = seed * 1664525u + 1013904223u;
                        data[pos] = (trial & 1) ? u8(seed >> 24) : 0xff;
                    }
                    decode_pixels(data, (trial & 7) == 0);
                }
            }
        }
        return true;
    }

    bool test_roundtrip()
    {
        const Format rgba(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);
        Bitmap bitmap(8, 8, rgba);
        std::memset(bitmap.image, 0x3c, bitmap.stride * bitmap.height);

        MemoryStream encoded;
        ImageEncodeOptions encode_options;
        encode_options.quality = 0.90f;
        encode_options.multithread = false;
        encode_options.simd = true;

        ImageEncoder encoder("jpg");
        ImageEncodeStatus encoded_status = encoder.encode(encoded, bitmap, encode_options);
        CHECK(encoded_status);

        ConstMemory jpg = encoded;
        ImageDecoder decoder(jpg, "round.jpg");
        ImageHeader header = decoder.header();
        CHECK(header);
        CHECK(header.width == 8);
        CHECK(header.height == 8);

        Bitmap decoded(header.width, header.height, rgba);
        ImageDecodeOptions decode_options;
        decode_options.multithread = false;
        decode_options.simd = true;
        ImageDecodeStatus status = decoder.decode(decoded, decode_options);
        CHECK(status);
        return true;
    }

}

int main(int argc, char* argv[])
{
    const Case cases[] =
    {
        { "truncated DQT", test_truncated_dqt },
        { "DQT length past end", test_dqt_length_past_eof },
        { "truncated SOF", test_truncated_sof },
        { "short APP2", test_short_app2 },
        { "entropy boundaries", test_entropy_boundaries },
        { "entropy invariance", test_entropy_invariance },
        { "reduced idct", test_reduced_idct },
        { "fill bytes", test_fill_bytes },
        { "truncation", test_truncation },
        { "corruption", test_corruption },
        { "roundtrip", test_roundtrip },
    };

    return run_cases("jpeg marker", cases, std::size(cases), argc, argv);
}
