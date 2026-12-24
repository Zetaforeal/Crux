package crux

/*
#cgo CFLAGS: -I${SRCDIR}/../../include
#cgo LDFLAGS: -lcrux

#include "crux/crux_c.h"

extern void cruxGoCmdCallback(crux_ctx_t* ctx, uintptr_t handle);
extern void cruxGoDtorCallback(uintptr_t handle);

static void crux_go_cmd_trampoline(const crux_ctx_t* ctx, void* user_data) {
	cruxGoCmdCallback((crux_ctx_t*)ctx, (uintptr_t)user_data);
}

static void crux_go_dtor_trampoline(void* user_data) {
	cruxGoDtorCallback((uintptr_t)user_data);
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
*/
import "C"

import (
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
	if a.running {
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

// SetLogFile configures the log output file path. Must be called before Run.
func (a *App) SetLogFile(path string) error {
	if a == nil {
		return ErrAppClosed
	}
	bPath, err := toCBytes(path)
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
	if !C.crux_app_set_log_file(a.ptr, cPtr(bPath)) {
		return wrapLastError(ErrConfigFailed)
	}
	return nil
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
	if a == nil {
		return ErrAppClosed
	}
	bPath, err := toCBytes(path)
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
	if !C.crux_app_set_history_file(a.ptr, cPtr(bPath)) {
		return wrapLastError(ErrConfigFailed)
	}
	return nil
}

// SetBanner configures the startup banner text. Must be called before Run.
func (a *App) SetBanner(text string) error {
	if a == nil {
		return ErrAppClosed
	}
	bText, err := toCBytes(text)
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
	if !C.crux_app_set_banner(a.ptr, cPtr(bText)) {
		return wrapLastError(ErrConfigFailed)
	}
	return nil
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
	if a.closePending && a.ptr != nil {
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
