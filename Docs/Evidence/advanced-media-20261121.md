# 高档位媒体探针

2026-11-21 在 Windows 11 x64 build 26300、本机 RTX 5070 Ti、NVIDIA 621.14（Windows 驱动 32.0.16.2114）和 GStreamer MSVC 1.28.9 上运行。链路使用 GPU 合成图、D3D11 转换、NVENC 和 D3D11/DXVA 解码。解码帧计数来自 `fpsdisplaysink`，终点是 `fakesink`。

| 合成模式 | 编码和像素格式 | 编码器峰值设置 | 3 秒短测结果 |
| --- | --- | ---: | --- |
| 1920×1080 / 240 | HEVC、NV12 | 240 Mbps | 240.90 帧/秒，到达 EOS |
| 1600×2560 / 120 | HEVC、NV12 | 240 Mbps | 120.49 帧/秒，到达 EOS |
| 3840×2160 / 120 | HEVC Main10、P010 | 240 Mbps | 120.98 帧/秒，到达 EOS |
| 7680×4320 / 30 | AV1、P010 | 240 Mbps | 31.02 帧/秒，到达 EOS |
| 上述三个 HEVC 组合 | NV12 或 P010 | 1,000 Mbps | 编码器初始化返回 `NV_ENC_ERR_INVALID_PARAM` |
| 7680×4320 / 30 | AV1、P010 | 1,000 Mbps | 31.19 帧/秒，到达 EOS |

跑通的组合在最后一次统计时均为 0 帧丢弃。解码输出保持 D3D11Memory。10 位探针使用合成 SDR 图，色度元数据是 BT.709。HDR10 验收另测 WGC 浮点采集、亮度、色域、PQ 和实际显示器输出。竖屏探针验证尺寸和编解码，Windows 虚拟屏还需 IddCx 组件。网络吞吐和显示器送显均待双机测量。帧率显示值会因最后一次采样在 EOS 之前而略高于标称值。

结果支持将 1,000 Mbps 保留在用户可选的网络上限。运行时按编解码配置和链路缩小实际编码器上限，在当前后端做初始化和持续性复核。HEVC 峰值试验只改变上限，240 Mbps 的同组试验通过。超出实际可用组合时，界面应显示自动选择的上限。[GStreamer HEVC 编码器属性](https://gstreamer.freedesktop.org/documentation/nvcodec/nvd3d11h265enc.html) · [NVIDIA NVENC 编码编程指南](https://docs.nvidia.com/video-technologies/video-codec-sdk/13.0/nvenc-video-encoder-api-prog-guide/)

## 复现

~~~powershell
.\scripts\Test-AdvancedMedia.ps1 -EncoderCapMbps 1000 -OutputDirectory .\out\advanced-media-probes\cap-1000
.\scripts\Test-AdvancedMedia.ps1 -EncoderCapMbps 240 -OutputDirectory .\out\advanced-media-probes\cap-240
~~~

需要设置构建说明中的 `LR_GST_ROOT`。首次 1,000 Mbps 探针在 `out/advanced-media-probes`，240 Mbps 复测在其 `cap-240` 子目录。每个目录保留原始 stderr、stdout 和 `summary.json`。

## 8K 帧率扫描

在相同 GPU 上使用 AV1、P010 与 240 Mbps 编码器峰值。每档生成 3 秒标称时长的画面。编解码测试在编码和解码间使用四缓冲有界队列。纯编码和编解码分别运行，帧率来自各自最后一次计数窗口。

| 请求帧率 | 纯编码实测 | 编解码实测 | 本机结论 |
| ---: | ---: | ---: | --- |
| 30 | 30.54 | 32.05 | 达到短测目标 |
| 60 | 61.21 | 63.55 | 达到短测目标 |
| 120 | 120.63 | 119.67 | 达到短测目标 |
| 240 | 122.49 | 102.94 | 链路有输出，未达到 240 帧 |

RTX 5070 Ti 提供两个第九代 NVENC。NVIDIA 的 8K240 编码示例使用四个 NVENC 的 Blackwell 路径。当前本机 240 档纯编码已低于目标，后续仍需匹配解码、采集和呈现。[RTX 5070 Ti 编解码规格](https://www.nvidia.com/en-us/geforce/graphics-cards/50-series/rtx-5070-family/) · [NVIDIA Video Codec SDK](https://developer.nvidia.com/video-codec-sdk)

7680×4320 在 240 fps 下需要每秒显示约 79.6 亿个亮度采样，超过 AV1 最高已定义等级 6.3 的 42.8 亿上限。当前单路 AV1 使用 120 fps 作为 8K 上限。8K240 后续需要重新验证码流格式和接收端能力。[AV1 规范的等级表](https://aomediacodec.github.io/av1-spec/#levels)

原始数据在 `out/advanced-media-probes/8k-combined` 和 `out/advanced-media-probes/8k-encode-only`。`Test-AdvancedMedia.ps1 -EightK -EncoderCapMbps 240` 运行编解码，再加 `-EncodeOnly` 验证纯编码。

## 0.2.0 双进程 WebRTC 和 D3D11 窗口

在解压包的运行库环境中验证。被控进程用 GPU 生成 7680×4320 移动球，主控进程使用实际 Win32 会话窗口，按比例输出到本机 2880×1800、144 Hz 显示器。表中帧率是暖机后约 3 秒内送入 D3D11 视频窗口的缓冲计数，起点和终点均对齐到新统计快照。首帧时间计到首个窗口 sink 缓冲。物理屏幕刷新和输入到画面的耗时需用外部测量。

| 8K 目标 fps | 约 3 秒的窗口输入 fps | 最新一次编码 fps | 首帧 ms | TLS 测试断开后视频和输入恢复 ms |
| ---: | ---: | ---: | ---: | ---: |
| 30 | 30.13 | 29.32 | 1708 | 2794 |
| 60 | 60.09 | 59.87 | 1475 | 2788 |
| 120 | 101.30 | 99.79 | 1478 | 2908 |

三档均收到 P010 D3D11Memory 并通过键鼠 DataChannel 的保序、释放、重连和撤销检查。120 档的目标为 180 Mbps，移动球样本的 RTP 实测速率约 0.66 Mbps。高码率链路吞吐需使用相应的画面和网络另测。原始日志为 `out/av1-present-package-test.log`。

在同一个解压目录交替运行两次 8K120。使用 `fakesink` 的两次测得 100.00 和 110.69 fps，使用 D3D11 窗口的两次测得 102.23 和 108.57 fps。每次的末次编码和 sink 帧率采样相差至多一帧的计数误差。结果显示关闭窗口后短测帧率仍低于 120。`nvidia-smi` 在双进程测试时观察到同卡另有 2880×1800 的 HEVC 编码会话，两个会话共用 NVENC。独占 GPU 和双卡分离的吞吐待测。

原始对比数据为 `out/av1-120-window-comparison.log`，GPU 采样为 `out/av1-120-gpu.csv` 和 `out/av1-gpu-background-encoder-sessions.log`。用解压包的运行时分别运行 `lr_remote_tests.exe --8k-av1 120` 和 `lr_remote_tests.exe --8k-av1 120 --present` 可重复比较。
