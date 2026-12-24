# Contributing to Crux

Thanks for considering contributing to Crux. Keep changes focused, clean, and verifiable.

## AI-Assisted Contributions Policy

**No AI slop.** For core C++20/C11 code (`src/`, `include/`), we welcome carefully verified, human-reviewed AI-assisted code, but we reject bulk-generated, unreviewed, or low-effort PRs submitted just to farm green contribution squares. Before opening a core PR, you must understand every line in your diff, verify it locally, and be able to explain the design decisions during review.

**Exception for New Language Bindings:** Because wrapping Crux's frozen C11 ABI (`include/crux/crux_c.h`) is mechanical, **pure AI-generated or heavily AI-assisted PRs are accepted for new language bindings** (`bindings/<lang>/`), **provided they strictly follow [BINDING_SPEC.md](BINDING_SPEC.md)** — including full ABI coverage, automated tests, a runnable example, green Linux & macOS CI, and all three mandatory audits (Performance, Security & Concurrency, Conciseness).

## Development & Build

Requirements: CMake >= 3.20, a C++20 compiler (GCC or Clang), and Python 3.8+ (optional).

```bash
cmake -B build -DCRUX_BUILD_EXAMPLES=ON
cmake --build build --parallel
```

## Engineering Standards

- **Zero compiler warnings** under `-Wall -Wextra -Wpedantic` (C++20 and strict ISO C11).
- **Memory & UB safety**: test non-trivial changes under AddressSanitizer and UndefinedBehaviorSanitizer (`-fsanitize=address,undefined`).
- **Clean C ABI boundary**: `libcrux.so` must export only `crux_*` C11 symbols — no leaked C++, FTXUI, or spdlog symbols.
- **Minimal, meaningful comments**: explain *why* for non-obvious invariants; avoid tutorial-style comment walls.
- **Keep unrelated files out**: do not commit local logs, build artifacts, or scratch directories.

## Commit & PR Checklist

Use [Conventional Commits](https://www.conventionalcommits.org/) (`feat:`, `fix:`, `docs:`, `refactor:`, `perf:`, `ci:`).

Before submitting a PR:
- [ ] All targets build cleanly (`crux_cli`, `crux`, `example_ping_cpp`, `example_ping_c`).
- [ ] C++, C11, and Python examples run without errors.
- [ ] Any C ABI change in `../include/crux/crux_c.h` is reflected in `src/crux_c.cpp` and `bindings/python/crux.py`.
- [ ] CI passes cleanly.
