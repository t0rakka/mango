# OpenJPH 0.33.0 core only. Keep the vendor namespace private even when an
# application links a static Mango and a separate OpenJPH via OpenEXR.
file(GLOB sources CONFIGURE_DEPENDS core/*/*.cpp core/others/*.c)
list(FILTER sources EXCLUDE REGEX "_(sse|sse2|ssse3|avx|avx2|avx512|wasm|vsx)\\.cpp$")
add_library(mango-openjph OBJECT ${sources})
set_target_properties(mango-openjph PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
target_compile_features(mango-openjph PRIVATE cxx_std_17)
target_compile_definitions(mango-openjph PRIVATE _FILE_OFFSET_BITS=64)
if (UNIX)
    target_compile_definitions(mango-openjph PRIVATE OJPH_POSIX_MEMALIGN_EXISTS)
endif ()

set(arch "${CMAKE_SYSTEM_PROCESSOR}")
if (CMAKE_OSX_ARCHITECTURES)
    set(arch "${CMAKE_OSX_ARCHITECTURES}")
elseif (CMAKE_VS_PLATFORM_NAME)
    set(arch "${CMAKE_VS_PLATFORM_NAME}")
endif ()
string(TOLOWER "${arch}" arch)
if (arch MATCHES "^(x86_64|amd64|x64|i.86|x86|win32)$")
    foreach (isa sse sse2 ssse3 avx avx2 avx512)
        file(GLOB units CONFIGURE_DEPENDS core/*/*_${isa}.cpp)
        target_sources(mango-openjph PRIVATE ${units})
        if (MSVC AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
            if (isa MATCHES "^avx")
                string(TOUPPER "${isa}" flag)
                set_source_files_properties(${units} PROPERTIES COMPILE_OPTIONS "/arch:${flag}")
            endif ()
        elseif (isa STREQUAL "avx512")
            set_source_files_properties(${units} PROPERTIES COMPILE_OPTIONS "-mavx512f;-mavx512cd")
        else ()
            set_source_files_properties(${units} PROPERTIES COMPILE_OPTIONS "-m${isa}")
        endif ()
    endforeach ()
elseif (NOT arch MATCHES "^(arm64|aarch64)$")
    target_compile_definitions(mango-openjph PRIVATE OJPH_DISABLE_SIMD)
endif ()

target_include_directories(mango-openjph PRIVATE core/openjph core/shared)
target_compile_definitions(mango-openjph PRIVATE ojph=mango_ojph
    ojph_aligned_malloc=mango_ojph_aligned_malloc ojph_aligned_free=mango_ojph_aligned_free)
