# Crux Architecture

Crux is a C++20 interactive TUI command-console framework designed around a strict separation between **application logic**, **command parsing**, **unified logging**, and **UI rendering**, exposed across languages through an 18-symbol C11 ABI.

## 1. Layered Overview

```text
+-----------------------------------------------------------------------+
|  Language Bindings:  C++20 API  |  C11 (crux_c.h)  |  Python (ctypes) |
+-----------------------------------------------------------------------+
                                   |
                         [ libcrux.so / .dylib ]
                 (18 exported crux_* symbols, zero C++ leaks)
                                   |
+-----------------------------------------------------------------------+
|                             crux::App                                 |
|  Lifecycle (CAS run guard) | Protected Built-ins | ConsoleSink mutex  |
+-------------------+-------------------+-------------------+-----------+
                    |                   |                   |
          +---------+-------+   +-------+--------+   +------+---------+
          |  Command_Tree   |   |     Logger     |   |   Tui & UI     |
          |  & Registry     |   |  (spdlog async |   |   Plugins      |
          |  - Tokenizer    |   |   + ring buf)  |   |  - FTXUI loop  |
          |  - Exact DP     |   |  - 0600 file   |   |  - Banner 3D   |
          |  - Flat Context |   |  - revision()  |   |  - F2 Drawer   |
          +-----------------+   +----------------+   +----------------+
                    |
          +---------+-------+   +----------------+
          | Command_History |   | Process_Runner |
          |  - Prefix nav   |   |  - fork/execvp |
          |  - 0600 atomic  |   |  - setpgid     |
          +-----------------+   +----------------+
```

## 2. Concurrency & Teardown Model

During `App::run()` in TTY mode, up to three threads interact concurrently:

1. **UI / Render Thread** (`ftxui::ScreenInteractive::Loop`):
   - Owns `input`, `cursor`, and `CompletionSession`.
   - Reads `console_lines` under `state_mu`, and checks `Logger::revision()` (lock-free atomic) before copying the latest 8 entries for the `F2` drawer.
   - Coalesces redraw notifications via an atomic `redraw_pending` flag to prevent event-queue storms.
2. **Command Worker Thread** (`run_tui` worker):
   - Drains queued commands sequentially so long-running handlers never freeze the UI.
   - Calls `App::print()` / `App::print_error()` / `App::clear_console()`, which synchronize on `App::sink_mu_`.
3. **Async File Logger Thread** (`spdlog` thread pool):
   - Receives log entries outside `Logger::Impl::mutex` using `overrun_oldest` overflow policy so slow disk I/O never stalls commands or UI rendering.

### UAF-Free Teardown Ordering
`TuiCleanup::~TuiCleanup()` executes before shared `run_tui()` state (`worker`, `cmd_queue`, `console_lines`, `state_mu`, `screen`) destructs:
1. `logger->set_listener(nullptr)` acquires `Logger::Impl::listener_mu`, blocking until any in-flight listener callback completes.
2. Signals `worker_stop = true`, clears `cmd_queue`, and joins `worker`.
3. Calls `restore_console_sinks()` (acquiring `App::sink_mu_`), guaranteeing no background thread can invoke a TUI console sink after `run_tui()` returns.

## 3. Cross-Language C11 ABI & Packaging

- **Symbol Isolation**:
  - Linux: `-fvisibility=hidden -fvisibility-inlines-hidden -Wl,--exclude-libs,ALL -Wl,--gc-sections -Wl,--version-script=src/crux.map` + Full RELRO (`-Wl,-z,relro,-z,now`).
  - macOS: `-fvisibility=hidden -Wl,-exported_symbol,_crux_* -Wl,-dead_strip`.
  - Verified in CI by `scripts/check_abi_symbols.sh` across exported symbol classes (ELF: `T/W/D/B/R/V/u`; Mach-O: `T/D/B/R/S`).
- **Python Zero-Dependency Wheel**:
  - `bindings/python/crux.py` uses a single `_CMD_CB_TYPE` dispatcher per `App` (indexed via `user_data` with `weakref.ref` to avoid reference cycles), invalidates `Context` on callback exit, rejects embedded NUL bytes, and guards re-entrant `close()`/`run()`.
  - `bindings/python/build_wheel.py` packages `crux.py` (as `crux/__init__.py`), `py.typed`, and `libcrux.{so,dylib}` (stripped in Release CI, yielding a ~464 KB Linux x86_64 wheel) into a self-contained PEP 427 wheel using only the Python standard library.

## 4. Key Algorithms & Security Invariants

| Component | Design | Guarantee |
| :--- | :--- | :--- |
| `fuzzy_score` | Lossless window trimming + 2-row rolling DP (stack-allocated, `w <= 256 && m * w <= 4096`, greedy fallback beyond) | Globally optimal alignment under word-boundary / continuity / gap scoring within the DP bound |
| `render_highlighted_input` | 1D scanline over ordered `HighlightSpan`s | $O(\|spans\|)$ scanline pass, $O(1)$ auxiliary space beyond output elements |
| `Process_Runner::emit_lines` | Incremental chunk scan + zero-buffer fast path | $O(\text{total\_bytes})$ worst case, no quadratic rescanning |
| `Process_Runner` isolation | `fork` + `execvp` (no shell), `setpgid(0, 0)`, `SYS_close_range` / FD guard | No shell injection; grandchild process groups killed on timeout |
| `Command_History` & `Logger` | `O_NOFOLLOW \| O_CLOEXEC`, `S_ISREG`, `0600`, `mkostemp` + `rename` | Symlink-safe, private permissions, atomic history persistence |
| `Text_Sanitize` | Span-append fast path + ANSI CSI/OSC + C1 + BiDi + UTF-8 trim | Blocks terminal injection/spoofing without splitting multibyte UTF-8 |
