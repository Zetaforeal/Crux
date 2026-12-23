# Crux Examples

Minimal cross-language `ping` examples demonstrating named option parameters, defaults, range validation, Tab completion, and unified logging across C++, C11, and Python.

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
- **Python 3 (zero-dependency `ctypes` via `libcrux.so`)**:
  ```bash
  python3 examples/python/ping.py
  ```

## Try Inside the TUI

```text
help
ping
ping --count 3 --interval 0.2 --content "hello crux"
ping --<Tab>
```

Press `F2` to toggle the live log drawer, `↑`/`↓` to browse history or completion candidates, `clear` to clear console output, and `quit` to exit.
