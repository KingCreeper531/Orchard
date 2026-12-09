add_executable(orchard_core_tests orchard_core_tests.cpp)
target_link_libraries(orchard_core_tests PRIVATE
    orchard-core
    orchard-compositor
    orchard-services
    orchard-appman
)
add_test(NAME orchard_core_tests COMMAND orchard_core_tests)

add_executable(orchard_app_sync_tests orchard_app_sync_tests.cpp ../src/orchard-runtime/src/runtime_password.cpp)
target_link_libraries(orchard_app_sync_tests PRIVATE orchard-appman)
target_compile_definitions(orchard_app_sync_tests PRIVATE ORCHARD_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/setup_assistant")
add_test(NAME orchard_app_sync_tests COMMAND orchard_app_sync_tests)

add_executable(orchard_qmp_input_tests orchard_qmp_input_tests.cpp)
add_executable(orchard_child_process_tests orchard_child_process_tests.cpp)
target_link_libraries(orchard_child_process_tests PRIVATE orchard-appman)
add_test(NAME orchard_child_process_tests COMMAND orchard_child_process_tests)
target_link_libraries(orchard_qmp_input_tests PRIVATE orchard-core)
add_test(NAME orchard_qmp_input_tests COMMAND orchard_qmp_input_tests)

add_executable(orchard_fullscreen_tests orchard_fullscreen_tests.cpp)
target_link_libraries(orchard_fullscreen_tests PRIVATE orchard-compositor)
add_test(NAME orchard_fullscreen_tests COMMAND orchard_fullscreen_tests)

add_executable(orchard_qmp_inheritance_tests orchard_qmp_inheritance_tests.cpp)
target_link_libraries(orchard_qmp_inheritance_tests PRIVATE orchard-core)
add_test(NAME orchard_qmp_inheritance_tests COMMAND orchard_qmp_inheritance_tests)

add_executable(orchard_runtime_storage_tests orchard_runtime_storage_tests.cpp)
target_link_libraries(orchard_runtime_storage_tests PRIVATE orchard-appman)
add_test(NAME orchard_runtime_storage_tests COMMAND orchard_runtime_storage_tests)

find_program(ORCHARD_TEST_BASH NAMES bash PATHS "${PROJECT_SOURCE_DIR}/toolchains/msys64/usr/bin" NO_DEFAULT_PATH)
if(ORCHARD_TEST_BASH)
    add_executable(orchard_recovery_script_tests orchard_recovery_script_tests.cpp)
    target_link_libraries(orchard_recovery_script_tests PRIVATE orchard-appman)
    add_test(NAME orchard_recovery_script_tests COMMAND orchard_recovery_script_tests "${ORCHARD_TEST_BASH}")
    add_test(NAME orchard_stage_installer_tests COMMAND "${ORCHARD_TEST_BASH}"
        "${CMAKE_CURRENT_SOURCE_DIR}/orchard-stage-installer-tests.sh"
        "${PROJECT_SOURCE_DIR}/src/orchard-guest/provision/orchard-stage-installer.sh")
endif()

# Mac apps that need Apple silicon or a newer macOS (#62).
add_executable(orchard_app_compat_tests orchard_app_compat_tests.cpp)
target_link_libraries(orchard_app_compat_tests PRIVATE orchard-appman)
add_test(NAME orchard_app_compat_tests COMMAND orchard_app_compat_tests)

add_executable(orchard_share_tests orchard_share_tests.cpp)
target_link_libraries(orchard_share_tests PRIVATE orchard-appman)
add_test(NAME orchard_share_tests COMMAND orchard_share_tests)

file(TO_CMAKE_PATH "${ORCHARD_WEBVIEW2_DIR}" ORCHARD_TEST_WEBVIEW2_DIR)   # forward slashes: it lands in a C string
add_executable(orchard_update_verify_tests orchard_update_verify_tests.cpp)
target_link_libraries(orchard_update_verify_tests PRIVATE orchard-appman)
target_compile_definitions(orchard_update_verify_tests PRIVATE
    ORCHARD_TEST_SIGNED_PE="${ORCHARD_TEST_WEBVIEW2_DIR}/build/native/x64/WebView2Loader.dll"
    ORCHARD_SIGN_SCRIPT="${PROJECT_SOURCE_DIR}/packaging/sign-update.ps1")
add_test(NAME orchard_update_verify_tests COMMAND orchard_update_verify_tests)

# Update channels: which release stable and beta offer (fixture JSON, no network).
add_executable(orchard_update_channel_tests orchard_update_channel_tests.cpp)
target_link_libraries(orchard_update_channel_tests PRIVATE orchard-appman)
add_test(NAME orchard_update_channel_tests COMMAND orchard_update_channel_tests)

# Who may use orchardd's HTTP API: Host, Origin, Sec-Fetch-Site and the per-run API key.
add_executable(orchard_api_auth_tests orchard_api_auth_tests.cpp)
target_link_libraries(orchard_api_auth_tests PRIVATE orchard-appman)
add_test(NAME orchard_api_auth_tests COMMAND orchard_api_auth_tests)

# Lines from the macOS window reporter: size limits, tag routing, script extensions.
add_executable(orchard_guest_channel_tests orchard_guest_channel_tests.cpp)
target_link_libraries(orchard_guest_channel_tests PRIVATE orchard-appman)
add_test(NAME orchard_guest_channel_tests COMMAND orchard_guest_channel_tests)

# Mac notifications: line parsing, base64, text sanitising, rate limiting, the reporter extension.
add_executable(orchard_notification_tests orchard_notification_tests.cpp)
target_link_libraries(orchard_notification_tests PRIVATE orchard-appman)
add_test(NAME orchard_notification_tests COMMAND orchard_notification_tests)

# "Open on Windows": request lines from macOS validated, the worker with fake hooks, the internet mark.
add_executable(orchard_windows_handoff_tests orchard_windows_handoff_tests.cpp)
target_link_libraries(orchard_windows_handoff_tests PRIVATE orchard-appman)
add_test(NAME orchard_windows_handoff_tests COMMAND orchard_windows_handoff_tests)

# Covered windows (experimental): image lines from macOS validated, decoded and composited;
# the reporter extension parsed and run under node against stubs of the ObjC bridge.
add_executable(orchard_covered_windows_tests orchard_covered_windows_tests.cpp)
target_link_libraries(orchard_covered_windows_tests PRIVATE orchard-appman)
add_test(NAME orchard_covered_windows_tests COMMAND orchard_covered_windows_tests)
find_program(ORCHARD_NODE node)
if(ORCHARD_NODE)
    add_test(NAME orchard_covered_windows_jxa_tests
        COMMAND "${ORCHARD_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/orchard_covered_windows_jxa_test.js"
            $<TARGET_FILE:orchard_covered_windows_tests>
            "${PROJECT_SOURCE_DIR}/src/orchard-runtime/src/window_streamer.cpp")
endif()

# Files dragged out of a Mac window to File Explorer: pasteboard reply, names, reverse share
# mapping, limits, staging, the controller with fake guest hooks, and the OLE data object.
add_executable(orchard_drag_out_tests orchard_drag_out_tests.cpp)
target_link_libraries(orchard_drag_out_tests PRIVATE orchard-appman)
target_compile_definitions(orchard_drag_out_tests PRIVATE ORCHARD_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}/drag_out_scratch")
add_test(NAME orchard_drag_out_tests COMMAND orchard_drag_out_tests)

add_executable(orchard_software_metal_tests orchard_software_metal_tests.cpp)
target_include_directories(orchard_software_metal_tests PRIVATE ../src/orchard-runtime/include)
add_test(NAME orchard_software_metal_tests COMMAND orchard_software_metal_tests)

# The restore point taken before an update: a qcow2 snapshot on a small scratch disk, made and
# applied with the installed qemu-img (SKIP without one), and the files saved next to it.
add_executable(orchard_update_snapshot_tests orchard_update_snapshot_tests.cpp)
target_link_libraries(orchard_update_snapshot_tests PRIVATE orchard-appman)
target_compile_definitions(orchard_update_snapshot_tests PRIVATE ORCHARD_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}/update_snapshot_scratch")
add_test(NAME orchard_update_snapshot_tests COMMAND orchard_update_snapshot_tests)

# Settings > Keep apps warm: the stored list, when a round runs, the hidden open sent to macOS.
add_executable(orchard_keep_warm_tests orchard_keep_warm_tests.cpp)
target_link_libraries(orchard_keep_warm_tests PRIVATE orchard-appman)
add_test(NAME orchard_keep_warm_tests COMMAND orchard_keep_warm_tests)
