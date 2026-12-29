# 在多个客户端查询同一个桌面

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

## Agno

程序路径包含空格或中文时，把路径和参数分开传给 `StdioServerParameters`。下面的脚本使用 `agno[mcp]==3.3.6`，运行时传入 AstraDesk.exe 的完整路径。

```python
import asyncio
import json
import sys
from pathlib import Path

from agno.tools.mcp import MCPTools
from mcp import StdioServerParameters


async def main():
    status = "astradesk_status"
    server = StdioServerParameters(
        command=str(Path(sys.argv[1]).resolve(strict=True)),
        args=["mcp", "--read-only", "--only", status],
    )
    async with MCPTools(transport="stdio", server_params=server) as tools:
        result = await tools.functions[status].entrypoint()
        if result.is_error:
            raise RuntimeError("Status query failed")
        print(json.loads(result.content).get("state", "unknown"))


asyncio.run(main())
```

## LlamaIndex

频繁检查桌面时，在一个 `ClientSession` 中完成工具发现和多次查询。把会话传给 `McpToolSpec`，在退出上下文之前完成调用。这样可以省去反复启动 MCP 通信进程的开销。

打开 AstraDesk 主窗口，无需启动子桌面。在装有 `llama-index-tools-mcp==0.7.0`、`llama-index-core==0.14.26` 和 `mcp==2.4.1` 的 Python 环境中运行[对比脚本](llamaindex_status.py)。

```powershell
python .\llamaindex_status.py "C:\Apps\AstraDesk\AstraDesk.exe"
```

脚本交替测试默认客户端和复用会话两种方式。预热后各测 6 轮，报告每轮发现工具并串行查询 10 次的总耗时中位数。若主进程离线或发生变化，脚本会停止计时。

以上示例只验证隔离环境中的状态查询。DeepChat 1.2.0 覆盖会话配置、stdio 和结果处理模块，未测试图形界面。所有测试均未调用模型。

[返回 MCP 接入指南](MCP.md)
