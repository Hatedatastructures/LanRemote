# Linux 主控快速开始

在 Ubuntu 24.04 x86_64 上用 `sudo apt install ./LanRemote-Viewer-0.6.47-linux-amd64.deb` 安装。以当前桌面用户打开应用菜单里的 LanRemote，或运行 `lanremote`。直接使用 Flutter bundle 时，把 `lib/`、`data/` 和 `LanRemote` 放在同一目录，运行 `./LanRemote`。当前为局域网主控预览，账号、协助和 Linux 被控端待接入。

## 连接 Windows

1. 确认两台设备使用不同的、同一局域网网段的 IPv4。多网卡或 WSLg 环境可用 `ip -4 addr` 和 `ip route get <Windows-IP>` 核对出接口和源地址。
2. 在 Windows 的「本机接收」开启接收并复制完整的 `LR1:` 添加码。两条配对路径都可用时，点「生成局域网添加码」。Linux 可从「附近的设备」选择要配对的电脑，也可在「设备 → 添加设备」粘贴该码。核对设备身份后，由 Windows 用户确认配对。
3. 在 Linux 设备行点「连接」，按 Windows 上的授权设置确认本次会话。独立 GTK 窗口显示远端桌面。点画面取得键盘焦点，窗口缩放和黑边由本机处理。切走焦点会释放按住的键鼠。关闭画面窗口或点工作区「断开」结束会话。
4. Windows 的局域网地址改变时，可从受信任设备的菜单输入新 IPv4。连接仍会核验证书。在设备菜单选择撤销可移除本机对该设备的信任。

首次使用可能出现系统钥匙环解锁提示。设备证书、私钥和信任列表存放在当前用户的 Secret Service 默认集合。窗口标题出现「临时身份和配对仅本次有效」时，此次身份和信任只在进程内有效。下次启动后请核对本机指纹，按需要重新配对。设置中的「连接诊断」提供会话阶段、状态代码和具体错误。默认画质支持 H.264 SDR，软件兼容模式可选 1280 × 720、30 帧。

## Ubuntu 24.04 运行依赖

`.deb` 声明了 GTK 3、OpenSSL 3、libsecret 和系统 GStreamer 的依赖。直接使用 bundle 时，可单独安装以下运行包，提供 GTK 视频表面、H.264 解码、WebRTC、ICE 和 DataChannel。已使用其他 Secret Service 提供程序的桌面可以沿用该服务。

```sh
sudo apt install libgtk-3-0t64 libsecret-1-0 libssl3t64 \
  gstreamer1.0-gtk3 gstreamer1.0-plugins-base gstreamer1.0-plugins-good \
  gstreamer1.0-plugins-bad gstreamer1.0-nice gstreamer1.0-libav \
  libavahi-client3 libavahi-glib1 avahi-daemon
```

附近设备由系统 Avahi 服务发现，服务未启动或组播不可达时可直接粘贴添加码。GNOME 的钥匙环服务由 `gnome-keyring` 提供，需在启动应用的用户桌面会话中可用。安装了 `gstreamer1.0-tools` 后可用 `gst-inspect-1.0 gtksink`、`gst-inspect-1.0 webrtcbin` 和 `gst-inspect-1.0 avdec_h264` 检查插件。 [GTK 视频接收元件](https://gstreamer.freedesktop.org/documentation/gtk/gtksink.html)

## 从源码构建和打包

在 Linux 使用 Flutter 3.50.1、Clang C++20、CMake 3.25 或更新版本、Ninja、pkg-config、Boost.Asio 头文件、OpenSSL 3 和以下开发包。可将 `LR_BOOST_INCLUDE` 设为包含 `boost/asio.hpp` 的目录。源码构建需要完整仓库。[Flutter Linux 工具链](https://docs.flutter.dev/platform-integration/linux/setup)

```sh
sudo apt install clang cmake ninja-build pkg-config libgtk-3-dev libsecret-1-dev \
  libssl-dev libboost-dev libgstreamer1.0-dev \
  libgstreamer-plugins-base1.0-dev libgstreamer-plugins-bad1.0-dev \
  libavahi-client-dev libavahi-glib-dev

bash Scripts/Build-LinuxWorkspace.sh --package
```

在仓库根目录运行上述脚本。省略 `--package` 时，输出目录为 `Apps/CrossPlatform/build/linux/x64/release/bundle/`。添加 `--package` 后，`dist/linux/` 中会生成 Ubuntu 安装包和对应的 SHA-256 校验文件。安装后的使用说明位于 `/usr/share/doc/lanremote-viewer/QUICKSTART.md`。
