//go:build !windows

package crux_test

import (
	"os"
	"syscall"
	"testing"
)

// withPipedStdin redirects STDIN_FILENO (fd 0) to the read end of a pipe for the
// duration of fn, passing the write end to fn, and restores fd 0 afterward.
func withPipedStdin(t *testing.T, fn func(w *os.File)) {
	t.Helper()
	savedFD, err := syscall.Dup(0)
	if err != nil {
		t.Fatalf("dup stdin: %v", err)
	}
	r, w, err := os.Pipe()
	if err != nil {
		_ = syscall.Close(savedFD)
		t.Fatalf("pipe: %v", err)
	}
	if err := dup2FD(int(r.Fd()), 0); err != nil {
		_ = r.Close()
		_ = w.Close()
		_ = syscall.Close(savedFD)
		t.Fatalf("dup2 stdin: %v", err)
	}
	// fd 0 now owns a duplicate of the pipe read end; close the extra fd.
	_ = r.Close()

	defer func() {
		_ = w.Close()
		if err := dup2FD(savedFD, 0); err != nil {
			t.Errorf("restore stdin: %v", err)
		}
		_ = syscall.Close(savedFD)
	}()

	fn(w)
}
