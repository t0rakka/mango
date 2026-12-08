/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

// The Vulkan header of mango-vulkan. CMake option MANGO_VULKAN_HEADER names a
// replacement for <vulkan/vulkan.h>, for example <volk.h> in an application that
// loads Vulkan itself and defines VK_NO_PROTOTYPES; mango-vulkan then calls Vulkan
// through the function pointers that header declares. Custom headers require
// MANGO_BUILD_WINDOW OFF.

// A consumer that defines VK_USE_PLATFORM_WIN32_KHR makes the Vulkan header include
// windows.h; keep its min / max macros away from std::min / std::max.
#if defined(_WIN32)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
#endif

#if defined(MANGO_VULKAN_HEADER)
    #include MANGO_VULKAN_HEADER
#else
    #include <vulkan/vulkan.h>
#endif
