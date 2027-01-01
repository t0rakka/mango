/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "core_test.hpp"

using namespace mango;
using namespace mango::image;

namespace
{
    const Format rgba(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);

    bool constant(int width, int height, int w, int h)
    {
        Bitmap source(width, height, rgba);
        Bitmap dest(w, h, rgba);
        const u32 color = 0xff804020;
        for (int y = 0; y < height; ++y)
            std::fill_n(source.address<u32>(0, y), width, color);
        u32_bicubic_blit(dest, source, 0, 0, float(width), float(height));
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                CORE_CHECK(*dest.address<u32>(x, y) == color);
        return true;
    }

    bool boundaries()
    {
        CORE_CHECK(constant(2560, 1600, 600, 400));
        CORE_CHECK(constant(2560, 1600, 1, 1));
        CORE_CHECK(constant(1, 1, 31, 17));
        CORE_CHECK(constant(17, 9, 7, 24));
        CORE_CHECK(constant(9, 17, 24, 7));
        return true;
    }

    bool average()
    {
        Bitmap source(2, 2, rgba);
        Bitmap dest(1, 1, rgba);
        *source.address<u32>(0, 0) = 0xff000000;
        *source.address<u32>(1, 0) = 0xff000080;
        *source.address<u32>(0, 1) = 0xff008000;
        *source.address<u32>(1, 1) = 0xff800000;
        u32_bicubic_blit(dest, source, 0, 0, 2, 2);
        CORE_CHECK(*dest.address<u32>() == 0xff202020);
        return true;
    }
}

int main(int argc, char* argv[])
{
    const test::Case cases[] =
    {
        { "boundaries", boundaries },
        { "average", average },
    };
    return test::run_cases("bicubic", cases, std::size(cases), argc, argv);
}
