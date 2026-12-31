# 构建与打包

[文档库](README.md) · [测试与性能](testing.md) · [架构](architecture.md)

## 获取依赖

项目使用 C++17、CMake 3.21+ 和 [EUI-NEO v0.6.9](https://github.com/sudoevolve/EUI-NEO/tree/153c4d4d7ed6d98bbaf905de41cbd3a0a118bb37)。从 Git 克隆后，在项目根目录初始化子模块。

```sh
git submodule update --init -- third_party/EUI-NEO
```

离线源码包已包含构建所需的依赖，可以跳过这一步。若子模块尚未初始化，CMake 会尝试获取固定提交，也可通过 `-DEUI_SOURCE=本地源码目录` 指定本地 EUI-NEO。打包脚本要求在 `third_party/EUI-NEO` 有完整的构建输入。

## Windows x64

安装 Visual Studio 的“使用 C++ 的桌面开发”工作负载、Windows 10/11 SDK、CMake、Ninja、Git for Windows、GNU Make 和 NASM。首次构建用 Git Bash 从源码编译 FFmpeg，确保 `make`、`nasm` 在 PATH 中。预编译静态库和离线构建详见[本地视频](video.md#ffmpeg-源码与重新链接)。在项目根目录运行以下命令。

```powershell
.\tools\build.cmd
.\tools\package.ps1
```

构建脚本使用 MSVC x64、静态运行库和 MinSizeRel，在 `build-sprig-ninja` 中编译并运行无窗口测试，安装到 `dist/Sprig-0.10.0/`。用 `.\tools\build.cmd -DSPRIG_WINDOW_TEST=ON` 附加[后台图形测试](testing.md#运行测试)，需要图形桌面和 OpenGL 驱动。

| 包 | 内容 |
| --- | --- |
| `Sprig-0.10.0-Windows-x64.zip` | 单文件程序、离线说明和许可。按清单打包，不包含个人图库 |
| `Sprig-0.10.0-source.zip` | 业务源文件、构建脚本、测试、文档与截图、固定版本 EUI-NEO 所需源码、FFmpeg 9.1 原始归档和许可 |

修改 `assets/sprig.svg` 后，可构建可选目标 `sprig_icon`，再运行 `.\build-sprig-ninja\sprig_icon.exe assets/sprig.ico` 生成 Windows 多尺寸图标。CMake 从实际构建的依赖生成 `THIRD-PARTY.txt`，Windows EXE 中也嵌入 MIT 许可和第三方声明。

## Linux 与 macOS

编译 FFmpeg 需要 Bash、GNU Make，x86 还需 NASM。macOS 需 Xcode 命令行开发工具。Linux 需 C++17 编译器、OpenGL、X11 或 Wayland 开发包、libcurl、SQLite、中文字体，以及 zenity 或 kdialog。非 Windows 平台依赖系统 SQLite 3.24+。以下是源码构建路径，0.10.0 尚未在 Linux 和 macOS 原生桌面完成验收。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=MinSizeRel
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
cmake --install build --prefix dist
```

## 命令行

```powershell
.\dist\Sprig-0.10.0\Sprig.exe --folder .\tests\fixtures
.\dist\Sprig-0.10.0\Sprig.exe --properties .\tests\fixtures\exif.jpg
.\dist\Sprig-0.10.0\Sprig.exe --folder .\tests\fixtures --snapshot .\album-check.png
```

可以直接传入多个图片、视频文件或目录。`--folder` 可以重复，和拖入目录一样，直接添加为多级相册。`--properties` 显示属性，`--edit` 进入编辑，`--continuous` 本次使用连续排列。`--snapshot` 使用隐藏窗口渲染，保存 PNG 后退出，不激活窗口，也不覆盖已有文件。

发行程序固定使用程序旁的 `SprigData`，截图模式也会使用同一套设置和索引。需要隔离时请把 EXE 复制到新的可写目录。只有专用窗口测试程序接受 `--profile`。

## 发布前检查

核对 `CMakeLists.txt` 的项目版本、Windows 版本资源、设置中的版本号、安装目录和包名。运行[测试清单](testing.md)，检查源码压缩包能够离线配置，便携包中的说明不依赖仓库截图。发布包不应带有测试程序、测试图库、调试探针、Git 元数据或框架示例素材。
