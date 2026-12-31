# Mango v3 library targets (included from root CMakeLists.txt)

set(MANGO_SOVERSION 3)

set(MANGO_CORE_SOURCES
    ${MAIN_HEADER}
    ${CORE_HEADERS}
    ${CORE_SOURCES}
    ${FILESYSTEM_HEADERS}
    ${FILESYSTEM_SOURCES}
    ${MATH_HEADERS}
    ${MATH_SOURCES}
    ${SIMD_HEADERS}
    ${SIMD_SOURCES}
    ${EXTERNAL_AES}
    ${EXTERNAL_CONCURRENT_QUEUE}
    ${EXTERNAL_UNRAR}
    ${EXTERNAL_INFLATELIB}
)

set(MANGO_IMAGE_SOURCES
    ${IMAGE_HEADERS}
    ${IMAGE_SOURCES}
    ${JPEG_HEADERS}
    ${JPEG_SOURCES}
    ${EXTERNAL_BC}
    ${EXTERNAL_GOOGLE}
    ${EXTERNAL_ZPNG}
)

if (IMAGE_FORMAT_KTX2)
    list(APPEND MANGO_IMAGE_SOURCES ${EXTERNAL_BASISU})
endif ()

if (LIBRARY_ASTC)
    list(APPEND MANGO_IMAGE_SOURCES ${EXTERNAL_ASTC})
endif ()

if (LIBRARY_LZMA)
    list(APPEND MANGO_CORE_SOURCES ${EXTERNAL_LZMA})
endif ()
if (LIBRARY_LZFSE)
    list(APPEND MANGO_CORE_SOURCES ${EXTERNAL_LZFSE})
endif ()

add_library(mango-core ${MANGO_CORE_SOURCES})
add_library(mango::core ALIAS mango-core)

add_library(mango-image ${MANGO_IMAGE_SOURCES})
add_library(mango::image ALIAS mango-image)

set(MANGO_LIBRARY_TARGETS mango-core mango-image)

function(mango_set_library_properties target)
    set_target_properties(${target} PROPERTIES
        VERSION ${PROJECT_VERSION}
        SOVERSION ${MANGO_SOVERSION}
    )
endfunction()

function(mango_apply_shared_config target)
    if (BUILD_SHARED_LIBS)
        target_compile_definitions(${target} PUBLIC "MANGO_SHARED")
        target_compile_definitions(${target} PRIVATE "MANGO_API_EXPORT")
    endif ()
    if (WIN32)
        target_compile_definitions(${target} PUBLIC UNICODE)
    endif ()
    target_include_directories(${target}
        PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include/>
        INTERFACE $<INSTALL_INTERFACE:include/>
    )
endfunction()

mango_set_library_properties(mango-core)
mango_apply_shared_config(mango-core)
target_include_directories(mango-core PRIVATE "${EXTERNAL_SOURCE_DIR}/inflatelib")

mango_set_library_properties(mango-image)
mango_apply_shared_config(mango-image)
target_link_libraries(mango-image PUBLIC mango-core)

# Vendored basisu transcoder (see source/external/basisu/README.md).
# KTX2 container + Zstd supercompression are handled in image_ktx2.cpp (mango::zstd).
if (IMAGE_FORMAT_KTX2)
    target_compile_definitions(mango-image PRIVATE
        # Basis Universal 3 requires its KTX2 code even for low-level transcoding.
        BASISD_SUPPORT_KTX2=1
        BASISD_SUPPORT_IMAGE_INPUT=0
        BASISD_SUPPORT_HDR_IMAGE_INPUT=0
        BASISD_SUPPORT_KTX2_ZSTD=0
    )
    # Upstream BasisU triggers compiler-specific diagnostics; keep these TUs clean.
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        set(_basisu_transcoder_copts "-fno-strict-aliasing" "-ffp-contract=off")
        set(_basisu_ktx2_copts "")
        if (CMAKE_CXX_COMPILER_ID MATCHES "Clang|AppleClang")
            list(APPEND _basisu_transcoder_copts "-Wno-deprecated-anon-enum-enum-conversion")
            list(APPEND _basisu_ktx2_copts "-Wno-deprecated-anon-enum-enum-conversion")
        elseif (CMAKE_CXX_COMPILER_ID MATCHES "GNU")
            list(APPEND _basisu_transcoder_copts
                "-Wno-deprecated-enum-enum-conversion"
                "-Wno-stringop-overflow")
            list(APPEND _basisu_ktx2_copts "-Wno-deprecated-enum-enum-conversion")
        endif ()
        set_source_files_properties(
            "${EXTERNAL_SOURCE_DIR}/basisu/transcoder/basisu_transcoder.cpp"
            PROPERTIES COMPILE_OPTIONS "${_basisu_transcoder_copts}"
        )
        if (_basisu_ktx2_copts)
            set_source_files_properties(
                "${MANGO_SOURCE_DIR}/image/image_ktx2.cpp"
                PROPERTIES COMPILE_OPTIONS "${_basisu_ktx2_copts}"
            )
        endif ()
    endif ()
endif ()

if (CMAKE_THREAD_LIBS_INIT)
    target_link_libraries(mango-core PUBLIC "${CMAKE_THREAD_LIBS_INIT}")
endif ()

if (WIN32)
    # GetProcessMemoryInfo (ProcessMemory::peak_bytes / resident / virtual)
    # GPU Engine performance counters (gpuUtilization)
    target_link_libraries(mango-core PUBLIC Psapi Pdh)
endif ()

if (APPLE)
    # gpuUtilization() reads IOAccelerator PerformanceStatistics
    target_link_libraries(mango-core PUBLIC "-framework IOKit" "-framework CoreFoundation")
endif ()

# ------------------------------------------------------------------------------
# mango-window
# ------------------------------------------------------------------------------

if (BUILD_WINDOW AND NOT EMSCRIPTEN)

    set(MANGO_WINDOW_SOURCES
        ${WINDOW_HEADERS}
        ${WINDOW_SOURCES}
        ${MANGO_SOURCE_DIR}/window/window_backend.cpp
        ${MANGO_SOURCE_DIR}/window/window_registry.cpp
        ${MANGO_SOURCE_DIR}/window/window_peers.cpp
        ${MANGO_SOURCE_DIR}/window/event_loop.cpp
    )

    add_library(mango-window ${MANGO_WINDOW_SOURCES})
    add_library(mango::window ALIAS mango-window)
    list(APPEND MANGO_LIBRARY_TARGETS mango-window)

    mango_set_library_properties(mango-window)
    mango_apply_shared_config(mango-window)
    target_link_libraries(mango-window PUBLIC mango-core)

    if (WIN32 OR CYGWIN)
        target_link_libraries(mango-window PUBLIC user32 gdi32 shell32 ole32)
    elseif (APPLE)
        target_link_libraries(mango-window PUBLIC "-framework CoreGraphics" "-framework Cocoa" "-framework CoreVideo" "-framework QuartzCore")
    else ()
        if (MANGO_HAS_XLIB_WINDOW)
            target_compile_definitions(mango-window PRIVATE MANGO_HAS_XLIB_WINDOW)
            target_link_libraries(mango-window PUBLIC X11 Xext Xrandr)
            if (X11_Xi_FOUND)
                target_compile_definitions(mango-window PRIVATE MANGO_HAS_XI2)
                target_link_libraries(mango-window PRIVATE Xi)
            endif()
        endif ()
        if (MANGO_HAS_XCB_WINDOW)
            target_compile_definitions(mango-window PRIVATE MANGO_HAS_XCB_WINDOW)
            pkg_check_modules(XCB_INPUT QUIET xcb-xinput)
            if (XCB_INPUT_FOUND)
                target_compile_definitions(mango-window PRIVATE MANGO_HAS_XCB_INPUT)
                target_link_libraries(mango-window PRIVATE xcb-xinput)
            endif()
            target_link_libraries(mango-window PUBLIC X11-xcb xcb xcb-sync xcb-xkb xcb-keysyms xcb-icccm xcb-randr xcb-glx xkbcommon)
        endif ()
        if (MANGO_HAS_WAYLAND_WINDOW)
            target_compile_definitions(mango-window PRIVATE MANGO_HAS_WAYLAND_WINDOW)
            target_include_directories(mango-window PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
            target_link_libraries(mango-window PUBLIC wayland-client wayland-cursor xkbcommon)
            if (MANGO_HAS_LIBDECOR)
                target_compile_definitions(mango-window PRIVATE MANGO_HAS_LIBDECOR)
                target_link_libraries(mango-window PUBLIC
                    $<BUILD_INTERFACE:PkgConfig::LIBDECOR>
                    $<INSTALL_INTERFACE:decor-0>
                )
            endif ()
        endif ()
    endif ()

endif ()

# ------------------------------------------------------------------------------
# mango-opengl
# ------------------------------------------------------------------------------

if (BUILD_OPENGL)

    add_library(mango-opengl ${OPENGL_HEADERS} ${OPENGL_SOURCES})
    add_library(mango::opengl ALIAS mango-opengl)
    list(APPEND MANGO_LIBRARY_TARGETS mango-opengl)

    mango_set_library_properties(mango-opengl)
    mango_apply_shared_config(mango-opengl)

    if (BUILD_WINDOW)
        target_link_libraries(mango-opengl PUBLIC mango-window mango-image)
    else ()
        target_link_libraries(mango-opengl PUBLIC mango-core mango-image)
    endif ()

    if (APPLE)
        target_link_libraries(mango-opengl PUBLIC "-framework OpenGL")
    elseif (WIN32)
        target_link_libraries(mango-opengl PUBLIC ${OPENGL_gl_LIBRARY})
    elseif (NOT EMSCRIPTEN)
        target_link_libraries(mango-opengl PUBLIC GL)
        if (MANGO_HAS_XLIB_WINDOW OR MANGO_HAS_XCB_WINDOW)
            target_link_libraries(mango-opengl PUBLIC ${OPENGL_glx_LIBRARY})
        endif ()
        if (MANGO_HAS_WAYLAND_WINDOW)
            target_link_libraries(mango-opengl PUBLIC wayland-egl)
        endif ()
        if (ENABLE_EGL OR MANGO_HAS_WAYLAND_WINDOW)
            target_compile_definitions(mango-opengl PRIVATE MANGO_OPENGL_CONTEXT_EGL)
            target_link_libraries(mango-opengl PUBLIC EGL)
        endif ()
        if (MANGO_HAS_XLIB_WINDOW)
            target_compile_definitions(mango-opengl PRIVATE MANGO_HAS_XLIB_WINDOW)
        endif ()
        if (MANGO_HAS_XCB_WINDOW)
            target_compile_definitions(mango-opengl PRIVATE MANGO_HAS_XCB_WINDOW)
        endif ()
        if (MANGO_HAS_WAYLAND_WINDOW)
            target_compile_definitions(mango-opengl PRIVATE MANGO_HAS_WAYLAND_WINDOW)
            if (MANGO_HAS_LIBDECOR)
                target_compile_definitions(mango-opengl PRIVATE MANGO_HAS_LIBDECOR)
            endif ()
        endif ()
    endif ()

endif ()

# ------------------------------------------------------------------------------
# mango-vulkan: GPU codecs + FontRenderer always; window/swapchain when BUILD_WINDOW
# ------------------------------------------------------------------------------

if (BUILD_VULKAN)

    add_library(mango-vulkan ${VULKAN_HEADERS} ${VULKAN_SOURCES})
    add_library(mango::vulkan ALIAS mango-vulkan)
    list(APPEND MANGO_LIBRARY_TARGETS mango-vulkan)

    mango_set_library_properties(mango-vulkan)
    mango_apply_shared_config(mango-vulkan)

    if (MANGO_VMA_IMPLEMENTATION)
        target_include_directories(mango-vulkan PRIVATE
            "${EXTERNAL_SOURCE_DIR}/vma"
        )
    else ()
        # The application's VMA: its vk_mem_alloc.h, its VMA_IMPLEMENTATION.
        if (BUILD_SHARED_LIBS)
            message(FATAL_ERROR "MANGO_VMA_IMPLEMENTATION OFF needs BUILD_SHARED_LIBS OFF: a shared mango-vulkan would leave the vma* functions undefined")
        endif ()
        if (NOT TARGET GPUOpen::VulkanMemoryAllocator)
            find_package(VulkanMemoryAllocator CONFIG REQUIRED)
        endif ()
        target_link_libraries(mango-vulkan PRIVATE $<BUILD_INTERFACE:GPUOpen::VulkanMemoryAllocator>)
        target_compile_definitions(mango-vulkan PRIVATE MANGO_VMA_EXTERNAL)
    endif ()

    # stb_truetype fallback for FontRenderer when FreeType is unavailable.
    target_include_directories(mango-vulkan PRIVATE
        "${EXTERNAL_SOURCE_DIR}/stb"
    )

    target_link_libraries(mango-vulkan PUBLIC mango-core mango-image)

    # Public: codec headers include the same Vulkan header as the sources.
    if (NOT MANGO_VULKAN_HEADER STREQUAL "<vulkan/vulkan.h>")
        target_compile_definitions(mango-vulkan PUBLIC "MANGO_VULKAN_HEADER=${MANGO_VULKAN_HEADER}")
    endif ()

    if (NOT TARGET glslang::glslang)
        find_package(glslang CONFIG REQUIRED)
    endif ()
    target_link_libraries(mango-vulkan PRIVATE
        glslang::glslang
        glslang::SPIRV
    )
    if (TARGET glslang::glslang-default-resource-limits)
        target_link_libraries(mango-vulkan PRIVATE glslang::glslang-default-resource-limits)
    elseif (TARGET glslang-default-resource-limits)
        target_link_libraries(mango-vulkan PRIVATE glslang-default-resource-limits)
    elseif (TARGET glslang::ResourceLimits)
        target_link_libraries(mango-vulkan PRIVATE glslang::ResourceLimits)
    endif ()

    # Prefer the imported target so include/link usage requirements stay portable.
    # Never put absolute vcpkg-manifest paths (under the build tree) into the
    # install interface — CMake rejects that for exported targets.
    if (TARGET ${MANGO_VULKAN_TARGET})
        target_link_libraries(mango-vulkan PUBLIC ${MANGO_VULKAN_TARGET})
    elseif (Vulkan_LIBRARIES OR Vulkan_INCLUDE_DIRS)
        foreach (_vk_inc IN LISTS Vulkan_INCLUDE_DIRS)
            target_include_directories(mango-vulkan PUBLIC "$<BUILD_INTERFACE:${_vk_inc}>")
        endforeach ()
        target_link_libraries(mango-vulkan PUBLIC ${Vulkan_LIBRARIES})
    else ()
        target_link_libraries(mango-vulkan PUBLIC vulkan)
    endif ()

    if (MANGO_HAS_FREETYPE)
        target_compile_definitions(mango-vulkan PRIVATE MANGO_HAS_FREETYPE=1)
    endif ()
    if (MANGO_HAS_HARFBUZZ)
        target_compile_definitions(mango-vulkan PRIVATE MANGO_HAS_HARFBUZZ=1)
    endif ()

    if (BUILD_WINDOW)
        target_compile_definitions(mango-vulkan PUBLIC MANGO_BUILD_WINDOW=1)

        if (APPLE)
            target_sources(mango-vulkan PRIVATE
                "${MANGO_SOURCE_DIR}/vulkan/cocoa/cocoa_vulkan_window.mm"
            )
            target_compile_definitions(mango-vulkan PRIVATE VK_USE_PLATFORM_METAL_EXT)
        elseif (NOT EMSCRIPTEN AND NOT WIN32)
            if (MANGO_HAS_XLIB_WINDOW)
                target_compile_definitions(mango-vulkan PRIVATE MANGO_HAS_XLIB_WINDOW)
            endif ()
            if (MANGO_HAS_XCB_WINDOW)
                target_compile_definitions(mango-vulkan PRIVATE MANGO_HAS_XCB_WINDOW)
            endif ()
            if (MANGO_HAS_WAYLAND_WINDOW)
                target_compile_definitions(mango-vulkan PRIVATE MANGO_HAS_WAYLAND_WINDOW)
                if (MANGO_HAS_LIBDECOR)
                    target_compile_definitions(mango-vulkan PRIVATE MANGO_HAS_LIBDECOR)
                endif ()
            endif ()
        endif ()

        if (TARGET mango-window)
            target_link_libraries(mango-vulkan PUBLIC mango-window)
        endif ()
    endif ()

    if (UNIX AND NOT APPLE)
        target_link_options(mango-vulkan PRIVATE "LINKER:--exclude-libs,ALL")
        target_link_options(mango-vulkan PRIVATE "$<$<CONFIG:Release>:LINKER:-s>")
    endif ()

endif ()

# ------------------------------------------------------------------------------
# mango-import3d
#
# fastgltf 1.0.2, simdjson 5.3.0, and simdutf 9.3.3 are vendored. simdjson and
# simdutf are the upstream release amalgamations (one header and one source).
#
# Why these are not packages:
# fastgltf 1.0.2 needs simdjson >= 5.0 (it writes JSON through simdjson::builder,
# added in 4.0, and maps files with padded_memory_map, added in 4.4) and
# simdutf >= 9.0. Ubuntu 24.04, which Linux CI installs from, ships simdjson
# 3.6.4. Against that, the parser compiles and the exporter and file mapping
# do not: the types are absent, so this is not a slower version of the same
# code. Ubuntu 26.04 is 4.2.4 and still has no padded_memory_map. The vcpkg
# baseline pinned in vcpkg.json is 4.6.6, short of 5.0. Arch and Homebrew are
# new enough. apt is not, so a required package does not exist for every
# platform we build.
#
# FetchContent was the other option and was rejected. Configure would need
# GitHub whenever the cache is cold. That is the same class of failure as a
# submodule nobody initialized, which this tree already refuses. The
# amalgamations have no CMake of their own to keep configured.
# ------------------------------------------------------------------------------

if (BUILD_IMPORT3D)

    # Object libraries, not members of MANGO_LIBRARY_TARGETS: they are absorbed
    # into mango-import3d, and mango_apply_isa_to_target must not see them.
    add_library(mango-simdjson OBJECT ${EXTERNAL_SIMDJSON})
    target_include_directories(mango-simdjson PUBLIC "${EXTERNAL_SOURCE_DIR}/simdjson")
    set_target_properties(mango-simdjson PROPERTIES POSITION_INDEPENDENT_CODE ON)

    add_library(mango-simdutf OBJECT ${EXTERNAL_SIMDUTF})
    target_include_directories(mango-simdutf PUBLIC "${EXTERNAL_SOURCE_DIR}/simdutf")
    set_target_properties(mango-simdutf PROPERTIES POSITION_INDEPENDENT_CODE ON)

    add_library(mango-import3d
        ${IMPORT3D_HEADERS}
        ${IMPORT3D_SOURCES}
        ${EXTERNAL_IMPORT3D}
    )
    add_library(mango::import3d ALIAS mango-import3d)
    list(APPEND MANGO_LIBRARY_TARGETS mango-import3d)

    mango_set_library_properties(mango-import3d)
    mango_apply_shared_config(mango-import3d)
    target_link_libraries(mango-import3d PUBLIC mango-core mango-image)
    target_link_libraries(mango-import3d PRIVATE mango-simdjson mango-simdutf)
    target_include_directories(mango-import3d PRIVATE "${EXTERNAL_SOURCE_DIR}/fastgltf/include")

endif ()

# ------------------------------------------------------------------------------
# convenience aggregate
# ------------------------------------------------------------------------------

set(MANGO_EXPORT_ALSA OFF)
if (BUILD_AUDIO)
    add_library(mango-audio
        ${MANGO_INCLUDE_DIR}/audio/audio.hpp
        ${MANGO_SOURCE_DIR}/audio/mixer.cpp
        ${MANGO_SOURCE_DIR}/audio/decoder.cpp
        ${MANGO_SOURCE_DIR}/audio/output.cpp)
    add_library(mango::audio ALIAS mango-audio)
    list(APPEND MANGO_LIBRARY_TARGETS mango-audio)
    mango_set_library_properties(mango-audio)
    mango_apply_shared_config(mango-audio)
    target_compile_features(mango-audio PUBLIC cxx_std_20)
    target_compile_definitions(mango-audio PUBLIC MANGO_BUILD_AUDIO=1)
    target_link_libraries(mango-audio PUBLIC mango-core)
    if (APPLE)
        target_link_libraries(mango-audio PRIVATE "-framework AudioToolbox")
    elseif (WIN32)
        target_link_libraries(mango-audio PRIVATE winmm)
    elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        find_package(ALSA QUIET)
        if (ALSA_FOUND)
            target_compile_definitions(mango-audio PRIVATE MANGO_AUDIO_ALSA)
            target_link_libraries(mango-audio PRIVATE ALSA::ALSA)
            if (NOT BUILD_SHARED_LIBS)
                set(MANGO_EXPORT_ALSA ON)
            endif ()
        else ()
            message(STATUS "ALSA unavailable, mango-audio supports offline mixing only")
        endif ()
    endif ()
endif ()

if (BUILD_WEBGPU)
    foreach(codec decode_bc decode_bptc decode_etc decode_astc
                  encode_etc2 encode_etc2_a1 encode_etc2_rgba encode_eac encode_eac_rg encode_astc_niepp)
        set(path "${MANGO_SOURCE_DIR}/webgpu/codecs/${codec}.wgsl")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
        file(READ "${path}" CODEC_SOURCE)
        configure_file("${MANGO_SOURCE_DIR}/webgpu/codecs/shader.hpp.in" "webgpu/${codec}.hpp" @ONLY)
    endforeach()
    set(bc_wgsl "${MANGO_SOURCE_DIR}/webgpu/bc_encode.wgsl")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${bc_wgsl}")
    file(READ "${bc_wgsl}" BC_SHADER)
    configure_file("${MANGO_SOURCE_DIR}/webgpu/bc_shader.hpp.in" webgpu/bc_shader.hpp @ONLY)
    set(jpeg_wgsl "${MANGO_SOURCE_DIR}/webgpu/jpeg_compute.wgsl")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${jpeg_wgsl}")
    file(READ "${jpeg_wgsl}" JPEG_SHADER)
    configure_file("${MANGO_SOURCE_DIR}/webgpu/jpeg_shader.hpp.in" webgpu/jpeg_shader.hpp @ONLY)
    set(font_wgsl "${MANGO_SOURCE_DIR}/webgpu/font.wgsl")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${font_wgsl}")
    file(READ "${font_wgsl}" FONT_SHADER)
    configure_file("${MANGO_SOURCE_DIR}/webgpu/font_shader.hpp.in" webgpu/font_shader.hpp @ONLY)
    add_library(mango-webgpu
        ${MANGO_INCLUDE_DIR}/webgpu/render_target.hpp
        ${MANGO_SOURCE_DIR}/webgpu/render_target.cpp
        ${MANGO_INCLUDE_DIR}/webgpu/framebuffer.hpp
        ${MANGO_SOURCE_DIR}/webgpu/framebuffer.cpp
        ${MANGO_INCLUDE_DIR}/webgpu/font.hpp
        ${MANGO_SOURCE_DIR}/webgpu/font.cpp
        ${MANGO_SOURCE_DIR}/font/renderer.cpp
        ${MANGO_SOURCE_DIR}/font/glyph.cpp
        ${MANGO_SOURCE_DIR}/font/layout.cpp
        ${MANGO_SOURCE_DIR}/font/shape.cpp
        ${MANGO_INCLUDE_DIR}/webgpu/texture_compressor.hpp
        ${MANGO_SOURCE_DIR}/webgpu/texture_compressor.cpp
        ${MANGO_SOURCE_DIR}/webgpu/icc.cpp
        ${MANGO_SOURCE_DIR}/webgpu/jpeg_compute.cpp
        ${MANGO_SOURCE_DIR}/webgpu/jpeg_compute.hpp
        ${MANGO_INCLUDE_DIR}/webgpu/webgpu.hpp
        ${MANGO_INCLUDE_DIR}/webgpu/texture_decoder.hpp
        ${MANGO_SOURCE_DIR}/webgpu/mipmap.cpp
        ${MANGO_SOURCE_DIR}/webgpu/texture_decoder.cpp
        ${MANGO_SOURCE_DIR}/webgpu/webgpu.cpp
    )
    target_include_directories(mango-webgpu PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/webgpu")
    add_library(mango::webgpu ALIAS mango-webgpu)
    mango_set_library_properties(mango-webgpu)
    mango_apply_shared_config(mango-webgpu)
    target_link_libraries(mango-webgpu PUBLIC mango-image)
    target_compile_features(mango-webgpu PUBLIC cxx_std_20)
    target_compile_definitions(mango-webgpu PUBLIC MANGO_BUILD_WEBGPU=1)
    if (LIBRARY_FREETYPE)
        target_sources(mango-webgpu PRIVATE ${MANGO_SOURCE_DIR}/font/face_freetype.cpp)
        target_compile_definitions(mango-webgpu PRIVATE MANGO_HAS_FREETYPE)
        set(font_ports --use-port=freetype)
        if (LIBRARY_HARFBUZZ)
            target_compile_definitions(mango-webgpu PRIVATE MANGO_HAS_HARFBUZZ)
            list(APPEND font_ports --use-port=harfbuzz)
        endif ()
        set_source_files_properties(
            ${MANGO_SOURCE_DIR}/font/face_freetype.cpp
            ${MANGO_SOURCE_DIR}/font/glyph.cpp
            ${MANGO_SOURCE_DIR}/font/shape.cpp
            PROPERTIES COMPILE_OPTIONS "${font_ports}")
        target_link_options(mango-webgpu INTERFACE ${font_ports})
    else ()
        target_sources(mango-webgpu PRIVATE ${MANGO_SOURCE_DIR}/font/face_stb.cpp)
        target_include_directories(mango-webgpu PRIVATE "${EXTERNAL_SOURCE_DIR}/stb")
    endif ()
    target_compile_options(mango-webgpu PUBLIC --use-port=emdawnwebgpu)
    target_link_options(mango-webgpu PUBLIC --use-port=emdawnwebgpu
        "-sENVIRONMENT=web,worker" "-sALLOW_MEMORY_GROWTH=1")
    list(APPEND MANGO_LIBRARY_TARGETS mango-webgpu)
endif ()

add_library(mango INTERFACE)
add_library(mango::mango ALIAS mango)
target_link_libraries(mango INTERFACE mango-core mango-image)
if (TARGET mango-audio)
    target_link_libraries(mango INTERFACE mango-audio)
endif ()
if (TARGET mango-window)
    target_link_libraries(mango INTERFACE mango-window)
endif ()
if (TARGET mango-opengl)
    target_link_libraries(mango INTERFACE mango-opengl)
endif ()
if (TARGET mango-vulkan)
    target_link_libraries(mango INTERFACE mango-vulkan)
endif ()
if (TARGET mango-webgpu)
    target_link_libraries(mango INTERFACE mango-webgpu)
endif ()
if (TARGET mango-import3d)
    target_link_libraries(mango INTERFACE mango-import3d)
endif ()

if (UNIX AND NOT APPLE)
    target_link_options(mango-core PRIVATE "LINKER:--exclude-libs,ALL")
    target_link_options(mango-core PRIVATE "$<$<CONFIG:Release>:LINKER:-s>")
    target_link_options(mango-image PRIVATE "LINKER:--exclude-libs,ALL")
    target_link_options(mango-image PRIVATE "$<$<CONFIG:Release>:LINKER:-s>")
endif ()

# CMake drops the build rpath on install. Installed dylibs/so use @rpath / $ORIGIN
# names, so the installed image needs an rpath to <prefix>/lib.
function(mango_set_install_rpath target)
    if (NOT BUILD_SHARED_LIBS OR EMSCRIPTEN OR WIN32)
        return()
    endif ()

    set(_libdir "${CMAKE_INSTALL_LIBDIR}")
    if (NOT _libdir)
        set(_libdir lib)
    endif ()

    get_target_property(_type ${target} TYPE)
    if (APPLE)
        if (_type STREQUAL "SHARED_LIBRARY")
            set(_rpath "@loader_path")
        else ()
            set(_rpath "@loader_path/../${_libdir}")
        endif ()
    elseif (UNIX)
        if (_type STREQUAL "SHARED_LIBRARY")
            set(_rpath "$ORIGIN")
        else ()
            set(_rpath "$ORIGIN/../${_libdir}")
        endif ()
    else ()
        return()
    endif ()

    set_target_properties(${target} PROPERTIES
        INSTALL_RPATH "${_rpath}"
        INSTALL_RPATH_USE_LINK_PATH TRUE
    )
endfunction()

