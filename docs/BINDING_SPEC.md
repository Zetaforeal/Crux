# Crux Language Binding Specification

This document defines the contract for adding a new language binding (e.g., Rust, Go, Java, Node.js, Zig, C#) on top of Crux's C11 shared library (`libcrux.so` / `libcrux.dylib` / `crux.dll`).

## AI-Generated Binding Policy

Unlike core C++20/C11 changes in `src/` and `include/`, **pure AI-generated or heavily AI-assisted PRs are welcome for new language bindings**, because wrapping a frozen C11 ABI is largely mechanical.

However, acceptance is strictly conditional on **full compliance with this specification**:
- Every requirement in the **FFI Contract** below is met.
- A runnable `ping` example, a language guide (`docs/<LANG>.md` + 1 row in `README.md` / `README_CN.md`), and an automated test suite are included and pass on **Linux, macOS, and Windows CI**.
- All **Three Mandatory Audits** (Performance, Security & Concurrency, Conciseness) have been performed and documented in the PR description.

PRs that skip tests, ignore FFI safety invariants, or dump unverified code will be closed without review.

---

## 1. C11 ABI Surface

All bindings MUST link against the public C11 ABI declared in [`include/crux/crux_c.h`](../include/crux/crux_c.h) (exported symbol whitelist: [`src/crux.map`](../src/crux.map)). Never link against internal C++ symbols.

Reference implementation: [`bindings/python/crux.py`](../bindings/python/crux.py).

A complete binding must cover all **32** exported `crux_*` symbols:

| Category | C11 Symbols |
| :--- | :--- |
| **Diagnostics & Version** | `crux_abi_version`, `crux_last_error` |
| **Lifecycle** | `crux_app_create`, `crux_app_destroy`, `crux_app_run`, `crux_app_stop` |
| **Config & UI** | `crux_app_set_log_file`, `crux_app_set_log_level`, `crux_app_set_history_file`, `crux_app_set_banner`, `crux_app_disable_builtin` |
| **Commands** | `crux_app_command`, `crux_app_command_ex` |
| **Context Getters** | `crux_ctx_has`, `crux_ctx_get_int`, `crux_ctx_get_double`, `crux_ctx_get_bool`, `crux_ctx_get_string` |
| **Output & Logging** | `crux_app_print`, `crux_app_print_error`, `crux_app_print_styled`, `crux_app_print_table`, `crux_app_clear`, `crux_app_log` |
| **Status & Progress** | `crux_app_set_status`, `crux_app_clear_status`, `crux_app_set_progress`, `crux_app_clear_progress` |
| **Interactive & Hotkeys** | `crux_app_prompt`, `crux_app_pick`, `crux_app_on_interrupt`, `crux_app_bind_key` |

### Directory Layout

- Binding source: `bindings/<lang>/`
- Example app: `examples/<lang>/ping.<ext>` (matching [`examples/python/ping.py`](../examples/python/ping.py))
- Language guide: `docs/<LANG>.md` (following [`docs/GO.md`](GO.md) / [`docs/PYTHON.md`](PYTHON.md)) + 1 table row each in [`README.md`](../README.md) and [`README_CN.md`](../README_CN.md)
- Automated tests: `tests/test_<lang>_binding.<ext>` (or integrated into `bindings/<lang>/` and invoked from CI)

---

## 2. FFI Safety & Correctness Contract

Every binding MUST enforce the following invariants:

1. **Exception / Panic Isolation Across `extern "C"`**
   - Unwinding a host-language exception or panic across the C ABI boundary (`crux_cmd_cb`, `crux_interrupt_cb`, `crux_key_cb`, or `crux_user_data_dtor`) is **undefined behavior**.
   - Catch all throwables/panics inside the FFI trampoline, report them safely (e.g., via `crux_app_print_error` or stderr), and return normally to C.

2. **`Context` Lifetime & Borrowed String Safety**
   - `const crux_ctx_t*` and any `const char*` returned by `crux_ctx_get_string` are **borrowed** and valid **only during the callback invocation**.
   - `crux_last_error()` returns a thread-local borrowed `const char*` (empty string `""` when no error) valid only until the next fallible Crux C API call on the same OS thread. In M:N scheduled runtimes (such as Go), pin the OS thread across a fallible C call and the subsequent `crux_last_error()` read.
   - Immediately copy returned strings into host-owned strings.
   - Prevent use-after-free if user code stores the `Context` object past callback return: either invalidate the handle in a `finally`/RAII guard on callback exit, or enforce non-escaping lifetimes at compile time (e.g., Rust `&Context<'_>`).

3. **Ownership, GC Pinning & `dtor` Semantics**
   - Keep registered callback closures/trampolines rooted/pinned for the lifetime of the `App` so the garbage collector cannot move or collect them while C holds pointers.
   - Avoid reference cycles that prevent cleanup (e.g., hold a weak reference to `App` inside callback wrappers).
   - `crux_app_command_ex`, `crux_app_on_interrupt`, and `crux_app_bind_key` invoke `dtor(user_data)` on `crux_app_destroy` **only if registration returns `true`**. If they return `false`, the binding MUST release `user_data` itself.

4. **Embedded NUL Byte Rejection**
   - C strings are NUL-terminated. Reject any string argument containing `\0` with a clean host-language error instead of silently truncating it.

5. **Thread Safety & Lifecycle Guards**
   - `crux_app_run` blocks the calling thread; `crux_app_stop`, `crux_app_print`, `crux_app_print_error`, `crux_app_print_styled`, `crux_app_print_table`, `crux_app_clear`, `crux_app_log`, `crux_app_set_status`, `crux_app_clear_status`, `crux_app_set_progress`, and `crux_app_clear_progress` are thread-safe and may be called concurrently from background threads while `run()` is active.
   - Guard against double-close, use-after-close, and destroying `App` while `run()` is still executing (defer destruction until `run()` returns, or reject safely).
   - Configuration (`set_log_file`, `set_history_file`, `set_banner`, `disable_builtin`, `command*`, `on_interrupt`, `bind_key`) must only be called before `run()`.
   - `prompt` / `prompt_secret` / `pick` are blocking calls intended for command callbacks (never hotkey/interrupt callbacks) and must synchronize against `close()`/`destroy()` via in-flight tracking.

6. **Safe Library Discovery**
   - Support locating `libcrux.so` / `libcrux.dylib` via an explicit path, `CRUX_LIB_PATH`, or bundled package directory.
   - Reject untrusted symlinks or invalid paths cleanly when loading from bundled directories.

---

## 3. Required Example, Documentation & Automated Tests

### Example (`examples/<lang>/ping.<ext>`)
Must demonstrate:
- Banner & log/history configuration
- Required positional args (`<host: string>`) and optional named options (`[--count: int=4] [--timeout: double=1.0] [--verbose: bool=false]`)
- `print`, `print_error`, `log`, and `stop`

### Documentation (`docs/<LANG>.md` & README)
Must include:
- `docs/<LANG>.md` covering requirements, installation/linking on Linux/macOS/Windows, a minimal runnable example, and how to run the binding's test suite.
- One new row in the **Language Guides** table of both [`README.md`](../README.md) and [`README_CN.md`](../README_CN.md) pointing to `docs/<LANG>.md` and `examples/<lang>/ping.<ext>` (keep full language setup inside `docs/<LANG>.md` rather than expanding the root README).

### Automated Test Suite
Must run headlessly (piped stdin, no TTY required) and verify:
- Full lifecycle: `create` -> configure -> register -> `run` -> `destroy` (plus idempotent close / use-after-close guard)
- All argument types (`int`, `double`, `bool`, `string`, `enum`) and optional named options with defaults
- `Context` invalidation / borrow safety after callback return
- Exception / panic thrown inside a command callback does NOT crash the process
- Embedded `\0` byte in command patterns, arguments, or output is rejected cleanly
- Cross-thread `app.stop()` wakes a blocked non-TTY `app.run()` promptly
- Cross-thread `print` / `log` / `set_status` / `set_progress` calls during `app.run()` do not race or crash
- Interactive `prompt` / `prompt_secret` / `pick` over piped stdin, plus `on_interrupt` and `bind_key` registration & validation
- **CI**: **Linux (`x86_64`)**, **macOS (`arm64`)**, and **Windows (`x64`)** jobs in `.github/workflows/ci.yml` pass with zero warnings.

---

## 4. Three Mandatory Audits (PR Checklist)

Before opening a PR, the contributor (or their AI agent) MUST run and verify all **three audits** on the new binding code, fixing every issue found and briefly summarizing the results in the PR description:

### Audit 1: Performance Audit
- [ ] **O(1) callback dispatch**: no linear scan over registered commands on every invocation (use an integer table/slot or direct function pointer).
- [ ] **Minimal FFI overhead**: avoid redundant allocations, extra copies, or repeated symbol lookups on hot paths (`print`, `log`, `ctx.get_*`).
- [ ] **Zero unnecessary dependencies**: rely on the language's standard FFI/stdlib whenever possible.

### Audit 2: Security & Concurrency Audit
- [ ] **No unwind across FFI**: all exceptions/panics are caught before returning to C (`crux_cmd_cb`, `crux_interrupt_cb`, `crux_key_cb`, and `dtor`).
- [ ] **No UAF / memory leaks**: `Context` cannot outlive the callback; failed `crux_app_command_ex` / `crux_app_on_interrupt` / `crux_app_bind_key` frees `user_data`; no GC premature collection or reference cycles; `prompt` / `pick` cannot race with `close()`.
- [ ] **Input & path safety**: embedded NUL bytes rejected; shared-library loading rejects unexpected symlinks/invalid paths.
- [ ] **Concurrency safety**: calling `stop()`, `print()`, `print_error()`, `clear()`, `log()`, `set_status()`, `clear_status()`, `set_progress()`, or `clear_progress()` from another thread during `run()` is race-free; `close()`/`destroy()` cannot race with an active `run()`.

### Audit 3: Conciseness & Redundancy Audit
- [ ] **Zero AI slop / dead code**: no unused helpers, redundant wrapper layers, speculative abstractions, or commented-out blocks.
- [ ] **Idiomatic, minimal API**: matches the host language's conventions while staying faithful to Crux's concepts.
- [ ] **Signal-rich comments only**: document non-obvious FFI/lifetime invariants; no verbose tutorial-style comments restating the code.
- [ ] **Docs & README synced**: `docs/<LANG>.md` added and linked from one table row in both `README.md` and `README_CN.md`.
