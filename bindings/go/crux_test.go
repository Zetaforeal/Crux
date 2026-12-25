package crux_test

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
	"testing"
	"time"

	crux "github.com/Zetaforeal/Crux/bindings/go"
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

func TestLifecycleAndUseAfterClose(t *testing.T) {
	dir := t.TempDir()
	logPath := filepath.Join(dir, "test.log")
	histPath := filepath.Join(dir, "test.history")

	app, err := crux.NewApp("LifecycleGo")
	if err != nil {
		t.Fatalf("NewApp: %v", err)
	}

	if err := app.SetBanner("Banner"); err != nil {
		t.Fatalf("SetBanner: %v", err)
	}
	if err := app.SetLogLevel(crux.LogDebug); err != nil {
		t.Fatalf("SetLogLevel: %v", err)
	}
	if err := app.SetLogFile(logPath); err != nil {
		t.Fatalf("SetLogFile: %v", err)
	}
	if err := app.SetHistoryFile(histPath); err != nil {
		t.Fatalf("SetHistoryFile: %v", err)
	}

	ran := false
	if err := app.Command("hello", "say hello", func(_ *crux.Context) {
		ran = true
		_ = app.Print("hi")
		_ = app.PrintError("warn")
		_ = app.Clear()
		_ = app.Log(crux.LogInfo, "test", "hello executed")
	}); err != nil {
		t.Fatalf("Command: %v", err)
	}

	withPipedStdin(t, func(w *os.File) {
		_, _ = w.WriteString("hello\nquit\n")
		_ = w.Close()

		rc, err := app.Run()
		if err != nil || rc != 0 {
			t.Fatalf("Run: rc=%d err=%v", rc, err)
		}
	})
	if !ran {
		t.Fatal("expected hello command to run")
	}

	// Config / command / Run after Run started must fail cleanly.
	if err := app.SetBanner("late"); !errors.Is(err, crux.ErrAlreadyStarted) {
		t.Fatalf("SetBanner after Run: got %v, want ErrAlreadyStarted", err)
	}
	if err := app.Command("late", "desc", func(_ *crux.Context) {}); !errors.Is(err, crux.ErrAlreadyStarted) {
		t.Fatalf("Command after Run: got %v, want ErrAlreadyStarted", err)
	}
	if _, err := app.Run(); !errors.Is(err, crux.ErrAlreadyStarted) {
		t.Fatalf("second Run: got %v, want ErrAlreadyStarted", err)
	}

	// Idempotent Close.
	if err := app.Close(); err != nil {
		t.Fatalf("first Close: %v", err)
	}
	if err := app.Close(); err != nil {
		t.Fatalf("second Close: %v", err)
	}

	// Use-after-close must return ErrAppClosed; Stop must be a safe no-op.
	app.Stop()
	for name, err := range map[string]error{
		"SetBanner":      app.SetBanner("x"),
		"SetLogFile":     app.SetLogFile(logPath),
		"SetLogLevel":    app.SetLogLevel(crux.LogInfo),
		"SetHistoryFile": app.SetHistoryFile(histPath),
		"Command":        app.Command("x", "d", func(_ *crux.Context) {}),
		"Print":          app.Print("x"),
		"PrintError":     app.PrintError("x"),
		"Clear":          app.Clear(),
		"Log":            app.Log(crux.LogInfo, "s", "m"),
	} {
		if !errors.Is(err, crux.ErrAppClosed) {
			t.Errorf("%s after Close: got %v, want ErrAppClosed", name, err)
		}
	}
	if _, err := app.Run(); !errors.Is(err, crux.ErrAppClosed) {
		t.Errorf("Run after Close: got %v, want ErrAppClosed", err)
	}
}

func TestAllArgTypesAndContextInvalidation(t *testing.T) {
	app, err := crux.NewApp("ArgsGo")
	if err != nil {
		t.Fatalf("NewApp: %v", err)
	}
	defer app.Close()

	var (
		escapedCtx *crux.Context
		gotHost    string
		gotCount   int64
		gotTimeout float64
		gotVerbose bool
		gotMode    string
		hasMissing bool
		hasNul     bool
		strNulOK   bool
		wrongType  bool
		defCount   int64
		defTimeout float64
		defVerbose bool
		defMode    string
		invocations int
	)

	pattern := "probe <host: string> [--count: int=4] [--timeout: double=1.5] [--verbose: bool=false] [--mode: fast|slow=fast]"
	if err := app.Command(pattern, "test all arg types", func(ctx *crux.Context) {
		invocations++
		if invocations == 1 {
			escapedCtx = ctx
			gotHost, _ = ctx.String("host")
			gotCount, _ = ctx.Int("count")
			gotTimeout, _ = ctx.Float("timeout")
			gotVerbose, _ = ctx.Bool("verbose")
			gotMode, _ = ctx.String("mode")

			hasMissing = ctx.Has("nonexistent")
			hasNul = ctx.Has("host\x00extra")
			_, strNulOK = ctx.String("host\x00extra")
			_, wrongType = ctx.Int("host")
		} else {
			defCount, _ = ctx.Int("count")
			defTimeout, _ = ctx.Float("timeout")
			defVerbose, _ = ctx.Bool("verbose")
			defMode, _ = ctx.String("mode")
		}
	}); err != nil {
		t.Fatalf("Command: %v", err)
	}

	withPipedStdin(t, func(w *os.File) {
		_, _ = w.WriteString("probe example.com --count 7 --timeout 2.25 --verbose true --mode slow\n")
		_, _ = w.WriteString("probe default.local\n")
		_, _ = w.WriteString("quit\n")
		_ = w.Close()

		rc, err := app.Run()
		if err != nil || rc != 0 {
			t.Fatalf("Run: rc=%d err=%v", rc, err)
		}
	})

	if invocations != 2 {
		t.Fatalf("invocations: got %d, want 2", invocations)
	}
	if gotHost != "example.com" || gotCount != 7 || gotTimeout != 2.25 || !gotVerbose || gotMode != "slow" {
		t.Fatalf("explicit args mismatch: host=%q count=%d timeout=%v verbose=%v mode=%q",
			gotHost, gotCount, gotTimeout, gotVerbose, gotMode)
	}
	if defCount != 4 || defTimeout != 1.5 || defVerbose || defMode != "fast" {
		t.Fatalf("default args mismatch: count=%d timeout=%v verbose=%v mode=%q",
			defCount, defTimeout, defVerbose, defMode)
	}
	if hasMissing || hasNul || strNulOK || wrongType {
		t.Fatalf("unexpected negative checks: hasMissing=%v hasNul=%v strNulOK=%v wrongType=%v",
			hasMissing, hasNul, strNulOK, wrongType)
	}

	// Escaped Context must be invalidated after callback return.
	if escapedCtx == nil {
		t.Fatal("escapedCtx was not captured")
	}
	if escapedCtx.Has("host") {
		t.Error("escapedCtx.Has returned true after callback exit")
	}
	if _, ok := escapedCtx.String("host"); ok {
		t.Error("escapedCtx.String succeeded after callback exit")
	}
	if _, ok := escapedCtx.Int("count"); ok {
		t.Error("escapedCtx.Int succeeded after callback exit")
	}
	if _, ok := escapedCtx.Float("timeout"); ok {
		t.Error("escapedCtx.Float succeeded after callback exit")
	}
	if _, ok := escapedCtx.Bool("verbose"); ok {
		t.Error("escapedCtx.Bool succeeded after callback exit")
	}
}

func TestPanicIsolationAndDeferredCloseInCallback(t *testing.T) {
	app, err := crux.NewApp("PanicGo")
	if err != nil {
		t.Fatalf("NewApp: %v", err)
	}
	defer app.Close()

	afterPanicRan := false
	recloseRan := false

	if err := app.Command("boom", "panics with embedded NUL", func(_ *crux.Context) {
		panic("simulated\x00panic")
	}); err != nil {
		t.Fatalf("Command boom: %v", err)
	}
	if err := app.Command("reclose", "calls Close during Run", func(_ *crux.Context) {
		if err := app.Close(); err != nil {
			t.Errorf("Close during Run: %v", err)
		}
		if err := app.SetBanner("during-run"); !errors.Is(err, crux.ErrAppClosed) {
			t.Errorf("SetBanner after pending Close: got %v, want ErrAppClosed", err)
		}
		recloseRan = true
	}); err != nil {
		t.Fatalf("Command reclose: %v", err)
	}
	if err := app.Command("after", "runs after panic", func(_ *crux.Context) {
		afterPanicRan = true
		app.Stop()
	}); err != nil {
		t.Fatalf("Command after: %v", err)
	}

	withPipedStdin(t, func(w *os.File) {
		_, _ = w.WriteString("boom\nreclose\nafter\n")
		_ = w.Close()

		rc, err := app.Run()
		if err != nil || rc != 0 {
			t.Fatalf("Run: rc=%d err=%v", rc, err)
		}
	})

	if !recloseRan || !afterPanicRan {
		t.Fatalf("expected recloseRan=%v and afterPanicRan=%v to both be true", recloseRan, afterPanicRan)
	}
	// Deferred Close should have destroyed the app when Run returned.
	if err := app.Print("after-deferred-close"); !errors.Is(err, crux.ErrAppClosed) {
		t.Fatalf("Print after deferred close: got %v, want ErrAppClosed", err)
	}
}

func TestEmbeddedNulRejection(t *testing.T) {
	if _, err := crux.NewApp("bad\x00name"); !errors.Is(err, crux.ErrEmbeddedNul) {
		t.Fatalf("NewApp with NUL: got %v, want ErrEmbeddedNul", err)
	}

	app, err := crux.NewApp("NulGo")
	if err != nil {
		t.Fatalf("NewApp: %v", err)
	}
	defer app.Close()

	cases := map[string]error{
		"SetBanner":      app.SetBanner("a\x00b"),
		"SetLogFile":     app.SetLogFile("a\x00b.log"),
		"SetHistoryFile": app.SetHistoryFile("a\x00b.hist"),
		"CommandPat":     app.Command("ok\x00bad", "desc", func(_ *crux.Context) {}),
		"CommandDesc":    app.Command("ok", "desc\x00bad", func(_ *crux.Context) {}),
		"Print":          app.Print("a\x00b"),
		"PrintError":     app.PrintError("a\x00b"),
		"LogSource":      app.Log(crux.LogInfo, "src\x00", "msg"),
		"LogMessage":     app.Log(crux.LogInfo, "src", "msg\x00"),
		"StatusKey":      app.SetStatus("k\x00", "v"),
		"StatusVal":      app.SetStatus("k", "v\x00"),
		"ClearStatus":    app.ClearStatus("k\x00"),
		"ProgressLabel":  app.SetProgress("l\x00", 0.5, "d"),
		"ProgressDetail": app.SetProgress("l", 0.5, "d\x00"),
	}
	for name, err := range cases {
		if !errors.Is(err, crux.ErrEmbeddedNul) {
			t.Errorf("%s: got %v, want ErrEmbeddedNul", name, err)
		}
	}
	if err := app.SetLogLevel(crux.LogLevel(99)); !errors.Is(err, crux.ErrInvalidLogLevel) {
		t.Errorf("SetLogLevel(99): got %v, want ErrInvalidLogLevel", err)
	}
	if err := app.Log(crux.LogLevel(-1), "src", "msg"); !errors.Is(err, crux.ErrInvalidLogLevel) {
		t.Errorf("Log(-1): got %v, want ErrInvalidLogLevel", err)
	}
}

func TestFailedRegistrationDoesNotLeakOrCrash(t *testing.T) {
	app, err := crux.NewApp("FailRegGo")
	if err != nil {
		t.Fatalf("NewApp: %v", err)
	}
	defer app.Close()

	if err := app.Command("valid", "desc", nil); !errors.Is(err, crux.ErrNilHandler) {
		t.Fatalf("nil handler: got %v, want ErrNilHandler", err)
	}
	// Empty pattern, protected built-in "quit", and invalid slot syntax must fail with diagnostic detail.
	cases := []struct {
		pat  string
		want string
	}{
		{"", "empty"},
		{"quit", "conflicts"},
		{"bad <unterminated", "unterminated"},
		{"bad [--x: bogus=1]", "invalid argument slot"},
	}
	for _, tc := range cases {
		err := app.Command(tc.pat, "desc", func(_ *crux.Context) {})
		if !errors.Is(err, crux.ErrInvalidCommand) {
			t.Errorf("Command(%q): got %v, want ErrInvalidCommand", tc.pat, err)
			continue
		}
		if !strings.Contains(err.Error(), tc.want) {
			t.Errorf("Command(%q): error %q missing diagnostic %q", tc.pat, err.Error(), tc.want)
		}
	}
}

func TestCrossThreadStopAndConcurrentOutput(t *testing.T) {
	app, err := crux.NewApp("ConcurrentGo")
	if err != nil {
		t.Fatalf("NewApp: %v", err)
	}
	defer app.Close()

	withPipedStdin(t, func(w *os.File) {
		// Keep write end open so Run blocks on poll(stdin, stop_pipe).
		done := make(chan error, 1)
		go func() {
			rc, err := app.Run()
			if err != nil {
				done <- err
				return
			}
			if rc != 0 {
				done <- fmt.Errorf("unexpected rc=%d", rc)
				return
			}
			done <- nil
		}()

		// Give Run a moment to enter the non-TTY poll loop.
		time.Sleep(50 * time.Millisecond)

		var wg sync.WaitGroup
		for g := 0; g < 4; g++ {
			wg.Add(1)
			go func(id int) {
				defer wg.Done()
				for i := 0; i < 20; i++ {
					_ = app.Print(fmt.Sprintf("worker-%d line-%d", id, i))
					_ = app.PrintError(fmt.Sprintf("worker-%d err-%d", id, i))
					_ = app.Log(crux.LogInfo, "worker", fmt.Sprintf("id=%d iter=%d", id, i))
					_ = app.SetStatus("worker", fmt.Sprintf("%d:%d", id, i))
					_ = app.SetProgress("Running", float64(i)/20.0, fmt.Sprintf("%d/20", i))
					if i == 10 {
						_ = app.Clear()
						_ = app.ClearProgress()
						_ = app.ClearStatus("worker")
					}
				}
			}(g)
		}
		wg.Wait()

		// Request Close concurrently while Run is still active; destruction must defer until Run exits.
		if err := app.Close(); err != nil {
			t.Fatalf("Close during Run: %v", err)
		}

		stopAt := time.Now()
		app.Stop()

		select {
		case err := <-done:
			if err != nil {
				t.Fatalf("Run failed: %v", err)
			}
			if elapsed := time.Since(stopAt); elapsed > 2*time.Second {
				t.Fatalf("Stop() took too long to wake Run(): %v", elapsed)
			}
		case <-time.After(3 * time.Second):
			_ = w.Close()
			t.Fatal("timed out waiting for Stop() to wake blocked Run()")
		}
	})
}

func TestInteractivePromptPickAndHotkeys(t *testing.T) {
	if maj, min, pat := crux.ABIVersion(); maj != 0 || min != 5 || pat != 0 {
		t.Fatalf("ABIVersion: got %d.%d.%d, want 0.5.0", maj, min, pat)
	}
	app, err := crux.NewApp("InteractiveGo")
	if err != nil {
		t.Fatalf("NewApp: %v", err)
	}
	defer app.Close()

	if err := app.DisableBuiltin("bogus"); !errors.Is(err, crux.ErrConfigFailed) {
		t.Fatalf("DisableBuiltin(bogus): got %v, want ErrConfigFailed", err)
	}
	if err := app.DisableBuiltin("history"); err != nil {
		t.Fatalf("DisableBuiltin(history): %v", err)
	}
	if err := app.Command("history", "custom history", func(_ *crux.Context) {}); err != nil {
		t.Fatalf("Command(history) after DisableBuiltin: %v", err)
	}

	if err := app.OnInterrupt(func() bool { return true }); err != nil {
		t.Fatalf("OnInterrupt: %v", err)
	}
	if err := app.BindKey("esc", func() {}); err != nil {
		t.Fatalf("BindKey(esc): %v", err)
	}
	if err := app.BindKey("ctrl+k", func() {}); err != nil {
		t.Fatalf("BindKey(ctrl+k): %v", err)
	}
	if err := app.BindKey("F2", func() {}); err != nil {
		t.Fatalf("BindKey(F2): %v", err)
	}
	if err := app.BindKey("ctrl+c", func() {}); !errors.Is(err, crux.ErrConfigFailed) {
		t.Fatalf("BindKey(ctrl+c): got %v, want ErrConfigFailed", err)
	}
	if _, _, err := app.Prompt("bad\x00title", ""); !errors.Is(err, crux.ErrEmbeddedNul) {
		t.Fatalf("Prompt NUL: got %v, want ErrEmbeddedNul", err)
	}
	if _, _, err := app.Pick("ok", []string{"good", "bad\x00item"}); !errors.Is(err, crux.ErrEmbeddedNul) {
		t.Fatalf("Pick NUL: got %v, want ErrEmbeddedNul", err)
	}

	var gotUser, gotPass string
	var gotIdx int
	var gotOk, cancelOk bool
	if err := app.Command("wizard", "multi-step wizard", func(_ *crux.Context) {
		u, ok1, err1 := app.Prompt("User", "alice")
		if err1 != nil || !ok1 {
			t.Errorf("Prompt: ok=%v err=%v", ok1, err1)
			return
		}
		gotUser = u

		p, ok2, err2 := app.PromptSecret("Pass", "secret")
		if err2 != nil || !ok2 {
			t.Errorf("PromptSecret: ok=%v err=%v", ok2, err2)
			return
		}
		gotPass = p

		idx, ok3, err3 := app.Pick("Site", []string{"T1001", "T1005"})
		if err3 != nil || !ok3 {
			t.Errorf("Pick: ok=%v err=%v", ok3, err3)
			return
		}
		gotIdx, gotOk = idx, ok3

		_, ok4, err4 := app.Pick("Cancel", []string{"A", "B"})
		if err4 != nil {
			t.Errorf("Pick cancel err=%v", err4)
			return
		}
		cancelOk = ok4
		app.Stop()
	}); err != nil {
		t.Fatalf("Command wizard: %v", err)
	}

	withPipedStdin(t, func(w *os.File) {
		_, _ = w.WriteString("wizard\nalice\ns3cr3t\n2\n\n")
		_ = w.Close()
		rc, err := app.Run()
		if err != nil || rc != 0 {
			t.Fatalf("Run: rc=%d err=%v", rc, err)
		}
	})

	if gotUser != "alice" || gotPass != "s3cr3t" || !gotOk || gotIdx != 1 || cancelOk {
		t.Fatalf("unexpected wizard results: user=%q pass=%q idx=%d ok=%v cancelOk=%v",
			gotUser, gotPass, gotIdx, gotOk, cancelOk)
	}
}
