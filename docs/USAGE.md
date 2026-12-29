# AstraDesk 使用指南

## 开始使用

从 0.5.2 起，EXE 和 MSI 安装向导均可选择安装目录和桌面快捷方式。默认安装位置为 `%LOCALAPPDATA%\Programs\AstraDesk\app`。目标环境为支持远程桌面主机和子会话的 Windows 10 1903 及以上版本，推荐 Windows 11 专业版或企业版。使用系统自带的 RDP ActiveX、ATL 运行库和图形组件，发行程序无需安装 Qt、Electron、.NET 或 Python。

在程序目录中打开 PowerShell，先运行不启动子会话的检查。

```powershell
.\AstraDesk.exe version | Out-Host
.\AstraDesk.exe doctor | Out-Host
.\AstraDesk.exe setup-plan --fps --gpu | Out-Host
.\AstraDesk.exe selftest --json | ConvertFrom-Json | Select-Object ok,total,failed
.\AstraDesk.exe apps | Out-Host
```

1. 查看 `doctor`。如果已有其他应用的子会话，保留该会话，先用离线自检、指南和客户端配置功能。[Windows 同时只允许一个活动且已连接的子会话](https://learn.microsoft.com/en-us/windows/win32/termserv/child-sessions)。切换通道不会增加名额。多个 MCP 客户端可以共享 AstraDesk 的同一个子桌面，轮流取得操作权。
2. 双击程序，选择「启动桌面」。AstraDesk 无需注册或登录。仅当 Windows 要求验证身份时，在本机完成验证。子会话已被占用时，首页显示会话号和「重新检查」，不会要求输入密码。
3. 桌面就绪后，左上角的灰色「仅查看」表示本机鼠标和键盘没有接管。点击后变为亮蓝色「已接管」，再次点击可释放。最小化、关闭窗口或锁定主机会自动释放接管。
4. 顶栏的「停止」在接管按钮旁。点击右上角的分辨率可调整画面，按 F11 切换全屏。拖动窗口时画面等比居中，空余处留边，独立桌面的分辨率保持不变。
5. 最小化后，AstraDesk 保留在任务栏。点「×」收进托盘，桌面继续运行。再次打开程序会恢复同一窗口。**确认停止或从托盘退出会注销 AstraDesk 确认归属的子会话，未保存的内容可能丢失。** 确认框默认选「取消」，Esc 也可取消。确认后可查看注销进度和已用时间，点「在后台继续」可收起窗口。系统仍在注销时无需重复点击停止。CLI 和完整 MCP 工具集允许显式停止。

首页左栏可切换独立桌面、MCP 接入和环境检查。点击左上角收起为[图标栏](images/sidebar.png)，下次打开会保留选择。首页的「使用指南」可展开查看键鼠接管、AI 接入、分辨率和后台运行说明。从顶栏或托盘右键菜单打开[设置](images/settings.png)，可调整外观、语言，进入环境检查或 MCP 接入。开关会自动保存。

从 0.5.2 起，同一次 Windows 登录只保留一个主窗口。从另一处打开程序也会唤回原窗口。即使换了通道，同一个配置目录也只能由一个主进程使用。任务管理器里可能还会显示负责子桌面、命令行或 MCP 连接的进程。要排查多开，在当前程序目录中运行下面的命令，重新打开快捷方式，再执行一次。两次 `daemonPid` 相同表示主进程没变。

```powershell
.\AstraDesk.exe --json status | ConvertFrom-Json | Select-Object daemonPid,state
```

在 PowerShell 脚本中保留管道，让脚本等待图形程序返回结果。需要保存原始 JSON 时可用 `$raw = .\AstraDesk.exe --json status | Out-String`。

- 通用设置控制启动时显示主窗口、首次转入后台时通知和界面动画。这三项和自动更新默认开启。关闭启动窗口后，点击托盘图标即可打开。
- 独立桌面默认转发 Windows 键，默认关闭剪贴板共享和声音播放。这组更改在下次连接时生效，当前桌面会继续运行。
- 运行游戏或图形程序时，如果反复出现「正在恢复连接」，可在「设置 → 独立桌面」开启「优先使用兼容显示」。下次连接时生效，保留原分辨率和缩放。显卡持续满载时，也可以先降低游戏的帧率上限。

设置中的「外观」提供跟随系统、浅色和深色。界面使用 Windows 的 Segoe UI 和 Microsoft YaHei UI 等系统字体。「MCP 接入」支持桌面操作和只读两种模式。0.5.2 新增 Qwen Code 和 DeepSeek Harness，共有 [10 种配置模板](MCP.md)。

环境检查只列出桌面运行条件。AI 客户端均为可选项，无需安装 Cua Driver。需要查看可用工具时运行 `apps`，需要在席位内启动程序时使用 `launch` 或对应的 MCP 工具。

![上图为仅查看，下图为已接管](images/control.png)

[首页预览](images/home.png) · [子会话被占用](images/busy.png) · [MCP 深色模式](images/mcp-dark.png) · [停止确认框](images/stop-dark.png) · [停止动画](images/stopping.gif)

`setup-plan` 只显示预期操作和阻塞原因。`setup` 应用机器级设置时会请求管理员权限，可能改变远程桌面、子会话等系统设置。`--fps` 和 `--gpu` 是可选项。运行前应先了解本机管理要求和远程访问影响。`setup --undo` 与 `rendering restore` 的范围见[架构说明](ARCHITECTURE.md)。

## 主机锁屏时

先启动席位并确认 `desktopAvailable=true`。锁定主机后 AstraDesk 释放本地接管，后台服务、作业、席位心跳和重连逻辑继续运行。主机和子会话各有独立的锁屏状态。`status --probe` 可在席位内尝试读取一个像素，只返回画面诊断信息。

| 观察值 | 操作建议 |
|---|---|
| `hostLocked=true` 且 `desktopAvailable=true` | 可向已就绪的子桌面提交操作。每次操作仍检查子桌面状态 |
| `seatDesktop=locked` 或 `inactive` | 暂停截图和界面操作。保留任务，检查进程、租约和日志 |
| `detached`、`pending`、`stale` 或 `unknown` | 先核对 `hostPid`、`sessionId`、`heartbeatAgeMs` 和 `disconnectCount`，等心跳恢复 |
| `sleepInhibited=true` | AstraDesk 已向系统请求避免空闲睡眠。合盖、强制睡眠、休眠、断电及系统策略仍可能中断工作 |

`disconnectCount` 会累计本次守护进程检测到的意外断线，`disconnectedMs` 是当前等待恢复的毫秒数。已连接时请求重连或登录会保留原连接。显示尺寸只做实时更新，失败会返回错误。遇到系统中断时，AstraDesk 持续尝试恢复已核实的原会话。强制注销、关机、睡眠、策略或 Windows 故障仍可能中断工作。

AstraDesk 不会自动解锁、修改锁屏策略或向 Windows 安全桌面注入输入。真实主机锁屏期间已观察到守护进程响应。**当前版本尚缺真实主机锁屏期间操作子桌面的端到端验收**，具体证据见[验证记录](VERIFICATION.md)。[锁屏验收指南](LOCK-CHECK.md)包含真机交互、只读观察和双客户端回放三种流程。

[AgentField 本地示例](agentfield/)演示如何在任务开始前对比两次状态，发现期间发生的重连或会话切换。

## 反复恢复连接

如果日志显示「扩展原因 17」，说明 Windows 报告了远程显示驱动故障。AstraDesk 会核对原桌面身份，在下次发起重连时尝试兼容显示。自动切换只影响这个桌面，不改保存的偏好。如果自动尝试未能恢复桌面，下一次会回到默认显示方式。

兼容显示会请求本机两个会话共享画面缓冲区，关闭查看器的硬件解码请求。桌面内的程序仍可使用显卡。实际效果取决于 Windows 和显卡驱动。检查 `status --json` 中的 `viewer.lastExtendedDisconnectReason` 和 `viewer.graphicsRequest`，可以看到最近的断线原因和连接时请求的模式。

## 接入 AI

在客户端的配置里合并命令输出，也可从 AstraDesk 的「设置 → MCP 接入」复制。生成器只输出片段。示例优先限制工具范围，不会修改现有客户端配置。

```powershell
.\AstraDesk.exe mcp-config codex --read-only | Out-Host
.\AstraDesk.exe mcp-config claude --only astradesk_status,astradesk_elements,astradesk_pixels | Out-Host
.\AstraDesk.exe guide --read-only --lang zh | Out-Host
.\AstraDesk.exe bridge responses --list --only astradesk_status | Out-Host
```

| 入口 | 支持范围 |
|---|---|
| `mcp` | 本地 stdio，完整模式 50 个工具，只读模式 15 个，可用 `--only` 进一步筛选 |
| `mcp-config` | `codex`、`claude`、`cursor`、`gemini`、`windsurf`、`opencode`、`vscode`、`qwen`、[`dsh`](DSH.md)、`generic` |
| `bridge` | OpenAI Responses、Chat Completions、Ollama、Claude、Gemini 及通用 JSONL 的本地工具消息适配。模型请求由调用方负责 |
| `launch` | 预设 `codex`、`claude`、`cua`、`gemini`、`opencode`、`copilot`、`aider`、`qwen`、`goose`、`cursor-agent`、`crush`、`kimi` |
| `app` | 其他工具可按程序路径启动。需要在本机自行安装相应程序并按需登录 |

**连接 AI 到 AstraDesk**和**在席位内启动 AI 程序**是两种独立操作。模板覆盖范围、已安装工具和经过真实客户端验证的范围见[验证记录](VERIFICATION.md)。只将写权限交给可信客户端。图像、窗口标题、命令输出也可能包含敏感信息。

## 常用操作

示例中 `.\AstraDesk.exe` 可替换为源码构建后的 `.\build\bin\AstraDesk.exe`。同一组命令使用同一路径、`--channel` 和 `--state-dir`。默认通道为 `main`，默认状态目录为 `%LOCALAPPDATA%\AstraDesk`。用 `help` 查看完整参数。

```powershell
.\AstraDesk.exe --json status --probe | ConvertFrom-Json
.\AstraDesk.exe windows | Out-Host
.\AstraDesk.exe elements --actions --max-nodes 80 --depth 5 | Out-Host
$view = (.\AstraDesk.exe --json inspect --actions --max-width 960 | ConvertFrom-Json).result
$view | Select-Object pid,hwnd,count,totalElapsedMs
.\AstraDesk.exe screenshot --region 100 80 640 360 --format jpeg --no-cursor --out .\panel.jpg | Out-Host
.\AstraDesk.exe pixels 100 80 --rgb 20D654 --tolerance 8 --wait 3000 --check | Out-Host
.\AstraDesk.exe launch claude --check -- --version | Out-Host
```

仅需控件时用 `elements`。`inspect` 同时返回控件和前台窗口区域截图，区域内的遮挡物也会入图。窗口动作 `window` 和控件动作 `act` 均要求当前 `--pid` 和 `--hwnd`，参见[操作说明](MCP.md)。

最后两个例子中的 `--check` 只校验参数。需要实际执行时去掉该选项。`sequence 文件.json --check` 也支持离线检查。

| 工作 | 命令 |
|---|---|
| 生命周期 | `start`、`reconnect`、`signin`、`hide`、`show`、`control off`、`stop`、`quit` |
| 画面 | `display`、`display --width 1600 --height 900 --scale 125 --no-persist`、`display --reset` |
| 窗口 | `windows --query 标题片段`、`focus`、`window move`、`window raise`、`window minimize`、`window maximize`、`window restore`、`window close` |
| 观察与等待 | `observe`、`inspect`、`elements --actions`、`wait`、`wait-element` |
| 操作控件 | `act` 支持 `invoke`、`toggle`、`select`、`focus`、`expand`、`collapse`、`scroll`、`scroll_into_view`、`set_value`、`set_range` |
| 输入 | `click`、`drag`、`move --by`、`scroll`、`type`、`key`、`keydown`、`keyup`、`mousedown`、`mouseup`、`release-input`、`sequence` |
| 作业与进程 | `run`、`exec start`、`exec read`、`exec list`、`exec cancel`、`ps` |
| 协作 | `lease acquire --no-start`、`lease renew`、`lease status`、`lease release`。CLI 可通过进程环境变量 `ASTRADESK_TOKEN` 读取令牌，避免把令牌置于命令行 |
| 界面 | `language zh`、`language en`。Tab 切换控件，F2 展开详情。注册成功时 Ctrl+Alt+Shift+F 切换全屏，Ctrl+Alt+Shift+K 停止席位 |
