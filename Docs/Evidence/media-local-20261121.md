# 本机媒体预验证

在 Windows 11 x64 build 26300 上先用 MinGW UCRT64 GStreamer 验证软件链，之后切换到 GStreamer 官方 MSVC x86_64 1.28.9。发布验收以 [验收记录](../acceptance.md) 中的 MSVC 数据为准。

MinGW 的 `lr_peer` 通过了同进程 1280×720 H.264 测试画面、SDP、host ICE 和主控到被控方向的 DataChannel 输入。两端均使用 OpenH264。原始结果在 `out/mingw-tests.log`。

官方 MSVC 包的插件探测在 `out/msvc-media-probes`。RTX 5070 Ti 上的 1920×1080/60 合成图和 1920×872/60 WGC 短探针均到达 EOS。探针记录到编码前和解码后均协商了 `video/x-raw(memory:D3D11Memory)`。分辨率随当次主显示器比例变化。
