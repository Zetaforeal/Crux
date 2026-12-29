<div align="center">

# Crux

**A modern, high-performance TUI application framework.**

[![CI](https://github.com/Zetaforeal/Crux/actions/workflows/ci.yml/badge.svg)](https://github.com/Zetaforeal/Crux/actions/workflows/ci.yml)
[![PyPI](https://img.shields.io/pypi/v/crux-tui?color=blue)](https://pypi.org/project/crux-tui/)
![Platforms](https://img.shields.io/badge/platform-Linux%20%7C%20macOS%20%7C%20Windows-informational)
![C++20](https://img.shields.io/badge/C%2B%2B-20-blue)
![C11 ABI](https://img.shields.io/badge/ABI-C11-green)
![Python](https://img.shields.io/badge/Python-3.8%2B-yellow)
![Go](https://img.shields.io/badge/Go-1.21%2B-00ADD8)
![License](https://img.shields.io/badge/license-MIT-lightgrey)

**English** | [简体中文](README_CN.md)


</div>

---

Crux lets you focus on application logic while the framework handles the interactive TUI, command parsing, live autocomplete, status/progress bar, interactive prompts/pickers, history, and unified logging — natively in **C++20**, or from **C11**, **Python**, and **Go** via a clean shared C ABI (`libcrux.so` / `libcrux.dylib` / `crux.dll`) across **Linux**, **macOS**, and **Windows**.

## Try It in 10 Seconds

No CMake or C++ compiler required — install the self-contained wheel and run a full interactive TUI (with live highlighting, `Tab` fuzzy completion, progress bar, and `F2` log drawer):

```bash
pip install crux-tui
```

```python
import time
import crux

with crux.App("Demo") as app:
    app.set_status("env", "local")

    @app.command("ping [--count: int(1..100)=3] [--msg: string=pong]", "Run a demo ping")
    def on_ping(ctx: crux.Context) -> None:
        n, msg = ctx.get_int("count"), ctx.get_str("msg")
        for i in range(1, n + 1):
            app.set_progress("Pinging", i / n, f"{i}/{n}")
            app.print(f"[{i}/{n}] {msg}")
            app.log(crux.LogLevel.INFO, "ping", f"sent #{i}")
            time.sleep(0.15)
        app.clear_progress()

    app.run()
```

> Try typing `pi` + `Tab`, running `ping --count 5 --msg hello`, or pressing `F2` to toggle the live log drawer.

## Features

- **Brigadier-Style Command Tree** — Declarative pattern registration supporting required positional arguments, optional defaults, range constraints, enums, and arbitrary-order named options (`--flag value`), plus `disable_builtin()` to reclaim built-in names when needed.
- **Live Highlighting & Fuzzy Autocomplete** — Single-pass tokenizer with real-time syntax coloring, precise `^` error pointers, bitmap-pruned DP fuzzy matching, and `Tab` / `↑` / `↓` candidate cycling.
- **Live Status Bar, Progress Gauge & Interactive Prompts** — Thread-safe in-place status badges (`set_status`), native FTXUI progress gauge (`set_progress`), blocking multi-step `prompt` / masked `prompt_secret` (zero history/log leakage), `↑↓` list `pick`, and custom hotkeys (`on_interrupt` / `bind_key`).
- **Fish-Style Command History** — Prefix-aware history navigation with draft preservation, deduplication, `ignorespace`, and atomic `0600` persistence.
- **Unified Async Logging** — Thread-safe `spdlog` rotating file logger paired with an in-memory ring buffer and an `F2` live log drawer, decoupled from standard console output.
- **Plugin-Based TUI & 3D ASCII Banner** — Responsive slot-based UI plugins (`Hero`, `Corner`, `Drawer`) with a zero-dependency 3D block banner that automatically adapts to terminal resizes.
- **Cross-Language C11 ABI** — Clean 30-symbol C11 shared library (`libcrux.so` / `libcrux.dylib` / `crux.dll`) with zero leaked C++ symbols, `crux_abi_version()` / `crux_last_error()`, and zero-dependency **Python `ctypes`** and **Go CGO** bindings.

## Quick Start

### Requirements

- CMake >= 3.20
- C++20 compiler (GCC / Clang / MSVC)
- Python 3.8+ *(optional, for Python bindings)*
- Go 1.21+ *(optional, for Go bindings)*

### Build

```bash
cmake -B build
cmake --build build --target crux example_ping_cpp example_ping_c
```

### Minimal Example (C++20)

```cpp
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

#include "crux/App.hpp"

int main() {
    crux::App app("Ping");
    app.set_log_file("ping_cpp.log");

    app.command(
        "ping [--content: string=pong] [--count: int(1..1000)=1] [--interval: double(0..60)=0.0]",
        "Send pings with optional named parameters",
        [&](const crux::CommandContext& ctx) {
            const std::string& content = ctx.get_string("content");
            const std::int64_t count = ctx.get_int("count");
            const double interval_sec = ctx.get_double("interval");

            for (std::int64_t i = 0; i < count; ++i) {
                if (i > 0 && interval_sec > 0.0) {
                    std::this_thread::sleep_for(std::chrono::duration<double>(interval_sec));
                }
                app.print("[" + std::to_string(i + 1) + "/" + std::to_string(count) + "] " + content);
            }
        });

    return app.run();
}
```

### Minimal Example (Python)

```python
import time
import crux

with crux.App("PingPy") as app:
    app.set_log_file("ping_py.log")

    @app.command(
        "ping [--content: string=pong] [--count: int(1..1000)=1] [--interval: double(0..60)=0.0]",
        "Send pings with optional named parameters",
    )
    def on_ping(ctx: crux.Context) -> None:
        content = ctx.get_str("content")
        count = ctx.get_int("count")
        interval = ctx.get_float("interval")

        for i in range(count):
            if i > 0 and interval > 0.0:
                time.sleep(interval)
            app.print(f"[{i + 1}/{count}] {content}")

    app.run()
```

> Full runnable C++20, C11, Python, and Go examples are available in [examples/](examples/README.md).

## Using Crux in Your Project

### C++20 (CMake `FetchContent`)

```cmake
include(FetchContent)
FetchContent_Declare(
    crux
    GIT_REPOSITORY https://github.com/Zetaforeal/Crux.git
    GIT_TAG        v0.5.0
    GIT_SHALLOW    TRUE
)
set(CRUX_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(crux)

add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE crux_core)
```

*(You can also vendor the repository and use `add_subdirectory(third_party/Crux)` + `target_link_libraries(my_app PRIVATE crux_core)`.)*

### C11 (`libcrux.so` / `libcrux.dylib` / `crux.dll` Shared Library)

Download a pre-built archive (`crux-v0.6.0-{linux-x86_64.tar.gz,macos-arm64.tar.gz,windows-x86_64.zip}`) from [GitHub Releases](https://github.com/Zetaforeal/Crux/releases), or build from source:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target crux
```

Then include `crux/crux_c.h` and link against `libcrux`:

```bash
gcc -std=c11 main.c \
  -I/path/to/crux/include \
  -L/path/to/crux/lib -lcrux \
  -Wl,-rpath,/path/to/crux/lib \
  -o my_app
```

### Python 3 (Pre-Built Wheel, Zero Dependencies)

Install the self-contained wheel from PyPI (bundles `libcrux` for Linux `manylinux_2_28_x86_64`, macOS `arm64`, and Windows `x64` — no CMake or compiler required):

```bash
pip install crux-tui
```

Then import directly:

```python
import crux

with crux.App("MyApp") as app:
    ...
```

*(For local source development without installing the wheel, build target `crux` and set `PYTHONPATH=bindings/python` and `CRUX_LIB=/path/to/libcrux.{so,dylib}`.)*

### Go (CGO, Zero Go Dependencies)

Build `libcrux` (or unpack the C SDK from Releases), then import `github.com/Zetaforeal/Crux/bindings/go` with `CGO_LDFLAGS`:

```bash
CGO_LDFLAGS="-L$PWD/build -Wl,-rpath,$PWD/build" go -C examples/go run .
```

See [examples/go/ping.go](examples/go/ping.go) and [docs/BINDING_SPEC.md](docs/BINDING_SPEC.md).

## Pattern Syntax

| Syntax | Meaning | Example |
| :--- | :--- | :--- |
| `<name: type>` | Required positional argument | `<count: int(1..100)>` |
| `[name: type=default]` | Optional positional argument | `[content: string=pong]` |
| `[--name: type=default]` | Arbitrary-order named option | `[--interval: double(0..60)=0.0]` |
| `<name: a\|b\|c>` | Enum argument | `<lvl: debug\|info\|warn\|error>` |
| `<name...>` | Greedy trailing string | `<args...>` |

Supported scalar types: `int`, `double`, `bool`, `string`, `enum`, and greedy `...`.

## Built-in Commands & Keybindings

| Command / Key | Action |
| :--- | :--- |
| `help` | Auto-generated usage list of all registered commands |
| `clear` | Clear console output |
| `log show` / `log clear` / `log level <lvl>` | Inspect, clear, or filter logs at runtime |
| `history` / `history clear` | Show or clear command history |
| `quit` | Exit the application |
| `Tab` / `Shift+Tab` | Autocomplete and cycle through candidates |
| `↑` / `↓` | Select completion candidates or browse prefix history |
| `F2` | Toggle the live log drawer |


## Performance & Footprint

Measured on Linux x86_64 (`-O3 -DNDEBUG`, single core; reproducible via `-DCRUX_BUILD_BENCHMARKS=ON`):

| Metric | Result |
| :--- | :--- |
| `analyze()` fuzzy DP (1,000-command tree) | **~1.0 μs / op** |
| `execute_command()` named options | **~194 ns / op** (~5.15M ops/s) |
| `Logger::info()` in-memory + sanitize | **~73 ns / op** (~13.7M ops/s) |
| `sanitize_text()` clean fast path | **~2.18 GB/s** |
| Pre-built Python wheel (`crux-tui`, Linux x86_64) | **~464 KB** (bundles `libcrux.so`, 0 Python deps) |
| Runtime peak RSS (`example_ping_cpp`) | **~8.0 MB** |

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for the threading model, ABI isolation, and security invariants.

## License

[MIT](LICENSE)
