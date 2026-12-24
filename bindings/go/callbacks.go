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
			msg := strings.ReplaceAll(fmt.Sprintf("Command panicked: %v", r), "\x00", "")
			if app != nil {
				if err := app.PrintError(msg); err != nil {
					fmt.Fprintln(os.Stderr, msg)
				}
				_ = app.Log(LogError, "go", msg)
			} else {
				fmt.Fprintln(os.Stderr, msg)
			}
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
			fmt.Fprintf(os.Stderr, "crux: panic in command destructor: %v\n", r)
		}
	}()
	if handle != 0 {
		cgo.Handle(handle).Delete()
	}
}
