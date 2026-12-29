# AI 函数调用与本地脚本

`AstraDesk.exe bridge` 接受本地程序发来的工具调用，使用 AstraDesk 现有的工具目录、参数校验、会话保护和租约。它不连接模型，不需要 API 密钥，也不读取聊天记录。支持 MCP 的客户端可直接使用[标准 stdio 入口](MCP.md)。

## 先用两个无副作用的工具试通

在安装目录中启动 PowerShell。`--list` 输出一份 JSON 数组后退出。正常模式每行读取一条完整调用，按顺序每行输出一条 JSON。使用 UTF-8，每条输入上限 8 MiB。请在发送前把流式参数拼成一个完整对象。

```powershell
$tools = 'astradesk_status,astradesk_guide'
.\AstraDesk.exe bridge ollama --only $tools --list | Out-Host
'{"function":{"name":"astradesk_guide","arguments":{"lang":"zh"}}}' |
    .\AstraDesk.exe bridge ollama --only $tools | ConvertFrom-Json | ForEach-Object { $_.reply.content | ConvertFrom-Json | Select-Object -ExpandProperty text }

'{"id":"demo1","name":"astradesk_status","arguments":{"probeCapture":true}}' |
    .\AstraDesk.exe bridge jsonl --only $tools | Out-Host
```

`guide` 可离线读取。`status` 不启动桌面，守护进程未运行时应处理离线结果。`probeCapture` 仅在已就绪的子会话内做最小画面探测。

## 选择格式

从模型响应中取出一项发给桥接进程。表中示例连接均可使用 `--only astradesk_status`。收到 `{"ok":true,"reply":…}` 后，按相应 API 的消息顺序放置 `reply`，保留原始助手消息、调用顺序和模型要求的上下文。外层的 `ok` 供本地程序判断。不要把整条外层对象当作模型的工具消息。

| 命令参数 | 一行标准输入 | `reply` 的用途 |
|---|---|---|
| `responses` | `{"type":"function_call","call_id":"c1","name":"astradesk_status","arguments":"{}"}` | Responses 输入项 `function_call_output`，使用 `call_id` |
| `chat` | `{"id":"c1","type":"function","function":{"name":"astradesk_status","arguments":"{}"}}` | Chat Completions 的 `role=tool` 消息，使用 `tool_call_id` |
| `ollama` | `{"type":"function","function":{"index":0,"name":"astradesk_status","arguments":{}}}` | Ollama 原生 `/api/chat` 的 `role=tool` 消息，按 `tool_name` 和顺序关联 |
| `claude` | `{"type":"tool_use","id":"c1","name":"astradesk_status","input":{}}` | Claude Messages 下一条用户消息中的 `tool_result` 块，使用 `tool_use_id` |
| `gemini` | `{"functionCall":{"id":"c1","name":"astradesk_status","args":{}}}` | Gemini generateContent 的 `functionResponse` 部件，传入了 `id` 就保留 |
| `jsonl` | `{"id":"c1","name":"astradesk_status","arguments":{}}` | 自定义脚本读取 `id`、`name`、`result` 或 `error` |

`chat` 可供使用同种调用结构的服务试接，例如 [DeepSeek 工具调用](https://api-docs.deepseek.com/guides/tool_calls)。服务支持的 schema、模型能力、并发调用、图片大小和上下文约束应由接入方确认。当前验证覆盖本地消息格式，未向这些模型服务发起请求。

- `responses` 和 `chat` 的 `arguments` 为包含 JSON 的字符串。`ollama` 的 `arguments`、`claude` 的 `input`、`gemini` 的 `args` 及 `jsonl` 的 `arguments` 为对象。桥接层不执行文本中的代码。
- `--list` 输出可用作相应客户端的 `tools`。Gemini 使用 `functionDeclarations` 和 `parametersJsonSchema`。JSONL 返回工具名、说明和 `inputSchema`。
- `astradesk_inspect` 同时返回控件与前台窗口区域 JPEG。`astradesk_elements` 只读取控件。需要限制屏幕访问时，应使用 `--only` 明确选择工具，并排除 `astradesk_inspect`、`astradesk_screenshot`、`astradesk_pixels` 等能读取像素的工具。
- 截图只允许内联 PNG/JPEG。Responses 将图片放入 `output` 列表，Claude 放入 `content`，Gemini 放入 `functionResponse.parts`，JSONL 放入 `reply.images`。`chat` 另返外层 `images` 数组，元素是 `image_url` 部件。`ollama` 的外层 `images` 由 Base64 字符串组成。后两者由调用方根据授权和模型能力决定是否附到后续用户消息。默认不要把整屏或命令输出发送给外部服务。
- 工具拒绝或执行失败会返回 `ok=false` 及相应格式的出错结果。格式损坏、超长行等无法关联的请求在外层返回 `errorCode`，如 `invalid_call` 或 `oversize`。先检查结果再决定下一步，切勿自动重放可能已执行的操作。

## 允许 AI 操作

默认只读，共 15 个工具。只授权需要的工具。例如只允许查询状态和改变 AstraDesk 自己的语言，可持续运行以下进程。`--auto-daemon` 允许在申请租约时启动 AstraDesk 守护进程。

```powershell
.\AstraDesk.exe bridge jsonl --allow-write --auto-daemon --only astradesk_status,astradesk_lease,astradesk_language
```

按顺序发送下列消息。实际代码中每次都要读取回复，确认 `granted=true` 之后再修改。此示例将 AstraDesk 界面语言设为中文。

```jsonl
{"id":"1","name":"astradesk_lease","arguments":{"action":"acquire","ttlSeconds":120}}
{"id":"2","name":"astradesk_language","arguments":{"language":"zh"}}
{"id":"3","name":"astradesk_lease","arguments":{"action":"release"}}
```

- 写模式的 `--only` 必须包含 `astradesk_lease`。申请租约不会启动席位。需要启动时单独授予 `astradesk_start`，经授权后明确调用，建议设置 `prompt=false`。
- 请保持同一个进程。桥接层保管令牌并从回复删除令牌字段，拒绝外部指定 `token`、`agent` 或申请租约时的 `startSeat`。用命令行 `--agent` 设置本地协作标识。长任务应提前 `renew`，完成立即 `release`。标准输入关闭时会尝试释放，进程异常退出还有守护进程的监视和租期限制。
- 只读连接仍可观察窗口、画面和进程。`--allow-write` 若未配合名单，可能允许执行命令、结束席位进程、操作程序或注销席位。子会话与主机会共享用户文件权限。请为每个自动化任务限定范围。

## 对照的消息定义

OpenAI 的 [Responses](https://developers.openai.com/api/docs/guides/function-calling/) 和 [Chat Completions](https://developers.openai.com/api/docs/guides/function-calling/?api-mode=chat) 分别使用调用项和工具消息。Ollama 另有[原生工具示例](https://docs.ollama.com/capabilities/tool-calling)及[图片输入格式](https://docs.ollama.com/capabilities/vision)。Claude 的内容块见[工具结果处理](https://platform.claude.com/docs/en/agents-and-tools/tool-use/handle-tool-calls)，Gemini 的部件和声明见[函数调用](https://ai.google.dev/gemini-api/docs/function-calling)及[声明定义](https://ai.google.dev/api/generate-content#FunctionDeclaration)。

源码中的 `tools/bridge-smoke.ps1` 覆盖这六种格式的声明、状态、权限、错误恢复、租约及退出释放。`selftest` 的 `ai.bridge` 用合成数据检查图片位置和令牌过滤。
