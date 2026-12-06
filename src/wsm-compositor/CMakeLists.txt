add_library(wsm-compositor STATIC
    src/compositor.cpp
    src/file_drag.cpp
)

target_include_directories(wsm-compositor PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(wsm-compositor PUBLIC
    wsm-proto
    d3d11
    dxgi
    dcomp
    user32
    ole32
    shell32
)
