package main

import (
	"fmt"
	"os"
	"time"

	crux "github.com/Zetaforeal/Crux/bindings/go"
)

func main() {
	app, err := crux.NewApp("PingGo")
	if err != nil {
		fmt.Fprintf(os.Stderr, "failed to create app: %v\n", err)
		os.Exit(1)
	}
	defer app.Close()

	_ = app.SetBanner("Crux Go Ping Example")
	_ = app.SetLogLevel(crux.LogInfo)
	_ = app.SetLogFile("ping_go.log")
	_ = app.SetHistoryFile("ping_go.history")

	err = app.Command(
		"ping <host: string> [--count: int(1..1000)=4] [--timeout: double(0..60)=1.0] [--verbose: bool=false]",
		"Send pings to a host with optional named parameters",
		func(ctx *crux.Context) {
			host, ok := ctx.String("host")
			if !ok || host == "" {
				_ = app.PrintError("missing host argument")
				return
			}
			count, _ := ctx.Int("count")
			timeout, _ := ctx.Float("timeout")
			verbose, _ := ctx.Bool("verbose")

			_ = app.Log(crux.LogInfo, "ping", fmt.Sprintf(
				"start: host=%q count=%d timeout=%.2fs verbose=%t", host, count, timeout, verbose,
			))

			for i := int64(0); i < count; i++ {
				if verbose {
					_ = app.Print(fmt.Sprintf("[%d/%d] ping %s (timeout=%.2fs)", i+1, count, host, timeout))
				} else {
					_ = app.Print(fmt.Sprintf("[%d/%d] pong from %s", i+1, count, host))
				}
				if i+1 < count && timeout > 0 && timeout < 0.05 {
					time.Sleep(time.Duration(timeout * float64(time.Second)))
				}
			}
			_ = app.Log(crux.LogInfo, "ping", "done")
		},
	)
	if err != nil {
		fmt.Fprintf(os.Stderr, "failed to register ping: %v\n", err)
		os.Exit(1)
	}

	err = app.Command("exit", "Stop the application", func(_ *crux.Context) {
		_ = app.Print("Stopping PingGo...")
		app.Stop()
	})
	if err != nil {
		fmt.Fprintf(os.Stderr, "failed to register exit: %v\n", err)
		os.Exit(1)
	}

	rc, err := app.Run()
	if err != nil {
		fmt.Fprintf(os.Stderr, "run error: %v\n", err)
		os.Exit(1)
	}
	os.Exit(rc)
}
