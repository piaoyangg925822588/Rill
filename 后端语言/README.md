# Rill 后端语言

本目录是 Rill 解释器的 C 实现。词法分析、递归下降语法分析、树遍历求值、流引擎、内置函数、命令行、HTTP API、自动化测试和 macOS 应用包配置都在这里。浏览器界面源码位于 `前端语言/浏览器/源代码/`，由根目录的构建文件与解释器一起编译。

没有 Python、JavaScript、Shell 或其他宿主语言实现；解释器的运行逻辑全部是 C。

## 目录

| 路径 | 内容 |
|---|---|
| `解释器/c版/src/` | 词法、语法、求值、值类型、CLI、HTTP 的 C 源文件 |
| `解释器/c版/tests/test_rill.c` | 原生 C 自动化测试 |
| `解释器/c版/rill` | 编译完成的解释器/终端浏览器可执行文件 |
| `文档/架构说明.md` | 模块划分、执行流程和数据结构 |
| `文档/HTTP接口.md` | 本地 HTTP API 说明 |
| `文档/交互测试报告.md` | 多通道交互测试记录 |

## 构建

在仓库根目录：

```bash
make
```

这会生成 `后端语言/解释器/c版/rill` 和 `前端语言/浏览器/Rill.app`。也可以只构建解释器可执行文件：

```bash
make 后端语言/解释器/c版/rill
```

构建要求：C17 编译器（项目在 macOS arm64 上使用 Apple Clang 验证）、POSIX 线程和 socket。应用包还使用 macOS 的 `Info.plist` 和 `/usr/bin/open`。

## 命令行

```text
rill                      打开终端浏览器（等同 rill ui）
rill ui [选项]             打开终端浏览器
rill run <file.rll>       运行 Rill 文件
rill eval '<source>'      直接运行一段源码
rill serve                启动本地 HTTP API（默认 127.0.0.1:8125）
rill --help               打印帮助
```

示例：

```bash
./后端语言/解释器/c版/rill eval 'พิมพ์ 1 + 2'
./后端语言/解释器/c版/rill run 前端语言/示例/filter-scale.rll
./后端语言/解释器/c版/rill ui --dump --width 100 --height 30
./后端语言/解释器/c版/rill serve
```

错误格式固定为 `Rill error [line N]: 说明`，输出到 stderr；`eval` 和 `run` 在出错时退出码为 1。

## 测试

```bash
make test
```

测试程序是 `后端语言/解释器/c版/tests/test_rill.c`，完全由 C 写成。它会：

- 启动编译好的可执行文件，检查 CLI、语言语义、示例和错误路径；
- 通过管道发送泰语命令，检查纯文本 TUI 帧和 ANSI 模式；
- 在不禁止 PTY 的环境中，用伪终端检查真实 TTY 交互（尺寸读取、多行编辑、Ctrl-C、Ctrl-D 等）；
- 启动 `serve`，用原生 socket 检查 HTTP 路由、状态码、JSON 和进程清理；
- 检查仓库布局、无宿主语言文件、macOS 应用包结构和目录文件数量上限。

完整测试结果和各交互方式的实测记录见 [交互测试报告](文档/交互测试报告.md)。

## 实现要点

- `src/frontend.c`：UTF-8 词法分析和递归下降解析，生成内存中的 AST；
- `src/backend.c`：树遍历求值、作用域、函数、控制流、流变换、文件读取；
- `src/value.c`：值、列表、流、输出格式；
- `src/http.c`：本地 HTTP/1.1 服务，每个连接一个线程；
- `src/main.c`：命令行入口和 macOS 应用包到 Terminal 的 C 启动器；
- `前端语言/浏览器/源代码/tui.c`：终端浏览器的布局、网格渲染和交互循环。

更多细节见 [架构说明](文档/架构说明.md)。
