part of 'terminal_page.dart';

extension _TerminalToolbarUi on TerminalPageState {
  Widget _KeyCap(
    String Label,
    VoidCallback? OnTap, {
    bool Highlighted = false,
    bool AccentDanger = false,
  }) {
    final Bg = _Dark
        ? (Highlighted
              ? const Color(0xFF2563EB)
              : AccentDanger
              ? const Color(0xFFEF4444).withValues(alpha: 0.16)
              : const Color(0xFF1A2233))
        : (Highlighted
              ? const Color(0xFF007AFF)
              : AccentDanger
              ? const Color(0xFFEF4444).withValues(alpha: 0.12)
              : const Color(0xFFEEF2F7));
    final Fg = Highlighted
        ? Colors.white
        : AccentDanger
        ? (_Dark ? const Color(0xFFFCA5A5) : const Color(0xFFDC2626))
        : (_Dark ? const Color(0xFFE6EDF3) : const Color(0xFF1F2328));
    final BorderColor = _Dark
        ? Colors.white.withValues(alpha: Highlighted ? 0.0 : 0.08)
        : Colors.black.withValues(alpha: Highlighted ? 0.0 : 0.08);
    return Padding(
      padding: const EdgeInsets.only(right: 6),
      child: Material(
        color: Bg,
        shape: RoundedRectangleBorder(
          borderRadius: BorderRadius.circular(8),
          side: BorderSide(color: BorderColor, width: 0.7),
        ),
        child: InkWell(
          borderRadius: BorderRadius.circular(8),
          onTap: OnTap,
          child: ConstrainedBox(
            constraints: const BoxConstraints(minWidth: 38, minHeight: 34),
            child: Padding(
              padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 6),
              child: Center(
                child: Text(
                  Label,
                  style: TextStyle(
                    fontFamily: 'monospace',
                    fontSize: 12.5,
                    fontWeight: FontWeight.w600,
                    fontFeatures: const [FontFeature.tabularFigures()],
                    color: OnTap == null ? Fg.withValues(alpha: 0.35) : Fg,
                  ),
                ),
              ),
            ),
          ),
        ),
      ),
    );
  }

  Widget _BuildWorkspaceBody(BuildContext Context) {
    final Active = _Session?.Ready == true;
    final CanvasBg = _Dark ? const Color(0xFF0B0F17) : const Color(0xFFFFFFFF);
    final ChromeBg = _Dark ? const Color(0xFF111622) : const Color(0xFFF5F7FA);
    final BorderColor = _Dark
        ? Colors.white.withValues(alpha: 0.07)
        : Colors.black.withValues(alpha: 0.08);
    final InkColor = _Dark ? const Color(0xFFE6EDF3) : const Color(0xFF111827);
    final MutedColor = _Dark ? const Color(0xFF8B949E) : const Color(0xFF6B7280);
    final StatusDot = Active
        ? const Color(0xFF22C55E)
        : (_Ended ? const Color(0xFF94A3B8) : const Color(0xFFF59E0B));

    return ColoredBox(
      color: CanvasBg,
      child: Column(
        children: [
          // 极简 28px 实时状态细栏（绿/黄/灰点 + Shell + 退出码 + 按需重连/接管按钮）
          Container(
            height: 30,
            padding: const EdgeInsets.symmetric(horizontal: 12),
            decoration: BoxDecoration(
              color: ChromeBg,
              border: Border(
                bottom: BorderSide(color: BorderColor, width: 0.5),
              ),
            ),
            child: Row(
              children: [
                Container(
                  width: 6.5,
                  height: 6.5,
                  decoration: BoxDecoration(
                    shape: BoxShape.circle,
                    color: StatusDot,
                  ),
                ),
                const SizedBox(width: 7),
                Expanded(
                  child: Text(
                    '$_Status'
                    '${_Bookmark != null ? ' · ${_Bookmark!.Shell}' : ''}'
                    '${_LastExitCode != null ? ' · 退出 $_LastExitCode' : ''}',
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: TextStyle(
                      fontSize: 11.5,
                      color: MutedColor,
                      fontFeatures: const [FontFeature.tabularFigures()],
                    ),
                  ),
                ),
                if (_Spectator && _Running)
                  GestureDetector(
                    onTap: () {
                      HapticCue.Confirm();
                      _Session?.Detach();
                      _SetState(() {
                        _Spectator = false;
                        _Takeover = true;
                        _Running = false;
                      });
                      unawaited(_Connect());
                    },
                    child: Container(
                      padding: const EdgeInsets.symmetric(
                        horizontal: 8,
                        vertical: 2,
                      ),
                      decoration: BoxDecoration(
                        color: const Color(0xFF2563EB).withValues(alpha: 0.18),
                        borderRadius: BorderRadius.circular(999),
                      ),
                      child: const Text(
                        '接管输入',
                        style: TextStyle(
                          fontSize: 11,
                          fontWeight: FontWeight.w600,
                          color: Color(0xFF60A5FA),
                        ),
                      ),
                    ),
                  )
                else if (!_Running && !_Ended && _LocalReady)
                  GestureDetector(
                    onTap: () {
                      HapticCue.Confirm();
                      unawaited(_Connect());
                    },
                    child: Container(
                      padding: const EdgeInsets.symmetric(
                        horizontal: 8,
                        vertical: 2,
                      ),
                      decoration: BoxDecoration(
                        color: const Color(0xFF2563EB).withValues(alpha: 0.18),
                        borderRadius: BorderRadius.circular(999),
                      ),
                      child: const Text(
                        '重新连接',
                        style: TextStyle(
                          fontSize: 11,
                          fontWeight: FontWeight.w600,
                          color: Color(0xFF60A5FA),
                        ),
                      ),
                    ),
                  ),
              ],
            ),
          ),

          // 可折叠终端输出搜索栏
          if (_Searching)
            Container(
              padding: const EdgeInsets.fromLTRB(12, 6, 8, 6),
              decoration: BoxDecoration(
                color: ChromeBg,
                border: Border(
                  bottom: BorderSide(color: BorderColor, width: 0.5),
                ),
              ),
              child: Row(
                children: [
                  Expanded(
                    child: TextField(
                      autofocus: true,
                      style: TextStyle(fontSize: 13, color: InkColor),
                      onChanged: (Value) => _Query = Value,
                      onSubmitted: (_) => _Web.runJavaScript(
                        'FindText(${jsonEncode(_Query)},false)',
                      ),
                      decoration: InputDecoration(
                        isDense: true,
                        hintText: '搜索终端输出…',
                        hintStyle: TextStyle(color: MutedColor, fontSize: 13),
                        contentPadding: const EdgeInsets.symmetric(
                          horizontal: 10,
                          vertical: 7,
                        ),
                        filled: true,
                        fillColor: CanvasBg,
                        border: OutlineInputBorder(
                          borderRadius: BorderRadius.circular(8),
                          borderSide: BorderSide(
                            color: BorderColor,
                            width: 0.75,
                          ),
                        ),
                        enabledBorder: OutlineInputBorder(
                          borderRadius: BorderRadius.circular(8),
                          borderSide: BorderSide(
                            color: BorderColor,
                            width: 0.75,
                          ),
                        ),
                      ),
                    ),
                  ),
                  for (final Back in [true, false])
                    IconButton(
                      visualDensity: VisualDensity.compact,
                      tooltip: Back ? '上一处' : '下一处',
                      color: InkColor,
                      onPressed: () => _Web.runJavaScript(
                        'FindText(${jsonEncode(_Query)},$Back)',
                      ),
                      icon: Icon(
                        Back
                            ? Icons.keyboard_arrow_up_rounded
                            : Icons.keyboard_arrow_down_rounded,
                        size: 20,
                      ),
                    ),
                  IconButton(
                    visualDensity: VisualDensity.compact,
                    tooltip: '关闭搜索',
                    color: MutedColor,
                    onPressed: () => _SetState(() => _Searching = false),
                    icon: const Icon(Icons.close_rounded, size: 18),
                  ),
                ],
              ),
            ),

          // 终端主画布
          Expanded(
            child: Stack(
              fit: StackFit.expand,
              children: [
                WebViewWidget(controller: _Web),
                if (!_LocalReady)
                  ColoredBox(
                    color: CanvasBg,
                    child: Center(
                      child: Row(
                        mainAxisSize: MainAxisSize.min,
                        children: [
                          SizedBox(
                            width: 14,
                            height: 14,
                            child: CircularProgressIndicator(
                              strokeWidth: 1.8,
                              color: MutedColor,
                            ),
                          ),
                          const SizedBox(width: 10),
                          Text(
                            _Status,
                            style: TextStyle(fontSize: 13, color: MutedColor),
                          ),
                        ],
                      ),
                    ),
                  ),
              ],
            ),
          ),

          // 专业移动端快捷键坞（Termius 风格：修饰键 + 导航 + 高频符号 + 粘贴/中断 + 键盘收起）
          SafeArea(
            top: false,
            child: Container(
              decoration: BoxDecoration(
                color: ChromeBg,
                border: Border(
                  top: BorderSide(color: BorderColor, width: 0.5),
                ),
              ),
              padding: const EdgeInsets.fromLTRB(10, 6, 6, 6),
              child: Row(
                children: [
                  Expanded(
                    child: SingleChildScrollView(
                      scrollDirection: Axis.horizontal,
                      child: Row(
                        children: [
                          _KeyCap(
                            _Ctrl ? 'Ctrl ●' : 'Ctrl',
                            Active
                                ? () {
                                    HapticCue.Detent();
                                    _SetState(() => _Ctrl = !_Ctrl);
                                  }
                                : null,
                            Highlighted: _Ctrl,
                          ),
                          for (final Key in const {
                            'Esc': '\x1b',
                            'Tab': '\t',
                            '↑': '\x1b[A',
                            '↓': '\x1b[B',
                            '←': '\x1b[D',
                            '→': '\x1b[C',
                            '/': '/',
                            '-': '-',
                            '~': '~',
                            '|': '|',
                          }.entries)
                            _KeyCap(
                              Key.key,
                              Active ? () => _Input(Key.value) : null,
                            ),
                          _KeyCap('粘贴', Active ? _PasteClipboard : null),
                          _KeyCap(
                            'Ctrl+C',
                            Active ? _CopyOrInterrupt : null,
                            AccentDanger: true,
                          ),
                        ],
                      ),
                    ),
                  ),
                  IconButton(
                    visualDensity: VisualDensity.compact,
                    tooltip: '收起键盘',
                    color: MutedColor,
                    onPressed: () =>
                        FocusManager.instance.primaryFocus?.unfocus(),
                    icon: const Icon(
                      Icons.keyboard_hide_rounded,
                      size: 19,
                    ),
                  ),
                ],
              ),
            ),
          ),
        ],
      ),
    );
  }
}
