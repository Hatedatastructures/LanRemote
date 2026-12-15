import 'dart:async';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import '../coloros_icons.dart';
import '../coloros_style.dart';
import '../device_directory.dart';
import '../mobile_pairing.dart';
import '../native_bridges.dart';

part 'device_actions_panel.dart';
part 'device_hero_header.dart';
part 'device_specs_section.dart';

/// 克制简洁的「设备详情」页（对齐 UU 远程结构）：
/// 顶部大壁纸设备主块 + 立即远控与常用模式 + 仅保留必要连接信息，硬件规格与指纹默认折叠按需展开。
class DeviceDetailPage extends StatefulWidget {
  const DeviceDetailPage({
    super.key,
    required this.Peer,
    required this.Labels,
    required this.Online,
    this.StatusRevision,
    this.ReadStatus,
    this.ReadThumbnail,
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
  final String Function()? ReadStatus;
  final Uint8List? Function()? ReadThumbnail;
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
    if (Next == _Online) setState(() {});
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
          _Online = widget.ReadOnline?.call() ?? true;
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

  Future<void> _ShowMoreSheet() => _ShowDeviceMoreSheet(
    Context: context,
    Labels: _Labels,
    OnWake: widget.OnWake,
    OnEdit: _Edit,
    OnRemove: _Remove,
  );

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

    final Hero = DecoratedBox(
      decoration: BoxDecoration(
        borderRadius: BorderRadius.circular(24),
        boxShadow: [
          BoxShadow(
            color: Colors.black.withValues(alpha: Dark ? 0.30 : 0.065),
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
            _DeviceHeroHeader(
              PeerName: widget.Peer.Name,
              HeroSubtitle: HeroSubtitle,
              Online: _Online,
              Dark: Dark,
              Status: widget.ReadStatus?.call() ?? (_Online ? '在线' : '离线'),
              Thumbnail: widget.ReadThumbnail == null
                  ? widget.Thumbnail
                  : widget.ReadThumbnail!(),
              OnTapPreview: !_Online
                  ? null
                  : () {
                      HapticCue.Confirm();
                      _Dismiss();
                      widget.OnOpenMode('桌面');
                    },
            ),
            _DeviceActionsPanel(
              Surface: Surface,
              Subtle: Subtle,
              Ink: Ink,
              Accent: Accent,
              OnOpenMode: (Mode) {
                _Dismiss();
                widget.OnOpenMode(Mode);
              },
            ),
          ],
        ),
      ),
    );
    final Info = <Widget>[
      _DeviceConnectionCard(
        Peer: widget.Peer,
        Ink: Ink,
        Muted: Muted,
        Hairline: Hairline,
      ),
      const SizedBox(height: 12),
      _DeviceSpecsSection(
        Peer: widget.Peer,
        Online: _Online,
        DetailsExpanded: _DetailsExpanded,
        LoadingSpecs: _LoadingSpecs,
        Copied: _Copied,
        SpecRows: SpecRows,
        NoteParts: NoteParts,
        Ink: Ink,
        Muted: Muted,
        Accent: Accent,
        Green: Green,
        Hairline: Hairline,
        OnToggleExpand: () {
          HapticCue.Detent();
          setState(() => _DetailsExpanded = !_DetailsExpanded);
        },
        OnRefreshSpecs: widget.OnRefreshSpecs != null
            ? () => _RefreshSpecs()
            : null,
        OnCopyFingerprint: _CopyFingerprint,
      ),
    ];
    final Window = MediaQuery.sizeOf(Context);
    final Compact =
        !widget.Embedded && Window.width >= 600 && Window.height < 460;
    final ContentList = ListView(
      padding: EdgeInsets.fromLTRB(
        16,
        widget.Embedded ? 4 : 6,
        16,
        widget.Embedded ? 20 : 28,
      ),
      children: [
        if (Compact)
          Row(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              Expanded(child: Hero),
              const SizedBox(width: 14),
              Expanded(child: Column(children: Info)),
            ],
          )
        else ...[
          Hero,
          const SizedBox(height: 14),
          ...Info,
        ],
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
              constraints: BoxConstraints(maxWidth: Compact ? 920 : 640),
              child: ContentList,
            ),
          ),
        ),
      ),
    );
  }
}
