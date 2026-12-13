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
        { "roundtrip", test_roundtrip },
    };

    return run_cases("jpeg marker", cases, std::size(cases), argc, argv);
}
