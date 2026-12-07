add_library(orchard-compositor STATIC
    src/compositor.cpp
    src/file_drag.cpp
)

target_include_directories(orchard-compositor PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(orchard-compositor PUBLIC
    orchard-proto
    d3d11
    dxgi
    dcomp
    user32
    ole32
    shell32
)
