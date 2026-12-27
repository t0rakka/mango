/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#ifdef _MSC_VER
    // Respect a consumer that configured fmt (or included it) first.
    #ifndef FMT_UNICODE
        #define FMT_UNICODE 0
    #endif
    #pragma warning(disable : 5045)
#endif
#include <fmt/format.h>
#include <fmt/color.h>
