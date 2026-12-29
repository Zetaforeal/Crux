<div align="center">

# Crux

**专注业务逻辑，把交互式终端命令台交给框架。**

![C++20](https://img.shields.io/badge/C%2B%2B-20-blue)
[![PyPI](https://img.shields.io/pypi/v/crux-tui?color=blue)](https://pypi.org/project/crux-tui/)
![Platforms](https://img.shields.io/badge/platform-Linux%20%7C%20macOS%20%7C%20Windows-informational)
![License](https://img.shields.io/badge/license-MIT-lightgrey)

[English](README.md) | **简体中文**

</div>

---

<div align="center">
  <img src="assets/demo.gif" alt="Crux 演示" width="100%">
</div>

Crux 是一个用 C++20 编写的高性能、开箱即用的**交互式终端命令台框架**。它既支持 **C++20** 原生开发，也通过仅 30 个纯净符号的 C11 ABI（`libcrux.so` / `libcrux.dylib` / `crux.dll`）无缝提供给 **C11**、**Python** 和 **Go** 使用，原生覆盖 **Linux / macOS / Windows**。

## 为什么选择 Crux？

从零写一个好用的交互式命令行工具，往往要自己拼接命令解析、实时高亮、模糊补全、历史记录、状态栏/进度条、交互式问答，还要处理后台日志不把输入框刷乱的问题。

Crux 把这一整套交互式命令台层直接打包好了：

- **声明式注册命令** — 一行 Pattern 字符串同时定义参数类型、范围校验、枚举、默认值和任意顺序 `--选项`。
- **输出、日志与输入彻底解耦** — 后台线程随时 `print()`、更新进度条或写结构化日志，绝不打断或刷乱用户输入。
- **一套原生内核，多语言复用** — 零第三方依赖的 Python（`ctypes`）和 Go（`cgo`）绑定共享同一套 C++20 核心引擎。

## 10 秒上手体验

无需安装 CMake 或 C++ 编译器，直接安装内嵌 `libcrux` 的预编译 wheel（覆盖 Linux `manylinux_2_28_x86_64` / macOS `arm64` / Windows `x64`）：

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

- **声明式命令树** — Brigadier 风格 Pattern 注册，支持必填/可选位置参数、数值范围校验、枚举、任意顺序 `--选项`，以及 `disable_builtin()` 按需释放内置命令名。
- **实时语法高亮与模糊补全** — 单趟词法分析、实时彩色高亮、精确 `^` 错误位置指示、位图剪枝滚动 DP 模糊匹配，以及 `Tab` / `↑` / `↓` 候选滚动。
- **状态栏、进度条与交互式向导** — 线程安全的原位状态徽章（`set_status`）、原生进度条（`set_progress`）、多步 `prompt` / 密码掩码 `prompt_secret`（不入历史不落日志）、`↑↓` 列表选择器 `pick` 与自定义快捷键（`on_interrupt` / `bind_key`）。
- **Fish 风格命令历史** — 前缀感知历史检索、未提交草稿保留、自动去重、`ignorespace` 隐私忽略与原子持久化。
- **异步统一日志系统** — 线程安全的滚动文件日志搭配内存环形缓冲与 `F2` 实时日志抽屉，与普通控制台输出完全解耦。
- **纯净跨语言 C11 ABI** — 严格导出 30 个 `crux_*` 符号，零 C++ 符号泄漏，内置 `crux_abi_version()` / `crux_last_error()`，提供零第三方依赖的 Python 与 Go 绑定。

## 多语言接入文档

| 语言 | 接入文档 | 完整示例 |
| :--- | :--- | :--- |
| **Python 3** | [docs/PYTHON.md](docs/PYTHON.md) | [examples/python/ping.py](examples/python/ping.py) |
| **C++20** | [docs/CPP.md](docs/CPP.md) | [examples/cpp/ping.cpp](examples/cpp/ping.cpp) |
| **C11** | [docs/C11.md](docs/C11.md) | [examples/c/ping.c](examples/c/ping.c) |
| **Go (CGO)** | [docs/GO.md](docs/GO.md) | [examples/go/ping.go](examples/go/ping.go) |

> 想为 Rust、Node.js、Zig 等其他语言补充绑定？按 [docs/BINDING_SPEC.md](docs/BINDING_SPEC.md) 的 30 符号 C ABI 规范即可直接接入。

## 速查参考

### Pattern 语法

| 语法 | 含义 | 示例 |
| :--- | :--- | :--- |
| `<name: type>` | 必填位置参数 | `<count: int(1..100)>` |
| `[name: type=default]` | 可选默认位置参数 | `[content: string=pong]` |
| `[--name: type=default]` | 任意顺序命名选项 | `[--interval: double(0..60)=0.0]` |
| `<name: a\|b\|c>` | 枚举参数 | `<lvl: debug\|info\|warn\|error>` |
| `<name...>` | 贪婪捕获剩余文本 | `<args...>` |

支持的基础类型：`int`、`double`、`bool`、`string`、`enum` 及贪婪参数 `...`。

### 内置命令与快捷键

| 命令 / 快捷键 | 功能 |
| :--- | :--- |
| `help` | 自动生成所有已注册命令的用法列表 |
| `clear` | 清空控制台输出区域 |
| `log show` / `log clear` / `log level <lvl>` | 运行时查看、清空日志或调整日志级别 |
| `history` / `history clear` | 查看或清空命令历史 |
| `quit` | 退出应用程序 |
| `Tab` / `Shift+Tab` | 触发自动补全并在候选项间循环切换 |
| `↑` / `↓` | 切换补全候选项，或按当前前缀回溯历史命令 |
| `F2` | 展开 / 收起底部实时日志抽屉 |

## 性能与体积

在 Linux x86_64 实测（`-O3 -DNDEBUG`，单核；开启 `-DCRUX_BUILD_BENCHMARKS=ON` 可一键复现）：

| 指标 | 结果 |
| :--- | :--- |
| `analyze()` 模糊匹配 DP（1,000 命令树） | **~1.0 μs / 次** |
| `execute_command()` 命名选项执行 | **~194 ns / 次**（~515 万次/秒） |
| `Logger::info()` 内存日志 + 安全清洗 | **~73 ns / 次**（~1,370 万次/秒） |
| `sanitize_text()` 干净文本快路径 | **~2.18 GB/s** |
| 预编译 Python Wheel（`crux-tui`） | **~464 KB**（内嵌 `libcrux`，0 Python 依赖） |
| 运行时峰值内存 RSS（`example_ping_cpp`） | **~8.0 MB** |

## 文档与参与贡献

- [架构与线程模型](docs/ARCHITECTURE.md) — 内部管线、ABI 隔离与安全不变量说明。
- [语言绑定规范](docs/BINDING_SPEC.md) — 想给 Rust、Node.js、Zig 等语言接入 Crux？按 30 符号契约即可贡献新绑定。
- [贡献指南](docs/CONTRIBUTING.md) — 本地编译、测试套件（CTest、ASan/UBSan、Go `-race`）与提交规范。

## 致谢

底层终端渲染基于 [FTXUI](https://github.com/ArthurSonzogni/FTXUI)，异步滚动文件日志基于 [spdlog](https://github.com/gabime/spdlog)。

## 开源协议

[MIT](LICENSE)
