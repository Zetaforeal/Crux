# Crux Examples

Minimal cross-language `ping` examples demonstrating named option parameters, defaults, range validation, Tab completion, and unified logging across C++, C11, Python, and Go.

## Build (C++ & C11 & `libcrux.so`)

```bash
cmake -B build -DCRUX_BUILD_EXAMPLES=ON
cmake --build build --target crux example_ping_cpp example_ping_c
```

## Run

- **C++20**:
  ```bash
  ./build/example_ping_cpp
  ```
- **C11 (via `libcrux.so`)**:
  ```bash
  ./build/example_ping_c
  ```
- **Python 3 (pre-built wheel — no CMake required)**:
  ```bash
  # Linux (x86_64)
  pip install https://github.com/Zetaforeal/Crux/releases/download/v0.5.0/crux_tui-0.5.0-py3-none-linux_x86_64.whl
  # macOS (Apple Silicon / arm64)
  pip install https://github.com/Zetaforeal/Crux/releases/download/v0.5.0/crux_tui-0.5.0-py3-none-macosx_11_0_arm64.whl

  python3 examples/python/ping.py
  ```
  *(Or run directly from a source checkout after building target `crux`.)*
- **Go (via `libcrux.so` / `libcrux.dylib`)**:
  ```bash
  CGO_LDFLAGS="-L$PWD/build -Wl,-rpath,$PWD/build" go -C examples/go run .
  ```

## Try Inside the TUI

```text
help
ping
ping --count 3 --interval 0.2 --content "hello crux"
ping --<Tab>
```

Press `F2` to toggle the live log drawer, `↑`/`↓` to browse history or completion candidates, `clear` to clear console output, and `quit` to exit.
