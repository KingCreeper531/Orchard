add_library(wsm-appman STATIC
    src/api_auth.cpp
    src/app_compat.cpp
    src/app_registry.cpp
    src/covered_windows.cpp
    src/drag_out.cpp
    src/guest_bridge.cpp
    src/guest_channel.cpp
    src/notification_bridge.cpp
    src/notification_toast.cpp
    src/shell_integration.cpp
    src/provisioner.cpp
    src/runtime_host.cpp
    src/window_streamer.cpp
    src/window_streamer_drag_out.cpp
    src/setup_assistant.cpp
    src/runtime_storage.cpp
    src/app_installer.cpp
    src/webdav_server.cpp
    src/share_settings.cpp
    src/updater.cpp
    src/update_snapshot.cpp
)
target_include_directories(wsm-appman PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_link_libraries(wsm-appman PUBLIC
    wsm-core
    wsm-compositor
    wsm-services
    ws2_32
    ole32
    shell32
    advapi32
    psapi
    winhttp
    bcrypt
    runtimeobject  # C++/WinRT toasts (notification_toast.cpp). Not windowsapp: that umbrella
    oleaut32       # library reroutes every kernel32 import through api-ms-win-* sets at startup.
    windowscodecs  # covered windows: JPEG from macOS
)

add_executable(wsm src/wsm_cli.cpp)
target_link_libraries(wsm PRIVATE
    wsm-core
    wsm-compositor
    wsm-services
    wsm-appman
)

add_executable(wsmd src/wsmd.cpp)
target_link_libraries(wsmd PRIVATE
    wsm-core
    wsm-compositor
    wsm-services
    wsm-appman
    ws2_32
)

add_executable(WsmManager WIN32 src/wsm_manager_launcher.cpp src/runtime_password.cpp)
target_include_directories(WsmManager PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
set(WSM_WEBVIEW2_DIR "${PROJECT_SOURCE_DIR}/third_party/webview2" CACHE PATH "Extracted Microsoft.Web.WebView2 SDK")
target_include_directories(WsmManager PRIVATE
    "${WSM_WEBVIEW2_DIR}/build/native/include"
)
target_link_libraries(WsmManager PRIVATE
    wsm-core
    "${WSM_WEBVIEW2_DIR}/build/native/x64/WebView2LoaderStatic.lib"
    dwmapi
    ole32
    ws2_32
    shell32
    advapi32
)

# Target of every Mac app's Start menu / Desktop shortcut (GUI subsystem: no console flash).
add_executable(wsmlaunch WIN32 src/wsm_app_launcher.cpp)
target_include_directories(wsmlaunch PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")   # api_auth.hpp
target_link_libraries(wsmlaunch PRIVATE ws2_32 shell32)

# App icon: compiled with rc.exe directly (the Ninja RC rule passes "-I dir", which this rc rejects).
set(WSM_RES "${CMAKE_CURRENT_BINARY_DIR}/wsm.res")
add_custom_command(OUTPUT "${WSM_RES}"
    COMMAND "${CMAKE_RC_COMPILER}" /nologo /fo "${WSM_RES}" "${CMAKE_CURRENT_SOURCE_DIR}/wsm.rc"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/wsm.rc" "${CMAKE_SOURCE_DIR}/assets/brand/orchard.ico"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_custom_target(wsm_icon_res DEPENDS "${WSM_RES}")
foreach(t wsm wsmd WsmManager wsmlaunch)
    add_dependencies(${t} wsm_icon_res)
    target_link_options(${t} PRIVATE "${WSM_RES}")
endforeach()
