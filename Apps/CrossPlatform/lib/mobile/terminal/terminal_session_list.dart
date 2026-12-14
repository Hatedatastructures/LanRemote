part of 'terminals_page.dart';

extension _TerminalSessionList on _TerminalsPageState {
  /// ColorOS 17 终端启动与会话管理页。
  Widget _BuildHubScaffold(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Ink = ColorOsPalette.Ink(Dark);
    final Muted = ColorOsPalette.Muted(Dark);
    final Hairline = ColorOsPalette.Hairline(Dark);

    return ColorOsBackdrop(
      Child: Scaffold(
        backgroundColor: Colors.transparent,
        appBar: AppBar(
          leading: Padding(
            padding: const EdgeInsets.all(8),
            child: GlassCircleAction(
              Glyph: ColorOsGlyph.Back,
              TooltipText: '返回',
              OnPressed: () => Navigator.maybePop(Context),
            ),
          ),
          centerTitle: true,
          title: Text('${widget.Peer.Name} · 终端'),
          actions: [
            Padding(
              padding: const EdgeInsets.only(right: 10),
              child: IconButton(
                tooltip: '受限开发预览',
                onPressed: () => Navigator.push(
                  Context,
                  ColorOsPageRoute(
                    (_) => DevPreviewPage(widget.Peer, widget.Identity),
                  ),
                ),
                icon: Icon(Icons.preview_outlined, color: Ink, size: 22),
              ),
            ),
          ],
        ),
        body: SafeArea(
          child: ListView(
            padding: const EdgeInsets.fromLTRB(16, 10, 16, 28),
            children: [
              if (_Issue != null) ...[
                LuminousGlassCard(
                  Radius: 18,
                  Padding: const EdgeInsets.symmetric(
                    horizontal: 14,
                    vertical: 10,
                  ),
                  Child: Row(
                    children: [
                      Expanded(
                        child: Text(
                          _Issue!,
                          style: Theme.of(Context).textTheme.bodyMedium,
                        ),
                      ),
                      TextButton(onPressed: _Load, child: const Text('重试')),
                    ],
                  ),
                ),
              ],

              // 暗色曜石终端英雄启动卡（对齐 Termius / ColorOS 质感）
              _TerminalHeroCard(
                PeerName: widget.Peer.Name,
                Dark: Dark,
                Enabled: _Saved != null,
                OnLaunch: () => _OpenInTab(),
              ),

              // 已打开的活动终端标签快捷回到入口（仅当存在活动标签时呈现）
              if (_OpenTabs.isNotEmpty) ...[
                const ColorOsSectionTitle('进行中的标签'),
                LuminousGlassCard(
                  Radius: 22,
                  Padding: EdgeInsets.zero,
                  Margin: EdgeInsets.zero,
                  Child: Column(
                    children: [
                      for (var I = 0; I < _OpenTabs.length; ++I) ...[
                        if (I > 0)
                          Divider(
                            height: 0.5,
                            thickness: 0.5,
                            indent: 58,
                            color: Hairline,
                          ),
                        InkWell(
                          onTap: () {
                            HapticCue.Detent();
                            _SetState(() => _ActiveTab = I);
                          },
                          child: Padding(
                            padding: const EdgeInsets.symmetric(
                              horizontal: 14,
                              vertical: 12,
                            ),
                            child: Row(
                              children: [
                                Container(
                                  width: 32,
                                  height: 32,
                                  decoration: BoxDecoration(
                                    color: const Color(
                                      0xFF22C55E,
                                    ).withValues(alpha: Dark ? 0.20 : 0.12),
                                    borderRadius: BorderRadius.circular(10),
                                  ),
                                  child: const Icon(
                                    Icons.terminal_rounded,
                                    color: Color(0xFF22C55E),
                                    size: 17,
                                  ),
                                ),
                                const SizedBox(width: 12),
                                Expanded(
                                  child: Text(
                                    _OpenTabs[I].Label,
                                    style: TextStyle(
                                      fontSize: 14.5,
                                      fontWeight: FontWeight.w600,
                                      color: Ink,
                                    ),
                                  ),
                                ),
                                IconButton(
                                  visualDensity: VisualDensity.compact,
                                  tooltip: '关闭标签',
                                  onPressed: () => _CloseTab(I),
                                  icon: Icon(
                                    Icons.close_rounded,
                                    size: 18,
                                    color: Muted,
                                  ),
                                ),
                              ],
                            ),
                          ),
                        ),
                      ],
                    ],
                  ),
                ),
              ],

              // 主机在线托管终端目录
              Padding(
                padding: const EdgeInsets.fromLTRB(6, 18, 6, 8),
                child: Row(
                  children: [
                    Text(
                      '主机在线会话 (${_HostDirectory.length})',
                      style: TextStyle(
                        fontSize: 13,
                        fontWeight: FontWeight.w600,
                        color: Muted,
                      ),
                    ),
                    const Spacer(),
                    if (_LoadingHost)
                      SizedBox(
                        width: 13,
                        height: 13,
                        child: CircularProgressIndicator(
                          strokeWidth: 1.8,
                          color: Accent,
                        ),
                      )
                    else
                      GestureDetector(
                        behavior: HitTestBehavior.opaque,
                        onTap: _RefreshHostDirectory,
                        child: Padding(
                          padding: const EdgeInsets.symmetric(
                            horizontal: 4,
                            vertical: 2,
                          ),
                          child: Text(
                            '刷新',
                            style: TextStyle(
                              fontSize: 12.5,
                              fontWeight: FontWeight.w600,
                              color: Accent,
                            ),
                          ),
                        ),
                      ),
                  ],
                ),
              ),
              LuminousGlassCard(
                Radius: 22,
                Padding: EdgeInsets.zero,
                Margin: EdgeInsets.zero,
                Child: _HostDirectory.isEmpty
                    ? Padding(
                        padding: const EdgeInsets.symmetric(
                          horizontal: 16,
                          vertical: 16,
                        ),
                        child: Text(
                          '暂无其他端打开的托管终端，其他设备启动后可在此旁观或接管。',
                          style: TextStyle(
                            fontSize: 13,
                            height: 1.45,
                            color: Muted,
                          ),
                        ),
                      )
                    : Column(
                        children: [
                          for (var I = 0; I < _HostDirectory.length; ++I) ...[
                            if (I > 0)
                              Divider(
                                height: 0.5,
                                thickness: 0.5,
                                indent: 16,
                                color: Hairline,
                              ),
                            _HostSessionRow(
                              Entry: _HostDirectory[I],
                              Ink: Ink,
                              Muted: Muted,
                              Accent: Accent,
                              Dark: Dark,
                              OnSpectate: () => _OpenInTab(
                                Resume: _HostDirectory[I].ToBookmark(),
                                ReadOnlySpectator: true,
                              ),
                              OnTakeover: () => _OpenInTab(
                                Resume: _HostDirectory[I].ToBookmark(),
                                TakeoverWriter: true,
                              ),
                            ),
                          ],
                        ],
                      ),
              ),

              // 项目快捷入口
              if (_Saved != null)
                ProjectShelf(
                  widget.Peer.Fingerprint,
                  (Project) => _OpenInTab(Project: Project),
                ),

              // 最近断开的可续接终端
              if (_Saved != null && _Items.isNotEmpty) ...[
                const ColorOsSectionTitle('可续接会话'),
                LuminousGlassCard(
                  Radius: 22,
                  Padding: EdgeInsets.zero,
                  Margin: EdgeInsets.zero,
                  Child: Column(
                    children: [
                      for (var I = 0; I < _Items.length; ++I) ...[
                        if (I > 0)
                          Divider(
                            height: 0.5,
                            thickness: 0.5,
                            indent: 58,
                            color: Hairline,
                          ),
                        InkWell(
                          onTap: () => _OpenInTab(Resume: _Items[I]),
                          child: Padding(
                            padding: const EdgeInsets.symmetric(
                              horizontal: 14,
                              vertical: 12,
                            ),
                            child: Row(
                              children: [
                                LuminousIconBadge(
                                  Glyph: ColorOsGlyph.Terminal,
                                  Tone: Accent,
                                  Size: 34,
                                ),
                                const SizedBox(width: 12),
                                Expanded(
                                  child: Column(
                                    crossAxisAlignment:
                                        CrossAxisAlignment.start,
                                    children: [
                                      Text(
                                        '${_Items[I].Shell} · PID ${_Items[I].Pid}',
                                        style: TextStyle(
                                          fontSize: 14.5,
                                          fontWeight: FontWeight.w600,
                                          color: Ink,
                                        ),
                                      ),
                                      const SizedBox(height: 2),
                                      Text(
                                        '10 分钟内可原位恢复历史输出',
                                        style: TextStyle(
                                          fontSize: 12,
                                          color: Muted,
                                        ),
                                      ),
                                    ],
                                  ),
                                ),
                                IconButton(
                                  visualDensity: VisualDensity.compact,
                                  tooltip: '移除记录',
                                  icon: Icon(
                                    Icons.close_rounded,
                                    size: 18,
                                    color: Muted,
                                  ),
                                  onPressed: () async {
                                    try {
                                      await _Update(_Items[I], false);
                                    } catch (_) {
                                      _SetState(() => _Issue = '未能移除终端记录。');
                                    }
                                  },
                                ),
                              ],
                            ),
                          ),
                        ),
                      ],
                    ],
                  ),
                ),
              ],
            ],
          ),
        ),
      ),
    );
  }
}

class _TerminalHeroCard extends StatelessWidget {
  const _TerminalHeroCard({
    required this.PeerName,
    required this.Dark,
    required this.Enabled,
    required this.OnLaunch,
  });

  final String PeerName;
  final bool Dark;
  final bool Enabled;
  final VoidCallback OnLaunch;

  @override
  Widget build(BuildContext Context) => Container(
    padding: const EdgeInsets.all(18),
    decoration: BoxDecoration(
      borderRadius: BorderRadius.circular(22),
      gradient: const LinearGradient(
        begin: Alignment.topLeft,
        end: Alignment.bottomRight,
        colors: [Color(0xFF141A26), Color(0xFF0C1018)],
      ),
      border: Border.all(
        color: Colors.white.withValues(alpha: 0.10),
        width: 0.85,
      ),
      boxShadow: [
        BoxShadow(
          color: Colors.black.withValues(alpha: Dark ? 0.34 : 0.14),
          blurRadius: 20,
          offset: const Offset(0, 8),
        ),
      ],
    ),
    child: Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        Row(
          children: [
            Container(
              width: 36,
              height: 36,
              decoration: BoxDecoration(
                color: const Color(0xFF38BDF8).withValues(alpha: 0.16),
                borderRadius: BorderRadius.circular(11),
              ),
              child: const Center(
                child: ColorOsIcon(
                  ColorOsGlyph.Terminal,
                  ColorValue: Color(0xFF38BDF8),
                  Size: 19,
                ),
              ),
            ),
            const SizedBox(width: 12),
            Expanded(
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Text(
                    '$PeerName · 交互式命令行',
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: const TextStyle(
                      color: Colors.white,
                      fontSize: 15.5,
                      fontWeight: FontWeight.w700,
                    ),
                  ),
                  const SizedBox(height: 2),
                  Text(
                    'TLS 加密通道 · 断线 10 分钟内自动保留',
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: TextStyle(
                      color: Colors.white.withValues(alpha: 0.62),
                      fontSize: 12,
                    ),
                  ),
                ],
              ),
            ),
          ],
        ),
        const SizedBox(height: 16),
        SizedBox(
          height: 44,
          child: FilledButton.icon(
            style: FilledButton.styleFrom(
              backgroundColor: const Color(0xFF007AFF),
              foregroundColor: Colors.white,
              shape: RoundedRectangleBorder(
                borderRadius: BorderRadius.circular(13),
              ),
            ),
            onPressed: Enabled ? OnLaunch : null,
            icon: const Icon(Icons.terminal_rounded, size: 18),
            label: const Text(
              '新建交互终端',
              style: TextStyle(fontSize: 14.5, fontWeight: FontWeight.w600),
            ),
          ),
        ),
      ],
    ),
  );
}

class _HostSessionRow extends StatelessWidget {
  const _HostSessionRow({
    required this.Entry,
    required this.Ink,
    required this.Muted,
    required this.Accent,
    required this.Dark,
    required this.OnSpectate,
    required this.OnTakeover,
  });

  final HostTerminalEntry Entry;
  final Color Ink;
  final Color Muted;
  final Color Accent;
  final bool Dark;
  final VoidCallback OnSpectate;
  final VoidCallback OnTakeover;

  @override
  Widget build(BuildContext Context) => Padding(
    padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 12),
    child: Row(
      children: [
        LuminousIconBadge(
          Glyph: ColorOsGlyph.Terminal,
          Tone: Accent,
          Size: 34,
        ),
        const SizedBox(width: 12),
        Expanded(
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              Text(
                '${Entry.ShellName} · PID ${Entry.Pid}',
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: TextStyle(
                  fontSize: 14.5,
                  fontWeight: FontWeight.w600,
                  color: Ink,
                ),
              ),
              const SizedBox(height: 2),
              Text(
                '${Entry.DirectoryLabel.isEmpty ? '默认目录' : Entry.DirectoryLabel} · '
                '${Entry.Attached ? '活跃 (${Entry.PeerName})' : '空闲可续接'}',
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: TextStyle(fontSize: 12, color: Muted),
              ),
            ],
          ),
        ),
        const SizedBox(width: 8),
        TextButton(
          style: TextButton.styleFrom(
            visualDensity: VisualDensity.compact,
            padding: const EdgeInsets.symmetric(horizontal: 10),
          ),
          onPressed: OnSpectate,
          child: const Text('旁观', style: TextStyle(fontSize: 12.5)),
        ),
        const SizedBox(width: 4),
        FilledButton(
          style: FilledButton.styleFrom(
            visualDensity: VisualDensity.compact,
            padding: const EdgeInsets.symmetric(horizontal: 12),
            backgroundColor: Accent,
            foregroundColor: Colors.white,
            shape: RoundedRectangleBorder(
              borderRadius: BorderRadius.circular(10),
            ),
          ),
          onPressed: OnTakeover,
          child: const Text('接管', style: TextStyle(fontSize: 12.5)),
        ),
      ],
    ),
  );
}
