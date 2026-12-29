# 用 DeepChat 和 AgentScope 查询桌面状态

同一次 Windows 登录中，多个客户端可以共用一个 AstraDesk 主进程。每个客户端会启动自己的 `AstraDesk.exe mcp` 通信进程。关闭其中一个连接，其他客户端仍可继续查询。

## DeepChat

在 AstraDesk 程序目录打开 PowerShell，运行以下命令。

```powershell
.\AstraDesk.exe mcp-config generic --read-only --only astradesk_status
```

把输出的 JSON 粘贴到 [DeepChat 的 MCP 配置](https://github.com/ThinkInAIXYZ/deepchat/wiki/MCP-%E4%BD%BF%E7%94%A8%E6%89%8B%E5%86%8C)，启用服务并在当前会话中选中它。保留 `command` 和 `args` 的原始结构。即使路径中有空格，也无需手动加引号。

询问「独立桌面现在可以操作吗？只查状态，不显示用户名或路径。」工具返回值本身可能含本机信息，请只连接可信客户端和模型。

| 返回值 | 含义 |
|---|---|
| `daemonRunning=false` | MCP 进程未连上主进程。核对程序路径、通道和状态目录 |
| `state=stopped` | 主进程在线，独立桌面未启动 |
| `desktopAvailable=true` 且 `seatDesktop=interactive` | 当前可交互。这份只读配置仍然只能查询状态 |

## AgentScope

把 [agentscope_status.py](agentscope_status.py) 保存到本地。在已安装 `agentscope==2.0.13` 的 Python 环境中，将最后一个参数换成本机程序路径。

```powershell
python .\agentscope_status.py "C:\Apps\AstraDesk\AstraDesk.exe"
```

脚本并发查询两次，只输出两个连接的状态和它们是否连到同一个主进程。无需模型或 API 密钥。

- 在 `enable_tools` 中填写服务端原名 `astradesk_status`。
- 在 `list_tools()` 的返回值里查找带前缀的名称，如 `mcp__observer__astradesk_status`。把这个名称直接填进筛选列表会得到空列表。
- 两个连接均通过程序参数 `--read-only --only astradesk_status` 限定工具。客户端筛选只用于控制工具列表。

本例使用 DeepChat 1.2.0 的会话配置、stdio 和结果处理模块，以及 AgentScope 2.0.13 的 Python 客户端验证。验证范围为隔离环境中的状态查询，未覆盖 DeepChat 图形界面和模型自主调用。

[返回 MCP 接入指南](MCP.md)
