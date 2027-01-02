#ifndef CRUX_C_H
#define CRUX_C_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) || defined(__CYGWIN__)
  #if defined(CRUX_STATIC)
    #define CRUX_API
  #elif defined(CRUX_BUILDING_SHARED)
    #define CRUX_API __declspec(dllexport)
  #else
    #define CRUX_API __declspec(dllimport)
  #endif
#elif defined(__GNUC__) || defined(__clang__)
  #define CRUX_API __attribute__((visibility("default")))
#else
  #define CRUX_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct crux_app crux_app_t;
typedef struct crux_ctx crux_ctx_t;

typedef enum crux_log_level {
    CRUX_LOG_DEBUG = 0,
    CRUX_LOG_INFO  = 1,
    CRUX_LOG_WARN  = 2,
    CRUX_LOG_ERROR = 3,
} crux_log_level_t;

typedef void (*crux_cmd_cb)(const crux_ctx_t* ctx, void* user_data);
typedef void (*crux_user_data_dtor)(void* user_data);
typedef bool (*crux_interrupt_cb)(void* user_data);
typedef void (*crux_key_cb)(void* user_data);

// ABI version packed as (major << 16) | (minor << 8) | patch (each component 0..255).
#define CRUX_ABI_VERSION_MAJOR UINT32_C(0)
#define CRUX_ABI_VERSION_MINOR UINT32_C(7)
#define CRUX_ABI_VERSION_PATCH UINT32_C(0)
#define CRUX_ABI_VERSION (((uint32_t)CRUX_ABI_VERSION_MAJOR << 16) | \
                          ((uint32_t)CRUX_ABI_VERSION_MINOR << 8)  | \
                          ((uint32_t)CRUX_ABI_VERSION_PATCH))

// Returns the runtime packed ABI version of libcrux.
CRUX_API uint32_t    crux_abi_version(void);

// Diagnostics (thread-local).
// Returns the last error message on the current thread, or "" if no error occurred.
// Returned pointer is borrowed and valid until the next fallible Crux C API call on the same thread.
CRUX_API const char* crux_last_error(void);

// Lifecycle (crux_app_stop is thread-safe and idempotent, but NOT async-signal-safe)
CRUX_API crux_app_t* crux_app_create(const char* name);
CRUX_API void        crux_app_destroy(crux_app_t* app);
CRUX_API int         crux_app_run(crux_app_t* app);
CRUX_API void        crux_app_stop(crux_app_t* app);

// Configuration & UI (must be called before crux_app_run)
CRUX_API bool        crux_app_set_log_file(crux_app_t* app, const char* path);
CRUX_API void        crux_app_set_log_level(crux_app_t* app, crux_log_level_t level);
CRUX_API bool        crux_app_set_history_file(crux_app_t* app, const char* path);
CRUX_API bool        crux_app_set_banner(crux_app_t* app, const char* banner_text);
// Removes a built-in command ("clear", "help", "log", "history", "quit") before crux_app_run
// so the caller can register a custom command with the same name.
CRUX_API bool        crux_app_disable_builtin(crux_app_t* app, const char* name);

// Command registration (must be called before crux_app_run).
// Pattern supports required <name: type> and optional [name: type=default].
// Ownership: dtor(user_data) is invoked on app destruction ONLY if this function returns true.
CRUX_API bool        crux_app_command(crux_app_t* app,
                                      const char* pattern,
                                      const char* description,
                                      crux_cmd_cb callback,
                                      void* user_data);

CRUX_API bool        crux_app_command_ex(crux_app_t* app,
                                         const char* pattern,
                                         const char* description,
                                         crux_cmd_cb callback,
                                         void* user_data,
                                         crux_user_data_dtor dtor);

// Context getters (return false / NULL if missing or type mismatch).
// Returned const char* is borrowed and valid only for the duration of the callback.
CRUX_API bool        crux_ctx_has(const crux_ctx_t* ctx, const char* name);
CRUX_API bool        crux_ctx_get_int(const crux_ctx_t* ctx, const char* name, int64_t* out);
CRUX_API bool        crux_ctx_get_double(const crux_ctx_t* ctx, const char* name, double* out);
CRUX_API bool        crux_ctx_get_bool(const crux_ctx_t* ctx, const char* name, bool* out);
CRUX_API const char* crux_ctx_get_string(const crux_ctx_t* ctx, const char* name);

// Output & unified logging (thread-safe during crux_app_run)
CRUX_API void        crux_app_print(crux_app_t* app, const char* line);
CRUX_API void        crux_app_print_error(crux_app_t* app, const char* line);
// Safe inline styled print (e.g. "[green bold]OK[/] server [cyan]10.0.0.1[/]"; "[[" escapes "[").
// All text content is sanitized to block raw ANSI/CSI/OSC/C1/BiDi injection.
CRUX_API void        crux_app_print_styled(crux_app_t* app, const char* markup);
// Safe display-width-aligned Unicode table print.
// headers may be NULL (headerless table). cells is a row-major flat array of (row_count * col_count) strings.
CRUX_API void        crux_app_print_table(crux_app_t* app,
                                          const char* const* headers,
                                          size_t col_count,
                                          const char* const* cells,
                                          size_t row_count);
CRUX_API void        crux_app_clear(crux_app_t* app);
CRUX_API void        crux_app_log(crux_app_t* app,
                                  crux_log_level_t level,
                                  const char* source,
                                  const char* message);

// Live status bar & progress gauge (thread-safe during crux_app_run; no-op in non-TTY mode).
// Passing NULL or "" to crux_app_clear_status clears all status entries.
// ratio is clamped to [0.0, 1.0] (NaN -> 0.0); label and detail may be NULL.
CRUX_API void        crux_app_set_status(crux_app_t* app, const char* key, const char* value);
CRUX_API void        crux_app_clear_status(crux_app_t* app, const char* key);
CRUX_API void        crux_app_set_progress(crux_app_t* app,
                                           const char* label,
                                           double ratio,
                                           const char* detail);
CRUX_API void        crux_app_clear_progress(crux_app_t* app);

// Interactive prompts & list picker (blocking; call from command callbacks, NOT hotkey callbacks).
// Writes NUL-terminated UTF-8 into out_buf (truncated at a UTF-8 boundary if needed).
// Returns true on submit, or false on cancel (Esc/Ctrl+C/EOF/stop) or error.
CRUX_API bool        crux_app_prompt(crux_app_t* app,
                                     const char* title,
                                     const char* placeholder,
                                     bool secret,
                                     char* out_buf,
                                     size_t out_cap);

// Displays a selectable list of count items; returns 0-based index or -1 on cancel/error.
CRUX_API int         crux_app_pick(crux_app_t* app,
                                   const char* title,
                                   const char* const* items,
                                   size_t count);

// Hotkeys & Ctrl+C interrupt hook (must be called before crux_app_run).
// Ownership: dtor(user_data) is invoked on app destruction ONLY if the function returns true.
// Interrupt callback returns true to consume Ctrl+C (stay running), or false to exit.
// Passing callback == NULL clears any previously registered interrupt handler.
CRUX_API bool        crux_app_on_interrupt(crux_app_t* app,
                                           crux_interrupt_cb callback,
                                           void* user_data,
                                           crux_user_data_dtor dtor);

// Supported key_spec: "esc", "ctrl+a".."ctrl+z" (except "ctrl+c"), "f1".."f12" (case-insensitive).
CRUX_API bool        crux_app_bind_key(crux_app_t* app,
                                       const char* key_spec,
                                       crux_key_cb callback,
                                       void* user_data,
                                       crux_user_data_dtor dtor);

#ifdef __cplusplus
}
#endif

#endif // CRUX_C_H
