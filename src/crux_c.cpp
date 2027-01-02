#include "crux/crux_c.h"

#include <algorithm>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "crux/App.hpp"
#include "Text_Sanitize.hpp"

struct crux_app {
    crux::App impl;
    explicit crux_app(std::string name) : impl(std::move(name)) {}
};

struct crux_ctx {
    const crux::CommandContext* impl = nullptr;
};

namespace {

thread_local std::string g_last_error;

void clear_last_error() noexcept {
    g_last_error.clear();
}

void set_last_error(std::string_view msg) noexcept {
    try {
        g_last_error.assign(msg);
    } catch (...) {
        g_last_error.clear();
    }
}

void set_last_error(const char* msg) noexcept {
    set_last_error(std::string_view(msg ? msg : ""));
}

crux::LogLevel to_cpp_level(crux_log_level_t level) noexcept {
    switch (level) {
        case CRUX_LOG_DEBUG: return crux::LogLevel::Debug;
        case CRUX_LOG_INFO:  return crux::LogLevel::Info;
        case CRUX_LOG_WARN:  return crux::LogLevel::Warn;
        case CRUX_LOG_ERROR: return crux::LogLevel::Error;
    }
    return crux::LogLevel::Info;
}

// Adopts user_data with dtor ONLY if register_fn returns true (prevents double-free on error).
template <typename RegisterFn>
bool register_with_owned_data(void* user_data,
                              crux_user_data_dtor dtor,
                              RegisterFn&& register_fn) {
    if (!dtor || !user_data) {
        return register_fn(std::shared_ptr<void>{}, user_data);
    }
    auto adopted = std::make_shared<bool>(false);
    std::shared_ptr<void> owned_data(user_data, [dtor, adopted](void* ptr) {
        if (*adopted && ptr) {
            dtor(ptr);
        }
    });
    const bool ok = register_fn(owned_data, owned_data.get());
    if (ok) {
        *adopted = true;
    }
    return ok;
}

} // namespace

extern "C" {

uint32_t crux_abi_version(void) {
    static_assert(CRUX_ABI_VERSION_MAJOR <= 255U &&
                  CRUX_ABI_VERSION_MINOR <= 255U &&
                  CRUX_ABI_VERSION_PATCH <= 255U,
                  "CRUX_ABI_VERSION components must fit in 0..255");
    return CRUX_ABI_VERSION;
}

const char* crux_last_error(void) {
    return g_last_error.c_str();
}

crux_app_t* crux_app_create(const char* name) {
    clear_last_error();
    try {
        return new crux_app((name && name[0] != '\0') ? name : "Crux");
    } catch (const std::exception& e) {
        set_last_error(e.what());
        return nullptr;
    } catch (...) {
        set_last_error("unknown error creating app");
        return nullptr;
    }
}

void crux_app_destroy(crux_app_t* app) {
    delete app;
}

int crux_app_run(crux_app_t* app) {
    clear_last_error();
    if (!app) {
        set_last_error("app must not be null");
        return -1;
    }
    try {
        const int rc = app->impl.run();
        if (rc == 0) {
            clear_last_error();
        } else if (rc == -1) {
            set_last_error("app is already running");
        } else {
            set_last_error("app exited with non-zero status");
        }
        return rc;
    } catch (const std::exception& e) {
        set_last_error(e.what());
        return -1;
    } catch (...) {
        set_last_error("unknown error running app");
        return -1;
    }
}

void crux_app_stop(crux_app_t* app) {
    if (!app) return;
    try {
        app->impl.stop();
    } catch (...) {
    }
}

bool crux_app_set_log_file(crux_app_t* app, const char* path) {
    clear_last_error();
    if (!app || !path) {
        set_last_error("app and path must not be null");
        return false;
    }
    try {
        if (!app->impl.logger().set_log_file(path)) {
            set_last_error(std::string("failed to open log file: ") + path);
            return false;
        }
        return true;
    } catch (const std::exception& e) {
        set_last_error(e.what());
        return false;
    } catch (...) {
        set_last_error("unknown error setting log file");
        return false;
    }
}

void crux_app_set_log_level(crux_app_t* app, crux_log_level_t level) {
    if (!app) return;
    try {
        app->impl.logger().set_min_level(to_cpp_level(level));
    } catch (...) {
    }
}

bool crux_app_set_history_file(crux_app_t* app, const char* path) {
    clear_last_error();
    if (!app || !path) {
        set_last_error("app and path must not be null");
        return false;
    }
    if (app->impl.is_running()) {
        set_last_error("cannot set history file while app is running");
        return false;
    }
    try {
        app->impl.set_history_file(path);
        return true;
    } catch (const std::exception& e) {
        set_last_error(e.what());
        return false;
    } catch (...) {
        set_last_error("unknown error setting history file");
        return false;
    }
}

bool crux_app_set_banner(crux_app_t* app, const char* banner_text) {
    clear_last_error();
    if (!app || !banner_text) {
        set_last_error("app and banner_text must not be null");
        return false;
    }
    if (app->impl.is_running()) {
        set_last_error("cannot set banner while app is running");
        return false;
    }
    try {
        app->impl.set_banner(banner_text);
        return true;
    } catch (const std::exception& e) {
        set_last_error(e.what());
        return false;
    } catch (...) {
        set_last_error("unknown error setting banner");
        return false;
    }
}

bool crux_app_disable_builtin(crux_app_t* app, const char* name) {
    clear_last_error();
    if (!app || !name) {
        set_last_error("app and name must not be null");
        return false;
    }
    try {
        std::string err;
        if (!app->impl.disable_builtin(name, &err)) {
            set_last_error(err.empty() ? std::string_view("failed to disable built-in command")
                                       : std::string_view(err));
            return false;
        }
        return true;
    } catch (const std::exception& e) {
        set_last_error(e.what());
        return false;
    } catch (...) {
        set_last_error("unknown error disabling built-in command");
        return false;
    }
}

bool crux_app_command(crux_app_t* app,
                      const char* pattern,
                      const char* description,
                      crux_cmd_cb callback,
                      void* user_data) {
    return crux_app_command_ex(app, pattern, description, callback, user_data, nullptr);
}

bool crux_app_command_ex(crux_app_t* app,
                         const char* pattern,
                         const char* description,
                         crux_cmd_cb callback,
                         void* user_data,
                         crux_user_data_dtor dtor) {
    clear_last_error();
    if (!app || !pattern || !callback) {
        set_last_error("app, pattern, and callback must not be null");
        return false;
    }
    try {
        std::string desc = description ? description : "";
        std::string err;
        const bool ok = register_with_owned_data(
            user_data, dtor,
            [&](std::shared_ptr<void> owned, void* raw) {
                return app->impl.register_command(
                    pattern,
                    std::move(desc),
                    [callback, owned = std::move(owned), raw](const crux::CommandContext& cpp_ctx) {
                        crux_ctx c_ctx{&cpp_ctx};
                        callback(&c_ctx, raw);
                    },
                    &err);
            });
        if (!ok) {
            set_last_error(err.empty() ? std::string_view("failed to register command") : std::string_view(err));
        }
        return ok;
    } catch (const std::exception& e) {
        set_last_error(e.what());
        return false;
    } catch (...) {
        set_last_error("unknown error registering command");
        return false;
    }
}

bool crux_ctx_has(const crux_ctx_t* ctx, const char* name) {
    if (!ctx || !ctx->impl || !name) return false;
    try {
        return ctx->impl->has(name);
    } catch (...) {
        return false;
    }
}

bool crux_ctx_get_int(const crux_ctx_t* ctx, const char* name, int64_t* out) {
    if (!ctx || !ctx->impl || !name || !out) return false;
    return ctx->impl->try_get_int(name, *out);
}

bool crux_ctx_get_double(const crux_ctx_t* ctx, const char* name, double* out) {
    if (!ctx || !ctx->impl || !name || !out) return false;
    return ctx->impl->try_get_double(name, *out);
}

bool crux_ctx_get_bool(const crux_ctx_t* ctx, const char* name, bool* out) {
    if (!ctx || !ctx->impl || !name || !out) return false;
    return ctx->impl->try_get_bool(name, *out);
}

const char* crux_ctx_get_string(const crux_ctx_t* ctx, const char* name) {
    if (!ctx || !ctx->impl || !name) return nullptr;
    const std::string* s = ctx->impl->try_get_string(name);
    return s ? s->c_str() : nullptr;
}

void crux_app_print(crux_app_t* app, const char* line) {
    if (!app || !line) return;
    try {
        app->impl.print(line);
    } catch (...) {
    }
}

void crux_app_print_error(crux_app_t* app, const char* line) {
    if (!app || !line) return;
    try {
        app->impl.print_error(line);
    } catch (...) {
    }
}

void crux_app_print_styled(crux_app_t* app, const char* markup) {
    if (!app || !markup) return;
    try {
        app->impl.print_styled(markup);
    } catch (...) {
    }
}

void crux_app_print_table(crux_app_t* app,
                          const char* const* headers,
                          size_t col_count,
                          const char* const* cells,
                          size_t row_count) {
    if (!app || col_count == 0) return;
    try {
        const std::size_t eff_cols = std::min<std::size_t>(col_count, crux::kMaxTableCols);
        const std::size_t eff_rows = (cells != nullptr) ? std::min<std::size_t>(row_count, crux::kMaxTableRows) : 0;

        std::vector<std::string> hdr_vec;
        if (headers != nullptr) {
            hdr_vec.reserve(eff_cols);
            for (std::size_t c = 0; c < eff_cols; ++c) {
                hdr_vec.emplace_back(headers[c] ? headers[c] : "");
            }
        }

        std::vector<std::vector<std::string>> row_vec;
        if (eff_rows > 0 && eff_rows <= (std::numeric_limits<std::size_t>::max() / col_count)) {
            row_vec.reserve(eff_rows);
            for (std::size_t r = 0; r < eff_rows; ++r) {
                std::vector<std::string> row;
                row.reserve(eff_cols);
                const std::size_t base = r * col_count;
                for (std::size_t c = 0; c < eff_cols; ++c) {
                    const char* val = cells[base + c];
                    row.emplace_back(val ? val : "");
                }
                row_vec.push_back(std::move(row));
            }
        }

        app->impl.print_table(hdr_vec, row_vec);
    } catch (...) {
    }
}

void crux_app_clear(crux_app_t* app) {
    if (!app) return;
    try {
        app->impl.clear_console();
    } catch (...) {
    }
}

void crux_app_log(crux_app_t* app,
                  crux_log_level_t level,
                  const char* source,
                  const char* message) {
    if (!app || !source || !message) return;
    try {
        app->impl.logger().log(to_cpp_level(level), source, message);
    } catch (...) {
    }
}

void crux_app_set_status(crux_app_t* app, const char* key, const char* value) {
    if (!app || !key || !value) return;
    try {
        app->impl.set_status(key, value);
    } catch (...) {
    }
}

void crux_app_clear_status(crux_app_t* app, const char* key) {
    if (!app) return;
    try {
        app->impl.clear_status(key ? std::string_view(key) : std::string_view{});
    } catch (...) {
    }
}

void crux_app_set_progress(crux_app_t* app,
                           const char* label,
                           double ratio,
                           const char* detail) {
    if (!app) return;
    try {
        app->impl.set_progress(label ? std::string_view(label) : std::string_view{},
                               ratio,
                               detail ? std::string_view(detail) : std::string_view{});
    } catch (...) {
    }
}

void crux_app_clear_progress(crux_app_t* app) {
    if (!app) return;
    try {
        app->impl.clear_progress();
    } catch (...) {
    }
}

bool crux_app_prompt(crux_app_t* app,
                     const char* title,
                     const char* placeholder,
                     bool secret,
                     char* out_buf,
                     size_t out_cap) {
    clear_last_error();
    if (!app || !out_buf || out_cap == 0) {
        set_last_error("app, out_buf must not be null and out_cap must be > 0");
        return false;
    }
    out_buf[0] = '\0';
    if (!app->impl.is_running()) {
        set_last_error("app is not running");
        return false;
    }
    try {
        auto res = app->impl.prompt(title ? std::string_view(title) : std::string_view{},
                                    placeholder ? std::string_view(placeholder) : std::string_view{},
                                    secret);
        if (!res) {
            return false;
        }
        std::size_t copy_len = res->size();
        const std::size_t max_len = out_cap - 1;
        if (copy_len > max_len) {
            copy_len = max_len;
            while (copy_len > 0 &&
                   (static_cast<unsigned char>((*res)[copy_len]) & 0xC0) == 0x80) {
                --copy_len;
            }
        }
        if (copy_len > 0) {
            std::memcpy(out_buf, res->data(), copy_len);
        }
        out_buf[copy_len] = '\0';
        if (secret) {
            crux::detail::wipe_string(*res);
        }
        return true;
    } catch (const std::exception& e) {
        set_last_error(e.what());
        return false;
    } catch (...) {
        set_last_error("unknown error during prompt");
        return false;
    }
}

int crux_app_pick(crux_app_t* app,
                  const char* title,
                  const char* const* items,
                  size_t count) {
    clear_last_error();
    if (!app || !items || count == 0) {
        set_last_error("app and items must not be null and count must be > 0");
        return -1;
    }
    if (!app->impl.is_running()) {
        set_last_error("app is not running");
        return -1;
    }
    try {
        std::vector<std::string> vec;
        vec.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            vec.emplace_back(items[i] ? items[i] : "");
        }
        auto idx = app->impl.pick(title ? std::string_view(title) : std::string_view{}, vec);
        if (!idx || *idx > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            return -1;
        }
        return static_cast<int>(*idx);
    } catch (const std::exception& e) {
        set_last_error(e.what());
        return -1;
    } catch (...) {
        set_last_error("unknown error during pick");
        return -1;
    }
}

bool crux_app_on_interrupt(crux_app_t* app,
                           crux_interrupt_cb callback,
                           void* user_data,
                           crux_user_data_dtor dtor) {
    clear_last_error();
    if (!app) {
        set_last_error("app must not be null");
        return false;
    }
    try {
        std::string err;
        bool ok = false;
        if (!callback) {
            ok = app->impl.set_interrupt_handler(nullptr, &err);
        } else {
            ok = register_with_owned_data(
                user_data, dtor,
                [&](std::shared_ptr<void> owned, void* raw) {
                    return app->impl.set_interrupt_handler(
                        [callback, owned = std::move(owned), raw]() -> bool { return callback(raw); },
                        &err);
                });
        }
        if (!ok) {
            set_last_error(err.empty() ? std::string_view("failed to set interrupt handler")
                                       : std::string_view(err));
        }
        return ok;
    } catch (const std::exception& e) {
        set_last_error(e.what());
        return false;
    } catch (...) {
        set_last_error("unknown error setting interrupt handler");
        return false;
    }
}

bool crux_app_bind_key(crux_app_t* app,
                       const char* key_spec,
                       crux_key_cb callback,
                       void* user_data,
                       crux_user_data_dtor dtor) {
    clear_last_error();
    if (!app || !key_spec || !callback) {
        set_last_error("app, key_spec, and callback must not be null");
        return false;
    }
    try {
        std::string err;
        const bool ok = register_with_owned_data(
            user_data, dtor,
            [&](std::shared_ptr<void> owned, void* raw) {
                return app->impl.bind_key(
                    key_spec,
                    [callback, owned = std::move(owned), raw]() { callback(raw); },
                    &err);
            });
        if (!ok) {
            set_last_error(err.empty() ? std::string_view("failed to bind key")
                                       : std::string_view(err));
        }
        return ok;
    } catch (const std::exception& e) {
        set_last_error(e.what());
        return false;
    } catch (...) {
        set_last_error("unknown error binding key");
        return false;
    }
}

} // extern "C"
