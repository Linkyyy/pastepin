# Pastepin

Pastepin 是 Windows 11 x64 的本地截图和录屏工具。程序使用 C++20 和 Win32，下载后可直接运行。启动后从系统托盘或全局快捷键打开各工具。

| 版本 | 启动方式 |
| --- | --- |
| [免安装版 EXE](https://pastepin.vercel.app/downloads/Pastepin-0.3.1-win-x64.exe) | 下载后双击 `Pastepin-0.3.1-win-x64.exe` |
| [精简版 ZIP](https://pastepin.vercel.app/downloads/Pastepin-0.3.1-win-x64-lite.zip) | 解压后运行其中的 `Pastepin-0.3.1-win-x64.exe` |

ZIP 收录同一个可执行文件，通过压缩减少下载量。两种下载均适用于 Windows 11 x64。[第三方许可和声明](ThirdPartyNotices.txt)

## 使用

| 功能 | 默认快捷键 | 操作 |
| --- | --- | --- |
| 区域截图 | Ctrl+Shift+F1 | 拖动选区，松手后从工具栏选择标注、长截图或录屏 |
| 窗口截图 | Ctrl+Shift+F2 | 指向窗口后点击，直接在选区中编辑 |
| 显示器截图 | Ctrl+Shift+F3 | 截取鼠标所在的显示器后编辑 |
| 屏幕取色 | Ctrl+Shift+F4 | Tab 或滚轮切换 HEX、RGB、HSL，点击复制 |
| 滚动长截图 | Ctrl+Shift+F5 | 框选后手动滚动，每次保留一部分重叠内容 |
| 区域录制 | Ctrl+Shift+F6 | 先框选区域，再用选项栏设置音源和输出路径 |
| 窗口录制 | Ctrl+Shift+F7 | 选择声音来源、输出路径和窗口 |
| 显示器录制 | Ctrl+Shift+F8 | 录制启动时鼠标所在的显示器 |

按 `Ctrl+Shift+F1` 拖动选区。图标工具栏优先贴在选区下方，边缘空间不足时会自动移位。鼠标停留在图标上可查看名称。点标注工具后，下方选项栏提供线宽、字号、颜色或马赛克模式。马赛克支持框选区域和沿鼠标轨迹涂抹。

点选择图标，再点已有标注，可拖动、缩放、改颜色或调整大小。双击文字可修改内容。点图钉可把带标注的截图固定成置顶贴图，贴图带渐变边框，拖动图片可移动，双击图片关闭。按 `Ctrl+C` 复制、`Ctrl+S` 保存、`Ctrl+Z` 撤销、Esc 退出。PNG 按选区的原始屏幕像素输出。

点长截图或录屏图标即可沿用当前选区，在同一画面中操作。选区外保留定格画面，采集时选区内显示实时内容。截图时，按住 Ctrl 可查看鼠标所指原始像素的色值。若托盘中已有 Pastepin 在运行，切换版本前先退出当前实例。

右击托盘图标可查看各工具的当前快捷键。在「快捷键设置」中点选按键栏，可输入单键（例如 F9）或组合键。按 Delete 可清除绑定。

滚动时，选区旁会实时显示已拼接长图的缩略图。点复制图标会复制完整长图并结束本次截图。长截图支持暂停、继续、撤销、全尺寸预览和 PNG 导出。匹配不可靠时，回滚到上次拼接成功的位置，再恢复并小幅向下滚动。长图上限为 30,000 行或 96 MiB 的未压缩像素。

录屏使用 WASAPI 和 Media Foundation，最高 1080p、默认 30 fps，输出 H.264 MP4。系统声音和麦克风各有开关，同时开启时会混合到一条 AAC 音轨。录制前倒计时三秒。选区下方可暂停、继续和停止。保存后可点击文件名复制完整路径，或从文件夹图标打开保存目录。Windows 11 N 录屏需要系统的 Media Feature Pack。

## 构建与验证

使用 MinGW-w64 x86-64 C++ 工具链交叉编译。应用启动时使用 Windows 自带组件。

```sh
make -j
make check
```

构建结果为 `artifacts/native-win-x64/Pastepin.exe`。发布版以版本号命名，本版为 `Pastepin-0.3.1-win-x64.exe`。ZIP 打包同一个 EXE 和许可声明。

`make check` 在 Linux 上检查跨屏选区、工具栏停靠、长图一览图和拼接，覆盖负坐标、固定页眉、重复帧、不可靠匹配、重试和撤销。Windows 11 实机验收包括混合 DPI 选区尺寸、浮动工具栏、文字输入、PNG/JPEG、剪贴板、取色，以及录屏回放与音画同步。

## 官网

`website/` 包含中文官网、原生界面演示及两个 Windows 下载文件。使用静态服务器在本地检查。

```sh
python3 -m http.server 3000 --directory website
```

Vercel 使用仓库根目录的 `vercel.json` 发布 `website/`。发布新版时更新 `website/downloads/` 下的两个文件及页面显示的大小。
