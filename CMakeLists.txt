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
FetchContent_MakeAvailable(spdlog ftxui)

add_library(crux_core
    src/App.cpp
    src/Ascii_Art.cpp
    src/Command_History.cpp
    src/Command_Tree.cpp
    src/Logger.cpp
    src/Process_Runner.cpp
    src/Registry.cpp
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
    target_compile_options(crux_core PRIVATE /W4)
else ()
    target_compile_options(crux_core PRIVATE -Wall -Wextra -Wpedantic -ffunction-sections -fdata-sections -fstack-protector-strong)
endif ()

add_library(crux SHARED
    src/crux_c.cpp
)

target_compile_definitions(crux PRIVATE CRUX_BUILDING_SHARED)
target_include_directories(crux
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(crux PRIVATE crux_core)
if (NOT MSVC)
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

option(CRUX_BUILD_EXAMPLES "Build Crux examples" ON)
if (CRUX_BUILD_EXAMPLES)
    add_executable(example_ping_cpp
        examples/cpp/ping.cpp
    )
    target_link_libraries(example_ping_cpp PRIVATE crux_core)

    add_executable(example_ping_c
        examples/c/ping.c
    )
    target_link_libraries(example_ping_c PRIVATE crux)
    if (NOT MSVC)
        target_compile_options(example_ping_c PRIVATE -Wall -Wextra -Wpedantic)
    endif ()
endif ()

if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/test/cpp/ping.cpp")
    add_executable(ping_cpp
        test/cpp/ping.cpp
    )
    target_link_libraries(ping_cpp PRIVATE crux_core)
endif ()
