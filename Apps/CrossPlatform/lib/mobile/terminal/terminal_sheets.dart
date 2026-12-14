part of 'terminal_page.dart';

extension _TerminalSheets on TerminalPageState {
  Future<void> _ShowToolsSheetImpl() async {
    final Active = _Session?.Ready == true;
    final SheetBg = _Dark ? const Color(0xFF141923) : Colors.white;
    final Ink = _Dark ? const Color(0xFFE6EDF3) : const Color(0xFF111827);
    final Muted = _Dark ? const Color(0xFF8B949E) : const Color(0xFF6B7280);
    final Accent = _Dark ? const Color(0xFF38BDF8) : const Color(0xFF007AFF);
    final DividerColor = _Dark
        ? Colors.white.withValues(alpha: 0.08)
        : Colors.black.withValues(alpha: 0.07);

    await showModalBottomSheet<void>(
      context: context,
      backgroundColor: SheetBg,
      showDragHandle: true,
      builder: (Sheet) => StatefulBuilder(
        builder: (Sheet, RefreshSheet) => SafeArea(
          child: Padding(
            padding: const EdgeInsets.fromLTRB(18, 2, 18, 20),
            child: Column(
              mainAxisSize: MainAxisSize.min,
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                Text(
                  '终端选项',
                  style: TextStyle(
                    fontSize: 17,
                    fontWeight: FontWeight.w700,
                    color: Ink,
                  ),
                ),
                const SizedBox(height: 14),
                // 字号步进控制
                Row(
                  children: [
                    Text(
                      '字体大小',
                      style: TextStyle(
                        fontSize: 14.5,
                        fontWeight: FontWeight.w500,
                        color: Ink,
                      ),
                    ),
                    const Spacer(),
                    _StepChip(
                      Label: 'A-',
                      Dark: _Dark,
                      OnTap: _Font <= 10
                          ? null
                          : () {
                              HapticCue.Detent();
                              _SetState(() => _Font = (_Font - 1).clamp(10, 28));
                              RefreshSheet(() {});
                              unawaited(_SetAppearance());
                            },
                    ),
                    Padding(
                      padding: const EdgeInsets.symmetric(horizontal: 12),
                      child: Text(
                        '${_Font}px',
                        style: TextStyle(
                          fontSize: 13.5,
                          fontWeight: FontWeight.w600,
                          fontFeatures: const [FontFeature.tabularFigures()],
                          color: Ink,
                        ),
                      ),
                    ),
                    _StepChip(
                      Label: 'A+',
                      Dark: _Dark,
                      OnTap: _Font >= 28
                          ? null
                          : () {
                              HapticCue.Detent();
                              _SetState(() => _Font = (_Font + 1).clamp(10, 28));
                              RefreshSheet(() {});
                              unawaited(_SetAppearance());
                            },
                    ),
                  ],
                ),
                const SizedBox(height: 12),
                // 深浅色切换
                Row(
                  children: [
                    Text(
                      '终端主题',
                      style: TextStyle(
                        fontSize: 14.5,
                        fontWeight: FontWeight.w500,
                        color: Ink,
                      ),
                    ),
                    const Spacer(),
                    _StepChip(
                      Label: '深色',
                      Selected: _Dark,
                      Dark: _Dark,
                      Accent: Accent,
                      OnTap: () {
                        if (_Dark) return;
                        HapticCue.Detent();
                        _SetState(() => _Dark = true);
                        RefreshSheet(() {});
                        unawaited(_SetAppearance());
                      },
                    ),
                    const SizedBox(width: 8),
                    _StepChip(
                      Label: '浅色',
                      Selected: !_Dark,
                      Dark: _Dark,
                      Accent: Accent,
                      OnTap: () {
                        if (!_Dark) return;
                        HapticCue.Detent();
                        _SetState(() => _Dark = false);
                        RefreshSheet(() {});
                        unawaited(_SetAppearance());
                      },
                    ),
                  ],
                ),
                Divider(height: 22, thickness: 0.5, color: DividerColor),
                if (widget.Project?.Commands.isNotEmpty == true)
                  ListTile(
                    dense: true,
                    contentPadding: EdgeInsets.zero,
                    leading: Icon(Icons.code_rounded, color: Accent, size: 20),
                    title: Text(
                      '项目常用命令',
                      style: TextStyle(color: Ink, fontSize: 14.5),
                    ),
                    subtitle: Text(
                      '${widget.Project!.Commands.length} 条预设命令',
                      style: TextStyle(color: Muted, fontSize: 12),
                    ),
                    onTap: Active
                        ? () {
                            Navigator.pop(Sheet);
                            unawaited(_PickProjectCommand());
                          }
                        : null,
                  ),
                ListTile(
                  dense: true,
                  contentPadding: EdgeInsets.zero,
                  leading: Icon(
                    _WatchTask
                        ? Icons.notifications_active_rounded
                        : Icons.notifications_none_rounded,
                    color: _WatchTask ? Accent : Muted,
                    size: 20,
                  ),
                  title: Text(
                    _WatchTask ? '已开启命令完成提醒' : '命令完成提醒',
                    style: TextStyle(color: Ink, fontSize: 14.5),
                  ),
                  subtitle: Text(
                    '耗时构建或脚本结束后推送系统通知',
                    style: TextStyle(color: Muted, fontSize: 12),
                  ),
                  onTap: () {
                    HapticCue.Toggle(!_WatchTask);
                    _SetState(() => _WatchTask = !_WatchTask);
                    RefreshSheet(() {});
                  },
                ),
                ListTile(
                  dense: true,
                  contentPadding: EdgeInsets.zero,
                  leading: Icon(Icons.preview_outlined, color: Muted, size: 20),
                  title: Text(
                    '受限开发服务预览',
                    style: TextStyle(color: Ink, fontSize: 14.5),
                  ),
                  onTap: () {
                    Navigator.pop(Sheet);
                    Navigator.push(
                      context,
                      ColorOsPageRoute(
                        (_) => DevPreviewPage(
                          widget.Peer,
                          widget.Identity,
                          DefaultLabel: widget.Project?.Name ?? '',
                        ),
                      ),
                    );
                  },
                ),
                if (Active) ...[
                  Divider(height: 16, thickness: 0.5, color: DividerColor),
                  ListTile(
                    dense: true,
                    contentPadding: EdgeInsets.zero,
                    leading: Icon(
                      Icons.pause_circle_outline_rounded,
                      color: Muted,
                      size: 20,
                    ),
                    title: Text(
                      '分离并保留会话（10 分钟）',
                      style: TextStyle(color: Ink, fontSize: 14.5),
                    ),
                    onTap: () {
                      Navigator.pop(Sheet);
                      _Detach();
                    },
                  ),
                  ListTile(
                    dense: true,
                    contentPadding: EdgeInsets.zero,
                    leading: const Icon(
                      Icons.power_settings_new_rounded,
                      color: Color(0xFFEF4444),
                      size: 20,
                    ),
                    title: const Text(
                      '结束终端进程',
                      style: TextStyle(
                        color: Color(0xFFEF4444),
                        fontSize: 14.5,
                        fontWeight: FontWeight.w600,
                      ),
                    ),
                    onTap: () {
                      Navigator.pop(Sheet);
                      _Session?.End();
                    },
                  ),
                ],
              ],
            ),
          ),
        ),
      ),
    );
  }

  Future<void> _PickProjectCommand() async {
    final Commands = widget.Project?.Commands;
    if (Commands == null || Commands.isEmpty) return;
    final Selected = await showModalBottomSheet<String>(
      context: context,
      showDragHandle: true,
      builder: (Sheet) => SafeArea(
        child: ListView(
          shrinkWrap: true,
          padding: const EdgeInsets.fromLTRB(16, 0, 16, 16),
          children: [
            for (final Entry in Commands.entries)
              ListTile(
                title: Text(Entry.key),
                subtitle: Text(
                  Entry.value,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: const TextStyle(fontFamily: 'monospace', fontSize: 12),
                ),
                onTap: () => Navigator.pop(Sheet, Entry.value),
              ),
          ],
        ),
      ),
    );
    if (Selected != null && mounted && _Session?.Ready == true) {
      HapticCue.Confirm();
      _Input('${Selected.replaceAll('\r\n', '\n').replaceAll('\n', '\r')}\r');
    }
  }
}

class _StepChip extends StatelessWidget {
  const _StepChip({
    required this.Label,
    required this.Dark,
    this.Selected = false,
    this.Accent,
    required this.OnTap,
  });

  final String Label;
  final bool Dark;
  final bool Selected;
  final Color? Accent;
  final VoidCallback? OnTap;

  @override
  Widget build(BuildContext Context) {
    final ActiveColor = Accent ?? const Color(0xFF007AFF);
    final Bg = Selected
        ? ActiveColor.withValues(alpha: Dark ? 0.24 : 0.14)
        : (Dark
              ? Colors.white.withValues(alpha: 0.08)
              : Colors.black.withValues(alpha: 0.06));
    final Fg = Selected
        ? ActiveColor
        : (Dark ? const Color(0xFFE6EDF3) : const Color(0xFF111827));
    return Material(
      color: Bg,
      borderRadius: BorderRadius.circular(10),
      child: InkWell(
        borderRadius: BorderRadius.circular(10),
        onTap: OnTap,
        child: Padding(
          padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 7),
          child: Text(
            Label,
            style: TextStyle(
              fontSize: 13,
              fontWeight: FontWeight.w600,
              color: OnTap == null ? Fg.withValues(alpha: 0.35) : Fg,
            ),
          ),
        ),
      ),
    );
  }
}
