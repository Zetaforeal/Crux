#include "crux/crux_c.h"

#include <memory>
#include <string>

#include "crux/App.hpp"

struct crux_app {
    crux::App impl;
    explicit crux_app(std::string name) : impl(std::move(name)) {}
};

struct crux_ctx {
    const crux::CommandContext* impl = nullptr;
};

namespace {

crux::LogLevel to_cpp_level(crux_log_level_t level) noexcept {
    switch (level) {
        case CRUX_LOG_DEBUG: return crux::LogLevel::Debug;
        case CRUX_LOG_INFO:  return crux::LogLevel::Info;
        case CRUX_LOG_WARN:  return crux::LogLevel::Warn;
        case CRUX_LOG_ERROR: return crux::LogLevel::Error;
    }
    return crux::LogLevel::Info;
}

} // namespace

extern "C" {

crux_app_t* crux_app_create(const char* name) {
    try {
        return new crux_app((name && name[0] != '\0') ? name : "Crux");
    } catch (...) {
        return nullptr;
    }
}

void crux_app_destroy(crux_app_t* app) {
    delete app;
}

int crux_app_run(crux_app_t* app) {
    if (!app) return -1;
    try {
        return app->impl.run();
    } catch (...) {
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
    if (!app || !path) return false;
    try {
        return app->impl.logger().set_log_file(path);
    } catch (...) {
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
    if (!app || !path || app->impl.is_running()) return false;
    try {
        app->impl.set_history_file(path);
        return true;
    } catch (...) {
        return false;
    }
}

bool crux_app_set_banner(crux_app_t* app, const char* banner_text) {
    if (!app || !banner_text || app->impl.is_running()) return false;
    try {
        app->impl.set_banner(banner_text);
        return true;
    } catch (...) {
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
    if (!app || !pattern || !callback || app->impl.is_running()) {
        return false;
    }
    try {
        std::string desc = description ? description : "";

        // Fast path: no destructor needed, avoid shared_ptr control block allocation.
        if (!dtor || !user_data) {
            return app->impl.register_command(
                pattern,
                std::move(desc),
                [callback, user_data](const crux::CommandContext& cpp_ctx) {
                    crux_ctx c_ctx{&cpp_ctx};
                    callback(&c_ctx, user_data);
                });
        }

        // Adopt user_data ONLY if registration succeeds (prevents double-free on error).
        auto adopted = std::make_shared<bool>(false);
        std::shared_ptr<void> owned_data(user_data, [dtor, adopted](void* ptr) {
            if (*adopted && ptr) {
                dtor(ptr);
            }
        });

        const bool ok = app->impl.register_command(
            pattern,
            std::move(desc),
            [callback, owned_data](const crux::CommandContext& cpp_ctx) {
                crux_ctx c_ctx{&cpp_ctx};
                callback(&c_ctx, owned_data.get());
            });
        if (ok) {
            *adopted = true;
        }
        return ok;
    } catch (...) {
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

} // extern "C"
