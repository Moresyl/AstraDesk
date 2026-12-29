# 构建与测试

需要 Windows x64、Visual Studio 2022 的 C++ 桌面工具、Windows SDK、CMake 和 Ninja。脚本通过 `vswhere` 查找工具链，也可以设置 `BUILD_TOOLS`。在仓库根目录用 PowerShell 7.2 或更新版本运行。

```powershell
.\tools\build.cmd Release -DASTRADESK_WERROR=ON
.\build\bin\AstraDesk.exe --channel qacheck --state-dir "$PWD\build\qa" selftest --json | ConvertFrom-Json
ctest --test-dir build --output-on-failure
```

`ctest` 需要放在 PATH 中，也可以使用 Visual Studio 的开发者终端。测试在独立通道运行。测试 UI 时，附加 `--ui-only --preview` 可将中英文画面写入指定的状态目录。README 截图来自同一套 Direct2D 绘制代码，使用示例状态。

## AddressSanitizer

```powershell
$env:ASTRADESK_BUILD_DIR = "$PWD\build\asan"
try {
    .\tools\build.cmd Debug -DASTRADESK_ASAN=ON -DASTRADESK_WERROR=ON
    ctest --test-dir build/asan --output-on-failure
} finally {
    Remove-Item Env:ASTRADESK_BUILD_DIR
}
```

## 隔离回归

- `tools/single-instance.ps1` 从两个路径并发启动，同一通道和不同通道各测 12 次，共用目录时都只保留一个主进程。另用独立目录验证仅改变通道名大小写时不会重复启动。普通启动会发送唤回信号，隐藏和最小化启动不抢焦点。原进程退出后应能正常重启。
- `tools/mcp-lifetime.ps1 -Rounds 2` 让两个只读 MCP 客户端连接同一测试主进程，轮换关闭顺序，检查另一端仍可查询且辅助进程正常退出。测试不启动桌面。此可选脚本需要 PowerShell 7.2+ 和 .NET 10 SDK，首次运行从 NuGet 还原 `ModelContextProtocol.Core` 2.5.0。
- `tools/mcp-stateless.ps1` 模拟排队申请控制权时先关输入、先关输出和只关输入三种情况，检查原持有者、排队回复以及未送达的新租约能否及时回收。
- `tools/clients-smoke.ps1 -NativeClients -ClaudeTurn` 用临时配置验证本机 Codex 和 Claude Code 能否加载[只读检查技能](../skills/astradesk-inspect/SKILL.md)的三工具连接。另用仅开放状态查询的配置和本地模拟回复验证 Claude Code 的工具调用。测试不需要账户或运行中的子会话。
- `selftest` 用模拟时钟回放慢注销、请求被拒、身份变化和重复点击，再用模拟查看器检查断开与收尾消息迟到。无目标会话时，还会执行两轮真实后台停止任务，验证进度、重复请求、启动取消和退出时的等待。它不会注销 Windows 会话。
- `tools/package.ps1` 构建时调用 `tools/verify-package.ps1`，检查安装位置、快捷方式和静默升级的 MSI 计划。请在空闲测试机另行验收实际安装、回滚和卸载。
- `tools/compare-bench.ps1 -Before .\old\AstraDesk.exe -Exe .\build\bin\AstraDesk.exe` 交替测量管道、JSON 和模拟画面的延迟。不要把合成图像结果当作真实桌面帧率。

以下长测复制待测程序并创建独立通道与状态目录。每轮检查自测、MCP、管道和模拟截图，结果保存在指定目录。

```powershell
.\tools\stress.ps1 -Exe .\build\bin\AstraDesk.exe -Root "$PWD\build\stress\$([guid]::NewGuid())" -Until ([DateTimeOffset]::Now.AddHours(5)) -Extended
```

## 查看断开原因

`./tools/diagnose-display.ps1` 对照最近 6 小时的程序日志与 Windows 事件。默认检查断开前后 4 秒，输出中不含日志原文。可用 `-Since` 和 `-LogPath` 指定起始时间和日志。

- `RdpIddEvent` 表示同时段的系统事件 10121 提到了远程显示驱动。`VideoTimeout141` 表示 Windows 报告了[显示引擎超时](https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/bug-check-0x141---video-engine-timeout-detected)。仅凭两者同时出现无法确定具体硬件或软件原因。
- `RetryAfterMs` 和 `ReadyAfterMs` 分别表示从断开到发起重连、到恢复就绪的耗时。空值表示未在这段日志中看到对应记录。
- `status` 中的 `viewer.displayDriverFailures` 统计本次运行中以扩展码 17 开始的断开次数。`viewer.lastRecoveryMs` 记录最近一次从断开到确认恢复的用时。

## 验证范围

| 项目 | 验证方式 |
| --- | --- |
| Release 与 ASan | 两种构建分别运行 9 组 CTest。覆盖自检、启动、单实例、管道、MCP、客户端配置、函数调用及租约到期。 |
| 窗口 | 检查明暗主题、两种语言、不同 DPI、侧栏切换、接管与确认框。测试实例失焦、最小化和还原后，任务栏保留窗口。 |
| 兼容显示 | 使用模拟控件回放扩展码 17、普通断开、属性读取失败、主动停止、身份不匹配、恢复成功及失败后回退。真实显卡满载时的稳定性仍需在空闲测试机验证。 |
| 更新 | 用独立安装目录、测试密钥和本地清单，从测试版 0.4.99 升级到 0.5.0。持有租约时暂缓重启，释放后自动安装，保留隐藏状态与设置。覆盖缓存损坏、签名篡改、启动前替换、失败重试保护和卸载。 |
| 客户端 | 检查 10 种配置的命令、参数、权限和路径。Codex CLI 0.180.0、Claude Code 2.1.304 通过本地连接和工具调用测试。Claude Code 使用本地模拟模型回复。 |
| Qwen Code | 0.34.0 使用本地模拟模型和隔离的只读服务，覆盖正常调用、首次响应丢失以及信任和工具注解变化。客户端可能重放只读请求。 |
| DeepSeek Harness | 加载 [DSH 配置](DSH.md)，验证 MCP 管理器注册、查询状态、移除和再次加载。测试使用真实组件，未运行完整图形客户端。 |
| 锁屏 | 离线测试覆盖锁定与重连状态。真实锁屏期间子桌面画面、输入和后台任务须按[锁屏验收](LOCK-CHECK.md)独立验证。 |

`tools/live-smoke.ps1` 等真机测试需空闲的测试环境。请先阅读脚本说明，避免在正在工作的桌面上启动或停止子会话。
