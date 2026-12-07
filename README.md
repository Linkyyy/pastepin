# Pastepin

Pastepin 是 Windows 11 的本地截图和录屏工具。启动后从系统托盘或全局快捷键打开各工具。快捷键可以在托盘菜单中修改或清除。

| 版本 | 大小 | 启动方式 |
| --- | --- | --- |
| [免安装版](https://raw.githubusercontent.com/Linkyyy/pastepin/bd7de311dbad20bd89e145c42ee716b7ad83bd3a/Pastepin-win-x64.exe) | 约 72 MiB | 自带 .NET 10 桌面运行时，双击 `Pastepin-win-x64.exe` |
| [精简版](https://raw.githubusercontent.com/Linkyyy/pastepin/main/website/downloads/Pastepin-win-x64-lite.zip) | 约 296 KiB | 需要 [.NET 10 Desktop Runtime（x64）](https://dotnet.microsoft.com/zh-cn/download/dotnet/10.0)，解压全部文件后运行 `Pastepin.exe` |

两种版本均适用于 Windows 11 x64，功能相同。[免安装版第三方许可和声明](https://raw.githubusercontent.com/Linkyyy/pastepin/bd7de311dbad20bd89e145c42ee716b7ad83bd3a/Pastepin-win-x64-notices.txt)

| 功能 | 默认快捷键 | 操作 |
| --- | --- | --- |
| 区域截图 | Ctrl+Shift+F1 | 拖动选区，Esc 取消 |
| 窗口截图 | Ctrl+Shift+F2 | 指向窗口后点击 |
| 显示器截图 | Ctrl+Shift+F3 | 截取鼠标所在的显示器 |
| 屏幕取色 | Ctrl+Shift+F4 | Tab 或滚轮切换 HEX、RGB、HSL，点击复制 |
| 滚动长截图 | Ctrl+Shift+F5 | 框选后在目标应用中向下滚动，每次保留一部分重叠内容 |
| 区域录制 | Ctrl+Shift+F6 | 选择声音来源、输出路径和区域 |
| 窗口录制 | Ctrl+Shift+F7 | 选择声音来源、输出路径和窗口 |
| 显示器录制 | Ctrl+Shift+F8 | 录制启动时鼠标所在的显示器 |

截图编辑窗口支持裁剪、箭头、文字、马赛克和撤销。可以复制结果到剪贴板，或保存成 PNG、JPEG。

长截图的控制窗口提供暂停、继续、撤销、预览和 PNG 导出。匹配不可靠时，向上回滚到上次拼接成功的位置，继续后再小幅向下滚动。预览窗口关闭后可以继续采集。长图上限为 30,000 行或 96 MiB 的未压缩像素，先达到的上限生效。

录制使用 Windows 的桌面采集、WASAPI 和 Media Foundation，默认 30 fps，输出 H.264 MP4。分辨率上限为 1920×1080。系统声音和麦克风各有独立开关，同时开启时混入同一条 AAC 音轨。开始前有三秒倒计时，可在录制控制条暂停、继续和停止。编码结束后可以复制输出路径或打开所在目录。窗口采集依赖目标应用对 Windows 捕获 API 的支持。若应用拒绝窗口捕获，会改为采集该窗口范围内的可见桌面内容。

## 构建和启动

开发需要 .NET 10 SDK。可在 Linux 交叉编译，也可在 Windows 11 x64 构建和运行。

```text
dotnet build Pastepin.slnx -c Release
dotnet run --project src/Pastepin/Pastepin.csproj -c Release
```

第二条命令在 Windows 11 上运行。Windows 11 N 版的录制需要 Media Feature Pack。

以下命令发布单文件自包含版。生成的 `artifacts/standalone-win-x64/Pastepin.exe` 可直接运行，发布文件命名为 `Pastepin-win-x64.exe`。

```text
dotnet publish src/Pastepin/Pastepin.csproj -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true -p:EnableCompressionInSingleFile=true -p:DebugType=None -p:Version=0.1.0 -o artifacts/standalone-win-x64
```

精简版使用系统中的桌面运行时，可通过以下命令生成发布目录。ZIP 内包括启动程序、依赖文件及许可声明。

```text
dotnet publish src/Pastepin/Pastepin.csproj -c Release -r win-x64 --self-contained false -p:PublishSingleFile=false -p:DebugType=None -p:Version=0.1.0 -o artifacts/lite-win-x64
```

## 可重复验证

以下检查可在 Linux 或 Windows 上运行。

```text
dotnet run --project tests/Pastepin.Core.Checks -c Release
```

检查包含 100%、150%、200% 缩放下的坐标往返、负坐标和跨屏边界，已知像素取色，长图拼接与固定页眉保留，以及重复帧、误匹配和撤销。

以下项目需要在 Windows 11 实机验收。先在未安装 .NET Desktop Runtime 的测试机上双击发行版并观察托盘图标。

1. 在 100% 和 150% 缩放的两块屏幕上选取边缘和跨屏区域，确认 PNG 像素尺寸和边界。分别检查窗口截图、显示器截图、Esc、剪贴板和两种导出格式。
2. 在本地网页上显示纯色 `#123456`。取色点击后检查剪贴板，再验证 RGB 和 HSL 切换。
3. 在有固定页眉的长网页上滚过三屏。检查页眉仅保留一次、拼接处连续、撤销有效。再故意跨过重叠范围，确认会暂停，回滚后可继续。
4. 分别录制区域、窗口和显示器。在 1080p 显示器上开启系统声音与麦克风，播放带清晰声画标记的视频，同时说话。暂停数秒再继续，停止后检查 MP4 可播放、暂停时间被移除、两种声音存在且声画同步。
5. 在任务管理器记录 Windows 版本、CPU、GPU、内存和屏幕分辨率。启动应用后静置 30 秒，记录 Pastepin 的内存工作集。用 1920×1080 显示器录制 30 秒，记录该进程稳定阶段的 CPU 占用和内存工作集，同时记录是否启用两个声音来源。

本次构建环境为 Debian 13 x64、5 个虚拟 CPU、33 GiB 内存，使用 .NET SDK 10.0.404。Windows x64 免安装版为 75,648,453 字节，精简版为 303,560 字节。Windows 的实际采集行为、音画同步和进程资源占用待实机测量。

## 官网

`website/` 包含中文官网、精简版 ZIP 和免安装版下载链接。使用静态服务器在本地检查官网。

```text
python3 -m http.server 3000 --directory website
```

Vercel 使用仓库根目录下的 `vercel.json`，直接发布 `website/`。在 Vercel 导入本仓库时使用默认根目录。发布新版应用时，更新官网免安装版下载链接、`website/downloads/Pastepin-win-x64-lite.zip` 及标注的文件大小。
