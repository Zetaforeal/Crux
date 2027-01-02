//! Raw C11 FFI declarations for `include/crux/crux_c.h` (32 exported `crux_*` symbols).

#![allow(non_camel_case_types)]

use std::ffi::{c_char, c_double, c_int, c_void};

#[repr(C)]
pub struct crux_app_t {
    _private: [u8; 0],
}

#[repr(C)]
pub struct crux_ctx_t {
    _private: [u8; 0],
}

pub type crux_log_level_t = c_int;

pub const CRUX_LOG_DEBUG: crux_log_level_t = 0;
pub const CRUX_LOG_INFO: crux_log_level_t = 1;
pub const CRUX_LOG_WARN: crux_log_level_t = 2;
pub const CRUX_LOG_ERROR: crux_log_level_t = 3;

pub type crux_cmd_cb = Option<unsafe extern "C" fn(ctx: *const crux_ctx_t, user_data: *mut c_void)>;
pub type crux_user_data_dtor = Option<unsafe extern "C" fn(user_data: *mut c_void)>;
pub type crux_interrupt_cb = Option<unsafe extern "C" fn(user_data: *mut c_void) -> bool>;
pub type crux_key_cb = Option<unsafe extern "C" fn(user_data: *mut c_void)>;

extern "C" {
    // Diagnostics & Version (2)
    pub fn crux_abi_version() -> u32;
    pub fn crux_last_error() -> *const c_char;

    // Lifecycle (4)
    pub fn crux_app_create(name: *const c_char) -> *mut crux_app_t;
    pub fn crux_app_destroy(app: *mut crux_app_t);
    pub fn crux_app_run(app: *mut crux_app_t) -> c_int;
    pub fn crux_app_stop(app: *mut crux_app_t);

    // Configuration & UI (5)
    pub fn crux_app_set_log_file(app: *mut crux_app_t, path: *const c_char) -> bool;
    pub fn crux_app_set_log_level(app: *mut crux_app_t, level: crux_log_level_t);
    pub fn crux_app_set_history_file(app: *mut crux_app_t, path: *const c_char) -> bool;
    pub fn crux_app_set_banner(app: *mut crux_app_t, banner_text: *const c_char) -> bool;
    pub fn crux_app_disable_builtin(app: *mut crux_app_t, name: *const c_char) -> bool;

    // Commands (2)
    #[allow(dead_code)]
    pub fn crux_app_command(
        app: *mut crux_app_t,
        pattern: *const c_char,
        description: *const c_char,
        callback: crux_cmd_cb,
        user_data: *mut c_void,
    ) -> bool;
    pub fn crux_app_command_ex(
        app: *mut crux_app_t,
        pattern: *const c_char,
        description: *const c_char,
        callback: crux_cmd_cb,
        user_data: *mut c_void,
        dtor: crux_user_data_dtor,
    ) -> bool;

    // Context getters (5)
    pub fn crux_ctx_has(ctx: *const crux_ctx_t, name: *const c_char) -> bool;
    pub fn crux_ctx_get_int(ctx: *const crux_ctx_t, name: *const c_char, out: *mut i64) -> bool;
    pub fn crux_ctx_get_double(
        ctx: *const crux_ctx_t,
        name: *const c_char,
        out: *mut c_double,
    ) -> bool;
    pub fn crux_ctx_get_bool(ctx: *const crux_ctx_t, name: *const c_char, out: *mut bool) -> bool;
    pub fn crux_ctx_get_string(ctx: *const crux_ctx_t, name: *const c_char) -> *const c_char;

    // Output & Logging (6)
    pub fn crux_app_print(app: *mut crux_app_t, line: *const c_char);
    pub fn crux_app_print_error(app: *mut crux_app_t, line: *const c_char);
    pub fn crux_app_print_styled(app: *mut crux_app_t, markup: *const c_char);
    pub fn crux_app_print_table(
        app: *mut crux_app_t,
        headers: *const *const c_char,
        col_count: usize,
        cells: *const *const c_char,
        row_count: usize,
    );
    pub fn crux_app_clear(app: *mut crux_app_t);
    pub fn crux_app_log(
        app: *mut crux_app_t,
        level: crux_log_level_t,
        source: *const c_char,
        message: *const c_char,
    );

    // Status & Progress (4)
    pub fn crux_app_set_status(app: *mut crux_app_t, key: *const c_char, value: *const c_char);
    pub fn crux_app_clear_status(app: *mut crux_app_t, key: *const c_char);
    pub fn crux_app_set_progress(
        app: *mut crux_app_t,
        label: *const c_char,
        ratio: c_double,
        detail: *const c_char,
    );
    pub fn crux_app_clear_progress(app: *mut crux_app_t);

    // Interactive & Hotkeys (4)
    pub fn crux_app_prompt(
        app: *mut crux_app_t,
        title: *const c_char,
        placeholder: *const c_char,
        secret: bool,
        out_buf: *mut c_char,
        out_cap: usize,
    ) -> bool;
    pub fn crux_app_pick(
        app: *mut crux_app_t,
        title: *const c_char,
        items: *const *const c_char,
        count: usize,
    ) -> c_int;
    pub fn crux_app_on_interrupt(
        app: *mut crux_app_t,
        callback: crux_interrupt_cb,
        user_data: *mut c_void,
        dtor: crux_user_data_dtor,
    ) -> bool;
    pub fn crux_app_bind_key(
        app: *mut crux_app_t,
        key_spec: *const c_char,
        callback: crux_key_cb,
        user_data: *mut c_void,
        dtor: crux_user_data_dtor,
    ) -> bool;
}
