set(webgpu_examples wgpubasic wgpuwobble)
foreach (example IN LISTS webgpu_examples)
    add_executable(${example} ${example}.cpp)
    target_link_libraries(${example} PRIVATE mango::webgpu)
    set(output "${CMAKE_BINARY_DIR}/site/${example}")
    set_target_properties(${example} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${output}")
    configure_file(index.html.in "${output}/index.html" @ONLY)
endforeach ()

set(benchmark_dir "${CMAKE_CURRENT_SOURCE_DIR}/../image/jpeg_benchmark")
set(sample "${CMAKE_CURRENT_SOURCE_DIR}/../image/blitter/conquer.jpg")
set(output "${CMAKE_BINARY_DIR}/site/jpeg_benchmark")
add_executable(jpeg_benchmark
    "${benchmark_dir}/jpeg_benchmark.cpp"
    "${benchmark_dir}/toojpeg/toojpeg.cpp"
)
target_link_libraries(jpeg_benchmark PRIVATE mango::image)
target_compile_options(jpeg_benchmark PRIVATE --use-port=libjpeg)
target_link_options(jpeg_benchmark PRIVATE --use-port=libjpeg
    "-sENVIRONMENT=worker" "-sEXIT_RUNTIME=1" "-sALLOW_MEMORY_GROWTH=1" "-sSTACK_SIZE=1048576"
    --embed-file "${sample}@/conquer.jpg")
set_target_properties(jpeg_benchmark PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${output}"
    LINK_DEPENDS "${sample}"
)
configure_file(jpeg_benchmark.html "${output}/index.html" COPYONLY)
configure_file(benchmark-worker.js "${output}/benchmark-worker.js" COPYONLY)

find_program(WEBGPU_PYTHON NAMES python3 python NO_CMAKE_FIND_ROOT_PATH REQUIRED)
add_custom_target(server
    COMMAND "${WEBGPU_PYTHON}" -m http.server 8000 --bind 127.0.0.1
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/site"
    DEPENDS ${webgpu_examples} jpeg_benchmark
    COMMENT "Serving WebGPU examples at http://127.0.0.1:8000/ (Ctrl+C to stop)"
    USES_TERMINAL
    VERBATIM
)
