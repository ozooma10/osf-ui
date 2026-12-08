cmake_minimum_required(VERSION 3.25)
project(osfui_profiling LANGUAGES CXX)
enable_testing()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_program(PWSH pwsh REQUIRED)
add_test(NAME performance_budget_tests COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_budgets.py")
add_test(NAME bridge_trace_attribution COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_bridge_trace.py")
add_test(NAME capture_trace_attribution COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_capture_trace.py")
add_test(NAME backend_summary_bridge_accounting COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_backend_summary.py")
add_test(NAME profiler_process_roles COMMAND "${PWSH}" -NoProfile -File "${CMAKE_CURRENT_SOURCE_DIR}/Test-ProcessRoles.ps1")
set(REPO "${CMAKE_CURRENT_SOURCE_DIR}/../..")
if(NOT EXISTS "${JSON_INCLUDE}/nlohmann/json.hpp")
    message(FATAL_ERROR "Set JSON_INCLUDE to the nlohmann_json include directory")
endif()
add_subdirectory(view-cache)
add_executable(osfui_world_bench world-bench.cpp "${REPO}/extensions/world-screens/src/World/ScreenBindings.cpp")
target_compile_features(osfui_world_bench PRIVATE cxx_std_23)
target_compile_options(osfui_world_bench PRIVATE /EHsc /utf-8)
target_include_directories(osfui_world_bench PRIVATE "${REPO}/extensions/world-screens/tests/stubs"
    "${REPO}/extensions/world-screens/src" "${JSON_INCLUDE}")
add_executable(osfui_core_bench core-bench.cpp
    "${REPO}/src/API/BridgeApi.cpp" "${REPO}/src/Views/ViewRequestQueue.cpp"
    "${REPO}/src/Bridge/MessageBridge.cpp" "${REPO}/src/Core/Json.cpp"
    "${REPO}/src/Bridge/RetainedStateStore.cpp"
    "${REPO}/src/Input/RelativePointerSession.cpp")
target_compile_features(osfui_core_bench PRIVATE cxx_std_23)
target_compile_options(osfui_core_bench PRIVATE /EHsc /utf-8)
target_include_directories(osfui_core_bench PRIVATE "${REPO}/tests/native/stubs"
    "${REPO}/src" "${REPO}/sdk" "${REPO}/tools/browser_shared" "${JSON_INCLUDE}")
target_precompile_headers(osfui_core_bench PRIVATE "${REPO}/tests/native/stubs/pch.h")
