# Crux for Rust

Zero-dependency Rust FFI binding (`bindings/rust`, crate `crux-tui`, library name `crux`) wrapping Crux's **32-symbol** C11 ABI (`libcrux.so` / `libcrux.dylib` / `crux.dll`).

## Requirements

- Rust 1.70+ (Edition 2021)
- Pre-built `libcrux` from [GitHub Releases](https://github.com/Zetaforeal/Crux/releases) or compiled from source

## Using Crux in Your Rust Project

### 1. Add the Dependency in `Cargo.toml`

```toml
[dependencies]
crux-tui = { git = "https://github.com/Zetaforeal/Crux.git", tag = "v0.7.0" }
```

*(In code, import the library as `use crux::{App, Context, LogLevel};`.)*

### 2. Point `CRUX_LIB_DIR` to `libcrux`

Download and unpack the C SDK archive for your OS from [GitHub Releases](https://github.com/Zetaforeal/Crux/releases) (e.g. `./crux-sdk/lib`), or build from source (`cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --target crux --parallel`).

#### Linux / macOS

```bash
CRUX_LIB_DIR="$PWD/crux-sdk/lib" LD_LIBRARY_PATH="$PWD/crux-sdk/lib" DYLD_LIBRARY_PATH="$PWD/crux-sdk/lib" \
  cargo run
```

#### Windows (MSVC `crux.dll` + `crux.lib`)

```powershell
$env:CRUX_LIB_DIR = "$PWD\crux-sdk\lib"
$env:PATH = "$PWD\crux-sdk\lib;$env:PATH"
cargo run
```

*(When building inside the Crux repository itself, if `CRUX_LIB_DIR` is omitted, `build.rs` automatically searches `build/Release` and `build`.)*

## Complete Example

```rust
use std::thread;
use std::time::Duration;

use crux::{App, LogLevel};

fn main() -> crux::Result<()> {
    let app = App::new("Demo")?;
    app.set_banner("Crux Rust Demo")?;
    app.set_log_file("demo.log")?;
    app.set_history_file("demo.history")?;
    app.set_status("env", "local")?;

    let h = app.handle();
    app.command(
        "ping <host: string> [--count: int(1..100)=3] [--interval: double(0..10)=0.1]",
        "Ping a host with progress bar and styled output",
        move |ctx| {
            let host = ctx.get_str("host").unwrap_or_default();
            let count = ctx.get_int("count").unwrap_or(3);
            let interval = ctx.get_float("interval").unwrap_or(0.1);

            for i in 1..=count {
                let _ = h.set_progress("Pinging", i as f64 / count as f64, &format!("{i}/{count}"));
                let _ = h.print_styled(&format!("[green bold]OK[/] [{i}/{count}] reply from [cyan]{host}[/]"));
                let _ = h.log(LogLevel::Info, "ping", &format!("packet {i}/{count}"));
                if i < count && interval > 0.0 {
                    thread::sleep(Duration::from_secs_f64(interval));
                }
            }
            let _ = h.clear_progress();
        },
    )?;

    let h_nodes = app.handle();
    app.command("nodes", "Show cluster table", move |_| {
        let _ = h_nodes.print_table(
            &["Node", "Status", "RTT"],
            &[&["edge-01", "UP", "1.2ms"], &["edge-02", "UP", "3.8ms"]],
        );
    })?;

    let h_login = app.handle();
    app.command("login", "Interactive wizard", move |_| {
        let Some(user) = h_login.prompt("Username", "alice").ok().flatten() else {
            let _ = h_login.print_error("Cancelled.");
            return;
        };
        let token = h_login.prompt_secret("API Token", "").ok().flatten();
        let role = h_login.pick("Select role", &["viewer", "editor", "admin"]).ok().flatten();
        let _ = h_login.print_styled(&format!(
            "[green]Signed in[/] as [bold]{user}[/] (role={role:?}, token={}B)",
            token.map_or(0, |t| t.len())
        ));
    })?;

    app.run()?;
    Ok(())
}
```

## API Reference

### Top-Level & `Context<'a>`

| Symbol | Description |
| :--- | :--- |
| `crux::abi_version() -> (u8, u8, u8)` | Runtime native C ABI version. |
| `crux::last_error() -> String` | Thread-local error message from the last fallible C call. |
| `ctx.has(name) -> bool` | Check if argument exists. |
| `ctx.get_int(name) -> Option<i64>` | Read integer argument. |
| `ctx.get_float(name) -> Option<f64>` | Read floating-point argument. |
| `ctx.get_bool(name) -> Option<bool>` | Read boolean argument. |
| `ctx.get_str(name) -> Option<String>` | Read string/enum/greedy argument (copied to owned `String`). |

### Pre-Run Configuration on `App` (call before `app.run()`)

- `App::new(name)` / `app.handle() -> AppHandle`
- `set_banner(text)` / `set_log_file(path)` / `set_log_level(level)` / `set_history_file(path)`
- `disable_builtin(name)` (`"clear"`, `"help"`, `"log"`, `"history"`, `"quit"`)
- `command(pattern, desc, callback)`
- `on_interrupt(callback)` / `clear_interrupt_handler()` / `bind_key(key_spec, callback)`

### Thread-Safe Runtime Methods (`AppHandle: Clone + Send + Sync`, also forwarded on `App`)

- `print(line)` / `print_error(line)` / `print_styled(markup)` / `print_table(headers, rows)` / `clear()`
- `log(level, source, message)` (`LogLevel::{Debug, Info, Warn, Error}`)
- `set_status(key, value)` / `clear_status(key)` / `set_progress(label, ratio, detail)` / `clear_progress()`
- `stop()` / `close()`

### Interactive Blocking Methods (call from command callbacks ONLY)

- `prompt(title, placeholder) -> Result<Option<String>>`
- `prompt_secret(title, placeholder) -> Result<Option<String>>` (stack buffer wiped via `write_volatile` on drop)
- `pick(title, items) -> Result<Option<usize>>`

## Styled Markup Syntax

- **Colors**: `default`, `red`, `green`, `yellow`, `blue`, `cyan`, `magenta`, `white`, `gray`
- **Styles**: `bold`, `dim`, `underline` (e.g. `[green bold]OK[/]`)
- **Close**: `[/]`; **Escape `[`**: `[[`; unrecognized tags like `[INFO]` pass through literally.

## Ownership, Concurrency & Safety Notes

- **`App` is `Send` and `!Sync`**: pre-run configuration stays single-threaded; clone an `AppHandle` (`Send + Sync`) to call `print*`, `log`, `set_status`, `set_progress`, `prompt`, `pick`, or `stop` from callbacks and background threads.
- **Compile-time `Context<'a>` safety**: Rust's borrow checker statically prevents escaping `Context` past its callback.
- **Panic isolation**: all callbacks (`command`, `on_interrupt`, `bind_key`, and destructors) catch panics with `catch_unwind` before returning across `extern "C"`.
- **Embedded NUL rejection**: any string containing `'\0'` returns `Err(Error::EmbeddedNul)`.

## Running Tests & Clippy

```bash
CRUX_LIB_DIR="$PWD/build" cargo clippy --manifest-path bindings/rust/Cargo.toml --all-targets -- -D warnings
CRUX_LIB_DIR="$PWD/build" cargo test --manifest-path bindings/rust/Cargo.toml
```

## Troubleshooting

- **`cannot find -lcrux` / `LINK : fatal error LNK1181`**: Set `CRUX_LIB_DIR` to the directory containing `libcrux.so` / `libcrux.dylib` / `crux.lib`.
- **Runtime DLL / `.so` not found**: Set `LD_LIBRARY_PATH` (Linux), `DYLD_LIBRARY_PATH` (macOS), or prepend `crux.dll`'s directory to `PATH` (Windows).

See [examples/rust/ping.rs](../examples/rust/ping.rs) and [docs/BINDING_SPEC.md](BINDING_SPEC.md).
