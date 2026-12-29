# Crux for Go

Zero-dependency Go CGO binding (`github.com/Zetaforeal/Crux/bindings/go`) linking against `libcrux`.

## Requirements

- Go 1.21+ with `CGO_ENABLED=1`
- Pre-built `libcrux` from [GitHub Releases](https://github.com/Zetaforeal/Crux/releases) or compiled from source

## Running & Linking

### Linux / macOS

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target crux --parallel

CGO_LDFLAGS="-L$PWD/build -Wl,-rpath,$PWD/build" go -C examples/go run .
```

### Windows (MinGW-w64 + MSVC `crux.dll`)

Go CGO on Windows uses MinGW `gcc`. Unpack `crux-vX.Y.Z-windows-x86_64.zip` (which already bundles `libcrux.dll.a` and `crux.dll`), or generate `libcrux.dll.a` from `src/crux.def`:

```powershell
dlltool -d src/crux.def -D crux.dll -l build/Release/libcrux.dll.a
$env:PATH = "$PWD\build\Release;$env:PATH"
$env:CGO_ENABLED = "1"
$env:CGO_LDFLAGS = "-L$($PWD.Path -replace '\\','/')/build/Release"
go -C examples/go run .
```

## Minimal Example

```go
package main

import (
	"fmt"
	"os"

	crux "github.com/Zetaforeal/Crux/bindings/go"
)

func main() {
	app, err := crux.NewApp("PingGo")
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	defer app.Close()

	app.SetStatus("env", "local")
	if err := app.Command("ping [--count: int(1..100)=3] [--msg: string=pong]", "Run ping", func(ctx *crux.Context) {
		n, _ := ctx.GetInt("count")
		msg, _ := ctx.GetString("msg")
		for i := int64(1); i <= n; i++ {
			app.SetProgress("Pinging", float64(i)/float64(n), fmt.Sprintf("%d/%d", i, n))
			app.Print(fmt.Sprintf("[%d/%d] %s", i, n, msg))
		}
		app.ClearProgress()
	}); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}

	os.Exit(app.Run())
}
```

## Running Tests

```bash
CGO_LDFLAGS="-L$PWD/build -Wl,-rpath,$PWD/build" go -C bindings/go test -v -race ./...
```

See [examples/go/ping.go](../examples/go/ping.go) and [docs/BINDING_SPEC.md](BINDING_SPEC.md).
