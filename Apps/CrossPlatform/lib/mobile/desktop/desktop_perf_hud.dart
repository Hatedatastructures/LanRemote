part of 'desktop_page.dart';

extension _DesktopPerfHud on _MobileDesktopPageState {
  /// 全屏无框连接过渡层（参考 UU 远程：桌面壁纸毛玻璃虚化 + 极简无边框状态 + 平滑淡出）。
  Widget _BuildConnectingBackdrop({required bool Connected}) {
    final Bytes = _BackdropBytes;
    return IgnorePointer(
      ignoring: Connected,
      child: AnimatedOpacity(
        opacity: Connected ? 0.0 : 1.0,
        duration: const Duration(milliseconds: 240),
        curve: Curves.easeOut,
        child: Stack(
          fit: StackFit.expand,
          children: [
            if (Bytes != null)
              ImageFiltered(
                imageFilter: ImageFilter.blur(
                  sigmaX: 28,
                  sigmaY: 28,
                  tileMode: TileMode.clamp,
                ),
                child: Image.memory(
                  Bytes,
                  fit: BoxFit.cover,
                  gaplessPlayback: true,
                ),
              )
            else
              const DecoratedBox(
                decoration: BoxDecoration(
                  gradient: RadialGradient(
                    center: Alignment(0, -0.15),
                    radius: 1.15,
                    colors: [Color(0xFF162033), Color(0xFF06080D)],
                  ),
                ),
              ),
            const DecoratedBox(
              decoration: BoxDecoration(
                gradient: LinearGradient(
                  begin: Alignment.topCenter,
                  end: Alignment.bottomCenter,
                  colors: [Color(0x66000000), Color(0x9E000000)],
                ),
              ),
            ),
            // 左上角轻量化返回按钮
            Positioned(
              top: 0,
              left: 0,
              child: SafeArea(
                minimum: const EdgeInsets.only(left: 16, top: 12),
                child: Material(
                  color: const Color(0x55000000),
                  shape: const CircleBorder(
                    side: BorderSide(color: Color(0x28FFFFFF)),
                  ),
                  child: InkWell(
                    customBorder: const CircleBorder(),
                    onTap: _ExitPage,
                    child: const SizedBox(
                      width: 38,
                      height: 38,
                      child: Icon(
                        Icons.arrow_back_ios_new_rounded,
                        color: Colors.white,
                        size: 16,
                      ),
                    ),
                  ),
                ),
              ),
            ),
            // 居中极简无框状态指示（彻底移除居中黑色方块）
            Center(
              child: Padding(
                padding: const EdgeInsets.symmetric(horizontal: 32),
                child: Column(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    if (!_Failed)
                      const SizedBox(
                        width: 24,
                        height: 24,
                        child: CircularProgressIndicator(
                          strokeWidth: 2.2,
                          color: Colors.white,
                        ),
                      )
                    else
                      const Icon(
                        Icons.wifi_off_rounded,
                        color: Colors.white70,
                        size: 28,
                      ),
                    const SizedBox(height: 14),
                    Text(
                      widget.Peer.Name,
                      maxLines: 1,
                      overflow: TextOverflow.ellipsis,
                      style: const TextStyle(
                        color: Colors.white,
                        fontSize: 17,
                        fontWeight: FontWeight.w600,
                        letterSpacing: 0.2,
                      ),
                    ),
                    const SizedBox(height: 5),
                    Text(
                      _Status,
                      textAlign: TextAlign.center,
                      style: TextStyle(
                        color: _Failed
                            ? const Color(0xFFFCA5A5)
                            : Colors.white70,
                        fontSize: 12.5,
                        height: 1.4,
                      ),
                    ),
                    if (_Failed) ...[
                      const SizedBox(height: 18),
                      Row(
                        mainAxisSize: MainAxisSize.min,
                        children: [
                          OutlinedButton(
                            style: OutlinedButton.styleFrom(
                              backgroundColor: const Color(0x44000000),
                              foregroundColor: Colors.white,
                              side: const BorderSide(color: Color(0x44FFFFFF)),
                              shape: const StadiumBorder(),
                              minimumSize: const Size(92, 38),
                            ),
                            onPressed: _ExitPage,
                            child: const Text('返回'),
                          ),
                          if (_Loaded && _Active == null) ...[
                            const SizedBox(width: 12),
                            FilledButton(
                              style: FilledButton.styleFrom(
                                backgroundColor: _UuBlue,
                                foregroundColor: Colors.white,
                                shape: const StadiumBorder(),
                                minimumSize: const Size(104, 38),
                              ),
                              onPressed: () {
                                _Resume = null;
                                _Retries = 0;
                                unawaited(_Connect());
                              },
                              child: const Text('重新连接'),
                            ),
                          ],
                        ],
                      ),
                    ],
                  ],
                ),
              ),
            ),
          ],
        ),
      ),
    );
  }

  /// 顶部轻盈毛玻璃实时性能浮窗（帧率 / 连接延迟 RTT / 实时码率），纯 ValueListenable 局部刷新零卡顿。
  Widget _BuildPerfHud(BuildContext Context) {
    final Safe = MediaQuery.paddingOf(Context);
    return Positioned(
      top: (Safe.top > 0 ? Safe.top + 4 : 10.0),
      left: (Safe.left > 0 ? Safe.left + 8 : 12.0),
      child: ValueListenableBuilder<_DesktopTelemetry>(
        valueListenable: _Telemetry,
        builder: (_, Info, _) {
          final Rtt = Info.RttMs;
          final DotColor = Rtt <= 0
              ? _Green
              : Rtt < 15
              ? _Green
              : Rtt < 40
              ? const Color(0xFFF59E0B)
              : const Color(0xFFEF4444);
          final RttText = Rtt <= 0
              ? '-- ms'
              : '${Rtt < 10 ? Rtt.toStringAsFixed(1) : Rtt.round()} ms';
          final FpsText = Info.Fps > 0 ? '${Info.Fps} FPS' : '-- FPS';
          final RateText = Info.Mbps > 0
              ? '${Info.Mbps.toStringAsFixed(1)} Mbps'
              : (_BitrateKbps > 0
                    ? '${(_BitrateKbps / 1000).round()} Mbps'
                    : '自动码率');
          return IgnorePointer(
            ignoring: false,
            child: GestureDetector(
              onTap: () => unawaited(_ShowControlPanel()),
              child: Container(
                padding: const EdgeInsets.symmetric(
                  horizontal: 10,
                  vertical: 5,
                ),
                decoration: BoxDecoration(
                  color: const Color(0xA8111620),
                  borderRadius: BorderRadius.circular(999),
                  border: Border.all(color: _Hairline, width: 0.7),
                ),
                child: Row(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    Container(
                      width: 6.5,
                      height: 6.5,
                      decoration: BoxDecoration(
                        shape: BoxShape.circle,
                        color: DotColor,
                        boxShadow: [
                          BoxShadow(
                            color: DotColor.withValues(alpha: 0.65),
                            blurRadius: 5,
                          ),
                        ],
                      ),
                    ),
                    const SizedBox(width: 6),
                    Text(
                      '${Info.Width > 0 && Info.Height > 0 ? '${Info.Width}×${Info.Height}  ·  ' : ''}$FpsText  ·  $RttText  ·  $RateText${Info.Codec.isNotEmpty ? '  ·  ${Info.Codec}' : ''}',
                      style: const TextStyle(
                        color: Colors.white,
                        fontSize: 11,
                        fontWeight: FontWeight.w600,
                        letterSpacing: 0.1,
                        fontFeatures: [FontFeature.tabularFigures()],
                      ),
                    ),
                  ],
                ),
              ),
            ),
          );
        },
      ),
    );
  }
}
