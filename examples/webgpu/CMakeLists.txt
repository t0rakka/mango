set(block_keys "")
if (IMAGE_FORMAT_KTX2)
    set(block_keys "6  ETC1S   ·   7  UASTC   ·   8  HDR   ·   ")
endif ()
set(webgpu_examples wgpubasic wgpuwobble wgpuimage)
foreach (example IN LISTS webgpu_examples)
    add_executable(${example} ${example}.cpp)
    target_link_libraries(${example} PRIVATE mango::webgpu)
    set(output "${CMAKE_BINARY_DIR}/site/${example}")
    set_target_properties(${example} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${output}")
    configure_file(index.html.in "${output}/index.html" @ONLY)
endforeach ()

# Run CPU tests off the browser UI thread. Each launch gets a fresh filesystem.
function(browser_test name title description arguments)
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE mango::core)
    target_link_options(${name} PRIVATE "-sENVIRONMENT=worker" "-sEXIT_RUNTIME=1"
        "-sALLOW_MEMORY_GROWTH=1" "-sSTACK_SIZE=2097152")
    set(output "${CMAKE_BINARY_DIR}/site/${name}")
    set_target_properties(${name} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${output}")
    configure_file(test.html.in "${output}/index.html" @ONLY)
    configure_file(test-worker.js.in "${output}/test-worker.js" @ONLY)
endfunction()

set(server "${CMAKE_CURRENT_SOURCE_DIR}/server.py")
if (MANGO_WEBGPU_THREADS)
    set(jpeg_options "")
    list(APPEND server --threads)
else ()
    set(jpeg_options "'--nomt', ")
endif ()

set(benchmark_dir "${CMAKE_CURRENT_SOURCE_DIR}/../image/jpeg_benchmark")
set(sample "${CMAKE_CURRENT_SOURCE_DIR}/../image/blitter/conquer.jpg")
set(png_sample "${CMAKE_CURRENT_SOURCE_DIR}/../opengl/data/ball.png")
target_link_options(wgpuimage PRIVATE "SHELL:--embed-file \"${sample}@/conquer.jpg\""
    "SHELL:--embed-file \"${png_sample}@/ball.png\"")
set_property(TARGET wgpuimage PROPERTY LINK_DEPENDS "${sample};${png_sample}")
if (IMAGE_FORMAT_KTX2)
    target_compile_definitions(wgpuimage PRIVATE IMAGE_FORMAT_KTX2)
    foreach(asset IN ITEMS etc1s_red5 uastc_piwelflower uastc_hdr_entrance)
        set(ktx "${CMAKE_CURRENT_SOURCE_DIR}/../vulkan/data/ktx2/${asset}.ktx2")
        target_link_options(wgpuimage PRIVATE "SHELL:--embed-file \"${ktx}@/${asset}.ktx2\"")
        set_property(TARGET wgpuimage APPEND PROPERTY LINK_DEPENDS "${ktx}")
    endforeach ()
endif ()
foreach(fixture IN ITEMS gray_huff_seq_rst0 color_huff_seq_rst0 color_huff_prog_rst0 color_huff_seq_rst1)
    set(jpeg "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/data/jpeg/${fixture}.jpg")
    target_link_options(wgpuimage PRIVATE "SHELL:--embed-file \"${jpeg}@/${fixture}.jpg\"")
    set_property(TARGET wgpuimage APPEND PROPERTY LINK_DEPENDS "${jpeg}")
endforeach ()
browser_test(jpeg_benchmark "JPEG benchmark"
    "2560 × 1600 JPEG. Mango runs ten times. Each comparison codec runs once with its own settings."
    "${jpeg_options}'--count', '10', 'conquer.jpg'"
    "${benchmark_dir}/jpeg_benchmark.cpp" "${benchmark_dir}/toojpeg/toojpeg.cpp")
target_link_libraries(jpeg_benchmark PRIVATE mango::image)
target_compile_options(jpeg_benchmark PRIVATE --use-port=libjpeg)
target_link_options(jpeg_benchmark PRIVATE --use-port=libjpeg --embed-file "${sample}@/conquer.jpg")
set_property(TARGET jpeg_benchmark PROPERTY LINK_DEPENDS "${sample}")

set(tests "${CMAKE_CURRENT_SOURCE_DIR}/../../tests")
browser_test(aes "AES" "Known answers and throughput for AES-128, AES-192 and AES-256." "" "${tests}/aes.cpp")
browser_test(hash "Hash" "Digest checks and throughput on a 256 MiB buffer." "" "${tests}/hash.cpp")
browser_test(checksum "Checksum" "CRC32, CRC32C and Adler-32 on a 256 MiB buffer." "" "${tests}/checksum.cpp")
set(browser_tests jpeg_benchmark aes hash checksum)
if (LIBRARY_ZSTD)
    browser_test(hbs_fetch "HBS download" "Fetch an archive over HTTP, mount it and check both files."
        "" hbs_fetch.cpp)
    configure_file("${tests}/data/ziptest/test.hbs" "${CMAKE_BINARY_DIR}/site/hbs_fetch/test.hbs" COPYONLY)
    browser_test(filesystem_hbs "HBS archives" "Write, verify and extract a Zstd archive with Unicode filenames."
        "'unicode roundtrip'" "${tests}/filesystem_hbs.cpp")
    browser_test(core_compress "Compression"
        "Stored data, Zstd, LZAV, zlib decoding, streaming and PackBits."
        "'roundtrip', 'zlib decode', 'zstd stream', 'packbits', 'native level', 'get compressor', 'corrupt input'"
        "${tests}/core_compress.cpp")
    target_compile_definitions(core_compress PRIVATE MANGO_ENABLE_ZSTD)
    list(APPEND browser_tests hbs_fetch filesystem_hbs core_compress)
endif ()

add_custom_target(browser_examples DEPENDS ${webgpu_examples} ${browser_tests})
find_program(WEBGPU_PYTHON NAMES python3 python NO_CMAKE_FIND_ROOT_PATH REQUIRED)
add_custom_target(server
    COMMAND "${WEBGPU_PYTHON}" ${server}
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/site"
    DEPENDS browser_examples
    COMMENT "Serving WebGPU examples at http://127.0.0.1:8000/ (Ctrl+C to stop)"
    USES_TERMINAL
    VERBATIM
)
