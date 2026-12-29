# AstraDesk 架构与运行边界

AstraDesk 的查看器、服务、命令行和 MCP 服务端共用同一个可执行文件。它通过 Windows 子会话让 AI 拥有自己的桌面、窗口和输入环境。主机与子会话共用用户文件权限，安装的软件、网络访问和可访问的数据都要按当前账户的权限评估。需要隔离不可信代码时，应使用专门的账户或受控虚拟机。

## 窗口与交互

- 首页左栏可切换独立桌面、MCP 接入和环境检查。折叠后保留图标，状态保存在 compactSidebar。进入桌面后收起整条侧栏。桌面顶栏显示接管状态、停止、设置、分辨率和全屏。环境检查、MCP 接入、外观和语言集中在设置中。Windows 负责窗口拖动、调整大小与系统命令。界面使用 Direct2D、DirectWrite 和系统字体。
- 初始窗口为 1024 × 640 DIP。扣除顶栏、状态栏和可选的详情面板后，按远端宽高比居中放置 RDP 控件。画面和控件输入共享同一矩形，留边位于控件外。调整本机窗口不会请求更改远端分辨率。远端尺寸变化后重新计算显示区域。
- 还原窗口优先使用 DWM 圆角。系统不支持该属性或处于远程会话时，按 DPI 设置圆角窗口区域。最大化和全屏清除圆角。
- 启动和停止时，计时器只在可见、未锁定且允许动画时运行。进度环根据实际经过的时间绘制，遵循系统动画偏好。
- 设置通过副本原子写入状态目录的 `config.json`，写入失败时保留原值。Windows 键、剪贴板和声音由下一次连接应用，保存设置不会重建运行中的 RDP 控件。
- 灰色「仅查看」表示未接管，亮蓝色「已接管」表示本地控制已启用。锁屏时禁用接管。普通最小化保留任务栏按钮，保持上次的查看器大小，关闭主窗口则隐藏到托盘。两者都不会主动断开桌面。
- 显示、设置（含外观和 MCP 配置）、托盘和停止确认面板使用独立的分层窗口，显示在远程桌面控件上方。确认期间主消息循环继续处理锁屏和会话通知。确认前会重新核对会话号、宿主进程和状态。
- 环境检查只报告桌面运行条件。启动、打开界面和心跳均不扫描 AI 客户端。
- `status` 立即返回缓存，并按需在后台刷新客户端状态，两次刷新至少间隔 8 秒。`appsSampled=false` 表示尚无检测结果。需要实时结果时调用 `apps` 或 `apps.status`。可选客户端仍可通过 CLI 和 MCP 启动。

## 进程和会话归属

| 角色 | 工作位置 | 关键职责 |
|---|---|---|
| 查看器与守护进程 | 当前交互会话 | 窗口、托盘、RDP 控件、单实例、状态机、租约、心跳和电源请求 |
| `__seat-host` | 已核验的子会话 | 截屏、输入、UI Automation、应用启动、显示测量、作业和进程管理 |
| CLI、MCP、函数桥 | 本机客户端进程 | 翻译参数、校验消息、连接控制管道。只有守护进程和席位宿主之间使用席位管道 |
| `__apply-setup` | 经 UAC 提权的安装助手 | 仅在应用机器设置时工作。平时使用和诊断无需常驻管理员进程 |

### 重复打开时发生了什么

同一次 Windows 登录中，双击快捷方式会唤回已有的主窗口。重复的后台启动、最小化启动和托盘启动会静默退出。要核对主进程，按[使用指南](USAGE.md#开始使用)对比两次查询的 `daemonPid`。

![启动时先检查通道和配置目录。已有主进程时，普通启动请求显示原窗口，静默启动直接退出。](images/single-instance.png)

[流程图源文件](images/single-instance.json) · [Archify 3.5.0](https://github.com/tt-a1i/archify/releases/tag/v3.5.0) · [启动逻辑](../src/daemon/daemon.cpp) · [并发测试](../tools/single-instance.ps1)

- 默认配置位于 `%LOCALAPPDATA%\AstraDesk`，包括 `config.json` 和滚动日志 `astradesk.log`。启动时将 `--state-dir` 转为绝对路径并传给相关进程。
- 默认通道为 `main`。通道名与 Windows 命名管道一致，匹配时忽略大小写。只有同时指定独立状态目录和非默认通道时才使用独立的通道互斥量。守护进程还用卷号和目录文件 ID 创建具名事件，通过不同通道、短路径或目录联接打开同一目录也会触发单实例检查。
- 唤回事件只请求显示窗口，不传递命令行参数。控制管道仍按通道隔离。旧版没有激活事件时，程序尝试通过控制管道调用 `seat.show`。

### 子会话的创建与停止

1. 根据微软的[子会话说明](https://learn.microsoft.com/en-us/windows/win32/termserv/child-sessions)，一台系统同时只能有一个活动且已连接的子会话。切换通道不会增加数量。创建前串行检查占用，无法确认空闲时停止创建。当前会话 ID 有效时，查询成功并返回 `ULONG(-1)` 表示没有子会话。本机 Windows 11 在空闲时还会返回 `FALSE` 并写入 `ULONG(-1)`，错误码为 `ERROR_NOT_FOUND`（1168）。AstraDesk 也接受这一特定组合。其他查询失败仍视作未知。参见 [WTSGetChildSessionId](https://learn.microsoft.com/en-us/windows/win32/api/wtsapi32/nf-wtsapi32-wtsgetchildsessionid)。
2. `src/rdp/viewer.cpp` 使用系统 `atl.dll` 中的 `AtlAxWinInit` 和 `AtlAxGetControl` 托管 RDP ActiveX，开启 `ConnectToChildSession`。工程用自己的 `ComPtr<T>` 管理 COM 引用，无需 ATL 开发头文件。连接点接收连接、登录、断开和尺寸事件。
3. 登录后通过任务计划程序 COM 接口按会话 ID 启动席位宿主。管道双方核对真实 PID、会话、可执行文件、通道、状态目录及当前绑定关系。宿主跟踪原守护进程的进程对象。原进程退出后，新守护进程必须重新核验归属才能附着。
4. 停止路径只处理此守护进程跟踪且再次确认的目标。无法确认身份时拒绝，禁止按名字清理进程、按系统发现的任意子会话号注销或回退到主桌面。每次停止只提交一次注销请求。Windows 接受后继续核对原会话，停止期间禁止重连。若 60 秒后仍能确认原宿主就绪，则提示检查阻止注销的应用。宿主已退出时，继续等待系统确认原会话消失。界面通过消息和定时检查两种方式接收结果。强制停止是单独的显式请求。`ps.kill` 也检查目标进程的会话。

### 状态和重连

```text
stopped → starting → connecting → signing-in → starting-host → ready
                          ↘ logon-error / error                 ↕
                                                             detached
ready / detached → stopping → stopped
```

启动前检查 Windows 子会话。首页发现其他应用占用时仅显示会话号和重新检查入口。可见的空闲窗口约每 5 秒检查一次占用变化。主界面不收集密码。Windows 身份验证失败后可在本机继续原登录过程。

`ready` 表示查看器已登录且曾成功连接席位宿主。`detached` 表示已跟踪原会话，正在恢复查看器。两者的 `seatReady` 都可以为真。Windows 登录后可能仍在切换输入桌面，因此首次截图或操作前要等待 `desktopAvailable=true`。只有 `ready`、查看器确认已连接、有宿主 PID、子桌面最近一次采样为 `interactive` 且未超过 12 秒时，`desktopAvailable` 才为真。

- AstraDesk 向 RDP 控件请求 15 秒保活，控件拒绝时再请求 60 秒。约每秒轮询一次连接状态，约每 3 秒检查席位心跳。连接状态读取失败时保留连接，暂停报告桌面可用。
- 优先让 Windows 自动恢复。控件确认空闲且原宿主身份核验通过时，AstraDesk 静默重试，等待从 1 秒逐步增加至 15 秒，次数不限。显示驱动故障可在下一次身份核验后立即重连，每 15 秒最多一次提前重试。单次观察 20 秒后仍在连接的控件继续由 Windows 管理。恢复后核对原进程、会话和新心跳，弃用跨连接的旧样本。
- 意外断开时读取一次控件的 `ExtendedDisconnectReason`。仅当已跟踪的桌面收到扩展码 17 时，自动为下次连接请求兼容显示。通过 [IMsRdpExtendedSettings](https://learn.microsoft.com/en-us/windows/win32/termserv/imsrdpextendedsettings-property) 设置 `EnableFrameBufferRedirection=true` 和 `EnableHardwareMode=false`。若未恢复到 `ready` 就需要再次连接，自动尝试会退回默认方式。手动开启 `graphicsCompatibility` 时则始终优先请求兼容显示。`viewer.graphicsRequest` 记录请求值，Windows 最终采用的图形路径可能不同。
- `disconnectCount` 统计当前守护进程检测到的意外断线，同一次中断收到重复事件只算一次。`disconnectedMs` 是当前处于 `detached` 的时长。`reconnectCount` 只记录 AstraDesk 实际发起的重连。判断是否中断时还须核对守护进程、宿主 PID 和会话号。
- 心跳连续丢失 15 秒后，只有确认原宿主进程已退出、查看器仍登录且 WTS 仍指向原子会话，才尝试在原桌面重新启动宿主。桌面程序可以继续运行。宿主进程内的作业状态和缓冲区可能丢失。
- `display.set` 仅请求实时更新并在席位内复测。失败返回 `display_not_applied` 和测量信息，不会拆除查看器。临时调整用 `persist=false`，还原用 `reset=true`。不支持实时修改时可在下次启动前指定尺寸。
- 已就绪时 `signin` 和 `reconnect` 均保留连接。要求全新启动时如有活动席位，返回 `seat_active`。停止时若无法确认归属或注销结果，保留查看器和跟踪信息，取消退出。
- `status` 仅在 `stopping` 期间附带 `stop.elapsedMs` 和 `stop.logoffAccepted`。后者表示 Windows 已接受注销请求，完成以 `state=stopped` 为准。等待启动的客户端收到 `start_cancelled` 后应停止重试，等用户再次启动桌面。

## 主机锁屏和子桌面

守护进程订阅 Windows 会话通知，启动、恢复和约每 5 秒补查锁屏状态。参见 [WTSINFOEX_LEVEL1](https://learn.microsoft.com/en-us/windows/win32/api/wtsapi32/ns-wtsapi32-wtsinfoex_level1_w)。`lockStateKnown` 表示是否已读到主机锁屏状态，`lockStateAgeMs` 表示距上次状态变化的时间。

- 主机锁屏会取消查看器本地接管，保留席位、租约和后台任务。隐藏、最小化也会撤销本地接管。解锁后需要用户重新接管。凭据交给本机 Windows 登录界面。AstraDesk 不自动解锁，也不通过 CLI、管道、配置或日志传送 Windows 登录密码。
- 席位宿主独立查询本会话锁屏状态及 [GetUserObjectInformationW 的 UOI_IO 标志](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getuserobjectinformationw)。当子桌面无法接收输入或已锁定时，拒绝截图、取色、画面探测、窗口聚焦、控件动作和输入。仍可检查任务和清理按住状态。主机锁屏本身不触发这项拒绝。
- 有活动席位时，UI 线程通过 `ES_CONTINUOUS | ES_SYSTEM_REQUIRED` 请求避免空闲睡眠，在停止时撤销。屏幕可以熄灭，Windows 可以正常锁屏。强制睡眠、系统更新、组织策略、合盖和注销仍可能中断任务。
- `status --probe` 和 `astradesk_status` 的 `probeCapture=true` 会在可用席位尝试 1×1 回读，返回 `captureProbe`。该请求无图像和像素内容，也不写文件。成功只证明此刻可以读取，判断画面是否更新还需使用已知变化的标记。

| `seatDesktop` | 解读 |
|---|---|
| `interactive` | 最近一次检查时子桌面可交互。实际操作还会即时检查 |
| `inactive` 或 `locked` | 子桌面失去输入资格或子会话被锁定。等待恢复 |
| `pending` 或 `unknown` | 尚未收到首个样本，或无法获取输入桌面标志 |
| `stale` | 样本已超过 12 秒，先检查宿主进程和重连状态 |
| `offline` | 席位未处于可用状态 |

锁屏期间实际验证到哪一步见[验收记录](VERIFICATION.md)。

## 控制、权限和并发

控制管道 `\\.\pipe\astradesk-control-<channel>` 与席位管道 `\\.\pipe\astradesk-seat-<channel>` 都使用逐行 UTF-8 JSON，拒绝远程管道连接。每行上限 32 MiB。控制请求示例为 `{"op":"status","probeCapture":true}`。成功封包包含 `ok=true` 和 `result`，失败封包包含 `ok=false`、`errorCode` 与 `error`。连接或读取失败时请区分 `not_running`、`timed_out`、`pipe_closed` 和 `bad_response`。管道为内部协议，集成优先使用 [MCP](MCP.md)、[函数桥](BRIDGE.md) 或 CLI。

| 实现 | 并发约束 |
|---|---|
| `src/daemon/daemon.cpp` | STA 线程管理消息、ActiveX 和界面操作。`OnUi` 的排队任务在超时后可取消，已开始的动作可能执行完毕。启动代次隔离过期回调，退出时等待工作线程并处理消息 |
| `src/core/pipe.cpp` | 受限工作线程处理客户端。空闲回收，显式处理还未写请求就断开的连接。转发前检查目标进程并移除租约令牌 |
| `src/daemon/lease.cpp` | 只有一个写者。令牌、身份、到期和客户端退出均参与判定。释放时先进入恢复阶段，清理输入和临时显示后再接纳下一位写者 |
| `src/seat/input.cpp`、`sequence.cpp` | 手势串行，跟踪按下的键和鼠标按钮。组合动作先校验，支持前台窗口及进程检查，输入中断后可调用 `release-input` |
| `src/seat/elements.cpp`、`element_actions.cpp` | 在前台窗口按层遍历，限制深度与节点数。跳过密码控件的敏感内容和子树。写入要求唯一、已启用、归属匹配的目标。只有滚入视野动作允许目标在可视区域外 |
| `src/seat/desktop.cpp` | 同时核对窗口与进程，管理前台、层级、位置、大小和状态。关闭使用 `WM_CLOSE`。回读超时需检查实际状态 |
| `src/core/process.cpp`、`src/seat/jobs.cpp` | 限制子进程继承句柄，挂起创建后再尝试分配 Job Object。分配失败时取消可终止直接子进程，不能保证结束其全部后代。最多同时 16 个作业，最多保留 32 条，每个输出流缓存 2 MiB。查阅 `truncated` 和 `hasMore` |

**查看器输入。** 默认请求将 Windows 组合键转发给席位，系统保留键及本机热键仍受 Windows 和 RDP 约束。`src/rdp/pointer_guard.cpp` 在当前查看器进程限制 RDP 控件移动主机鼠标，仅在接管时允许。可以从状态的 `guard` 字段检查。默认关闭共享剪贴板和磁盘重定向。共享 Windows 账户本身仍可读写相同文件。

## 截图和取色

- `src/seat/readback.cpp` 与 `capture.cpp` 使用 DXGI Desktop Duplication，优先按请求矩形回读。已知上一帧时可利用移动矩形和脏区信息跳过无关更新。驱动不支持时按请求允许 GDI 回退。参考 [Desktop Duplication](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/desktop-dup-api) 和 [CopySubresourceRegion](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11devicecontext-copysubresourceregion)。
- 截图先裁切、按需叠加光标，再缩放并用 WIC 编码。最近帧缓存限制为 64 MiB，空闲约 30 秒、释放租约或失去所有者时清理。`ifFrame` 只能用于内联请求。没有匹配基准时重新返回图像。
- `desktop.inspect` 依次查询控件和前台窗口与屏幕相交的区域。使用独立构造的内联 JPEG 请求，前后复核窗口、进程、矩形和子桌面输入资格。截图不是原子快照，可能包含遮挡物，UIA 的字段过滤不作用于像素。
- `src/seat/pixels.cpp` 直接读取同一帧的颜色，跳过图像编码和 Base64。适合已知位置的进度灯或应用自绘标记。颜色判定应设置合理容差并核实窗口位置。

## 机器设置和恢复

先执行 `doctor` 和 `setup-plan [--fps] [--gpu]`。检查 `canApply`、`childSessionState`、`childSessionId` 和各项预计变更。`setup-plan --undo` 预览可恢复范围。这些命令不会应用设置。变更前须确认组织策略、已有规则以及开放远程桌面主机的影响。

1. `setup` 在系统确认没有子会话时才尝试修改机器设置。它可能启用远程桌面主机、启动所需服务、启用子会话及可选的帧率和 GPU 设置。不会自动新增防火墙规则，不会重启正在运行的 TermService，也不会主动注销已有子会话。已有防火墙规则仍会影响网络可达性。
2. 子会话支持、FPS 和 GPU 的原值按实际修改记录在 `HKLM\SOFTWARE\AstraDesk\Setup`。`setup --undo` 只处理本项目记录且当前值仍匹配的项目。后续由用户或策略更改的值保留。检查每项结果，失败可能发生在部分应用之后。
3. `setup --undo` 不撤销远程桌面主机、服务或防火墙设置。用户范围的后台渲染调整由原调用用户执行，先用 `rendering status` 查看，按需另行运行 `rendering restore`。某些改动在系统下一次重启后才生效。
