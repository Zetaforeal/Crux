#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#elif !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <direct.h>
#  include <windows.h>
#else
#  include <unistd.h>
#endif

#include "crux/crux_c.h"

#define CHECK(expr)                                                                  \
    do {                                                                             \
        if (!(expr)) {                                                               \
            fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #expr);        \
            exit(1);                                                                 \
        }                                                                            \
    } while (0)

typedef struct test_state {
    crux_app_t* app;
    int called;
    int destroyed;
    int64_t last_int;
    double last_double;
    bool last_bool;
    char last_str[64];
} test_state_t;

static void state_dtor(void* ud) {
    test_state_t* st = (test_state_t*)ud;
    st->destroyed++;
}

static void on_check(const crux_ctx_t* ctx, void* ud) {
    test_state_t* st = (test_state_t*)ud;
    st->called++;

    CHECK(crux_ctx_has(ctx, "i"));
    CHECK(crux_ctx_has(ctx, "d"));
    CHECK(crux_ctx_has(ctx, "b"));
    CHECK(crux_ctx_has(ctx, "s"));
    CHECK(!crux_ctx_has(ctx, "missing"));

    CHECK(crux_ctx_get_int(ctx, "i", &st->last_int));
    CHECK(crux_ctx_get_double(ctx, "d", &st->last_double));
    CHECK(crux_ctx_get_bool(ctx, "b", &st->last_bool));
    const char* s = crux_ctx_get_string(ctx, "s");
    CHECK(s != NULL);
    strncpy(st->last_str, s, sizeof(st->last_str) - 1);
    st->last_str[sizeof(st->last_str) - 1] = '\0';

    int64_t dummy_i = 0;
    CHECK(!crux_ctx_get_int(ctx, "s", &dummy_i));
    CHECK(!crux_ctx_get_int(NULL, "i", &dummy_i));
    CHECK(crux_ctx_get_string(ctx, "i") == NULL);

    crux_app_print(st->app, "c_check_ok");
    crux_app_print_error(st->app, "c_err_ok");
    crux_app_print_styled(st->app, "[green bold]c_styled_ok[/] [INFO]");
    const char* hdrs[2] = {"Key", "Val"};
    const char* cells[4] = {"k1", "v1", "k2", "v2"};
    crux_app_print_table(st->app, hdrs, 2, cells, 2);
    crux_app_print_table(st->app, NULL, 2, cells, 1);
    crux_app_log(st->app, CRUX_LOG_INFO, "c_test", "logged_from_c11");
}

static void on_shutdown(const crux_ctx_t* ctx, void* ud) {
    (void)ctx;
    crux_app_t* app = (crux_app_t*)ud;
    crux_app_stop(app);
}

static bool on_interrupt_test(void* ud) {
    (void)ud;
    return true;
}

static void on_key_test(void* ud) {
    (void)ud;
}

static void on_wizard(const crux_ctx_t* ctx, void* ud) {
    (void)ctx;
    crux_app_t* app = (crux_app_t*)ud;
    char buf[64];
    CHECK(crux_app_prompt(app, "Secret", "enter", true, buf, sizeof(buf)));
    CHECK(strcmp(buf, "topsecret") == 0);
    const char* items[2] = {"First", "Second"};
    CHECK(crux_app_pick(app, "Pick", items, 2) == 1);
}

int main(void) {
    crux_app_destroy(NULL);
    crux_app_stop(NULL);
    CHECK(crux_abi_version() == CRUX_ABI_VERSION);
    CHECK(crux_app_run(NULL) != 0);
    CHECK(!crux_app_set_banner(NULL, "x"));
    CHECK(!crux_app_command(NULL, "a", "d", on_check, NULL));

    char tmp_dir[256];
#ifdef _WIN32
    char tmp_root[200];
    DWORD tlen = GetTempPathA((DWORD)sizeof(tmp_root), tmp_root);
    CHECK(tlen > 0 && tlen < sizeof(tmp_root));
    snprintf(tmp_dir, sizeof(tmp_dir), "%scrux_c11_%lu", tmp_root, (unsigned long)GetCurrentProcessId());
    (void)_mkdir(tmp_dir);
#else
    const char* tmp_base = getenv("TMPDIR");
    snprintf(tmp_dir, sizeof(tmp_dir), "%s/crux_c11_XXXXXX",
             (tmp_base && tmp_base[0] != '\0') ? tmp_base : "/tmp");
    CHECK(mkdtemp(tmp_dir) != NULL);
#endif

    char log_path[320];
    char hist_path[320];
    snprintf(log_path, sizeof(log_path), "%s/test.log", tmp_dir);
    snprintf(hist_path, sizeof(hist_path), "%s/test.hist", tmp_dir);

    crux_app_t* app = crux_app_create("C11Test");
    CHECK(app != NULL);
    CHECK(crux_app_set_banner(app, "C11"));
    CHECK(crux_app_set_log_file(app, log_path));
    crux_app_set_log_level(app, CRUX_LOG_DEBUG);
    CHECK(crux_app_set_history_file(app, hist_path));

    test_state_t st;
    memset(&st, 0, sizeof(st));
    st.app = app;

    CHECK(crux_app_command_ex(
        app,
        "check [--i: int=42] [--d: double=3.5] [--b: bool=true] [--s: string=hello]",
        "Verify all C-ABI types",
        on_check,
        &st,
        state_dtor));

    CHECK(crux_app_command(app, "shutdown", "Stop app via C ABI", on_shutdown, app));
    CHECK(crux_app_command(app, "wizard", "Interactive test", on_wizard, app));

    test_state_t key_state;
    memset(&key_state, 0, sizeof(key_state));
    test_state_t int_state;
    memset(&int_state, 0, sizeof(int_state));
    CHECK(crux_app_on_interrupt(app, on_interrupt_test, &int_state, state_dtor));
    CHECK(crux_app_bind_key(app, "ctrl+k", on_key_test, &key_state, state_dtor));

    test_state_t rejected;
    memset(&rejected, 0, sizeof(rejected));
    CHECK(crux_last_error() != NULL);
    CHECK(crux_last_error()[0] == '\0');
    CHECK(!crux_app_bind_key(app, "ctrl+c", on_key_test, &rejected, state_dtor));
    CHECK(rejected.destroyed == 0);
    CHECK(strstr(crux_last_error(), "on_interrupt") != NULL);
    CHECK(!crux_app_command_ex(app, "help", "overwrite attempt", on_check, &rejected, state_dtor));
    CHECK(rejected.destroyed == 0);
    CHECK(strstr(crux_last_error(), "conflicts") != NULL);
    CHECK(!crux_app_disable_builtin(app, "bogus"));
    CHECK(strstr(crux_last_error(), "unknown built-in") != NULL);
    CHECK(crux_app_disable_builtin(app, "history"));
    CHECK(crux_app_command(app, "history", "custom history", on_shutdown, app));
    CHECK(crux_app_disable_builtin(app, "history"));
    CHECK(!crux_app_command_ex(app, "bad [--x: bogus=1]", "bad type", on_check, &rejected, state_dtor));
    CHECK(rejected.destroyed == 0);
    CHECK(strstr(crux_last_error(), "invalid argument slot") != NULL);
    CHECK(crux_app_set_banner(app, "ClearedAfterSuccess"));
    CHECK(crux_last_error()[0] == '\0');

    crux_app_set_status(app, "phase", "INIT");
    crux_app_set_progress(app, "Sync", 0.5, "50/100");
    crux_app_set_progress(app, "Sync", 1.0, NULL);
    crux_app_clear_progress(app);
    crux_app_clear_status(app, "phase");
    crux_app_clear_status(app, NULL);

    /* Feed non-TTY REPL commands through a self-contained pipe so ctest needs no external stdin. */
    const char* script = "check\ncheck --s world --b false --d 1.25 --i 7\nwizard\ntopsecret\n2\nshutdown\n";
    size_t total_len = strlen(script);
#ifdef _WIN32
    HANDLE saved_stdin = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE rd_h = NULL, wr_h = NULL;
    CHECK(CreatePipe(&rd_h, &wr_h, NULL, 0) != 0);
    DWORD written = 0;
    CHECK(WriteFile(wr_h, script, (DWORD)total_len, &written, NULL) != 0);
    CHECK(written == (DWORD)total_len);
    CloseHandle(wr_h);
    CHECK(SetStdHandle(STD_INPUT_HANDLE, rd_h) != 0);
#else
    int pfd[2] = {-1, -1};
    CHECK(pipe(pfd) == 0);
    size_t off = 0;
    while (off < total_len) {
        ssize_t n = write(pfd[1], script + off, total_len - off);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        CHECK(n > 0);
        off += (size_t)n;
    }
    close(pfd[1]);
    if (pfd[0] != STDIN_FILENO) {
        CHECK(dup2(pfd[0], STDIN_FILENO) >= 0);
        close(pfd[0]);
    }
#endif

    int rc = crux_app_run(app);
#ifdef _WIN32
    SetStdHandle(STD_INPUT_HANDLE, saved_stdin);
    CloseHandle(rd_h);
#endif
    CHECK(rc == 0);
    CHECK(st.called == 2);
    CHECK(st.last_int == 7);
    CHECK(fabs(st.last_double - 1.25) < 1e-9);
    CHECK(st.last_bool == false);
    CHECK(strcmp(st.last_str, "world") == 0);

    crux_app_destroy(app);
    CHECK(st.destroyed == 1);
    CHECK(key_state.destroyed == 1);
    CHECK(int_state.destroyed == 1);
    CHECK(rejected.destroyed == 0);

    remove(log_path);
    remove(hist_path);
#ifdef _WIN32
    _rmdir(tmp_dir);
#else
    rmdir(tmp_dir);
#endif
    puts("[PASS] test_c_abi");
    return 0;
}
