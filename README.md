<div align="center">

<img src="docs/images/icon.png" width="76" alt="">

# AstraDesk

**给 AI 一个独立的 Windows 桌面，留给你自己的键盘和鼠标。**

简体中文 · [English](README.en.md)

[![Windows x64](https://img.shields.io/badge/Windows-x64-3560e8?style=flat-square)](https://github.com/Moresyl/AstraDesk/releases/latest)
[![MCP](https://img.shields.io/badge/MCP-stdio-222222?style=flat-square)](docs/MCP.md)
[![License](https://img.shields.io/badge/license-MIT-3560e8?style=flat-square)](LICENSE)

[**下载 EXE 一键安装版**](https://github.com/Moresyl/AstraDesk/releases/download/v0.5.1/AstraDesk-0.5.1-windows-x64-setup.exe)　·　[下载 MSI](https://github.com/Moresyl/AstraDesk/releases/download/v0.5.1/AstraDesk-0.5.1-windows-x64.msi)　·　[使用指南](docs/USAGE.md)

<img src="docs/images/home.png" width="900" alt="AstraDesk 首页和左侧导航">

</div>

[![Indexed on TensorBlock MCP Index](https://mcp-index.tensorblock.co/v1/servers/github-moresyl-astradesk-00cd6c14/badge.svg)](https://www.tensorblock.co/mcp/servers/github-moresyl-astradesk-00cd6c14)

## 开始使用

1. 安装后打开 **AstraDesk**，在「环境检查」确认系统支持 Windows 子会话，点击「启动桌面」。
2. 打开「MCP 接入」，选择 Codex、Claude Code 或其他客户端，复制配置。仅需查看时可切换到只读模式。
3. 点击灰色「仅查看」即可接管键鼠。再次点击蓝色「已接管」交还控制。关闭窗口后，独立桌面仍在托盘运行。

首次接入后，可以让 AI 检查连接。

> 只调用 `astradesk_status`，告诉我独立桌面是否可用。不要截图或操作应用。

<details>
<summary>Claude Code 快速接入 · 仅查询状态</summary>

打开 AstraDesk，在项目目录用 PowerShell 运行一次。若已在「MCP 接入」中完成配置，可跳过此步。

```powershell
claude mcp add --scope local --transport stdio astradesk -- "$env:LOCALAPPDATA\Programs\AstraDesk\app\AstraDesk.exe" mcp --read-only --only astradesk_status
```

如更改过安装目录，请替换程序路径。重新打开 Claude Code 后，这个本地 MCP Server 只提供 `astradesk_status`。

</details>

<div align="center">
<img src="docs/images/mcp-dark.png" width="41%" alt="MCP 客户端与权限选择">
<img src="docs/images/settings.png" width="41%" alt="桌面偏好和自动更新">
</div>

## 运行说明

- 仅支持 Windows x64，推荐 Windows 11 专业版或企业版。同一时间只能连接一个 Windows 子会话，多个客户端可共享这个桌面。
- 独立桌面与主桌面共用账户和文件权限。请只向可信客户端开放操作权限。**停止桌面会关闭其中的程序。**
- 安装版默认自动检查更新，验证签名和安装包后，在桌面停止且客户端空闲时安装并重启。可在「设置」中关闭或手动检查。

[接入 MCP](docs/MCP.md) · [函数调用](docs/BRIDGE.md) · [隐私说明](docs/PRIVACY.md) · [架构](docs/ARCHITECTURE.md) · [构建与测试](docs/VERIFICATION.md) · [发布与更新](docs/RELEASE.md)

## Star history

[![AstraDesk Star history](https://api.star-history.com/svg?repos=Moresyl/AstraDesk&type=Date)](https://www.star-history.com/#Moresyl/AstraDesk&Date)
