package crux

/*
#cgo CFLAGS: -I${SRCDIR}/../../include
#include "crux/crux_c.h"
*/
import "C"

import (
	"fmt"
	"os"
	"runtime/cgo"
	"strings"
)

func reportCallbackPanic(app *App, prefix string, r any) {
	msg := strings.ReplaceAll(fmt.Sprintf("%s: %v", prefix, r), "\x00", "")
	if app != nil {
		if err := app.PrintError(msg); err != nil {
			fmt.Fprintln(os.Stderr, msg)
		}
		_ = app.Log(LogError, "go", msg)
	} else {
		fmt.Fprintln(os.Stderr, msg)
	}
}

//export cruxGoCmdCallback
func cruxGoCmdCallback(ctxPtr *C.crux_ctx_t, handle C.uintptr_t) {
	defer func() { _ = recover() }()

	var app *App
	var ctx *Context
	defer func() {
		if ctx != nil {
			ctx.invalidate()
		}
		if r := recover(); r != nil {
			reportCallbackPanic(app, "Command panicked", r)
		}
	}()

	if handle == 0 {
		return
	}
	entry, ok := cgo.Handle(handle).Value().(*cmdEntry)
	if !ok || entry == nil || entry.handler == nil {
		return
	}
	app = entry.app
	ctx = &Context{ptr: ctxPtr}
	entry.handler(ctx)
}

//export cruxGoDtorCallback
func cruxGoDtorCallback(handle C.uintptr_t) {
	defer func() { _ = recover() }()
	defer func() {
		if r := recover(); r != nil {
			fmt.Fprintf(os.Stderr, "crux: panic in callback destructor: %v\n", r)
		}
	}()
	if handle != 0 {
		cgo.Handle(handle).Delete()
	}
}

//export cruxGoInterruptCallback
func cruxGoInterruptCallback(handle C.uintptr_t) (consumed C.bool) {
	defer func() { _ = recover() }()
	var app *App
	defer func() {
		if r := recover(); r != nil {
			consumed = false
			reportCallbackPanic(app, "Interrupt handler panicked", r)
		}
	}()
	if handle == 0 {
		return false
	}
	entry, ok := cgo.Handle(handle).Value().(*interruptEntry)
	if !ok || entry == nil || entry.handler == nil {
		return false
	}
	app = entry.app
	return C.bool(entry.handler())
}

//export cruxGoKeyCallback
func cruxGoKeyCallback(handle C.uintptr_t) {
	defer func() { _ = recover() }()
	var app *App
	defer func() {
		if r := recover(); r != nil {
			reportCallbackPanic(app, "Key handler panicked", r)
		}
	}()
	if handle == 0 {
		return
	}
	entry, ok := cgo.Handle(handle).Value().(*keyEntry)
	if !ok || entry == nil || entry.handler == nil {
		return
	}
	app = entry.app
	entry.handler()
}
