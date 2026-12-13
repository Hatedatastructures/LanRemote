import 'dart:async';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import 'coloros_icons.dart';
import 'coloros_style.dart';
import 'device_directory.dart';
import 'mobile_pairing.dart';
import 'native_bridges.dart';

/// 克制简洁的「设备详情」页（对齐 UU 远程结构）：
/// 顶部大壁纸设备主块 + 立即远控与常用模式 + 仅保留必要连接信息，硬件规格与指纹默认折叠按需展开。
class DeviceDetailPage extends StatefulWidget {
  const DeviceDetailPage({
    super.key,
    required this.Peer,
    required this.Labels,
    required this.Online,
    this.StatusRevision,
    this.ReadOnline,
    this.Thumbnail,
    this.Specs,
    this.OnRefreshSpecs,
    required this.OnOpenMode,
    required this.OnWake,
    required this.OnEditLabels,
    required this.OnRemove,
    this.Embedded = false,
    this.OnClose,
  });

  final PairedDevice Peer;
  final DeviceLabels Labels;
  final bool Online;
  final ValueListenable<int>? StatusRevision;
  final bool Function()? ReadOnline;
  final Uint8List? Thumbnail;
  final HostHardwareInfo? Specs;
  final Future<HostHardwareInfo?> Function()? OnRefreshSpecs;
  final ValueChanged<String> OnOpenMode;
  final Future<void> Function() OnWake;
  final Future<DeviceLabels?> Function() OnEditLabels;
  final Future<bool> Function() OnRemove;
  final bool Embedded;
  final VoidCallback? OnClose;

  @override
  State<DeviceDetailPage> createState() => _DeviceDetailPageState();
}

class _DeviceDetailPageState extends State<DeviceDetailPage> {
  late DeviceLabels _Labels = widget.Labels;
  late bool _Online = widget.Online;
  HostHardwareInfo? _Specs;
  bool _LoadingSpecs = false;
  bool _DetailsExpanded = false;
  bool _Copied = false;

  @override
  void initState() {
    super.initState();
    _Specs = widget.Specs;
    widget.StatusRevision?.addListener(_SyncLiveOnline);
    if (_Online && widget.OnRefreshSpecs != null) {
      _RefreshSpecs(Silent: _Specs != null && _Specs!.HasAny);
    }
  }

  @override
  void didUpdateWidget(DeviceDetailPage Old) {
    super.didUpdateWidget(Old);
    if (Old.StatusRevision != widget.StatusRevision) {
      Old.StatusRevision?.removeListener(_SyncLiveOnline);
      widget.StatusRevision?.addListener(_SyncLiveOnline);
    }
    if (Old.Peer.Fingerprint != widget.Peer.Fingerprint) {
      _Labels = widget.Labels;
      _Online = widget.Online;
      _Specs = widget.Specs;
      _LoadingSpecs = false;
      _DetailsExpanded = false;
      _Copied = false;
      if (_Online && widget.OnRefreshSpecs != null) {
        unawaited(_RefreshSpecs(Silent: _Specs != null && _Specs!.HasAny));
      }
    } else {
      _Labels = widget.Labels;
      if (widget.Specs != null && (_Specs == null || !_Specs!.HasAny)) {
        _Specs = widget.Specs;
      }
    }
  }

  @override
  void dispose() {
    widget.StatusRevision?.removeListener(_SyncLiveOnline);
    super.dispose();
  }

  void _Dismiss() {
    if (widget.Embedded) {
      widget.OnClose?.call();
    } else {
      Navigator.maybePop(context);
    }
  }

  void _SyncLiveOnline() {
    final Read = widget.ReadOnline;
    if (Read == null || !mounted) return;
    final Next = Read();
    if (Next != _Online) {
      setState(() => _Online = Next);
      if (Next && (_Specs == null || !_Specs!.HasAny)) {
        unawaited(_RefreshSpecs(Silent: true));
      }
    }
  }

  Future<void> _RefreshSpecs({bool Silent = false}) async {
    final Fetch = widget.OnRefreshSpecs;
    if (Fetch == null || _LoadingSpecs) return;
    if (!Silent && mounted) {
      setState(() => _LoadingSpecs = true);
    } else {
      _LoadingSpecs = true;
    }
    try {
      final Result = await Fetch();
      if (!mounted) return;
      setState(() {
        if (Result != null && Result.HasAny) {
          _Specs = Result;
          _Online = true;
        }
        _LoadingSpecs = false;
      });
    } catch (_) {
      if (mounted) setState(() => _LoadingSpecs = false);
    }
  }

  Future<void> _CopyFingerprint() async {
    await Clipboard.setData(ClipboardData(text: widget.Peer.Fingerprint));
    HapticCue.Confirm();
    if (!mounted) return;
    setState(() => _Copied = true);
    Future<void>.delayed(const Duration(seconds: 2), () {
      if (mounted) setState(() => _Copied = false);
    });
  }

  Future<void> _Edit() async {
    final Updated = await widget.OnEditLabels();
    if (Updated != null && mounted) {
      setState(() => _Labels = Updated);
    }
  }

  Future<void> _Remove() async {
    final Removed = await widget.OnRemove();
    if (Removed && mounted) {
      _Dismiss();
    }
  }

  /// 低频维护操作（局域网唤醒、备注与 MAC、移除设备）收口至顶部「更多」菜单。
  Future<void> _ShowMoreSheet() async {
    final Dark = Theme.of(context).brightness == Brightness.dark;
    final Ink = ColorOsPalette.Ink(Dark);
    final Red = ColorOsPalette.AccentRed(Dark);
    final Accent = ColorOsPalette.Accent(Dark);
    final Hairline = ColorOsPalette.Hairline(Dark);

    await showModalBottomSheet<void>(
      context: context,
      backgroundColor: ColorOsPalette.Surface(Dark),
      showDragHandle: true,
      builder: (Sheet) => SafeArea(
        child: Padding(
          padding: const EdgeInsets.fromLTRB(16, 0, 16, 18),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              Padding(
                padding: const EdgeInsets.fromLTRB(8, 2, 8, 10),
                child: Text(
                  '更多操作',
                  style: Theme.of(Sheet).textTheme.titleLarge,
                ),
              ),
              ListTile(
                shape: RoundedRectangleBorder(
                  borderRadius: BorderRadius.circular(14),
                ),
                leading: Icon(
                  Icons.power_settings_new_rounded,
                  color: Accent,
                  size: 21,
                ),
                title: Text(
                  '局域网唤醒 (WoL)',
                  style: TextStyle(
                    color: Ink,
                    fontSize: 15,
                    fontWeight: FontWeight.w500,
                  ),
                ),
                subtitle: Text(
                  _Labels.MacAddress.isEmpty
                      ? '需先在备注中登记 MAC 地址'
                      : _Labels.MacAddress,
                  style: Theme.of(Sheet).textTheme.bodySmall,
                ),
                onTap: () {
                  Navigator.pop(Sheet);
                  widget.OnWake();
                },
              ),
              ListTile(
                shape: RoundedRectangleBorder(
                  borderRadius: BorderRadius.circular(14),
                ),
                leading: Icon(Icons.edit_outlined, color: Ink, size: 21),
                title: Text(
                  '编辑备注与 MAC',
                  style: TextStyle(
                    color: Ink,
                    fontSize: 15,
                    fontWeight: FontWeight.w500,
                  ),
                ),
                onTap: () {
                  Navigator.pop(Sheet);
                  _Edit();
                },
              ),
              Divider(height: 12, thickness: 0.5, color: Hairline),
              ListTile(
                shape: RoundedRectangleBorder(
                  borderRadius: BorderRadius.circular(14),
                ),
                leading: Icon(
                  Icons.delete_outline_rounded,
                  color: Red,
                  size: 21,
                ),
                title: Text(
                  '移除此设备',
                  style: TextStyle(
                    color: Red,
                    fontSize: 15,
                    fontWeight: FontWeight.w600,
                  ),
                ),
                onTap: () {
                  Navigator.pop(Sheet);
                  _Remove();
                },
              ),
            ],
          ),
        ),
      ),
    );
  }

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Surface = ColorOsPalette.Surface(Dark);
    final Subtle = ColorOsPalette.SurfaceSubtle(Dark);
    final Ink = ColorOsPalette.Ink(Dark);
    final Muted = ColorOsPalette.Muted(Dark);
    final Hairline = ColorOsPalette.Hairline(Dark);
    final Green = ColorOsPalette.AccentMint(Dark);

    final NoteParts = [
      if (_Labels.Project.isNotEmpty) _Labels.Project,
      if (_Labels.Location.isNotEmpty) _Labels.Location,
      if (_Labels.Owner.isNotEmpty) _Labels.Owner,
    ];

    final SpecRows = <(String, String)>[
      if (_Specs != null && _Specs!.Os.isNotEmpty) ('系统版本', _Specs!.Os),
      if (_Specs != null && _Specs!.Cpu.isNotEmpty) ('处理器', _Specs!.Cpu),
      if (_Specs != null && _Specs!.Gpu.isNotEmpty) ('显卡', _Specs!.Gpu),
      if (_Specs != null && _Specs!.Ram.isNotEmpty) ('内存', _Specs!.Ram),
      if (_Specs != null && _Specs!.Board.isNotEmpty) ('主板', _Specs!.Board),
      if (_Specs != null && _Specs!.Nic.isNotEmpty) ('网卡', _Specs!.Nic),
    ];

    final HeroSubtitle = (_Specs?.Os.isNotEmpty ?? false)
        ? _Specs!.Os
        : ((_Specs?.Uptime.isNotEmpty ?? false)
            ? 'Windows · 已运行 ${_Specs!.Uptime}'
            : 'Windows');

    final ContentList = ListView(
      padding: EdgeInsets.fromLTRB(
        16,
        widget.Embedded ? 4 : 6,
        16,
        widget.Embedded ? 20 : 28,
      ),
      children: [
        // 顶部大图设备主块：壁纸 100% 贴边裁切到圆角（零外框内边距、零白边渗色）
        DecoratedBox(
          decoration: BoxDecoration(
            borderRadius: BorderRadius.circular(24),
            boxShadow: [
              BoxShadow(
                color: Colors.black.withValues(
                  alpha: Dark ? 0.30 : 0.065,
                ),
                blurRadius: 24,
                spreadRadius: -4,
                offset: const Offset(0, 8),
              ),
            ],
          ),
          child: ClipRRect(
            borderRadius: BorderRadius.circular(24),
            clipBehavior: Clip.antiAlias,
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                // 16:9.5 大尺寸实时桌面壁纸主视觉（点击壁纸可直接进入远控）
                GestureDetector(
                  onTap: () {
                    HapticCue.Confirm();
                    _Dismiss();
                    widget.OnOpenMode('桌面');
                  },
                        child: AspectRatio(
                          aspectRatio: 16 / 9.5,
                          child: Stack(
                            fit: StackFit.expand,
                            children: [
                              const ColoredBox(color: Color(0xFF0F172A)),
                              if (widget.Thumbnail != null)
                                Image.memory(
                                  widget.Thumbnail!,
                                  fit: BoxFit.cover,
                                  width: double.infinity,
                                  height: double.infinity,
                                  gaplessPlayback: true,
                                )
                              else
                                DecoratedBox(
                                  decoration: BoxDecoration(
                                    gradient: LinearGradient(
                                      begin: Alignment.topLeft,
                                      end: Alignment.bottomRight,
                                      colors: _Online
                                          ? (Dark
                                                ? const [
                                                    Color(0xFF172554),
                                                    Color(0xFF0369A1),
                                                  ]
                                                : const [
                                                    Color(0xFF93C5FD),
                                                    Color(0xFF2563EB),
                                                  ])
                                          : (Dark
                                                ? const [
                                                    Color(0xFF1E293B),
                                                    Color(0xFF334155),
                                                  ]
                                                : const [
                                                    Color(0xFFE2E8F0),
                                                    Color(0xFFCBD5E1),
                                                  ]),
                                    ),
                                  ),
                                  child: Center(
                                    child: Icon(
                                      Icons.desktop_windows_rounded,
                                      color: Colors.white.withValues(
                                        alpha: 0.72,
                                      ),
                                      size: 46,
                                    ),
                                  ),
                                ),
                              // 底部克制渐变暗罩，确保设备名在任意亮色/暗色壁纸上清晰可读
                              const DecoratedBox(
                                decoration: BoxDecoration(
                                  gradient: LinearGradient(
                                    begin: Alignment.topCenter,
                                    end: Alignment.bottomCenter,
                                    stops: [0.0, 0.42, 1.0],
                                    colors: [
                                      Color(0x1F000000),
                                      Color(0x00000000),
                                      Color(0xBF0B1220),
                                    ],
                                  ),
                                ),
                              ),
                              // 左上角极简在线状态胶囊
                              Positioned(
                                left: 14,
                                top: 14,
                                child: Container(
                                  padding: const EdgeInsets.symmetric(
                                    horizontal: 10,
                                    vertical: 4,
                                  ),
                                  decoration: BoxDecoration(
                                    color: Colors.black.withValues(alpha: 0.44),
                                    borderRadius: BorderRadius.circular(999),
                                    border: Border.all(
                                      color: Colors.white.withValues(
                                        alpha: 0.16,
                                      ),
                                      width: 0.6,
                                    ),
                                  ),
                                  child: Row(
                                    mainAxisSize: MainAxisSize.min,
                                    children: [
                                      Container(
                                        width: 6.5,
                                        height: 6.5,
                                        decoration: BoxDecoration(
                                          shape: BoxShape.circle,
                                          color: _Online
                                              ? const Color(0xFF22C55E)
                                              : const Color(0xFF94A3B8),
                                        ),
                                      ),
                                      const SizedBox(width: 5),
                                      Text(
                                        _Online ? '在线' : '离线',
                                        style: const TextStyle(
                                          fontSize: 11.5,
                                          fontWeight: FontWeight.w600,
                                          color: Colors.white,
                                        ),
                                      ),
                                    ],
                                  ),
                                ),
                              ),
                              // 左下角设备名与精简系统副标题
                              Positioned(
                                left: 16,
                                right: 16,
                                bottom: 14,
                                child: Column(
                                  crossAxisAlignment: CrossAxisAlignment.start,
                                  mainAxisSize: MainAxisSize.min,
                                  children: [
                                    Text(
                                      widget.Peer.Name,
                                      maxLines: 1,
                                      overflow: TextOverflow.ellipsis,
                                      style: const TextStyle(
                                        fontSize: 22,
                                        fontWeight: FontWeight.w700,
                                        color: Colors.white,
                                        letterSpacing: -0.3,
                                      ),
                                    ),
                                    const SizedBox(height: 3),
                                    Text(
                                      HeroSubtitle,
                                      maxLines: 1,
                                      overflow: TextOverflow.ellipsis,
                                      style: TextStyle(
                                        fontSize: 12.5,
                                        color: Colors.white.withValues(
                                          alpha: 0.82,
                                        ),
                                      ),
                                    ),
                                  ],
                                ),
                              ),
                            ],
                          ),
                        ),
                      ),

                      // 主按钮 + 精简快捷模式区（独立实底贴合在壁纸正下方，避免底色渗入壁纸圆角）
                      ColoredBox(
                        color: Surface,
                        child: Padding(
                          padding: const EdgeInsets.fromLTRB(16, 15, 16, 16),
                          child: Column(
                            crossAxisAlignment: CrossAxisAlignment.stretch,
                            children: [
                              SizedBox(
                                height: 46,
                                child: FilledButton.icon(
                                  style: FilledButton.styleFrom(
                                    backgroundColor: Accent,
                                    foregroundColor: Colors.white,
                                    shape: RoundedRectangleBorder(
                                      borderRadius: BorderRadius.circular(14),
                                    ),
                                  ),
                                  onPressed: () {
                                    HapticCue.Confirm();
                                    _Dismiss();
                                    widget.OnOpenMode('桌面');
                                  },
                                  icon: const Icon(
                                    Icons.play_arrow_rounded,
                                    size: 20,
                                  ),
                                  label: const Text(
                                    '进入远程桌面',
                                    style: TextStyle(
                                      fontSize: 15.5,
                                      fontWeight: FontWeight.w600,
                                    ),
                                  ),
                                ),
                              ),
                              const SizedBox(height: 10),
                              Row(
                                children: [
                                  Expanded(
                                    child: _CompactModeChip(
                                      Glyph: ColorOsGlyph.Desktop,
                                      Label: '无线副屏',
                                      Bg: Subtle,
                                      Ink: Ink,
                                      Accent: Accent,
                                      OnTap: () {
                                        HapticCue.Confirm();
                                        _Dismiss();
                                        widget.OnOpenMode('副屏');
                                      },
                                    ),
                                  ),
                                  const SizedBox(width: 8),
                                  Expanded(
                                    child: _CompactModeChip(
                                      Glyph: ColorOsGlyph.Terminal,
                                      Label: '终端',
                                      Bg: Subtle,
                                      Ink: Ink,
                                      Accent: Accent,
                                      OnTap: () {
                                        _Dismiss();
                                        widget.OnOpenMode('终端');
                                      },
                                    ),
                                  ),
                                  const SizedBox(width: 8),
                                  Expanded(
                                    child: _CompactModeChip(
                                      Glyph: ColorOsGlyph.Files,
                                      Label: '文件',
                                      Bg: Subtle,
                                      Ink: Ink,
                                      Accent: Accent,
                                      OnTap: () {
                                        _Dismiss();
                                        widget.OnOpenMode('文件');
                                      },
                                    ),
                                  ),
                                  const SizedBox(width: 8),
                                  Expanded(
                                    child: _CompactModeChip(
                                      Glyph: ColorOsGlyph.Desktop,
                                      Label: '只看',
                                      Bg: Subtle,
                                      Ink: Ink,
                                      Accent: Accent,
                                      OnTap: () {
                                        _Dismiss();
                                        widget.OnOpenMode('只看');
                                      },
                                    ),
                                  ),
                                ],
                              ),
                            ],
                          ),
                        ),
                      ),
                    ],
                  ),
                ),
              ),
              const SizedBox(height: 14),

              // 仅保留最核心的 2 条必要连接信息
              LuminousGlassCard(
                Radius: 22,
                Padding: EdgeInsets.zero,
                Margin: EdgeInsets.zero,
                Child: Column(
                  children: [
                    _InfoLine(
                      Label: '连接地址',
                      Value: widget.Peer.Address,
                      Ink: Ink,
                      Muted: Muted,
                    ),
                    Divider(
                      height: 0.5,
                      thickness: 0.5,
                      indent: 16,
                      color: Hairline,
                    ),
                    _InfoLine(
                      Label: '连接方式',
                      Value: widget.Peer.Relay != null
                          ? '局域网直连 · 可中继'
                          : '局域网免中继直连',
                      Ink: Ink,
                      Muted: Muted,
                    ),
                  ],
                ),
              ),
              const SizedBox(height: 12),

              // 次要信息（硬件配置、证书指纹、备注分组）默认折叠收纳，点击平滑展开
              LuminousGlassCard(
                Radius: 22,
                Padding: EdgeInsets.zero,
                Margin: EdgeInsets.zero,
                Child: Column(
                  children: [
                    InkWell(
                      borderRadius: BorderRadius.circular(22),
                      onTap: () {
                        HapticCue.Detent();
                        setState(() => _DetailsExpanded = !_DetailsExpanded);
                      },
                      child: Padding(
                        padding: const EdgeInsets.symmetric(
                          horizontal: 16,
                          vertical: 14,
                        ),
                        child: Row(
                          children: [
                            Text(
                              '更多设备信息',
                              style: TextStyle(
                                fontSize: 14.5,
                                fontWeight: FontWeight.w500,
                                color: Ink,
                              ),
                            ),
                            const Spacer(),
                            if (_LoadingSpecs)
                              SizedBox(
                                width: 13,
                                height: 13,
                                child: CircularProgressIndicator(
                                  strokeWidth: 1.8,
                                  color: Accent,
                                ),
                              )
                            else
                              Text(
                                _DetailsExpanded ? '收起' : '硬件与指纹',
                                style: TextStyle(fontSize: 12.5, color: Muted),
                              ),
                            const SizedBox(width: 6),
                            AnimatedRotation(
                              turns: _DetailsExpanded ? 0.25 : 0.0,
                              duration: const Duration(milliseconds: 200),
                              curve: Curves.easeOutCubic,
                              child: ColorOsIcon(
                                ColorOsGlyph.ChevronRight,
                                ColorValue: Muted,
                                Size: 15,
                                Filled: false,
                              ),
                            ),
                          ],
                        ),
                      ),
                    ),
                    AnimatedSize(
                      duration: const Duration(milliseconds: 220),
                      curve: Curves.easeOutCubic,
                      alignment: Alignment.topCenter,
                      child: !_DetailsExpanded
                          ? const SizedBox.shrink()
                          : Column(
                              children: [
                                Divider(
                                  height: 0.5,
                                  thickness: 0.5,
                                  indent: 16,
                                  color: Hairline,
                                ),
                                if (SpecRows.isNotEmpty)
                                  for (var I = 0; I < SpecRows.length; ++I) ...[
                                    if (I > 0)
                                      Divider(
                                        height: 0.5,
                                        thickness: 0.5,
                                        indent: 16,
                                        color: Hairline,
                                      ),
                                    _SpecLine(
                                      Label: SpecRows[I].$1,
                                      Value: SpecRows[I].$2,
                                      Ink: Ink,
                                      Muted: Muted,
                                    ),
                                  ]
                                else
                                  Padding(
                                    padding: const EdgeInsets.symmetric(
                                      horizontal: 16,
                                      vertical: 13,
                                    ),
                                    child: Row(
                                      children: [
                                        Expanded(
                                          child: Text(
                                            _Online
                                                ? '暂未读取到硬件信息'
                                                : '设备在线后自动同步硬件规格',
                                            style: TextStyle(
                                              fontSize: 13,
                                              color: Muted,
                                            ),
                                          ),
                                        ),
                                        if (widget.OnRefreshSpecs != null &&
                                            _Online)
                                          TextButton(
                                            onPressed: () => _RefreshSpecs(),
                                            child: const Text('刷新'),
                                          ),
                                      ],
                                    ),
                                  ),
                                Divider(
                                  height: 0.5,
                                  thickness: 0.5,
                                  indent: 16,
                                  color: Hairline,
                                ),
                                InkWell(
                                  onTap: _CopyFingerprint,
                                  child: Padding(
                                    padding: const EdgeInsets.symmetric(
                                      horizontal: 16,
                                      vertical: 13,
                                    ),
                                    child: Row(
                                      children: [
                                        Text(
                                          '设备指纹',
                                          style: TextStyle(
                                            fontSize: 14,
                                            color: Ink,
                                          ),
                                        ),
                                        const Spacer(),
                                        Text(
                                          '${widget.Peer.Fingerprint.substring(0, 10)}…',
                                          style: TextStyle(
                                            fontFamily: 'monospace',
                                            fontSize: 12.5,
                                            color: Muted,
                                          ),
                                        ),
                                        const SizedBox(width: 8),
                                        Text(
                                          _Copied ? '已复制' : '复制',
                                          style: TextStyle(
                                            fontSize: 12.5,
                                            fontWeight: FontWeight.w600,
                                            color: _Copied ? Green : Accent,
                                          ),
                                        ),
                                      ],
                                    ),
                                  ),
                                ),
                                if (NoteParts.isNotEmpty) ...[
                                  Divider(
                                    height: 0.5,
                                    thickness: 0.5,
                                    indent: 16,
                                    color: Hairline,
                                  ),
                                  _InfoLine(
                                    Label: '备注分组',
                                    Value: NoteParts.join(' · '),
                                    Ink: Ink,
                                    Muted: Muted,
                                  ),
                                ],
                              ],
                            ),
                    ),
                  ],
                ),
              ),
            ],
          );

    if (widget.Embedded) {
      return Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Padding(
            padding: const EdgeInsets.fromLTRB(20, 14, 12, 8),
            child: Row(
              children: [
                Text(
                  '设备详情',
                  style: TextStyle(
                    fontSize: 18,
                    fontWeight: FontWeight.w700,
                    color: Ink,
                    letterSpacing: -0.2,
                  ),
                ),
                const Spacer(),
                IconButton(
                  tooltip: '更多操作',
                  onPressed: _ShowMoreSheet,
                  icon: Icon(Icons.more_horiz_rounded, color: Ink, size: 21),
                ),
                IconButton(
                  tooltip: '关闭',
                  onPressed: _Dismiss,
                  icon: Icon(Icons.close_rounded, color: Muted, size: 21),
                ),
              ],
            ),
          ),
          Expanded(child: ContentList),
        ],
      );
    }

    return ColorOsBackdrop(
      Child: Scaffold(
        backgroundColor: Colors.transparent,
        appBar: AppBar(
          leading: Padding(
            padding: const EdgeInsets.all(8),
            child: GlassCircleAction(
              Glyph: ColorOsGlyph.Back,
              TooltipText: '返回',
              OnPressed: _Dismiss,
            ),
          ),
          centerTitle: true,
          title: const Text('设备详情'),
          actions: [
            Padding(
              padding: const EdgeInsets.only(right: 10),
              child: IconButton(
                tooltip: '更多操作',
                onPressed: _ShowMoreSheet,
                icon: Icon(Icons.more_horiz_rounded, color: Ink, size: 22),
              ),
            ),
          ],
        ),
        body: SafeArea(
          child: Center(
            child: ConstrainedBox(
              constraints: const BoxConstraints(maxWidth: 640),
              child: ContentList,
            ),
          ),
        ),
      ),
    );
  }
}

class _CompactModeChip extends StatelessWidget {
  const _CompactModeChip({
    required this.Glyph,
    required this.Label,
    required this.Bg,
    required this.Ink,
    required this.Accent,
    required this.OnTap,
  });

  final ColorOsGlyph Glyph;
  final String Label;
  final Color Bg;
  final Color Ink;
  final Color Accent;
  final VoidCallback OnTap;

  @override
  Widget build(BuildContext Context) => SpringPressable(
    OnTap: OnTap,
    PressedScale: 0.96,
    BorderRadiusValue: 12,
    Child: Container(
      height: 38,
      decoration: BoxDecoration(
        color: Bg,
        borderRadius: BorderRadius.circular(12),
      ),
      child: Row(
        mainAxisAlignment: MainAxisAlignment.center,
        children: [
          ColorOsIcon(Glyph, ColorValue: Accent, Size: 15),
          const SizedBox(width: 5),
          Text(
            Label,
            style: TextStyle(
              fontSize: 13,
              fontWeight: FontWeight.w500,
              color: Ink,
            ),
          ),
        ],
      ),
    ),
  );
}

class _SpecLine extends StatelessWidget {
  const _SpecLine({
    required this.Label,
    required this.Value,
    required this.Ink,
    required this.Muted,
  });

  final String Label;
  final String Value;
  final Color Ink;
  final Color Muted;

  @override
  Widget build(BuildContext Context) => Padding(
    padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 12),
    child: Row(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        SizedBox(
          width: 68,
          child: Text(Label, style: TextStyle(fontSize: 13.5, color: Ink)),
        ),
        const SizedBox(width: 12),
        Expanded(
          child: Text(
            Value,
            textAlign: TextAlign.right,
            maxLines: 2,
            overflow: TextOverflow.ellipsis,
            style: TextStyle(
              fontSize: 13,
              height: 1.35,
              color: Muted,
              fontFeatures: const [FontFeature.tabularFigures()],
            ),
          ),
        ),
      ],
    ),
  );
}

class _InfoLine extends StatelessWidget {
  const _InfoLine({
    required this.Label,
    required this.Value,
    required this.Ink,
    required this.Muted,
  });

  final String Label;
  final String Value;
  final Color Ink;
  final Color Muted;

  @override
  Widget build(BuildContext Context) => Padding(
    padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 14),
    child: Row(
      children: [
        Text(Label, style: TextStyle(fontSize: 14.5, color: Ink)),
        const SizedBox(width: 12),
        Expanded(
          child: Text(
            Value,
            textAlign: TextAlign.right,
            maxLines: 1,
            overflow: TextOverflow.ellipsis,
            style: TextStyle(
              fontSize: 13.5,
              color: Muted,
              fontFeatures: const [FontFeature.tabularFigures()],
            ),
          ),
        ),
      ],
    ),
  );
}
