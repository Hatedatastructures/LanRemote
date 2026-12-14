part of 'desktop_page.dart';

extension _DesktopHudControls on _MobileDesktopPageState {
  Widget _PillIconButton({
    required IconData IconValue,
    required String TooltipText,
    required VoidCallback? OnTap,
    bool Active = false,
  }) => Tooltip(
    message: TooltipText,
    child: InkWell(
      onTap: OnTap,
      borderRadius: BorderRadius.circular(18),
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 9, vertical: 7),
        child: Icon(
          IconValue,
          size: 18,
          color: OnTap == null
              ? const Color(0xFF475569)
              : Active
              ? const Color(0xFF60A5FA)
              : Colors.white,
        ),
      ),
    ),
  );

  /// 边缘可拖拽磁吸半透明控制球（空闲自动淡隐，零侵入桌面画面）。
  Widget _BuildFloatingHud(BuildContext Context) {
    final Screen = MediaQuery.sizeOf(Context);
    final Safe = MediaQuery.paddingOf(Context);
    final MinY = (Safe.top + 10).clamp(10.0, Screen.height - 60);
    final MaxY = (Screen.height - Safe.bottom - 52).clamp(MinY, Screen.height);
    final Top = (MinY + (MaxY - MinY) * _BallYRatio).clamp(MinY, MaxY);
    final EdgePad = _DockRight
        ? (Safe.right > 0 ? Safe.right + 6 : 12.0)
        : (Safe.left > 0 ? Safe.left + 6 : 12.0);

    return Positioned(
      top: Top,
      right: _DockRight ? EdgePad : null,
      left: _DockRight ? null : EdgePad,
      child: AnimatedOpacity(
        opacity: _HudDimmed && !_ToolbarExpanded ? 0.36 : 0.96,
        duration: const Duration(milliseconds: 220),
        child: GestureDetector(
          onPanUpdate: (Details) {
            final Span = (MaxY - MinY).clamp(1.0, 4000.0);
            _SetState(() {
              _HudDimmed = false;
              _BallYRatio = ((Top + Details.delta.dy - MinY) / Span).clamp(
                0.0,
                1.0,
              );
            });
          },
          onPanEnd: (Details) {
            final GlobalX = Details.globalPosition.dx;
            _SetState(() => _DockRight = GlobalX >= Screen.width * 0.5);
            _TouchHud();
          },
          child: !_ToolbarExpanded
              ? Material(
                  color: _GlassBg,
                  shape: const CircleBorder(
                    side: BorderSide(color: _Hairline),
                  ),
                  child: InkWell(
                    customBorder: const CircleBorder(),
                    onTap: () => _TouchHud(Expand: true),
                    child: SizedBox(
                      width: 38,
                      height: 38,
                      child: Stack(
                        alignment: Alignment.center,
                        children: [
                          const Icon(
                            Icons.tune_rounded,
                            color: Colors.white,
                            size: 18,
                          ),
                          Positioned(
                            right: 7,
                            top: 7,
                            child: Container(
                              width: 6,
                              height: 6,
                              decoration: const BoxDecoration(
                                shape: BoxShape.circle,
                                color: _Green,
                              ),
                            ),
                          ),
                        ],
                      ),
                    ),
                  ),
                )
              : Material(
                  color: _GlassBg,
                  shape: RoundedRectangleBorder(
                    borderRadius: BorderRadius.circular(999),
                    side: const BorderSide(color: _Hairline),
                  ),
                  child: Row(
                    mainAxisSize: MainAxisSize.min,
                    children: [
                      _PillIconButton(
                        IconValue: Icons.arrow_back_rounded,
                        TooltipText: '退出远控',
                        OnTap: _ExitPage,
                      ),
                      ValueListenableBuilder<_DesktopTelemetry>(
                        valueListenable: _Telemetry,
                        builder: (_, Info, _) => Padding(
                          padding: const EdgeInsets.only(right: 4),
                          child: Row(
                            mainAxisSize: MainAxisSize.min,
                            children: [
                              Container(
                                width: 6,
                                height: 6,
                                decoration: const BoxDecoration(
                                  shape: BoxShape.circle,
                                  color: _Green,
                                ),
                              ),
                              if (Info.Fps > 0) ...[
                                const SizedBox(width: 4),
                                Text(
                                  Info.RttMs > 0
                                      ? '${Info.Fps}fps · ${Info.RttMs < 10 ? Info.RttMs.toStringAsFixed(1) : Info.RttMs.round()}ms'
                                      : '${Info.Fps}fps',
                                  style: const TextStyle(
                                    color: Colors.white70,
                                    fontSize: 11,
                                    fontFeatures: [
                                      FontFeature.tabularFigures(),
                                    ],
                                  ),
                                ),
                              ],
                            ],
                          ),
                        ),
                      ),
                      _PillIconButton(
                        IconValue: _HostAudioEnabled
                            ? Icons.volume_up_rounded
                            : Icons.volume_off_rounded,
                        TooltipText: _HostAudioEnabled ? '静音电脑声音' : '开启电脑声音',
                        Active: _HostAudioEnabled,
                        OnTap: () {
                          HapticCue.Detent();
                          final Next = !_HostAudioEnabled;
                          _SetState(() => _HostAudioEnabled = Next);
                          if (_UsingNative) {
                            NativeDesktopBridge.SetAudioEnabled(Next);
                          }
                          unawaited(_SaveViewport());
                          _TouchHud();
                        },
                      ),
                      if (!widget.ViewOnly) ...[
                        _PillIconButton(
                          IconValue: _Trackpad
                              ? Icons.mouse_outlined
                              : Icons.touch_app_outlined,
                          TooltipText: _Trackpad ? '指针模式' : 'Windows 触控模式',
                          Active: !_Trackpad,
                          OnTap: !_Ready
                              ? null
                              : () {
                                  HapticCue.Detent();
                                  _ReleaseNativeInput();
                                  _SetState(() => _Trackpad = !_Trackpad);
                                  unawaited(_SaveViewport());
                                  if (!_UsingNative && _WebMounted) {
                                    unawaited(
                                      _Web.runJavaScript(
                                        'PointerMode($_Trackpad)',
                                      ),
                                    );
                                  }
                                  _TouchHud();
                                },
                        ),
                        _PillIconButton(
                          IconValue: Icons.keyboard_outlined,
                          TooltipText: '键盘与快捷键',
                          Active: _InlineIme,
                          OnTap: _Ready
                              ? () {
                                  _SetState(() => _InlineIme = !_InlineIme);
                                  _TouchHud();
                                }
                              : null,
                        ),
                      ],
                      _PillIconButton(
                        IconValue: Icons.tune_rounded,
                        TooltipText: '分辨率、虚拟屏与更多',
                        OnTap: _ShowControlPanel,
                      ),
                      _PillIconButton(
                        IconValue: Icons.close_rounded,
                        TooltipText: '收起',
                        OnTap: () => _SetState(() {
                          _ToolbarExpanded = false;
                          _HudDimmed = true;
                        }),
                      ),
                    ],
                  ),
                ),
        ),
      ),
    );
  }

  /// 底部快捷组合键 + 中文/英文文字输入条（按需弹出）。
  Widget _BuildInlineImeBar() => Positioned(
    left: 0,
    right: 0,
    bottom: 0,
    child: SafeArea(
      top: false,
      child: Container(
        padding: const EdgeInsets.fromLTRB(12, 8, 12, 10),
        decoration: const BoxDecoration(
          color: _DrawerBg,
          border: Border(top: BorderSide(color: _Hairline)),
        ),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            SingleChildScrollView(
              scrollDirection: Axis.horizontal,
              child: Row(
                children: [
                  for (final KeyItem in const [
                    ('Esc', [1]),
                    ('Tab', [15]),
                    ('Win', [91]),
                    ('Ctrl+C', [29, 46]),
                    ('Ctrl+V', [29, 47]),
                    ('Alt+Tab', [56, 15]),
                    ('退格', [14]),
                    ('回车', [28]),
                  ])
                    Padding(
                      padding: const EdgeInsets.only(right: 6),
                      child: InkWell(
                        onTap: () => unawaited(_SendCombo(KeyItem.$2)),
                        borderRadius: BorderRadius.circular(7),
                        child: Container(
                          padding: const EdgeInsets.symmetric(
                            horizontal: 11,
                            vertical: 6,
                          ),
                          decoration: BoxDecoration(
                            color: _GroupBg,
                            borderRadius: BorderRadius.circular(7),
                            border: Border.all(color: _Hairline),
                          ),
                          child: Text(
                            KeyItem.$1,
                            style: const TextStyle(
                              color: Colors.white,
                              fontSize: 12,
                              fontWeight: FontWeight.w500,
                            ),
                          ),
                        ),
                      ),
                    ),
                ],
              ),
            ),
            const SizedBox(height: 8),
            Row(
              children: [
                Expanded(
                  child: TextField(
                    controller: _InlineController,
                    autofocus: true,
                    style: const TextStyle(color: Colors.white, fontSize: 13.5),
                    decoration: InputDecoration(
                      isDense: true,
                      filled: true,
                      fillColor: _GroupBg,
                      hintText: '输入文字发送到电脑…',
                      hintStyle: const TextStyle(color: _Muted),
                      contentPadding: const EdgeInsets.symmetric(
                        horizontal: 12,
                        vertical: 9,
                      ),
                      border: OutlineInputBorder(
                        borderRadius: BorderRadius.circular(10),
                        borderSide: const BorderSide(color: _Hairline),
                      ),
                      enabledBorder: OutlineInputBorder(
                        borderRadius: BorderRadius.circular(10),
                        borderSide: const BorderSide(color: _Hairline),
                      ),
                    ),
                    onSubmitted: (Value) async {
                      if (Value.isNotEmpty && _Ready) {
                        await _CommitText(Value);
                        _InlineController.clear();
                      }
                    },
                  ),
                ),
                const SizedBox(width: 8),
                FilledButton(
                  style: FilledButton.styleFrom(
                    backgroundColor: _UuBlue,
                    foregroundColor: Colors.white,
                    minimumSize: const Size(54, 38),
                    padding: const EdgeInsets.symmetric(horizontal: 14),
                  ),
                  onPressed: () async {
                    final Value = _InlineController.text;
                    if (Value.isNotEmpty && _Ready) {
                      await _CommitText(Value);
                      _InlineController.clear();
                    }
                  },
                  child: const Text('发送'),
                ),
              ],
            ),
          ],
        ),
      ),
    ),
  );
}
