<div align="center">

# Crux

**Build interactive terminal consoles — without reinventing the TUI.**

![C++20](https://img.shields.io/badge/C%2B%2B-20-blue)
[![PyPI](https://img.shields.io/pypi/v/crux-tui?color=blue)](https://pypi.org/project/crux-tui/)
![Platforms](https://img.shields.io/badge/platform-Linux%20%7C%20macOS%20%7C%20Windows-informational)
![License](https://img.shields.io/badge/license-MIT-lightgrey)

**English** | [简体中文](README_CN.md)

</div>

---

<div align="center">
  <img src="assets/demo.gif" alt="Crux Demo" width="100%">
</div>

Crux is a high-performance, batteries-included **interactive command-console framework** written in C++20, exposed natively to **C++20** and via a clean 30-symbol C11 ABI (`libcrux.so` / `libcrux.dylib` / `crux.dll`) to **C11**, **Python**, and **Go** across **Linux**, **macOS**, and **Windows**.

## Why Crux?

Building a polished interactive CLI tool usually means wiring up command parsing, fuzzy autocomplete, syntax highlighting, command history, a live status/progress bar, interactive prompts, and a separate log view that doesn't clobber user input.

Crux handles the entire interactive console layer for you:

- **Register commands declaratively** — describe arguments, types, ranges, enums, and `--flags` in a single pattern string.
- **Keep output, logs, and input cleanly separated** — background threads can `print()`, update progress bars, and emit structured logs without corrupting the prompt.
- **One native core, multiple languages** — zero-dependency Python (`ctypes`) and Go (`cgo`) bindings share the exact same C++20 engine.

## Quick Start (10 Seconds)

install the pre-built wheel (bundles `libcrux` for Linux `manylinux_2_28_x86_64`, macOS `arm64`, and Windows `x64`):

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

- **Declarative Command Tree** — Brigadier-style pattern registration supporting required/optional positional arguments, numeric ranges, enums, arbitrary-order `--options`, and `disable_builtin()` to reclaim built-in names.
- **Live Highlighting & Fuzzy Autocomplete** — Single-pass tokenizer with real-time syntax coloring, `^` error pointers, bitmap-pruned DP fuzzy matching, and `Tab` / `↑` / `↓` candidate cycling.
- **Status Bar, Progress Gauge & Interactive Prompts** — Thread-safe `set_status`, native `set_progress` gauge, multi-step `prompt` / masked `prompt_secret` (never logged or saved to history), `↑↓` list `pick`, and custom hotkeys (`on_interrupt` / `bind_key`).
- **Fish-Style Command History** — Prefix-aware navigation, draft preservation, deduplication, `ignorespace` privacy filtering, and atomic persistence.
- **Async Unified Logging** — Thread-safe rotating file logger paired with an in-memory ring buffer and an `F2` live log drawer, decoupled from standard console output.
- **Strict Cross-Language C11 ABI** — Exactly 30 exported `crux_*` symbols, zero leaked C++ symbols, `crux_abi_version()` / `crux_last_error()`, and zero-dependency Python & Go bindings.

## Language Guides

| Language | Guide | Example |
| :--- | :--- | :--- |
| **Python 3** | [docs/PYTHON.md](docs/PYTHON.md) | [examples/python/ping.py](examples/python/ping.py) |
| **C++20** | [docs/CPP.md](docs/CPP.md) | [examples/cpp/ping.cpp](examples/cpp/ping.cpp) |
| **C11** | [docs/C11.md](docs/C11.md) | [examples/c/ping.c](examples/c/ping.c) |
| **Go (CGO)** | [docs/GO.md](docs/GO.md) | [examples/go/ping.go](examples/go/ping.go) |

> Want to add another language (Rust, Node.js, Zig, etc.)? See [docs/BINDING_SPEC.md](docs/BINDING_SPEC.md) for the 30-symbol C ABI contract.

## Reference

### Pattern Syntax

| Syntax | Meaning | Example |
| :--- | :--- | :--- |
| `<name: type>` | Required positional argument | `<count: int(1..100)>` |
| `[name: type=default]` | Optional positional argument | `[content: string=pong]` |
| `[--name: type=default]` | Arbitrary-order named option | `[--interval: double(0..60)=0.0]` |
| `<name: a\|b\|c>` | Enum argument | `<lvl: debug\|info\|warn\|error>` |
| `<name...>` | Greedy trailing string | `<args...>` |

Supported scalar types: `int`, `double`, `bool`, `string`, `enum`, and greedy `...`.

### Built-in Commands & Keybindings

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
| Pre-built Python wheel (`crux-tui`) | **~464 KB** (bundles `libcrux`, 0 Python deps) |
| Runtime peak RSS (`example_ping_cpp`) | **~8.0 MB** |

## Documentation & Contributing

- [Architecture & Threading Model](docs/ARCHITECTURE.md) — internal pipeline, ABI isolation, and security invariants.
- [Language Binding Specification](docs/BINDING_SPEC.md) — want Crux in Rust, Node.js, Zig, or another language? Follow the 30-symbol contract to add a new binding.
- [Contributing Guide](docs/CONTRIBUTING.md) — local build, test suites (CTest, ASan/UBSan, Go `-race`), and PR checklist.

## Acknowledgments

Built on top of [FTXUI](https://github.com/ArthurSonzogni/FTXUI) for terminal rendering and [spdlog](https://github.com/gabime/spdlog) for asynchronous rotating file logging.

## License

[MIT](LICENSE)
