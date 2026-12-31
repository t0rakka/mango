
list(APPEND EXAMPLES
    vkbasic
    wobble
    font
    vkimageview
    vkjpegbench
    vkcompress
    vkquantize
    vkmipmap
)

if (IMAGE_FORMAT_KTX2)
    list(APPEND EXAMPLES supercompression)
endif ()

foreach(example IN LISTS EXAMPLES)
    add_executable(${example} WIN32 ${example}.cpp)
    set_target_properties(${example} PROPERTIES FOLDER "examples/vulkan")
    source_group("" FILES ${example}.cpp)
endforeach()

# The OpenGL and misc trees already own the target names imageview and compress.
set_target_properties(vkimageview PROPERTIES OUTPUT_NAME imageview)
set_target_properties(vkjpegbench PROPERTIES OUTPUT_NAME jpegbench)
set_target_properties(vkcompress PROPERTIES OUTPUT_NAME compress)
set_target_properties(vkquantize PROPERTIES OUTPUT_NAME quantize)
set_target_properties(vkmipmap PROPERTIES OUTPUT_NAME mipmap)

file(COPY data DESTINATION ${CMAKE_CURRENT_BINARY_DIR})

add_executable(vkpointer WIN32 ../pointer.cpp)
set_target_properties(vkpointer PROPERTIES FOLDER "examples/vulkan")
list(APPEND EXAMPLES vkpointer)
list(LENGTH EXAMPLES _n)
math(EXPR _mango_examples_added "${_mango_examples_added} + ${_n}")
set(_mango_examples_added ${_mango_examples_added} PARENT_SCOPE)
