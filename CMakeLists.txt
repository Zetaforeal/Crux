cmake_minimum_required(VERSION 4.4)
project(crux LANGUAGES CXX)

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
    target_compile_options(crux_core PRIVATE -Wall -Wextra -Wpedantic)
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
    target_compile_options(crux PRIVATE -Wall -Wextra -Wpedantic -fvisibility=hidden)
    if (UNIX AND NOT APPLE)
        target_link_options(crux PRIVATE -Wl,--exclude-libs,ALL)
    endif ()
endif ()

add_executable(Crux
    src/main.cpp
)

target_link_libraries(Crux PRIVATE crux_core)

if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/test/cpp/ping.cpp")
    add_executable(ping_cpp
        test/cpp/ping.cpp
    )
    target_link_libraries(ping_cpp PRIVATE crux_core)
endif ()
