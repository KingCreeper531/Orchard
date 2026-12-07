add_library(orchard-core STATIC
    src/host_probe.cpp
    src/vm_manager.cpp
    src/qmp_unix.cpp
)

target_include_directories(orchard-core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(orchard-core PUBLIC
    orchard-proto
    WinHvPlatform
    dxgi
    ws2_32
)
