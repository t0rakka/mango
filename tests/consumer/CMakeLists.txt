cmake_minimum_required(VERSION 3.19)
project(mango_consumer LANGUAGES C CXX)

# A parent project that pulls mango in with add_subdirectory. Configure with
#   -DCPM_SOURCE_CACHE=<cache dir> -DCMAKE_PREFIX_PATH=<Vulkan SDK>
# The build tree holds mango's libraries and no example, tool or test.

set(MANGO_ROOT_DIR "${CMAKE_CURRENT_LIST_DIR}/../.." CACHE PATH "mango source tree")
get_filename_component(MANGO_ROOT_DIR "${MANGO_ROOT_DIR}" ABSOLUTE)

# CPM
set(CPM_DOWNLOAD_VERSION 0.40.5)
set(CPM_HASH_SUM "c46b876ae3b9f994b4f05a4c15553e0485636862064f1fcc9d8b4f832086bc5d")
if (CPM_SOURCE_CACHE)
    set(CPM_DOWNLOAD_LOCATION "${CPM_SOURCE_CACHE}/cpm/CPM_${CPM_DOWNLOAD_VERSION}.cmake")
elseif (DEFINED ENV{CPM_SOURCE_CACHE})
    set(CPM_DOWNLOAD_LOCATION "$ENV{CPM_SOURCE_CACHE}/cpm/CPM_${CPM_DOWNLOAD_VERSION}.cmake")
else ()
    set(CPM_DOWNLOAD_LOCATION "${CMAKE_BINARY_DIR}/cmake/CPM_${CPM_DOWNLOAD_VERSION}.cmake")
endif ()
get_filename_component(CPM_DOWNLOAD_LOCATION "${CPM_DOWNLOAD_LOCATION}" ABSOLUTE)
file(DOWNLOAD
    https://github.com/cpm-cmake/CPM.cmake/releases/download/v${CPM_DOWNLOAD_VERSION}/CPM.cmake
    ${CPM_DOWNLOAD_LOCATION} EXPECTED_HASH SHA256=${CPM_HASH_SUM}
)
include(${CPM_DOWNLOAD_LOCATION})

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# glslang provides the glslang::glslang targets; mango uses them instead of find_package
CPMAddPackage(
    NAME              glslang
    GIT_TAG           15.1.0
    GITHUB_REPOSITORY KhronosGroup/glslang
    OPTIONS
                  "GLSLANG_TESTS OFF"
         "GLSLANG_ENABLE_INSTALL OFF"
                   "ENABLE_SPIRV ON"
             "ENABLE_SPVREMAPPER OFF"
        "ENABLE_GLSLANG_BINARIES OFF"
              "ENABLE_GLSLANG_JS OFF"
                    "ENABLE_HLSL OFF"
                     "ENABLE_RTTI ON"
              "ENABLE_EXCEPTIONS ON"
                     "ENABLE_OPT OFF"
)

# The application loads Vulkan with volk: no Vulkan prototypes anywhere, and no
# link to the Vulkan loader. mango includes volk.h and takes the volk include
# directory (and through it the Vulkan headers) from the volk target.
CPMAddPackage(
    NAME              volk
    GIT_TAG           1.4.350
    GITHUB_REPOSITORY zeux/volk
)
add_compile_definitions(VK_NO_PROTOTYPES)

# mango with its defaults as a subproject: examples, tools, tests, install rules,
# window, OpenGL and Import3D are off. mango-vulkan is on without windowing; it
# uses the glslang targets above and includes volk.h.
set(MANGO_BUILD_VULKAN ON CACHE BOOL "" FORCE)
set(MANGO_BUILD_WINDOW OFF CACHE BOOL "" FORCE)
set(MANGO_VULKAN_HEADER "<volk.h>")
if (NOT DEFINED MANGO_VULKAN_TARGET)
    set(MANGO_VULKAN_TARGET volk)
endif ()

# The application owns VMA: it compiles VMA_IMPLEMENTATION (vma.cpp), here the
# version mango vendors, and mango's codec uses that VMA's header instead of its own.
CPMAddPackage(
    NAME              VulkanMemoryAllocator
    GIT_TAG           v3.4.0
    GITHUB_REPOSITORY GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator
)
set(MANGO_VMA_IMPLEMENTATION OFF)

# The application provides fmt; mango links this fmt::fmt target instead of
# searching for an installed fmt, so the binary carries only one fmt.
CPMAddPackage(
    NAME              fmt
    GIT_TAG           12.1.0
    VERSION           12.1.0
    GIT_SHALLOW       TRUE
    GITHUB_REPOSITORY fmtlib/fmt
)

add_subdirectory("${MANGO_ROOT_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/mango")

add_executable(mango_consumer main.cpp vma.cpp)
target_link_libraries(mango_consumer PRIVATE mango-vulkan GPUOpen::VulkanMemoryAllocator)
