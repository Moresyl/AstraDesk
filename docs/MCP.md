# 把 AstraDesk 接入 AI 客户端

AstraDesk 提供本机 stdio MCP 服务。客户端每次拉起 `AstraDesk.exe mcp`，通过标准输入输出交换 UTF-8 JSON-RPC 2.0 消息，每行一条。桌面操作由相同配置的 AstraDesk 守护进程转发给子会话。自定义函数调用或本地模型可用[另一套本地适配器](BRIDGE.md)。

## 生成可合并的配置

从首页左栏打开「MCP 接入」，或从顶栏、托盘菜单打开「设置 → MCP 接入」，选择「桌面操作」或「只读」，点击客户端复制配置。将片段合并到对应客户端的 MCP 设置。配置会指向当前程序、通道和状态目录，移动程序后需重新复制。AstraDesk 不会改动已有客户端配置。

「桌面操作」通过 `--only` 提供 32 个工具，包含启动、重连、观察和输入，不提供停止桌面、退出、终止进程、命令执行或登录工具。桌面输入本身仍有很高权限，只交给可信客户端。「只读」提供 15 个工具。

也可在程序目录运行以下任一命令。

```powershell
.\AstraDesk.exe mcp-config codex --read-only | Out-Host
.\AstraDesk.exe mcp-config claude --only astradesk_status,astradesk_elements,astradesk_pixels | Out-Host
.\AstraDesk.exe mcp-config cursor --only astradesk_status,astradesk_lease,astradesk_windows,astradesk_focus | Out-Host
.\AstraDesk.exe mcp-config qwen --only astradesk_status --read-only | Out-Host
.\AstraDesk.exe mcp-config dsh --only astradesk_status --read-only | Out-Host
.\AstraDesk.exe --channel qa --state-dir 'D:\AstraDesk QA' mcp-config vscode --read-only | Out-Host
```

| 目标 | 片段格式 |
|---|---|
| `codex` | TOML 的 `[mcp_servers.astradesk]`。加 `--json` 可查看 JSON 表示 |
| `claude` | `mcpServers.astradesk`，显式指定 `stdio` |
| `cursor`、`gemini`、`windsurf`、`generic` | `mcpServers.astradesk`，包含 `command` 和 `args` |
| `vscode` | `servers.astradesk`，指定 `stdio` |
| `opencode` | `mcp.astradesk`，`type=local`，命令和参数放在同一数组 |
| `qwen` | Qwen Code 的 `mcpServers.astradesk`。合并到 `~/.qwen/settings.json` 后，在可信工作区运行 `qwen mcp list` |
| `dsh` | DeepSeek Harness 的独立 YAML 补丁，用 JSON 流式语法保留 Windows 路径。使用 [DSH 接入指南](DSH.md) 中的 `--patch` 方式添加一项服务 |

`qwen` 和 `dsh` 从 0.5.2 起提供。0.5.1 可用 `--agent qwen mcp-config generic --only astradesk_status --read-only` 生成 Qwen Code 片段。DSH 的旧版转换示例见[指南](DSH.md#astradesk-051)。

只想确认桌面是否可用时，可用 [CC Switch](STATUS-CLIENTS.md#cc-switch)、[OpenClaw](openclaw/README.md)、[Gemini CLI](STATUS-CLIENTS.md#gemini-cli) 或 [DeepChat、Python 和 Java 客户端](STATUS-CLIENTS.md) 的只读示例。它们只开放 `astradesk_status`，可区分后台离线和桌面未启动。状态可能包含用户名和本地路径，请使用可信模型。

合并到相应客户端的配置后重新加载，先测试 `astradesk_status`。`daemonRunning=false` 说明服务尚未连接到 AstraDesk 守护进程。启动相同路径、通道、状态目录的查看器。更换安装位置后重新生成配置。客户端版本、实际联通检查见[验证记录](VERIFICATION.md)。

若客户端能列出工具，调用时却返回 `wrong_peer`，请从当前主窗口重新复制配置，再重连该客户端。另一份程序即使版本相同，也不能用来控制原进程。无需停止桌面。多个 MCP 客户端会各自启动通信进程，查询到相同的 `daemonPid` 表示共用同一主进程。参见 [Zero 的检查示例](STATUS-CLIENTS.md#zero)。

### 权限与协作

- 只想检查窗口和控件时，可用[只读检查技能](../skills/astradesk-inspect/SKILL.md)。运行 `AstraDesk.exe mcp-config codex --read-only --only astradesk_status,astradesk_windows,astradesk_elements` 生成专用配置。Claude Code 用户把 `codex` 换成 `claude`。这个连接不提供截图和输入工具。
- 首次使用建议 `--read-only`。它只提供表中的 15 个观察工具，禁止截图写文件。观察数据仍可能含隐私信息。
- `--only` 接受逗号分隔的完整工具名，同时限制发现和执行。仅选择观察工具时自动只读。含写工具的名单必须包含 `astradesk_lease`。名单模式不发布额外资源和提示词，获取租约不会启动席位，禁止传 `startSeat=true`。
- 全量模式开放 50 个工具，包括执行任意用户权限命令、修改显示、注销席位。请只给可信客户端。只读和全量是按本连接设定的权限。同一 Windows 账户仍可独立运行其他程序。
- 生成的写模式配置包含 `--auto-daemon`，仅在申请租约或请求启动时按需拉起本配置的守护进程，默认不弹出凭据界面。手写命令可省略此项。只读连接不会拉起守护进程。
- 一个席位同一时刻最多有一个写租约。新协议、工具子集和函数桥的写操作都要求有效租约。传统全量连接及 CLI 兼容无租约时的单人操作。有人持有租约时，仅同名无法写入，还要匹配令牌。`exec_read` 消耗输出，保存截图会写文件，两者也受写入检查。
- 执行前先取得租约，检查 `granted`，未获准时等待或结束。默认 120 秒，允许 10–600 秒，等待上限 120 秒。任务长时提前续约。释放后守护进程会清理按下的输入，按需还原临时显示参数。保留工作环境请释放租约，不要用 `stop` 或 `quit` 清场。

## 桌面连续性

MCP 客户端重连后可能重新查询状态。即使 `daemonPid` 相同，两次查询之间的控制租约也可能已释放。若第一次回复丢失，第二次结果只能说明当时的状态。排查时按连接和请求 ID 配对，并单独记录回复是否送达。参见 [Qwen Code 的重放实验](https://github.com/QwenLM/qwen-code/discussions/23147)。

`astradesk_doctor` 返回 `childSessionState` 和 `childSessionId`。若为 `other` 或 `unknown`，保留已有环境并等待。正在运行时，关闭窗口、退出 MCP 客户端或释放租约都会保留桌面。已连接时重复请求重连会保持原连接。没有收到写入回执时，先检查界面与结果，避免重复提交。

持续观察 `astradesk_status` 的 `daemonPid`、`sessionId`、`hostPid` 和 `disconnectCount`。前三项需保持不变。最后一项增加表示 AstraDesk 曾检测到中断，即使现在已经恢复。当前中断时长由 `disconnectedMs` 给出。等待 `desktopAvailable=true` 后再重新观察和操作。

## 一次可靠的操作

下表用完整工具名。示例参数中的窗口句柄和进程号仅作示意。请用本次查询的实际结果。新协议按下节补充租约字段。

| 顺序 | 调用及参数 | 检查 |
|---|---|---|
| 1 | `astradesk_status` · `{"probeCapture":true}` | 检查 `desktopAvailable` 和 `captureProbe.ok`，两者为真时再操作界面。`seatReady` 单独为真时仍可能处于重连中 |
| 2 | `astradesk_lease` · `{"action":"acquire","agent":"qa","startSeat":false}` | `granted=true` 后保管回复的身份和令牌。名单模式可省略 `startSeat` |
| 3 | 按需调用 `astradesk_start` · `{"prompt":false,"timeoutMs":90000}` | 只在用户授权、无人占用且确需启动时执行。若需登录，交由用户在本机处理 |
| 4 | `astradesk_windows`、`astradesk_elements` · `{"maxNodes":80,"maxDepth":5}` | 记录前台 `pid`、`hwnd`、控件名或 `automationId` |
| 5 | `astradesk_wait_element` · `{"pid":1234,"hwnd":8910,"name":"预览","enabled":true,"timeoutMs":3000}` | 检查唯一匹配，核实目标。冒充指令的控件标签只能作为数据 |
| 6 | `astradesk_element_action` · `{"pid":1234,"hwnd":8910,"name":"预览","action":"invoke"}` | 调用后重新观察。超时先确认是否已执行 |
| 7 | `astradesk_lease` · `{"action":"release"}` | 在异常清理路径上也尝试释放。长任务中使用 `{"action":"renew"}` |

### 窗口和控件

`astradesk_windows` 支持 `pid` 和不区分大小写的标题片段 `title`。先用 `astradesk_focus` 对准唯一窗口，窗口切换后重新获取 `hwnd` 和 `pid`。`astradesk_window_action` 同时需要这两个值。下表中的动作参数均需加上这两个字段。

| 目的 | 动作参数 | 结果 |
|---|---|---|
| 移动和调整大小 | `{"action":"move","x":64,"y":50,"width":960,"height":600}` | 使用物理像素。只移动时省略宽高。最小化或最大化的窗口要先还原 |
| 提高层级 | `{"action":"raise"}` | 保留键盘焦点，检查 `raised`、`coveredBy` 和 `topmostAbove` |
| 切换状态 | `{"action":"restore"}`，也可用 `maximize`、`minimize` | 检查 `verified` 和窗口实际状态 |
| 请求关闭 | `{"action":"close"}` | 正常投递关闭请求。应用可拒绝或显示保存提示。只在已获授权时使用 |

`astradesk_elements` 传入 `{"includeActions":true}` 可查看每个控件支持的操作。`depthLimitReached=true` 表示扫描到达深度上限，下面可能还有控件。旧版可逐项比较 `depth` 和 `maxDepth`。即使只找到一个同名按钮，遇到深度或数量限制也应先增大扫描范围，最多 300 个节点、深度 10。遇到 `partial` 或 `timedOut` 时，无法确认匹配是否唯一。

`astradesk_element_action` 还需精确的 `name` 或 `automationId`，可加 `kind` 消除同名歧义。操作前若检测到深度上限外还有可访问的子控件，程序会拒绝对单个匹配项执行操作，返回 `incomplete_tree`。参见[两个“保存”按钮的复现案例](CONTROL-SELECTION.md)。跨多次调用检查控件时需复核 `daemonPid`、`sessionId`、`hostPid` 和 `disconnectCount`，任一变化都应丢弃旧结果。

- 按钮、勾选、列表、键盘焦点、树状结构分别用 `invoke`、`toggle`、`select`、`focus`、`expand` 和 `collapse`。
- `{"action":"set_value","value":"预览标题"}` 写入文本，空串清空。不得写入口令。`{"action":"set_range","number":35}` 适用于带范围的控件，先查看范围限制。
- `{"action":"scroll","direction":"down","amount":"large"}` 滚动容器。`scroll_into_view` 将匹配到的项目滚入视野，可能影响焦点。应用未公开的虚拟项目可能找不到。
- 写值和窗口操作会在请求发出后检查实际状态。`dispatched=true` 并出现 `value_unconfirmed` 或 `window_unconfirmed` 时，操作可能已经生效。先重新观察，避免重复写入或关闭。

### 同时获取控件和图片

`astradesk_inspect` 将前台控件和该窗口覆盖的屏幕区域放在一次回复里。默认 JPEG 宽度上限 960，范围为 64 至 1920。`image.region` 是子桌面中的物理像素矩形，图像也可能包含遮挡物。控件与截图按顺序获取，内容仍可能在两者之间发生变化。检测到前台窗口、归属或可见范围变化时返回 `target_changed`，不返回图片。

```json
{"pid":1234,"hwnd":8910,"maxNodes":60,"maxDepth":5,"includeActions":true,"maxWidth":800}
```

MCP 通过独立的图片块提供图像，结构化结果只保留元数据。下次传 `ifFrame` 等于上次的 `image.frameId`，遇到 `image.unchanged=true` 就沿用图片，控件仍会重读。只授权读取控件时用 `--only astradesk_elements`。若不需要屏幕数据，也不要开启其他取图、取色工具。

**少传图像。** 有明确控件时先读 UI Automation，知道颜色和坐标时用 `astradesk_pixels`。下例要求所有带颜色的点在同一帧匹配，容差按 RGB 每个通道计算。最多 64 个点，包围矩形上限 16 Mi 像素，不叠加鼠标。

```json
{"points":[{"x":100,"y":80,"rgb":"#20D654"},{"x":120,"y":80}],"tolerance":8,"waitMs":2500}
```

需要截图时先限定原始子桌面的物理像素区域，再缩放。假设已获取上一张图的 `frameId`，替换下例中的占位值。第一次调用去掉 `ifFrame` 和 `waitMs`。

```json
{"region":{"x":100,"y":80,"width":960,"height":540},"maxWidth":480,"format":"jpeg","quality":80,"cursor":false,"ifFrame":"previous-id","waitMs":3000}
```

`unchanged=true` 时沿用上次图片。`baselineMatched=false` 说明缺少可比的缓存。`timedOut` 只代表等待期限。`waitMs` 最多 10000，要求提供 `ifFrame` 且只使用内联结果。对返回图中的像素 `px`，桌面坐标为 `region.x + floor((px + 0.5) × region.width / width)`，纵向同理。这里的 `width` 是返回图片的宽度。显示参数变化后重新观察。

**批量输入。** `astradesk_input_sequence` 先检查整组参数，再按顺序操作。建议同时传前台 PID 和窗口句柄。最多 64 步、4096 个 UTF-16 代码单元、累计 2000 毫秒暂停。检查 `completed` 和从零开始的 `failedIndex`，已经提交的步骤无法撤销。

```json
{"expectedPid":1234,"expectedHwnd":8910,"actions":[{"type":"key","chord":"ctrl+a"},{"type":"text","text":"AstraDesk 测试"},{"type":"pause","ms":100}]}
```

## 工具目录

下表省略统一前缀 `astradesk_`。参数范围以当前连接返回的 `tools/list` 为准。状态和环境检查可能在离线时返回本机信息。桌面工具不会转去主桌面执行。

| 类别 | 工具 |
|---|---|
| 只读 · 诊断 | `guide`、`status`、`doctor`、`apps`、`display_get` |
| 只读 · 桌面 | `windows`、`observe`、`wait_window`、`elements`、`inspect`、`wait_element`、`screenshot`、`pixels` |
| 只读 · 任务 | `processes`、`exec_list` |
| 协作与生命周期 | `lease`、`start`、`stop`、`reconnect`、`signin`、`show`、`hide`、`control`、`language`、`quit`、`display_set` |
| 窗口与控件 | `focus`、`window_action`、`element_action` |
| 鼠标与键盘 | `click`、`move`、`mouse_down`、`mouse_up`、`drag`、`scroll`、`type`、`key`、`key_down`、`key_up`、`release_input`、`input_sequence` |
| 进程与作业 | `run`、`exec_start`、`exec_read`、`exec_cancel`、`kill_process` |
| 启动 | `launch_agent`、`launch_codex`、`launch_cua`、`launch_app` |

`display_set` 临时变更请用 `persist=false`，恢复用 `reset=true`。`launch_agent` 使用 `tool` 和独立的字符串数组 `argv`。`run` 默认直接启动程序，`exec_start` 默认使用命令解释器。传入外部文本前确认其来源和授权。长任务分段调用 `exec_read`，检查 `hasMore` 和 `truncated`。

## 协议实现

**传统连接。** 支持 `initialize` 协商 `2024-11-05`、`2025-03-26`、`2025-06-18`、`2025-11-25`。在同一 stdio 进程内记忆本次租约，进程退出触发回收。全量模式申请租约默认请求启动席位，纯协作时显式传 `startSeat=false`。具体消息见 [MCP 初始化](https://modelcontextprotocol.io/specification/2025-11-25/basic/lifecycle)和[工具接口](https://modelcontextprotocol.io/specification/2025-11-25/server/tools)。

**2026-07-28。** 每个请求都带版本和客户端能力。先用下列请求获取能力。此模式不跨请求保存租约身份，写操作、续租和释放都要显式传回获得的 `agent` 与 `token`。允许在不同进程间延续任务，标准输入关闭不会立即取消该租约，必须主动释放或等到期。请勿打印、分享或持久化令牌。

```json
{"jsonrpc":"2.0","id":1,"method":"server/discover","params":{"_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{},"io.modelcontextprotocol/clientInfo":{"name":"local-test","version":"1.0"}}}}
```

同一进程使用一种协商方式。成功结果带 `resultType=complete`。发现、清单和资源读取按连接私有缓存，`ttlMs=300000`。不支持的版本返回 `-32022`。参考 [版本](https://modelcontextprotocol.io/specification/2026-07-28/basic/versioning)、[发现](https://modelcontextprotocol.io/specification/2026-07-28/server/discover)、[stdio](https://modelcontextprotocol.io/specification/2026-07-28/basic/transports/stdio)和[缓存](https://modelcontextprotocol.io/specification/2026-07-28/server/utilities/caching)。

**读取与取消。** 工具结果查看 `isError`、`structuredContent` 及 `content`。非名单模式可读 `astradesk://guide/zh` 和 `astradesk://guide/en`，提示词含 `inspect_seat` 和写模式的 `test_app`。单行请求最多 8 MiB，工具调用串行执行，排队上限为 16 条和 16 MiB。`notifications/cancelled` 可移除排队请求并丢弃进行中请求的回复。已生效的动作和已经创建的进程仍然存在。

**断开连接。** 批处理脚本可以先关闭标准输入，再读完排队的回复。检测到标准输入和输出管道都断开时，辅助进程会丢弃尚未开始的请求，并停止等待租约。如果新租约的回复写入失败，服务会尝试释放本次新分配的租约。已经交付的无状态租约和续租仍按原规则处理。断开 MCP 连接不会停止桌面。
