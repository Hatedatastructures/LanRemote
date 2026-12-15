part of 'desktop_page.dart';

extension _DesktopHudControls on _MobileDesktopPageState {
  Widget _BuildFloatingHud(BuildContext Context) {
    final Screen = MediaQuery.sizeOf(Context);
    final Safe = MediaQuery.paddingOf(Context);
    final Height = math.max(
      48.0,
      Screen.height -
          Safe.vertical -
          MediaQuery.viewInsetsOf(Context).bottom -
          16,
    );
    final Span = math.max(0.0, Height - 48);
    final Reserve = !_DockRight && _ShowPerfHud && _DetailedHud
        ? math.min(Span, MediaQuery.textScalerOf(Context).scale(12) * 10.24 + 6)
        : 0.0;
    final Top = Safe.top + 8 + Reserve + (Span - Reserve) * _BallYRatio;
    final Edge = (_DockRight ? Safe.right : Safe.left) + 6;
    return Positioned(
      top: Top,
      left: _DockRight ? null : Edge,
      right: _DockRight ? Edge : null,
      child: AnimatedOpacity(
        opacity: _HudDimmed ? 0.76 : 1.0,
        duration: MediaQuery.disableAnimationsOf(Context)
            ? Duration.zero
            : const Duration(milliseconds: 160),
        child: GestureDetector(
          onPanStart: (_) => _HudIdleTimer?.cancel(),
          onPanUpdate: (Details) {
            _SetState(() {
              _HudDimmed = false;
              if (Span > 0)
                _BallYRatio = (_BallYRatio + Details.delta.dy / Span).clamp(
                  0.0,
                  1.0,
                );
            });
          },
          onPanEnd: (Details) {
            final Box = Context.findRenderObject() as RenderBox?;
            if (Box == null || !Box.hasSize) return;
            final Local = Box.globalToLocal(Details.globalPosition);
            _SetState(() => _DockRight = Local.dx >= Box.size.width * .5);
            _TouchHud();
          },
          onPanCancel: () => _TouchHud(),
          child: Material(
            color: _Colors.Floating,
            shape: CircleBorder(side: BorderSide(color: _Colors.Line)),
            clipBehavior: Clip.antiAlias,
            child: IconButton(
              tooltip: '打开控制面板',
              constraints: const BoxConstraints.tightFor(width: 48, height: 48),
              onPressed: _ShowControlPanel,
              icon: Icon(Icons.tune_rounded, color: _Colors.Ink, size: 22),
            ),
          ),
        ),
      ),
    );
  }

  /// 底部快捷组合键 + 中文/英文文字输入条（按需弹出）。
  Widget _BuildInlineImeBar(BuildContext Context) => Positioned(
    left: 0,
    right: 0,
    bottom: 0,
    child: SafeArea(
      top: false,
      child: ConstrainedBox(
        constraints: BoxConstraints(
          maxHeight: math.max(
            48.0,
            MediaQuery.sizeOf(Context).height -
                MediaQuery.viewInsetsOf(Context).bottom -
                MediaQuery.paddingOf(Context).vertical,
          ),
        ),
        child: SingleChildScrollView(
          reverse: true,
          child: Container(
            padding: const EdgeInsets.fromLTRB(12, 8, 12, 10),
            decoration: BoxDecoration(
              color: _Colors.Panel,
              border: Border(top: BorderSide(color: _Colors.Line)),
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
                                color: _Colors.Surface,
                                borderRadius: BorderRadius.circular(7),
                                border: Border.all(color: _Colors.Line),
                              ),
                              child: Text(
                                KeyItem.$1,
                                style: TextStyle(
                                  color: _Colors.Ink,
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
                        style: TextStyle(color: _Colors.Ink, fontSize: 13.5),
                        decoration: InputDecoration(
                          isDense: true,
                          filled: true,
                          fillColor: _Colors.Surface,
                          hintText: '输入文字发送到电脑…',
                          hintStyle: TextStyle(color: _Colors.Muted),
                          contentPadding: const EdgeInsets.symmetric(
                            horizontal: 12,
                            vertical: 9,
                          ),
                          border: OutlineInputBorder(
                            borderRadius: BorderRadius.circular(10),
                            borderSide: BorderSide(color: _Colors.Line),
                          ),
                          enabledBorder: OutlineInputBorder(
                            borderRadius: BorderRadius.circular(10),
                            borderSide: BorderSide(color: _Colors.Line),
                          ),
                        ),
                        onSubmitted: (Value) async {
                          if (Value.isNotEmpty && _CanInput) {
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
                        if (Value.isNotEmpty && _CanInput) {
                          await _CommitText(Value);
                          _InlineController.clear();
                        }
                      },
                      child: const Text('发送'),
                    ),
                    IconButton(
                      tooltip: '收起键盘',
                      icon: Icon(
                        Icons.keyboard_hide_outlined,
                        color: _Colors.Ink,
                      ),
                      onPressed: _HideKeyboard,
                    ),
                  ],
                ),
              ],
            ),
          ),
        ),
      ),
    ),
  );
}
