use std::env;
use std::io::Write;
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::Duration;

use crux::{abi_version, App, Error, LogLevel};

struct DropCounter(Arc<AtomicUsize>);
impl Drop for DropCounter {
    fn drop(&mut self) {
        self.0.fetch_add(1, Ordering::SeqCst);
    }
}

fn spawn_child_case(case_name: &str, stdin_payload: Option<&str>) -> std::process::Output {
    let exe = env::current_exe().expect("current_exe");
    let mut child = Command::new(exe)
        .arg("--exact")
        .arg(case_name)
        .arg("--nocapture")
        .env("CRUX_RUST_TEST_CHILD", "1")
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("spawn child test process");

    if let Some(payload) = stdin_payload {
        if let Some(mut stdin) = child.stdin.take() {
            stdin.write_all(payload.as_bytes()).expect("write stdin");
        }
    }
    child.wait_with_output().expect("wait child")
}

#[test]
fn test_abi_version_and_nul_rejection() {
    assert_eq!(abi_version(), (0, 7, 0));
    assert_eq!(App::new("bad\0name").err(), Some(Error::EmbeddedNul));

    let app = App::new("NulRust").expect("create app");
    assert_eq!(app.set_banner("a\0b"), Err(Error::EmbeddedNul));
    assert_eq!(app.set_log_file("a\0b.log"), Err(Error::EmbeddedNul));
    assert_eq!(app.set_history_file("a\0b.hist"), Err(Error::EmbeddedNul));
    assert_eq!(app.print("a\0b"), Err(Error::EmbeddedNul));
    assert_eq!(app.print_error("a\0b"), Err(Error::EmbeddedNul));
    assert_eq!(app.print_styled("a\0b"), Err(Error::EmbeddedNul));
    assert_eq!(app.print_table(&["a\0"], &[&["1"]]), Err(Error::EmbeddedNul));
    assert_eq!(app.print_table(&["a"], &[&["1\0"]]), Err(Error::EmbeddedNul));
    assert_eq!(app.log(LogLevel::Info, "s\0", "m"), Err(Error::EmbeddedNul));
    assert_eq!(app.set_status("k\0", "v"), Err(Error::EmbeddedNul));
    assert_eq!(app.set_progress("l\0", 0.5, ""), Err(Error::EmbeddedNul));
    assert_eq!(app.command("cmd\0", "d", |_| {}), Err(Error::EmbeddedNul));
    assert_eq!(app.bind_key("esc\0", || {}), Err(Error::EmbeddedNul));
    assert_eq!(app.disable_builtin("help\0"), Err(Error::EmbeddedNul));
    assert_eq!(app.pick("bad\0title", &[]), Err(Error::EmbeddedNul));
    assert_eq!(app.pick("t", &["ok", "bad\0"]), Err(Error::EmbeddedNul));

    app.close();
    app.close(); // idempotent
    app.stop(); // idempotent after close
    assert_eq!(app.print("after close"), Err(Error::Closed));
    assert_eq!(app.run(), Err(Error::Closed));
}

#[test]
fn test_registration_errors_and_dtor_ownership() {
    let app = App::new("OwnerRust").expect("create app");
    let ok_drops = Arc::new(AtomicUsize::new(0));
    let fail_drops = Arc::new(AtomicUsize::new(0));

    {
        let counter = DropCounter(Arc::clone(&ok_drops));
        app.command("ok_cmd", "valid", move |_| {
            let _ = &counter;
        })
        .expect("register ok_cmd");
    }
    assert_eq!(ok_drops.load(Ordering::SeqCst), 0);

    // Conflict with built-in "help" must fail and reclaim closure immediately without double-free.
    {
        let counter = DropCounter(Arc::clone(&fail_drops));
        let err = app
            .command("help", "conflict", move |_| {
                let _ = &counter;
            })
            .unwrap_err();
        assert!(
            matches!(err, Error::Native(ref m) if m.contains("conflicts")),
            "unexpected err: {err:?}"
        );
    }
    assert_eq!(fail_drops.load(Ordering::SeqCst), 1);

    // Binding ctrl+c must fail and reclaim closure immediately.
    {
        let counter = DropCounter(Arc::clone(&fail_drops));
        let err = app
            .bind_key("ctrl+c", move || {
                let _ = &counter;
            })
            .unwrap_err();
        assert!(
            matches!(err, Error::Native(ref m) if m.contains("on_interrupt")),
            "unexpected err: {err:?}"
        );
    }
    assert_eq!(fail_drops.load(Ordering::SeqCst), 2);

    // Unknown built-in fails cleanly; disabling "history" lets user register custom "history".
    assert!(app.disable_builtin("nonexistent").is_err());
    app.disable_builtin("history").expect("disable history");
    app.command("history", "custom history", |_| {})
        .expect("register custom history");

    // Status & progress APIs + interrupt/hotkey registration
    app.set_status("phase", "READY").expect("set_status");
    app.set_progress("Build", 0.5, "50/100")
        .expect("set_progress");
    app.print_styled("[green bold]OK[/] [INFO]")
        .expect("print_styled");
    app.print_table(&["Host", "RTT"], &[&["node-1", "1.2ms"]])
        .expect("print_table");
    app.clear_progress().expect("clear_progress");
    app.clear_status("phase").expect("clear_status");
    app.clear_status("").expect("clear all status");
    app.on_interrupt(|| true).expect("on_interrupt");
    app.clear_interrupt_handler().expect("clear_interrupt");
    app.bind_key("ctrl+k", || {}).expect("bind_key");

    app.close();
    assert_eq!(ok_drops.load(Ordering::SeqCst), 1);
    assert_eq!(fail_drops.load(Ordering::SeqCst), 2);
}

#[test]
fn test_repl_args_panic_reclose_and_interactive() {
    if env::var("CRUX_RUST_TEST_CHILD").as_deref() != Ok("1") {
        let script = concat!(
            "check\n",
            "check --i 7 --d 1.25 --b false --s world --e warn\n",
            "boom\n",
            "wizard\n",
            "alice\n",
            "topsecret\n",
            "2\n",
            "reclose\n",
            "shutdown\n",
        );
        let out = spawn_child_case("test_repl_args_panic_reclose_and_interactive", Some(script));
        let stdout = String::from_utf8_lossy(&out.stdout);
        let stderr = String::from_utf8_lossy(&out.stderr);
        assert!(
            out.status.success(),
            "child failed: status={:?}\nstdout:\n{stdout}\nstderr:\n{stderr}",
            out.status
        );
        assert!(stdout.contains("Command panicked: simulated panic"), "{stdout}");
        assert!(stdout.contains("wizard:alice:topsecret:Some(1)"), "{stdout}");
        return;
    }

    let app = App::new("ReplRust").expect("create app");
    let seen = Arc::new(Mutex::new(Vec::<String>::new()));

    let seen_check = Arc::clone(&seen);
    let h_check = app.handle();
    app.command(
        "check [--i: int=42] [--d: double=3.5] [--b: bool=true] [--s: string=hello] [--e: info|warn=info]",
        "verify types",
        move |ctx| {
            assert!(ctx.has("i") && ctx.has("d") && ctx.has("b") && ctx.has("s") && ctx.has("e"));
            assert!(!ctx.has("missing"));
            let line = format!(
                "{}|{:.2}|{}|{}|{}",
                ctx.get_int("i").unwrap(),
                ctx.get_float("d").unwrap(),
                ctx.get_bool("b").unwrap(),
                ctx.get_str("s").unwrap(),
                ctx.get_str("e").unwrap(),
            );
            seen_check.lock().unwrap().push(line);
            let _ = h_check.print("check_ok");
        },
    )
    .expect("register check");

    app.command("boom", "panics across FFI", |_| {
        panic!("simulated panic");
    })
    .expect("register boom");

    let h_wiz = app.handle();
    app.command("wizard", "interactive prompts", move |_| {
        let user = h_wiz.prompt("User", "name").unwrap().unwrap_or_default();
        let secret = h_wiz
            .prompt_secret("Pass", "secret")
            .unwrap()
            .unwrap_or_default();
        let choice = h_wiz.pick("Site", &["T1001", "T1005"]).unwrap();
        let _ = h_wiz.print(&format!("wizard:{user}:{secret}:{choice:?}"));
    })
    .expect("register wizard");

    let h_reclose = app.handle();
    let seen_reclose = Arc::clone(&seen);
    app.command("reclose", "deferred close in callback", move |_| {
        h_reclose.close();
        seen_reclose.lock().unwrap().push("reclose_ok".to_owned());
    })
    .expect("register reclose");

    let h_stop = app.handle();
    app.command("shutdown", "stop app", move |_| {
        h_stop.stop();
    })
    .expect("register shutdown");

    let rc = app.run().expect("run");
    assert_eq!(rc, 0);

    let got = seen.lock().unwrap().clone();
    assert_eq!(
        got,
        vec![
            "42|3.50|true|hello|info",
            "7|1.25|false|world|warn",
            "reclose_ok",
        ]
    );
}

#[test]
fn test_cross_thread_stop_and_concurrent_output() {
    if env::var("CRUX_RUST_TEST_CHILD").as_deref() != Ok("1") {
        // Leave stdin open (write nothing) so app.run() blocks until the background thread calls stop().
        let exe = env::current_exe().expect("current_exe");
        let mut child = Command::new(exe)
            .arg("--exact")
            .arg("test_cross_thread_stop_and_concurrent_output")
            .arg("--nocapture")
            .env("CRUX_RUST_TEST_CHILD", "1")
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .expect("spawn child");

        let _keep_stdin_open = child.stdin.take();
        let out = child.wait_with_output().expect("wait child");
        let stdout = String::from_utf8_lossy(&out.stdout);
        let stderr = String::from_utf8_lossy(&out.stderr);
        assert!(
            out.status.success(),
            "child failed: status={:?}\nstdout:\n{stdout}\nstderr:\n{stderr}",
            out.status
        );
        return;
    }

    let app = App::new("ConcurrentRust").expect("create app");
    let mut workers = Vec::new();
    for id in 0..4 {
        let h = app.handle();
        workers.push(thread::spawn(move || {
            for i in 0..20 {
                let _ = h.print(&format!("worker-{id} line-{i}"));
                let _ = h.print_error(&format!("worker-{id} err-{i}"));
                let _ = h.log(LogLevel::Info, "worker", &format!("{id}:{i}"));
                let _ = h.set_status("worker", &format!("{id}:{i}"));
                let _ = h.set_progress("Work", f64::from(i) / 20.0, "");
            }
        }));
    }

    let h_stop = app.handle();
    let stopper = thread::spawn(move || {
        thread::sleep(Duration::from_millis(60));
        h_stop.stop();
        h_stop.stop();
    });

    let rc = app.run().expect("run");
    assert_eq!(rc, 0);
    for w in workers {
        w.join().expect("join worker");
    }
    stopper.join().expect("join stopper");
    app.close();
}
