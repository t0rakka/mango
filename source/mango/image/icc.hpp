/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <mango/core/memory.hpp>

namespace mango::image::detail
{
    // One linear sRGB contribution per channel and possible input byte.
    // The fourth component pads each vector for std430.
    struct IccTable
    {
        float rgb[3][256][4];
    };

    enum class IccMode { Pending, Unavailable, Cpu, Compute };
    IccMode buildIccTable(IccTable& table, ConstMemory icc);
}
