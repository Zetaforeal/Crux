<div align="center">

# Crux

**一个现代化、高性能的 TUI 应用框架。**

![C++20](https://img.shields.io/badge/C%2B%2B-20-blue)
![C11 ABI](https://img.shields.io/badge/ABI-C11-green)
![Python](https://img.shields.io/badge/Python-3.8%2B-yellow)
![License](https://img.shields.io/badge/license-MIT-lightgrey)

[English](README.md) | **简体中文**



</div>

---

Crux 让你专注业务逻辑本身，由框架统一接管交互式 TUI、命令解析、实时自动补全、历史记录与异步日志——支持 **C++20** 原生开发，同时通过极简的共享 C ABI（`libcrux.so`）无缝接入 **C11** 与 **Python**。

## 核心特性

- **Brigadier 风格命令树** — 声明式 Pattern 注册，支持必填位置参数、可选默认值、数值范围校验以及任意顺序的命名选项（`--flag value`）。
- **实时语法高亮与模糊补全** — 单趟词法分析、实时彩色高亮、精确 `^` 错误位置指示、前缀优先模糊匹配，以及 `Tab` / `↑` / `↓` 候选滚动。
- **Fish 风格命令历史** — 前缀感知历史检索、未提交草稿保留、自动去重、`ignorespace` 隐私忽略与 `0600` 权限原子持久化。
- **异步统一日志系统** — 线程安全的 `spdlog` 滚动文件日志搭配内存环形缓冲与 `F2` 实时日志抽屉，与普通控制台输出完全解耦。
- **插件化 TUI 与动态 3D 字符画** — 响应式槽位插件架构（`Hero`、`Corner`、`Drawer`），内置零依赖 3D 立体字符画，随终端缩放自适应不崩坏。
- **跨语言 C ABI** — 仅导出 18 个符号的纯 C11 动态库（`libcrux.so`），零 C++ 符号泄漏，并提供零依赖 Python `ctypes` 绑定。

## 快速开始

### 环境要求

- CMake >= 3.20
- 支持 C++20 的编译器（GCC / Clang）
- Python 3.8+ *（可选，用于 Python 绑定）*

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

> 完整的 C++20、C11 与 Python 可运行示例请参见 [examples/](examples/README.md)。

## 在你的项目中引入 Crux

### C++20（CMake `FetchContent`）

```cmake
include(FetchContent)
FetchContent_Declare(
    crux
    GIT_REPOSITORY https://github.com/Zetaforeal/Crux.git
    GIT_TAG        v0.1.0
    GIT_SHALLOW    TRUE
)
set(CRUX_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(crux)

add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE crux_core)
```

*（也可以将仓库作为子模块放入项目，通过 `add_subdirectory(third_party/Crux)` 后链接 `crux_core`。）*

### C11（链接动态库 `libcrux.so`）

先编译出共享库：

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target crux
```

在代码中 `#include "crux/crux_c.h"` 并链接 `libcrux`：

```bash
gcc -std=c11 main.c \
  -I/path/to/Crux/include \
  -L/path/to/Crux/build -lcrux \
  -Wl,-rpath,/path/to/Crux/build \
  -o my_app
```

### Python 3（零依赖 `ctypes` 绑定）

1. 先编译出 `libcrux.so`（`cmake --build build --target crux`）。
2. 将 `bindings/python` 加入 `PYTHONPATH`（或直接复制 `bindings/python/crux.py` 到你的项目中）。
3. 通过环境变量 `CRUX_LIB` 或参数 `lib_path` 指定动态库路径：

```bash
PYTHONPATH=/path/to/Crux/bindings/python \
CRUX_LIB=/path/to/Crux/build/libcrux.so \
python3 my_app.py
```

或在 Python 代码中显式指定：

```python
with crux.App("MyApp", lib_path="/path/to/libcrux.so") as app:
    ...
```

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

## 开源协议

[MIT](LICENSE)
