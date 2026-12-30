set(ktx_links "")
set(archive_links "")
set(block_keys "")
if (IMAGE_FORMAT_KTX2)
    set(ktx_links [[
        <a class="card" href="wgpuimage/#etc1s"><h3>KTX2 · ETC1S</h3><p>Transcode Basis data to a supported block format.</p></a>
        <a class="card" href="wgpuimage/#uastc"><h3>KTX2 · UASTC</h3><p>Load a Zstd-compressed color texture.</p></a>
        <a class="card" href="wgpuimage/#hdr"><h3>KTX2 · HDR</h3><p>Compare BC6H support and half-float fallback.</p></a>]])
    set(block_keys "6  ETC1S   ·   7  UASTC   ·   8  HDR   ·   ")
endif ()
set(webgpu_examples wgpubasic wgpuwobble wgpuquads wgpuimage)
foreach (example IN LISTS webgpu_examples)
    add_executable(${example} ${example}.cpp)
    target_link_libraries(${example} PRIVATE mango::webgpu)
    set(output "${CMAKE_BINARY_DIR}/site/${example}")
    set_target_properties(${example} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${output}")
    configure_file(index.html.in "${output}/index.html" @ONLY)
endforeach ()

target_link_options(wgpuwobble PRIVATE "-sSTACK_SIZE=2097152")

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
    set(worker_label "${MANGO_WEBGPU_THREADS} pool workers")
    set(jpeg_options "")
    list(APPEND server --threads)
else ()
    set(worker_label "Single-threaded")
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
    set(archive_links [[
<section>
    <h2>Compression and archives</h2>
    <div class="grid">
        <a class="card" href="core_compress/"><h3>Compression</h3><p>Codec round trips, streaming and error handling.</p></a>
        <a class="card" href="filesystem_hbs/"><h3>HBS archives</h3><p>Write, verify and extract a Zstd archive.</p></a>
        <a class="card" href="hbs_fetch/"><h3>HBS download</h3><p>Fetch, mount and verify files over HTTP.</p></a>
    </div>
</section>]])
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

# Keep the demo JPEG separate from the Wasm module so it can be swapped
# without relinking, and all decoders receive exactly the same bytes.
set(MANGO_WEBGPU_JPEG "${sample}" CACHE FILEPATH "Default JPEG on the Compute JPEG page")
set(jpeg_site "${CMAKE_BINARY_DIR}/site/compute_jpeg")
add_executable(compute_jpeg compute_jpeg.cpp)
target_link_libraries(compute_jpeg PRIVATE mango::webgpu)
target_link_options(compute_jpeg PRIVATE "--no-entry" "-sMODULARIZE=1" "-sEXPORT_ES6=1"
    "-sEXPORTED_FUNCTIONS=_malloc,_free" "-sEXPORTED_RUNTIME_METHODS=HEAPU8")
set_target_properties(compute_jpeg PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${jpeg_site}")
list(APPEND webgpu_examples compute_jpeg)
configure_file("${MANGO_WEBGPU_JPEG}" "${jpeg_site}/default.jpg" COPYONLY)
configure_file(compute_jpeg.html "${jpeg_site}/index.html" COPYONLY)
configure_file(mango-jpeg.js "${jpeg_site}/mango-jpeg.js" COPYONLY)
configure_file(site.css "${jpeg_site}/site.css" COPYONLY)
configure_file(comparison.js "${jpeg_site}/comparison.js" COPYONLY)
configure_file(site.css "${CMAKE_BINARY_DIR}/site/site.css" COPYONLY)
configure_file(home.html.in "${CMAKE_BINARY_DIR}/site/index.html" @ONLY)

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
