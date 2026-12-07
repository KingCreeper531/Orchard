# Orchard's QPC time-domain Vulkan layer: lets Orchard's Metal translator run on Mesa's software
# Vulkan driver (lavapipe) on PCs whose graphics card is below Vulkan 1.3 (see the source file).
# Static C runtime: QEMU loads it, and the PC may have no Visual C++ runtime installed.
add_library(orchard_qpc_layer SHARED orchard_qpc_layer.cpp)
set_property(TARGET orchard_qpc_layer PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_custom_command(TARGET orchard_qpc_layer POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/VkLayer_orchard_qpc.json" "$<TARGET_FILE_DIR:orchard_qpc_layer>/VkLayer_orchard_qpc.json")
