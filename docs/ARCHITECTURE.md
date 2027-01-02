# Crux Architecture

Crux is a C++20 interactive TUI command-console framework designed around a strict separation between **application logic**, **command parsing**, **unified logging**, and **UI rendering**, exposed across languages through a frozen **32-symbol C11 ABI** (`libcrux.so` / `libcrux.dylib` / `crux.dll`) on **Linux**, **macOS**, and **Windows**.

## 1. Layered Overview

```text
+-----------------------------------------------------------------------------------+
| Bindings: C++20 | C11 (crux_c.h) | Python (ctypes) | Go (CGO) | Rust (FFI)       |
+-----------------------------------------------------------------------------------+
                                        |
                      [ libcrux.so / libcrux.dylib / crux.dll ]
                      (32 exported crux_* symbols, zero C++ leaks)
                                      |
+-----------------------------------------------------------------------------+
|                                 crux::App                                   |
|  Lifecycle (CAS run guard) | Protected Built-ins | Status/Progress | Sinks  |
+-------------------+-------------------+-------------------+-----------------+
                    |                   |                   |
          +---------+-------+   +-------+--------+   +------+---------+
          |  Command_Tree   |   |     Logger     |   |   Tui & UI     |
          |  & Registry     |   |  (spdlog async |   |   Plugins      |
          |  - Tokenizer    |   |   + ring buf)  |   |  - FTXUI loop  |
          |  - Exact DP     |   |  - Symlink/0600|   |  - Banner 3D   |
          |  - Flat Context |   |  - revision()  |   |  - F2 Drawer   |
          +-----------------+   +----------------+   +----------------+
                    |
          +---------+-------+   +-------------------------+
          | Command_History |   |     Process_Runner      |
          |  - Prefix nav   |   | Unix: fork/execvp/pgid  |
          |  - Atomic save  |   | Win32: JobObj/HandleLst |
          +-----------------+   +-------------------------+
```

## 2. Concurrency & Teardown Model

During `App::run()` in TTY mode, up to three threads interact concurrently:

1. **UI / Render Thread** (`ftxui::ScreenInteractive::Loop`):
   - Owns `input`, `cursor`, `CompletionSession`, and active modal (`prompt` / `prompt_secret` / `pick`).
   - Reads `console_lines` under `state_mu`, checks `Logger::revision()` and `App::status_revision()` (lock-free atomics) before snapshotting logs or status/progress bar state.
   - Coalesces redraw notifications via an atomic `redraw_pending` flag to prevent event-queue storms.
2. **Command Worker Thread** (`run_tui` worker):
   - Drains queued commands sequentially so long-running handlers never freeze the UI.
   - Calls `App::print()` / `App::print_error()` / `App::clear_console()` (synchronized on `App::sink_mu_`) and blocking `App::prompt()` / `App::pick()` (synchronized with the UI thread via condition variable).
3. **Async File Logger Thread** (`spdlog` thread pool):
   - Receives log entries outside `Logger::Impl::mutex` using `overrun_oldest` overflow policy so slow disk I/O never stalls commands or UI rendering.

### UAF-Free Teardown Ordering
`TuiCleanup::~TuiCleanup()` executes before shared `run_tui()` state (`worker`, `cmd_queue`, `console_lines`, `state_mu`, `screen`) destructs:
1. Clears stop, status-notify, and interactive (`prompt`/`pick`) callbacks and cancels any blocked interactive prompt so `worker` wakes up promptly.
2. `logger->set_listener(nullptr)` acquires `Logger::Impl::listener_mu`, blocking until any in-flight listener callback completes.
3. Signals `worker_stop = true`, clears `cmd_queue`, and joins `worker`.
4. Calls `restore_console_sinks()` (acquiring `App::sink_mu_`), guaranteeing no background thread can invoke a TUI console sink after `run_tui()` returns.

## 3. Cross-Language C11 ABI & Packaging

- **Symbol Isolation (32 `crux_*` symbols)**:
  - **Linux**: `-fvisibility=hidden -fvisibility-inlines-hidden -Wl,--exclude-libs,ALL -Wl,--gc-sections -Wl,--version-script=src/crux.map` + Full RELRO (`-Wl,-z,relro,-z,now`). Release wheels build in `manylinux_2_28_x86_64` with `-static-libstdc++ -static-libgcc`, leaving only `libc.so.6` and `libm.so.6`.
  - **macOS**: `-fvisibility=hidden -Wl,-exported_symbol,_crux_* -Wl,-dead_strip`.
  - **Windows**: MSVC `x64` DLL with explicit export whitelist [`src/crux.def`](../src/crux.def), plus MinGW `libcrux.dll.a` import library generated via `dlltool` for Go CGO.
  - Verified in CI by `scripts/check_abi_symbols.sh` (Linux/macOS) and a PE export-table verifier (Windows).
- **Python Zero-Dependency Wheel (`crux-tui`)**:
  - `bindings/python/crux.py` uses a single dispatcher per `App` (integer slot index + `weakref.ref` to avoid reference cycles), tracks `_in_flight` / `_close_pending` for blocking `prompt`/`pick`, invalidates `Context` on callback exit, and rejects embedded NUL bytes.
  - `bindings/python/build_wheel.py` packages `crux.py`, `py.typed`, and `libcrux.{so,dylib}` / `crux.dll` into self-contained PEP 427 wheels (`manylinux_2_28_x86_64`, `macosx_11_0_arm64`, `win_amd64`) using only the Python standard library.
- **Go Zero-Dependency CGO Binding (`bindings/go`)**:
  - Pins OS threads (`runtime.LockOSThread`) across fallible C calls and `crux_last_error()`, recovers panics before returning across `extern "C"`, and passes `go test -race` across Linux, macOS, and Windows.
- **Rust Zero-Dependency FFI Binding (`bindings/rust`)**:
  - Uses direct `extern "C"` declarations with `std::panic::catch_unwind` at every callback boundary, borrow-checked `&Context<'_>` lifetimes, and `AtomicBool` / `Mutex` lifecycle guards.

## 4. Key Algorithms & Security Invariants

| Component | Design | Guarantee |
| :--- | :--- | :--- |
| `fuzzy_score` | Lossless window trimming + 2-row rolling DP (stack-allocated, `w <= 256 && m * w <= 4096`, greedy fallback beyond) | Globally optimal alignment under word-boundary / continuity / gap scoring within the DP bound |
| `render_highlighted_input` | 1D scanline over ordered `HighlightSpan`s | $O(\|spans\|)$ scanline pass, $O(1)$ auxiliary space beyond output elements |
| `Process_Runner::emit_lines` | Incremental chunk scan + zero-buffer fast path | $O(\text{total\_bytes})$ worst case, no quadratic rescanning |
| `Process_Runner` isolation | **Unix**: `fork` + `execvp` (no shell), `setpgid(0, 0)`, `SYS_close_range`. **Win32**: `CommandLineToArgvW` quoting, `CREATE_SUSPENDED` + Job Object (`KILL_ON_JOB_CLOSE`), `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`, event-driven output limit termination | No shell/argument injection; no parent handle leaks; grandchild process trees killed on timeout or output overflow |
| `Command_History` & `Logger` | **Unix**: `O_NOFOLLOW \| O_CLOEXEC`, `S_ISREG`, `0600`, `mkostemp` + `rename`. **Win32**: `CreateFileW` + `FILE_FLAG_OPEN_REPARSE_POINT` + `FILE_TYPE_DISK`, `CREATE_NEW` + `FlushFileBuffers` + `MoveFileExW`, `SPDLOG_WCHAR_FILENAMES` | Symlink/reparse-point safe, private permissions, atomic history persistence |
| `Text_Sanitize` | Span-append fast path + ANSI CSI/OSC + C1 + BiDi + UTF-8 trim + `wipe_string` (`volatile` wipe to `capacity()`) | Blocks terminal injection/spoofing without splitting multibyte UTF-8; wipes secrets including SSO buffer |
