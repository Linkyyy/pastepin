# Pastepin

Pastepin 是 Windows 11 x64 的本地截图和录屏工具。程序使用 C++20 和 Win32，下载后可直接运行。启动后从系统托盘或全局快捷键打开各工具。

| 版本 | 启动方式 |
| --- | --- |
| [免安装版 EXE](https://pastepin.vercel.app/downloads/Pastepin-0.2.1-win-x64.exe) | 下载后双击 `Pastepin-0.2.1-win-x64.exe` |
| [精简版 ZIP](https://pastepin.vercel.app/downloads/Pastepin-0.2.1-win-x64-lite.zip) | 解压后运行其中的 `Pastepin-0.2.1-win-x64.exe` |

ZIP 收录同一个可执行文件，通过压缩减少下载量。两种下载均适用于 Windows 11 x64。[第三方许可和声明](ThirdPartyNotices.txt)

## 使用

| 功能 | 默认快捷键 | 操作 |
| --- | --- | --- |
| 区域截图 | Ctrl+Shift+F1 | 拖动选区，松手后从工具栏选择标注、长截图或录屏 |
| 窗口截图 | Ctrl+Shift+F2 | 指向窗口后点击，直接在选区中编辑 |
| 显示器截图 | Ctrl+Shift+F3 | 截取鼠标所在的显示器后编辑 |
| 屏幕取色 | Ctrl+Shift+F4 | Tab 或滚轮切换 HEX、RGB、HSL，点击复制 |
| 滚动长截图 | Ctrl+Shift+F5 | 框选后手动滚动，每次保留一部分重叠内容 |
| 区域录制 | Ctrl+Shift+F6 | 选择声音来源、输出路径和区域 |
| 窗口录制 | Ctrl+Shift+F7 | 选择声音来源、输出路径和窗口 |
| 显示器录制 | Ctrl+Shift+F8 | 录制启动时鼠标所在的显示器 |

按 `Ctrl+Shift+F1` 后拖动选区。松手后，工具栏优先贴在选区下方，屏幕边缘空间不足时会自动换位置。先点工具，再在选区内绘制矩形、椭圆、箭头或自由线，也可加文字、打马赛克或更换标注颜色。拖动选区把手可裁剪。按 `Ctrl+C` 复制、`Ctrl+S` 保存、`Ctrl+Z` 撤销、Esc 退出。PNG 按选区的原始屏幕像素输出。

点工具栏的「长截图」或「录屏」，两者都会沿用当前选区。截图浮层打开时，按住 Ctrl 移动鼠标即可查看光标所指原始像素的颜色，松开后隐藏。若托盘中已有 Pastepin 在运行，切换版本前先退出当前实例。

长截图支持暂停、继续、撤销、预览和 PNG 导出。匹配不可靠时，回滚到上次拼接成功的位置，再恢复并小幅向下滚动。长图上限为 30,000 行或 96 MiB 的未压缩像素。

录屏使用 WASAPI 和 Media Foundation，最高 1080p、默认 30 fps，输出 H.264 MP4。系统声音和麦克风各有开关，同时开启时会混合到一条 AAC 音轨。录制前倒计时三秒。录制控制条可暂停、继续和停止，完成后可打开文件夹。Windows 11 N 录屏需要系统的 Media Feature Pack。

## 构建与验证

使用 MinGW-w64 x86-64 C++ 工具链交叉编译。应用启动时使用 Windows 自带组件。

```sh
make -j
make check
```

构建结果为 `artifacts/native-win-x64/Pastepin.exe`。发布版以版本号命名，本版为 `Pastepin-0.2.1-win-x64.exe`。ZIP 打包同一个 EXE 和许可声明。

`make check` 在 Linux 上检查跨屏选区坐标和长截图拼接，覆盖负坐标、固定页眉、重复帧、不可靠匹配、重试和撤销。Windows 11 实机验收包括混合 DPI 选区尺寸、浮动工具栏、文字输入、PNG/JPEG、剪贴板、取色，以及录屏回放与音画同步。

## 官网

`website/` 包含中文官网、原生界面演示及两个 Windows 下载文件。使用静态服务器在本地检查。

```sh
python3 -m http.server 3000 --directory website
```

Vercel 使用仓库根目录的 `vercel.json` 发布 `website/`。发布新版时更新 `website/downloads/` 下的两个文件及页面显示的大小。
