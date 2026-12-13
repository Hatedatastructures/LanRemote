# 第三方组件

包内 `dependencies.json` 记录组件版本和 DLL 依赖，`sha256.json` 记录随包文件的 SHA-256。对应许可证和通知位于 `licenses`。

- GStreamer 1.28.9 MSVC x86_64 的运行库和插件以共享库形式分发。随包许可证覆盖 GLib、libnice、libsrtp、OpenH264、Opus、ORC、PCRE2、libffi、proxy-libintl 和 zlib。[GStreamer 1.28.9](https://gstreamer.freedesktop.org/releases/1.28/#1.28.9) · [源码](https://gstreamer.freedesktop.org/src/) · [Cerbero 构建脚本](https://gitlab.freedesktop.org/gstreamer/cerbero/-/tree/1.28.9)
- AV1 RTP 和 GCC 带宽估计使用 GStreamer Rust RTP 插件，许可证和通知随包。AV1 编码插件使用系统安装的 NVIDIA 驱动。[GStreamer AV1 RTP](https://gstreamer.freedesktop.org/documentation/rsrtp/rtpav1pay.html) · [GStreamer GCC](https://gstreamer.freedesktop.org/documentation/rsrtp/rtpgccbwe.html) · [Rust 插件源码](https://gitlab.freedesktop.org/gstreamer/gst-plugins-rs)
- OpenSSL 使用 Apache 2.0。源码取自项目发布页，版本见 `dependencies.json`。[OpenSSL 发布页](https://www.openssl-library.org/source/)
- Boost.Asio 使用 Boost Software License 1.0。[Boost 1.91.0](https://www.boost.org/releases/1.91.0/)
- Flutter Windows 引擎及对应许可证随包提供。VC++ CRT 来自 Visual Studio 的 x64 redistributable 目录。 [Flutter Windows](https://docs.flutter.dev/platform-integration/windows/building) · [VC++ 运行时可再分发文件](https://learn.microsoft.com/en-us/cpp/windows/redistributing-visual-cpp-files)
- 临时虚拟屏使用用户安装的 SudoVDA 0.2 IddCx 驱动接口。该驱动独立部署。[SudoVDA 源码和许可证](https://github.com/SudoMaker/SudoVDA#license)
