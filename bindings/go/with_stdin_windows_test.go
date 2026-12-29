//go:build windows

package crux_test

import (
	"os"
	"syscall"
	"testing"
)

var (
	kernel32         = syscall.NewLazyDLL("kernel32.dll")
	procSetStdHandle = kernel32.NewProc("SetStdHandle")
)

const stdInputHandle = ^uintptr(10) + 1 // DWORD(-10) = STD_INPUT_HANDLE

func setStdInHandle(h syscall.Handle) error {
	r1, _, err := procSetStdHandle.Call(stdInputHandle, uintptr(h))
	if r1 == 0 {
		return err
	}
	return nil
}

// withPipedStdin redirects Windows STD_INPUT_HANDLE to the read end of a pipe
// for the duration of fn, passing the write end to fn, and restores it afterward.
func withPipedStdin(t *testing.T, fn func(w *os.File)) {
	t.Helper()
	saved, err := syscall.GetStdHandle(syscall.STD_INPUT_HANDLE)
	if err != nil {
		t.Fatalf("GetStdHandle: %v", err)
	}
	r, w, err := os.Pipe()
	if err != nil {
		t.Fatalf("pipe: %v", err)
	}
	if err := setStdInHandle(syscall.Handle(r.Fd())); err != nil {
		_ = r.Close()
		_ = w.Close()
		t.Fatalf("SetStdHandle: %v", err)
	}
	defer func() {
		_ = w.Close()
		if err := setStdInHandle(saved); err != nil {
			t.Errorf("restore SetStdHandle: %v", err)
		}
		_ = r.Close()
	}()

	fn(w)
}
