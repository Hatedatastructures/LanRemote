part of 'desktop_page.dart';

extension _DesktopPerfHud on _MobileDesktopPageState {
  /// 全屏无框连接过渡层（参考 UU 远程：桌面壁纸毛玻璃虚化 + 极简无边框状态 + 平滑淡出）。
  Widget _BuildConnectingBackdrop({required bool Connected}) {
    final Bytes = _BackdropBytes;
    return IgnorePointer(
      ignoring: Connected,
      child: AnimatedOpacity(
        opacity: Connected ? 0.0 : 1.0,
        duration: MediaQuery.disableAnimationsOf(context)
            ? Duration.zero
            : const Duration(milliseconds: 240),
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
              const ColoredBox(color: Color(0xFF101722)),
            const ColoredBox(color: Color(0x77000000)),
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
                      // Opacity 0 still ticks. Mute just the spinner, leaving
                      // the outer fade and incoming video frames independent.
                      TickerMode(
                        enabled: !Connected,
                        child: const SizedBox(
                          width: 24,
                          height: 24,
                          child: CircularProgressIndicator(
                            strokeWidth: 2.2,
                            color: Colors.white,
                          ),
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
}
