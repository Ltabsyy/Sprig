# 枝头 Sprig 便携版

将压缩包解压到可写的文件夹，双击 `Sprig.exe`。建议使用 Windows 10/11 x64，显卡驱动需支持 OpenGL 3.3。

## 开始使用

- 拖入照片或视频文件夹，或点“相册”旁的加号。每个相册可以在“仅本层”和“包含下层”之间切换。需要侧栏目录时，打开“设置 → 侧栏文件树”。
- 在顶部路径中，点上级名称直接返回，点箭头或当前相册名选择子相册。按 `Esc` 收起列表。
- 右键相册可以改名、单独添加子相册或排除目录。要找回被排除的照片，右键对应的顶层相册，进入“已排除的文件夹”。
- `Ctrl+O` 打开图片或视频，`Ctrl+F` 搜索，`F5` 刷新。`←` 和 `→` 切图，`F` 收藏，`F11` 全屏，`Esc` 返回。
- 视频自动播放。按空格暂停或继续，拖动进度条定位，按 `Shift+←/→` 跳转五秒，按 `M` 静音。支持 H.264、HEVC、VP8、VP9 等编码。暂不支持 AV1、原生 HDR 或视频编辑。
- `I` 查看属性，`E` 进入照片编辑，`Ctrl+S` 另存 PNG 副本。原始照片保留在原位置。

## 备份和升级

退出程序后，备份程序旁的整个 `SprigData` 目录。升级时把新版程序放在原数据目录旁，另行保留原始照片和视频。回退版本时使用该版本对应的备份。分享软件请发送原始发行包，避免一并分享个人路径、缩略图和收藏。

[主仓库与使用指南](https://github.com/Ltabsyy/Sprig) · [合作仓库](https://github.com/Janwrice/Sprig)

Sprig 采用 MIT 许可。FFmpeg 9.1 采用 LGPL 2.1 或更高版本。匹配的源码包 `Sprig-0.10.0-source.zip` 中包含 FFmpeg 原始源码、构建脚本与重新链接指南 `docs/video.md`。分发时请一同提供源码包。许可与第三方声明随包提供，见 `LICENSE`、`LICENSES/` 和 `THIRD-PARTY.txt`。

Portions of this software are copyright © 2024 The FreeType Project (www.freetype.org). All rights reserved.
