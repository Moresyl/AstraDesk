# AstraDesk 隐私说明

[English](#english) · Windows x64

AstraDesk 无需注册账户。应用在本机运行，不向项目维护者发送使用统计、截图或日志。

### AI 客户端能看到什么

两个桌面共用 Windows 账户和文件权限。剪贴板共享默认关闭，在设置中打开后，下次连接生效。

MCP 通过本机标准输入输出把工具结果交给你连接的客户端。状态可能包含用户名和本机路径。**只读模式仍可读取窗口标题、控件文字和截图。** 客户端可能保存结果或转发给模型服务商，具体取决于客户端的设置和服务条款。

只想检查连接时，可将 MCP 启动参数限制为 `mcp --read-only --only astradesk_status`。这样该连接只能查询状态。要停止分享，请在客户端停用 AstraDesk 并断开连接。关闭查看窗口只会将其隐藏到托盘。[查看工具权限](MCP.md)

### 本机文件

默认状态目录为 `%LOCALAPPDATA%\AstraDesk`，可通过 `--state-dir` 更改。

| 文件或目录 | 内容 |
|---|---|
| `config.json` | 语言、显示、剪贴板和更新偏好 |
| `astradesk.log`、`astradesk.log.old` | 连接事件、会话号、进程号、路径及错误。调试日志还可能含用户名 |
| `shots` | 请求保存截图且未指定路径时的输出目录。指定了路径的图片保存在指定位置 |
| `updates` | 下载的更新文件 |

分享日志前请检查个人信息。需要清理时，请先保存工作并退出 AstraDesk，再删除不需要的日志和截图。客户端留存的副本需在相应客户端中处理。

### 更新检查

安装版默认向 GitHub 请求版本清单，有新版时从 GitHub Releases 下载安装包。请求包含应用版本，GitHub 及其下载服务可看到请求的来源 IP。更新请求不包含桌面内容或日志。可在设置中关闭自动更新，手动检查仍会发起请求。

## English

AstraDesk runs locally without an AstraDesk account. The app sends no usage analytics, screenshots or logs to the project maintainers.

### What your AI client can see

Both desktops share your Windows account and file permissions. Clipboard sharing is off by default. If you enable it in Settings, the change takes effect on the next connection.

The local MCP server returns tool results to your client over standard input and output. Status may include your Windows username and local paths. **Read-only mode still allows window titles, control text and screenshots.** Your client may retain results or forward them to a model provider under its own settings and terms.

For a connection check, use `mcp --read-only --only astradesk_status` as the launch arguments. This limits that connection to status queries. To stop sharing, disable AstraDesk in the client and disconnect it. Closing the viewer leaves AstraDesk running in the tray.

### Local files

The default state directory is `%LOCALAPPDATA%\AstraDesk`. You can change it with `--state-dir`.

| File or directory | Contents |
|---|---|
| `config.json` | Language, display, clipboard and update preferences |
| `astradesk.log`, `astradesk.log.old` | Connection events, session and process IDs, paths and errors. Debug logs can also include your username |
| `shots` | Screenshots saved to disk without a specified path. A custom path saves the image there instead |
| `updates` | Downloaded update files |

Review logs for personal information before sharing them. To remove local logs and screenshots, save your work, exit AstraDesk and delete the files you no longer need. Manage copies kept by your client separately.

### Update checks

By default, the installed app checks GitHub for version information and downloads new installers from GitHub Releases. The request includes the app version. GitHub and its download services can see the source IP address. Update requests contain no desktop content or logs. You can turn off automatic updates in Settings. Manual checks still contact GitHub.
