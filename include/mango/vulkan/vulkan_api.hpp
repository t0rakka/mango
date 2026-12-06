/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

// The Vulkan header of the codec library (mango-vulkan-codec). CMake option
// MANGO_VULKAN_HEADER names a replacement for <vulkan/vulkan.h>, for example <volk.h>
// in an application that loads Vulkan itself and defines VK_NO_PROTOTYPES; the codec
// then calls Vulkan through the function pointers that header declares.
#if defined(MANGO_VULKAN_HEADER)
    #include MANGO_VULKAN_HEADER
#else
    #include <vulkan/vulkan.h>
#endif
