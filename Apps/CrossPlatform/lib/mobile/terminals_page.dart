import 'dart:async';
import 'dart:convert';

import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import 'coloros_icons.dart';
import 'coloros_style.dart';
import 'dev_preview_page.dart';
import 'device_identity.dart';
import 'mobile_pairing.dart';
import 'native_bridges.dart';
import 'task_center.dart';
import 'terminal_client.dart';
import 'terminal_page.dart';
import 'terminal_projects.dart';

class _OpenTerminalTab {
  _OpenTerminalTab({
    required this.KeyId,
    required this.Label,
    this.Bookmark,
    this.Project,
    this.ReadOnlySpectator = false,
    this.TakeoverWriter = false,
  }) : StateKey = GlobalKey<TerminalPageState>();

  final int KeyId;
  final String Label;
  final TerminalBookmark? Bookmark;
  final TerminalProject? Project;
  final bool ReadOnlySpectator;
  final bool TakeoverWriter;
  final GlobalKey<TerminalPageState> StateKey;
}

/// ColorOS 17 × Termius 风格移动端终端工作台：
/// - 目录页：ColorOS 17 天光底布 + 暗色终端启动英雄卡 + 在线会话/项目/可续接分组卡片
/// - 终端页：单顶栏全屏沉浸工作区（绝无双层 AppBar 堆叠），集约化标签切换 + 搜索 + 抽屉选项
class TerminalsPage extends StatefulWidget {
  const TerminalsPage(this.Peer, this.Identity, {super.key, this.Tasks});

  final PairedDevice Peer;
  final DeviceIdentity Identity;
  final TaskCenterController? Tasks;

  @override
  State<TerminalsPage> createState() => _TerminalsPageState();
}

class _TerminalsPageState extends State<TerminalsPage> {
  final _Store = MobileStore();
  Map<String, dynamic>? _Saved;
  List<HostTerminalEntry> _HostDirectory = const [];
  final _OpenTabs = <_OpenTerminalTab>[];
  int _ActiveTab = -1; // -1 表示显示终端目录与项目启动页
  int _TabSeq = 0;
  bool _LoadingHost = false;
  bool _TerminalDark = true;
  String? _Issue;

  @override
  void initState() {
    super.initState();
    unawaited(_Load());
    if (widget.Identity.Certificate != 'fixture') {
      unawaited(_RefreshHostDirectory());
    }
  }

  List<TerminalBookmark> get _Items =>
      ((_Saved?[widget.Peer.Fingerprint] as List?) ?? [])
          .cast<Map<String, dynamic>>()
          .map(TerminalBookmark.FromJson)
          .toList();

  Future<void> _Load() async {
    try {
      final TextValue = await _Store.Read('terminals');
      final Saved = TextValue == null
          ? <String, dynamic>{}
          : jsonDecode(TextValue) as Map<String, dynamic>;
      final Rows = (Saved[widget.Peer.Fingerprint] as List?) ?? [];
      for (final Row in Rows) {
        TerminalBookmark.FromJson(Row as Map<String, dynamic>);
      }
      if (mounted) {
        setState(() {
          _Saved = Saved;
          _Issue = null;
        });
      }
    } catch (_) {
      if (mounted) setState(() => _Issue = '无法读取安全存储中的终端记录。');
    }
  }

  Future<void> _RefreshHostDirectory() async {
    if (_LoadingHost) return;
    setState(() => _LoadingHost = true);
    try {
      final List = await FetchHostTerminals(widget.Peer, widget.Identity);
      if (mounted) setState(() => _HostDirectory = List);
    } catch (_) {
    } finally {
      if (mounted) setState(() => _LoadingHost = false);
    }
  }

  Future<void> _Update(TerminalBookmark Item, bool Keep) async {
    final Current = _Saved ?? <String, dynamic>{};
    final Next = {
      ...Current,
      widget.Peer.Fingerprint: [
        if (Keep) Item.ToJson(),
        for (final Other in _Items)
          if (Item.Token != Other.Token) Other.ToJson(),
      ],
    };
    await _Store.Write('terminals', jsonEncode(Next));
    if (mounted) setState(() => _Saved = Next);
  }

  void _OpenInTab({
    TerminalBookmark? Resume,
    TerminalProject? Project,
    bool ReadOnlySpectator = false,
    bool TakeoverWriter = false,
    String? CustomLabel,
  }) {
    HapticCue.Confirm();
    final Id = ++_TabSeq;
    final Label =
        CustomLabel ??
        Project?.Name ??
        (Resume != null ? '${Resume.Shell} #${Resume.Pid}' : '终端 $Id');
    setState(() {
      _OpenTabs.add(
        _OpenTerminalTab(
          KeyId: Id,
          Label: ReadOnlySpectator ? '$Label · 旁观' : Label,
          Bookmark: Resume,
          Project: Project,
          ReadOnlySpectator: ReadOnlySpectator,
          TakeoverWriter: TakeoverWriter,
        ),
      );
      _ActiveTab = _OpenTabs.length - 1;
    });
  }

  void _CloseTab(int Index) {
    if (Index < 0 || Index >= _OpenTabs.length) return;
    HapticCue.Detent();
    setState(() {
      _OpenTabs.removeAt(Index);
      if (_ActiveTab >= _OpenTabs.length) {
        _ActiveTab = _OpenTabs.length - 1;
      }
    });
  }

  TerminalPageState? get _CurrentTerminalState =>
      (_ActiveTab >= 0 && _ActiveTab < _OpenTabs.length)
          ? _OpenTabs[_ActiveTab].StateKey.currentState
          : null;

  @override
  Widget build(BuildContext Context) {
    final InTerminal = _ActiveTab >= 0 && _ActiveTab < _OpenTabs.length;
    final Dark = InTerminal
        ? _TerminalDark
        : Theme.of(Context).brightness == Brightness.dark;

    return PopScope(
      canPop: !InTerminal,
      onPopInvokedWithResult: (DidPop, _) {
        if (!DidPop && InTerminal) {
          setState(() => _ActiveTab = -1);
        }
      },
      child: AnnotatedRegion<SystemUiOverlayStyle>(
        value: Dark ? SystemUiOverlayStyle.light : SystemUiOverlayStyle.dark,
        child: InTerminal
            ? _BuildTerminalWorkspace(Context)
            : _BuildHubScaffold(Context),
      ),
    );
  }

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
                      onPressed: () => setState(() => _ActiveTab = -1),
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
                                setState(() => _ActiveTab = I);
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
                        setState(() => _TerminalDark = IsDark);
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
              Container(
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
                                '${widget.Peer.Name} · 交互式命令行',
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
                        onPressed: _Saved == null ? null : () => _OpenInTab(),
                        icon: const Icon(Icons.terminal_rounded, size: 18),
                        label: const Text(
                          '新建交互终端',
                          style: TextStyle(
                            fontSize: 14.5,
                            fontWeight: FontWeight.w600,
                          ),
                        ),
                      ),
                    ),
                  ],
                ),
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
                            setState(() => _ActiveTab = I);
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
                                      if (mounted) {
                                        setState(() => _Issue = '未能移除终端记录。');
                                      }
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
