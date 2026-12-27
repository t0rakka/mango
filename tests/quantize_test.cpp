/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/image/quantize.hpp>
#include <cmath>
#include <limits>
#include "core_test.hpp"

using namespace mango;
using namespace mango::image;

namespace
{
    const Format rgba(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);

    void pattern(const Surface& image)
    {
        for (int y = 0; y < image.height; ++y)
        {
            Color* row = image.address<Color>(0, y);
            for (int x = 0; x < image.width; ++x)
                row[x] = Color(u8(x * 13 + y), u8(y * 23 + x), u8(x ^ y), u8(x));
        }
    }

    bool lookup()
    {
        Bitmap source(257, 1, rgba);
        pattern(source);
        Bitmap dest(257, 1, IndexedFormat(8));
        Palette palette;
        for (int n = 1; n < 256; ++n)
        {
            palette.size = n;
            palette[n - 1] = Color(u8(n * 7), u8(n * 11), u8(n * 13), 255);
            if (n % 8 == 1 && n > 1)
                palette[n - 1] = palette[0];
            ColorQuantizer mapper(palette);
            CORE_CHECK(mapper.map(dest, source, false));
            for (int x = 0; x < source.width; ++x)
            {
                const Color c = source.address<Color>()[x];
                int best = 766;
                int index = -1;
                for (int i = 0; i < n; ++i)
                {
                    const int distance = std::abs(c.r - palette[i].r) +
                        std::abs(c.g - palette[i].g) + std::abs(c.b - palette[i].b);
                    if (distance < best)
                    {
                        best = distance;
                        index = i;
                    }
                }
                CORE_CHECK(dest.image[x] == index);
            }
        }
        return true;
    }

    bool fullPalette()
    {
        Palette palette(256);
        for (int i = 0; i < 256; ++i)
            palette[i] = Color(80, 120, 160, 255);
        Bitmap source(3, 1, rgba);
        auto colors = source.address<Color>();
        colors[0] = Color(80, 0, 160, 255);
        colors[1] = palette[0];
        colors[2] = Color(80, 255, 160, 255);
        // Equal distances keep the original green search starting index.
        QuantizedBitmap result(source, palette, false);
        CORE_CHECK(result.image[0] == 0 && result.image[1] == 127 && result.image[2] == 255);
        return true;
    }

    bool diffusion()
    {
        Bitmap source(3, 2, rgba);
        std::memset(source.image, 100, source.stride * 2);
        Palette palette(2);
        palette[0] = Color(0, 0, 0, 255);
        palette[1] = Color(255, 255, 255, 255);
        QuantizedBitmap result(source, palette, true);
        const u8 expected[] = { 0, 1, 0, 0, 0, 1 };
        CORE_CHECK(std::memcmp(result.image, expected, sizeof(expected)) == 0);
        for (int i = 0; i < 24; ++i)
            CORE_CHECK(source.image[i] == 100);
        return true;
    }

    bool training()
    {
        Bitmap source(101, 80, rgba);
        pattern(source);
        Surface cropped(source, 7, 5, 87, 67);
        Surface flipped(cropped, true);
        Bitmap packed(flipped);
        Bitmap a(87, 67, IndexedFormat(8));
        Bitmap b(87, 67, IndexedFormat(8));
        QuantizeOptions options;
        options.colors = 13;
        options.quality = 1;
        const auto status = quantizeToIndexed(a, flipped, options);
        CORE_CHECK(status && status.samples == 87 * 67);
        CORE_CHECK(status.dithered && !status.parallel);
        CORE_CHECK(status.palette.size == 13 && a.palette->size == 13);
        CORE_CHECK(status.total_ms >= status.training_ms && status.total_ms >= status.mapping_ms);
        CORE_CHECK(quantizeToIndexed(b, packed, options));
        CORE_CHECK(std::memcmp(a.image, b.image, 87 * 67) == 0);
        CORE_CHECK(std::memcmp(status.palette.color, b.palette->color, 13 * sizeof(Color)) == 0);
        auto png = quantizeToIndexedBitmap(packed, 13, true, 1, ".png");
        CORE_CHECK(png->palette->size == 16 && u32((*png->palette)[13]) == 0);
        CORE_CHECK(std::memcmp(a.image, png->image, 87 * 67) == 0);
        ColorQuantizer trainer(packed, options.quality);
        CORE_CHECK(trainer.getSampleCount() == status.samples);
        for (int count : { 1, 3, 4, 6, 12, 192, 256 })
        {
            options.colors = count;
            const auto reused = trainer.mapReduced(a, packed, count);
            CORE_CHECK(reused && reused.samples == 0 && reused.training_ms == 0);
            CORE_CHECK(quantizeToIndexed(b, packed, options));
            CORE_CHECK(std::memcmp(a.image, b.image, 87 * 67) == 0);
            CORE_CHECK(std::memcmp(a.palette->color, b.palette->color, count * sizeof(Color)) == 0);
        }
        CORE_CHECK(!trainer.mapReduced(a, packed, 0));
        CORE_CHECK(!ColorQuantizer(Palette(2)).mapReduced(a, packed, 2));
        CORE_CHECK(!quantizeToIndexed(a, source));
        CORE_CHECK(!quantizeToIndexed(source, source));
        options.colors = 257;
        CORE_CHECK(!quantizeToIndexed(a, packed, options));
        options.colors = 256;
        options.quality = std::numeric_limits<float>::quiet_NaN();
        CORE_CHECK(!quantizeToIndexed(a, packed, options));
        return true;
    }

    bool parallel()
    {
        Bitmap source(513, 257, rgba);
        pattern(source);
        Bitmap a(513, 257, IndexedFormat(8));
        Bitmap b(513, 257, IndexedFormat(8));
        ColorQuantizer mapper(source, 0.1f);
        const auto serial = mapper.map(a, source, false, false);
        CORE_CHECK(serial && !serial.parallel && !serial.dithered && serial.samples == 0);
        CORE_CHECK(mapper.map(b, source, false, true));
        CORE_CHECK(std::memcmp(a.image, b.image, 513 * 257) == 0);
        Surface overlap(513, 257, IndexedFormat(8), 513, source.image + source.stride);
        CORE_CHECK(mapper.map(overlap, source, false));
        CORE_CHECK(std::memcmp(a.image, overlap.image, 513 * 257) == 0);
        return true;
    }
}

int main(int argc, char* argv[])
{
    const test::Case cases[] =
    {
        { "lookup", lookup },
        { "full palette", fullPalette },
        { "diffusion", diffusion },
        { "training", training },
        { "parallel", parallel },
    };
    return test::run_cases("quantize", cases, std::size(cases), argc, argv);
}
