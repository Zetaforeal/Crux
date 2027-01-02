use std::process;
use std::thread;
use std::time::Duration;

use crux::{App, LogLevel};

fn main() {
    let app = match App::new("PingRust") {
        Ok(a) => a,
        Err(e) => {
            eprintln!("failed to create app: {e}");
            process::exit(1);
        }
    };

    let _ = app.set_banner("Crux Rust Ping Example");
    let _ = app.set_log_level(LogLevel::Info);
    let _ = app.set_log_file("ping_rust.log");
    let _ = app.set_history_file("ping_rust.history");

    let h = app.handle();
    if let Err(e) = app.command(
        "ping <host: string> [--count: int(1..1000)=4] [--timeout: double(0..60)=1.0] [--verbose: bool=false]",
        "Send pings to a host with optional named parameters",
        move |ctx| {
            let Some(host) = ctx.get_str("host").filter(|s| !s.is_empty()) else {
                let _ = h.print_error("missing host argument");
                return;
            };
            let count = ctx.get_int("count").unwrap_or(4);
            let timeout = ctx.get_float("timeout").unwrap_or(1.0);
            let verbose = ctx.get_bool("verbose").unwrap_or(false);

            let _ = h.log(
                LogLevel::Info,
                "ping",
                &format!("start: host={host:?} count={count} timeout={timeout:.2}s verbose={verbose}"),
            );

            for i in 0..count {
                if verbose {
                    let _ = h.print(&format!(
                        "[{}/{}] ping {} (timeout={:.2}s)",
                        i + 1,
                        count,
                        host,
                        timeout
                    ));
                } else {
                    let _ = h.print(&format!("[{}/{}] pong from {}", i + 1, count, host));
                }
                if i + 1 < count && timeout > 0.0 && timeout < 0.05 {
                    thread::sleep(Duration::from_secs_f64(timeout));
                }
            }
            let _ = h.log(LogLevel::Info, "ping", "done");
        },
    ) {
        eprintln!("failed to register ping: {e}");
        process::exit(1);
    }

    let h_exit = app.handle();
    if let Err(e) = app.command("exit", "Stop the application", move |_| {
        let _ = h_exit.print("Stopping PingRust...");
        h_exit.stop();
    }) {
        eprintln!("failed to register exit: {e}");
        process::exit(1);
    }

    let rc = match app.run() {
        Ok(code) => code,
        Err(e) => {
            eprintln!("run error: {e}");
            1
        }
    };
    app.close();
    process::exit(rc);
}
