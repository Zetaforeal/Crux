"""Zero-dependency Python binding for Crux via ctypes (libcrux)."""

from __future__ import annotations

import ctypes
import functools
import os
import sys
import threading
import weakref
from enum import IntEnum
from pathlib import Path
from typing import Callable, Optional, Sequence


class LogLevel(IntEnum):
    DEBUG = 0
    INFO = 1
    WARN = 2
    ERROR = 3


_CMD_CB_TYPE = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_void_p)
_INTERRUPT_CB_TYPE = ctypes.CFUNCTYPE(ctypes.c_bool, ctypes.c_void_p)
_KEY_CB_TYPE = ctypes.CFUNCTYPE(None, ctypes.c_void_p)


def _encode_cstr(value: str) -> bytes:
    if "\x00" in value:
        raise ValueError("Embedded NUL byte is not allowed in C strings")
    return value.encode("utf-8")


def _lib_filenames() -> tuple[str, ...]:
    if sys.platform == "win32":
        return ("crux.dll", "libcrux.dll")
    if sys.platform == "darwin":
        return ("libcrux.dylib",)
    return ("libcrux.so",)


def _bind_symbols(lib: ctypes.CDLL) -> ctypes.CDLL:
    c_void_p = ctypes.c_void_p
    c_char_p = ctypes.c_char_p
    c_bool = ctypes.c_bool
    c_int = ctypes.c_int
    c_int64 = ctypes.c_int64
    c_uint32 = ctypes.c_uint32
    c_double = ctypes.c_double
    c_size_t = ctypes.c_size_t

    specs = (
        ("crux_abi_version", [], c_uint32),
        ("crux_last_error", [], c_char_p),
        ("crux_app_create", [c_char_p], c_void_p),
        ("crux_app_destroy", [c_void_p], None),
        ("crux_app_run", [c_void_p], c_int),
        ("crux_app_stop", [c_void_p], None),
        ("crux_app_set_log_file", [c_void_p, c_char_p], c_bool),
        ("crux_app_set_log_level", [c_void_p, c_int], None),
        ("crux_app_set_history_file", [c_void_p, c_char_p], c_bool),
        ("crux_app_set_banner", [c_void_p, c_char_p], c_bool),
        ("crux_app_disable_builtin", [c_void_p, c_char_p], c_bool),
        ("crux_app_command", [c_void_p, c_char_p, c_char_p, _CMD_CB_TYPE, c_void_p], c_bool),
        ("crux_ctx_has", [c_void_p, c_char_p], c_bool),
        ("crux_ctx_get_int", [c_void_p, c_char_p, ctypes.POINTER(c_int64)], c_bool),
        ("crux_ctx_get_double", [c_void_p, c_char_p, ctypes.POINTER(c_double)], c_bool),
        ("crux_ctx_get_bool", [c_void_p, c_char_p, ctypes.POINTER(c_bool)], c_bool),
        ("crux_ctx_get_string", [c_void_p, c_char_p], c_char_p),
        ("crux_app_print", [c_void_p, c_char_p], None),
        ("crux_app_print_error", [c_void_p, c_char_p], None),
        ("crux_app_print_styled", [c_void_p, c_char_p], None),
        (
            "crux_app_print_table",
            [c_void_p, ctypes.POINTER(c_char_p), c_size_t, ctypes.POINTER(c_char_p), c_size_t],
            None,
        ),
        ("crux_app_clear", [c_void_p], None),
        ("crux_app_log", [c_void_p, c_int, c_char_p, c_char_p], None),
        ("crux_app_set_status", [c_void_p, c_char_p, c_char_p], None),
        ("crux_app_clear_status", [c_void_p, c_char_p], None),
        ("crux_app_set_progress", [c_void_p, c_char_p, c_double, c_char_p], None),
        ("crux_app_clear_progress", [c_void_p], None),
        ("crux_app_prompt", [c_void_p, c_char_p, c_char_p, c_bool, c_char_p, c_size_t], c_bool),
        ("crux_app_pick", [c_void_p, c_char_p, ctypes.POINTER(c_char_p), c_size_t], c_int),
        ("crux_app_on_interrupt", [c_void_p, _INTERRUPT_CB_TYPE, c_void_p, c_void_p], c_bool),
        ("crux_app_bind_key", [c_void_p, c_char_p, _KEY_CB_TYPE, c_void_p, c_void_p], c_bool),
    )
    for name, argtypes, restype in specs:
        fn = getattr(lib, name)
        fn.argtypes = argtypes
        fn.restype = restype
    return lib


def _open_cdll(path: Path) -> ctypes.CDLL:
    if sys.platform == "win32" and hasattr(os, "add_dll_directory"):
        with os.add_dll_directory(str(path.parent)):
            return _bind_symbols(ctypes.CDLL(str(path)))
    return _bind_symbols(ctypes.CDLL(str(path)))


@functools.lru_cache(maxsize=4)
def _load_library_cached(explicit_path: Optional[str]) -> ctypes.CDLL:
    if explicit_path:
        path = Path(explicit_path)
        if not path.is_file():
            raise FileNotFoundError(f"Crux shared library not found: {path}")
        return _open_cdll(path)

    names = _lib_filenames()
    here = Path(__file__).resolve()

    bundled_dir = here.parent / "_libs"
    search_dirs: list[tuple[Path, bool]] = [(bundled_dir, True)]

    parents = here.parents
    if len(parents) >= 3:
        repo_root = parents[2]
        if (repo_root / "CMakeLists.txt").is_file():
            for rel in ("build", "build/Release", "cmake-build-debug", "cmake-build-release"):
                search_dirs.append((repo_root / rel, False))

    for directory, strict_bundled in search_dirs:
        if not directory.is_dir():
            continue
        resolved_dir = directory.resolve() if strict_bundled else None
        for name in names:
            candidate = directory / name
            if candidate.is_symlink() or not candidate.is_file():
                continue
            if strict_bundled and candidate.resolve().parent != resolved_dir:
                continue
            return _open_cdll(candidate)

    for name in names:
        try:
            return _bind_symbols(ctypes.CDLL(name))
        except OSError:
            pass

    raise FileNotFoundError(
        "Could not locate libcrux shared library. Build target 'crux' first "
        "or set CRUX_LIB=/path/to/libcrux.so."
    )


def _load_library(lib_path: Optional[str] = None) -> ctypes.CDLL:
    env_lib = None if sys.flags.ignore_environment else os.environ.get("CRUX_LIB")
    explicit = lib_path or env_lib or None
    return _load_library_cached(explicit)


def abi_version(*, lib_path: Optional[str] = None) -> tuple[int, int, int]:
    """Return the runtime libcrux ABI version as (major, minor, patch)."""
    packed = int(_load_library(lib_path).crux_abi_version())
    return ((packed >> 16) & 0xFF, (packed >> 8) & 0xFF, packed & 0xFF)


class Context:
    """Read-only view of parsed command arguments (valid during callback only)."""

    __slots__ = ("_lib", "_handle")

    def __init__(self, lib: ctypes.CDLL, handle: int) -> None:
        self._lib = lib
        self._handle: Optional[int] = handle

    def _invalidate(self) -> None:
        self._handle = None

    def _require_valid(self) -> int:
        if not self._handle:
            raise RuntimeError("Context is no longer valid outside its command callback")
        return self._handle

    def has(self, name: str) -> bool:
        return bool(self._lib.crux_ctx_has(self._require_valid(), _encode_cstr(name)))

    def get_int(self, name: str) -> int:
        out = ctypes.c_int64()
        if not self._lib.crux_ctx_get_int(self._require_valid(), _encode_cstr(name), ctypes.byref(out)):
            raise KeyError(f"Missing or non-int argument: {name}")
        return int(out.value)

    def get_float(self, name: str) -> float:
        out = ctypes.c_double()
        if not self._lib.crux_ctx_get_double(self._require_valid(), _encode_cstr(name), ctypes.byref(out)):
            raise KeyError(f"Missing or non-double argument: {name}")
        return float(out.value)

    def get_bool(self, name: str) -> bool:
        out = ctypes.c_bool()
        if not self._lib.crux_ctx_get_bool(self._require_valid(), _encode_cstr(name), ctypes.byref(out)):
            raise KeyError(f"Missing or non-bool argument: {name}")
        return bool(out.value)

    def get_str(self, name: str) -> str:
        raw = self._lib.crux_ctx_get_string(self._require_valid(), _encode_cstr(name))
        if raw is None:
            raise KeyError(f"Missing or non-string argument: {name}")
        return raw.decode("utf-8", errors="replace")


class App:
    """Crux TUI application host backed by libcrux."""

    __slots__ = (
        "__weakref__",
        "_lib",
        "_handle",
        "_lock",
        "_running",
        "_in_flight",
        "_close_pending",
        "_handlers",
        "_dispatcher",
        "_interrupt_handler",
        "_interrupt_dispatcher",
        "_key_handlers",
        "_key_dispatcher",
    )

    def __init__(self, name: str = "Crux", *, lib_path: Optional[str] = None) -> None:
        self._lib = _load_library(lib_path)
        self._lock = threading.RLock()
        self._running = False
        self._in_flight = 0
        self._close_pending = False
        self._handlers: list[Callable[[Context], None]] = []
        self._interrupt_handler: Optional[Callable[[], bool]] = None
        self._key_handlers: list[Callable[[], None]] = []
        self._handle: Optional[int] = self._lib.crux_app_create(_encode_cstr(name))
        if not self._handle:
            detail = self.last_error()
            msg = "Failed to create Crux app"
            if detail:
                msg = f"{msg} ({detail})"
            raise RuntimeError(msg)

        app_ref = weakref.ref(self)

        def dispatch(ctx_ptr: int, user_data: int) -> None:
            app = app_ref()
            if app is None:
                return
            idx = int(user_data or 0)
            if idx < 0 or idx >= len(app._handlers):
                return
            ctx = Context(app._lib, ctx_ptr)
            try:
                app._handlers[idx](ctx)
            except BaseException as exc:  # noqa: BLE001
                try:
                    msg = str(exc).replace("\x00", "")
                    app.print_error(f"Command failed: {msg}")
                    app.log_error("python", f"Unhandled exception: {msg}")
                except BaseException:  # noqa: BLE001
                    pass
            finally:
                ctx._invalidate()

        self._dispatcher = _CMD_CB_TYPE(dispatch)

        def dispatch_interrupt(_user_data: int) -> bool:
            app = app_ref()
            if app is None or app._interrupt_handler is None:
                return False
            try:
                return bool(app._interrupt_handler())
            except BaseException as exc:  # noqa: BLE001
                try:
                    msg = str(exc).replace("\x00", "")
                    app.print_error(f"Interrupt handler failed: {msg}")
                except BaseException:  # noqa: BLE001
                    pass
                return False

        def dispatch_key(user_data: int) -> None:
            app = app_ref()
            if app is None:
                return
            idx = int(user_data or 0)
            if idx < 0 or idx >= len(app._key_handlers):
                return
            try:
                app._key_handlers[idx]()
            except BaseException as exc:  # noqa: BLE001
                try:
                    msg = str(exc).replace("\x00", "")
                    app.print_error(f"Key handler failed: {msg}")
                except BaseException:  # noqa: BLE001
                    pass

        self._interrupt_dispatcher = _INTERRUPT_CB_TYPE(dispatch_interrupt)
        self._key_dispatcher = _KEY_CB_TYPE(dispatch_key)

    def __enter__(self) -> App:
        return self

    def __exit__(self, *_: object) -> None:
        self.close()

    def __del__(self) -> None:
        try:
            self.close()
        except BaseException:  # noqa: BLE001
            pass

    def close(self) -> None:
        with self._lock:
            if not self._handle:
                return
            if self._running or self._in_flight > 0:
                self._close_pending = True
                return
            handle = self._handle
            self._handle = None
            self._close_pending = False
            self._lib.crux_app_destroy(handle)
            self._handlers.clear()
            self._interrupt_handler = None
            self._key_handlers.clear()

    def _require_open(self) -> int:
        if not self._handle:
            raise RuntimeError("Crux App has already been closed")
        return self._handle

    def last_error(self) -> str:
        """Return the last C ABI error message on the current thread (empty string if none)."""
        raw = self._lib.crux_last_error()
        return raw.decode("utf-8", errors="replace") if raw else ""

    def set_log_file(self, path: str) -> bool:
        with self._lock:
            return bool(self._lib.crux_app_set_log_file(self._require_open(), _encode_cstr(path)))

    def set_log_level(self, level: LogLevel) -> None:
        with self._lock:
            self._lib.crux_app_set_log_level(self._require_open(), int(level))

    def set_history_file(self, path: str) -> bool:
        with self._lock:
            return bool(self._lib.crux_app_set_history_file(self._require_open(), _encode_cstr(path)))

    def set_banner(self, text: str) -> bool:
        with self._lock:
            return bool(self._lib.crux_app_set_banner(self._require_open(), _encode_cstr(text)))

    def disable_builtin(self, name: str) -> None:
        """Remove a built-in command ('clear', 'help', 'log', 'history', 'quit') before run()."""
        name_b = _encode_cstr(name)
        with self._lock:
            if self._close_pending:
                raise RuntimeError("Crux App has already been closed")
            if self._running:
                raise RuntimeError("Cannot disable built-in commands while app is running")
            ok = self._lib.crux_app_disable_builtin(self._require_open(), name_b)
            if not ok:
                detail = self.last_error()
                msg = f"Failed to disable built-in command: {name!r}"
                if detail:
                    msg = f"{msg} ({detail})"
                raise ValueError(msg)

    def command(
        self,
        pattern: str,
        description: str = "",
        handler: Optional[Callable[[Context], None]] = None,
    ):
        """Register a command directly or as a decorator: @app.command('ping', 'desc')."""

        def register(fn: Callable[[Context], None]) -> Callable[[Context], None]:
            pat_b = _encode_cstr(pattern)
            desc_b = _encode_cstr(description)
            with self._lock:
                handle = self._require_open()
                idx = len(self._handlers)
                self._handlers.append(fn)
                ok = self._lib.crux_app_command(
                    handle,
                    pat_b,
                    desc_b,
                    self._dispatcher,
                    ctypes.c_void_p(idx),
                )
                if not ok:
                    detail = self.last_error()
                    self._handlers.pop()
                    msg = f"Failed to register command pattern: {pattern!r}"
                    if detail:
                        msg = f"{msg} ({detail})"
                    raise ValueError(msg)
            return fn

        if handler is not None:
            register(handler)
            return self
        return register

    def print(self, line: str) -> None:
        data = _encode_cstr(line)
        with self._lock:
            self._lib.crux_app_print(self._require_open(), data)

    def print_error(self, line: str) -> None:
        data = _encode_cstr(line)
        with self._lock:
            self._lib.crux_app_print_error(self._require_open(), data)

    def print_styled(self, markup: str) -> None:
        """Print inline-styled text (e.g. '[green bold]OK[/] done')."""
        data = _encode_cstr(markup)
        with self._lock:
            self._lib.crux_app_print_styled(self._require_open(), data)

    def print_table(
        self,
        headers: Optional[Sequence[str]],
        rows: Sequence[Sequence[str]],
    ) -> None:
        """Print a display-width-aligned Unicode table."""
        enc_headers = [_encode_cstr(h) for h in headers] if headers else []
        col_count = len(enc_headers)
        for row in rows:
            if len(row) > col_count:
                col_count = len(row)
        enc_cells: list[bytes] = []
        for row in rows:
            for c in range(col_count):
                enc_cells.append(_encode_cstr(row[c]) if c < len(row) else b"")
        if enc_headers and len(enc_headers) < col_count:
            enc_headers.extend(b"" for _ in range(col_count - len(enc_headers)))
        with self._lock:
            handle = self._require_open()
            if col_count == 0:
                return
            hdr_arr = (ctypes.c_char_p * col_count)(*enc_headers) if enc_headers else None
            cell_arr = (ctypes.c_char_p * len(enc_cells))(*enc_cells) if enc_cells else None
            self._lib.crux_app_print_table(handle, hdr_arr, col_count, cell_arr, len(rows))

    def clear(self) -> None:
        with self._lock:
            self._lib.crux_app_clear(self._require_open())

    def set_status(self, key: str, value: str) -> None:
        key_b = _encode_cstr(key)
        val_b = _encode_cstr(value)
        with self._lock:
            self._lib.crux_app_set_status(self._require_open(), key_b, val_b)

    def clear_status(self, key: str = "") -> None:
        key_b = _encode_cstr(key)
        with self._lock:
            self._lib.crux_app_clear_status(self._require_open(), key_b)

    def set_progress(self, label: str, ratio: float, detail: str = "") -> None:
        label_b = _encode_cstr(label)
        detail_b = _encode_cstr(detail)
        with self._lock:
            self._lib.crux_app_set_progress(self._require_open(), label_b, float(ratio), detail_b)

    def clear_progress(self) -> None:
        with self._lock:
            self._lib.crux_app_clear_progress(self._require_open())

    def prompt(self, title: str, placeholder: str = "", *, secret: bool = False, max_bytes: int = 16384) -> Optional[str]:
        """Prompt the user for a line of input (call from command callbacks)."""
        title_b = _encode_cstr(title)
        ph_b = _encode_cstr(placeholder)
        with self._lock:
            if self._close_pending:
                raise RuntimeError("Crux App has already been closed")
            handle = self._require_open()
            self._in_flight += 1
        buf = ctypes.create_string_buffer(max(2, int(max_bytes)))
        try:
            ok = self._lib.crux_app_prompt(handle, title_b, ph_b, bool(secret), buf, len(buf))
            if not ok:
                return None
            return buf.value.decode("utf-8", errors="replace")
        finally:
            if secret:
                ctypes.memset(buf, 0, len(buf))
            with self._lock:
                self._in_flight -= 1
                if self._close_pending and not self._running and self._in_flight == 0:
                    self.close()

    def prompt_secret(self, title: str, placeholder: str = "", *, max_bytes: int = 16384) -> Optional[str]:
        """Prompt the user for hidden/masked input (never logged or saved to history)."""
        return self.prompt(title, placeholder, secret=True, max_bytes=max_bytes)

    def pick(self, title: str, items: Sequence[str]) -> Optional[int]:
        """Display a selectable list and return the 0-based index, or None if cancelled."""
        title_b = _encode_cstr(title)
        encoded = [_encode_cstr(item) for item in items]
        with self._lock:
            if self._close_pending:
                raise RuntimeError("Crux App has already been closed")
            handle = self._require_open()
            if not encoded:
                return None
            self._in_flight += 1
        arr = (ctypes.c_char_p * len(encoded))(*encoded)
        try:
            idx = self._lib.crux_app_pick(handle, title_b, arr, len(encoded))
            return None if idx < 0 else int(idx)
        finally:
            with self._lock:
                self._in_flight -= 1
                if self._close_pending and not self._running and self._in_flight == 0:
                    self.close()

    def on_interrupt(self, handler: Optional[Callable[[], bool]] = None):
        """Register a Ctrl+C handler returning True to consume or False to exit."""

        def register(fn: Callable[[], bool]) -> Callable[[], bool]:
            with self._lock:
                handle = self._require_open()
                prev = self._interrupt_handler
                self._interrupt_handler = fn
                ok = self._lib.crux_app_on_interrupt(handle, self._interrupt_dispatcher, None, None)
                if not ok:
                    detail = self.last_error()
                    self._interrupt_handler = prev
                    msg = "Failed to register interrupt handler"
                    if detail:
                        msg = f"{msg} ({detail})"
                    raise RuntimeError(msg)
            return fn

        if handler is not None:
            register(handler)
            return self
        return register

    def bind_key(self, key_spec: str, handler: Optional[Callable[[], None]] = None):
        """Bind a custom hotkey ('esc', 'ctrl+a'..'ctrl+z' except 'ctrl+c', 'f1'..'f12')."""

        def register(fn: Callable[[], None]) -> Callable[[], None]:
            spec_b = _encode_cstr(key_spec)
            with self._lock:
                handle = self._require_open()
                idx = len(self._key_handlers)
                self._key_handlers.append(fn)
                ok = self._lib.crux_app_bind_key(
                    handle, spec_b, self._key_dispatcher, ctypes.c_void_p(idx), None
                )
                if not ok:
                    detail = self.last_error()
                    self._key_handlers.pop()
                    msg = f"Failed to bind key: {key_spec!r}"
                    if detail:
                        msg = f"{msg} ({detail})"
                    raise ValueError(msg)
            return fn

        if handler is not None:
            register(handler)
            return self
        return register

    def log(self, level: LogLevel, source: str, message: str) -> None:
        src_b = _encode_cstr(source)
        msg_b = _encode_cstr(message)
        with self._lock:
            self._lib.crux_app_log(self._require_open(), int(level), src_b, msg_b)

    def log_debug(self, source: str, message: str) -> None:
        self.log(LogLevel.DEBUG, source, message)

    def log_info(self, source: str, message: str) -> None:
        self.log(LogLevel.INFO, source, message)

    def log_warn(self, source: str, message: str) -> None:
        self.log(LogLevel.WARN, source, message)

    def log_error(self, source: str, message: str) -> None:
        self.log(LogLevel.ERROR, source, message)

    def stop(self) -> None:
        """Request graceful exit of an active run() loop (thread-safe, idempotent)."""
        with self._lock:
            handle = self._handle
            if handle:
                self._lib.crux_app_stop(handle)

    def run(self) -> int:
        with self._lock:
            handle = self._require_open()
            if self._running:
                raise RuntimeError("Crux App.run() is already active")
            self._running = True
        try:
            return int(self._lib.crux_app_run(handle))
        finally:
            with self._lock:
                self._running = False
                if self._close_pending and self._in_flight == 0:
                    self.close()
