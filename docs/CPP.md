# Crux for C++20

Native C++20 integration links directly against `crux_core` (static library) with zero C ABI overhead.

## Requirements

- CMake >= 3.20
- C++20 compiler (GCC 11+, Clang 14+, or MSVC 2022+)

## Integration

### Option 1: CMake `FetchContent` (Recommended)

```cmake
include(FetchContent)
FetchContent_Declare(
    crux
    GIT_REPOSITORY https://github.com/Zetaforeal/Crux.git
    GIT_TAG        v0.6.0
    GIT_SHALLOW    TRUE
)
set(CRUX_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CRUX_BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(crux)

add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE crux_core)
```

### Option 2: Git Submodule / Vendored Source

```cmake
set(CRUX_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CRUX_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/Crux)

add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE crux_core)
```

## Minimal Example

```cpp
#include <cstdint>
#include <string>

#include "crux/App.hpp"

int main() {
    crux::App app("Ping");
    app.set_log_file("ping.log");
    app.set_status("env", "local");

    app.command(
        "ping [--content: string=pong] [--count: int(1..1000)=1]",
        "Send pings with optional named parameters",
        [&](const crux::CommandContext& ctx) {
            const std::string& content = ctx.get_string("content");
            const std::int64_t count = ctx.get_int("count");
            for (std::int64_t i = 0; i < count; ++i) {
                app.set_progress("Pinging", static_cast<double>(i + 1) / count,
                                 std::to_string(i + 1) + "/" + std::to_string(count));
                app.print("[" + std::to_string(i + 1) + "/" + std::to_string(count) + "] " + content);
            }
            app.clear_progress();
        });

    return app.run();
}
```

## Key C++20 APIs

- `app.command(pattern, desc, handler)` / `app.register_command(...)` — register declarative commands.
- `app.bind(path, exec_argv, desc)` — bind external executables with safe argument forwarding, timeout, and process-tree cleanup.
- `app.set_status(k, v)` / `app.set_progress(label, ratio, detail)` — thread-safe live status bar and progress gauge.
- `app.prompt(...)` / `app.prompt_secret(...)` / `app.pick(...)` — blocking interactive prompts and list pickers.
- `app.set_interrupt_handler(...)` / `app.bind_key(...)` — custom `Ctrl+C` and hotkey handling.
- `app.disable_builtin(name)` — remove a built-in command (`clear`, `help`, `log`, `history`, `quit`) to reclaim its name.
- `app.stop()` — thread-safe graceful shutdown from any thread or callback.

See the full runnable example in [examples/cpp/ping.cpp](../examples/cpp/ping.cpp).
