add_executable(wsm_core_tests wsm_core_tests.cpp)
target_link_libraries(wsm_core_tests PRIVATE
    wsm-core
    wsm-compositor
    wsm-services
    wsm-appman
)
add_test(NAME wsm_core_tests COMMAND wsm_core_tests)

add_executable(wsm_app_sync_tests wsm_app_sync_tests.cpp ../src/wsm-runtime/src/runtime_password.cpp)
target_link_libraries(wsm_app_sync_tests PRIVATE wsm-appman)
target_compile_definitions(wsm_app_sync_tests PRIVATE WSM_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/setup_assistant")
add_test(NAME wsm_app_sync_tests COMMAND wsm_app_sync_tests)

add_executable(wsm_qmp_input_tests wsm_qmp_input_tests.cpp)
add_executable(wsm_child_process_tests wsm_child_process_tests.cpp)
target_link_libraries(wsm_child_process_tests PRIVATE wsm-appman)
add_test(NAME wsm_child_process_tests COMMAND wsm_child_process_tests)
target_link_libraries(wsm_qmp_input_tests PRIVATE wsm-core)
add_test(NAME wsm_qmp_input_tests COMMAND wsm_qmp_input_tests)

add_executable(wsm_fullscreen_tests wsm_fullscreen_tests.cpp)
target_link_libraries(wsm_fullscreen_tests PRIVATE wsm-compositor)
add_test(NAME wsm_fullscreen_tests COMMAND wsm_fullscreen_tests)

add_executable(wsm_qmp_inheritance_tests wsm_qmp_inheritance_tests.cpp)
target_link_libraries(wsm_qmp_inheritance_tests PRIVATE wsm-core)
add_test(NAME wsm_qmp_inheritance_tests COMMAND wsm_qmp_inheritance_tests)

add_executable(wsm_runtime_storage_tests wsm_runtime_storage_tests.cpp)
target_link_libraries(wsm_runtime_storage_tests PRIVATE wsm-appman)
add_test(NAME wsm_runtime_storage_tests COMMAND wsm_runtime_storage_tests)

find_program(WSM_TEST_BASH NAMES bash PATHS "${PROJECT_SOURCE_DIR}/toolchains/msys64/usr/bin" NO_DEFAULT_PATH)
if(WSM_TEST_BASH)
    add_executable(wsm_recovery_script_tests wsm_recovery_script_tests.cpp)
    target_link_libraries(wsm_recovery_script_tests PRIVATE wsm-appman)
    add_test(NAME wsm_recovery_script_tests COMMAND wsm_recovery_script_tests "${WSM_TEST_BASH}")
    add_test(NAME wsm_stage_installer_tests COMMAND "${WSM_TEST_BASH}"
        "${CMAKE_CURRENT_SOURCE_DIR}/wsm-stage-installer-tests.sh"
        "${PROJECT_SOURCE_DIR}/src/wsm-guest/provision/wsm-stage-installer.sh")
endif()

# Mac apps that need Apple silicon or a newer macOS (#62).
add_executable(wsm_app_compat_tests wsm_app_compat_tests.cpp)
target_link_libraries(wsm_app_compat_tests PRIVATE wsm-appman)
add_test(NAME wsm_app_compat_tests COMMAND wsm_app_compat_tests)

add_executable(wsm_share_tests wsm_share_tests.cpp)
target_link_libraries(wsm_share_tests PRIVATE wsm-appman)
add_test(NAME wsm_share_tests COMMAND wsm_share_tests)

file(TO_CMAKE_PATH "${WSM_WEBVIEW2_DIR}" WSM_TEST_WEBVIEW2_DIR)   # forward slashes: it lands in a C string
add_executable(wsm_update_verify_tests wsm_update_verify_tests.cpp)
target_link_libraries(wsm_update_verify_tests PRIVATE wsm-appman)
target_compile_definitions(wsm_update_verify_tests PRIVATE
    WSM_TEST_SIGNED_PE="${WSM_TEST_WEBVIEW2_DIR}/build/native/x64/WebView2Loader.dll"
    WSM_SIGN_SCRIPT="${PROJECT_SOURCE_DIR}/packaging/sign-update.ps1")
add_test(NAME wsm_update_verify_tests COMMAND wsm_update_verify_tests)

# Update channels: which release stable and beta offer (fixture JSON, no network).
add_executable(wsm_update_channel_tests wsm_update_channel_tests.cpp)
target_link_libraries(wsm_update_channel_tests PRIVATE wsm-appman)
add_test(NAME wsm_update_channel_tests COMMAND wsm_update_channel_tests)

# Who may use wsmd's HTTP API: Host, Origin, Sec-Fetch-Site and the per-run API key.
add_executable(wsm_api_auth_tests wsm_api_auth_tests.cpp)
target_link_libraries(wsm_api_auth_tests PRIVATE wsm-appman)
add_test(NAME wsm_api_auth_tests COMMAND wsm_api_auth_tests)

# Lines from the macOS window reporter: size limits, tag routing, script extensions.
add_executable(wsm_guest_channel_tests wsm_guest_channel_tests.cpp)
target_link_libraries(wsm_guest_channel_tests PRIVATE wsm-appman)
add_test(NAME wsm_guest_channel_tests COMMAND wsm_guest_channel_tests)

# Mac notifications: line parsing, base64, text sanitising, rate limiting, the reporter extension.
add_executable(wsm_notification_tests wsm_notification_tests.cpp)
target_link_libraries(wsm_notification_tests PRIVATE wsm-appman)
add_test(NAME wsm_notification_tests COMMAND wsm_notification_tests)

# Covered windows (experimental): image lines from macOS validated, decoded and composited;
# the reporter extension parsed and run under node against stubs of the ObjC bridge.
add_executable(wsm_covered_windows_tests wsm_covered_windows_tests.cpp)
target_link_libraries(wsm_covered_windows_tests PRIVATE wsm-appman)
add_test(NAME wsm_covered_windows_tests COMMAND wsm_covered_windows_tests)
find_program(WSM_NODE node)
if(WSM_NODE)
    add_test(NAME wsm_covered_windows_jxa_tests
        COMMAND "${WSM_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/wsm_covered_windows_jxa_test.js"
            $<TARGET_FILE:wsm_covered_windows_tests>
            "${PROJECT_SOURCE_DIR}/src/wsm-runtime/src/window_streamer.cpp")
endif()

# Files dragged out of a Mac window to File Explorer: pasteboard reply, names, reverse share
# mapping, limits, staging, the controller with fake guest hooks, and the OLE data object.
add_executable(wsm_drag_out_tests wsm_drag_out_tests.cpp)
target_link_libraries(wsm_drag_out_tests PRIVATE wsm-appman)
target_compile_definitions(wsm_drag_out_tests PRIVATE WSM_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}/drag_out_scratch")
add_test(NAME wsm_drag_out_tests COMMAND wsm_drag_out_tests)

add_executable(wsm_software_metal_tests wsm_software_metal_tests.cpp)
target_include_directories(wsm_software_metal_tests PRIVATE ../src/wsm-runtime/include)
add_test(NAME wsm_software_metal_tests COMMAND wsm_software_metal_tests)

# The restore point taken before an update: a qcow2 snapshot on a small scratch disk, made and
# applied with the installed qemu-img (SKIP without one), and the files saved next to it.
add_executable(wsm_update_snapshot_tests wsm_update_snapshot_tests.cpp)
target_link_libraries(wsm_update_snapshot_tests PRIVATE wsm-appman)
target_compile_definitions(wsm_update_snapshot_tests PRIVATE WSM_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}/update_snapshot_scratch")
add_test(NAME wsm_update_snapshot_tests COMMAND wsm_update_snapshot_tests)
