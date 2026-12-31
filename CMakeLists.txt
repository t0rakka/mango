cmake_minimum_required(VERSION 3.19)
project(mango
        VERSION 3.20.0
        DESCRIPTION "C++ Graphics Library for the NÖRDS"
        LANGUAGES CXX C)

# ------------------------------------------------------------------------------
# options
# ------------------------------------------------------------------------------

include(CMakeDependentOption)

# Top-level detection (PROJECT_IS_TOP_LEVEL needs CMake 3.21). Examples, tools, tests,
# window, OpenGL, Import3D, Vulkan and the install rules are on by default only at
# top level; a parent project turns on what it needs. BUILD_SHARED_LIBS is the
# consumer's choice.
if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(MANGO_IS_TOP_LEVEL ON)
else ()
    set(MANGO_IS_TOP_LEVEL OFF)
endif ()

if (MANGO_IS_TOP_LEVEL)
    OPTION(BUILD_SHARED_LIBS    "Build shared libraries"                 ON)
endif ()

# The options were called BUILD_<name> before the MANGO_ prefix. At top level a cached
# BUILD_<name> (an old build tree, or -DBUILD_<name> on the command line) moves into
# MANGO_BUILD_<name> once, unless that is already set (a fresh -DMANGO_BUILD_<name> wins),
# and the old cache entry is removed.
if (MANGO_IS_TOP_LEVEL)
    foreach (_name IN ITEMS WINDOW OPENGL VULKAN WEBGPU IMPORT3D AUDIO EXAMPLES TOOLS TESTS)
        if (DEFINED CACHE{BUILD_${_name}})
            if (NOT DEFINED CACHE{MANGO_BUILD_${_name}})
                set(MANGO_BUILD_${_name} "${BUILD_${_name}}" CACHE BOOL "Build ${_name} support")
                message(DEPRECATION "BUILD_${_name} is deprecated, use MANGO_BUILD_${_name}")
            else ()
                message(WARNING "BUILD_${_name} ignored, MANGO_BUILD_${_name} is already set")
            endif ()
            unset(BUILD_${_name} CACHE)
        endif ()
    endforeach ()
endif ()

OPTION(MANGO_BUILD_WINDOW   "Build mango-window (OpenGL and Vulkan presentation)" ${MANGO_IS_TOP_LEVEL})
OPTION(MANGO_BUILD_OPENGL   "Build OpenGL support"                  ${MANGO_IS_TOP_LEVEL})
OPTION(MANGO_BUILD_VULKAN   "Build the mango-vulkan library"        ${MANGO_IS_TOP_LEVEL})
OPTION(MANGO_BUILD_WEBGPU   "Build experimental browser WebGPU support" OFF)
OPTION(MANGO_BUILD_AUDIO    "Build stereo audio support"            ${MANGO_IS_TOP_LEVEL})
OPTION(MANGO_BUILD_IMPORT3D "Build Import3D support"                ${MANGO_IS_TOP_LEVEL})
OPTION(MANGO_BUILD_EXAMPLES "Build examples"                        ${MANGO_IS_TOP_LEVEL})
OPTION(MANGO_BUILD_TOOLS    "Build tools"                           ${MANGO_IS_TOP_LEVEL})
OPTION(MANGO_BUILD_TESTS    "Build tests"                           ${MANGO_IS_TOP_LEVEL})
OPTION(MANGO_INSTALL        "Generate install and export rules"     ${MANGO_IS_TOP_LEVEL})

# The Vulkan header mango-vulkan includes and the target it takes the include path
# and link from, for example <volk.h> and volk in an application that loads Vulkan itself
# (VK_NO_PROTOTYPES). A parent's normal variables win. Custom headers require
# MANGO_BUILD_WINDOW OFF (windowing uses the Vulkan prototypes).
if (NOT DEFINED MANGO_VULKAN_HEADER)
    set(MANGO_VULKAN_HEADER "<vulkan/vulkan.h>" CACHE STRING "Vulkan header included by mango-vulkan")
endif ()
if (NOT DEFINED MANGO_VULKAN_TARGET)
    set(MANGO_VULKAN_TARGET "Vulkan::Vulkan" CACHE STRING "Vulkan target linked by mango-vulkan")
endif ()

# OFF: the application compiles VMA_IMPLEMENTATION and provides vk_mem_alloc.h through
# the GPUOpen::VulkanMemoryAllocator target (any VMA 3.x with the functions mango calls).
# Static builds only.
OPTION(MANGO_VMA_IMPLEMENTATION "Compile the vendored VMA implementation into mango-vulkan" ON)

# The rest of this file reads BUILD_<name> as plain variables set from the MANGO_ options,
# so a parent's own BUILD_TESTS does not leak in.
foreach (_name IN ITEMS WINDOW OPENGL VULKAN WEBGPU IMPORT3D AUDIO EXAMPLES TOOLS TESTS)
    set(BUILD_${_name} ${MANGO_BUILD_${_name}})
endforeach ()

# Compatibility: MANGO_ENABLE_VULKAN_WINDOW mapped to MANGO_BUILD_WINDOW.
if (DEFINED CACHE{MANGO_ENABLE_VULKAN_WINDOW})
    message(DEPRECATION "MANGO_ENABLE_VULKAN_WINDOW is removed; use MANGO_BUILD_WINDOW")
    if (NOT MANGO_ENABLE_VULKAN_WINDOW)
        set(BUILD_WINDOW OFF)
        set(MANGO_BUILD_WINDOW OFF CACHE BOOL "Build mango-window (OpenGL and Vulkan presentation)" FORCE)
    endif ()
    unset(MANGO_ENABLE_VULKAN_WINDOW CACHE)
endif ()

# Compatibility: the old mango-vulkan-codec option mapped to headless mango-vulkan.
if (DEFINED MANGO_BUILD_VULKAN_CODEC AND MANGO_BUILD_VULKAN_CODEC AND NOT BUILD_VULKAN)
    message(DEPRECATION "MANGO_BUILD_VULKAN_CODEC is removed; use MANGO_BUILD_VULKAN=ON and MANGO_BUILD_WINDOW=OFF")
    set(BUILD_VULKAN ON)
    set(BUILD_WINDOW OFF)
    set(MANGO_BUILD_WINDOW OFF CACHE BOOL "Build mango-window (OpenGL and Vulkan presentation)" FORCE)
endif ()

# Window system backends (Linux). All compiled and linked together so the active
# backend is chosen at runtime via the WindowSystem enum; toggle one off to drop
# it from the binary (and its link-time dependency).
OPTION(ENABLE_XLIB          "Build the Xlib window backend (Linux)"      ON)
OPTION(ENABLE_XCB           "Build the Xcb window backend (Linux)"       ON)
OPTION(ENABLE_WAYLAND       "Build the Wayland window backend (Linux)"   ON)

# EGL is used for the Wayland GL context and, optionally, for the X11 backends.
# It is enabled by default on Linux so Wayland GL always works; the GLX path
# remains available for X11 regardless.
OPTION(ENABLE_EGL           "Use EGL for OpenGL context management"      ON)

OPTION(LIBRARY_ZLIB         "Enable ZLIB compression support"            ON)
OPTION(LIBRARY_ZSTD         "Enable ZSTD compression support"            ON)
OPTION(LIBRARY_DEFLATE      "Enable libdeflate (OFF = inflatelib)"       ON)
OPTION(LIBRARY_LCMS2        "Enable LCMS2 color management support"      ON)
OPTION(LIBRARY_BZIP2        "Enable BZIP2 compression support"           ON)
OPTION(LIBRARY_LZ4          "Enable LZ4 compression support"             ON)
OPTION(LIBRARY_LZMA         "Enable LZMA compression support"            ON)
OPTION(LIBRARY_LZFSE        "Enable LZFSE compression support"           ON)

OPTION(LIBRARY_ASTC         "Enable ASTC block compression support"      ON)

# Vulkan and WebGPU share font loading and shaping.
OPTION(LIBRARY_FREETYPE     "Use FreeType for FontRenderer (OFF = stb_truetype even if installed)" ON)
cmake_dependent_option(LIBRARY_HARFBUZZ "Use HarfBuzz text shaping (OFF even if installed; requires FreeType)" ON "LIBRARY_FREETYPE" OFF)

OPTION(IMAGE_FORMAT_IFF     "Enable IFF image format support"            ON)
OPTION(IMAGE_FORMAT_EXR     "Enable OpenEXR image format support"        ON)
OPTION(IMAGE_FORMAT_TIFF    "Enable TIFF image format support"           ON)
OPTION(IMAGE_FORMAT_PSD     "Enable Photoshop PSD image format support"  ON)
OPTION(IMAGE_FORMAT_JXR     "Enable JPEG XR image format support"        ON)
OPTION(IMAGE_FORMAT_JXL     "Enable JPEG-XL image format support"        ON)
OPTION(IMAGE_FORMAT_JP2     "Enable JPEG2000 image format support"       ON)
OPTION(IMAGE_FORMAT_HTJ2K   "Enable OpenJPH for EXR HTJ2K/LJ2K and standalone JPH/JHC (requires JP2 for standalone)" ON)
OPTION(IMAGE_FORMAT_WEBP    "Enable WebP image format support"           ON)
OPTION(IMAGE_FORMAT_WP2     "Enable WebP 2 image format support"         ON)
OPTION(IMAGE_FORMAT_AVIF    "Enable AVIF image format support"           ON)
OPTION(IMAGE_FORMAT_HEIF    "Enable HEIF image format support"           ON)
OPTION(IMAGE_FORMAT_CAMERA  "Enable camera raw image format (LibRaw)"    ON)
OPTION(IMAGE_FORMAT_RETRO   "Enable retro formats: Atari,C64,MSX, ..."   ON)
OPTION(IMAGE_FORMAT_KTX2    "Enable KTX2 image format support"           ON)

OPTION(ENABLE_NEON          "Enable ARM NEON instructions"               ON)
OPTION(ENABLE_SSE2          "Enable SSE2 instructions"                  OFF)
OPTION(ENABLE_SSE4          "Enable SSE4.1 and SSE4.2 instructions"      ON)
OPTION(ENABLE_AVX           "Enable AVX instructions"                   OFF)
OPTION(ENABLE_AVX2          "Enable AVX2 instructions"                  OFF)
OPTION(ENABLE_AVX512        "Enable AVX-512 instructions"               OFF)

OPTION(ENABLE_PCLMUL        "Enable PCLMUL"                             OFF)
OPTION(ENABLE_POPCNT        "Enable POPCNT"                             OFF)
OPTION(ENABLE_AES           "Enable AES"                                OFF)
OPTION(ENABLE_F16C          "Enable F16C conversion instructions"       OFF)
OPTION(ENABLE_LZCNT         "Enable LZCNT"                              OFF)
OPTION(ENABLE_BMI           "Enable BMI"                                OFF)
OPTION(ENABLE_BMI2          "Enable BMI2"                               OFF)
OPTION(ENABLE_FMA           "Enable FMA"                                OFF)
OPTION(ENABLE_SHA           "Enable SHA"                                OFF)

# Option to disable every optional library
# (BUILD_ALL, BUILD_MINIMAL, LIBRARY_DISABLE, INTEL_DELUXE and LINKER are read only at
# top level, so a parent's variables of the same name do not leak in.)
if (MANGO_IS_TOP_LEVEL)
    option(LIBRARY_DISABLE      "Disable ALL optional libraries"            OFF)
endif ()
if (MANGO_IS_TOP_LEVEL AND LIBRARY_DISABLE)
    set(IMAGE_FORMAT_IFF      OFF)
    set(IMAGE_FORMAT_EXR      OFF)
    set(IMAGE_FORMAT_TIFF     OFF)
    set(IMAGE_FORMAT_PSD      OFF)
    set(IMAGE_FORMAT_JXR      OFF)
    set(IMAGE_FORMAT_JXL      OFF)
    set(IMAGE_FORMAT_JP2      OFF)
    set(IMAGE_FORMAT_HTJ2K    OFF)
    set(IMAGE_FORMAT_WEBP     OFF)
    set(IMAGE_FORMAT_WP2      OFF)
    set(IMAGE_FORMAT_AVIF     OFF)
    set(IMAGE_FORMAT_HEIF     OFF)
    set(IMAGE_FORMAT_CAMERA   OFF)
    set(IMAGE_FORMAT_RETRO    OFF)
    # The browser presets use bundled Basis and SDK font ports. Keep
    # their individual switches available without probing host libraries.
    if (NOT BUILD_WEBGPU)
        set(IMAGE_FORMAT_KTX2 OFF)
        set(LIBRARY_FREETYPE OFF)
        set(LIBRARY_HARFBUZZ OFF)
    endif ()
    set(LIBRARY_BZIP2         OFF)
    set(LIBRARY_LZ4           OFF)
    set(LIBRARY_LZMA          OFF)
    set(LIBRARY_LZFSE         OFF)
endif ()

# Option to build everything
if (MANGO_IS_TOP_LEVEL)
    option(BUILD_ALL            "Build everything"                          OFF)
endif ()
if (MANGO_IS_TOP_LEVEL AND BUILD_ALL)
    set(BUILD_WINDOW      ON)
    set(BUILD_OPENGL      ON)
    set(BUILD_VULKAN      ON)
    set(BUILD_AUDIO       ON)
    set(BUILD_IMPORT3D    ON)
    set(BUILD_EXAMPLES    ON)
    set(BUILD_TOOLS       ON)
    set(BUILD_TESTS       ON)
endif ()

# Option to build only essentials
if (MANGO_IS_TOP_LEVEL)
    option(BUILD_MINIMAL        "Minimal build"                             OFF)
endif ()
if (MANGO_IS_TOP_LEVEL AND BUILD_MINIMAL)
    set(BUILD_WINDOW     OFF)
    set(BUILD_OPENGL     OFF)
    set(BUILD_VULKAN     OFF)
    set(BUILD_WEBGPU     OFF)
    set(BUILD_AUDIO      OFF)
    set(BUILD_IMPORT3D   OFF)
    set(BUILD_EXAMPLES   OFF)
    set(BUILD_TOOLS      OFF)
    set(BUILD_TESTS      OFF)
endif ()

# Option to enable every Intel ISA extension
if (MANGO_IS_TOP_LEVEL)
    option(INTEL_DELUXE         "Enable ALL Intel ISA extensions"           OFF)
endif ()
if (MANGO_IS_TOP_LEVEL AND INTEL_DELUXE)
    set(ENABLE_PCLMUL     ON)
    set(ENABLE_POPCNT     ON)
    set(ENABLE_AES        ON)
    set(ENABLE_F16C       ON)
    set(ENABLE_LZCNT      ON)
    set(ENABLE_BMI        ON)
    set(ENABLE_BMI2       ON)
    set(ENABLE_FMA        ON)
    set(ENABLE_SHA        ON)
endif ()

# Linker selection
if (MANGO_IS_TOP_LEVEL)
    set(LINKER "default" CACHE STRING "Linker to use (default, mold)")
    set_property(CACHE LINKER PROPERTY STRINGS default mold)
endif ()

# Emscripten
if (EMSCRIPTEN)
    # Host macOS toolchain variables must not leak into em++ invocations.
    set(CMAKE_OSX_ARCHITECTURES "" CACHE STRING "" FORCE)
    set(CMAKE_OSX_SYSROOT "" CACHE PATH "" FORCE)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "" CACHE STRING "" FORCE)

    if (BUILD_WINDOW)
        set(BUILD_WINDOW OFF)
    endif ()
    if (BUILD_OPENGL)
        set(BUILD_OPENGL OFF)
    endif ()
    if (BUILD_VULKAN)
        set(BUILD_VULKAN OFF)
    endif ()
    if (BUILD_IMPORT3D)
        set(BUILD_IMPORT3D OFF)
    endif ()

    if (BUILD_WEBGPU)
        set(MANGO_WEBGPU_THREADS 0 CACHE STRING "Browser thread pool workers (0 disables pthreads)")
        if (NOT MANGO_WEBGPU_THREADS MATCHES "^(0|[1-9][0-9]*)$")
            message(FATAL_ERROR "MANGO_WEBGPU_THREADS must be a non-negative integer")
        endif ()
        message(STATUS "Configuring for WebGPU in the browser (${MANGO_WEBGPU_THREADS} pool workers)")
        if (MANGO_WEBGPU_THREADS)
            # The tracer also creates a SerialQueue at startup.
            math(EXPR browser_threads "${MANGO_WEBGPU_THREADS} + 1")
            add_compile_options(-pthread)
            add_link_options(-pthread "-sPTHREAD_POOL_SIZE=${browser_threads}")
            add_compile_definitions(MANGO_WEBGPU_THREADS=${MANGO_WEBGPU_THREADS})
        endif ()
    else ()
        message(STATUS "Configuring for Node with pthreads")
        add_compile_options(-pthread)
        add_link_options(-pthread "-sPTHREAD_POOL_SIZE=32" "-sPTHREAD_POOL_SIZE_STRICT=0"
            "-sALLOW_MEMORY_GROWTH=1" "-sENVIRONMENT=node" "-sNODERAWFS=1")
    endif ()

    # Enable WebAssembly SIMD
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -msimd128")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -msimd128")

    # Enable Intel intrinsic transcoding to WASM SIMD
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -msse -msse2 -msse3 -mssse3 -msse4.1 -msse4.2")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -msse -msse2 -msse3 -mssse3 -msse4.1 -msse4.2")

elseif (BUILD_WEBGPU)
    message(FATAL_ERROR "MANGO_BUILD_WEBGPU currently requires the Emscripten toolchain")
endif ()

# ------------------------------------------------------------------------------
# build settings
# ------------------------------------------------------------------------------

# c++ standard
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if (MSVC)
    # Microsoft compiler does not generate __cplusplus automatically
    add_compile_options(/Zc:__cplusplus)
    # VS generator sets /EHsc by default; Ninja + MSVC does not.
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/EHsc>")
endif ()

if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif ()

if (WIN32 OR CYGWIN)
    set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)
endif ()

find_package(Threads)

if (BUILD_OPENGL AND NOT BUILD_WINDOW)
    message("    OpenGL: needs MANGO_BUILD_WINDOW, disabling")
    set(BUILD_OPENGL OFF)
endif ()

if (BUILD_OPENGL)
    if (WIN32)
        set(OpenGL_GL_PREFERENCE LEGACY)
    else ()
        set(OpenGL_GL_PREFERENCE GLVND)
    endif ()

    find_package(OpenGL QUIET)
    if (NOT OPENGL_FOUND)
        set(BUILD_OPENGL OFF)
    endif ()
endif ()

if (BUILD_VULKAN AND BUILD_WINDOW)
    # Windowing creates an instance and calls the Vulkan prototypes.
    if (NOT MANGO_VULKAN_HEADER STREQUAL "<vulkan/vulkan.h>")
        message(FATAL_ERROR "MANGO_VULKAN_HEADER ${MANGO_VULKAN_HEADER} needs MANGO_BUILD_WINDOW OFF")
    endif ()
endif ()

if (BUILD_VULKAN)
    # A Vulkan header or target chosen by the parent is a requirement, not a preference.
    if (NOT MANGO_VULKAN_TARGET STREQUAL "Vulkan::Vulkan")
        if (NOT TARGET ${MANGO_VULKAN_TARGET})
            message(FATAL_ERROR "MANGO_VULKAN_TARGET ${MANGO_VULKAN_TARGET} is not a target")
        endif ()
        if (MANGO_INSTALL)
            message(FATAL_ERROR "MANGO_VULKAN_TARGET ${MANGO_VULKAN_TARGET} needs MANGO_INSTALL OFF: the install export names only Vulkan::Vulkan")
        endif ()
    elseif (NOT TARGET Vulkan::Vulkan)
        find_package(Vulkan QUIET)
        if (NOT VULKAN_FOUND)
            if (NOT MANGO_VULKAN_HEADER STREQUAL "<vulkan/vulkan.h>")
                message(FATAL_ERROR "Vulkan not found (MANGO_VULKAN_HEADER ${MANGO_VULKAN_HEADER})")
            endif ()
            message("    Vulkan: not found, disabling Vulkan support")
            set(BUILD_VULKAN OFF)
        endif ()
    endif ()
endif ()

message("[${PROJECT_NAME}: ${PROJECT_VERSION}]")
list(APPEND CMAKE_MESSAGE_INDENT "    ")

message("Processor: ${CMAKE_SYSTEM_PROCESSOR}")

if (CMAKE_SYSTEM_PROCESSOR MATCHES "amd64.*|x86_64.*|AMD64.*")
    set(X86_64 1)
elseif (CMAKE_SYSTEM_PROCESSOR MATCHES "i686.*|i386.*|x86.*")
    set(X86 1)
elseif (CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64.*|AARCH64.*|arm64.*)")
    set(ARM64 1)
elseif (CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm.*|ARM.*)")
    set(ARM 1)
elseif (CMAKE_SYSTEM_PROCESSOR MATCHES "PPC64*|ppc64*|powerpc64*")
    set(PPC64 1)
elseif (CMAKE_SYSTEM_PROCESSOR MATCHES "PPC*|ppc*|powerpc*")
    set(PPC 1)
endif ()

message("Compiler: ${CMAKE_CXX_COMPILER_ID}")

if (CMAKE_CXX_COMPILER_ID MATCHES "MSVC")
    # msvc is set by cmake
elseif (CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    set(CLANG 1)
elseif (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Intel")
    set(GCC 1)
endif ()

# Configure linker
if (MANGO_IS_TOP_LEVEL AND LINKER STREQUAL "mold")
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -fuse-ld=mold")
        set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -fuse-ld=mold")
        set(CMAKE_MODULE_LINKER_FLAGS "${CMAKE_MODULE_LINKER_FLAGS} -fuse-ld=mold")
    else()
        message(WARNING "mold linker is only supported with GCC and Clang compilers")
    endif()
endif()

if (BUILD_SHARED_LIBS)
    message("Build: " ${CMAKE_BUILD_TYPE} " (shared)")
    set(INTERFACE PRIVATE)
else ()
    message("Build: " ${CMAKE_BUILD_TYPE} " (static)")
    set(INTERFACE PUBLIC)
endif ()

include(${CMAKE_CURRENT_LIST_DIR}/cmake/mango_find_module.cmake)

include_directories(BEFORE ${PROJECT_SOURCE_DIR}/include)

# ------------------------------------------------------------------------------
# install prefix
# ------------------------------------------------------------------------------

# vcpkg
if (MANGO_IS_TOP_LEVEL AND DEFINED ENV{VCPKG_ROOT})

    if (DEFINED VCPKG_TARGET_TRIPLET AND NOT VCPKG_TARGET_TRIPLET STREQUAL "")
        # Prefer cache variable (from preset or CLI)
        set(TRIPLET "${VCPKG_TARGET_TRIPLET}")
    elseif (DEFINED ENV{VCPKG_TARGET_TRIPLET} AND NOT "$ENV{VCPKG_TARGET_TRIPLET}" STREQUAL "")
        # Fallback to environment variable
        set(TRIPLET "$ENV{VCPKG_TARGET_TRIPLET}")
    elseif (DEFINED VCPKG_DEFAULT_TRIPLET AND NOT VCPKG_DEFAULT_TRIPLET STREQUAL "")
        # Fallback to default triplet (cache)
        set(TRIPLET "${VCPKG_DEFAULT_TRIPLET}")
    elseif (DEFINED ENV{VCPKG_DEFAULT_TRIPLET} AND NOT "$ENV{VCPKG_DEFAULT_TRIPLET}" STREQUAL "")
        # Fallback to default triplet (env)
        set(TRIPLET "$ENV{VCPKG_DEFAULT_TRIPLET}")
    else ()
        # Last fallback
        set(TRIPLET "")
    endif ()

    if (TRIPLET)
        set(CMAKE_INSTALL_PREFIX "$ENV{VCPKG_ROOT}/installed/${TRIPLET}" CACHE PATH "Install path prefix" FORCE)
    endif ()

    message("VCPKG_ROOT: " $ENV{VCPKG_ROOT})
    message("VCPKG_TARGET_TRIPLET: ${TRIPLET}")

endif ()

message("Installation Directory: ${CMAKE_INSTALL_PREFIX}")

# ------------------------------------------------------------------------------
# sources: mango
# ------------------------------------------------------------------------------

set(MANGO_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include/mango")
set(MANGO_SOURCE_DIR  "${CMAKE_CURRENT_SOURCE_DIR}/source/mango")

# Linux window backends: enabled by default, soft-disable when dev packages are missing.
if (UNIX AND NOT APPLE AND NOT EMSCRIPTEN AND BUILD_WINDOW)
    if (ENABLE_XLIB)
        find_package(X11)
        if (NOT X11_FOUND)
            message(WARNING "mango-window: Xlib dev packages not found; disabling ENABLE_XLIB")
            set(ENABLE_XLIB OFF CACHE BOOL "Build the Xlib window backend (Linux)" FORCE)
        endif ()
    endif ()
    if (ENABLE_XCB)
        find_package(PkgConfig QUIET)
        if (PkgConfig_FOUND)
            # Match the libs linked in cmake/mango_libraries.cmake (xcb/xkb.h lives in xcb-xkb).
            pkg_check_modules(XCB QUIET
                xcb xcb-xkb xcb-keysyms xcb-icccm xcb-randr xcb-sync xcb-glx x11-xcb)
            pkg_check_modules(XKBCOMMON QUIET xkbcommon)
            if (NOT XCB_FOUND OR NOT XKBCOMMON_FOUND)
                message(WARNING "mango-window: Xcb/xkbcommon dev packages not found; disabling ENABLE_XCB")
                set(ENABLE_XCB OFF CACHE BOOL "Build the Xcb window backend (Linux)" FORCE)
            endif ()
        else ()
            set(ENABLE_XCB OFF CACHE BOOL "Build the Xcb window backend (Linux)" FORCE)
        endif ()
    endif ()
    if (ENABLE_WAYLAND)
        find_package(PkgConfig QUIET)
        set(_mango_wayland_ok TRUE)
        if (PkgConfig_FOUND)
            pkg_check_modules(WAYLAND_CLIENT QUIET wayland-client wayland-cursor)
            pkg_check_modules(WAYLAND_PROTOCOLS QUIET wayland-protocols)
            find_program(WAYLAND_SCANNER wayland-scanner)
            if (WAYLAND_PROTOCOLS_FOUND)
                pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
            endif ()
            pkg_check_modules(LIBDECOR QUIET IMPORTED_TARGET libdecor-0)
            if (NOT WAYLAND_CLIENT_FOUND OR NOT WAYLAND_PROTOCOLS_FOUND OR NOT WAYLAND_SCANNER)
                set(_mango_wayland_ok FALSE)
            endif ()
        else ()
            set(_mango_wayland_ok FALSE)
        endif ()
        if (NOT _mango_wayland_ok)
            message(WARNING "mango-window: Wayland dev packages not found; disabling ENABLE_WAYLAND")
            set(ENABLE_WAYLAND OFF CACHE BOOL "Build the Wayland window backend (Linux)" FORCE)
        endif ()
    endif ()
    if (NOT ENABLE_XLIB AND NOT ENABLE_XCB AND NOT ENABLE_WAYLAND)
        message(FATAL_ERROR "mango-window: no Linux window backend available. Install X11, Xcb, and/or Wayland dev packages.")
    endif ()
    if (ENABLE_XLIB)
        set(MANGO_HAS_XLIB_WINDOW ON)
    endif ()
    if (ENABLE_XCB)
        set(MANGO_HAS_XCB_WINDOW ON)
    endif ()
    if (ENABLE_WAYLAND)
        set(MANGO_HAS_WAYLAND_WINDOW ON)
        if (TARGET PkgConfig::LIBDECOR)
            set(MANGO_HAS_LIBDECOR ON)
        endif ()
    endif ()
endif ()

if (BUILD_WINDOW)

    if (NOT EMSCRIPTEN)

        set(WINDOW_HEADERS
            ${MANGO_INCLUDE_DIR}/window/event_loop.hpp
            ${MANGO_INCLUDE_DIR}/window/registry.hpp
            ${MANGO_INCLUDE_DIR}/window/window.hpp
            ${MANGO_INCLUDE_DIR}/window/pointer.hpp
        )

    endif ()

    if (WIN32 OR CYGWIN)

        set(WINDOW_SOURCES
            ${MANGO_SOURCE_DIR}/window/win32/win32_window.cpp
        )
        list(APPEND WINDOW_SOURCES ${MANGO_SOURCE_DIR}/window/window.cpp)

    elseif (APPLE)

        set(WINDOW_SOURCES
            ${MANGO_SOURCE_DIR}/window/cocoa/cocoa_delegate.mm
            ${MANGO_SOURCE_DIR}/window/cocoa/cocoa_input.mm
            ${MANGO_SOURCE_DIR}/window/cocoa/cocoa_window.mm
            ${MANGO_SOURCE_DIR}/window/cocoa/cocoa_window_context.mm
        )
        list(APPEND WINDOW_SOURCES ${MANGO_SOURCE_DIR}/window/window.cpp)

    elseif (NOT EMSCRIPTEN)

        # Linux: compile every enabled backend together; the active one is chosen
        # at runtime. Each backend keeps its native headers in its own TU.
        set(WINDOW_SOURCES ${MANGO_SOURCE_DIR}/window/window.cpp)

        if (ENABLE_XLIB)
            list(APPEND WINDOW_SOURCES
                ${MANGO_SOURCE_DIR}/window/xlib/xlib_window.hpp
                ${MANGO_SOURCE_DIR}/window/xlib/xlib_window.cpp
            )
        endif ()

        if (ENABLE_XCB)
            list(APPEND WINDOW_SOURCES
                ${MANGO_SOURCE_DIR}/window/xcb/xcb_window.hpp
                ${MANGO_SOURCE_DIR}/window/xcb/xcb_window.cpp
            )
        endif ()

        if (ENABLE_WAYLAND)
            list(APPEND WINDOW_SOURCES
                ${MANGO_SOURCE_DIR}/window/wayland/wayland_window.hpp
                ${MANGO_SOURCE_DIR}/window/wayland/wayland_window.cpp
            )

            set(XDG_SHELL_XML "${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml")
            set(XDG_SHELL_CLIENT_HEADER "${CMAKE_CURRENT_BINARY_DIR}/xdg-shell-client-protocol.h")
            set(XDG_SHELL_PRIVATE_CODE "${CMAKE_CURRENT_BINARY_DIR}/xdg-shell-protocol.c")

            add_custom_command(
                OUTPUT ${XDG_SHELL_CLIENT_HEADER} ${XDG_SHELL_PRIVATE_CODE}
                COMMAND ${WAYLAND_SCANNER} client-header ${XDG_SHELL_XML} ${XDG_SHELL_CLIENT_HEADER}
                COMMAND ${WAYLAND_SCANNER} private-code ${XDG_SHELL_XML} ${XDG_SHELL_PRIVATE_CODE}
                DEPENDS ${XDG_SHELL_XML}
                COMMENT "Generating xdg-shell Wayland protocol"
                VERBATIM
            )

            set(XDG_DECORATION_XML "${WAYLAND_PROTOCOLS_DIR}/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml")
            set(XDG_DECORATION_CLIENT_HEADER "${CMAKE_CURRENT_BINARY_DIR}/xdg-decoration-client-protocol.h")
            set(XDG_DECORATION_PRIVATE_CODE "${CMAKE_CURRENT_BINARY_DIR}/xdg-decoration-protocol.c")

            add_custom_command(
                OUTPUT ${XDG_DECORATION_CLIENT_HEADER} ${XDG_DECORATION_PRIVATE_CODE}
                COMMAND ${WAYLAND_SCANNER} client-header ${XDG_DECORATION_XML} ${XDG_DECORATION_CLIENT_HEADER}
                COMMAND ${WAYLAND_SCANNER} private-code ${XDG_DECORATION_XML} ${XDG_DECORATION_PRIVATE_CODE}
                DEPENDS ${XDG_DECORATION_XML}
                COMMENT "Generating xdg-decoration Wayland protocol"
                VERBATIM
            )

            list(APPEND WINDOW_SOURCES ${XDG_SHELL_PRIVATE_CODE} ${XDG_DECORATION_PRIVATE_CODE})
            foreach(protocol pointer-constraints relative-pointer)
                set(xml "${WAYLAND_PROTOCOLS_DIR}/unstable/${protocol}/${protocol}-unstable-v1.xml")
                set(header "${CMAKE_CURRENT_BINARY_DIR}/${protocol}-client-protocol.h")
                set(code "${CMAKE_CURRENT_BINARY_DIR}/${protocol}-protocol.c")
                add_custom_command(OUTPUT ${header} ${code}
                    COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${header}
                    COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${code}
                    DEPENDS ${xml} VERBATIM)
                list(APPEND WINDOW_SOURCES ${header} ${code})
            endforeach()
        endif()

    endif ()

endif ()

if (BUILD_OPENGL)

    set(OPENGL_HEADERS
        ${MANGO_INCLUDE_DIR}/opengl/context.hpp
        ${MANGO_INCLUDE_DIR}/opengl/framebuffer.hpp
        ${MANGO_INCLUDE_DIR}/opengl/opengl.hpp
        ${MANGO_INCLUDE_DIR}/opengl/utilities.hpp
    )

    if (WIN32 OR CYGWIN)

        set(OPENGL_SOURCES
            ${MANGO_SOURCE_DIR}/opengl/context.cpp
            ${MANGO_SOURCE_DIR}/opengl/framebuffer.cpp
            ${MANGO_SOURCE_DIR}/opengl/utilities.cpp

            ${MANGO_SOURCE_DIR}/opengl/wgl/wgl_context.cpp
        )

    elseif (APPLE)

        set(OPENGL_SOURCES
            ${MANGO_SOURCE_DIR}/opengl/context.cpp
            ${MANGO_SOURCE_DIR}/opengl/framebuffer.cpp
            ${MANGO_SOURCE_DIR}/opengl/utilities.cpp

            ${MANGO_SOURCE_DIR}/opengl/cocoa/CustomOpenGLView.mm
            ${MANGO_SOURCE_DIR}/opengl/cocoa/cocoa_context.mm
        )

    elseif (EMSCRIPTEN)

        set(OPENGL_SOURCES
            ${MANGO_SOURCE_DIR}/opengl/context.cpp
            ${MANGO_SOURCE_DIR}/opengl/framebuffer.cpp
            ${MANGO_SOURCE_DIR}/opengl/utilities.cpp
        )

    else ()

        set(OPENGL_SOURCES
            ${MANGO_SOURCE_DIR}/opengl/context.cpp
            ${MANGO_SOURCE_DIR}/opengl/framebuffer.cpp
            ${MANGO_SOURCE_DIR}/opengl/utilities.cpp

            ${MANGO_SOURCE_DIR}/opengl/glx/glx_context.cpp
            ${MANGO_SOURCE_DIR}/opengl/glx/glx_xcb_context.cpp
            ${MANGO_SOURCE_DIR}/opengl/glx/glx_xlib_context.cpp

            ${MANGO_SOURCE_DIR}/opengl/egl/egl_context.cpp
            ${MANGO_SOURCE_DIR}/opengl/egl/egl_surface.cpp
            ${MANGO_SOURCE_DIR}/opengl/egl/egl_wayland.cpp
            ${MANGO_SOURCE_DIR}/opengl/egl/egl_xcb.cpp
            ${MANGO_SOURCE_DIR}/opengl/egl/egl_xlib.cpp
        )

    endif ()

endif ()

if (BUILD_VULKAN)

    # Always: device-level codecs, FontRenderer, and helpers (no window system).
    set(VULKAN_HEADERS
        ${MANGO_INCLUDE_DIR}/vulkan/allocator.hpp
        ${MANGO_INCLUDE_DIR}/vulkan/compiler.hpp
        ${MANGO_INCLUDE_DIR}/vulkan/font.hpp
        ${MANGO_INCLUDE_DIR}/vulkan/staging_arena.hpp
        ${MANGO_INCLUDE_DIR}/vulkan/texture_compressor.hpp
        ${MANGO_INCLUDE_DIR}/vulkan/texture_decoder.hpp
        ${MANGO_INCLUDE_DIR}/vulkan/vulkan_api.hpp
    )

    set(VULKAN_SOURCES
        ${MANGO_SOURCE_DIR}/vulkan/allocator.cpp
        ${MANGO_SOURCE_DIR}/vulkan/compiler.cpp
        ${MANGO_SOURCE_DIR}/vulkan/icc_compute.cpp
        ${MANGO_SOURCE_DIR}/vulkan/jpeg_compute.cpp
        ${MANGO_SOURCE_DIR}/vulkan/staging_arena.cpp
        ${MANGO_SOURCE_DIR}/vulkan/texture_compressor.cpp
        ${MANGO_SOURCE_DIR}/vulkan/texture_decoder.cpp
        ${MANGO_SOURCE_DIR}/vulkan/decompress/block_compute.cpp

        ${MANGO_SOURCE_DIR}/vulkan/compress/astc_arm_compute.cpp
        ${MANGO_SOURCE_DIR}/vulkan/compress/astc_niepp_compute.cpp
        ${MANGO_SOURCE_DIR}/vulkan/compress/bc1_compute.cpp
        ${MANGO_SOURCE_DIR}/vulkan/compress/bc4_compute.cpp
        ${MANGO_SOURCE_DIR}/vulkan/compress/bc6h_compute.cpp
        ${MANGO_SOURCE_DIR}/vulkan/compress/bc7_compute.cpp
        ${MANGO_SOURCE_DIR}/vulkan/compress/eac_compute.cpp
        ${MANGO_SOURCE_DIR}/vulkan/compress/eac_rg_compute.cpp
        ${MANGO_SOURCE_DIR}/vulkan/compress/etc1_compute.cpp
        ${MANGO_SOURCE_DIR}/vulkan/compress/etc2_a1_compute.cpp
        ${MANGO_SOURCE_DIR}/vulkan/compress/etc2_compute.cpp
        ${MANGO_SOURCE_DIR}/vulkan/compress/etc2_rgba_compute.cpp

        ${MANGO_SOURCE_DIR}/vulkan/font/font.cpp
        ${MANGO_SOURCE_DIR}/font/renderer.cpp
        ${MANGO_SOURCE_DIR}/font/glyph.cpp
        ${MANGO_SOURCE_DIR}/font/layout.cpp
        ${MANGO_SOURCE_DIR}/vulkan/font/shaders.cpp
        ${MANGO_SOURCE_DIR}/font/shape.cpp
    )

    # Opt-in: mango-window context, swapchain, and surface helpers.
    if (BUILD_WINDOW AND NOT EMSCRIPTEN)

        list(APPEND VULKAN_HEADERS
            ${MANGO_INCLUDE_DIR}/vulkan/colorspace.hpp
            ${MANGO_INCLUDE_DIR}/vulkan/context.hpp
            ${MANGO_INCLUDE_DIR}/vulkan/framebuffer.hpp
            ${MANGO_INCLUDE_DIR}/vulkan/render_target.hpp
            ${MANGO_INCLUDE_DIR}/vulkan/swapchain.hpp
            ${MANGO_INCLUDE_DIR}/vulkan/vulkan.hpp
        )

        list(APPEND VULKAN_SOURCES
            ${MANGO_SOURCE_DIR}/vulkan/colorspace.cpp
            ${MANGO_SOURCE_DIR}/vulkan/context.cpp
            ${MANGO_SOURCE_DIR}/vulkan/framebuffer.cpp
            ${MANGO_SOURCE_DIR}/vulkan/render_target.cpp
            ${MANGO_SOURCE_DIR}/vulkan/surface.cpp
            ${MANGO_SOURCE_DIR}/vulkan/swapchain.cpp
            ${MANGO_SOURCE_DIR}/vulkan/vulkan.cpp
            ${MANGO_SOURCE_DIR}/vulkan/vulkan_window.cpp
            ${MANGO_SOURCE_DIR}/vulkan/window_surface.cpp
            ${MANGO_SOURCE_DIR}/vulkan/window_surface_wayland.cpp
            ${MANGO_SOURCE_DIR}/vulkan/window_surface_win32.cpp
            ${MANGO_SOURCE_DIR}/vulkan/window_surface_xcb.cpp
            ${MANGO_SOURCE_DIR}/vulkan/window_surface_xlib.cpp
        )

    endif ()

endif ()

set(CORE_SOURCES
    ${MANGO_SOURCE_DIR}/core/adler32.cpp
    ${MANGO_SOURCE_DIR}/core/aes.cpp
    ${MANGO_SOURCE_DIR}/core/buffer.cpp
    ${MANGO_SOURCE_DIR}/core/compress.cpp
    ${MANGO_SOURCE_DIR}/core/cpuinfo.cpp
    ${MANGO_SOURCE_DIR}/core/crc32.cpp
    ${MANGO_SOURCE_DIR}/core/hash.cpp
    ${MANGO_SOURCE_DIR}/core/library.cpp
    ${MANGO_SOURCE_DIR}/core/md5.cpp
    ${MANGO_SOURCE_DIR}/core/memory.cpp
    ${MANGO_SOURCE_DIR}/core/sha1.cpp
    ${MANGO_SOURCE_DIR}/core/sha2.cpp
    ${MANGO_SOURCE_DIR}/core/string.cpp
    ${MANGO_SOURCE_DIR}/core/system.cpp
    ${MANGO_SOURCE_DIR}/core/taskgraph.cpp
    ${MANGO_SOURCE_DIR}/core/thread.cpp
    ${MANGO_SOURCE_DIR}/core/timer.cpp
)

set(FILESYSTEM_SOURCES
    ${MANGO_SOURCE_DIR}/filesystem/file.cpp
    ${MANGO_SOURCE_DIR}/filesystem/hbs.cpp
    ${MANGO_SOURCE_DIR}/filesystem/mapper.cpp
    ${MANGO_SOURCE_DIR}/filesystem/mapper_7z.cpp
    ${MANGO_SOURCE_DIR}/filesystem/mapper_hbs.cpp
    ${MANGO_SOURCE_DIR}/filesystem/mapper_iso.cpp
    ${MANGO_SOURCE_DIR}/filesystem/mapper_rar.cpp
    ${MANGO_SOURCE_DIR}/filesystem/mapper_zip.cpp
    ${MANGO_SOURCE_DIR}/filesystem/path.cpp
)

if (WIN32 OR CYGWIN)
    list(APPEND FILESYSTEM_SOURCES
        ${MANGO_SOURCE_DIR}/filesystem/win32/file_observer.cpp
        ${MANGO_SOURCE_DIR}/filesystem/win32/file_stream.cpp
        ${MANGO_SOURCE_DIR}/filesystem/win32/mapper_file.cpp
    )
else ()
    list(APPEND FILESYSTEM_SOURCES
        ${MANGO_SOURCE_DIR}/filesystem/unix/file_observer.cpp
        ${MANGO_SOURCE_DIR}/filesystem/unix/file_stream.cpp
        ${MANGO_SOURCE_DIR}/filesystem/unix/mapper_file.cpp
    )
endif ()

SET(MAIN_HEADER               "${MANGO_INCLUDE_DIR}/mango.hpp")
set(CORE_HEADERS
    ${MANGO_INCLUDE_DIR}/core/adler32.hpp
    ${MANGO_INCLUDE_DIR}/core/aes.hpp
    ${MANGO_INCLUDE_DIR}/core/atomic.hpp
    ${MANGO_INCLUDE_DIR}/core/bits.hpp
    ${MANGO_INCLUDE_DIR}/core/buffer.hpp
    ${MANGO_INCLUDE_DIR}/core/compress.hpp
    ${MANGO_INCLUDE_DIR}/core/configure.hpp
    ${MANGO_INCLUDE_DIR}/core/container.hpp
    ${MANGO_INCLUDE_DIR}/core/core.hpp
    ${MANGO_INCLUDE_DIR}/core/cpuinfo.hpp
    ${MANGO_INCLUDE_DIR}/core/crc32.hpp
    ${MANGO_INCLUDE_DIR}/core/endian.hpp
    ${MANGO_INCLUDE_DIR}/core/exception.hpp
    ${MANGO_INCLUDE_DIR}/core/format.hpp
    ${MANGO_INCLUDE_DIR}/core/half.hpp
    ${MANGO_INCLUDE_DIR}/core/hash.hpp
    ${MANGO_INCLUDE_DIR}/core/hash_map.hpp
    ${MANGO_INCLUDE_DIR}/core/library.hpp
    ${MANGO_INCLUDE_DIR}/core/memory.hpp
    ${MANGO_INCLUDE_DIR}/core/pointer.hpp
    ${MANGO_INCLUDE_DIR}/core/print.hpp
    ${MANGO_INCLUDE_DIR}/core/ring_buffer.hpp
    ${MANGO_INCLUDE_DIR}/core/stream.hpp
    ${MANGO_INCLUDE_DIR}/core/string.hpp
    ${MANGO_INCLUDE_DIR}/core/system.hpp
    ${MANGO_INCLUDE_DIR}/core/parallel.hpp
    ${MANGO_INCLUDE_DIR}/core/taskgraph.hpp
    ${MANGO_INCLUDE_DIR}/core/thread.hpp
    ${MANGO_INCLUDE_DIR}/core/timer.hpp
)
set(FILESYSTEM_HEADERS
    ${MANGO_INCLUDE_DIR}/filesystem/file.hpp
    ${MANGO_INCLUDE_DIR}/filesystem/fileobserver.hpp
    ${MANGO_INCLUDE_DIR}/filesystem/filesystem.hpp
    ${MANGO_INCLUDE_DIR}/filesystem/hbs.hpp
    ${MANGO_INCLUDE_DIR}/filesystem/indexer.hpp
    ${MANGO_INCLUDE_DIR}/filesystem/mapper.hpp
    ${MANGO_INCLUDE_DIR}/filesystem/path.hpp
)
set(IMAGE_HEADERS
    ${MANGO_INCLUDE_DIR}/image/bicubic.hpp
    ${MANGO_INCLUDE_DIR}/image/blitter.hpp
    ${MANGO_INCLUDE_DIR}/image/color.hpp
    ${MANGO_INCLUDE_DIR}/image/compression.hpp
    ${MANGO_INCLUDE_DIR}/image/decoder.hpp
    ${MANGO_INCLUDE_DIR}/image/encoder.hpp
    ${MANGO_INCLUDE_DIR}/image/exif.hpp
    ${MANGO_INCLUDE_DIR}/image/format.hpp
    ${MANGO_INCLUDE_DIR}/image/fourcc.hpp
    ${MANGO_INCLUDE_DIR}/image/image.hpp
    ${MANGO_INCLUDE_DIR}/image/inspect.hpp
    ${MANGO_INCLUDE_DIR}/image/jpeg.hpp
    ${MANGO_INCLUDE_DIR}/image/quantize.hpp
    ${MANGO_INCLUDE_DIR}/image/surface.hpp
)
set(JPEG_HEADERS
    ${MANGO_SOURCE_DIR}/jpeg/jpeg.hpp
    ${MANGO_SOURCE_DIR}/jpeg/jpeg_process_func.hpp
    ${MANGO_SOURCE_DIR}/jpeg/jpeg_process_neon.hpp
    ${MANGO_SOURCE_DIR}/jpeg/jpeg_process_sse2.hpp
)
set(MATH_HEADERS
    ${MANGO_INCLUDE_DIR}/math/accessor.hpp
    ${MANGO_INCLUDE_DIR}/math/camera.hpp
    ${MANGO_INCLUDE_DIR}/math/geometry.hpp
    ${MANGO_INCLUDE_DIR}/math/math.hpp
    ${MANGO_INCLUDE_DIR}/math/matrix.hpp
    ${MANGO_INCLUDE_DIR}/math/matrix3x3.hpp
    ${MANGO_INCLUDE_DIR}/math/matrix4x4.hpp
    ${MANGO_INCLUDE_DIR}/math/native.hpp
    ${MANGO_INCLUDE_DIR}/math/quaternion.hpp
    ${MANGO_INCLUDE_DIR}/math/spline.hpp
    ${MANGO_INCLUDE_DIR}/math/srgb.hpp
    ${MANGO_INCLUDE_DIR}/math/vector.hpp
    ${MANGO_INCLUDE_DIR}/math/vector128_int16x8.hpp
    ${MANGO_INCLUDE_DIR}/math/vector128_int32x4.hpp
    ${MANGO_INCLUDE_DIR}/math/vector128_int64x2.hpp
    ${MANGO_INCLUDE_DIR}/math/vector128_int8x16.hpp
    ${MANGO_INCLUDE_DIR}/math/vector128_uint16x8.hpp
    ${MANGO_INCLUDE_DIR}/math/vector128_uint32x4.hpp
    ${MANGO_INCLUDE_DIR}/math/vector128_uint64x2.hpp
    ${MANGO_INCLUDE_DIR}/math/vector128_uint8x16.hpp
    ${MANGO_INCLUDE_DIR}/math/vector256_int16x16.hpp
    ${MANGO_INCLUDE_DIR}/math/vector256_int32x8.hpp
    ${MANGO_INCLUDE_DIR}/math/vector256_int64x4.hpp
    ${MANGO_INCLUDE_DIR}/math/vector256_int8x32.hpp
    ${MANGO_INCLUDE_DIR}/math/vector256_uint16x16.hpp
    ${MANGO_INCLUDE_DIR}/math/vector256_uint32x8.hpp
    ${MANGO_INCLUDE_DIR}/math/vector256_uint64x4.hpp
    ${MANGO_INCLUDE_DIR}/math/vector256_uint8x32.hpp
    ${MANGO_INCLUDE_DIR}/math/vector512_int16x32.hpp
    ${MANGO_INCLUDE_DIR}/math/vector512_int32x16.hpp
    ${MANGO_INCLUDE_DIR}/math/vector512_int64x8.hpp
    ${MANGO_INCLUDE_DIR}/math/vector512_int8x64.hpp
    ${MANGO_INCLUDE_DIR}/math/vector512_uint16x32.hpp
    ${MANGO_INCLUDE_DIR}/math/vector512_uint32x16.hpp
    ${MANGO_INCLUDE_DIR}/math/vector512_uint64x8.hpp
    ${MANGO_INCLUDE_DIR}/math/vector512_uint8x64.hpp
    ${MANGO_INCLUDE_DIR}/math/vector_float16x4.hpp
    ${MANGO_INCLUDE_DIR}/math/vector_float32x16.hpp
    ${MANGO_INCLUDE_DIR}/math/vector_float32x2.hpp
    ${MANGO_INCLUDE_DIR}/math/vector_float32x3.hpp
    ${MANGO_INCLUDE_DIR}/math/vector_float32x4.hpp
    ${MANGO_INCLUDE_DIR}/math/vector_float32x8.hpp
    ${MANGO_INCLUDE_DIR}/math/vector_float64x2.hpp
    ${MANGO_INCLUDE_DIR}/math/vector_float64x3.hpp
    ${MANGO_INCLUDE_DIR}/math/vector_float64x4.hpp
    ${MANGO_INCLUDE_DIR}/math/vector_float64x8.hpp
    ${MANGO_INCLUDE_DIR}/math/vector_gather.hpp
)
set(SIMD_HEADERS
    ${MANGO_INCLUDE_DIR}/simd/altivec_128_float.hpp
    ${MANGO_INCLUDE_DIR}/simd/altivec_128_int.hpp
    ${MANGO_INCLUDE_DIR}/simd/altivec_convert.hpp
    ${MANGO_INCLUDE_DIR}/simd/avx2_256_int.hpp
    ${MANGO_INCLUDE_DIR}/simd/avx2_gather.hpp
    ${MANGO_INCLUDE_DIR}/simd/avx512_128_float.hpp
    ${MANGO_INCLUDE_DIR}/simd/avx512_128_int.hpp
    ${MANGO_INCLUDE_DIR}/simd/avx512_256_float.hpp
    ${MANGO_INCLUDE_DIR}/simd/avx512_256_int.hpp
    ${MANGO_INCLUDE_DIR}/simd/avx512_512_float.hpp
    ${MANGO_INCLUDE_DIR}/simd/avx512_512_int.hpp
    ${MANGO_INCLUDE_DIR}/simd/avx512_convert.hpp
    ${MANGO_INCLUDE_DIR}/simd/avx512_gather.hpp
    ${MANGO_INCLUDE_DIR}/simd/avx_256_float.hpp
    ${MANGO_INCLUDE_DIR}/simd/avx_256_int.hpp
    ${MANGO_INCLUDE_DIR}/simd/avx_convert.hpp
    ${MANGO_INCLUDE_DIR}/simd/common_gather.hpp
    ${MANGO_INCLUDE_DIR}/simd/common_mask.hpp
    ${MANGO_INCLUDE_DIR}/simd/composite_256_float.hpp
    ${MANGO_INCLUDE_DIR}/simd/composite_256_int.hpp
    ${MANGO_INCLUDE_DIR}/simd/composite_512_float.hpp
    ${MANGO_INCLUDE_DIR}/simd/composite_512_int.hpp
    ${MANGO_INCLUDE_DIR}/simd/msa_128_float.hpp
    ${MANGO_INCLUDE_DIR}/simd/msa_128_int.hpp
    ${MANGO_INCLUDE_DIR}/simd/msa_convert.hpp
    ${MANGO_INCLUDE_DIR}/simd/neon_128_float.hpp
    ${MANGO_INCLUDE_DIR}/simd/neon_128_int.hpp
    ${MANGO_INCLUDE_DIR}/simd/neon_64_float.hpp
    ${MANGO_INCLUDE_DIR}/simd/neon_64_int.hpp
    ${MANGO_INCLUDE_DIR}/simd/neon_convert.hpp
    ${MANGO_INCLUDE_DIR}/simd/scalar_128_float.hpp
    ${MANGO_INCLUDE_DIR}/simd/scalar_128_int.hpp
    ${MANGO_INCLUDE_DIR}/simd/scalar_64_float.hpp
    ${MANGO_INCLUDE_DIR}/simd/scalar_64_int.hpp
    ${MANGO_INCLUDE_DIR}/simd/scalar_convert.hpp
    ${MANGO_INCLUDE_DIR}/simd/scalar_detail.hpp
    ${MANGO_INCLUDE_DIR}/simd/simd.hpp
    ${MANGO_INCLUDE_DIR}/simd/sse2_128_float.hpp
    ${MANGO_INCLUDE_DIR}/simd/sse2_128_int.hpp
    ${MANGO_INCLUDE_DIR}/simd/sse2_convert.hpp
    ${MANGO_INCLUDE_DIR}/simd/wasm_128_float.hpp
    ${MANGO_INCLUDE_DIR}/simd/wasm_128_int.hpp
    ${MANGO_INCLUDE_DIR}/simd/wasm_convert.hpp
)
set(IMPORT3D_HEADERS
    ${MANGO_INCLUDE_DIR}/import3d/animation.hpp
    ${MANGO_INCLUDE_DIR}/import3d/import.hpp
    ${MANGO_INCLUDE_DIR}/import3d/import3d.hpp
    ${MANGO_INCLUDE_DIR}/import3d/import_3ds.hpp
    ${MANGO_INCLUDE_DIR}/import3d/import_bvh.hpp
    ${MANGO_INCLUDE_DIR}/import3d/import_fbx.hpp
    ${MANGO_INCLUDE_DIR}/import3d/import_gltf.hpp
    ${MANGO_INCLUDE_DIR}/import3d/import_lwo.hpp
    ${MANGO_INCLUDE_DIR}/import3d/import_obj.hpp
    ${MANGO_INCLUDE_DIR}/import3d/import_usd.hpp
    ${MANGO_INCLUDE_DIR}/import3d/mesh.hpp
)

set(IMAGE_SOURCES
    ${MANGO_SOURCE_DIR}/image/bicubic.cpp
    ${MANGO_SOURCE_DIR}/image/blitter.cpp
    ${MANGO_SOURCE_DIR}/image/block.cpp
    ${MANGO_SOURCE_DIR}/image/block_dxt.cpp
    ${MANGO_SOURCE_DIR}/image/block_fxt1.cpp
    ${MANGO_SOURCE_DIR}/image/block_pvrtc.cpp
    ${MANGO_SOURCE_DIR}/image/block_yuv.cpp
    ${MANGO_SOURCE_DIR}/image/color.cpp
    ${MANGO_SOURCE_DIR}/image/exif.cpp
    ${MANGO_SOURCE_DIR}/image/format.cpp
    ${MANGO_SOURCE_DIR}/image/image.cpp
    ${MANGO_SOURCE_DIR}/image/image_astc.cpp
    ${MANGO_SOURCE_DIR}/image/image_bmp.cpp
    ${MANGO_SOURCE_DIR}/image/image_dds.cpp
    ${MANGO_SOURCE_DIR}/image/image_gif.cpp
    ${MANGO_SOURCE_DIR}/image/image_hdr.cpp
    ${MANGO_SOURCE_DIR}/image/image_jpg.cpp
    ${MANGO_SOURCE_DIR}/image/image_ktx.cpp
    ${MANGO_SOURCE_DIR}/image/image_cel.cpp
    ${MANGO_SOURCE_DIR}/image/image_pcx.cpp
    ${MANGO_SOURCE_DIR}/image/image_pic.cpp
    ${MANGO_SOURCE_DIR}/image/image_pkm.cpp
    ${MANGO_SOURCE_DIR}/image/image_png.cpp
    ${MANGO_SOURCE_DIR}/image/image_pnm.cpp
    ${MANGO_SOURCE_DIR}/image/image_pvr.cpp
    ${MANGO_SOURCE_DIR}/image/image_qoi.cpp
    ${MANGO_SOURCE_DIR}/image/image_raw.cpp
    ${MANGO_SOURCE_DIR}/image/image_sgi.cpp
    ${MANGO_SOURCE_DIR}/image/image_tga.cpp
    ${MANGO_SOURCE_DIR}/image/inspect.cpp
    ${MANGO_SOURCE_DIR}/image/quantize.cpp
    ${MANGO_SOURCE_DIR}/image/surface.cpp
)
set(JPEG_SOURCES
    ${MANGO_SOURCE_DIR}/jpeg/jpeg_arithmetic.cpp
    ${MANGO_SOURCE_DIR}/jpeg/jpeg_decode.cpp
    ${MANGO_SOURCE_DIR}/jpeg/jpeg_encode.cpp
    ${MANGO_SOURCE_DIR}/jpeg/jpeg_frontend.cpp
    ${MANGO_SOURCE_DIR}/jpeg/jpeg_huffman.cpp
    ${MANGO_SOURCE_DIR}/jpeg/jpeg_idct.cpp
    ${MANGO_SOURCE_DIR}/jpeg/jpeg_process.cpp
)
set(MATH_SOURCES
    ${MANGO_SOURCE_DIR}/math/geometry.cpp
    ${MANGO_SOURCE_DIR}/math/math.cpp
    ${MANGO_SOURCE_DIR}/math/simd.cpp
)
set(SIMD_SOURCES "")
set(IMPORT3D_SOURCES
    ${MANGO_SOURCE_DIR}/import3d/import.cpp
    ${MANGO_SOURCE_DIR}/import3d/import_3ds.cpp
    ${MANGO_SOURCE_DIR}/import3d/import_bvh.cpp
    ${MANGO_SOURCE_DIR}/import3d/import_fbx.cpp
    ${MANGO_SOURCE_DIR}/import3d/import_gltf.cpp
    ${MANGO_SOURCE_DIR}/import3d/import_lwo.cpp
    ${MANGO_SOURCE_DIR}/import3d/import_obj.cpp
    ${MANGO_SOURCE_DIR}/import3d/import_usd.cpp
    ${MANGO_SOURCE_DIR}/import3d/usd/usd_text.cpp
    ${MANGO_SOURCE_DIR}/import3d/usd/usd_crate.cpp
    ${MANGO_SOURCE_DIR}/import3d/usd/usd_compose.cpp
    ${MANGO_SOURCE_DIR}/import3d/mesh.cpp
)

# ------------------------------------------------------------------------------
# sources: external
# ------------------------------------------------------------------------------

set(EXTERNAL_SOURCE_DIR  "${CMAKE_CURRENT_SOURCE_DIR}/source/external")

set(EXTERNAL_AES
    ${EXTERNAL_SOURCE_DIR}/aes/bc_aes.h
    ${EXTERNAL_SOURCE_DIR}/aes/bc_aes.cpp
)

set(EXTERNAL_BC
    ${EXTERNAL_SOURCE_DIR}/bc/BC.h
    ${EXTERNAL_SOURCE_DIR}/bc/BC.cpp
    ${EXTERNAL_SOURCE_DIR}/bc/BC4BC5.cpp
    ${EXTERNAL_SOURCE_DIR}/bc/BC6HBC7.cpp
)

set(EXTERNAL_CONCURRENT_QUEUE
    ${EXTERNAL_SOURCE_DIR}/concurrentqueue/atomicops.h
    ${EXTERNAL_SOURCE_DIR}/concurrentqueue/concurrentqueue.h
    ${EXTERNAL_SOURCE_DIR}/concurrentqueue/lightweightsemaphore.h
    ${EXTERNAL_SOURCE_DIR}/concurrentqueue/readerwriterqueue.h
)

if (LIBRARY_ASTC)
    set(EXTERNAL_ASTC
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_averages_and_directions.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_block_sizes.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_color_quantize.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_color_unquantize.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_compress_symbolic.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_compute_variance.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_decompress_symbolic.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_diagnostic_trace.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_entry.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_find_best_partitioning.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_ideal_endpoints_and_weights.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_image.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_integer_sequence.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_mathlib.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_mathlib_softfloat.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_partition_tables.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_percentile_tables.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_pick_best_endpoint_format.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_quantization.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_symbolic_physical.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_weight_align.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_weight_quant_xfer_tables.cpp
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc.h
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_diagnostic_trace.h
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_internal.h
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_internal_entry.h
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_mathlib.h
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_vecmathlib.h
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_vecmathlib_avx2_8.h
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_vecmathlib_common_4.h
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_vecmathlib_neon_4.h
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_vecmathlib_none_4.h
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_vecmathlib_sse_4.h
        ${EXTERNAL_SOURCE_DIR}/astc/astcenc_vecmathlib_sve_8.h
    )
endif ()

set(EXTERNAL_GOOGLE
    ${EXTERNAL_SOURCE_DIR}/google/etc.cpp
    ${EXTERNAL_SOURCE_DIR}/google/etc1.cpp
)

if (LIBRARY_LZMA)
    set(EXTERNAL_LZMA
        ${EXTERNAL_SOURCE_DIR}/lzma/7zTypes.h
        ${EXTERNAL_SOURCE_DIR}/lzma/7zWindows.h
        ${EXTERNAL_SOURCE_DIR}/lzma/Alloc.h
        ${EXTERNAL_SOURCE_DIR}/lzma/Compiler.h
        ${EXTERNAL_SOURCE_DIR}/lzma/CpuArch.h
        ${EXTERNAL_SOURCE_DIR}/lzma/LzFind.h
        ${EXTERNAL_SOURCE_DIR}/lzma/LzFindMt.h
        ${EXTERNAL_SOURCE_DIR}/lzma/LzHash.h
        ${EXTERNAL_SOURCE_DIR}/lzma/Lzma2Dec.h
        ${EXTERNAL_SOURCE_DIR}/lzma/Lzma2Enc.h
        ${EXTERNAL_SOURCE_DIR}/lzma/LzmaDec.h
        ${EXTERNAL_SOURCE_DIR}/lzma/MtCoder.h
        ${EXTERNAL_SOURCE_DIR}/lzma/MtDec.h
        ${EXTERNAL_SOURCE_DIR}/lzma/LzmaEnc.h
        ${EXTERNAL_SOURCE_DIR}/lzma/LzmaLib.h
        ${EXTERNAL_SOURCE_DIR}/lzma/Ppmd.h
        ${EXTERNAL_SOURCE_DIR}/lzma/Ppmd7.h
        ${EXTERNAL_SOURCE_DIR}/lzma/Ppmd8.h
        ${EXTERNAL_SOURCE_DIR}/lzma/Precomp.h
        ${EXTERNAL_SOURCE_DIR}/lzma/Threads.h
        ${EXTERNAL_SOURCE_DIR}/lzma/Alloc.c
        ${EXTERNAL_SOURCE_DIR}/lzma/CpuArch.c
        ${EXTERNAL_SOURCE_DIR}/lzma/LzFind.c
        ${EXTERNAL_SOURCE_DIR}/lzma/LzFindMt.c
        ${EXTERNAL_SOURCE_DIR}/lzma/LzFindOpt.c
        ${EXTERNAL_SOURCE_DIR}/lzma/Lzma2Dec.c
        ${EXTERNAL_SOURCE_DIR}/lzma/Lzma2Enc.c
        ${EXTERNAL_SOURCE_DIR}/lzma/LzmaDec.c
        ${EXTERNAL_SOURCE_DIR}/lzma/MtCoder.c
        ${EXTERNAL_SOURCE_DIR}/lzma/MtDec.c
        ${EXTERNAL_SOURCE_DIR}/lzma/7zStream.c
        ${EXTERNAL_SOURCE_DIR}/lzma/LzmaEnc.c
        ${EXTERNAL_SOURCE_DIR}/lzma/LzmaLib.c
        ${EXTERNAL_SOURCE_DIR}/lzma/Ppmd7.c
        ${EXTERNAL_SOURCE_DIR}/lzma/Ppmd7Dec.c
        ${EXTERNAL_SOURCE_DIR}/lzma/Ppmd7Enc.c
        ${EXTERNAL_SOURCE_DIR}/lzma/Ppmd8.c
        ${EXTERNAL_SOURCE_DIR}/lzma/Ppmd8Dec.c
        ${EXTERNAL_SOURCE_DIR}/lzma/Ppmd8Enc.c
        ${EXTERNAL_SOURCE_DIR}/lzma/Threads.c
    )
endif ()

if (LIBRARY_LZFSE)
    set(EXTERNAL_LZFSE
        ${EXTERNAL_SOURCE_DIR}/lzfse/lzfse.h
        ${EXTERNAL_SOURCE_DIR}/lzfse/lzfse_encode_tables.h
        ${EXTERNAL_SOURCE_DIR}/lzfse/lzfse_fse.h
        ${EXTERNAL_SOURCE_DIR}/lzfse/lzfse_internal.h
        ${EXTERNAL_SOURCE_DIR}/lzfse/lzfse_tunables.h
        ${EXTERNAL_SOURCE_DIR}/lzfse/lzvn_decode_base.h
        ${EXTERNAL_SOURCE_DIR}/lzfse/lzvn_encode_base.h
        ${EXTERNAL_SOURCE_DIR}/lzfse/lzfse_decode.c
        ${EXTERNAL_SOURCE_DIR}/lzfse/lzfse_decode_base.c
        ${EXTERNAL_SOURCE_DIR}/lzfse/lzfse_encode.c
        ${EXTERNAL_SOURCE_DIR}/lzfse/lzfse_encode_base.c
        ${EXTERNAL_SOURCE_DIR}/lzfse/lzfse_fse.c
        ${EXTERNAL_SOURCE_DIR}/lzfse/lzvn_decode_base.c
        ${EXTERNAL_SOURCE_DIR}/lzfse/lzvn_encode_base.c
    )
endif ()

set(MANGO_UNRAR_SOURCES
    global.cpp
    system.cpp
    errhnd.cpp
    options.cpp
    strlist.cpp
    strfn.cpp
    pathfn.cpp
    smallfn.cpp
    file.cpp
    filefn.cpp
    find.cpp
    match.cpp
    rawread.cpp
    crc.cpp
    crypt.cpp
    rijndael.cpp
    getbits.cpp
    rarvm.cpp
    sha1.cpp
    sha256.cpp
    blake2s.cpp
    hash.cpp
    rdwrfn.cpp
    unpack.cpp
    secpassword.cpp
    timefn.cpp
    unicode.cpp
    largepage.cpp
)
if (WIN32)
    list(APPEND MANGO_UNRAR_SOURCES isnt.cpp)
endif()
set(EXTERNAL_UNRAR "")
foreach(source ${MANGO_UNRAR_SOURCES})
    list(APPEND EXTERNAL_UNRAR "${EXTERNAL_SOURCE_DIR}/unrar/${source}")
endforeach()
set_source_files_properties(${EXTERNAL_UNRAR} PROPERTIES COMPILE_DEFINITIONS "SFX_MODULE;SILENT;NOVOLUME")
# mapper_rar.cpp includes rar.hpp and must use the same layout as the unrar TUs.
set_source_files_properties(
    "${MANGO_SOURCE_DIR}/filesystem/mapper_rar.cpp"
    PROPERTIES COMPILE_DEFINITIONS "SFX_MODULE;SILENT;NOVOLUME")
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    set_source_files_properties(${EXTERNAL_UNRAR} PROPERTIES
        COMPILE_OPTIONS "-Wno-dangling-else;-Wno-switch")
elseif(MSVC)
    set_source_files_properties(${EXTERNAL_UNRAR} PROPERTIES
        COMPILE_OPTIONS "/wd4061;/wd4062;/wd4706")
endif()

set(EXTERNAL_INFLATELIB
    ${EXTERNAL_SOURCE_DIR}/inflatelib/bitstream.h
    ${EXTERNAL_SOURCE_DIR}/inflatelib/huffman_tree.h
    ${EXTERNAL_SOURCE_DIR}/inflatelib/inflatelib.h
    ${EXTERNAL_SOURCE_DIR}/inflatelib/internal.h
    ${EXTERNAL_SOURCE_DIR}/inflatelib/window.h
    ${EXTERNAL_SOURCE_DIR}/inflatelib/bitstream.c
    ${EXTERNAL_SOURCE_DIR}/inflatelib/huffman_tree.c
    ${EXTERNAL_SOURCE_DIR}/inflatelib/inflate.c
    ${EXTERNAL_SOURCE_DIR}/inflatelib/window.c
)

if (LIBRARY_ZSTD)
    set(EXTERNAL_ZPNG
        ${EXTERNAL_SOURCE_DIR}/zpng/zpng.h
        ${EXTERNAL_SOURCE_DIR}/zpng/zpng.cpp
    )
else ()
    set(EXTERNAL_ZPNG "")
endif ()

if (IMAGE_FORMAT_KTX2)
    set(EXTERNAL_BASISU
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu.h
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_astc_hdr_4x4_rt_enc.h
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_astc_hdr_core.h
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_astc_helpers.h
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_containers.h
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_containers_impl.h
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_file_headers.h
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_idct.h
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_idct_neon.h
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_idct_scalar.h
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_idct_simd_tables.h
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_idct_sse41.h
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_job_pool.h
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_transcoder.h
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_transcoder_internal.h
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_transcoder_uastc.h
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_xbc7_decoder.h
        ${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_transcoder.cpp
    )
endif ()

set(EXTERNAL_IMPORT3D
    ${EXTERNAL_SOURCE_DIR}/fastgltf/include/fastgltf/base64.hpp
    ${EXTERNAL_SOURCE_DIR}/fastgltf/include/fastgltf/core.hpp
    ${EXTERNAL_SOURCE_DIR}/fastgltf/include/fastgltf/crc32.hpp
    ${EXTERNAL_SOURCE_DIR}/fastgltf/include/fastgltf/error.hpp
    ${EXTERNAL_SOURCE_DIR}/fastgltf/include/fastgltf/exporter.hpp
    ${EXTERNAL_SOURCE_DIR}/fastgltf/include/fastgltf/glb.hpp
    ${EXTERNAL_SOURCE_DIR}/fastgltf/include/fastgltf/math.hpp
    ${EXTERNAL_SOURCE_DIR}/fastgltf/include/fastgltf/parser.hpp
    ${EXTERNAL_SOURCE_DIR}/fastgltf/include/fastgltf/tools.hpp
    ${EXTERNAL_SOURCE_DIR}/fastgltf/include/fastgltf/types.hpp
    ${EXTERNAL_SOURCE_DIR}/fastgltf/include/fastgltf/uri.hpp
    ${EXTERNAL_SOURCE_DIR}/fastgltf/include/fastgltf/util.hpp

    ${EXTERNAL_SOURCE_DIR}/fastgltf/src/base64.cpp
    ${EXTERNAL_SOURCE_DIR}/fastgltf/src/crc32.cpp
    ${EXTERNAL_SOURCE_DIR}/fastgltf/src/exporter.cpp
    ${EXTERNAL_SOURCE_DIR}/fastgltf/src/io.cpp
    ${EXTERNAL_SOURCE_DIR}/fastgltf/src/parser.cpp
    ${EXTERNAL_SOURCE_DIR}/fastgltf/src/uri.cpp
    ${EXTERNAL_SOURCE_DIR}/fastgltf/src/validate.cpp

    ${EXTERNAL_SOURCE_DIR}/earcut/earcut.hpp
)

# Release amalgamations. Compiled as object libraries so mango's /arch and -m
# flags never reach them: simdjson picks an implementation at runtime, and an
# AVX flag on simdjson.cpp would bake that ISA into the fallback.
set(EXTERNAL_SIMDJSON
    ${EXTERNAL_SOURCE_DIR}/simdjson/simdjson.h
    ${EXTERNAL_SOURCE_DIR}/simdjson/simdjson.cpp
)
set(EXTERNAL_SIMDUTF
    ${EXTERNAL_SOURCE_DIR}/simdutf/simdutf.h
    ${EXTERNAL_SOURCE_DIR}/simdutf/simdutf.cpp
)

SOURCE_GROUP("external/aes"         FILES ${EXTERNAL_AES})
SOURCE_GROUP("external/bc"          FILES ${EXTERNAL_BC})
SOURCE_GROUP("external/concurrent"  FILES ${EXTERNAL_CONCURRENT_QUEUE})
if (LIBRARY_ASTC)
    SOURCE_GROUP("external/astc"        FILES ${EXTERNAL_ASTC})
endif ()
SOURCE_GROUP("external/google"      FILES ${EXTERNAL_GOOGLE})
if (LIBRARY_LZMA)
    SOURCE_GROUP("external/lzma"    FILES ${EXTERNAL_LZMA})
endif ()
if (LIBRARY_LZFSE)
    SOURCE_GROUP("external/lzfse"   FILES ${EXTERNAL_LZFSE})
endif ()
SOURCE_GROUP("external/unrar"       FILES ${EXTERNAL_UNRAR})
SOURCE_GROUP("external/inflatelib"  FILES ${EXTERNAL_INFLATELIB})
if (LIBRARY_ZSTD)
    SOURCE_GROUP("external/zpng"    FILES ${EXTERNAL_ZPNG})
endif ()
if (IMAGE_FORMAT_KTX2)
    SOURCE_GROUP("external/basisu"      FILES ${EXTERNAL_BASISU})
endif ()
SOURCE_GROUP("external/import3d"    FILES ${EXTERNAL_IMPORT3D})
SOURCE_GROUP("external/simdjson"    FILES ${EXTERNAL_SIMDJSON})
SOURCE_GROUP("external/simdutf"     FILES ${EXTERNAL_SIMDUTF})

mango_probe_image_format_dependencies()
mango_probe_font_dependencies()

if (BUILD_VULKAN)
    if (MANGO_HAS_FREETYPE)
        list(APPEND VULKAN_SOURCES ${MANGO_SOURCE_DIR}/font/face_freetype.cpp)
    else ()
        list(APPEND VULKAN_SOURCES ${MANGO_SOURCE_DIR}/font/face_stb.cpp)
    endif ()
endif ()

if (IMAGE_FORMAT_RETRO)
    list(APPEND IMAGE_SOURCES
        ${MANGO_SOURCE_DIR}/image/image_atari.cpp
        ${MANGO_SOURCE_DIR}/image/image_atari8.cpp
        ${MANGO_SOURCE_DIR}/image/image_c64.cpp
        ${MANGO_SOURCE_DIR}/image/image_msx.cpp
        ${MANGO_SOURCE_DIR}/image/image_pict.cpp
        ${MANGO_SOURCE_DIR}/image/image_retro.cpp
    )
endif ()

if (LIBRARY_ASTC)
    list(APPEND IMAGE_SOURCES ${MANGO_SOURCE_DIR}/image/block_astc.cpp)
endif ()

if (LIBRARY_ZSTD)
    list(APPEND IMAGE_SOURCES ${MANGO_SOURCE_DIR}/image/image_zpng.cpp)
endif ()

if (IMAGE_FORMAT_KTX2)
    list(APPEND IMAGE_SOURCES ${MANGO_SOURCE_DIR}/image/image_ktx2.cpp)
endif ()

if (IMAGE_FORMAT_IFF)
    list(APPEND IMAGE_SOURCES ${MANGO_SOURCE_DIR}/image/image_iff.cpp)
endif ()

if (IMAGE_FORMAT_EXR)
    list(APPEND IMAGE_SOURCES ${MANGO_SOURCE_DIR}/image/image_exr.cpp)
endif ()

if (IMAGE_FORMAT_TIFF)
    list(APPEND IMAGE_SOURCES
        ${MANGO_SOURCE_DIR}/image/image_tiff.cpp
        ${MANGO_SOURCE_DIR}/image/ccitt_fax_decode.cpp
    )
endif ()

if (IMAGE_FORMAT_PSD)
    list(APPEND IMAGE_SOURCES ${MANGO_SOURCE_DIR}/image/image_psd.cpp)
endif ()

if (IMAGE_FORMAT_JXR)
    list(APPEND IMAGE_SOURCES ${MANGO_SOURCE_DIR}/image/image_jxr.cpp)
endif ()

if (IMAGE_FORMAT_JXL)
    list(APPEND IMAGE_SOURCES ${MANGO_SOURCE_DIR}/image/image_jxl.cpp)
endif ()

if (IMAGE_FORMAT_JP2)
    list(APPEND IMAGE_SOURCES ${MANGO_SOURCE_DIR}/image/image_jp2.cpp)
endif ()

if (IMAGE_FORMAT_WEBP)
    list(APPEND IMAGE_SOURCES ${MANGO_SOURCE_DIR}/image/image_webp.cpp)
endif ()

if (IMAGE_FORMAT_WP2)
    list(APPEND IMAGE_SOURCES ${MANGO_SOURCE_DIR}/image/image_wp2.cpp)
endif ()

if (IMAGE_FORMAT_AVIF)
    list(APPEND IMAGE_SOURCES ${MANGO_SOURCE_DIR}/image/image_avif.cpp)
endif ()

if (IMAGE_FORMAT_HEIF)
    list(APPEND IMAGE_SOURCES ${MANGO_SOURCE_DIR}/image/image_heif.cpp)
endif ()

if (IMAGE_FORMAT_CAMERA)
    list(APPEND IMAGE_SOURCES ${MANGO_SOURCE_DIR}/image/image_camera.cpp)
endif ()

SOURCE_GROUP("include"              FILES ${MAIN_HEADER})
SOURCE_GROUP("include/core"         FILES ${CORE_HEADERS})
SOURCE_GROUP("include/filesystem"   FILES ${FILESYSTEM_HEADERS})
SOURCE_GROUP("include/image"        FILES ${IMAGE_HEADERS})
SOURCE_GROUP("include/jpeg"         FILES ${JPEG_HEADERS})
SOURCE_GROUP("include/math"         FILES ${MATH_HEADERS})
SOURCE_GROUP("include/simd"         FILES ${SIMD_HEADERS})
SOURCE_GROUP("include/window"       FILES ${WINDOW_HEADERS})
SOURCE_GROUP("include/opengl"       FILES ${OPENGL_HEADERS})
SOURCE_GROUP("include/vulkan"       FILES ${VULKAN_HEADERS})
SOURCE_GROUP("include/import3d"     FILES ${IMPORT3D_HEADERS})

SOURCE_GROUP("source/core"          FILES ${CORE_SOURCES})
SOURCE_GROUP("source/filesystem"    FILES ${FILESYSTEM_SOURCES})
SOURCE_GROUP("source/image"         FILES ${IMAGE_SOURCES})
SOURCE_GROUP("source/jpeg"          FILES ${JPEG_SOURCES})
SOURCE_GROUP("source/math"          FILES ${MATH_SOURCES})
SOURCE_GROUP("source/window"        FILES ${WINDOW_SOURCES})
SOURCE_GROUP("source/opengl"        FILES ${OPENGL_SOURCES})
SOURCE_GROUP("source/vulkan"        FILES ${VULKAN_SOURCES})
SOURCE_GROUP("source/import3d"      FILES ${IMPORT3D_SOURCES})

# ------------------------------------------------------------------------------
# libraries
# ------------------------------------------------------------------------------

include(${CMAKE_CURRENT_LIST_DIR}/cmake/mango_libraries.cmake)

if (IMAGE_FORMAT_HTJ2K AND (IMAGE_FORMAT_EXR OR IMAGE_FORMAT_JP2))
    add_subdirectory(${EXTERNAL_SOURCE_DIR}/openjph)
    target_sources(mango-image PRIVATE $<TARGET_OBJECTS:mango-openjph>)
    set_source_files_properties(
        ${MANGO_SOURCE_DIR}/image/image_exr.cpp
        ${MANGO_SOURCE_DIR}/image/image_jp2.cpp
        PROPERTIES INCLUDE_DIRECTORIES "${EXTERNAL_SOURCE_DIR}/openjph/core/openjph"
                   COMPILE_DEFINITIONS "ojph=mango_ojph;ojph_aligned_malloc=mango_ojph_aligned_malloc;ojph_aligned_free=mango_ojph_aligned_free")
endif ()

if (LIBRARY_LZMA)
    target_compile_definitions(mango-core PRIVATE "MANGO_ENABLE_LZMA")
endif ()

if (LIBRARY_LZFSE)
    target_compile_definitions(mango-core PRIVATE "MANGO_ENABLE_LZFSE")
endif ()

if (LIBRARY_ASTC)
    target_compile_definitions(mango-image PRIVATE "MANGO_ENABLE_ASTC")
endif ()

foreach (_image_format IN ITEMS IFF EXR TIFF PSD RETRO KTX2 JXR JXL JP2 HTJ2K WEBP WP2 AVIF HEIF CAMERA)
    if (IMAGE_FORMAT_${_image_format})
        target_compile_definitions(mango-image PRIVATE "IMAGE_FORMAT_${_image_format}")
    endif ()
endforeach ()

mango_link_libraries()

# ------------------------------------------------------------------------------
# configuration
# ------------------------------------------------------------------------------

include(${CMAKE_CURRENT_LIST_DIR}/cmake/mango_simd.cmake)
mango_configure_isa()

# ------------------------------------------------------------------------------
# details
# ------------------------------------------------------------------------------

if (BUILD_WINDOW)
    set(_mango_window_systems)
    if (WIN32 OR CYGWIN)
        list(APPEND _mango_window_systems "Win32")
    elseif (APPLE)
        list(APPEND _mango_window_systems "Cocoa")
    else ()
        if (MANGO_HAS_XLIB_WINDOW)
            list(APPEND _mango_window_systems "Xlib")
        endif ()
        if (MANGO_HAS_XCB_WINDOW)
            list(APPEND _mango_window_systems "Xcb")
        endif ()
        if (MANGO_HAS_WAYLAND_WINDOW)
            if (MANGO_HAS_LIBDECOR)
                list(APPEND _mango_window_systems "Wayland (libdecor)")
            else ()
                list(APPEND _mango_window_systems "Wayland")
            endif ()
        endif ()
    endif ()
    if (_mango_window_systems)
        message("[WindowSystem]")
        foreach (_ws IN LISTS _mango_window_systems)
            message("    ${_ws}")
        endforeach ()
    endif ()
    unset(_mango_window_systems)
    unset(_ws)
endif ()

if (BUILD_VULKAN)
    message("[Vulkan]")
    if (BUILD_WINDOW)
        message("    Windowing:       ON")
    else ()
        message("    Windowing:       OFF")
    endif ()
    if (MANGO_HAS_FREETYPE)
        message("    FontRenderer:    FreeType")
    else ()
        message("    FontRenderer:    stb_truetype")
    endif ()
    if (MANGO_HAS_HARFBUZZ)
        message("    Text shaping:    HarfBuzz")
    elseif (LIBRARY_HARFBUZZ AND MANGO_HAS_FREETYPE)
        message("    Text shaping:    disabled (not found)")
    elseif (LIBRARY_FREETYPE AND MANGO_HAS_FREETYPE)
        message("    Text shaping:    disabled (LIBRARY_HARFBUZZ=OFF)")
    endif ()
    message("    MANGO_VULKAN_HEADER:      " ${MANGO_VULKAN_HEADER})
    message("    MANGO_VULKAN_TARGET:      " ${MANGO_VULKAN_TARGET})
    message("    MANGO_VMA_IMPLEMENTATION: " ${MANGO_VMA_IMPLEMENTATION})
endif ()

list(POP_BACK CMAKE_MESSAGE_INDENT)

# ------------------------------------------------------------------------------
# Build Options
# ------------------------------------------------------------------------------

message("[Build Options]")
message("    BUILD_WINDOW:             " ${BUILD_WINDOW})
message("    BUILD_OPENGL:             " ${BUILD_OPENGL})
message("    BUILD_VULKAN:             " ${BUILD_VULKAN})
message("    BUILD_WEBGPU:             " ${BUILD_WEBGPU})
message("    BUILD_AUDIO:              " ${BUILD_AUDIO})
message("    BUILD_IMPORT3D:           " ${BUILD_IMPORT3D})
message("    BUILD_EXAMPLES:           " ${BUILD_EXAMPLES})
message("    BUILD_TOOLS:              " ${BUILD_TOOLS})
message("    BUILD_TESTS:              " ${BUILD_TESTS})
message("    MANGO_INSTALL:            " ${MANGO_INSTALL})

# ------------------------------------------------------------------------------
# install
# ------------------------------------------------------------------------------

include(GNUInstallDirs)

if (MANGO_INSTALL)

    if (TARGET mango-openjph)
        install(FILES ${EXTERNAL_SOURCE_DIR}/openjph/LICENSE
            DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/mango/openjph)
    endif ()

    # install mango headers
    install(
        DIRECTORY ${PROJECT_SOURCE_DIR}/include/
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        FILES_MATCHING PATTERN "*.h*"
    )

    install(FILES
        ${MANGO_INCLUDE_DIR}/core/external/gtl/LICENSE
        ${MANGO_INCLUDE_DIR}/core/external/gtl/LICENSE_1_0.txt
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/mango/core/external/gtl)

    set(MANGO_INSTALL_BINDIR "$<IF:$<CONFIG:Debug>,debug/${CMAKE_INSTALL_BINDIR},${CMAKE_INSTALL_BINDIR}>")
    set(MANGO_INSTALL_LIBDIR "$<IF:$<CONFIG:Debug>,debug/${CMAKE_INSTALL_LIBDIR},${CMAKE_INSTALL_LIBDIR}>")

    foreach (_lib IN LISTS MANGO_LIBRARY_TARGETS)
        mango_set_install_rpath(${_lib})
    endforeach ()

    install(TARGETS ${MANGO_LIBRARY_TARGETS}
        EXPORT mango-config
        RUNTIME DESTINATION ${MANGO_INSTALL_BINDIR}
        LIBRARY DESTINATION ${MANGO_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${MANGO_INSTALL_LIBDIR}
    )

    # install mango pdb files (only for windows)
    if (WIN32 AND TARGET_PDB_FILE)
        install(FILES $<TARGET_PDB_FILE:mango>
            DESTINATION $<IF:$<CONFIG:Debug>,debug/bin,bin> OPTIONAL
        )
    endif ()

    # install mango cmake config
    install(
        EXPORT "mango-config"
        NAMESPACE mango::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mango
        FILE "mango-targets.cmake"
    )

    # configure and install config file
    if (BUILD_VULKAN AND NOT BUILD_SHARED_LIBS)
        set(MANGO_EXPORT_GLSLANG ON)
    else ()
        set(MANGO_EXPORT_GLSLANG OFF)
    endif ()
    include(CMakePackageConfigHelpers)
    configure_package_config_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/mango-config.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/mango-config.cmake"
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mango
    )

    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/mango-config-version.cmake"
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion
    )

    install(
        FILES
            "${CMAKE_CURRENT_BINARY_DIR}/mango-config.cmake"
            "${CMAKE_CURRENT_BINARY_DIR}/mango-config-version.cmake"
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mango
    )

endif ()

# ------------------------------------------------------------------------------
# examples
# ------------------------------------------------------------------------------

if (BUILD_EXAMPLES)

    add_subdirectory(examples)

    if (WIN32 AND BUILD_SHARED_LIBS)
        foreach (x ${EXAMPLE_BINARY_FOLDERS})

            get_filename_component(folder_name ${x} NAME)
            set(destination_folder ${x}/${CMAKE_CFG_INTDIR})

            foreach (lib ${MANGO_LIBRARY_TARGETS})
                add_custom_target(copy_${lib}_to_${folder_name} ALL
                    COMMAND ${CMAKE_COMMAND} -E make_directory "${destination_folder}"
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:${lib}>" "${destination_folder}"
                    DEPENDS ${lib}
                )
            endforeach ()

            get_directory_property(example_targets DIRECTORY ${x} BUILDSYSTEM_TARGETS)
            foreach (target ${example_targets})
                if (NOT TARGET ${target})
                    continue()
                endif ()
                get_target_property(target_type ${target} TYPE)
                if (target_type STREQUAL "EXECUTABLE")
                    foreach (lib ${MANGO_LIBRARY_TARGETS})
                        add_dependencies(${target} copy_${lib}_to_${folder_name})
                    endforeach ()
                endif ()
            endforeach ()
        endforeach ()
    endif ()

endif ()

# ------------------------------------------------------------------------------
# tools
# ------------------------------------------------------------------------------

if (BUILD_TOOLS)

    add_subdirectory(tools)

    if (WIN32 AND BUILD_SHARED_LIBS)
        foreach (x ${TOOL_BINARY_FOLDERS})

            get_filename_component(folder_name ${x} NAME)
            set(destination_folder ${x}/${CMAKE_CFG_INTDIR})

            foreach (lib ${MANGO_LIBRARY_TARGETS})
                add_custom_target(copy_${lib}_to_tools_${folder_name} ALL
                    COMMAND ${CMAKE_COMMAND} -E make_directory "${destination_folder}"
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:${lib}>" "${destination_folder}"
                    DEPENDS ${lib}
                )
            endforeach ()

            get_directory_property(tool_targets DIRECTORY ${x} BUILDSYSTEM_TARGETS)
            foreach (target ${tool_targets})
                if (NOT TARGET ${target})
                    continue()
                endif ()
                get_target_property(target_type ${target} TYPE)
                if (target_type STREQUAL "EXECUTABLE")
                    foreach (lib ${MANGO_LIBRARY_TARGETS})
                        add_dependencies(${target} copy_${lib}_to_tools_${folder_name})
                    endforeach ()
                endif ()
            endforeach ()
        endforeach ()
    endif ()

endif ()

# ------------------------------------------------------------------------------
# tests
# ------------------------------------------------------------------------------

if (BUILD_TESTS)

    enable_testing()
    add_subdirectory(tests)

endif ()
