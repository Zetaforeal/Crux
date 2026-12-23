import sys
import time
from pathlib import Path

try:
    import crux
except ModuleNotFoundError:
    # Fallback for running directly from a source checkout without installing the wheel.
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "bindings" / "python"))
    import crux


def main() -> int:
    with crux.App("PingPy") as app:
        app.set_log_file("ping_py.log")

        @app.command(
            "ping [--content: string=pong] [--count: int(1..1000)=1] [--interval: double(0..60)=0.0]",
            "Send pings with optional named parameters",
        )
        def on_ping(ctx: crux.Context) -> None:
            content = ctx.get_str("content")
            count = ctx.get_int("count")
            interval = ctx.get_float("interval")

            app.log_info("ping", f"start: content='{content}' count={count} interval={interval}s")
            for i in range(count):
                if i > 0 and interval > 0.0:
                    time.sleep(interval)
                app.print(f"[{i + 1}/{count}] {content}")
            app.log_info("ping", "done")

        return app.run()


if __name__ == "__main__":
    raise SystemExit(main())
