# Crux for Python 3

Zero-dependency `ctypes` binding backed by the native `libcrux` shared library (`libcrux.so` / `libcrux.dylib` / `crux.dll`).

## Requirements

- Python 3.8+
- No CMake or C++ compiler required when installing from PyPI

## Installation

### From PyPI (Recommended)

Self-contained wheels bundle `libcrux` for Linux (`manylinux_2_28_x86_64`), macOS (`arm64`), and Windows (`x64`):

```bash
pip install crux-tui
```

*(On Ubuntu 24.04 / Debian 12+ with PEP 668, install inside a virtual environment: `python3 -m venv .venv && .venv/bin/pip install crux-tui`.)*

### Local Source Development

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target crux --parallel
PYTHONPATH=bindings/python CRUX_LIB="$PWD/build/libcrux.so" python3 examples/python/ping.py
```

*(On macOS use `libcrux.dylib`; on Windows use `build\Release\crux.dll`.)*

## Complete Example

```python
import time
import crux

with crux.App("Demo") as app:
    app.set_banner("Crux Python Demo")
    app.set_log_file("demo.log")
    app.set_history_file("demo.history")
    app.set_status("env", "local")

    @app.command(
        "ping <host: string> [--count: int(1..100)=3] [--interval: double(0..10)=0.1]",
        "Ping a host with progress bar and styled output",
    )
    def on_ping(ctx: crux.Context) -> None:
        host = ctx.get_str("host")
        count = ctx.get_int("count")
        interval = ctx.get_float("interval")

        app.print_styled(f"[cyan bold]Target:[/] {host} ([yellow]{count}[/] packets)")
        for i in range(1, count + 1):
            app.set_progress("Pinging", i / count, f"{i}/{count}")
            app.print_styled(f"[green bold]OK[/] [{i}/{count}] reply from [cyan]{host}[/]")
            app.log(crux.LogLevel.INFO, "ping", f"packet {i}/{count} ok")
            if i < count and interval > 0:
                time.sleep(interval)
        app.clear_progress()

    @app.command("nodes", "Display a Unicode table")
    def on_nodes(_ctx: crux.Context) -> None:
        app.print_table(
            ["Node", "Region", "Status", "RTT"],
            [
                ["edge-01", "us-east", "UP", "1.2ms"],
                ["edge-02", "ap-east", "UP", "3.8ms"],
            ],
        )

    @app.command("login", "Interactive prompt, secret prompt, and picker")
    def on_login(_ctx: crux.Context) -> None:
        user = app.prompt("Username", "alice")
        if user is None:
            app.print_error("Cancelled.")
            return
        token = app.prompt_secret("API Token")
        role_idx = app.pick("Select role", ["viewer", "editor", "admin"])
        app.print_styled(f"[green]Signed in[/] as [bold]{user}[/] (role={role_idx}, token_len={len(token or '')})")

    app.on_interrupt(lambda: (app.print_styled("[yellow]Press quit to exit.[/]"), True)[1])
    app.bind_key("ctrl+k", lambda: app.clear())

    raise SystemExit(app.run())
```

## API Reference

### Top-Level & Context

| Symbol | Description |
| :--- | :--- |
| `crux.abi_version() -> tuple[int, int, int]` | Runtime native C ABI version (e.g. `(0, 6, 0)`). |
| `crux.LogLevel` | `DEBUG`, `INFO`, `WARN`, `ERROR`. |
| `ctx.has(name) -> bool` | Check if an argument is present. |
| `ctx.get_int(name) -> int` | Read an integer argument. |
| `ctx.get_float(name) -> float` | Read a floating-point argument. |
| `ctx.get_bool(name) -> bool` | Read a boolean argument. |
| `ctx.get_str(name) -> str` | Read a string/enum/greedy argument. |

### Pre-Run Configuration (call before `app.run()`)

| Method | Description |
| :--- | :--- |
| `App(name, lib_path=None)` | Create an app (supports `with crux.App(...) as app:`). |
| `set_banner(text)` | Set startup 3D ASCII banner text. |
| `set_log_file(path)` / `set_log_level(level)` | Configure rotating async log file and minimum severity. |
| `set_history_file(path)` | Enable atomic command history persistence. |
| `disable_builtin(name)` | Remove a built-in (`clear`, `help`, `log`, `history`, `quit`) to reclaim its name. |
| `command(pattern, desc, handler=None)` | Register a command (usable as `@app.command(...)` decorator or direct call). |
| `on_interrupt(fn)` | Custom `Ctrl+C` hook; return `True` to stay running, `False` to exit. |
| `bind_key(key_spec, fn)` | Bind `"esc"`, `"ctrl+a"`..`"ctrl+z"` (except `"ctrl+c"`), `"f1"`..`"f12"`. |
| `last_error() -> str` | Last thread-local diagnostic message from `libcrux`. |

### Thread-Safe Runtime Methods (safe from background threads during `run()`)

| Method | Description |
| :--- | :--- |
| `print(line)` / `print_error(line)` | Print plain or red error lines (auto-splits `\n`). |
| `print_styled(markup)` | Print inline-styled text (sanitizes all raw ANSI/control sequences). |
| `print_table(headers, rows)` | Print a display-width-aligned Unicode table (`headers=None` for headerless). |
| `clear()` | Clear console output. |
| `log(level, source, message)` | Emit a structured log entry (visible in `F2` drawer and log file). |
| `set_status(key, value)` / `clear_status(key="")` | Update or remove live status badges (`""` clears all). |
| `set_progress(label, ratio, detail="")` / `clear_progress()` | Update (`ratio` in `[0.0, 1.0]`) or hide the native progress gauge. |
| `stop()` / `close()` | Request graceful exit (idempotent) / release native resources. |

### Interactive Blocking Methods (call from command callbacks ONLY)

| Method | Description |
| :--- | :--- |
| `prompt(title, placeholder="") -> Optional[str]` | Blocking text prompt (`None` on `Esc`/`Ctrl+C`/EOF). |
| `prompt_secret(title, placeholder="") -> Optional[str]` | Masked password prompt (never logged or saved to history; buffer wiped). |
| `pick(title, items) -> Optional[int]` | `↑↓` list picker returning 0-based index or `None` on cancel. |

## Styled Markup & Table Rules

- **Colors**: `default`, `red`, `green`, `yellow`, `blue`, `cyan`, `magenta`, `white`, `gray`
- **Styles**: `bold`, `dim`, `underline` (combinable, e.g. `[green bold]OK[/]`)
- **Close tag**: `[/]` (pops one level; unclosed tags auto-close safely)
- **Literal `[`**: escape with `[[` (unrecognized tags like `[INFO]` or `[1/4]` pass through literally)
- **Table limits**: up to 32 columns, 500 rows, 256 bytes per cell; CJK and Emoji align by terminal display width.

## Lifecycle & Threading Notes

- `ctx` is valid **only** inside its command callback; accessing a saved `Context` afterward raises `RuntimeError`.
- Exceptions raised inside command callbacks are caught and printed safely without crashing the process.
- Strings containing embedded NUL bytes (`"\x00"`) raise `ValueError`.
- Do not call `prompt()` / `pick()` from `bind_key` or `on_interrupt` callbacks (they are intended for command handlers).
- When stdin/stdout is not a TTY (pipes/CI), `app.run()` automatically falls back to a clean line-oriented REPL.

## Troubleshooting

- **`FileNotFoundError: Could not locate libcrux`**: Install via `pip install crux-tui`, or set `CRUX_LIB=/absolute/path/to/libcrux.{so,dylib}` (or `crux.dll` on Windows).
- **`error: externally-managed-environment` on Ubuntu/Debian**: Create a virtual environment with `python3 -m venv .venv` and use `.venv/bin/pip install crux-tui`.

See [examples/python/ping.py](../examples/python/ping.py) for a full runnable example.
