# 媒体后端验证记录模板

[无窗口回环](Build.md#回环输入计时) 可以分别记录软件 H.264、硬件 H.264、HEVC 和 AV1。对照时保存构建哈希、请求与实际编解码器、源与解码尺寸、快速输入状态、接收样本数及机器负载。首帧从会话请求计时，输入样本从主控提交计至被控回调。硬件解码成功和提交呈现成功需要独立验证。

每次验证都要保存 `gst-inspect-1.0` 输出、完整 caps、GStreamer bus 日志和 GPU 设备信息。

```powershell
gst-inspect-1.0 --version
foreach ($plugin in 'd3d11screencapturesrc','d3d11convert','mfh264enc','d3d11h264dec','d3d11videosink','webrtcbin') {
    gst-inspect-1.0 $plugin
}
```

先用测试画面和本地 D3D11 sink 验证插件，然后测试 WGC 屏幕源、Media Foundation H.264 编码和 D3D11 H.264 解码。最后再由两个本地进程通过 TLS 信令交换 SDP 和 host ICE 候选。

设置构建依赖路径后运行 `.\Scripts\Run-MediaSmoke.ps1`，可验证测试画面和 DataChannel。加 `-Desktop` 会另开 Win32 窗口，用两个隔离进程检验 45 Mbps 目标码率档的 WGC 硬件链。结果见 [验收记录](Acceptance.md)。

| 字段 | 发送端 | 接收端 |
| --- | --- | --- |
| GPU 与驱动 | 待填写 | 待填写 |
| Source/Decoder/Encoder | 待填写 | 待填写 |
| 实际 caps | 待填写 | 待填写 |
| 内存类型 | 待填写 | 待填写 |
| 硬件或软件回退 | 待填写 | 待填写 |
| 分辨率与帧率 | 待填写 | 待填写 |
| 丢帧和恢复 | 待填写 | 待填写 |
