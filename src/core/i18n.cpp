#include "core/i18n.h"

#include <unordered_map>

namespace astra::i18n {

namespace {

struct Entry {
    const char* key;
    const char* zh;
    const char* en;
};

// Every user-facing string in AstraDesk lives here, in Chinese and English.
// The UI can switch language at any time; the CLI and doctor follow the same setting.
constexpr Entry kTable[] = {
    // ------------------------------------------------------------ brand
    {"app.name", "AstraDesk", "AstraDesk"},
    {"app.full", "AstraDesk", "AstraDesk"},
    {"app.subtitle", "AI 专属独立桌面", "A dedicated desktop for AI"},
    {"app.version", "版本 {0}", "Version {0}"},

    // ------------------------------------------------------------ toolbar
    {"btn.start", "启动桌面", "Start desktop"},
    {"btn.starting", "正在启动…", "Starting…"},
    {"btn.stop", "停止桌面", "Stop desktop"},
    {"err.openPanel", "无法打开面板，未执行操作。", "Could not open the panel. No action was taken."},
    {"control.view", "仅查看", "View only"},
    {"control.on", "已接管", "In control"},
    {"control.locked", "已锁定", "Locked"},
    {"control.takeHint", "点击接管键鼠", "Click to take control"},
    {"control.releaseHint", "点击切回仅查看", "Click to return to view only"},
    {"control.label", "本地接管", "Local control"},
    {"btn.cancel", "取消", "Cancel"},
    {"btn.confirmStop", "停止", "Stop"},
    {"btn.quitStop", "停止并退出", "Stop and quit"},
    {"btn.fullscreen", "全屏", "Full screen"},
    {"btn.exitFullscreen", "退出全屏", "Exit full screen"},
    {"btn.reconnect", "重新连接", "Reconnect"},
    {"btn.signin", "登录 Windows", "Sign in to Windows"},
    {"btn.details", "详情", "Details"},
    {"btn.display", "显示", "Display"},
    {"btn.reset", "还原启动设置", "Restore startup settings"},
    {"btn.displaySave", "下次启动生效", "Apply on startup"},
    {"btn.displayTemp", "仅本次", "This session"},
    {"btn.close", "关闭", "Close"},
    {"btn.config", "复制 MCP 配置", "Copy MCP config"},
    {"btn.setup", "一键安装", "Run setup"},
    {"btn.copyLog", "复制日志路径", "Copy log path"},
    {"btn.openLog", "打开日志", "Open log"},
    {"btn.doctor", "重新检查", "Recheck"},
    {"btn.lang.toEn", "English", "English"},
    {"btn.lang.toZh", "中文", "中文"},

    // ------------------------------------------------------------ home / empty state
    {"nav.expand", "展开侧栏", "Expand sidebar"},
    {"nav.collapse", "收起侧栏", "Collapse sidebar"},
    {"nav.desktop", "独立桌面", "Desktop"},
    {"nav.mcp", "MCP 接入", "MCP connections"},
    {"nav.settings", "设置", "Settings"},
    {"prefs.showWindow", "启动时显示主窗口", "Show window on startup"},
    {"prefs.notify", "首次转入后台时通知", "Notify on first close to tray"},
    {"prefs.update", "自动更新", "Automatic updates"},
    {"update.check", "检查更新", "Check for updates"},
    {"update.checking", "正在检查…", "Checking…"},
    {"update.latest", "已是最新版本", "Up to date"},
    {"update.download", "正在下载…", "Downloading…"},
    {"update.failed", "更新失败，重试", "Update failed · Retry"},
    {"update.available", "发现新版本", "Update available"},
    {"update.ready", "空闲时重启更新", "Restart when idle"},
    {"update.restart", "重启更新", "Restart to update"},
    {"update.notice", "新版本已就绪，桌面停止后自动更新", "Update ready. Installation will wait until the desktop stops."},
    {"prefs.motion", "界面动画", "Interface animations"},
    {"prefs.desktop", "独立桌面", "Desktop"},
    {"prefs.next", "下次连接时生效", "Applies on next connection"},
    {"prefs.keys", "将 Windows 键发送到桌面", "Send Windows key to desktop"},
    {"prefs.clipboard", "共享剪贴板", "Share clipboard"},
    {"prefs.audio", "在本机播放桌面声音", "Play desktop audio locally"},
    {"prefs.graphics", "优先使用兼容显示", "Prefer compatible graphics"},
    {"prefs.error", "无法保存设置", "Couldn’t save settings"},
    {"nav.theme", "外观", "Appearance"},
    {"nav.checks", "环境检查", "Diagnostics"},
    {"nav.version", "AstraDesk", "AstraDesk"},
    {"theme.dark", "深色", "Dark"},
    {"theme.light", "浅色", "Light"},
    {"theme.system", "系统", "System"},
    {"home.title", "独立桌面", "Independent desktop"},
    {"guide.title", "使用指南", "Quick guide"},
    {"guide.control", "如何接管键鼠？", "How do I use the mouse and keyboard?"},
    {"guide.control.body", "启动后，点击顶部的「仅查看」接管键鼠。再次点击蓝色的「已接管」即可交还控制。",
      "After starting, click View only to take control. Click the blue In control button to release the mouse and keyboard."},
    {"guide.agent", "如何连接 Codex 和 Claude Code？", "How do I connect Codex or Claude Code?"},
    {"guide.agent.body", "打开「设置」里的「MCP 接入」，选择权限，再点击客户端名称。将复制的配置粘贴到客户端的 MCP 配置文件中。",
      "Open Settings → MCP connections. Choose permissions and click a client to copy its configuration. Paste it into the client’s MCP configuration file."},
    {"guide.display", "如何调整分辨率？", "How do I change the resolution?"},
    {"guide.display.body", "点击右上角的分辨率。启动前设置默认值，运行中只调整本次桌面。拖动窗口会等比缩放画面，按 F11 可切换全屏。",
      "Choose a resolution at the top right. Set the default before starting, or change it for this session while running. Resizing keeps the picture in proportion. F11 toggles full screen."},
    {"guide.background", "关闭窗口后，程序还会运行吗？", "Will my apps keep running if I close the window?"},
    {"guide.background.body", "关闭窗口后，桌面会在后台运行。点击系统托盘里的 AstraDesk 图标即可返回。选择「停止」会关闭桌面中的所有程序。",
      "Closing the window keeps the desktop running. Click AstraDesk in the system tray to return. Stop closes all apps on the desktop."},
    {"home.busy", "桌面已被占用", "Desktop in use"},
    {"home.busyHint", "会话 {0} 释放后即可启动。", "Wait for session {0} to end."},
    {"home.unknown", "无法获取桌面状态", "Desktop status unavailable"},
    {"home.unknownHint", "请稍后重试。", "Try again later."},
    {"home.auth", "需要 Windows 验证", "Windows sign-in required"},
    {"home.authHint", "请在系统窗口中验证身份。", "Follow the Windows sign-in prompt."},
    {"home.unlock", "请先解锁主桌面。", "Unlock the host first."},
    {"home.mcp", "配置 MCP", "Configure MCP"},
    {"home.error", "桌面启动失败", "Couldn’t start the desktop"},
    {"home.recover", "正在恢复连接", "Restoring connection"},
    {"home.blockedTitle", "需要配置环境", "Setup required"},
    {"home.setup", "配置需要管理员权限。", "Administrator access required."},
    {"home.wait", "正在检查环境", "Checking system"},
    {"mcp.intro", "选择客户端，复制配置。", "Select a client to copy its configuration."},
    {"mcp.operate", "桌面操作", "Desktop control"},
    {"mcp.read", "只读", "Read only"},
    {"mcp.readHint", "可查看窗口、控件和截图。", "Read windows, controls and screenshots."},
    {"mcp.controlHint", "可操作桌面，无法停止或退出。", "Desktop control without stop or quit."},
    {"mcp.generic", "通用 MCP", "Generic MCP"},
    {"mcp.copy", "复制", "Copy"},
    {"f.disconnects", "意外断线次数", "Disconnections"},
    {"confirm.title", "停止桌面？", "Stop desktop?"},
    {"confirm.quit", "退出 AstraDesk？", "Quit AstraDesk?"},
    {"confirm.stop", "所有应用将关闭，未保存的更改会丢失。", "Apps will close. Unsaved changes will be lost."},
    {"menu.more", "桌面选项", "Desktop options"},
    {"menu.resolution", "分辨率", "Resolution"},
    {"menu.language", "语言", "Language"},
    {"err.liveDisplayOnly", "未能切换显示设置，连接已保留。", "Display unchanged. Still connected."},
    {"home.checked", "检查通过", "Checks passed"},
    {"home.checking", "正在检查…", "Checking…"},
    {"home.detached", "正在重连原桌面。", "Reconnecting to your desktop."},
    {"home.connecting", "正在连接桌面…", "Connecting to desktop…"},
    {"home.signingIn", "请在系统窗口中登录 Windows。", "Sign in to Windows when prompted."},
    {"home.startingHost", "正在准备桌面…", "Preparing desktop…"},
    {"home.notElevated", "更改系统设置需要管理员权限。", "System changes require administrator access."},
    {"home.hotkeys", "Ctrl+Alt+Shift+K 停止  ·  F11 全屏", "Ctrl+Alt+Shift+K  Stop  ·  F11  Full screen"},

    // ------------------------------------------------------------ fields
    {"f.state", "状态", "State"},
    {"f.message", "说明", "Message"},
    {"f.session", "子会话", "Child session"},
    {"f.hostPid", "席位宿主进程", "Seat host PID"},
    {"f.viewer", "查看器", "Viewer"},
    {"f.display", "分辨率", "Display"},
    {"f.scale", "缩放", "Scaling"},
    {"f.displayStartup", "启动时显示", "Startup display"},
    {"f.lease", "租约", "Lease"},
    {"f.guard", "指针保护", "Pointer guard"},
    {"f.control", "本地控制", "Local control"},
    {"f.channel", "通道", "Channel"},
    {"f.log", "日志文件", "Log file"},
    {"f.stateDir", "状态目录", "State directory"},
    {"f.user", "用户", "User"},
    {"f.host", "主桌面", "Host desktop"},
    {"v.locked", "已锁屏", "Locked"},
    {"v.unlocked", "已解锁", "Unlocked"},
    {"v.lockUnknown", "锁屏状态未知", "Lock state unknown"},
    {"v.keepAwake", "阻止自动睡眠", "Idle sleep inhibited"},
    {"err.inputBusy", "上一次输入尚未完成，请稍后重试。", "Another input operation is in progress. Try again shortly."},
    {"err.jobLimit", "同时运行的作业已达上限，请稍后重试。", "Too many running jobs. Try again later."},
    {"err.seatInactive", "子桌面暂时无法接收输入。可继续运行后台任务，待子桌面可用后重试。", "The seat is not the active input desktop. Background jobs can continue. Retry when the seat becomes interactive."},
    {"f.captureProbe", "画面探测", "Capture probe"},
    {"f.seatDesktop", "子桌面", "Seat desktop"},
    {"seatDesktop.interactive", "可交互", "Interactive"},
    {"seatDesktop.inactive", "暂时无法接收输入", "Inactive input desktop"},
    {"seatDesktop.pending", "等待首次心跳", "Awaiting first heartbeat"},
    {"seatDesktop.stale", "心跳超时", "Stale heartbeat"},
    {"seatDesktop.locked", "子桌面已锁屏", "Seat locked"},
    {"seatDesktop.unknown", "交互状态未知", "Input state unknown"},
    {"seatDesktop.offline", "未启动", "Offline"},
    {"err.hostLocked", "主桌面已锁屏，请解锁后再登录或接管。", "Unlock the host desktop before signing in or taking control."},
    {"f.daemonPid", "守护进程 PID", "Daemon PID"},
    {"f.elevated", "管理员权限", "Administrator"},
    {"f.english", "English", "English"},

    // ------------------------------------------------------------ values
    {"v.connected", "已连接", "Connected"},
    {"v.disconnected", "未连接", "Disconnected"},
    {"v.enabled", "已启用", "Enabled"},
    {"v.disabled", "未启用", "Disabled"},
    {"v.on", "开", "On"},
    {"v.off", "关", "Off"},
    {"v.yes", "是", "Yes"},
    {"v.no", "否", "No"},
    {"v.none", "无", "None"},
    {"v.unknown", "未知", "Unknown"},
    {"v.leaseHeld", "{0} · 剩余 {1} 秒", "{0} · {1}s left"},
    {"v.leaseFree", "无人持有", "Free"},
    {"v.guard", "已修补 {0} 处 · 拦截 {1} 次 · 放行 {2} 次", "{0} patched · {1} blocked · {2} forwarded"},
    {"v.guardOff", "未安装", "Not installed"},

    // ------------------------------------------------------------ states
    {"state.starting", "正在启动", "Starting"},
    {"state.connecting", "正在连接", "Connecting"},
    {"state.signing-in", "正在登录", "Signing in"},
    {"state.starting-host", "正在准备桌面", "Preparing desktop"},
    {"state.ready", "就绪", "Ready"},
    {"state.stopping", "正在停止", "Stopping"},
    {"stop.preparing", "正在准备关闭 · {0} 秒", "Preparing to close · {0}s"},
    {"stop.logoff", "等待 Windows 注销 · {0} 秒", "Waiting for Windows to sign out · {0}s"},
    {"stop.delayed", "Windows 尚未确认注销 · {0} 秒", "Sign-out still unconfirmed · {0}s"},
    {"stop.background", "在后台继续", "Continue in background"},
    {"state.stopped", "已停止", "Stopped"},
    {"state.detached", "正在重连", "Reconnecting"},
    {"state.logon-error", "登录失败", "Sign-in failed"},
    {"state.error", "出错", "Error"},

    // ------------------------------------------------------------ details panel
    {"panel.details", "桌面详情", "Desktop details"},
    {"panel.detailsHint", "关闭窗口后桌面继续运行。", "The desktop stays active when you close the window."},

    // ------------------------------------------------------------ tray
    {"tray.tip", "AstraDesk", "AstraDesk"},
    {"tray.show", "显示主窗口", "Show window"},
    {"tray.start", "启动桌面", "Start desktop"},
    {"tray.stop", "停止桌面", "Stop desktop"},
    {"tray.zh", "中文", "中文"},
    {"tray.en", "English", "English"},
    {"tray.quit", "退出 AstraDesk", "Quit AstraDesk"},
    {"tray.title", "已转入后台", "Running in the background"},
    {"tray.text", "点击通知或托盘图标恢复窗口。", "Click here or the tray icon to reopen."},

    // ------------------------------------------------------------ toasts
    {"toast.configCopied", "已复制 MCP 配置", "MCP config copied"},
    {"toast.configInvalid", "无法生成配置，请检查路径和通道名", "Check the path and channel name"},
    {"toast.copyFailed", "剪贴板不可用", "Clipboard unavailable"},
    {"toast.copied", "已复制", "Copied"},
    {"toast.controlOn", "已接管键鼠", "You have control"},
    {"toast.controlOff", "已切回仅查看", "View only"},
    {"toast.seatStarting", "正在启动桌面…", "Starting desktop…"},
    {"toast.seatStopping", "正在停止桌面…", "Stopping desktop…"},
    {"toast.seatStopped", "桌面已停止", "Desktop stopped"},
    {"toast.seatReady", "桌面已就绪", "Desktop ready"},
    {"toast.failed", "操作失败：{0}", "Failed: {0}"},
    {"toast.leaseBusy", "席位正被 {0} 使用，请稍后再试", "The seat is in use by {0}. Try again later."},
    {"toast.leaseTaken", "另一个代理已接管席位", "Another agent took the seat lease"},

    // ------------------------------------------------------------ errors
    {"err.generic", "操作失败：{0}", "Failed: {0}"},
    {"err.notRunning", "AstraDesk 未在运行（找不到守护进程）。请先运行 AstraDesk。", "AstraDesk is not running (daemon not found). Start AstraDesk first."},
    {"err.seatNotReady", "席位尚未就绪", "The seat is not ready"},
    {"err.seatFailed", "席位启动失败：{0}", "The seat could not start: {0}"},
    {"err.leaseRequired", "席位被另一个代理租用（{0}），请先获取租约。", "The seat is leased to another agent ({0}). Acquire the lease first."},
    {"err.badArg", "参数无效：{0}", "Invalid argument: {0}"},
    {"err.badKey", "无法识别的按键：{0}", "Unknown key: {0}"},
    {"err.unknownOp", "未知操作：{0}", "Unknown operation: {0}"},
    {"err.screenshot", "截图失败：{0}", "Screenshot failed: {0}"},
    {"err.displayNotApplied", "无法应用显示设置：{0}", "Could not apply the display settings: {0}"},
    {"err.windowNotFound", "找不到窗口：{0}", "Window not found: {0}"},
    {"err.launchFailed", "启动失败：{0}", "Could not launch: {0}"},
    {"err.execNotFound", "找不到后台任务：{0}", "No such background job: {0}"},
    {"err.timeout", "操作超时：{0}", "Operation timed out: {0}"},
    {"err.daemonRunning", "AstraDesk 已经在运行（PID {0}）。", "AstraDesk is already running (PID {0})."},
    {"err.displayNotReady", "席位尚未就绪，无法修改显示设置。", "The seat is not ready; the display settings cannot be changed yet."},
    {"err.badDisplay", "无效的显示参数：{0}×{1} @ {2}%", "Invalid display settings: {0}x{1} @ {2}%"},
    {"err.leaseToken", "租约令牌无效或已过期。", "The lease token is invalid or has expired."},
    {"err.leaseNotFound", "没有可续期或释放的租约。", "There is no lease to renew or release."},
    {"lease.notHeld", "当前没有租约。", "No lease is currently held."},
    {"lease.mismatch", "租约不属于你（代理名称或令牌不匹配）。", "The lease is not yours (agent name or token mismatch)."},
    {"err.busy", "席位正忙：{0}", "The seat is busy: {0}"},
    {"err.startFailed", "席位启动失败：{0}", "The seat failed to start: {0}"},
    {"err.notElevated", "此操作需要管理员权限。请以管理员身份运行，或运行 `AstraDesk setup`。", "This operation requires administrator rights. Run as administrator or run `AstraDesk setup`."},
    {"err.io", "无法访问管道或文件：{0}", "Could not reach the pipe or file: {0}"},
    {"err.reclaimFailed", "Windows 未接受会话 {0} 的注销请求。", "Windows did not accept sign-out for session {0}."},
    {"err.stopUnverified", "无法验证桌面归属，未注销。", "Could not verify desktop ownership. Sign-out skipped."},
    {"err.stopPending", "桌面仍在运行，请检查是否有应用阻止注销。", "The desktop is still running. Check for apps blocking sign-out."},
    {"err.stopFailed", "停止失败，请重试。", "Could not stop the desktop. Try again."},
    {"err.startCancelled", "桌面启动已取消。", "Desktop startup was cancelled."},
    {"err.exiting", "AstraDesk 正在退出。", "AstraDesk is exiting."},
    {"err.workerUnavailable", "无法启动后台任务，请重试。", "Could not start a background task. Try again."},
    {"err.seatHostLaunch", "无法在子会话中启动席位宿主。", "Could not start the seat host in the child session."},
    {"err.seatHostLaunchDetail", "无法在子会话中启动席位宿主：{0}", "Could not start the seat host in the child session: {0}"},
    {"err.seatHostPipe", "席位宿主已启动，但没有响应。", "The seat host started but did not answer."},
    {"err.childSessionMissing", "Windows 没有创建子会话。", "Windows did not create the child session."},
    {"err.activeSeat", "当前席位仍在运行。如需全新席位，请先停止当前席位。", "Stop the active seat before requesting a fresh one."},
    {"err.displaySave", "无法保存显示设置。", "Could not save display settings."},
    {"err.busyStarting", "席位正在启动或停止，请稍后再试。", "The seat is starting or stopping. Try again shortly."},
    {"err.badRequest", "请求格式不正确：{0}", "Malformed request: {0}"},
    {"err.reconnectTimeout", "重新连接查看器超时。", "Timed out reconnecting the viewer."},
    {"err.signInFailed", "查看器未能重新登录席位。", "The viewer could not sign in to the seat again."},
    {"err.displayMismatch", "席位仍为 {0}×{1} @ {2}%", "the seat is still {0}x{1} @ {2}%"},
    {"toast.setupDone", "环境安装完成，正在重新检查…", "Setup complete. Rechecking…"},
    {"toast.setupFailed", "环境安装未完成：{0}", "Setup did not complete: {0}"},
    {"toast.rechecking", "正在检查…", "Checking…"},

    // ------------------------------------------------------------ doctor
    {"doctor.title", "环境检查", "Environment check"},
    {"doctor.ok", "环境就绪，可以启动席位。", "Everything is ready. You can start the seat."},
    {"doctor.issues", "{0} 项需要处理", "Issues · {0}"},
    {"doctor.warnings", "{0} 项提醒", "Warnings · {0}"},
    {"doctor.fixHint", "运行 `AstraDesk setup`（或点击“一键安装”）来修复标记为失败的项目。", "Run `AstraDesk setup` (or click “Run setup”) to fix failed checks."},
    {"doctor.elevated.name", "管理员权限", "Administrator rights"},
    {"doctor.elevated.ok", "已提权：安装与系统设置可直接完成。", "Elevated: setup and system changes can be applied directly."},
    {"doctor.elevated.warn", "未提权：安装步骤会弹出 UAC 确认。", "Not elevated: setup will ask for UAC confirmation."},
    {"doctor.os.name", "Windows 版本", "Windows version"},
    {"doctor.os.ok", "{0}（内部版本 {1}）", "{0} (build {1})"},
    {"doctor.os.fail", "需要 Windows 10 1903 或更高版本；当前为 {0}。", "Windows 10 1903 or later is required; found {0}."},
    {"doctor.edition.name", "Windows 版本类型", "Windows edition"},
    {"doctor.edition.ok", "{0}：支持远程桌面主机。", "{0}: can host Remote Desktop."},
    {"doctor.edition.fail", "{0} 是家庭版，不能作为远程桌面主机。需要专业版、企业版、教育版或 Windows Server。", "{0} is a Home edition and cannot host Remote Desktop. Pro, Enterprise, Education or Windows Server is required."},
    {"doctor.rdp.name", "远程桌面已启用", "Remote Desktop enabled"},
    {"doctor.rdp.ok", "fDenyTSConnections = 0（允许远程桌面）。", "fDenyTSConnections = 0 (Remote Desktop allowed)."},
    {"doctor.rdp.fail", "fDenyTSConnections 未设为 0，远程桌面被禁用。", "fDenyTSConnections is not 0; Remote Desktop is disabled."},
    {"doctor.rdp.fix", "运行 `AstraDesk setup` 启用远程桌面。", "Run `AstraDesk setup` to enable Remote Desktop."},
    {"doctor.listener.name", "远程桌面监听", "RDP listener"},
    {"doctor.listener.ok", "正在监听 127.0.0.1:{0}。", "Listening on 127.0.0.1:{0}."},
    {"doctor.listener.fail", "本机端口 {0} 上没有远程桌面监听（TermService 未运行或未监听回环地址）。", "No Remote Desktop listener on local port {0} (TermService is not running or not listening on loopback)."},
    {"doctor.listener.fix", "检查策略，必要时用 `AstraDesk setup` 启动已停止的远程桌面服务。", "Check policy. Run `AstraDesk setup` to start Remote Desktop Services if stopped."},
    {"doctor.child.name", "子会话支持", "Child sessions"},
    {"doctor.child.ok", "WTSEnableChildSessions 已启用。", "WTSEnableChildSessions is enabled."},
    {"doctor.child.fail", "WTSEnableChildSessions 未启用，无法创建第二个交互式会话。", "WTSEnableChildSessions is off; a second interactive session cannot be created."},
    {"doctor.child.fix", "运行 `AstraDesk setup` 启用子会话。", "Run `AstraDesk setup` to enable child sessions."},
    {"doctor.fps.name", "席位帧率（DWMFRAMEINTERVAL）", "Seat frame rate (DWMFRAMEINTERVAL)"},
    {"doctor.fps.ok", "DWMFRAMEINTERVAL = {0}（约 {1} Hz）。", "DWMFRAMEINTERVAL = {0} (about {1} Hz)."},
    {"doctor.fps.warn", "未设置或非 15：默认帧率较低，可运行 `AstraDesk setup --fps` 提高席位流畅度。", "Not set (or not 15): the default frame rate is lower. Run `AstraDesk setup --fps` for a smoother seat."},
    {"doctor.gpu.name", "GPU 优先显示（bEnumerateHWBeforeSW）", "Prefer GPU display (bEnumerateHWBeforeSW)"},
    {"doctor.gpu.ok", "bEnumerateHWBeforeSW = 1。", "bEnumerateHWBeforeSW = 1."},
    {"doctor.gpu.warn", "未设置：显卡加速的显示可能排在软件显示之后。可运行 `AstraDesk setup --gpu`。", "Not set: GPU-accelerated displays may come after software displays. Run `AstraDesk setup --gpu`."},
    {"doctor.existing.unknown", "无法确认 Windows 子会话状态。已暂停启动和安装，请稍后重试。", "Could not verify the Windows child session. Start and setup are blocked. Please retry."},
    {"doctor.existing.name", "已有子会话", "Existing child session"},
    {"doctor.existing.ok", "没有正在运行的子会话。", "No child session is running."},
    {"doctor.existing.warn", "检测到当前通道的子会话 {0}，可重新连接。", "Child session {0} belongs to this channel and can be reconnected."},
    {"doctor.existing.otherWarn", "已有子会话 {0} 正在运行（由其他程序创建；AstraDesk 不会自动回收）。", "Child session {0} is running (created by something else; AstraDesk will not reclaim it)."},
    {"doctor.rendering.name", "后台渲染", "Background rendering"},
    {"doctor.rendering.ok", "RemoteDesktop_SuppressWhenMinimized = 2（最小化时保持渲染）。", "RemoteDesktop_SuppressWhenMinimized = 2 (keeps rendering while minimized)."},
    {"doctor.rendering.warn", "RemoteDesktop_SuppressWhenMinimized 未设置：最小化查看器时远程桌面可能暂停渲染。", "RemoteDesktop_SuppressWhenMinimized is not set: a minimized viewer may suspend rendering."},
    {"doctor.rendering.fix", "运行 `AstraDesk setup` 设置（`AstraDesk rendering restore` 可恢复原值）。", "Run `AstraDesk setup` to apply it (`AstraDesk rendering restore` undoes it)."},
    {"doctor.rendering.foreign", "当前用户的 RemoteDesktop_SuppressWhenMinimized 已被设为非 AstraDesk 写入的值（{0}），AstraDesk 不会覆盖它。", "RemoteDesktop_SuppressWhenMinimized was set to a value AstraDesk did not write ({0}); AstraDesk leaves it alone."},
    {"doctor.warningsBrief", "{0} 项提醒", "{0} warning(s)"},
    {"doctor.line.ok", "[通过] {0}：{1}", "[ ok ] {0}: {1}"},
    {"doctor.line.warn", "[提醒] {0}：{1}", "[warn] {0}: {1}"},
    {"doctor.line.fail", "[失败] {0}：{1}", "[FAIL] {0}: {1}"},
    {"doctor.line.fix", "       → {0}", "       -> {0}"},

    // ------------------------------------------------------------ setup output
    {"setup.title", "AstraDesk 环境安装", "AstraDesk setup"},
    {"setup.elevated", "正在以管理员权限运行安装。", "Running setup with administrator rights."},
    {"setup.needElevation", "需要管理员权限，正在请求提权…", "Administrator rights are required; asking for elevation…"},
    {"setup.cancelled", "用户取消了提权请求。", "Elevation was cancelled."},
    {"setup.rdp", "启用远程桌面（fDenyTSConnections = 0）", "Enable Remote Desktop (fDenyTSConnections = 0)"},
    {"setup.child", "启用子会话（WTSEnableChildSessions = TRUE）", "Enable child sessions (WTSEnableChildSessions = TRUE)"},
    {"setup.fps", "设置 DWMFRAMEINTERVAL = 15", "Set DWMFRAMEINTERVAL = 15"},
    {"setup.gpu", "设置 bEnumerateHWBeforeSW = 1", "Set bEnumerateHWBeforeSW = 1"},
    {"setup.occupied", "子会话 {0} 正在使用中。未执行此项，请在会话空闲时重试。", "Child session {0} is in use. Retry when it is free."},
    {"setup.service", "检查并按需启动远程桌面服务（TermService）", "Check or start Remote Desktop Services (TermService)"},
    {"setup.listener", "等待远程桌面监听端口 {0}", "Waiting for the RDP listener on port {0}"},
    {"setup.rendering", "设置后台渲染（RemoteDesktop_SuppressWhenMinimized = 2）", "Configure background rendering (RemoteDesktop_SuppressWhenMinimized = 2)"},
    {"setup.done", "安装完成。", "Setup complete."},
    {"setup.failed", "安装未完成，详见上方错误。", "Setup did not complete. Review the errors above."},
    {"setup.undo", "恢复原设置…", "Restoring original settings…"},
    {"setup.undoDone", "已完成可恢复项检查。远程桌面和后台渲染保持不变。", "Undo complete. Remote Desktop and background rendering are unchanged."},
    {"setup.stepOk", "  ✓ {0}", "  [ok] {0}"},
    {"setup.stepSkip", "  - {0}（跳过）", "  - {0} (skipped)"},
    {"setup.stepFail", "  ✗ {0}", "  [failed] {0}"},
    {"setup.rendering.backup", "已备份原值 {0} → {1}", "Saved previous value {0} -> {1}"},
    {"setup.rendering.restored", "已恢复 RemoteDesktop_SuppressWhenMinimized", "Restored RemoteDesktop_SuppressWhenMinimized"},
    {"setup.rendering.restoredAbsent", "已删除 RemoteDesktop_SuppressWhenMinimized（原先不存在）", "Removed RemoteDesktop_SuppressWhenMinimized (it did not exist before)"},
    {"setup.rendering.changed", "当前值已被其他程序修改，未覆盖。", "The current value was changed by something else; left untouched."},

    // ------------------------------------------------------------ launch
    {"launch.agentTitle", "{0} — AstraDesk 席位", "{0} — AstraDesk seat"},
    {"launch.agentMissing", "找不到 {0}，请安装并加入 PATH。", "{0} was not found. Install it and add it to PATH."},
    {"launch.cuaMissing", "找不到 cua-driver。请安装 Cua Driver。", "cua-driver was not found. Install Cua Driver."},
    {"launch.ok", "已启动 {0}（PID {1}）", "Launched {0} (PID {1})"},
    {"launch.already", "{0} 已在席位中运行（PID {1}）", "{0} is already running in the seat (PID {1})"},

    // ------------------------------------------------------------ remote desktop viewer
    {"rdp.connectingText", "正在连接…", "Connecting…"},
    {"rdp.disconnectedText", "AstraDesk 席位未连接。", "The AstraDesk seat is not connected."},
    {"rdp.err.noAtl", "系统缺少 ATL 运行时（atl.dll），无法承载远程桌面控件。", "The ATL runtime (atl.dll) is missing; the Remote Desktop control cannot be hosted."},
    {"rdp.err.create", "无法创建远程桌面控件。", "The Remote Desktop control could not be created."},
    {"rdp.err.notCreated", "远程桌面控件尚未创建。", "The Remote Desktop control has not been created yet."},
    {"rdp.err.busy", "暂时无法确认查看器已空闲。现有连接会保留，请稍后重试。", "The viewer is not known to be idle. The connection has been preserved. Try again shortly."},
    {"rdp.err.notConnected", "查看器未连接到席位。", "The viewer is not connected to the seat."},
    {"rdp.err.advanced", "远程桌面控件没有返回高级设置接口（AdvancedSettings9）。", "The Remote Desktop control did not return its advanced settings (AdvancedSettings9)."},
    {"rdp.err.secured", "远程桌面控件没有返回安全设置接口（SecuredSettings2）。", "The Remote Desktop control did not return its secured settings (SecuredSettings2)."},
    {"rdp.err.extSettings", "远程桌面控件不支持扩展设置接口，无法启用子会话模式。", "The Remote Desktop control does not expose the extended settings interface needed for child-session mode."},
    {"rdp.err.childMode", "远程桌面控件没有接受子会话模式（ConnectToChildSession）。", "The Remote Desktop control did not accept child-session mode (ConnectToChildSession)."},
    {"rdp.err.guard", "AstraDesk 无法保护你的桌面指针，因此没有连接查看器。", "AstraDesk could not protect your desktop pointer, so the viewer was not connected."},
    {"rdp.err.connect", "连接失败：{0}", "Connection failed: {0}"},
    {"rdp.err.updateDisplay", "无法更新席位显示设置：{0}", "Could not update the seat display settings: {0}"},
    {"rdp.withExtended", "{0}（扩展原因 {1}）", "{0} (extended reason {1})"},
    {"rdp.reason.0", "没有给出断开原因。", "No disconnect reason was given."},
    {"rdp.reason.1", "AstraDesk 关闭了查看器连接。", "AstraDesk closed the viewer connection."},
    {"rdp.reason.2", "席位关闭了连接。", "The seat closed the connection."},
    {"rdp.reason.3", "席位已被注销。", "The seat was signed out."},
    {"rdp.reason.260", "无法解析 localhost。", "Could not resolve localhost."},
    {"rdp.reason.264", "连接超时。远程桌面服务可能正在启动。", "The connection timed out. Remote Desktop Services may still be starting."},
    {"rdp.reason.516", "无法连接到 localhost 上的远程桌面主机。请运行 `AstraDesk doctor` 检查远程桌面监听。", "Could not reach the Remote Desktop host on localhost. Run `AstraDesk doctor` and check the listener result."},
    {"rdp.reason.1030", "远程桌面客户端收到了无效的安全数据。", "The Remote Desktop client received invalid security data."},
    {"rdp.reason.1032", "远程桌面客户端遇到内部错误。", "The Remote Desktop client hit an internal error."},
    {"rdp.reason.1800", "Windows 无法启动子会话连接。请运行 `AstraDesk doctor` 并查看远程桌面事件日志。", "Windows could not start the child-session connection. Run `AstraDesk doctor` and inspect the Remote Desktop event logs."},
    {"rdp.reason.2055", "Windows 无法登录席位。", "Windows could not sign the seat in."},
    {"rdp.reason.2056", "远程桌面许可协商失败。", "Remote Desktop license negotiation failed."},
    {"rdp.reason.3591", "Windows 账户已过期。", "The Windows account has expired."},
    {"rdp.reason.other", "远程桌面报告了断开原因 {0}。", "Remote Desktop reported disconnect reason {0}."},
    {"rdp.ext.15", "席位的显示驱动未及时启动，Windows 结束了查看器连接。", "The seat's display driver did not start in time; Windows ended the viewer connection."},
    {"rdp.ext.16", "席位的桌面窗口管理器（DWM）崩溃，Windows 结束了查看器连接。", "The seat's Desktop Window Manager crashed; Windows ended the viewer connection."},
    {"rdp.ext.17", "席位的显示驱动失败，Windows 结束了查看器连接。", "The seat's display driver failed; Windows ended the viewer connection."},
    {"rdp.ext.18", "席位的显示驱动无法用于远程显示，Windows 结束了查看器连接。", "The seat's display driver could not be used for remoting; Windows ended the viewer connection."},
    {"rdp.ext.23", "席位的 Winlogon 崩溃，Windows 结束了查看器连接。", "The seat's Winlogon crashed; Windows ended the viewer connection."},
    {"rdp.ext.24", "席位的 CSRSS 崩溃，Windows 结束了查看器连接。", "The seat's CSRSS crashed; Windows ended the viewer connection."},

    // ------------------------------------------------------------ misc
    {"input.blocked", "输入被阻止：{0}", "Input blocked: {0}"},
    {"display.summary", "{0}×{1} @ {2}%", "{0}x{1} @ {2}%"},
    {"misc.cancel", "取消", "Cancel"},
    {"misc.confirm", "确定", "OK"},
    {"misc.seat", "席位", "Seat"},
    {"misc.seconds", "{0} 秒", "{0}s"},
};

const std::unordered_map<std::string_view, const Entry*>& Table() {
    static const std::unordered_map<std::string_view, const Entry*> map = [] {
        std::unordered_map<std::string_view, const Entry*> m;
        m.reserve(std::size(kTable) * 2);
        for (const Entry& e : kTable) m.emplace(e.key, &e);
        return m;
    }();
    return map;
}

std::atomic<int> g_lang{static_cast<int>(Lang::En)};

}  // namespace

Lang Current() { return static_cast<Lang>(g_lang.load(std::memory_order_relaxed)); }

void Set(Lang lang) { g_lang.store(static_cast<int>(lang), std::memory_order_relaxed); }

Lang System() {
    LANGID id = GetUserDefaultUILanguage();
    // Primary language 0x04 is Chinese (zh-CN, zh-TW, zh-HK...).
    return (id & 0x3FF) == 0x04 ? Lang::Zh : Lang::En;
}

std::optional<Lang> Parse(std::string_view code) {
    std::string c = Lower(Trim(code));
    if (c.empty() || c == "auto" || c == "system") return std::nullopt;
    if (c == "zh" || c == "cn" || c == "zh-cn" || c == "zh_cn" || c == "zh-hans" || c == "chinese" ||
        c == "中文" || c.rfind("zh-", 0) == 0)
        return Lang::Zh;
    return Lang::En;
}

const char* Code(Lang lang) { return lang == Lang::Zh ? "zh" : "en"; }

const char* Tr(const char* key) {
    if (!key) return "";
    const auto& map = Table();
    auto it = map.find(key);
    if (it == map.end()) return key;
    return Current() == Lang::Zh ? it->second->zh : it->second->en;
}

std::wstring WTr(const char* key) { return Utf8ToWide(Tr(key)); }

std::vector<std::string> Keys() {
    std::vector<std::string> keys;
    keys.reserve(std::size(kTable));
    for (const Entry& e : kTable) keys.emplace_back(e.key);
    return keys;
}

const char* Text(const char* key, Lang lang) {
    if (!key) return "";
    const auto& map = Table();
    auto it = map.find(key);
    if (it == map.end()) return nullptr;
    return lang == Lang::Zh ? it->second->zh : it->second->en;
}

}  // namespace astra::i18n
