# Crux for Go

Zero-dependency Go CGO binding (`github.com/Zetaforeal/Crux/bindings/go`) wrapping Crux's 32-symbol C11 ABI (`libcrux.so` / `libcrux.dylib` / `crux.dll`).

## Requirements

- Go 1.21+ with `CGO_ENABLED=1` and a C compiler (`gcc` / `clang`; on Windows: MinGW-w64 `gcc`)
- Pre-built `libcrux` from [GitHub Releases](https://github.com/Zetaforeal/Crux/releases) or compiled from source

## Using Crux in Your Go Project

### 1. Add the Go Module

```bash
go get github.com/Zetaforeal/Crux/bindings/go@v0.7.0
```

### 2. Link `libcrux`

Download and unpack the C SDK archive for your OS from [GitHub Releases](https://github.com/Zetaforeal/Crux/releases) (e.g. into `./crux-sdk`), or build from source (`cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --target crux --parallel`).

#### Linux / macOS

```bash
CGO_LDFLAGS="-L$PWD/crux-sdk/lib -Wl,-rpath,$PWD/crux-sdk/lib" go run .
```

#### Windows (MinGW-w64 + MSVC `crux.dll`)

Go CGO on Windows uses MinGW `gcc` and links against `libcrux.dll.a` (already bundled inside `crux-vX.Y.Z-windows-x86_64.zip`, or generated from `src/crux.def` via `dlltool -d src/crux.def -D crux.dll -l libcrux.dll.a`):

```powershell
$libDir = (Resolve-Path "crux-sdk/lib").Path
$env:PATH = "$libDir;$env:PATH"
$env:CGO_ENABLED = "1"
$env:CGO_LDFLAGS = "-L$($libDir -replace '\\', '/')"
go run .
```

## Complete Example

```go
package main

import (
	"fmt"
	"os"
	"time"

	crux "github.com/Zetaforeal/Crux/bindings/go"
)

func main() {
	app, err := crux.NewApp("Demo")
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	defer app.Close()

	_ = app.SetBanner("Crux Go Demo")
	_ = app.SetLogFile("demo.log")
	_ = app.SetHistoryFile("demo.history")
	_ = app.SetStatus("env", "local")

	if err := app.Command(
		"ping <host: string> [--count: int(1..100)=3] [--interval: double(0..10)=0.1]",
		"Ping a host with progress bar and styled output",
		func(ctx *crux.Context) {
			host, _ := ctx.String("host")
			count, _ := ctx.Int("count")
			interval, _ := ctx.Float("interval")

			for i := int64(1); i <= count; i++ {
				_ = app.SetProgress("Pinging", float64(i)/float64(count), fmt.Sprintf("%d/%d", i, count))
				_ = app.PrintStyled(fmt.Sprintf("[green bold]OK[/] [%d/%d] reply from [cyan]%s[/]", i, count, host))
				_ = app.Log(crux.LogInfo, "ping", fmt.Sprintf("packet %d/%d", i, count))
				if i < count && interval > 0 {
					time.Sleep(time.Duration(interval * float64(time.Second)))
				}
			}
			_ = app.ClearProgress()
		},
	); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}

	_ = app.Command("nodes", "Show cluster table", func(_ *crux.Context) {
		_ = app.PrintTable(
			[]string{"Node", "Status", "RTT"},
			[][]string{
				{"edge-01", "UP", "1.2ms"},
				{"edge-02", "UP", "3.8ms"},
			},
		)
	})

	_ = app.Command("login", "Interactive wizard", func(_ *crux.Context) {
		user, ok, err := app.Prompt("Username", "alice")
		if err != nil || !ok {
			_ = app.PrintError("Cancelled.")
			return
		}
		token, _, _ := app.PromptSecret("API Token", "")
		idx, picked, _ := app.Pick("Select role", []string{"viewer", "editor", "admin"})
		_ = app.PrintStyled(fmt.Sprintf("[green]Signed in[/] as [bold]%s[/] (picked=%v idx=%d token=%dB)",
			user, picked, idx, len(token)))
	})

	rc, err := app.Run()
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	os.Exit(rc)
}
```

## API Reference

### Top-Level & Context

| Symbol | Description |
| :--- | :--- |
| `crux.ABIVersion() (major, minor, patch int)` | Runtime native C ABI version. |
| `crux.NewApp(name string) (*App, error)` | Create a new app instance. |
| `ctx.Has(name string) bool` | Check if argument exists. |
| `ctx.Int(name string) (int64, bool)` | Read integer argument. |
| `ctx.Float(name string) (float64, bool)` | Read float argument. |
| `ctx.Bool(name string) (bool, bool)` | Read boolean argument. |
| `ctx.String(name string) (string, bool)` | Read string/enum/greedy argument. |

### Pre-Run Configuration (call before `Run()`)

- `SetBanner(text)` / `SetLogFile(path)` / `SetLogLevel(level)` / `SetHistoryFile(path)`
- `DisableBuiltin(name)` (`"clear"`, `"help"`, `"log"`, `"history"`, `"quit"`)
- `Command(pattern, description, handler)`
- `OnInterrupt(func() bool)` / `BindKey(keySpec, func())`

### Thread-Safe Runtime Methods (safe from any goroutine during `Run()`)

- `Print(line)` / `PrintError(line)` / `PrintStyled(markup)` / `PrintTable(headers, rows)` / `Clear()`
- `Log(level, source, message)` (`LogDebug`, `LogInfo`, `LogWarn`, `LogError`)
- `SetStatus(key, value)` / `ClearStatus(key)` / `SetProgress(label, ratio, detail)` / `ClearProgress()`
- `Stop()` / `Close()`

### Interactive Blocking Methods (call from command handlers ONLY)

- `Prompt(title, placeholder) (string, bool, error)`
- `PromptSecret(title, placeholder) (string, bool, error)`
- `Pick(title, items) (int, bool, error)`

## Styled Markup Syntax

- **Colors**: `default`, `red`, `green`, `yellow`, `blue`, `cyan`, `magenta`, `white`, `gray`
- **Styles**: `bold`, `dim`, `underline` (e.g. `[green bold]OK[/]`)
- **Close**: `[/]`; **Escape `[`**: `[[`; unrecognized tags like `[INFO]` pass through literally.

## Lifecycle & Safety Notes

- Panics inside Go command callbacks are recovered before returning across CGO.
- `Context` is invalidated immediately when its command callback returns.
- Strings containing embedded NUL bytes (`"\x00"`) return `crux.ErrEmbeddedNul`.
- `Close()` is idempotent and safe to call even from inside a command callback (destruction is deferred until `Run()` returns).

## Running Tests & Repository Example

```bash
CGO_LDFLAGS="-L$PWD/build -Wl,-rpath,$PWD/build" go -C bindings/go test -v -race ./...
CGO_LDFLAGS="-L$PWD/build -Wl,-rpath,$PWD/build" go -C examples/go run .
```

## Troubleshooting

- **`cannot find -lcrux`**: Ensure `CGO_LDFLAGS="-L/path/to/lib"` points to the directory containing `libcrux.so` / `libcrux.dylib` / `libcrux.dll.a`.
- **Windows MinGW linker error with `crux.lib`**: MinGW `gcc` cannot directly link MSVC `.lib` files; ensure `libcrux.dll.a` is in the `CGO_LDFLAGS` directory and `crux.dll` is on `PATH`.

See [examples/go/ping.go](../examples/go/ping.go) and [docs/BINDING_SPEC.md](BINDING_SPEC.md).
