#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <time.h>
#endif

#include "crux/crux_c.h"

static void sleep_seconds(double seconds) {
    if (seconds <= 0.0) {
        return;
    }
#ifdef _WIN32
    DWORD ms = (DWORD)(seconds * 1000.0);
    if (ms == 0) {
        ms = 1;
    }
    Sleep(ms);
#else
    struct timespec ts;
    ts.tv_sec = (time_t)seconds;
    ts.tv_nsec = (long)((seconds - (double)ts.tv_sec) * 1e9);
    if (ts.tv_nsec < 0) {
        ts.tv_nsec = 0;
    }
    nanosleep(&ts, NULL);
#endif
}

static void on_ping(const crux_ctx_t* ctx, void* user_data) {
    crux_app_t* app = (crux_app_t*)user_data;

    const char* content = crux_ctx_get_string(ctx, "content");
    int64_t count = 1;
    double interval_sec = 0.0;
    if (!content) {
        content = "pong";
    }
    crux_ctx_get_int(ctx, "count", &count);
    crux_ctx_get_double(ctx, "interval", &interval_sec);

    char buf[256];
    snprintf(buf, sizeof(buf),
             "start: content='%s' count=%" PRId64 " interval=%.3fs",
             content, count, interval_sec);
    crux_app_log(app, CRUX_LOG_INFO, "ping", buf);

    for (int64_t i = 0; i < count; ++i) {
        if (i > 0 && interval_sec > 0.0) {
            sleep_seconds(interval_sec);
        }
        snprintf(buf, sizeof(buf), "[%" PRId64 "/%" PRId64 "] %s", i + 1, count, content);
        crux_app_print(app, buf);
    }

    crux_app_log(app, CRUX_LOG_INFO, "ping", "done");
}

int main(void) {
    crux_app_t* app = crux_app_create("PingC");
    if (!app) {
        return 1;
    }
    crux_app_set_log_file(app, "ping_c.log");

    if (!crux_app_command(
            app,
            "ping [--content: string=pong] [--count: int(1..1000)=1] [--interval: double(0..60)=0.0]",
            "Send pings with optional named parameters",
            on_ping,
            app)) {
        crux_app_destroy(app);
        return 1;
    }

    int rc = crux_app_run(app);
    crux_app_destroy(app);
    return rc;
}
