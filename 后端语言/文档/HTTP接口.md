# Rill 本地 HTTP API

`rill serve` 启动一个只监听 `127.0.0.1` 的 HTTP/1.1 服务，默认端口 8125，可由环境变量 `RILL_PORT` 指定。它不是网站服务器，不提供 HTML 页面；接口只返回纯文本或 JSON。

```bash
./后端语言/解释器/c版/rill serve
```

服务启动后会在 stdout 打印：

```text
Rill Stream listening on http://127.0.0.1:8125
```

## 路由

| 方法和路径 | 成功响应 |
|---|---|
| `GET /` | `200`，`text/plain; charset=utf-8`，内容说明如何启动 TUI |
| `GET /api/health` | `200`，纯文本 `ok` |
| `GET /api/ui` | `200`，TUI 布局的纯文本摘要 |
| `POST /api/run` | `200`，程序 stdout；响应头 `X-Lang-Status: ok` 或 `error` |
| `POST /api/analyze` | `200`，JSON 分析结果 |
| 其他 GET/POST 路径 | `404` |
| GET/POST 之外的方法 | `405` |
| 请求头格式错误 | `400` |
| 请求体超过限制 | `413` |

所有响应都带 `Content-Length` 和 `Connection: close`，每个连接只处理一个请求。

## 运行程序

请求体就是 Rill 源码，按 UTF-8 处理。成功时 body 是程序输出：

```bash
curl -sS -D - -X POST \
  --data-binary $'สตรีม n = 1, 2, 3\nรวม\nแสดง\n' \
  http://127.0.0.1:8125/api/run
```

响应示例：

```http
HTTP/1.1 200 OK
Content-Type: text/plain; charset=utf-8
Content-Length: 2
Connection: close
X-Lang-Status: ok

6
```

如果源码有错误，HTTP 状态仍是 `200`，但响应头为 `X-Lang-Status: error`，body 是带换行的错误文本：

```text
Rill error [line 2]: ไม่รู้จักคำสั่ง `บอส`
```

## 分析当前流

`POST /api/analyze` 运行源码并返回一行 JSON，不把 stdout 混在 JSON 前面：

```json
{
  "status": "ok",
  "line": 0,
  "error": "",
  "output": "1\n2\n3\n",
  "kind": "stream",
  "values": ["1", "2", "3"],
  "windows": [],
  "streams": [{"name": "n", "len": 3}]
}
```

实际响应是压缩的一行 JSON，字段顺序固定为 `status`、`line`、`error`、`output`、`kind`、`values`、`windows`、`streams`。`kind` 的含义：

| `kind` | 当前流状态 |
|---|---|
| `none` | 没有当前流 |
| `scalar` | 标量；值在 `values` 中有一个元素 |
| `stream` | 普通序列；所有元素的显示文本在 `values` 中 |
| `windows` | 元素全部是列表；每个窗口的显示文本在 `windows` 中 |

`streams` 是所有已声明命名流的名称和声明快照长度，不随当前流后续变换而改变。分析失败时：

```json
{
  "status": "error",
  "line": 2,
  "error": "ไม่รู้จักคำสั่ง `บอส`",
  "output": "",
  "kind": "none",
  "values": [],
  "windows": [],
  "streams": []
}
```

这里的 `line` 是源码中出错语句的行号；成功时为 0。

## 布局摘要

`GET /api/ui` 返回浏览器的纯文本布局摘要，不是 UI DSL，也不是可执行 Rill 源码。摘要包含：

- 设计尺寸 `100x30 cells`；
- 按名称排序的 12 色调色板及 ANSI 索引；
- 布局树的节点、坐标、尺寸、颜色、视图条件和组件；
- 视图、帮助覆盖层、组件列表和命令列表。

浏览器实际帧由 C 代码构建的同一棵布局树渲染，摘要文本用于调试和自动化检查，不需要浏览器前端文件。

## 请求限制

- HTTP 请求头（到第一个空行为止）最多 128 KiB；
- 请求体最多 64 MiB；
- 单次读取带 5 秒超时；
- 请求体按顺序读满 `Content-Length` 指定的字节数；连接提前关闭时按实际收到的字节数截断；
- 只支持 HTTP/1.1 基本请求行和 `Content-Length`；不实现 chunked 传输、TLS、keep-alive、身份验证或跨域。

## 运行位置和安全边界

- 服务只绑定回环地址，不能直接通过外部网络访问；
- `POST /api/run` 会运行提交的 Rill 编程语言代码，代码不能调用操作系统命令或写文件，但 `อ่านไฟล์` 可以读取运行用户有权限读取的 UTF-8 文件；
- 服务器适合本地开发、测试和演示，不应暴露到不可信网络；
- 使用的线程在连接完成后结束，服务退出时不会留下连接线程以外的进程。

## 测试

`后端语言/解释器/c版/tests/test_rill.c` 直接用 socket 覆盖了这套 API：`GET /api/health`、`GET /`、`GET /api/ui`、`POST /api/run`、`POST /api/analyze`、404、405、400 malformed、query string 和停止服务后的端口关闭。
