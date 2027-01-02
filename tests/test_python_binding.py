"""Automated tests for the Python ctypes binding (bindings/python/crux.py)."""

from __future__ import annotations

import gc
import os
import subprocess
import sys
import weakref
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO_ROOT / "bindings" / "python"))

import crux  # noqa: E402


def _run_child_repl() -> int:
    escaped_ctx: list[crux.Context] = []
    results: list[tuple[str, object]] = []

    with crux.App("SecPy") as app:
        @app.command("a [--v: int=1]", "cmd a")
        def cmd_a(ctx: crux.Context) -> None:
            escaped_ctx.append(ctx)
            results.append(("a", ctx.get_int("v")))

        @app.command("boom", "raises BaseException")
        def cmd_boom(ctx: crux.Context) -> None:
            raise KeyboardInterrupt("simulated\x00interrupt")

        @app.command("reclose", "calls app.close() during run()")
        def cmd_reclose(ctx: crux.Context) -> None:
            app.close()
            results.append(("reclose_survived", True))

        @app.command("shutdown", "stops app via app.stop()")
        def cmd_shutdown(ctx: crux.Context) -> None:
            results.append(("shutdown", True))
            app.stop()

        @app.command("wizard", "Prompt and pick")
        def on_wizard(_ctx):
            secret = app.prompt_secret("Token")
            choice = app.pick("Pick", ["alpha", "beta"])
            app.print(f"wizard:{secret}:{choice}")

        app.on_interrupt(lambda: True)
        app.bind_key("esc", lambda: None)
        app.bind_key("ctrl+k", lambda: None)

        rc = app.run()
        assert rc == 0, f"Unexpected rc={rc}"

    # Idempotent stop() after close() must not raise
    app.stop()
    assert results == [("a", 9), ("reclose_survived", True), ("shutdown", True)], results
    assert len(escaped_ctx) == 1
    try:
        escaped_ctx[0].get_int("v")
        raise AssertionError("Expected RuntimeError on escaped Context")
    except RuntimeError:
        pass
    return 0


def main() -> int:
    if os.environ.get("CRUX_TEST_CHILD") == "1":
        return _run_child_repl()

    # 1. Explicit invalid lib_path must fail immediately
    try:
        crux.App("Bad", lib_path="/nonexistent/libcrux.so")
        raise AssertionError("Expected FileNotFoundError")
    except FileNotFoundError:
        pass

    # 2. Embedded NUL bytes must be rejected
    with crux.App("NulTest") as app:
        for fn in (
            lambda: app.set_banner("a\x00b"),
            lambda: app.set_log_file("a\x00b.log"),
            lambda: app.print("a\x00b"),
            lambda: app.print_styled("a\x00b"),
            lambda: app.print_table(["a\x00b"], [["1"]]),
            lambda: app.print_table(["a"], [["1\x00"]]),
            lambda: app.command("ok\x00", "d", lambda ctx: None),
        ):
            try:
                fn()
                raise AssertionError("Expected ValueError for embedded NUL")
            except ValueError:
                pass

    # 3. No reference cycle: App must be collected immediately without cyclic GC
    gc.disable()
    try:
        tmp = crux.App("RefCycleTest")
        assert crux.abi_version() == (0, 6, 0), crux.abi_version()
        tmp.command("x", "desc", lambda ctx: None)
        assert tmp.last_error() == ""
        tmp.print_styled("[green bold]OK[/] [INFO]")
        tmp.print_table(["Host", "State"], [["node-1", "UP"]])
        tmp.print_table(None, [["only-row"]])
        tmp.set_status("phase", "READY")
        tmp.set_progress("Build", 0.42, "42/100")
        tmp.clear_progress()
        tmp.clear_status("phase")
        tmp.clear_status()
        try:
            tmp.set_status("bad\x00key", "v")
            assert False, "Embedded NUL in set_status should raise ValueError"
        except ValueError:
            pass
        try:
            tmp.bind_key("ctrl+c", lambda: None)
            assert False, "Binding ctrl+c should fail"
        except ValueError as exc:
            assert "on_interrupt" in str(exc), str(exc)
        try:
            tmp.command("history", "conflict", lambda ctx: None)
            assert False, "Registering built-in 'history' should fail"
        except ValueError as exc:
            assert "conflicts" in str(exc), str(exc)
            assert "conflicts" in tmp.last_error()
        tmp.disable_builtin("history")
        tmp.command("history", "custom history", lambda ctx: None)
        try:
            tmp.disable_builtin("unknown_cmd")
            assert False, "Disabling unknown built-in should fail"
        except ValueError as exc:
            assert "unknown built-in" in str(exc), str(exc)
        ref = weakref.ref(tmp)
        tmp.close()
        del tmp
        assert ref() is None, "App leaked due to reference cycle"
    finally:
        gc.enable()

    # 4. Run full REPL interaction in child process with piped stdin
    env = os.environ.copy()
    env["CRUX_TEST_CHILD"] = "1"
    proc = subprocess.run(
        [sys.executable, str(Path(__file__).resolve())],
        input="a --v 9\nboom\nwizard\nmysecret\n2\nreclose\nshutdown\n",
        text=True,
        capture_output=True,
        env=env,
        timeout=30,
        check=False,
    )
    if proc.returncode != 0:
        sys.stderr.write(proc.stdout)
        sys.stderr.write(proc.stderr)
        return proc.returncode

    assert "Command failed: simulatedinterrupt" in proc.stdout, proc.stdout
    assert "wizard:mysecret:1" in proc.stdout, proc.stdout
    print("[PASS] test_python_binding")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
