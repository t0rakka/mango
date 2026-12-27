/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <algorithm>
#include <cmath>
#include <mango/image/image.hpp>
#include "core_test.hpp"

using namespace mango;
using namespace mango::image;

namespace
{
    // Small synthetic fixtures produced with OpenEXR 3.5.5. No reference
    // library is needed at build or test time.
    bool partialBlocks()
    {
        for (const char* name : { "data/exr/b44.exr", "data/exr/b44a.exr" })
        {
            filesystem::File file(name);
            ImageDecoder decoder(file, ".exr");
            auto h = decoder.header();
            CORE_CHECK(h && h.width == 16 && h.height == 34 && h.alpha);
            Bitmap bitmap(h);
            for (bool parallel : { false, true })
            {
                ImageDecodeOptions options;
                options.multithread = parallel;
                auto status = decoder.decode(bitmap, options);
                CORE_CHECK(status && status.direct);
                for (int y = 0; y < h.height; ++y)
                {
                    const auto* p = bitmap.address<float16>(0, y);
                    for (int x = 0; x < h.width; ++x, p += 4)
                    {
                        CORE_CHECK(float(p[0]) == 0.5f && float(p[1]) == 1.0f && float(p[2]) == 2.0f && float(p[3]) == 1.0f);
                    }
                }
            }
        }
        return true;
    }

    bool mixedLayers()
    {
        filesystem::File file("data/exr/mixed.exr");
        ImageDecoder decoder(file, ".exr");
        auto info = decoder.inspect();
        CORE_CHECK(info.layers.size() == 2 && info.layers[0].empty() && info.layers[1] == "aux");
        CORE_CHECK(info.header.format.type == Format::FLOAT32);
        Bitmap bitmap(info.header);
        auto status = decoder.decode(bitmap);
        CORE_CHECK(status && status.direct);
        const auto* a = bitmap.address<float>(0, 0);
        CORE_CHECK(a[0] == 1.00001f && a[4] == 99999.0f && a[8] == -1.0f);
        CORE_CHECK(a[5] == 2 && a[6] == 1 && a[7] == 1);
        ImageDecodeOptions options;
        options.exr_layer = "aux";
        CORE_CHECK(decoder.decode(bitmap, options));
        const auto* b = bitmap.address<float>(2, 1);
        CORE_CHECK(b[0] == 6 && b[1] == 6 && b[2] == 6 && b[3] == 6);
        options.exr_layer = "missing";
        CORE_CHECK(!decoder.decode(bitmap, options));
        CORE_CHECK(decoder.decode(bitmap) && a[5] == 2);
        return true;
    }

    bool mipmaps()
    {
        filesystem::File file("data/exr/levels.exr");
        ImageDecoder decoder(file, ".exr");
        auto h = decoder.header();
        CORE_CHECK(h && h.levels == 4 && decoder.inspect().mip_round_up);
        for (int level : { 2, 0, 3, 1 })
        {
            const int w = (5 + (1 << level) - 1) >> level;
            const int height = (3 + (1 << level) - 1) >> level;
            Bitmap bitmap(w, height, h.format);
            CORE_CHECK(decoder.decode(bitmap, {}, level));
            const auto* p = bitmap.address<float16>(w - 1, height - 1);
            CORE_CHECK(float(p[0]) == level && float(p[1]) == w * height - 1);
        }
        Bitmap bitmap(h);
        CORE_CHECK(!decoder.decode(bitmap, {}, -1));
        CORE_CHECK(!decoder.decode(bitmap, {}, 4));
        return true;
    }

    bool chroma()
    {
        filesystem::File file("data/exr/yca.exr");
        ImageDecoder decoder(file, ".exr");
        Bitmap bitmap(decoder.header());
        CORE_CHECK(decoder.decode(bitmap));
        // Reference RGBA16F at odd positions and on both sides of a PIZ chunk boundary.
        const int samples[][5] = {
            { 51,  0x3097, 0x2c8e, 0x34cb, 0x3200 },
            { 503, 0x3741, 0x3ba6, 0x3808, 0x3700 },
            { 516, 0x33a1, 0x3b30, 0x375b, 0x3400 },
            { 543, 0x3b14, 0x3b84, 0x37a8, 0x3b80 },
        };
        for (const auto& s : samples)
        {
            const auto* pixel = bitmap.address<float16>(s[0] % 16, s[0] / 16);
            for (int c = 0; c < 4; ++c)
            {
                float16 expected;
                expected.u = u16(s[c + 1]);
                CORE_CHECK(std::abs(float(pixel[c]) - float(expected)) <= 0.001f);
            }
        }
        return true;
    }

    // Synthetic ramps encoded by OpenEXR 3.5.5. The mixed files contain
    // A=HALF, B=UINT, G=HALF and R=FLOAT in file order.
    bool modernCompression()
    {
        for (const char* name : { "ht256", "ht32", "lj2k", "zstd" })
        {
            const std::string mode(name);
            filesystem::File file("data/exr/" + mode + ".exr");
            ImageDecoder decoder(file, ".exr");
            auto h = decoder.header();
#if !defined(IMAGE_FORMAT_HTJ2K)
            if (mode != "zstd")
            {
                CORE_CHECK(!h);
                continue;
            }
#endif
#if !defined(MANGO_ENABLE_ZSTD)
            if (mode == "zstd")
            {
                CORE_CHECK(!h);
                continue;
            }
#endif
            const bool uintOnly = mode == "ht32";
            const bool lossy = mode == "lj2k";
            CORE_CHECK(h && h.format.type == Format::FLOAT32);
            CORE_CHECK(h.width == (uintOnly ? 256 : mode == "zstd" ? 130 : 64));
            CORE_CHECK(h.height == (uintOnly ? 267 : mode == "zstd" ? 97 : 32));
            auto info = decoder.inspect();
            CORE_CHECK(info.lossless == (lossy ? InspectTriState::No : InspectTriState::Yes));
            CORE_CHECK(info.encoding == (uintOnly ? "OpenEXR HTJ2K32" : lossy ? "OpenEXR LJ2K" :
                       mode == "zstd" ? "OpenEXR ZSTD" : "OpenEXR HTJ2K256"));
            Bitmap result(h);
            for (bool parallel : { false, true })
            {
                ImageDecodeOptions options;
                options.multithread = parallel;
                CORE_CHECK(decoder.decode(result, options));
                for (int y = 0; y < h.height; ++y)
                {
                    for (int x = 0; x < h.width; ++x)
                    {
                        const float* p = result.address<float>(x, y);
                        const float r = (x + y % 8) / 256.0f;
                        if (uintOnly)
                        {
                            for (int c = 0; c < 4; ++c)
                                CORE_CHECK(p[c] == x + 100 * c);
                        }
                        else if (lossy)
                        {
                            for (int c = 0; c < 3; ++c)
                                CORE_CHECK(std::abs(p[c] - (r + 10 * c / 256.0f)) < 0.02f);
                            CORE_CHECK(p[3] == 0.5f);
                        }
                        else
                        {
                            CORE_CHECK(p[0] == r && p[1] == r + 10 / 256.0f);
                            CORE_CHECK(p[2] == x + 200 && p[3] == 0.5f);
                        }
                    }
                }
            }
            if (mode == "ht256" || mode == "zstd")
            {
                std::vector<u8> data(file.data(), file.data() + file.size());
                const std::string marker = mode == "ht256" ? "HT" : "zstd-exr";
                auto p = std::search(data.begin(), data.end(), marker.begin(), marker.end());
                CORE_CHECK(data.end() - p >= 16);
                if (mode == "ht256")
                    p[11] = p[9]; // Reuse the first channel index.
                else
                    p[12] = 2; // Unknown predictor flag.
                ImageDecoder corrupt(ConstMemory(data.data(), data.size()), ".exr");
                CORE_CHECK(corrupt.header());
                CORE_CHECK(!corrupt.decode(result));
            }
        }
        return true;
    }

    bool errors()
    {
        filesystem::File file("data/exr/b44.exr");
        for (size_t size : { size_t(7), size_t(64), size_t(file.size() - 1) })
        {
            ImageDecoder decoder(ConstMemory(file.data(), size), ".exr");
            auto h = decoder.header();
            if (size < 100)
            {
                CORE_CHECK(!h);
                continue;
            }
            CORE_CHECK(h);
            Bitmap bitmap(h);
            CORE_CHECK(!decoder.decode(bitmap));
            CORE_CHECK(!decoder.decode(bitmap));
        }
        // Keep the chunk sizes valid while corrupting the compressed data.
        // The B44 fixture contains no three-byte flat cells. Marking one
        // changes the byte count consumed by the worker.
        std::vector<u8> data(file.data(), file.data() + file.size());
        constexpr size_t firstChunk = 347;
        CORE_CHECK(data.size() > firstChunk + 10);
        data[firstChunk + 8 + 2] = 0xff;
        ImageDecoder decoder(ConstMemory(data.data(), data.size()), ".exr");
        CORE_CHECK(decoder.header());
        Bitmap bitmap(decoder.header());
        CORE_CHECK(!decoder.decode(bitmap));
        return true;
    }
}

int main(int argc, char* argv[])
{
    const test::Case cases[] =
    {
        { "modern compression", modernCompression },
        { "partial B44 blocks", partialBlocks },
        { "mixed layers", mixedLayers },
        { "mipmaps", mipmaps },
        { "chroma", chroma },
        { "truncated input", errors },
    };
    return test::run_cases("OpenEXR", cases, std::size(cases), argc, argv);
}
