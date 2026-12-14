part of 'terminals_page.dart';

extension _TerminalWorkspaceBar on _TerminalsPageState {
  /// 沉浸式单顶栏多标签终端工作区（绝对没有双层 AppBar 嵌套）。
  Widget _BuildTerminalWorkspace(BuildContext Context) {
    final Dark = _TerminalDark;
    final ChromeBg = Dark ? const Color(0xFF111622) : const Color(0xFFF5F7FA);
    final CanvasBg = Dark ? const Color(0xFF0B0F17) : const Color(0xFFFFFFFF);
    final Ink = Dark ? const Color(0xFFE6EDF3) : const Color(0xFF111827);
    final Muted = Dark ? const Color(0xFF8B949E) : const Color(0xFF6B7280);
    final BorderColor = Dark
        ? Colors.white.withValues(alpha: 0.08)
        : Colors.black.withValues(alpha: 0.08);
    final Accent = Dark ? const Color(0xFF38BDF8) : const Color(0xFF007AFF);

    return Scaffold(
      backgroundColor: CanvasBg,
      body: Column(
        children: [
          // 统一精简单顶栏：返回目录 + 标签胶囊条 + 新建 + 搜索 + 选项
          Container(
            color: ChromeBg,
            child: SafeArea(
              bottom: false,
              child: Container(
                height: 48,
                padding: const EdgeInsets.symmetric(horizontal: 6),
                decoration: BoxDecoration(
                  border: Border(
                    bottom: BorderSide(color: BorderColor, width: 0.5),
                  ),
                ),
                child: Row(
                  children: [
                    IconButton(
                      visualDensity: VisualDensity.compact,
                      tooltip: '返回终端目录',
                      onPressed: () => _SetState(() => _ActiveTab = -1),
                      icon: ColorOsIcon(
                        ColorOsGlyph.Back,
                        ColorValue: Ink,
                        Size: 18,
                      ),
                    ),
                    Expanded(
                      child: ListView(
                        scrollDirection: Axis.horizontal,
                        padding: const EdgeInsets.symmetric(vertical: 7),
                        children: [
                          for (var I = 0; I < _OpenTabs.length; ++I) ...[
                            _TerminalTabPill(
                              Label: _OpenTabs[I].Label,
                              Selected: _ActiveTab == I,
                              Dark: Dark,
                              Accent: Accent,
                              Ink: Ink,
                              Muted: Muted,
                              OnTap: () {
                                if (_ActiveTab != I) HapticCue.Detent();
                                _SetState(() => _ActiveTab = I);
                              },
                              OnClose: () => _CloseTab(I),
                            ),
                            const SizedBox(width: 6),
                          ],
                          GestureDetector(
                            onTap: _Saved == null ? null : () => _OpenInTab(),
                            child: Container(
                              width: 32,
                              height: 32,
                              decoration: BoxDecoration(
                                color: Dark
                                    ? Colors.white.withValues(alpha: 0.07)
                                    : Colors.black.withValues(alpha: 0.05),
                                borderRadius: BorderRadius.circular(10),
                              ),
                              child: Icon(
                                Icons.add_rounded,
                                size: 18,
                                color: Muted,
                              ),
                            ),
                          ),
                        ],
                      ),
                    ),
                    IconButton(
                      visualDensity: VisualDensity.compact,
                      tooltip: '搜索输出',
                      onPressed: () => _CurrentTerminalState?.ToggleSearch(),
                      icon: Icon(Icons.search_rounded, size: 20, color: Ink),
                    ),
                    IconButton(
                      visualDensity: VisualDensity.compact,
                      tooltip: '终端选项',
                      onPressed: () => _CurrentTerminalState?.OpenToolsSheet(),
                      icon: Icon(
                        Icons.more_horiz_rounded,
                        size: 21,
                        color: Ink,
                      ),
                    ),
                  ],
                ),
              ),
            ),
          ),
          Expanded(
            child: IndexedStack(
              index: _ActiveTab,
              children: [
                for (final Tab in _OpenTabs)
                  TerminalPage(
                    widget.Peer,
                    widget.Identity,
                    Tab.Bookmark,
                    (Item) => _Update(Item, true),
                    (Item) => _Update(Item, false),
                    key: Tab.StateKey,
                    Project: Tab.Project,
                    ReadOnlySpectator: Tab.ReadOnlySpectator,
                    TakeoverWriter: Tab.TakeoverWriter,
                    Tasks: widget.Tasks,
                    Embedded: true,
                    OnDarkChanged: (IsDark) {
                      if (mounted && _TerminalDark != IsDark) {
                        _SetState(() => _TerminalDark = IsDark);
                      }
                    },
                  ),
              ],
            ),
          ),
        ],
      ),
    );
  }
}

class _TerminalTabPill extends StatelessWidget {
  const _TerminalTabPill({
    required this.Label,
    required this.Selected,
    required this.Dark,
    required this.Accent,
    required this.Ink,
    required this.Muted,
    required this.OnTap,
    required this.OnClose,
  });

  final String Label;
  final bool Selected;
  final bool Dark;
  final Color Accent;
  final Color Ink;
  final Color Muted;
  final VoidCallback OnTap;
  final VoidCallback OnClose;

  @override
  Widget build(BuildContext Context) {
    final Bg = Selected
        ? Accent.withValues(alpha: Dark ? 0.20 : 0.14)
        : (Dark
              ? Colors.white.withValues(alpha: 0.06)
              : Colors.black.withValues(alpha: 0.05));
    return Material(
      color: Bg,
      borderRadius: BorderRadius.circular(10),
      child: InkWell(
        borderRadius: BorderRadius.circular(10),
        onTap: OnTap,
        child: Padding(
          padding: const EdgeInsets.only(left: 11, right: 5),
          child: Row(
            mainAxisSize: MainAxisSize.min,
            children: [
              Container(
                width: 6,
                height: 6,
                decoration: BoxDecoration(
                  shape: BoxShape.circle,
                  color: Selected ? Accent : Muted.withValues(alpha: 0.5),
                ),
              ),
              const SizedBox(width: 7),
              ConstrainedBox(
                constraints: const BoxConstraints(maxWidth: 116),
                child: Text(
                  Label,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(
                    fontSize: 12.5,
                    fontWeight: Selected ? FontWeight.w600 : FontWeight.w500,
                    color: Selected ? Ink : Muted,
                  ),
                ),
              ),
              const SizedBox(width: 4),
              GestureDetector(
                behavior: HitTestBehavior.opaque,
                onTap: OnClose,
                child: Padding(
                  padding: const EdgeInsets.all(4),
                  child: Icon(Icons.close_rounded, size: 14, color: Muted),
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}
