//! Safe, zero-dependency Rust FFI binding for the Crux TUI command-console framework.

mod ffi;

use std::cell::Cell;
use std::ffi::{c_char, c_void, CStr, CString};
use std::fmt;
use std::marker::PhantomData;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::ptr;
use std::sync::atomic::{compiler_fence, Ordering};
use std::sync::{Arc, Condvar, Mutex};

const PROMPT_BUF_CAP: usize = 4096;
const STACK_CSTR_CAP: usize = 256;

/// Log severity level matching `crux_log_level_t`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
#[repr(i32)]
pub enum LogLevel {
    Debug = ffi::CRUX_LOG_DEBUG,
    Info = ffi::CRUX_LOG_INFO,
    Warn = ffi::CRUX_LOG_WARN,
    Error = ffi::CRUX_LOG_ERROR,
}

/// Error returned by fallible Crux operations.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Error {
    /// A string argument contained an interior NUL byte (`'\0'`).
    EmbeddedNul,
    /// Operation was called after the `App` was closed or destroyed.
    Closed,
    /// Operation cannot be performed while `App::run()` is active.
    AlreadyRunning,
    /// Error reported by `libcrux` (via `crux_last_error()` or status return).
    Native(String),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::EmbeddedNul => write!(f, "string argument contains embedded NUL byte"),
            Error::Closed => write!(f, "crux App is closed"),
            Error::AlreadyRunning => write!(f, "crux App is already running"),
            Error::Native(msg) => write!(f, "{msg}"),
        }
    }
}

impl std::error::Error for Error {}

/// Result alias for Crux operations.
pub type Result<T> = std::result::Result<T, Error>;

/// Returns the runtime native C ABI version as `(major, minor, patch)`.
pub fn abi_version() -> (u8, u8, u8) {
    let packed = unsafe { ffi::crux_abi_version() };
    (
        ((packed >> 16) & 0xFF) as u8,
        ((packed >> 8) & 0xFF) as u8,
        (packed & 0xFF) as u8,
    )
}

/// Returns the thread-local error message from the last fallible Crux C API call on this thread.
pub fn last_error() -> String {
    unsafe {
        let ptr = ffi::crux_last_error();
        if ptr.is_null() {
            return String::new();
        }
        CStr::from_ptr(ptr).to_string_lossy().into_owned()
    }
}

/// Passes a NUL-terminated C string pointer to `f`, using a stack buffer for short strings
/// to avoid heap allocations on hot FFI paths while still rejecting embedded NUL bytes.
#[inline]
fn with_cstr<R>(s: &str, f: impl FnOnce(*const c_char) -> R) -> Result<R> {
    let bytes = s.as_bytes();
    if bytes.len() < STACK_CSTR_CAP {
        if bytes.contains(&0) {
            return Err(Error::EmbeddedNul);
        }
        let mut buf = [0u8; STACK_CSTR_CAP];
        buf[..bytes.len()].copy_from_slice(bytes);
        return Ok(f(buf.as_ptr() as *const c_char));
    }
    let cstr = CString::new(bytes).map_err(|_| Error::EmbeddedNul)?;
    Ok(f(cstr.as_ptr()))
}

fn native_error(fallback: &str) -> Error {
    let msg = last_error();
    if msg.is_empty() {
        Error::Native(fallback.to_owned())
    } else {
        Error::Native(msg)
    }
}

/// Borrowed command argument context, valid strictly for the duration of a command callback.
///
/// The `'a` lifetime statically prevents escaping the callback, eliminating UAF at compile time.
pub struct Context<'a> {
    raw: *const ffi::crux_ctx_t,
    _marker: PhantomData<&'a ()>,
}

impl<'a> Context<'a> {
    /// Returns `true` if argument `name` is present in this invocation.
    pub fn has(&self, name: &str) -> bool {
        with_cstr(name, |p| unsafe { ffi::crux_ctx_has(self.raw, p) }).unwrap_or(false)
    }

    /// Reads an integer argument (`i64`), returning `None` if missing or mismatched.
    pub fn get_int(&self, name: &str) -> Option<i64> {
        let mut out: i64 = 0;
        let ok = with_cstr(name, |p| unsafe {
            ffi::crux_ctx_get_int(self.raw, p, &mut out)
        })
        .ok()?;
        ok.then_some(out)
    }

    /// Reads a floating-point argument (`f64`), returning `None` if missing or mismatched.
    pub fn get_float(&self, name: &str) -> Option<f64> {
        let mut out: f64 = 0.0;
        let ok = with_cstr(name, |p| unsafe {
            ffi::crux_ctx_get_double(self.raw, p, &mut out)
        })
        .ok()?;
        ok.then_some(out)
    }

    /// Reads a boolean argument, returning `None` if missing or mismatched.
    pub fn get_bool(&self, name: &str) -> Option<bool> {
        let mut out = false;
        let ok = with_cstr(name, |p| unsafe {
            ffi::crux_ctx_get_bool(self.raw, p, &mut out)
        })
        .ok()?;
        ok.then_some(out)
    }

    /// Reads a string argument, immediately copying it into an owned `String`.
    pub fn get_str(&self, name: &str) -> Option<String> {
        with_cstr(name, |p| {
            let ptr = unsafe { ffi::crux_ctx_get_string(self.raw, p) };
            if ptr.is_null() {
                None
            } else {
                Some(unsafe { CStr::from_ptr(ptr) }.to_string_lossy().into_owned())
            }
        })
        .ok()
        .flatten()
    }
}

struct LifecycleState {
    raw: *mut ffi::crux_app_t,
    running: bool,
    in_flight: usize,
    closing: bool,
}

struct AppInner {
    mu: Mutex<LifecycleState>,
    cv: Condvar,
}

// SAFETY: `crux_app_t` runtime operations are thread-safe per `crux_c.h`, and all
// lifecycle transitions (run/close/destroy/in-flight tracking) are synchronized via `mu` + `cv`.
unsafe impl Send for AppInner {}
unsafe impl Sync for AppInner {}

struct InFlightGuard<'a> {
    inner: &'a AppInner,
    raw: *mut ffi::crux_app_t,
}

impl<'a> Drop for InFlightGuard<'a> {
    fn drop(&mut self) {
        let to_destroy = {
            let mut st = self.inner.mu.lock().unwrap_or_else(|e| e.into_inner());
            st.in_flight -= 1;
            if st.in_flight == 0 && st.closing {
                self.inner.cv.notify_all();
                if !st.running && !st.raw.is_null() {
                    let p = st.raw;
                    st.raw = ptr::null_mut();
                    Some(p)
                } else {
                    None
                }
            } else {
                None
            }
        };
        if let Some(p) = to_destroy {
            unsafe { ffi::crux_app_destroy(p) };
        }
    }
}

struct WipeBuf {
    buf: [u8; PROMPT_BUF_CAP],
    wipe: bool,
}

impl Drop for WipeBuf {
    fn drop(&mut self) {
        if self.wipe {
            for b in &mut self.buf {
                unsafe { ptr::write_volatile(b, 0) };
            }
            compiler_fence(Ordering::SeqCst);
        }
    }
}

impl AppInner {
    fn acquire_in_flight(&self) -> Result<InFlightGuard<'_>> {
        let mut st = self.mu.lock().unwrap_or_else(|e| e.into_inner());
        if st.closing || st.raw.is_null() {
            return Err(Error::Closed);
        }
        st.in_flight += 1;
        Ok(InFlightGuard {
            inner: self,
            raw: st.raw,
        })
    }

    fn acquire_config_guard(&self) -> Result<InFlightGuard<'_>> {
        let mut st = self.mu.lock().unwrap_or_else(|e| e.into_inner());
        if st.closing || st.raw.is_null() {
            return Err(Error::Closed);
        }
        if st.running {
            return Err(Error::AlreadyRunning);
        }
        st.in_flight += 1;
        Ok(InFlightGuard {
            inner: self,
            raw: st.raw,
        })
    }

    fn stop(&self) {
        let Ok(g) = self.acquire_in_flight() else {
            return;
        };
        unsafe { ffi::crux_app_stop(g.raw) };
    }

    fn close(&self) {
        let stop_guard: Option<InFlightGuard<'_>>;
        let raw_to_destroy: Option<*mut ffi::crux_app_t>;
        {
            let mut st = self.mu.lock().unwrap_or_else(|e| e.into_inner());
            if st.raw.is_null() {
                st.closing = true;
                return;
            }
            st.closing = true;
            // If close() is called while run() is active, hold an in-flight guard across
            // crux_app_stop so run() cannot destroy raw concurrently, and defer destruction
            // until run() exits and all in-flight calls drain.
            if st.running {
                st.in_flight += 1;
                stop_guard = Some(InFlightGuard {
                    inner: self,
                    raw: st.raw,
                });
                raw_to_destroy = None;
            } else {
                stop_guard = None;
                while st.in_flight > 0 {
                    st = self.cv.wait(st).unwrap_or_else(|e| e.into_inner());
                }
                if !st.raw.is_null() {
                    let p = st.raw;
                    st.raw = ptr::null_mut();
                    raw_to_destroy = Some(p);
                } else {
                    raw_to_destroy = None;
                }
            }
        }
        if let Some(g) = stop_guard {
            unsafe { ffi::crux_app_stop(g.raw) };
        }
        if let Some(p) = raw_to_destroy {
            unsafe { ffi::crux_app_destroy(p) };
        }
    }

    fn print(&self, line: &str) -> Result<()> {
        with_cstr(line, |p| {
            let g = self.acquire_in_flight()?;
            unsafe { ffi::crux_app_print(g.raw, p) };
            Ok(())
        })?
    }

    fn print_error(&self, line: &str) -> Result<()> {
        with_cstr(line, |p| {
            let g = self.acquire_in_flight()?;
            unsafe { ffi::crux_app_print_error(g.raw, p) };
            Ok(())
        })?
    }

    fn print_styled(&self, markup: &str) -> Result<()> {
        with_cstr(markup, |p| {
            let g = self.acquire_in_flight()?;
            unsafe { ffi::crux_app_print_styled(g.raw, p) };
            Ok(())
        })?
    }

    fn print_table(&self, headers: &[&str], rows: &[&[&str]]) -> Result<()> {
        let mut col_count = headers.len();
        for row in rows {
            if row.len() > col_count {
                col_count = row.len();
            }
        }
        let mut c_headers = Vec::with_capacity(if headers.is_empty() { 0 } else { col_count });
        if !headers.is_empty() {
            for c in 0..col_count {
                let s = headers.get(c).copied().unwrap_or("");
                c_headers.push(CString::new(s).map_err(|_| Error::EmbeddedNul)?);
            }
        }
        let total_cells = rows.len().saturating_mul(col_count);
        let mut c_cells = Vec::with_capacity(total_cells);
        for row in rows {
            for c in 0..col_count {
                let s = row.get(c).copied().unwrap_or("");
                c_cells.push(CString::new(s).map_err(|_| Error::EmbeddedNul)?);
            }
        }
        let g = self.acquire_in_flight()?;
        if col_count == 0 {
            return Ok(());
        }
        let hdr_ptrs: Vec<*const c_char> = c_headers.iter().map(|s| s.as_ptr()).collect();
        let cell_ptrs: Vec<*const c_char> = c_cells.iter().map(|s| s.as_ptr()).collect();
        let hdr_ptr = if hdr_ptrs.is_empty() {
            ptr::null()
        } else {
            hdr_ptrs.as_ptr()
        };
        let cell_ptr = if cell_ptrs.is_empty() {
            ptr::null()
        } else {
            cell_ptrs.as_ptr()
        };
        unsafe {
            ffi::crux_app_print_table(g.raw, hdr_ptr, col_count, cell_ptr, rows.len());
        }
        Ok(())
    }

    fn clear(&self) -> Result<()> {
        let g = self.acquire_in_flight()?;
        unsafe { ffi::crux_app_clear(g.raw) };
        Ok(())
    }

    fn log(&self, level: LogLevel, source: &str, message: &str) -> Result<()> {
        with_cstr(source, |c_src| {
            with_cstr(message, |c_msg| {
                let g = self.acquire_in_flight()?;
                unsafe {
                    ffi::crux_app_log(g.raw, level as ffi::crux_log_level_t, c_src, c_msg);
                }
                Ok(())
            })?
        })?
    }

    fn set_status(&self, key: &str, value: &str) -> Result<()> {
        with_cstr(key, |c_key| {
            with_cstr(value, |c_val| {
                let g = self.acquire_in_flight()?;
                unsafe { ffi::crux_app_set_status(g.raw, c_key, c_val) };
                Ok(())
            })?
        })?
    }

    fn clear_status(&self, key: &str) -> Result<()> {
        with_cstr(key, |c_key| {
            let g = self.acquire_in_flight()?;
            unsafe { ffi::crux_app_clear_status(g.raw, c_key) };
            Ok(())
        })?
    }

    fn set_progress(&self, label: &str, ratio: f64, detail: &str) -> Result<()> {
        with_cstr(label, |c_label| {
            with_cstr(detail, |c_detail| {
                let g = self.acquire_in_flight()?;
                unsafe { ffi::crux_app_set_progress(g.raw, c_label, ratio, c_detail) };
                Ok(())
            })?
        })?
    }

    fn clear_progress(&self) -> Result<()> {
        let g = self.acquire_in_flight()?;
        unsafe { ffi::crux_app_clear_progress(g.raw) };
        Ok(())
    }

    fn prompt_impl(&self, title: &str, placeholder: &str, secret: bool) -> Result<Option<String>> {
        with_cstr(title, |c_title| {
            with_cstr(placeholder, |c_ph| {
                let g = self.acquire_in_flight()?;
                let mut wb = WipeBuf {
                    buf: [0u8; PROMPT_BUF_CAP],
                    wipe: secret,
                };
                let ok = unsafe {
                    ffi::crux_app_prompt(
                        g.raw,
                        c_title,
                        c_ph,
                        secret,
                        wb.buf.as_mut_ptr() as *mut c_char,
                        wb.buf.len(),
                    )
                };
                if ok {
                    let nul_pos = wb.buf.iter().position(|&b| b == 0).unwrap_or(wb.buf.len());
                    Ok(Some(String::from_utf8_lossy(&wb.buf[..nul_pos]).into_owned()))
                } else {
                    Ok(None)
                }
            })?
        })?
    }

    fn pick(&self, title: &str, items: &[&str]) -> Result<Option<usize>> {
        with_cstr(title, |c_title| {
            let mut c_items = Vec::with_capacity(items.len());
            for &item in items {
                c_items.push(CString::new(item).map_err(|_| Error::EmbeddedNul)?);
            }
            let g = self.acquire_in_flight()?;
            if c_items.is_empty() {
                return Ok(None);
            }
            let ptrs: Vec<*const c_char> = c_items.iter().map(|s| s.as_ptr()).collect();
            let idx = unsafe { ffi::crux_app_pick(g.raw, c_title, ptrs.as_ptr(), ptrs.len()) };
            Ok((idx >= 0).then_some(idx as usize))
        })?
    }
}

/// Thread-safe, clonable handle for interacting with a running [`App`] from callbacks or background threads.
#[derive(Clone)]
pub struct AppHandle {
    inner: Arc<AppInner>,
}

impl AppHandle {
    /// Thread-safely requests the running `App` to stop. Idempotent.
    pub fn stop(&self) {
        self.inner.stop();
    }

    /// Thread-safely prints one or more lines (`\n`-split) to the console output.
    pub fn print(&self, line: &str) -> Result<()> {
        self.inner.print(line)
    }

    /// Thread-safely prints an error line to the console output.
    pub fn print_error(&self, line: &str) -> Result<()> {
        self.inner.print_error(line)
    }

    /// Thread-safely prints inline-styled text (e.g. `"[green bold]OK[/] done"`).
    pub fn print_styled(&self, markup: &str) -> Result<()> {
        self.inner.print_styled(markup)
    }

    /// Thread-safely prints a display-width-aligned Unicode table.
    pub fn print_table(&self, headers: &[&str], rows: &[&[&str]]) -> Result<()> {
        self.inner.print_table(headers, rows)
    }

    /// Thread-safely clears console output.
    pub fn clear(&self) -> Result<()> {
        self.inner.clear()
    }

    /// Thread-safely emits a structured log entry.
    pub fn log(&self, level: LogLevel, source: &str, message: &str) -> Result<()> {
        self.inner.log(level, source, message)
    }

    /// Sets or updates a live status badge (thread-safe).
    pub fn set_status(&self, key: &str, value: &str) -> Result<()> {
        self.inner.set_status(key, value)
    }

    /// Clears a single status badge, or all badges if `key` is `""`.
    pub fn clear_status(&self, key: &str) -> Result<()> {
        self.inner.clear_status(key)
    }

    /// Updates the native progress gauge (`ratio` is clamped to `[0.0, 1.0]`).
    pub fn set_progress(&self, label: &str, ratio: f64, detail: &str) -> Result<()> {
        self.inner.set_progress(label, ratio, detail)
    }

    /// Hides the native progress gauge.
    pub fn clear_progress(&self) -> Result<()> {
        self.inner.clear_progress()
    }

    /// Displays a blocking text prompt (call from command callbacks, not hotkey callbacks).
    /// Returns `Ok(None)` if cancelled (`Esc` / `Ctrl+C` / EOF / `stop`).
    pub fn prompt(&self, title: &str, placeholder: &str) -> Result<Option<String>> {
        self.inner.prompt_impl(title, placeholder, false)
    }

    /// Displays a blocking masked secret prompt (never logged or saved to history).
    pub fn prompt_secret(&self, title: &str, placeholder: &str) -> Result<Option<String>> {
        self.inner.prompt_impl(title, placeholder, true)
    }

    /// Displays a blocking selectable list; returns `Ok(Some(index))` or `Ok(None)` on cancel.
    pub fn pick(&self, title: &str, items: &[&str]) -> Result<Option<usize>> {
        self.inner.pick(title, items)
    }

    /// Triggers deferred close/destroy; safe to call even from inside a command callback.
    pub fn close(&self) {
        self.inner.close();
    }
}

/// Interactive Crux TUI application.
///
/// `App` is `Send` but `!Sync` because pre-run configuration mutates unsynchronized C++ state;
/// obtain a clonable [`AppHandle`] (`Send + Sync`) for cross-thread runtime calls.
pub struct App {
    inner: Arc<AppInner>,
    _not_sync: PhantomData<Cell<()>>,
}

struct CallbackBox<F> {
    cb: F,
    raw_app: *mut ffi::crux_app_t,
}

fn report_ffi_panic(raw_app: *mut ffi::crux_app_t, prefix: &str, payload: Box<dyn std::any::Any + Send>) {
    // Wrap payload inspection AND drop inside catch_unwind so a panicking Drop cannot unwind into C.
    let _ = catch_unwind(AssertUnwindSafe(move || {
        let text = if let Some(s) = payload.downcast_ref::<&str>() {
            (*s).to_owned()
        } else if let Some(s) = payload.downcast_ref::<String>() {
            s.clone()
        } else {
            "unknown panic".to_owned()
        };
        drop(payload);
        let msg = format!("{prefix}: {text}").replace('\0', "");
        let _ = with_cstr(&msg, |p| unsafe { ffi::crux_app_print_error(raw_app, p) });
    }));
}

unsafe extern "C" fn cmd_trampoline<F>(ctx: *const ffi::crux_ctx_t, user_data: *mut c_void)
where
    F: Fn(&Context<'_>) + Send + Sync + 'static,
{
    if user_data.is_null() {
        return;
    }
    let holder = &*(user_data as *const CallbackBox<F>);
    let view = Context {
        raw: ctx,
        _marker: PhantomData,
    };
    if let Err(payload) = catch_unwind(AssertUnwindSafe(|| (holder.cb)(&view))) {
        report_ffi_panic(holder.raw_app, "Command panicked", payload);
    }
}

unsafe extern "C" fn interrupt_trampoline<F>(user_data: *mut c_void) -> bool
where
    F: Fn() -> bool + Send + Sync + 'static,
{
    if user_data.is_null() {
        return false;
    }
    let holder = &*(user_data as *const CallbackBox<F>);
    match catch_unwind(AssertUnwindSafe(|| (holder.cb)())) {
        Ok(consumed) => consumed,
        Err(payload) => {
            report_ffi_panic(holder.raw_app, "Interrupt handler panicked", payload);
            false
        }
    }
}

unsafe extern "C" fn key_trampoline<F>(user_data: *mut c_void)
where
    F: Fn() + Send + Sync + 'static,
{
    if user_data.is_null() {
        return;
    }
    let holder = &*(user_data as *const CallbackBox<F>);
    if let Err(payload) = catch_unwind(AssertUnwindSafe(|| (holder.cb)())) {
        report_ffi_panic(holder.raw_app, "Key handler panicked", payload);
    }
}

unsafe extern "C" fn drop_box<T>(user_data: *mut c_void) {
    if user_data.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        drop(Box::from_raw(user_data as *mut T));
    }));
}

impl App {
    /// Creates a new Crux application instance.
    pub fn new(name: &str) -> Result<Self> {
        let raw = with_cstr(name, |p| unsafe { ffi::crux_app_create(p) })?;
        if raw.is_null() {
            return Err(native_error("crux_app_create failed"));
        }
        Ok(Self {
            inner: Arc::new(AppInner {
                mu: Mutex::new(LifecycleState {
                    raw,
                    running: false,
                    in_flight: 0,
                    closing: false,
                }),
                cv: Condvar::new(),
            }),
            _not_sync: PhantomData,
        })
    }

    /// Returns a clonable, thread-safe [`AppHandle`] for callbacks and background threads.
    pub fn handle(&self) -> AppHandle {
        AppHandle {
            inner: Arc::clone(&self.inner),
        }
    }

    /// Configures rotating file logging (call before `run()`).
    pub fn set_log_file(&self, path: &str) -> Result<()> {
        with_cstr(path, |c_path| {
            let g = self.inner.acquire_config_guard()?;
            if !unsafe { ffi::crux_app_set_log_file(g.raw, c_path) } {
                return Err(native_error("crux_app_set_log_file failed"));
            }
            Ok(())
        })?
    }

    /// Sets the minimum log severity level.
    pub fn set_log_level(&self, level: LogLevel) -> Result<()> {
        let g = self.inner.acquire_in_flight()?;
        unsafe { ffi::crux_app_set_log_level(g.raw, level as ffi::crux_log_level_t) };
        Ok(())
    }

    /// Configures persistent command history (call before `run()`).
    pub fn set_history_file(&self, path: &str) -> Result<()> {
        with_cstr(path, |c_path| {
            let g = self.inner.acquire_config_guard()?;
            if !unsafe { ffi::crux_app_set_history_file(g.raw, c_path) } {
                return Err(native_error("crux_app_set_history_file failed"));
            }
            Ok(())
        })?
    }

    /// Sets the startup banner text (call before `run()`).
    pub fn set_banner(&self, banner: &str) -> Result<()> {
        with_cstr(banner, |c_banner| {
            let g = self.inner.acquire_config_guard()?;
            if !unsafe { ffi::crux_app_set_banner(g.raw, c_banner) } {
                return Err(native_error("crux_app_set_banner failed"));
            }
            Ok(())
        })?
    }

    /// Removes a built-in command (`clear`, `help`, `log`, `history`, `quit`) before `run()`.
    pub fn disable_builtin(&self, name: &str) -> Result<()> {
        with_cstr(name, |c_name| {
            let g = self.inner.acquire_config_guard()?;
            if !unsafe { ffi::crux_app_disable_builtin(g.raw, c_name) } {
                return Err(native_error("crux_app_disable_builtin failed"));
            }
            Ok(())
        })?
    }

    /// Registers a declarative command pattern with a callback (call before `run()`).
    pub fn command<F>(&self, pattern: &str, description: &str, callback: F) -> Result<()>
    where
        F: Fn(&Context<'_>) + Send + Sync + 'static,
    {
        with_cstr(pattern, |c_pat| {
            with_cstr(description, |c_desc| {
                let g = self.inner.acquire_config_guard()?;
                let raw_ud = Box::into_raw(Box::new(CallbackBox {
                    cb: callback,
                    raw_app: g.raw,
                })) as *mut c_void;
                let ok = unsafe {
                    ffi::crux_app_command_ex(
                        g.raw,
                        c_pat,
                        c_desc,
                        Some(cmd_trampoline::<F>),
                        raw_ud,
                        Some(drop_box::<CallbackBox<F>>),
                    )
                };
                if !ok {
                    // Ownership rule: C invokes dtor ONLY on true; reclaim on false.
                    unsafe { drop(Box::from_raw(raw_ud as *mut CallbackBox<F>)) };
                    return Err(native_error("crux_app_command_ex failed"));
                }
                Ok(())
            })?
        })?
    }

    /// Registers a custom `Ctrl+C` interrupt handler (call before `run()`).
    /// Return `true` to consume `Ctrl+C` (stay running), or `false` to exit.
    pub fn on_interrupt<F>(&self, callback: F) -> Result<()>
    where
        F: Fn() -> bool + Send + Sync + 'static,
    {
        let g = self.inner.acquire_config_guard()?;
        let raw_ud = Box::into_raw(Box::new(CallbackBox {
            cb: callback,
            raw_app: g.raw,
        })) as *mut c_void;
        let ok = unsafe {
            ffi::crux_app_on_interrupt(
                g.raw,
                Some(interrupt_trampoline::<F>),
                raw_ud,
                Some(drop_box::<CallbackBox<F>>),
            )
        };
        if !ok {
            unsafe { drop(Box::from_raw(raw_ud as *mut CallbackBox<F>)) };
            return Err(native_error("crux_app_on_interrupt failed"));
        }
        Ok(())
    }

    /// Clears any previously registered `Ctrl+C` interrupt handler (call before `run()`).
    pub fn clear_interrupt_handler(&self) -> Result<()> {
        let g = self.inner.acquire_config_guard()?;
        if !unsafe { ffi::crux_app_on_interrupt(g.raw, None, ptr::null_mut(), None) } {
            return Err(native_error("crux_app_on_interrupt failed"));
        }
        Ok(())
    }

    /// Binds a hotkey (`"esc"`, `"ctrl+a"`..`"ctrl+z"` except `"ctrl+c"`, `"f1"`..`"f12"`).
    pub fn bind_key<F>(&self, key_spec: &str, callback: F) -> Result<()>
    where
        F: Fn() + Send + Sync + 'static,
    {
        with_cstr(key_spec, |c_spec| {
            let g = self.inner.acquire_config_guard()?;
            let raw_ud = Box::into_raw(Box::new(CallbackBox {
                cb: callback,
                raw_app: g.raw,
            })) as *mut c_void;
            let ok = unsafe {
                ffi::crux_app_bind_key(
                    g.raw,
                    c_spec,
                    Some(key_trampoline::<F>),
                    raw_ud,
                    Some(drop_box::<CallbackBox<F>>),
                )
            };
            if !ok {
                unsafe { drop(Box::from_raw(raw_ud as *mut CallbackBox<F>)) };
                return Err(native_error("crux_app_bind_key failed"));
            }
            Ok(())
        })?
    }

    /// Runs the interactive TUI (or non-TTY REPL) loop, blocking until exit.
    pub fn run(&self) -> Result<i32> {
        let raw = {
            let mut st = self.inner.mu.lock().unwrap_or_else(|e| e.into_inner());
            if st.closing || st.raw.is_null() {
                return Err(Error::Closed);
            }
            if st.running {
                return Err(Error::AlreadyRunning);
            }
            st.running = true;
            st.raw
        };

        let rc = unsafe { ffi::crux_app_run(raw) };

        let to_destroy = {
            let mut st = self.inner.mu.lock().unwrap_or_else(|e| e.into_inner());
            st.running = false;
            if st.closing {
                while st.in_flight > 0 {
                    st = self.inner.cv.wait(st).unwrap_or_else(|e| e.into_inner());
                }
                if !st.raw.is_null() {
                    let p = st.raw;
                    st.raw = ptr::null_mut();
                    Some(p)
                } else {
                    None
                }
            } else {
                None
            }
        };
        if let Some(p) = to_destroy {
            unsafe { ffi::crux_app_destroy(p) };
        }
        Ok(rc)
    }

    /// Requests the running `App` to stop (thread-safe and idempotent).
    pub fn stop(&self) {
        self.inner.stop();
    }

    /// Explicitly closes and destroys the underlying native app. Idempotent.
    pub fn close(&self) {
        self.inner.close();
    }

    pub fn print(&self, line: &str) -> Result<()> {
        self.inner.print(line)
    }
    pub fn print_error(&self, line: &str) -> Result<()> {
        self.inner.print_error(line)
    }
    pub fn print_styled(&self, markup: &str) -> Result<()> {
        self.inner.print_styled(markup)
    }
    pub fn print_table(&self, headers: &[&str], rows: &[&[&str]]) -> Result<()> {
        self.inner.print_table(headers, rows)
    }
    pub fn clear(&self) -> Result<()> {
        self.inner.clear()
    }
    pub fn log(&self, level: LogLevel, source: &str, message: &str) -> Result<()> {
        self.inner.log(level, source, message)
    }
    pub fn set_status(&self, key: &str, value: &str) -> Result<()> {
        self.inner.set_status(key, value)
    }
    pub fn clear_status(&self, key: &str) -> Result<()> {
        self.inner.clear_status(key)
    }
    pub fn set_progress(&self, label: &str, ratio: f64, detail: &str) -> Result<()> {
        self.inner.set_progress(label, ratio, detail)
    }
    pub fn clear_progress(&self) -> Result<()> {
        self.inner.clear_progress()
    }
    pub fn prompt(&self, title: &str, placeholder: &str) -> Result<Option<String>> {
        self.inner.prompt_impl(title, placeholder, false)
    }
    pub fn prompt_secret(&self, title: &str, placeholder: &str) -> Result<Option<String>> {
        self.inner.prompt_impl(title, placeholder, true)
    }
    pub fn pick(&self, title: &str, items: &[&str]) -> Result<Option<usize>> {
        self.inner.pick(title, items)
    }
}

impl Drop for App {
    fn drop(&mut self) {
        self.inner.close();
    }
}
