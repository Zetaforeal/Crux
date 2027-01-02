# Crux for C++20

Native C++20 integration links directly against `crux_core` (static library) with zero C ABI overhead and full access to `CommandBuilder`, custom `Suggester`s, external process binding (`App::bind`), and `UiPlugin` extensions.

## Requirements

- CMake >= 3.20
- C++20 compiler (GCC 11+, Clang 14+, or MSVC 2022+)

## Integration

### Option 1: CMake `FetchContent` (Recommended)

```cmake
cmake_minimum_required(VERSION 3.20)
project(my_console LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
FetchContent_Declare(
    crux
    GIT_REPOSITORY https://github.com/Zetaforeal/Crux.git
    GIT_TAG        v0.7.0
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

## Complete Example

```cpp
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

#include "crux/App.hpp"

int main() {
    crux::App app("Demo");
    app.set_banner("Crux C++20")
       .set_log_file("demo.log")
       .set_history_file("demo.history");
    app.set_status("env", "local");

    // 1. Declarative command with styled output and progress gauge
    app.command(
        "ping <host: string> [--count: int(1..100)=3] [--interval: double(0..10)=0.1]",
        "Ping a host with live progress",
        [&](const crux::CommandContext& ctx) {
            const std::string& host = ctx.get_string("host");
            const std::int64_t count = ctx.get_int("count");
            const double interval = ctx.get_double("interval");

            for (std::int64_t i = 1; i <= count; ++i) {
                app.set_progress("Pinging", static_cast<double>(i) / static_cast<double>(count),
                                 std::to_string(i) + "/" + std::to_string(count));
                app.print_styled("[green bold]OK[/] [" + std::to_string(i) + "/" +
                                 std::to_string(count) + "] [cyan]" + host + "[/]");
                app.logger().info("ping", "sent #" + std::to_string(i));
                if (i < count && interval > 0.0) {
                    std::this_thread::sleep_for(std::chrono::duration<double>(interval));
                }
            }
            app.clear_progress();
        });

    // 2. Display-width-aligned Unicode table
    app.command("nodes", "Show cluster table", [&](const crux::CommandContext&) {
        app.print_table(
            {"Node", "Status", "RTT"},
            {{"edge-01", "UP", "1.2ms"}, {"edge-02", "UP", "3.8ms"}});
    });

    // 3. Interactive prompt / secret prompt / picker
    app.command("login", "Interactive login wizard", [&](const crux::CommandContext&) {
        auto user = app.prompt("Username", "alice");
        if (!user) return;
        auto token = app.prompt_secret("Token");
        auto role = app.pick("Role", {"viewer", "editor", "admin"});
        app.print_styled("[green]Logged in[/] as [bold]" + *user + "[/] (role=" +
                         (role ? std::to_string(*role) : "none") + ", token=" +
                         (token ? std::to_string(token->size()) + "B" : "cancelled") + ")");
    });

    // 4. Native CommandBuilder with custom dynamic Suggester
    app.bind_native(
        crux::literal("open").then(
            crux::arg_string("file", [](std::string_view) {
                return std::vector<std::string>{"README.md", "CMakeLists.txt", "src/App.cpp"};
            })
            .desc("Open a project file")
            .executes([&](const crux::CommandContext& ctx) {
                app.print("Opening " + ctx.get_string("file"));
            })));

    // 5. External executable binding (no shell, timeout & process-tree cleanup)
    app.bind({"sys", "info"}, {"uname", "-srm"}, "Show OS/kernel info", /*allow_args=*/false);

    return app.run();
}
```

## API Reference

### Pre-Run Configuration (call before `app.run()`)

| Method | Description |
| :--- | :--- |
| `set_banner(text)` | Set startup 3D ASCII banner text. |
| `set_log_file(path)` / `logger().set_min_level(lvl)` | Configure async rotating log file (`0600` / symlink-safe). |
| `set_history_file(path)` | Enable atomic history persistence. |
| `command(pattern, desc, handler)` / `register_command(...)` | Register a declarative command (`register_command` returns `bool` + `error_out`). |
| `bind_native(CommandBuilder)` | Register low-level command trees with custom `Suggester`s. |
| `bind(path, exec_argv, desc, allow_args, end_of_options)` | Bind an external process with streaming stdout/stderr and process-tree kill on timeout. |
| `disable_builtin(name, &err)` | Remove a built-in (`clear`, `help`, `log`, `history`, `quit`) before `run()`. |
| `set_interrupt_handler(fn, &err)` / `bind_key(spec, fn, &err)` | Custom `Ctrl+C` and hotkey hooks (`esc`, `ctrl+a..z` except `ctrl+c`, `f1..f12`). |
| `add_plugin(std::unique_ptr<UiPlugin>)` / `clear_plugins()` | Register custom FTXUI `Hero` / `Corner` / `Drawer` UI plugins. |

### Thread-Safe Runtime Methods

| Method | Description |
| :--- | :--- |
| `print(line)` / `print_error(line)` | Print plain or red error lines (auto-splits `\n`). |
| `print_styled(markup)` | Print inline-styled text (`[green bold]OK[/]`, `[[` escapes `[`). |
| `print_table(headers, rows)` | Print display-width-aligned Unicode table (max 32 cols, 500 rows, 256B/cell). |
| `clear_console()` | Clear console output. |
| `logger().debug/info/warn/error(src, msg)` | Thread-safe structured logging (decoupled from console output). |
| `set_status(k, v)` / `clear_status(k)` | Update or clear status badges. |
| `set_progress(label, ratio, detail)` / `clear_progress()` | Update or hide native FTXUI progress gauge. |
| `stop()` | Thread-safe, idempotent graceful shutdown (not async-signal-safe). |

### Interactive Blocking Methods (call from command handlers ONLY)

- `app.prompt(title, placeholder, secret=false) -> std::optional<std::string>`
- `app.prompt_secret(title, placeholder) -> std::optional<std::string>`
- `app.pick(title, items) -> std::optional<std::size_t>`

## Styled Markup Syntax

- **Colors**: `default`, `red`, `green`, `yellow`, `blue`, `cyan`, `magenta`, `white`, `gray`
- **Styles**: `bold`, `dim`, `underline` (combinable, e.g. `[yellow underline]warn[/]`)
- **Close**: `[/]`; **Escape `[`**: `[[`; unrecognized tags like `[INFO]` pass through literally.

## Troubleshooting

- **Slow initial configure**: `FetchContent` clones `FTXUI` and `spdlog` on the first run (`GIT_SHALLOW TRUE`). Subsequent builds reuse `_deps/`.
- **MSVC UTF-8 issues**: `crux_core` compiles with `/utf-8` on MSVC; add `/utf-8` to your executable target if your source files contain UTF-8 literals (CJK/Emoji).

See [examples/cpp/ping.cpp](../examples/cpp/ping.cpp) and [docs/ARCHITECTURE.md](ARCHITECTURE.md).
