set(archive_links "")
set(webgpu_examples wgpubasic wgpuwobble wgpuquads wgpufont wgpumipmap wgpuframebuffer wgpupointer)
foreach (example IN LISTS webgpu_examples)
    set(page_title "${example}")
    if (example STREQUAL "wgpupointer")
        add_executable(${example} ../pointer.cpp)
    else()
        add_executable(${example} ${example}.cpp)
    endif()
    target_link_libraries(${example} PRIVATE mango::webgpu)
    set(output "${CMAKE_BINARY_DIR}/site/${example}")
    set_target_properties(${example} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${output}")
    configure_file(index.html.in "${output}/index.html" @ONLY)
endforeach ()

configure_file(wheel.svg "${CMAKE_BINARY_DIR}/site/wgpuframebuffer/wheel.svg" COPYONLY)

target_link_options(wgpuwobble PRIVATE "-sSTACK_SIZE=2097152")

set(mipmap_sample "${CMAKE_CURRENT_SOURCE_DIR}/../vulkan/data/encounter.png")
target_link_options(wgpumipmap PRIVATE "SHELL:--embed-file \"${mipmap_sample}@/encounter.png\"")
set_property(TARGET wgpumipmap PROPERTY LINK_DEPENDS "${mipmap_sample}")

set(font_dir "${CMAKE_CURRENT_SOURCE_DIR}/../vulkan/data/fonts")
foreach(face IN ITEMS NotoSans-Regular.ttf GreatVibes-Regular.ttf)
    target_link_options(wgpufont PRIVATE "SHELL:--embed-file \"${font_dir}/${face}@/data/fonts/${face}\"")
    set_property(TARGET wgpufont APPEND PROPERTY LINK_DEPENDS "${font_dir}/${face}")
endforeach ()
configure_file("${font_dir}/OFL.txt" "${CMAKE_BINARY_DIR}/site/wgpufont/OFL.txt" COPYONLY)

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
set(tests "${CMAKE_CURRENT_SOURCE_DIR}/../../tests")

# Each topic links only its own fixtures. Generate the title, card and
# page together so the launcher always describes the installed build.
set(image_links "")
function(image_demo example mode page_title description)
    add_executable(${example} wgpuimage.cpp)
    target_link_libraries(${example} PRIVATE mango::webgpu)
    target_compile_definitions(${example} PRIVATE MANGO_IMAGE_DEMO=${mode})
    foreach(asset IN LISTS ARGN)
        get_filename_component(name "${asset}" NAME)
        target_link_options(${example} PRIVATE "SHELL:--embed-file \"${asset}@/${name}\"")
        set_property(TARGET ${example} APPEND PROPERTY LINK_DEPENDS "${asset}")
    endforeach ()
    set(output "${CMAKE_BINARY_DIR}/site/${example}")
    set_target_properties(${example} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${output}")
    configure_file(index.html.in "${output}/index.html" @ONLY)
    string(APPEND image_links
        "<a class='card' href='${example}/'><h3>${page_title}</h3><p>${description}</p></a>\n")
    set(image_links "${image_links}" PARENT_SCOPE)
    set(webgpu_examples ${webgpu_examples} ${example} PARENT_SCOPE)
endfunction()

image_demo(wgpuimage Jpeg "JPEG texture" "Switch between CPU and GPU decoding of the same photograph." "${sample}")
image_demo(wgpupng Png "PNG transparency" "Inspect alpha compositing over a checkerboard." "${png_sample}")
image_demo(wgpuupload Upload "Upload layout" "Check padded rows, flipped pixels and partial updates.")
set(fixtures "")
foreach(fixture IN ITEMS gray_huff_seq_rst0 color_huff_seq_rst0 color_huff_prog_rst0 color_huff_seq_rst1)
    list(APPEND fixtures "${tests}/data/jpeg/${fixture}.jpg")
endforeach ()
image_demo(wgpujpeg JpegCheck "JPEG verification" "Compare GPU output to scalar CPU pixels and test fallbacks."
    "${sample}" ${fixtures})
image_demo(wgpucodecs CodecCheck "GPU block codecs" "Compare BC, ETC2, EAC and ASTC encoding quality and GPU decoding against CPU pixels.")
image_demo(wgpubc BcCheck "BC encoding" "Verify format selection and sample 13 BC variants down to 1 × 1.")
if (TARGET mango-lcms)
    target_link_libraries(wgpujpeg PRIVATE mango-lcms)
    target_compile_definitions(wgpujpeg PRIVATE MANGO_CHECK_ICC)
endif()
image_demo(wgpuencode Encode "JPEG to BC7" "Decode and recompress a full mip chain on the GPU." "${sample}")
if (IMAGE_FORMAT_KTX2)
    target_compile_definitions(wgpubc PRIVATE MANGO_CHECK_KTX2)
    set(ktx "${CMAKE_CURRENT_SOURCE_DIR}/../vulkan/data/ktx2")
    image_demo(wgpuetc1s Etc1s "KTX2 · ETC1S" "Transcode Basis data to a supported block format."
        "${ktx}/etc1s_red5.ktx2")
    image_demo(wgpuuastc Uastc "KTX2 · UASTC" "Load a Zstd-compressed color texture."
        "${ktx}/uastc_piwelflower.ktx2")
    image_demo(wgpuhdr Hdr "KTX2 · HDR" "Inspect BC6H support and half-float fallback."
        "${ktx}/uastc_hdr_entrance.ktx2")
endif ()

browser_test(jpeg_benchmark "JPEG benchmark"
    "2560 × 1600 JPEG. Mango runs ten times. Each comparison codec runs once with its own settings."
    "${jpeg_options}'--count', '10', 'conquer.jpg'"
    "${benchmark_dir}/jpeg_benchmark.cpp" "${benchmark_dir}/toojpeg/toojpeg.cpp")
target_link_libraries(jpeg_benchmark PRIVATE mango::image)
target_compile_options(jpeg_benchmark PRIVATE --use-port=libjpeg)
target_link_options(jpeg_benchmark PRIVATE --use-port=libjpeg --embed-file "${sample}@/conquer.jpg")
set_property(TARGET jpeg_benchmark PROPERTY LINK_DEPENDS "${sample}")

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
if (TARGET mango::audio)
    add_executable(wgpuaudio wgpuaudio.cpp)
    target_link_libraries(wgpuaudio PRIVATE mango::audio)
    target_link_options(wgpuaudio PRIVATE "--no-entry" "-sALLOW_MEMORY_GROWTH=1" "-sSTACK_SIZE=2097152")
    set_target_properties(wgpuaudio PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/site/wgpuaudio")
    configure_file(audio.html "${CMAKE_BINARY_DIR}/site/wgpuaudio/index.html" COPYONLY)
    list(APPEND webgpu_examples wgpuaudio)
    set(audio_link [[<a class="card" href="wgpuaudio/"><h3>Audio mixer</h3><p>Stream WAV audio, mix effects and check AudioWorklet latency and underruns.</p></a>]])
endif ()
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
