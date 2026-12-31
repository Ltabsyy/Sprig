# 本地视频

[使用指南](guide.md) · [构建与打包](build.md) · [文档库](README.md)

把视频和照片放在同一个相册即可。网格用播放标记和时长区分视频。点击视频自动播放，单击画面或按空格暂停，双击或按 F11 切换全屏。左右键切换相册项目，Shift 加左右键跳转五秒。拖动进度条后松开定位。按 M 静音，音量和静音状态会随设置保存。按 I 查看尺寸、时长、帧率和编码。

## 0.10.0 的支持范围

| 类别 | 支持范围 |
| --- | --- |
| 相册识别的扩展名 | MP4、M4V、MOV、3GP、3G2、MKV、WebM、AVI、TS、MTS、M2TS、FLV、F4V |
| 视频轨 | H.264、HEVC、VP8、VP9、MJPEG、MPEG-4 Part 2、MPEG-2、FLV1 |
| 音轨 | AAC、MP2、MP3、Opus、Vorbis、FLAC、AC-3、E-AC-3、PCM S16LE/S16BE/S24LE |
| 渲染 | CPU 解码，OpenGL 显示，支持常见手机视频的直角旋转和非方形像素 |

文件扩展名只决定是否收录。能否播放取决于文件内的轨道，例如 MP4 中的 AV1 目前无法解码。不支持的音轨或音频设备不可用时，尽量保留画面。暂不提供字幕选择、多音轨切换、网络流、硬件解码、原生 HDR 或视频编辑。播放会从头开始，切换文件或返回相册会停止播放。

解码限制为每帧最多 4096 × 2304 个像素。普通 SDR 视频随画面占用的物理像素选择 1920、2560 或 4096 的长边上限，不会放大解码帧。小窗口播放 4K 仍需解码原始分辨率，内存和 CPU 占用受片源影响。10 位 SDR 在原尺寸下按 P010 上传。标记为 PQ 或 HLG 的视频先缩至长边至多 960 像素，按感知映射转为 BT.709 SDR。首次转换较慢。验证使用合成 PQ 片源，尚未实测 HLG 或校准 HDR 色彩。

## 封面和播放

- 扫描只登记路径、大小和时间。单独一个后台任务按需取首帧，转正并居中裁方。缩略图和时长由同一缓存键管理，原文件变化后重新生成。
- 播放和封面取帧都使用 [video.cpp](../src/video.cpp)。播放会读取时间戳，定位时从关键帧向前解码并丢弃目标之前的视频和音频。MPEG-TS 额外预留两秒供解码器寻找序列头。
- [playback.cpp](../src/playback.cpp) 为当前视频保留最多三个候选帧。音频重采样为 48 kHz 双声道，交给 EUI-NEO 自带的 miniaudio。按音频设备的回调进度选择画面，无音轨时使用单调时钟。播放期间只提交已到时间的最新一帧。
- 跳转或切换会取消旧任务，切换后的解码、音频和进度各自独立。截图和后台窗口测试只选择空音频设备。自动测试无法验证真实扬声器的输出、设备延迟或口型同步。

## FFmpeg 源码与重新链接

Windows 包静态链接 FFmpeg 9.1 的 avformat、avcodec、avutil、swscale、swresample。FFmpeg 由其开发者持有版权，遵循 [GNU LGPL 2.1 或更高版本](../LICENSES/LGPL-2.1.txt)。Sprig 自身使用 [MIT 许可](../LICENSE)。允许为修改、调试或替换库而重新构建及重新链接。

与 Windows 包一同分发的 `Sprig-0.10.0-source.zip` 提供 Sprig 全部源码、EUI-NEO 构建输入、配置脚本及未经修改的 [FFmpeg 9.1 源码归档](https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz)。归档 SHA-256 为 `1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433`。对外发布时请在[同一下载页](https://github.com/Ltabsyy/Sprig/releases)提供匹配的源码包、发行说明和许可。

1. 安装[构建工具](build.md)。Windows x64 使用 MSVC、Git Bash、GNU Make 和 NASM。验证版本为 GNU Make 4.4.1 与 NASM 2.16.03。将 `make.exe` 和 `nasm.exe` 所在目录加入 PATH。使用 MSYS 版本的 Make 时应与 Git Bash 运行时匹配。不要让同名的 WSL 命令替代 Git Bash。
2. 解压源码包，在根目录运行 `.\tools\build.cmd`。首次构建会校验并解压 `third_party/ffmpeg-9.1.tar.xz`。Git 工作副本缺少归档时，CMake 从 FFmpeg 官网取得该文件。[构建脚本](../tools/ffmpeg.sh) 使用 `--enable-small`，只启用本地文件协议和指定的解封装器、解析器与解码器。网络、编码器、命令行程序、GPL、version3 和 nonfree 组件均关闭。
3. 若要替换 FFmpeg，在单独目录解压并修改其源码。保持目录名 `ffmpeg-9.1`，在其上一级的 x64 开发者命令行中用 Git Bash 执行 `bash /路径/到/Sprig/tools/ffmpeg.sh MSVC`。生成的 `stage` 应包含 `include` 及 `lib` 两个目录。也可自行提供 ABI 和头文件匹配的静态库。
4. 在 Sprig 根目录运行 `.\tools\build.cmd -DSPRIG_FFMPEG_ROOT=C:/路径/stage`，即可用指定库重新链接。MSVC 发布版用静态运行库 /MT。清空该选项可恢复默认构建。自定义库改变了源码或许可时，同步更新打包脚本、声明与实际分发的源码。

其他平台同样可指定 `-DSPRIG_FFMPEG_ROOT=/path/to/stage`。系统编译器、SDK 及构建工具需要另外安装。Linux 和 macOS 暂未完成原生验收。
