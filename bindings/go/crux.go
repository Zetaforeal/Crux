package crux

/*
#cgo CFLAGS: -I${SRCDIR}/../../include
#cgo LDFLAGS: -lcrux

#include <stdlib.h>
#include <string.h>
#include "crux/crux_c.h"

extern void cruxGoCmdCallback(crux_ctx_t* ctx, uintptr_t handle);
extern void cruxGoDtorCallback(uintptr_t handle);
extern bool cruxGoInterruptCallback(uintptr_t handle);
extern void cruxGoKeyCallback(uintptr_t handle);

static void crux_go_cmd_trampoline(const crux_ctx_t* ctx, void* user_data) {
	cruxGoCmdCallback((crux_ctx_t*)ctx, (uintptr_t)user_data);
}

static void crux_go_dtor_trampoline(void* user_data) {
	cruxGoDtorCallback((uintptr_t)user_data);
}

static bool crux_go_interrupt_trampoline(void* user_data) {
	return cruxGoInterruptCallback((uintptr_t)user_data);
}

static void crux_go_key_trampoline(void* user_data) {
	cruxGoKeyCallback((uintptr_t)user_data);
}

static bool crux_go_register_command(crux_app_t* app,
                                     const char* pattern,
                                     const char* description,
                                     uintptr_t handle) {
	return crux_app_command_ex(app, pattern, description,
	                           crux_go_cmd_trampoline,
	                           (void*)handle,
	                           crux_go_dtor_trampoline);
}

static bool crux_go_on_interrupt(crux_app_t* app, uintptr_t handle) {
	return crux_app_on_interrupt(app,
	                             crux_go_interrupt_trampoline,
	                             (void*)handle,
	                             crux_go_dtor_trampoline);
}

static bool crux_go_bind_key(crux_app_t* app, const char* key_spec, uintptr_t handle) {
	return crux_app_bind_key(app, key_spec,
	                         crux_go_key_trampoline,
	                         (void*)handle,
	                         crux_go_dtor_trampoline);
}

static int crux_go_pick(crux_app_t* app,
                        const char* title,
                        const char* flat_items,
                        size_t count) {
	if (count == 0 || !flat_items) {
		return -1;
	}
	const char** ptrs = (const char**)malloc(count * sizeof(const char*));
	if (!ptrs) {
		return -1;
	}
	const char* p = flat_items;
	for (size_t i = 0; i < count; ++i) {
		ptrs[i] = p;
		p += strlen(p) + 1;
	}
	int idx = crux_app_pick(app, title, ptrs, count);
	free(ptrs);
	return idx;
}

static void crux_go_print_table(crux_app_t* app,
                                const char* flat_headers,
                                size_t col_count,
                                const char* flat_cells,
                                size_t row_count) {
	if (!app || col_count == 0) {
		return;
	}
	const char** hdr_ptrs = NULL;
	if (flat_headers) {
		if (col_count > ((size_t)-1) / sizeof(const char*)) {
			return;
		}
		hdr_ptrs = (const char**)malloc(col_count * sizeof(const char*));
		if (!hdr_ptrs) {
			return;
		}
		const char* p = flat_headers;
		for (size_t c = 0; c < col_count; ++c) {
			hdr_ptrs[c] = p;
			p += strlen(p) + 1;
		}
	}
	const char** cell_ptrs = NULL;
	if (row_count > 0 && flat_cells) {
		if (row_count > ((size_t)-1) / col_count) {
			free(hdr_ptrs);
			return;
		}
		size_t total = row_count * col_count;
		if (total > ((size_t)-1) / sizeof(const char*)) {
			free(hdr_ptrs);
			return;
		}
		cell_ptrs = (const char**)malloc(total * sizeof(const char*));
		if (!cell_ptrs) {
			free(hdr_ptrs);
			return;
		}
		const char* p = flat_cells;
		for (size_t i = 0; i < total; ++i) {
			cell_ptrs[i] = p;
			p += strlen(p) + 1;
		}
	}
	crux_app_print_table(app, hdr_ptrs, col_count, cell_ptrs, row_count);
	free(cell_ptrs);
	free(hdr_ptrs);
}
*/
import "C"

import (
	"bytes"
	"errors"
	"fmt"
	"runtime"
	"runtime/cgo"
	"strings"
	"sync"
	"unsafe"
)

// LogLevel mirrors crux_log_level_t.
type LogLevel int32

const (
	LogDebug LogLevel = C.CRUX_LOG_DEBUG
	LogInfo  LogLevel = C.CRUX_LOG_INFO
	LogWarn  LogLevel = C.CRUX_LOG_WARN
	LogError LogLevel = C.CRUX_LOG_ERROR
)

func validLogLevel(level LogLevel) bool {
	return level >= LogDebug && level <= LogError
}

var (
	ErrEmbeddedNul     = errors.New("crux: embedded NUL byte is not allowed")
	ErrAppClosed       = errors.New("crux: app is closed")
	ErrAlreadyStarted  = errors.New("crux: app has already started")
	ErrCreateFailed    = errors.New("crux: failed to create app")
	ErrNilHandler      = errors.New("crux: command handler cannot be nil")
	ErrInvalidCommand  = errors.New("crux: failed to register command")
	ErrInvalidLogLevel = errors.New("crux: invalid log level")
	ErrConfigFailed    = errors.New("crux: configuration call failed")
)

// Handler is invoked when a registered command is executed.
// The provided Context is valid only for the duration of the callback.
type Handler func(ctx *Context)

type cmdEntry struct {
	app     *App
	handler Handler
}

type interruptEntry struct {
	app     *App
	handler func() bool
}

type keyEntry struct {
	app     *App
	handler func()
}

// Context provides read-only access to parsed command arguments.
// It is invalidated automatically when the command callback returns.
type Context struct {
	mu  sync.RWMutex
	ptr *C.crux_ctx_t
}

func (c *Context) invalidate() {
	c.mu.Lock()
	c.ptr = nil
	c.mu.Unlock()
}

// toCBytes converts s into a NUL-terminated Go byte slice for transient C calls.
// None of the crux_* C ABI functions retain input const char* pointers past return,
// so passing &b[0] avoids C.CString/C.free cgo round-trips and C heap allocations.
func toCBytes(s string) ([]byte, error) {
	if strings.IndexByte(s, 0) >= 0 {
		return nil, ErrEmbeddedNul
	}
	b := make([]byte, len(s)+1)
	copy(b, s)
	return b, nil
}

func cPtr(b []byte) *C.char {
	return (*C.char)(unsafe.Pointer(&b[0]))
}

// Has reports whether the named argument was provided or has a default value.
func (c *Context) Has(name string) bool {
	if c == nil {
		return false
	}
	bName, err := toCBytes(name)
	if err != nil {
		return false
	}
	c.mu.RLock()
	defer c.mu.RUnlock()
	if c.ptr == nil {
		return false
	}
	return bool(C.crux_ctx_has(c.ptr, cPtr(bName)))
}

// Int returns the named int64 argument, or (0, false) if missing, wrong type, or invalidated.
func (c *Context) Int(name string) (int64, bool) {
	if c == nil {
		return 0, false
	}
	bName, err := toCBytes(name)
	if err != nil {
		return 0, false
	}
	c.mu.RLock()
	defer c.mu.RUnlock()
	if c.ptr == nil {
		return 0, false
	}
	var out C.int64_t
	if !C.crux_ctx_get_int(c.ptr, cPtr(bName), &out) {
		return 0, false
	}
	return int64(out), true
}

// Float returns the named float64 argument, or (0, false) if missing, wrong type, or invalidated.
func (c *Context) Float(name string) (float64, bool) {
	if c == nil {
		return 0, false
	}
	bName, err := toCBytes(name)
	if err != nil {
		return 0, false
	}
	c.mu.RLock()
	defer c.mu.RUnlock()
	if c.ptr == nil {
		return 0, false
	}
	var out C.double
	if !C.crux_ctx_get_double(c.ptr, cPtr(bName), &out) {
		return 0, false
	}
	return float64(out), true
}

// Bool returns the named boolean argument, or (false, false) if missing, wrong type, or invalidated.
func (c *Context) Bool(name string) (bool, bool) {
	if c == nil {
		return false, false
	}
	bName, err := toCBytes(name)
	if err != nil {
		return false, false
	}
	c.mu.RLock()
	defer c.mu.RUnlock()
	if c.ptr == nil {
		return false, false
	}
	var out C.bool
	if !C.crux_ctx_get_bool(c.ptr, cPtr(bName), &out) {
		return false, false
	}
	return bool(out), true
}

// String returns a Go-owned copy of the named string or enum argument,
// or ("", false) if missing, wrong type, or invalidated.
func (c *Context) String(name string) (string, bool) {
	if c == nil {
		return "", false
	}
	bName, err := toCBytes(name)
	if err != nil {
		return "", false
	}
	c.mu.RLock()
	defer c.mu.RUnlock()
	if c.ptr == nil {
		return "", false
	}
	raw := C.crux_ctx_get_string(c.ptr, cPtr(bName))
	if raw == nil {
		return "", false
	}
	return C.GoString(raw), true
}

// App is a Crux TUI application backed by libcrux.
// Call Close when done to release native resources and command handles.
type App struct {
	mu           sync.RWMutex
	ptr          *C.crux_app_t
	started      bool
	running      bool
	inFlight     int
	closePending bool
}

func wrapLastError(sentinel error) error {
	if p := C.crux_last_error(); p != nil {
		if msg := C.GoString(p); msg != "" {
			return fmt.Errorf("%w: %s", sentinel, msg)
		}
	}
	return sentinel
}

// ABIVersion returns the runtime libcrux ABI version as (major, minor, patch).
func ABIVersion() (major, minor, patch int) {
	packed := uint32(C.crux_abi_version())
	return int((packed >> 16) & 0xFF), int((packed >> 8) & 0xFF), int(packed & 0xFF)
}

// NewApp creates a new Crux application with the given display name.
func NewApp(name string) (*App, error) {
	bName, err := toCBytes(name)
	if err != nil {
		return nil, err
	}
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	ptr := C.crux_app_create(cPtr(bName))
	if ptr == nil {
		return nil, wrapLastError(ErrCreateFailed)
	}
	return &App{ptr: ptr}, nil
}

// Close releases the underlying native application and all registered command handles.
// It is idempotent and safe to call concurrently with Run; if Run is active,
// destruction is deferred until Run returns.
func (a *App) Close() error {
	if a == nil {
		return nil
	}
	a.mu.Lock()
	if a.ptr == nil {
		a.mu.Unlock()
		return nil
	}
	if a.running || a.inFlight > 0 {
		a.closePending = true
		a.mu.Unlock()
		return nil
	}
	toDestroy := a.ptr
	a.ptr = nil
	a.mu.Unlock()

	C.crux_app_destroy(toDestroy)
	return nil
}

func (a *App) callStringConfig(arg string, fn func(*C.crux_app_t, *C.char) C.bool) error {
	if a == nil {
		return ErrAppClosed
	}
	bArg, err := toCBytes(arg)
	if err != nil {
		return err
	}

	a.mu.Lock()
	defer a.mu.Unlock()
	if a.ptr == nil || a.closePending {
		return ErrAppClosed
	}
	if a.started {
		return ErrAlreadyStarted
	}
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	if !fn(a.ptr, cPtr(bArg)) {
		return wrapLastError(ErrConfigFailed)
	}
	return nil
}

// SetLogFile configures the log output file path. Must be called before Run.
func (a *App) SetLogFile(path string) error {
	return a.callStringConfig(path, func(app *C.crux_app_t, s *C.char) C.bool {
		return C.crux_app_set_log_file(app, s)
	})
}

// SetLogLevel configures the minimum log level. Must be called before Run.
func (a *App) SetLogLevel(level LogLevel) error {
	if a == nil {
		return ErrAppClosed
	}
	if !validLogLevel(level) {
		return ErrInvalidLogLevel
	}

	a.mu.Lock()
	defer a.mu.Unlock()
	if a.ptr == nil || a.closePending {
		return ErrAppClosed
	}
	if a.started {
		return ErrAlreadyStarted
	}
	C.crux_app_set_log_level(a.ptr, C.crux_log_level_t(level))
	return nil
}

// SetHistoryFile configures the command history file path. Must be called before Run.
func (a *App) SetHistoryFile(path string) error {
	return a.callStringConfig(path, func(app *C.crux_app_t, s *C.char) C.bool {
		return C.crux_app_set_history_file(app, s)
	})
}

// SetBanner configures the startup banner text. Must be called before Run.
func (a *App) SetBanner(text string) error {
	return a.callStringConfig(text, func(app *C.crux_app_t, s *C.char) C.bool {
		return C.crux_app_set_banner(app, s)
	})
}

// DisableBuiltin removes a built-in command ("clear", "help", "log", "history", "quit")
// before Run so the caller can register a custom command with that name.
func (a *App) DisableBuiltin(name string) error {
	return a.callStringConfig(name, func(app *C.crux_app_t, s *C.char) C.bool {
		return C.crux_app_disable_builtin(app, s)
	})
}

// Command registers a command pattern and handler. Must be called before Run.
// Ownership of the handler handle transfers to C only on success.
func (a *App) Command(pattern, description string, handler Handler) error {
	if a == nil {
		return ErrAppClosed
	}
	if handler == nil {
		return ErrNilHandler
	}
	bPat, err := toCBytes(pattern)
	if err != nil {
		return err
	}
	bDesc, err := toCBytes(description)
	if err != nil {
		return err
	}

	a.mu.Lock()
	defer a.mu.Unlock()
	if a.ptr == nil || a.closePending {
		return ErrAppClosed
	}
	if a.started {
		return ErrAlreadyStarted
	}

	h := cgo.NewHandle(&cmdEntry{app: a, handler: handler})
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	if !C.crux_go_register_command(a.ptr, cPtr(bPat), cPtr(bDesc), C.uintptr_t(h)) {
		err := wrapLastError(ErrInvalidCommand)
		h.Delete()
		return err
	}
	return nil
}

// Print writes a line to the console output. Thread-safe during Run.
func (a *App) Print(line string) error {
	if a == nil {
		return ErrAppClosed
	}
	bLine, err := toCBytes(line)
	if err != nil {
		return err
	}

	a.mu.RLock()
	defer a.mu.RUnlock()
	if a.ptr == nil {
		return ErrAppClosed
	}
	C.crux_app_print(a.ptr, cPtr(bLine))
	return nil
}

// PrintError writes an error line to the console output. Thread-safe during Run.
func (a *App) PrintError(line string) error {
	if a == nil {
		return ErrAppClosed
	}
	bLine, err := toCBytes(line)
	if err != nil {
		return err
	}

	a.mu.RLock()
	defer a.mu.RUnlock()
	if a.ptr == nil {
		return ErrAppClosed
	}
	C.crux_app_print_error(a.ptr, cPtr(bLine))
	return nil
}

// PrintStyled prints inline-styled text (e.g. "[green bold]OK[/] done"). Thread-safe during Run.
func (a *App) PrintStyled(markup string) error {
	if a == nil {
		return ErrAppClosed
	}
	bMarkup, err := toCBytes(markup)
	if err != nil {
		return err
	}

	a.mu.RLock()
	defer a.mu.RUnlock()
	if a.ptr == nil {
		return ErrAppClosed
	}
	C.crux_app_print_styled(a.ptr, cPtr(bMarkup))
	return nil
}

// PrintTable prints a display-width-aligned Unicode table. Thread-safe during Run.
func (a *App) PrintTable(headers []string, rows [][]string) error {
	if a == nil {
		return ErrAppClosed
	}
	colCount := len(headers)
	for _, r := range rows {
		if len(r) > colCount {
			colCount = len(r)
		}
	}
	var flatHdr []byte
	if len(headers) > 0 {
		for c := 0; c < colCount; c++ {
			var s string
			if c < len(headers) {
				s = headers[c]
			}
			if strings.IndexByte(s, 0) >= 0 {
				return ErrEmbeddedNul
			}
			flatHdr = append(flatHdr, s...)
			flatHdr = append(flatHdr, 0)
		}
	}
	var flatCells []byte
	for _, r := range rows {
		for c := 0; c < colCount; c++ {
			var s string
			if c < len(r) {
				s = r[c]
			}
			if strings.IndexByte(s, 0) >= 0 {
				return ErrEmbeddedNul
			}
			flatCells = append(flatCells, s...)
			flatCells = append(flatCells, 0)
		}
	}

	a.mu.RLock()
	defer a.mu.RUnlock()
	if a.ptr == nil {
		return ErrAppClosed
	}
	if colCount == 0 {
		return nil
	}
	C.crux_go_print_table(a.ptr, cPtrOrNil(flatHdr), C.size_t(colCount), cPtrOrNil(flatCells), C.size_t(len(rows)))
	return nil
}

// Clear clears the console output. Thread-safe during Run.
func (a *App) Clear() error {
	if a == nil {
		return ErrAppClosed
	}
	a.mu.RLock()
	defer a.mu.RUnlock()
	if a.ptr == nil {
		return ErrAppClosed
	}
	C.crux_app_clear(a.ptr)
	return nil
}

// SetStatus sets or updates a live status bar badge. Thread-safe during Run.
func (a *App) SetStatus(key, value string) error {
	if a == nil {
		return ErrAppClosed
	}
	bKey, err := toCBytes(key)
	if err != nil {
		return err
	}
	bVal, err := toCBytes(value)
	if err != nil {
		return err
	}

	a.mu.RLock()
	defer a.mu.RUnlock()
	if a.ptr == nil {
		return ErrAppClosed
	}
	C.crux_app_set_status(a.ptr, cPtr(bKey), cPtr(bVal))
	return nil
}

func toOptionalCBytes(s string) ([]byte, error) {
	if s == "" {
		return nil, nil
	}
	return toCBytes(s)
}

func cPtrOrNil(b []byte) *C.char {
	if len(b) == 0 {
		return nil
	}
	return (*C.char)(unsafe.Pointer(&b[0]))
}

// ClearStatus removes a status badge by key, or clears all badges if key is "".
// Thread-safe during Run.
func (a *App) ClearStatus(key string) error {
	if a == nil {
		return ErrAppClosed
	}
	bKey, err := toOptionalCBytes(key)
	if err != nil {
		return err
	}

	a.mu.RLock()
	defer a.mu.RUnlock()
	if a.ptr == nil {
		return ErrAppClosed
	}
	C.crux_app_clear_status(a.ptr, cPtrOrNil(bKey))
	return nil
}

// SetProgress displays or updates the live progress gauge (ratio clamped to [0, 1]).
// Thread-safe during Run.
func (a *App) SetProgress(label string, ratio float64, detail string) error {
	if a == nil {
		return ErrAppClosed
	}
	bLabel, err := toOptionalCBytes(label)
	if err != nil {
		return err
	}
	bDetail, err := toOptionalCBytes(detail)
	if err != nil {
		return err
	}

	a.mu.RLock()
	defer a.mu.RUnlock()
	if a.ptr == nil {
		return ErrAppClosed
	}
	C.crux_app_set_progress(a.ptr, cPtrOrNil(bLabel), C.double(ratio), cPtrOrNil(bDetail))
	return nil
}

// ClearProgress hides the live progress gauge. Thread-safe during Run.
func (a *App) ClearProgress() error {
	if a == nil {
		return ErrAppClosed
	}

	a.mu.RLock()
	defer a.mu.RUnlock()
	if a.ptr == nil {
		return ErrAppClosed
	}
	C.crux_app_clear_progress(a.ptr)
	return nil
}

// Prompt displays an interactive single-line input prompt (call from command callbacks).
// Returns (value, true, nil) on submit or ("", false, nil) on cancel.
func (a *App) Prompt(title, placeholder string) (string, bool, error) {
	return a.prompt(title, placeholder, false)
}

// PromptSecret displays a masked password prompt (never logged or saved to history).
// Returns (value, true, nil) on submit or ("", false, nil) on cancel.
func (a *App) PromptSecret(title, placeholder string) (string, bool, error) {
	return a.prompt(title, placeholder, true)
}

func (a *App) acquireInFlight() (*C.crux_app_t, error) {
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.ptr == nil || a.closePending {
		return nil, ErrAppClosed
	}
	a.inFlight++
	return a.ptr, nil
}

func (a *App) releaseInFlight() {
	a.mu.Lock()
	a.inFlight--
	var toDestroy *C.crux_app_t
	if a.closePending && !a.running && a.inFlight == 0 && a.ptr != nil {
		toDestroy = a.ptr
		a.ptr = nil
		a.closePending = false
	}
	a.mu.Unlock()
	if toDestroy != nil {
		C.crux_app_destroy(toDestroy)
	}
}

func (a *App) prompt(title, placeholder string, secret bool) (string, bool, error) {
	if a == nil {
		return "", false, ErrAppClosed
	}
	bTitle, err := toOptionalCBytes(title)
	if err != nil {
		return "", false, err
	}
	bPh, err := toOptionalCBytes(placeholder)
	if err != nil {
		return "", false, err
	}

	ptr, err := a.acquireInFlight()
	if err != nil {
		return "", false, err
	}
	defer a.releaseInFlight()

	buf := make([]byte, 16384)
	if secret {
		defer clear(buf)
	}
	ok := C.crux_app_prompt(
		ptr,
		cPtrOrNil(bTitle),
		cPtrOrNil(bPh),
		C.bool(secret),
		(*C.char)(unsafe.Pointer(&buf[0])),
		C.size_t(len(buf)),
	)
	if !ok {
		return "", false, nil
	}
	n := bytes.IndexByte(buf, 0)
	if n < 0 {
		n = len(buf)
	}
	return string(buf[:n]), true, nil
}

// Pick displays a selectable list of items (call from command callbacks).
// Returns (index, true, nil) on submit or (-1, false, nil) on cancel.
func (a *App) Pick(title string, items []string) (int, bool, error) {
	if a == nil {
		return -1, false, ErrAppClosed
	}
	bTitle, err := toOptionalCBytes(title)
	if err != nil {
		return -1, false, err
	}
	totalBytes := 0
	for _, item := range items {
		if strings.IndexByte(item, 0) >= 0 {
			return -1, false, ErrEmbeddedNul
		}
		totalBytes += len(item) + 1
	}

	ptr, err := a.acquireInFlight()
	if err != nil {
		return -1, false, err
	}
	defer a.releaseInFlight()
	if len(items) == 0 {
		return -1, false, nil
	}

	flat := make([]byte, 0, totalBytes)
	for _, item := range items {
		flat = append(flat, item...)
		flat = append(flat, 0)
	}

	idx := int(C.crux_go_pick(
		ptr,
		cPtrOrNil(bTitle),
		(*C.char)(unsafe.Pointer(&flat[0])),
		C.size_t(len(items)),
	))
	runtime.KeepAlive(flat)
	if idx < 0 {
		return -1, false, nil
	}
	return idx, true, nil
}

// OnInterrupt registers a Ctrl+C handler returning true to consume Ctrl+C or false to exit.
// Passing nil clears any previously registered interrupt handler. Must be called before Run.
func (a *App) OnInterrupt(handler func() bool) error {
	if a == nil {
		return ErrAppClosed
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.ptr == nil || a.closePending {
		return ErrAppClosed
	}
	if a.started {
		return ErrAlreadyStarted
	}
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	if handler == nil {
		if !C.crux_app_on_interrupt(a.ptr, nil, nil, nil) {
			return wrapLastError(ErrConfigFailed)
		}
		return nil
	}
	h := cgo.NewHandle(&interruptEntry{app: a, handler: handler})
	if !C.crux_go_on_interrupt(a.ptr, C.uintptr_t(h)) {
		err := wrapLastError(ErrConfigFailed)
		h.Delete()
		return err
	}
	return nil
}

// BindKey registers a hotkey callback ("esc", "ctrl+a".."ctrl+z" except "ctrl+c", "f1".."f12").
// Must be called before Run.
func (a *App) BindKey(keySpec string, handler func()) error {
	if a == nil {
		return ErrAppClosed
	}
	if handler == nil {
		return ErrNilHandler
	}
	bSpec, err := toCBytes(keySpec)
	if err != nil {
		return err
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.ptr == nil || a.closePending {
		return ErrAppClosed
	}
	if a.started {
		return ErrAlreadyStarted
	}
	h := cgo.NewHandle(&keyEntry{app: a, handler: handler})
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	if !C.crux_go_bind_key(a.ptr, cPtr(bSpec), C.uintptr_t(h)) {
		err := wrapLastError(ErrConfigFailed)
		h.Delete()
		return err
	}
	return nil
}

// Log writes a structured log entry. Thread-safe during Run.
func (a *App) Log(level LogLevel, source, message string) error {
	if a == nil {
		return ErrAppClosed
	}
	if !validLogLevel(level) {
		return ErrInvalidLogLevel
	}
	bSrc, err := toCBytes(source)
	if err != nil {
		return err
	}
	bMsg, err := toCBytes(message)
	if err != nil {
		return err
	}

	a.mu.RLock()
	defer a.mu.RUnlock()
	if a.ptr == nil {
		return ErrAppClosed
	}
	C.crux_app_log(a.ptr, C.crux_log_level_t(level), cPtr(bSrc), cPtr(bMsg))
	return nil
}

// Stop requests graceful exit of an active Run loop. Thread-safe and idempotent.
func (a *App) Stop() {
	if a == nil {
		return
	}
	a.mu.RLock()
	defer a.mu.RUnlock()
	if a.ptr != nil {
		C.crux_app_stop(a.ptr)
	}
}

// Run blocks until the application exits via EOF, quit, or Stop.
func (a *App) Run() (int, error) {
	if a == nil {
		return -1, ErrAppClosed
	}
	a.mu.Lock()
	if a.ptr == nil || a.closePending {
		a.mu.Unlock()
		return -1, ErrAppClosed
	}
	if a.started {
		a.mu.Unlock()
		return -1, ErrAlreadyStarted
	}
	a.started = true
	a.running = true
	ptr := a.ptr
	a.mu.Unlock()

	rc, runErr := func() (int, error) {
		runtime.LockOSThread()
		defer runtime.UnlockOSThread()
		code := int(C.crux_app_run(ptr))
		if code < 0 {
			return code, wrapLastError(errors.New("crux: app run failed"))
		}
		return code, nil
	}()

	a.mu.Lock()
	a.running = false
	var toDestroy *C.crux_app_t
	if a.closePending && a.inFlight == 0 && a.ptr != nil {
		toDestroy = a.ptr
		a.ptr = nil
		a.closePending = false
	}
	a.mu.Unlock()

	if toDestroy != nil {
		C.crux_app_destroy(toDestroy)
	}
	return rc, runErr
}
