add_library(orchard-services STATIC
    src/services.cpp
)

target_include_directories(orchard-services PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(orchard-services PUBLIC
    orchard-proto
    ole32
    user32
)
