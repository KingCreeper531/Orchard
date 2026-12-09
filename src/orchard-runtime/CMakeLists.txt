add_library(orchard-appman STATIC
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
    src/windows_handoff.cpp
    src/setup_assistant.cpp
    src/runtime_storage.cpp
    src/app_installer.cpp
    src/webdav_server.cpp
    src/share_settings.cpp
    src/updater.cpp
    src/update_snapshot.cpp
)
target_include_directories(orchard-appman PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_link_libraries(orchard-appman PUBLIC
    orchard-core
    orchard-compositor
    orchard-services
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

add_executable(orchard src/orchard_cli.cpp)
target_link_libraries(orchard PRIVATE
    orchard-core
    orchard-compositor
    orchard-services
    orchard-appman
)

add_executable(orchardd src/orchardd.cpp)
target_link_libraries(orchardd PRIVATE
    orchard-core
    orchard-compositor
    orchard-services
    orchard-appman
    ws2_32
)

add_executable(OrchardManager WIN32 src/orchard_manager_launcher.cpp src/runtime_password.cpp)
target_include_directories(OrchardManager PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
set(ORCHARD_WEBVIEW2_DIR "${PROJECT_SOURCE_DIR}/third_party/webview2" CACHE PATH "Extracted Microsoft.Web.WebView2 SDK")
target_include_directories(OrchardManager PRIVATE
    "${ORCHARD_WEBVIEW2_DIR}/build/native/include"
)
target_link_libraries(OrchardManager PRIVATE
    orchard-core
    "${ORCHARD_WEBVIEW2_DIR}/build/native/x64/WebView2LoaderStatic.lib"
    dwmapi
    ole32
    ws2_32
    shell32
    advapi32
)

# Target of every Mac app's Start menu / Desktop shortcut (GUI subsystem: no console flash).
add_executable(orchardlaunch WIN32 src/orchard_app_launcher.cpp)
target_include_directories(orchardlaunch PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")   # api_auth.hpp
target_link_libraries(orchardlaunch PRIVATE ws2_32 shell32)

# App icon: compiled with rc.exe directly (the Ninja RC rule passes "-I dir", which this rc rejects).
set(ORCHARD_RES "${CMAKE_CURRENT_BINARY_DIR}/orchard.res")
add_custom_command(OUTPUT "${ORCHARD_RES}"
    COMMAND "${CMAKE_RC_COMPILER}" /nologo /fo "${ORCHARD_RES}" "${CMAKE_CURRENT_SOURCE_DIR}/orchard.rc"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/orchard.rc" "${CMAKE_SOURCE_DIR}/assets/brand/orchard.ico"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_custom_target(orchard_icon_res DEPENDS "${ORCHARD_RES}")
foreach(t orchard orchardd OrchardManager orchardlaunch)
    add_dependencies(${t} orchard_icon_res)
    target_link_options(${t} PRIVATE "${ORCHARD_RES}")
endforeach()
