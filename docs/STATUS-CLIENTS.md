# 在多个客户端查询同一个桌面

同一次 Windows 登录中，多个客户端可以共用一个 AstraDesk 主进程。每个客户端会启动自己的 `AstraDesk.exe mcp` 通信进程。关闭其中一个连接，其他客户端仍可继续查询。

## CC Switch

在 AstraDesk 程序目录打开 PowerShell，生成一份仅查询状态的配置。

```powershell
.\AstraDesk.exe mcp-config generic --read-only --only astradesk_status
```

在 [CC Switch 的 MCP 面板](https://github.com/farion1231/cc-switch/blob/main/docs/user-manual/zh/3-extensions/3.1-mcp.md)选择「添加 MCP → 粘贴配置」，粘贴整段 JSON。确认名称是 `astradesk`，再选择要同步的客户端。若已有同名服务，先核对原配置和权限，避免覆盖。

如果手里只有 VS Code 的 `mcp.json`，复制 `servers` 里面的 `{"astradesk": {…}}` 这一层，保留名称和完整参数。不要粘贴整个文件。在[已测试的解析器版本](https://github.com/farion1231/cc-switch/blob/c491ea778ece41134020be02dd435f224e49136a/src/components/mcp/mcpDraft.ts#L286-L342)中，带 `servers` 外层的整份配置无法识别。

路径里有空格时，`command` 仍然只填程序路径，`args` 中的每个参数独占一项。重新连接后，确认这个服务只列出 `astradesk_status`。状态可能包含用户名和本机路径，请只交给可信客户端和模型。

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

## Gemini CLI

在 AstraDesk 程序目录生成只提供状态查询的配置。

```powershell
.\AstraDesk.exe mcp-config gemini --read-only --only astradesk_status
```

检查程序路径，将输出中的 `mcpServers.astradesk` 合并到可信项目的 `.gemini/settings.json`。保留其他服务器。运行 `gemini mcp list` 查看连接。交互时可逐次批准查询。

若要让非交互任务自动查询，先确认其他项目不会使用相同的服务名。下面的[用户级策略](https://geminicli.com/docs/reference/policy-engine/#special-syntax-for-mcp-tools)会匹配所有项目中同名服务和工具。状态可能含用户名、进程号和本地路径，只在信任服务及模型时启用。将规则保存至用户目录下的 `.gemini/policies/astradesk.toml`。

```toml
[[rule]]
mcpName = "astradesk"
toolName = "astradesk_status"
decision = "allow"
priority = 200
```

Gemini CLI 0.74.1 在发给模型的请求中使用 `mcp_astradesk_astradesk_status`。策略的 `toolName` 和 [`includeTools`](https://geminicli.com/docs/tools/mcp-server/) 都用短名 `astradesk_status`。若显示已连接但非交互任务找不到工具，分别检查服务端的 `--only`、客户端的 `includeTools` 和用户策略。

## Zero

在运行主窗口的程序目录打开 PowerShell。先用 `zero mcp list` 确认 `astra-status` 没有被其他服务占用。

```powershell
$bin = (Resolve-Path .\AstraDesk.exe).Path
zero mcp add astra-status -- $bin mcp --read-only --only astradesk_status
if ($LASTEXITCODE) { throw 'Could not register server' }
$check = zero mcp check astra-status --json | ConvertFrom-Json
$check.status
$check.toolCount
$check.tools.name
```

Zero 0.15.1 返回 `ok`、`1` 和 `mcp_astra_status_astradesk_status`。这一步只检查工具发现。要确认主进程，请调用这个工具并核对 `daemonPid`。不再需要时运行 `zero mcp remove astra-status`，主窗口和桌面会保留。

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

## Spring AI

在 PowerShell 7 中切换到 AstraDesk 程序目录，导出仅含状态查询的配置。该文件含本机路径，保留在本机。

```powershell
.\AstraDesk.exe mcp-config generic --read-only --only astradesk_status |
    Set-Content -Encoding utf8 "$HOME\astradesk-mcp.json"
```

在使用 `spring-ai-starter-mcp-client:2.1.1` 的 Spring Boot 应用中，添加以下配置。

```properties
spring.ai.mcp.client.type=SYNC
spring.ai.mcp.client.stdio.servers-configuration=file:${user.home}/astradesk-mcp.json
```

从 `SyncMcpToolCallbackProvider` 取出状态工具。下面的 `mapper` 使用 Jackson 3 的 `JsonMapper`。仅对本例的单个文本块做解析。

```java
var callback = java.util.Arrays.stream(provider.getToolCallbacks())
    .filter(tool -> tool.getToolDefinition().name().equals("astradesk_status"))
    .findFirst().orElseThrow();
var blocks = mapper.readTree(callback.call("{}"));
if (!blocks.isArray() || blocks.size() != 1 || !blocks.get(0).path("text").isString()) {
    throw new IllegalStateException("Unexpected MCP result");
}
var status = mapper.readTree(blocks.get(0).get("text").asString());
System.out.println(status.path("state").asString());
```

在 Spring Boot 4.2.1、Spring AI 2.1.1 和 JDK 21 上，该回调返回一个只含 `text` 字段的块。主进程离线时回调仍可正常返回，需继续检查 `daemonRunning` 和 `desktopAvailable`。

以上示例只验证隔离环境中的状态查询。DeepChat 1.2.0 覆盖会话配置、stdio 和结果处理模块，未测试图形界面。所有测试均未调用模型。

[返回 MCP 接入指南](MCP.md)
