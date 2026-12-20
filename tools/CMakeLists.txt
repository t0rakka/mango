message("[Tools]")

if (MSVC)
    add_compile_options("$<$<CONFIG:Release>:/Ox>")
else ()
    add_compile_options("$<$<CONFIG:Release>:-O3>")
    add_compile_options(-Wall)
endif ()

link_libraries(mango::mango)

set_property(GLOBAL PROPERTY USE_FOLDERS ON)

# Target names are the binaries, in the build tree and after install.
# Sources keep the original filenames.
set(MANGO_TOOLS
    mango-compress
    mango-decompress
    mango-image-encoder
    image_inspect
)

add_executable(mango-compress hcompress.cpp)
add_executable(mango-decompress hdecompress.cpp)
add_executable(mango-image-encoder image_encoder.cpp)
add_executable(image_inspect image_inspect.cpp)

foreach(tool IN LISTS MANGO_TOOLS)
    set_target_properties(${tool} PROPERTIES FOLDER "tools")
endforeach()

source_group("" FILES hcompress.cpp hdecompress.cpp image_encoder.cpp image_inspect.cpp)

list(LENGTH MANGO_TOOLS _mango_tools_count)
message("    Added ${_mango_tools_count} tools.")

if (NOT TOOL_BINARY_FOLDERS STREQUAL "${CMAKE_CURRENT_BINARY_DIR}")
    set(TOOL_BINARY_FOLDERS "${CMAKE_CURRENT_BINARY_DIR}"
        CACHE STRING "Binary directories for tools" FORCE
    )
endif ()

# Installed CLI tools. image_inspect stays a local build helper.
if (MANGO_INSTALL)
    set(MANGO_INSTALL_TOOLS
        mango-compress
        mango-decompress
        mango-image-encoder
    )
    foreach (tool IN LISTS MANGO_INSTALL_TOOLS)
        mango_set_install_rpath(${tool})
    endforeach ()
    install(TARGETS ${MANGO_INSTALL_TOOLS}
        RUNTIME DESTINATION $<IF:$<CONFIG:Debug>,debug/${CMAKE_INSTALL_BINDIR},${CMAKE_INSTALL_BINDIR}>
    )
endif ()
