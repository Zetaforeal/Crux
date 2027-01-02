# Crux for Rust

Zero-dependency Rust FFI binding (`bindings/rust`, crate `crux-tui`) wrapping Crux's 30-symbol C11 ABI (`libcrux.so` / `libcrux.dylib` / `crux.dll`).

## Requirements

- Rust 1.70+ (Edition 2021)
- Pre-built `libcrux` from [GitHub Releases](https://github.com/Zetaforeal/Crux/releases) or compiled from source

## Building & Linking

### Linux / macOS

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target crux --parallel

CRUX_LIB_DIR="$PWD/build" LD_LIBRARY_PATH="$PWD/build" DYLD_LIBRARY_PATH="$PWD/build" \
  cargo run --manifest-path examples/rust/Cargo.toml
```

### Windows (MSVC `crux.dll` + `crux.lib`)

```powershell
cmake -B build -A x64
cmake --build build --config Release --target crux --parallel

$env:CRUX_LIB_DIR = "$PWD\build\Release"
$env:PATH = "$PWD\build\Release;$env:PATH"
cargo run --manifest-path examples/rust/Cargo.toml
```

*(If `CRUX_LIB_DIR` is omitted, `build.rs` automatically searches `build/Release` and `build` relative to the repository root.)*

## Minimal Example

```rust
use crux::{App, LogLevel};

fn main() -> crux::Result<()> {
    let app = App::new("Demo")?;
    app.set_status("env", "local")?;

    let h = app.handle();
    app.command("ping [--count: int(1..100)=3] [--msg: string=pong]", "Run ping", move |ctx| {
        let n = ctx.get_int("count").unwrap_or(3);
        let msg = ctx.get_str("msg").unwrap_or_else(|| "pong".into());
        for i in 1..=n {
            let _ = h.set_progress("Pinging", i as f64 / n as f64, &format!("{i}/{n}"));
            let _ = h.print(&format!("[{i}/{n}] {msg}"));
            let _ = h.log(LogLevel::Info, "ping", &format!("sent #{i}"));
        }
        let _ = h.clear_progress();
    })?;

    app.run()?;
    Ok(())
}
```

## Running Tests & Clippy

```bash
CRUX_LIB_DIR="$PWD/build" cargo clippy --manifest-path bindings/rust/Cargo.toml --all-targets -- -D warnings
CRUX_LIB_DIR="$PWD/build" cargo test --manifest-path bindings/rust/Cargo.toml
```

See [examples/rust/ping.rs](../examples/rust/ping.rs) and [docs/BINDING_SPEC.md](BINDING_SPEC.md).
