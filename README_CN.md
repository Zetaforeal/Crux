<div align="center">

# Crux

**一个现代化、高性能的 TUI 应用框架。**

[![CI](https://github.com/Zetaforeal/Crux/actions/workflows/ci.yml/badge.svg)](https://github.com/Zetaforeal/Crux/actions/workflows/ci.yml)
[![PyPI](https://img.shields.io/pypi/v/crux-tui?color=blue)](https://pypi.org/project/crux-tui/)
![Platforms](https://img.shields.io/badge/platform-Linux%20%7C%20macOS%20%7C%20Windows-informational)
![C++20](https://img.shields.io/badge/C%2B%2B-20-blue)
![C11 ABI](https://img.shields.io/badge/ABI-C11-green)
![Python](https://img.shields.io/badge/Python-3.8%2B-yellow)
![Go](https://img.shields.io/badge/Go-1.21%2B-00ADD8)
![License](https://img.shields.io/badge/license-MIT-lightgrey)

[English](README.md) | **简体中文**



</div>

---

Crux 让你专注业务逻辑本身，由框架统一接管交互式 TUI、命令解析、实时自动补全、状态栏/进度条、交互式问答与选择器、历史记录与异步日志——支持 **C++20** 原生开发，同时通过纯净的共享 C11 ABI（`libcrux.so` / `libcrux.dylib` / `crux.dll`）无缝接入 **C11**、**Python** 与 **Go**，原生覆盖 **Linux / macOS / Windows**。

## 10 秒上手体验

无需安装 CMake 或 C++ 编译器，直接装预编译包即可体验完整交互式 TUI（实时高亮、`Tab` 模糊补全、原生进度条、`F2` 日志抽屉）：

```bash
pip install crux-tui
```

```python
import time
import crux

with crux.App("Demo") as app:
    app.set_status("env", "local")

    @app.command("ping [--count: int(1..100)=3] [--msg: string=pong]", "运行演示 ping")
    def on_ping(ctx: crux.Context) -> None:
        n, msg = ctx.get_int("count"), ctx.get_str("msg")
        for i in range(1, n + 1):
            app.set_progress("Pinging", i / n, f"{i}/{n}")
            app.print(f"[{i}/{n}] {msg}")
            app.log(crux.LogLevel.INFO, "ping", f"sent #{i}")
            time.sleep(0.15)
        app.clear_progress()

    app.run()
```

> 跑起来后可以试试输入 `pi` 按 `Tab` 补全、执行 `ping --count 5 --msg hello`，或按 `F2` 拉出实时日志抽屉。

## 核心特性

- **Brigadier 风格命令树** — 声明式 Pattern 注册，支持必填位置参数、可选默认值、数值范围校验、枚举以及任意顺序的命名选项（`--flag value`），并支持 `disable_builtin()` 按需释放内置命令名。
- **实时语法高亮与模糊补全** — 单趟词法分析、实时彩色高亮、精确 `^` 错误位置指示、位图剪枝滚动 DP 模糊匹配，以及 `Tab` / `↑` / `↓` 候选滚动。
- **状态栏、原生进度条与交互式向导** — 线程安全的原位状态徽章（`set_status`）与 FTXUI 原生进度条（`set_progress`），支持多步阻塞问答 `prompt` / 密码掩码 `prompt_secret`（不入历史不落日志）、`↑↓` 列表选择器 `pick` 与自定义快捷键（`on_interrupt` / `bind_key`）。
- **Fish 风格命令历史** — 前缀感知历史检索、未提交草稿保留、自动去重、`ignorespace` 隐私忽略与 `0600` 权限原子持久化。
- **异步统一日志系统** — 线程安全的 `spdlog` 滚动文件日志搭配内存环形缓冲与 `F2` 实时日志抽屉，与普通控制台输出完全解耦。
- **插件化 TUI 与动态 3D 字符画** — 响应式槽位插件架构（`Hero`、`Corner`、`Drawer`），内置零依赖 3D 立体字符画，随终端缩放自适应不崩坏。
- **跨语言 C11 ABI** — 仅导出 30 个纯净符号的纯 C11 动态库（`libcrux.so` / `libcrux.dylib` / `crux.dll`），零 C++ 符号泄漏，内置 `crux_abi_version()` / `crux_last_error()`，并提供零第三方依赖的 **Python `ctypes`** 与 **Go CGO** 绑定。

## 快速开始

### 环境要求

- CMake >= 3.20
- 支持 C++20 的编译器（GCC / Clang / MSVC）
- Python 3.8+ *（可选，用于 Python 绑定）*
- Go 1.21+ *（可选，用于 Go 绑定）*

### 编译构建

```bash
cmake -B build
cmake --build build --target crux example_ping_cpp example_ping_c
```

### 最小示例（C++20）

```cpp
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

#include "crux/App.hpp"

int main() {
    crux::App app("Ping");
    app.set_log_file("ping_cpp.log");

    app.command(
        "ping [--content: string=pong] [--count: int(1..1000)=1] [--interval: double(0..60)=0.0]",
        "Send pings with optional named parameters",
        [&](const crux::CommandContext& ctx) {
            const std::string& content = ctx.get_string("content");
            const std::int64_t count = ctx.get_int("count");
            const double interval_sec = ctx.get_double("interval");

            for (std::int64_t i = 0; i < count; ++i) {
                if (i > 0 && interval_sec > 0.0) {
                    std::this_thread::sleep_for(std::chrono::duration<double>(interval_sec));
                }
                app.print("[" + std::to_string(i + 1) + "/" + std::to_string(count) + "] " + content);
            }
        });

    return app.run();
}
```

### 最小示例（Python）

```python
import time
import crux

with crux.App("PingPy") as app:
    app.set_log_file("ping_py.log")

    @app.command(
        "ping [--content: string=pong] [--count: int(1..1000)=1] [--interval: double(0..60)=0.0]",
        "Send pings with optional named parameters",
    )
    def on_ping(ctx: crux.Context) -> None:
        content = ctx.get_str("content")
        count = ctx.get_int("count")
        interval = ctx.get_float("interval")

        for i in range(count):
            if i > 0 and interval > 0.0:
                time.sleep(interval)
            app.print(f"[{i + 1}/{count}] {content}")

    app.run()
```

> 完整的 C++20、C11、Python 与 Go 可运行示例请参见 [examples/](examples/README.md)。

## 在你的项目中引入 Crux

### C++20（CMake `FetchContent`）

```cmake
include(FetchContent)
FetchContent_Declare(
    crux
    GIT_REPOSITORY https://github.com/Zetaforeal/Crux.git
    GIT_TAG        v0.5.0
    GIT_SHALLOW    TRUE
)
set(CRUX_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(crux)

add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE crux_core)
```

*（也可以将仓库作为子模块放入项目，通过 `add_subdirectory(third_party/Crux)` 后链接 `crux_core`。）*

### C11（链接动态库 `libcrux.so` / `libcrux.dylib` / `crux.dll`）

直接从 [GitHub Releases](https://github.com/Zetaforeal/Crux/releases) 下载预编译包（`crux-v0.6.0-{linux-x86_64.tar.gz,macos-arm64.tar.gz,windows-x86_64.zip}`），或从源码自行编译：

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target crux
```

在代码中 `#include "crux/crux_c.h"` 并链接 `libcrux`：

```bash
gcc -std=c11 main.c \
  -I/path/to/crux/include \
  -L/path/to/crux/lib -lcrux \
  -Wl,-rpath,/path/to/crux/lib \
  -o my_app
```

### Python 3（预编译 Wheel，零依赖开箱即用）

直接从 PyPI 安装内嵌 `libcrux` 动态库的自包含 `.whl` 包（覆盖 Linux `manylinux_2_28_x86_64` / macOS `arm64` / Windows `x64`，无需安装 CMake 或编译器）：

```bash
pip install crux-tui
```

安装完成后直接 `import crux` 即可使用：

```python
import crux

with crux.App("MyApp") as app:
    ...
```

*（如从源码仓库本地开发调试，编译目标 `crux` 后通过 `PYTHONPATH=bindings/python` 与 `CRUX_LIB=/path/to/libcrux.{so,dylib}` 即可运行。）*

### Go（CGO，零第三方 Go 依赖）

编译 `libcrux`（或从 Releases 解压 C SDK），通过 `CGO_LDFLAGS` 链接即可直接引入 `github.com/Zetaforeal/Crux/bindings/go`：

```bash
CGO_LDFLAGS="-L$PWD/build -Wl,-rpath,$PWD/build" go -C examples/go run .
```

完整示例与新语言接入规范见 [examples/go/ping.go](examples/go/ping.go) 与 [docs/BINDING_SPEC.md](docs/BINDING_SPEC.md)。

## Pattern 语法

| 语法 | 含义 | 示例 |
| :--- | :--- | :--- |
| `<name: type>` | 必填位置参数 | `<count: int(1..100)>` |
| `[name: type=default]` | 可选默认位置参数 | `[content: string=pong]` |
| `[--name: type=default]` | 任意顺序命名选项 | `[--interval: double(0..60)=0.0]` |
| `<name: a\|b\|c>` | 枚举参数 | `<lvl: debug\|info\|warn\|error>` |
| `<name...>` | 贪婪尾部字符串 | `<args...>` |

支持的基础类型：`int`、`double`、`bool`、`string`、`enum` 及贪婪参数 `...`。

## 内置命令与快捷键

| 命令 / 快捷键 | 说明 |
| :--- | :--- |
| `help` | 自动生成所有已注册命令的用法列表 |
| `clear` | 清空控制台输出 |
| `log show` / `log clear` / `log level <lvl>` | 运行时查看、清空日志或调整最低日志级别 |
| `history` / `history clear` | 查看或清空命令历史 |
| `quit` | 退出应用 |
| `Tab` / `Shift+Tab` | 自动补全并循环切换候选 |
| `↑` / `↓` | 选择补全候选或按前缀浏览历史命令 |
| `F2` | 开关实时日志抽屉 |

## 性能与体量

在 Linux x86_64（`-O3 -DNDEBUG` 单核）下实测，可通过 `-DCRUX_BUILD_BENCHMARKS=ON` 一键复现：

| 指标 | 实测结果 |
| :--- | :--- |
| 1,000 命令树实时模糊 DP `analyze()` | **~1.0 μs / 次** |
| 乱序命名选项解析分发 `execute_command()` | **~194 ns / 次**（~515 万次/秒） |
| 内存日志 `Logger::info()`（含清洗） | **~73 ns / 条**（~1,370 万条/秒） |
| 安全清洗器 `sanitize_text()` 快路径 | **~2.18 GB/s** |
| 自包含 Python Wheel（`crux-tui`, Linux x86_64） | **~464 KB**（内嵌 `libcrux.so`，零 Python 依赖） |
| 运行期峰值内存（`example_ping_cpp` RSS） | **~8.0 MB** |

线程并发模型、C11 ABI 隔离与安全不变量详见 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)。

## 开源协议

[MIT](LICENSE)
