# AstraDesk 锁屏验收

在仓库根目录运行以下命令。需要 Windows x64、PowerShell 7.2 以上和已编译的 `build\bin\AstraDesk.exe`。

**截至 2026 年 12 月 29 日，真实主机锁屏期间的子桌面交互仍待验收。** 早先已有子会话时，严格模式返回 `skipped_existing` 和非零退出码。会话释放后，v0.3.1 的空闲预检通过，未运行真机锁屏周期。Release 与 ASan 均已通过锁屏周期样本回放和双客户端通知测试。下面三种测试各自覆盖不同范围。

## 1. 在空闲测试机上验证输入、画面和后台任务

该测试会创建独立的 AstraDesk 席位，临时调整该席位的显示尺寸并还原，核验重复发送重连和登录请求时仍保持连接，并操作专用测试窗口。**结束时会停止并注销本次测试的子会话**。请勿在其中打开个人应用或存放未保存的工作。测试机需要能够在无需输入凭据的情况下启动席位。脚本不会调整远程桌面或锁屏策略。

先在主机解锁时运行预检。普通预检即使跳过也可能返回零，须看输出。

```powershell
pwsh -NoProfile -File .\tools\live-smoke.ps1
```

看到 `PASS preflight` 后运行严格模式。已有其他子会话或归属不明时，请保留原会话，在空闲测试机上运行。修改通道无法增加 Windows 的子会话名额。

```powershell
pwsh -NoProfile -File .\tools\live-smoke.ps1 -RunSeat -WatchSeconds 180 -RequireLockCycle
```

1. 等终端显示 `READY for a manual host lock`。观察时间从显示和连接连续性检查结束后开始计算。
2. 使用 Windows 正常锁屏，例如按 Win+L。保持锁定约 30 至 60 秒，再由本人正常解锁。在 180 秒的观察窗口内留出解锁后复测的时间。脚本不会代为锁屏或解锁。
3. 等脚本结束。检查退出码和终端打印的 `build\live\state qa…\live.json` 路径。严格模式下，跳过、只观察到半个周期、校验失败或清理失败都会返回非零退出码。

**通过标准**为退出码 0，且报告同时满足下表。

| 字段 | 要求 |
|---|---|
| `outcome`、`requireLockCycle`、`lockCycle` | 分别为 `passed`、`true`、`true` |
| `lockedSamples`、`lockedInteraction`、`lockedHeartbeat` | 至少两次稳定锁屏采样，交互和后续新心跳都为 `true` |
| `verifiedUnlock`、`unlockedCapture` | 解锁后重新操作专用窗口并回读画面，记录采集方式 |
| `preservedConnection`、`disconnects`、`stopped` | 依次为 `true`、`0`、`true`。显示更新及重复请求均保留连接，整段测试没有检测到断线，最后成功清理测试席位 |

脚本在同一宿主上验证中文输入回执、红色变绿色的标记、原始像素和 PNG 回读，并核对后台作业输出递增。锁屏期间本地接管应关闭，子桌面仍须可交互。跨锁屏边界的采样单独计数。两次不同锁屏的数据无法合并通过。

每次观察都要确认守护进程、会话和宿主身份一致，且 `connected` 和 `desktopAvailable` 都为 `true`。如果两次采样之间检测到掉线，即使下一次采样时已自动恢复，`disconnectCount` 也会增加，脚本会将其记为 `viewer_interrupted` 并判定失败。

同目录的 `live-samples.csv` 记录采样时间、锁屏状态、心跳年龄、作业计数、画面回读方式和是否执行了窗口检查。该表不含截图、输入内容或令牌。遇到 `cleanup_failed` 时请先核对本次报告里的通道、进程和会话身份，避免误停其他任务。请勿提供密码或分享整个状态目录。

## 2. 只观察已经在运行的 AstraDesk 席位

在解锁状态下开始，留出至少一次采样时间，正常锁屏并稍后解锁。使用该席位实际运行的 EXE、通道和状态目录。这里演示默认通道，若使用自定义配置请补充 `-StateDir`。

```powershell
pwsh -NoProfile -File .\tools\watch-seat.ps1 -Exe .\build\bin\AstraDesk.exe -Channel main -WatchSeconds 180 -RequireLockCycle
```

脚本只读取状态并请求 1×1 画面诊断，不启动或停止席位，不申请租约或发送输入。要求退出码 0、`lockCycle=True`、`failures=0`、`gaps=0`。该结果能确认心跳和画面回读，输入能力需要第 1 项验证。

## 3. 没有空闲子会话时做离线回归

```powershell
pwsh -NoProfile -File .\tools\smoke.ps1
pwsh -NoProfile -File .\tools\clients-smoke.ps1 -NativeClients -ClaudeTurn -LockReplay
```

第一条回放锁屏样本，只向隔离守护进程的隐藏窗口发送模拟通知。第二条需要能从 PATH 找到 `codex.exe` 和 `claude.exe`。测试使用临时配置，保持 Codex 会话在线，由本机回环服务模拟 Claude 的模型响应。两端读取同一测试租约和锁屏状态，并验证没有子桌面时画面探测返回 `seat_not_ready`。随后检查租约续期和解锁后的 Codex 状态。

本机测试使用 Codex CLI 0.180.0 和 Claude Code 2.1.304。没有调用外部模型，未改动已有客户端配置或 Windows 的实际锁屏状态。这些结果不能替代第 1 项真机验收。
