# Crux for Python 3

Zero-dependency `ctypes` binding backed by the pre-built native `libcrux` shared library.

## Installation

### From PyPI (Recommended)

Pre-built self-contained wheels are published for Linux (`manylinux_2_28_x86_64`), macOS (`arm64`), and Windows (`x64`) — no CMake or compiler needed:

```bash
pip install crux-tui
```

### Local Source Development

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target crux --parallel
PYTHONPATH=bindings/python CRUX_LIB="$PWD/build/libcrux.so" python3 examples/python/ping.py
```

*(On macOS use `libcrux.dylib`; on Windows use `build\Release\crux.dll`.)*

## Usage

```python
import time
import crux

with crux.App("Demo") as app:
    app.set_log_file("demo.log")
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

    @app.command("login", "Interactive wizard example")
    def on_login(_ctx: crux.Context) -> None:
        user = app.prompt("Username", "alice")
        token = app.prompt_secret("Token")
        role = app.pick("Select role", ["viewer", "editor", "admin"])
        app.print(f"user={user}, token_len={len(token or '')}, role_idx={role}")

    app.run()
```

## Key APIs

- `crux.abi_version() -> tuple[int, int, int]` — query native C ABI version.
- `app.command(pattern, desc)` — decorator or direct registration; raises `ValueError` with diagnostic details on invalid patterns or conflicts.
- `app.set_status(k, v)` / `app.clear_status(k="")` / `app.set_progress(label, ratio, detail="")` / `app.clear_progress()`.
- `app.prompt(title, placeholder="")` / `app.prompt_secret(title, placeholder="")` / `app.pick(title, items)`.
- `app.on_interrupt(fn)` / `app.bind_key(key_spec, fn)` / `app.disable_builtin(name)` / `app.stop()`.

See [examples/python/ping.py](../examples/python/ping.py) for a full example.
