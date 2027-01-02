cmake_minimum_required(VERSION 3.20)
project(crux LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

find_package(Threads REQUIRED)

include(FetchContent)
FetchContent_Declare(
    spdlog
    GIT_REPOSITORY https://github.com/gabime/spdlog.git
    GIT_TAG        v1.16.0
    GIT_SHALLOW    TRUE
)
FetchContent_Declare(
    ftxui
    GIT_REPOSITORY https://github.com/ArthurSonzogni/FTXUI.git
    GIT_TAG        v6.1.9
    GIT_SHALLOW    TRUE
)
if (WIN32)
    set(SPDLOG_WCHAR_FILENAMES ON CACHE BOOL "" FORCE)
endif ()
FetchContent_MakeAvailable(spdlog ftxui)

add_library(crux_core
    src/App.cpp
    src/Ascii_Art.cpp
    src/Command_History.cpp
    src/Command_Tree.cpp
    src/Logger.cpp
    src/Process_Runner.cpp
    src/Registry.cpp
    src/Style.cpp
    src/Tui.cpp
    src/Ui_Plugin.cpp
)

target_include_directories(crux_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(crux_core
    PUBLIC
        Threads::Threads
        ftxui::dom
        ftxui::component
    PRIVATE
        spdlog::spdlog
        ftxui::screen
)

if (MSVC)
    target_compile_options(crux_core PRIVATE /W4 /utf-8)
    target_compile_definitions(crux_core PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
else ()
    target_compile_options(crux_core PRIVATE -Wall -Wextra -Wpedantic -ffunction-sections -fdata-sections -fstack-protector-strong)
endif ()

set(CRUX_SHARED_SOURCES src/crux_c.cpp)
if (WIN32)
    list(APPEND CRUX_SHARED_SOURCES src/crux.def)
endif ()

add_library(crux SHARED
    ${CRUX_SHARED_SOURCES}
)

target_compile_definitions(crux PRIVATE CRUX_BUILDING_SHARED)
target_include_directories(crux
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(crux PRIVATE crux_core)
if (MSVC)
    target_compile_options(crux PRIVATE /W4 /utf-8)
    target_compile_definitions(crux PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
else ()
    target_compile_options(crux PRIVATE -Wall -Wextra -Wpedantic -fvisibility=hidden -fvisibility-inlines-hidden -ffunction-sections -fdata-sections -fstack-protector-strong)
    if (UNIX AND NOT APPLE)
        target_link_options(crux PRIVATE -Wl,--exclude-libs,ALL -Wl,--gc-sections -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/crux.map -Wl,-z,relro,-z,now -Wl,-z,noexecstack)
    elseif (APPLE)
        target_link_options(crux PRIVATE -Wl,-exported_symbol,_crux_* -Wl,-dead_strip)
    endif ()
endif ()

add_executable(crux_cli
    src/main.cpp
)

target_link_libraries(crux_cli PRIVATE crux_core)
if (MSVC)
    target_compile_options(crux_cli PRIVATE /W4 /utf-8)
endif ()

string(COMPARE EQUAL "${CMAKE_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}" CRUX_IS_TOP_LEVEL)

option(CRUX_BUILD_EXAMPLES "Build Crux examples" ${CRUX_IS_TOP_LEVEL})
if (CRUX_BUILD_EXAMPLES)
    add_executable(example_ping_cpp
        examples/cpp/ping.cpp
    )
    target_link_libraries(example_ping_cpp PRIVATE crux_core)

    add_executable(example_ping_c
        examples/c/ping.c
    )
    target_link_libraries(example_ping_c PRIVATE crux)
    if (MSVC)
        target_compile_options(example_ping_cpp PRIVATE /W4 /utf-8)
        target_compile_options(example_ping_c PRIVATE /W4 /utf-8)
    else ()
        target_compile_options(example_ping_c PRIVATE -Wall -Wextra -Wpedantic)
    endif ()
endif ()

option(CRUX_BUILD_TESTS "Build Crux tests" ${CRUX_IS_TOP_LEVEL})
if (CRUX_BUILD_TESTS)
    enable_testing()

    add_executable(test_command_tree
        tests/test_command_tree.cpp
    )
    target_link_libraries(test_command_tree PRIVATE crux_core)
    if (MSVC)
        target_compile_options(test_command_tree PRIVATE /W4 /utf-8)
    else ()
        target_compile_options(test_command_tree PRIVATE -Wall -Wextra -Wpedantic)
    endif ()
    add_test(NAME test_command_tree COMMAND test_command_tree)
    set_tests_properties(test_command_tree PROPERTIES TIMEOUT 60)

    add_executable(test_runtime_safety
        tests/test_runtime_safety.cpp
    )
    target_include_directories(test_runtime_safety PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(test_runtime_safety PRIVATE crux_core)
    if (MSVC)
        target_compile_options(test_runtime_safety PRIVATE /W4 /utf-8)
        target_compile_definitions(test_runtime_safety PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    else ()
        target_compile_options(test_runtime_safety PRIVATE -Wall -Wextra -Wpedantic)
    endif ()
    add_test(NAME test_runtime_safety COMMAND test_runtime_safety)
    set_tests_properties(test_runtime_safety PROPERTIES TIMEOUT 60)

    add_executable(test_c_abi
        tests/test_c_abi.c
    )
    target_link_libraries(test_c_abi PRIVATE crux)
    if (UNIX AND NOT APPLE)
        target_link_libraries(test_c_abi PRIVATE m)
    endif ()
    if (MSVC)
        target_compile_options(test_c_abi PRIVATE /W4 /utf-8)
        target_compile_definitions(test_c_abi PRIVATE _CRT_SECURE_NO_WARNINGS)
    else ()
        target_compile_options(test_c_abi PRIVATE -Wall -Wextra -Wpedantic)
    endif ()
    add_test(NAME test_c_abi COMMAND test_c_abi)
    set_tests_properties(test_c_abi PROPERTIES TIMEOUT 60)

    find_package(Python3 COMPONENTS Interpreter QUIET)
    if (Python3_Interpreter_FOUND)
        add_test(
            NAME test_python_binding
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_python_binding.py
        )
        set_tests_properties(test_python_binding PROPERTIES
            ENVIRONMENT "CRUX_LIB=$<TARGET_FILE:crux>"
            TIMEOUT 60
        )
    else ()
        message(STATUS "Python3 interpreter not found; skipping test_python_binding")
    endif ()
endif ()

option(CRUX_BUILD_BENCHMARKS "Build Crux benchmarks" OFF)
if (CRUX_BUILD_BENCHMARKS)
    add_executable(crux_bench
        benchmarks/bench_core.cpp
    )
    target_include_directories(crux_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(crux_bench PRIVATE crux_core)
    if (MSVC)
        target_compile_options(crux_bench PRIVATE /W4 /utf-8)
    else ()
        target_compile_options(crux_bench PRIVATE -Wall -Wextra -Wpedantic)
    endif ()
endif ()

if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/test/cpp/ping.cpp")
    add_executable(ping_cpp
        test/cpp/ping.cpp
    )
    target_link_libraries(ping_cpp PRIVATE crux_core)
endif ()
