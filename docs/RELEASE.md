# Windows 发布与更新

EXE 内嵌同一份 x64 MSI。两种安装方式共用升级标识。交互安装可修改位置和桌面快捷方式，开始菜单保留入口。静默更新沿用上次选择。每用户默认路径为 `%LOCALAPPDATA%\Programs\AstraDesk\app`。EXE 交互安装成功后启动程序，`--quiet` 静默安装后不启动。卸载保留 `%LOCALAPPDATA%\AstraDesk` 中的设置和日志。

## Windows 图标

Windows 使用深色模式时显示白底图标，浅色模式时显示深底图标。任务栏、托盘和安装版的桌面、开始菜单快捷方式跟随 Windows 系统配色，独立于 AstraDesk 的窗口外观。完全退出后切换系统配色，快捷方式会在下次启动时同步。自行指定的图标会保留。

## 更新行为

- 在 Windows Installer 登记的安装路径、默认通道和默认状态目录下，GUI 启动约 10 秒后自动检查，此后每 6 小时检查一次。失败后约 15 分钟重试。开发构建和自定义通道不会自动安装。
- 从 GitHub 主分支读取 `updates/windows-x64.json`。客户端用内置公钥验证 ECDSA P-256 签名，只接受更高的三段式正式版本。下载地址由固定仓库和版本生成，最高 64 MiB。下载后和执行前核对长度与 SHA-256。
- 等待桌面停止、锁屏解除、租约与请求完成、设置窗口关闭及同路径其他进程退出。安装程序等待旧进程自然退出。成功后按原窗口状态重新启动。若回滚，旧版六小时内不会自动重复安装同一版本。
- 可在「设置」中关闭自动更新或手动检查。首次安装包没有 Windows Authenticode 签名。请从[官方 Release](https://github.com/Moresyl/AstraDesk/releases) 获取，核对 GitHub 显示的 SHA-256。

## 构建安装包

使用[构建工具链](VERIFICATION.md)和 WiX Toolset 5。源码编译及本地打包无需发布密钥。

```powershell
.\tools\package.ps1 -OutputDirectory "$PWD\build\releases\v0.5.2"
```

## 维护者发布

1. 同步更新 `CMakeLists.txt`、`src/core/common.h`、`resources/AstraDesk.rc`、`resources/app.manifest`、README 下载链接及 `docs/releases/v版本.md`。运行测试并以代码提交创建版本标签。
2. 从标签打包。用发布账户签署清单，运行本地核验。签名密钥为当前用户 Windows CNG 的 `Moresyl.AstraDesk.Release.v1`，公钥在 `src/update/release.pub`。签名输入依次为 `AstraDesk/windows-x64`、版本、十进制字节数、小写 SHA-256，每行含一个 LF，编码为 UTF-8，签名为 64 字节的 P1363 格式。
3. 发布命令核验目标仓库、提交身份、清单与安装包，上传两个文件到草稿，检查 GitHub 摘要。Release 公开后才推送签名清单，最后通过程序使用的 WinHTTP 客户端重新下载核验。

```powershell
$v = '0.5.2'
git tag "v$v"
.\tools\package.ps1 -OutputDirectory "$PWD\build\releases\v$v"
.\tools\sign-update.ps1 -Version $v -Directory "$PWD\build\releases\v$v"
$env:ASTRADESK_BUILD_TARGET = 'CheckRelease'
try { .\tools\build.cmd Release } finally { Remove-Item Env:ASTRADESK_BUILD_TARGET }
git add -- updates/windows-x64.json
git commit -m "chore: 更新 Windows 发布清单至 v$v"
.\tools\publish.ps1
.\tools\publish.ps1 -Publish
```

签名私钥不得放入仓库或安装包。更换公钥前，先用现有密钥发布包含新公钥的过渡版本。丢失原密钥的旧版只能手动安装新版。独立发行的分支需要自己的更新地址、密钥、安装路径和 MSI 标识。
