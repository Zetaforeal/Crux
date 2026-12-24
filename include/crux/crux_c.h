#ifndef CRUX_C_H
#define CRUX_C_H

#include <stdbool.h>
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

#ifdef __cplusplus
}
#endif

#endif // CRUX_C_H
