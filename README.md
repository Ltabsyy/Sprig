# 枝头 Sprig

**把文件夹拖进来，就能按相册翻照片、看视频。** 原文件留在原处，收藏和相册名称保存在本机。无需账号，也无需上传照片。

[下载 Windows 版](https://github.com/Ltabsyy/Sprig/releases) · [使用指南](docs/guide.md) · [数据与备份](docs/data.md) · [文档库](docs/README.md)

![枝头默认界面。旅行手记的四个子相册在上方，下方是直接存放在该目录里的八张照片](docs/screenshots/albums.webp)

## 从一个文件夹开始

将 Windows 版解压到可写目录，双击 `Sprig.exe`。拖入一个或多个照片文件夹，或点左栏“相册”旁的加号。只想临时打开照片或视频时，按 `Ctrl+O` 即可。

- **按文件夹看**　“仅本层”先列出子相册封面，再显示当前目录里的照片。切到“包含下层”，就能把旅途中的照片放在一起看。
- **按时间找**　搜索文件名、相册名、路径或日期。开启智能日期分组和时间轴后，照片密集的日期会获得更多空间。
- **接着上次看**　每个相册分别记住浏览位置。打开一张照片，连翻十几张再返回，网格仍停在出发的地方。
- **看本地视频**　缩略图上可以看到时长。按空格暂停、拖动进度条定位、按 `M` 静音。支持常见的 MP4、MOV、WebM、MKV 等[视频格式](docs/video.md)。
- **放心编辑照片**　裁剪、旋转、涂鸦和马赛克都可以撤销。保存时另存 PNG 副本，保留原图。

## 目录再深，也能看清相册名

在顶部路径中，点上级相册名可以直接返回，点名称旁的箭头可以选择子相册。鼠标划过时不会弹出列表。

打开“设置 → 侧栏文件树”后，鼠标停在子相册上会临时加宽列表，方便看清长名称。左上方的“相册”和加号、右侧的照片都留在原位。

![开启侧栏文件树后，悬停显示完整的自驾环岛相册名，右侧保留当前目录和照片](docs/screenshots/tree.webp)

右键点子相册可以重命名、单独添加到顶层，或从当前相册排除。独立添加的两份相册共享照片与收藏，名称和显示范围分别保存。排除的目录可以逐个恢复，也能全部恢复。

## 专心看图

双击复位，滚轮以鼠标位置为中心缩放，按 `1` 查看实际像素。底部画廊可以单独滚动，选好下一张再切换。按 `F11` 全屏，按 `Esc` 回到窗口。

![深色看图界面，灯塔照片在上方，当前图片在底部画廊居中](docs/screenshots/viewer.webp)

以上为 Windows 实机截图。侧栏文件树使用 **0.9.7**，默认界面和深色看图界面使用 **0.9.5**。演示照片取自合作仓库提供的 AI 生成样片。

## 平台与开发

Windows x64 版为单文件程序，建议使用 Windows 10/11 和支持 OpenGL 3.3 的显卡驱动。程序使用 C++17、[EUI-NEO](https://github.com/sudoevolve/EUI-NEO)、SQLite 和精简构建的 FFmpeg 9.1。Linux 与 macOS 有源码构建路径，本版尚未完成这两个平台的原生验收。

[构建与打包](docs/build.md) · [架构](docs/architecture.md) · [测试与性能](docs/testing.md) · [格式限制](docs/data.md#图像格式)

## 贡献与许可

- [Ltabsyy / Sprig](https://github.com/Ltabsyy/Sprig)　主仓库与核心开发
- [Janwrice / Sprig](https://github.com/Janwrice/Sprig)　Janwrice（Jws），合作开发
- ChatGPT　开发助手

本项目采用 [MIT 许可](LICENSE)。发行包附带第三方声明、[FreeType 许可](LICENSES/FTL.txt) 和 [LGPL 2.1](LICENSES/LGPL-2.1.txt)。FFmpeg 部分适用 LGPL 2.1 或更高版本。[源码与重新链接说明](docs/video.md#ffmpeg-源码与重新链接)。

Portions of this software are copyright © 2024 The FreeType Project (www.freetype.org). All rights reserved.
