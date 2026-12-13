import 'dart:async';
import 'dart:convert';

import 'package:flutter/foundation.dart';
import 'package:material_ui/material_ui.dart';
import 'package:nsd_platform_interface/nsd_platform_interface.dart';

import 'coloros_icons.dart';
import 'coloros_style.dart';
import 'udp_lan_discovery.dart';

/// 局域网附近设备发现组件（设计 A）：
/// 彻底告别笨重白底大长条，采用与「可控设备」同源的分组标题 + 2~3 列画廊卡片网格；无新设备时自动隐身收起。
class NearbyDevices extends StatefulWidget {
  const NearbyDevices(
    this.OnSelect, {
    super.key,
    this.LocalAccountTag = '',
    this.PairedFingerprints = const {},
    this.OnSelectLanHost,
    this.OnHostsChanged,
    this.IsGrid = false,
    this.HasPairedDevices = false,
    this.ScanTrigger,
  });

  final ValueChanged<String?> OnSelect;
  final String LocalAccountTag;
  final Set<String> PairedFingerprints;
  final ValueChanged<DiscoveredLanHost>? OnSelectLanHost;
  final ValueChanged<List<DiscoveredLanHost>>? OnHostsChanged;
  final bool IsGrid;
  final bool HasPairedDevices;
  final ValueListenable<int>? ScanTrigger;

  @override
  State<NearbyDevices> createState() => _NearbyDevicesState();
}

class _NearbyDevicesState extends State<NearbyDevices>
    with WidgetsBindingObserver {
  Discovery? _Discovery;
  final _Udp = UdpLanDiscovery();
  StreamSubscription<List<DiscoveredLanHost>>? _UdpSub;
  List<DiscoveredLanHost> _UdpHosts = const [];
  bool _Searching = false;
  bool _UdpActive = false;
  int _Generation = 0;
  String? _Issue;
  final _Nsd = NsdPlatformInterface.instance;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _UdpSub = _Udp.StreamHosts.listen((Hosts) {
      widget.OnHostsChanged?.call(Hosts);
      if (mounted) setState(() => _UdpHosts = Hosts);
    });
    widget.ScanTrigger?.addListener(_OnExternalScan);
    // 启动即开启轻量 UDP 45863 局域网自动发现，无需手动点扫描即可看到同账号主机
    unawaited(_StartUdpOnly());
  }

  void _OnExternalScan() {
    unawaited(_Start());
  }

  @override
  void didUpdateWidget(NearbyDevices Old) {
    super.didUpdateWidget(Old);
    if (Old.ScanTrigger != widget.ScanTrigger) {
      Old.ScanTrigger?.removeListener(_OnExternalScan);
      widget.ScanTrigger?.addListener(_OnExternalScan);
    }
  }

  Future<void> _StartUdpOnly() async {
    if (_UdpActive) {
      _Udp.TriggerProbe();
      return;
    }
    _UdpActive = true;
    await _Udp.Start();
  }

  Future<void> _Start() async {
    if (_Searching || _Discovery != null) {
      _Udp.TriggerProbe();
      return;
    }
    final Generation = ++_Generation;
    setState(() {
      _Searching = true;
      _Issue = null;
    });
    await _StartUdpOnly();
    _Udp.TriggerProbe();
    try {
      final Result = await _Nsd.startDiscovery(
        '_lanremote._tcp',
        ipLookupType: IpLookupType.v4,
      );
      if (!mounted || _Generation != Generation) {
        await _Nsd.stopDiscovery(Result);
        return;
      }
      _Discovery = Result..addListener(_Changed);
    } catch (_) {
      if (mounted && _Generation == Generation) {
        _Issue = 'mDNS 发现受限，已自动回落为 UDP 45863 局域网广播发现。';
      }
    } finally {
      if (mounted && _Generation == Generation) {
        setState(() => _Searching = false);
      }
    }
  }

  void _Changed() {
    if (mounted) setState(() {});
  }

  void _Stop() {
    ++_Generation;
    _Searching = false;
    final Result = _Discovery;
    _Discovery = null;
    if (Result != null) {
      Result.removeListener(_Changed);
      unawaited(_Nsd.stopDiscovery(Result).catchError((Object _) {}));
    }
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState State) {
    if (State == AppLifecycleState.paused) {
      _Stop();
      _Udp.Stop();
      _UdpActive = false;
      _Changed();
    } else if (State == AppLifecycleState.resumed) {
      unawaited(_StartUdpOnly());
    }
  }

  @override
  void dispose() {
    widget.ScanTrigger?.removeListener(_OnExternalScan);
    WidgetsBinding.instance.removeObserver(this);
    _Stop();
    unawaited(_UdpSub?.cancel());
    _Udp.Dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) {
    final NsdServices = _Discovery?.services ?? <Service>[];
    final SeenEndpoints = <String>{};
    final UnpairedUdp = <DiscoveredLanHost>[];
    for (final H in _UdpHosts) {
      if (widget.PairedFingerprints.contains(H.Fingerprint)) continue;
      final Endpoint = '${H.Address.trim().toLowerCase()}:${H.Port}';
      if (Endpoint.isNotEmpty && !SeenEndpoints.add(Endpoint)) continue;
      UnpairedUdp.add(H);
    }
    final SeenIds = <String>{
      for (final H in _UdpHosts) H.Fingerprint,
      ...widget.PairedFingerprints,
    };
    final UnpairedNsd = <Service>[];
    for (final S in NsdServices) {
      final Id = (_Field(S, 'id') ?? '').toLowerCase();
      if (SeenIds.contains(Id)) continue;
      final Addr = (S.addresses?.firstOrNull?.address ?? S.host ?? '')
          .trim()
          .toLowerCase();
      final Endpoint = Addr.isNotEmpty && (S.port ?? 0) > 0
          ? '$Addr:${S.port}'
          : '';
      if (Endpoint.isNotEmpty && !SeenEndpoints.add(Endpoint)) continue;
      UnpairedNsd.add(S);
    }

    final TotalUnpaired = UnpairedUdp.length + UnpairedNsd.length;
    final Scanning = _Searching || _Discovery != null;
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Mint = ColorOsPalette.AccentMint(Dark);
    final Surface = ColorOsPalette.Surface(Dark);
    final Subtle = ColorOsPalette.SurfaceSubtle(Dark);
    final Ink = ColorOsPalette.Ink(Dark);
    final Muted = ColorOsPalette.Muted(Dark);

    // 设计 A + 无新设备自动隐身：已有配对设备且当前没有未配对新电脑时，不占用画布面积
    if (TotalUnpaired == 0) {
      if (widget.HasPairedDevices && !Scanning && _Issue == null) {
        return const SizedBox.shrink();
      }
      return Padding(
        padding: const EdgeInsets.only(top: 4),
        child: Row(
          mainAxisAlignment: widget.HasPairedDevices
              ? MainAxisAlignment.start
              : MainAxisAlignment.center,
          children: [
            Container(
              width: 6.5,
              height: 6.5,
              decoration: BoxDecoration(
                shape: BoxShape.circle,
                color: Scanning ? Accent : Muted.withValues(alpha: 0.55),
              ),
            ),
            const SizedBox(width: 7),
            Flexible(
              child: Text(
                _Issue ??
                    (Scanning
                        ? '正在扫描同局域网新电脑…'
                        : '同局域网设备将自动出现在此处'),
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: TextStyle(fontSize: 12.5, color: Muted),
              ),
            ),
            const SizedBox(width: 8),
            GestureDetector(
              onTap: _Searching
                  ? null
                  : (Scanning ? () => setState(_Stop) : _Start),
              child: Text(
                Scanning ? '停止' : '扫描',
                style: TextStyle(
                  fontSize: 12.5,
                  fontWeight: FontWeight.w600,
                  color: Accent,
                ),
              ),
            ),
          ],
        ),
      );
    }

    final HasDirect = UnpairedUdp.any(
      (H) => H.CanDirectConnect(widget.LocalAccountTag),
    );

    final Cards = <Widget>[
      for (final Host in UnpairedUdp)
        _BuildUdpHostCard(
          Context,
          Host: Host,
          Dark: Dark,
          Accent: Accent,
          Mint: Mint,
          Surface: Surface,
          Subtle: Subtle,
          Ink: Ink,
          Muted: Muted,
        ),
      for (final ServiceEntry in UnpairedNsd)
        _BuildNsdHostCard(
          Context,
          Entry: ServiceEntry,
          Dark: Dark,
          Accent: Accent,
          Surface: Surface,
          Subtle: Subtle,
          Ink: Ink,
          Muted: Muted,
        ),
    ];

    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        // 与「在线设备 / 离线设备」完全同源的轻量分组标题行 + 紧凑扫描胶囊
        Padding(
          padding: const EdgeInsets.fromLTRB(4, 4, 2, 10),
          child: Row(
            children: [
              Container(
                width: 6.5,
                height: 6.5,
                decoration: BoxDecoration(
                  shape: BoxShape.circle,
                  color: HasDirect ? Mint : Accent,
                ),
              ),
              const SizedBox(width: 6),
              Text(
                '局域网发现 $TotalUnpaired',
                style: TextStyle(
                  fontSize: 13.5,
                  fontWeight: FontWeight.w600,
                  color: Muted,
                  fontFeatures: const [FontFeature.tabularFigures()],
                ),
              ),
              const Spacer(),
              SpringPressable(
                OnTap: _Searching
                    ? null
                    : (Scanning ? () => setState(_Stop) : _Start),
                PressedScale: 0.93,
                BorderRadiusValue: 999,
                Child: Container(
                  padding: const EdgeInsets.symmetric(
                    horizontal: 10.5,
                    vertical: 5,
                  ),
                  decoration: BoxDecoration(
                    color: Surface.withValues(alpha: Dark ? 0.84 : 0.90),
                    borderRadius: BorderRadius.circular(999),
                    border: Border.all(
                      color: Dark
                          ? Colors.white.withValues(alpha: 0.08)
                          : Colors.black.withValues(alpha: 0.055),
                      width: 0.7,
                    ),
                  ),
                  child: Row(
                    mainAxisSize: MainAxisSize.min,
                    children: [
                      AnimatedRotation(
                        turns: Scanning ? 1.0 : 0.0,
                        duration: const Duration(milliseconds: 600),
                        curve: Curves.easeInOutCubic,
                        child: Icon(
                          Icons.refresh_rounded,
                          color: Scanning ? Accent : Muted,
                          size: 14.5,
                        ),
                      ),
                      const SizedBox(width: 4),
                      Text(
                        Scanning ? '停止' : '刷新',
                        style: TextStyle(
                          fontSize: 12,
                          fontWeight: FontWeight.w600,
                          color: Scanning ? Accent : Muted,
                        ),
                      ),
                    ],
                  ),
                ),
              ),
            ],
          ),
        ),
        if (widget.IsGrid)
          LayoutBuilder(
            builder: (Context, Constraints) {
              final Columns = Constraints.maxWidth >= 900 ? 3 : 2;
              const Gap = 16.0;
              final Rows = (Cards.length + Columns - 1) ~/ Columns;
              return Column(
                children: [
                  for (var R = 0; R < Rows; ++R) ...[
                    if (R > 0) const SizedBox(height: Gap),
                    Row(
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        for (var C = 0; C < Columns; ++C) ...[
                          if (C > 0) const SizedBox(width: Gap),
                          Expanded(
                            child: (R * Columns + C) < Cards.length
                                ? Cards[R * Columns + C]
                                : const SizedBox.shrink(),
                          ),
                        ],
                      ],
                    ),
                  ],
                ],
              );
            },
          )
        else
          Column(
            children: [
              for (var I = 0; I < Cards.length; ++I) ...[
                if (I > 0) const SizedBox(height: 10),
                Cards[I],
              ],
            ],
          ),
      ],
    );
  }

  Widget _BuildUdpHostCard(
    BuildContext Context, {
    required DiscoveredLanHost Host,
    required bool Dark,
    required Color Accent,
    required Color Mint,
    required Color Surface,
    required Color Subtle,
    required Color Ink,
    required Color Muted,
  }) {
    final SameAccount = Host.MatchesAccount(widget.LocalAccountTag);
    final CanDirect = SameAccount || Host.TrustedLanDirect;
    final StatusLabel = SameAccount
        ? '同账号免批准'
        : Host.TrustedLanDirect
            ? '可信局域网免批准'
            : '需同账号或配对';

    return SpringPressable(
      OnTap: () {
        if (widget.OnSelectLanHost != null) {
          widget.OnSelectLanHost!(Host);
        } else {
          widget.OnSelect(Host.Fingerprint);
        }
      },
      PressedScale: 0.985,
      BorderRadiusValue: 20,
      Child: Container(
        padding: const EdgeInsets.fromLTRB(15, 14, 13, 14),
        decoration: BoxDecoration(
          color: Surface,
          borderRadius: BorderRadius.circular(20),
          border: Border.all(
            color: CanDirect
                ? Mint.withValues(alpha: Dark ? 0.30 : 0.24)
                : (Dark
                      ? Colors.white.withValues(alpha: 0.07)
                      : Colors.black.withValues(alpha: 0.05)),
            width: CanDirect ? 0.9 : 0.7,
          ),
          boxShadow: [
            BoxShadow(
              color: Colors.black.withValues(alpha: Dark ? 0.20 : 0.042),
              blurRadius: 16,
              spreadRadius: -3,
              offset: const Offset(0, 6),
            ),
          ],
        ),
        child: Row(
          children: [
            Container(
              width: 42,
              height: 42,
              decoration: BoxDecoration(
                color: (CanDirect ? Mint : Accent).withValues(
                  alpha: Dark ? 0.18 : 0.10,
                ),
                borderRadius: BorderRadius.circular(13),
              ),
              child: Center(
                child: ColorOsIcon(
                  CanDirect ? ColorOsGlyph.TeamShield : ColorOsGlyph.Desktop,
                  ColorValue: CanDirect ? Mint : Accent,
                  Size: 20,
                ),
              ),
            ),
            const SizedBox(width: 12),
            Expanded(
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                mainAxisSize: MainAxisSize.min,
                children: [
                  Text(
                    Host.Name,
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: TextStyle(
                      fontSize: 15,
                      fontWeight: FontWeight.w600,
                      color: Ink,
                    ),
                  ),
                  const SizedBox(height: 3.5),
                  Row(
                    children: [
                      Flexible(
                        child: Text(
                          '${Host.Address} · $StatusLabel',
                          maxLines: 1,
                          overflow: TextOverflow.ellipsis,
                          style: TextStyle(
                            fontSize: 12,
                            color: CanDirect ? Mint : Muted,
                            fontWeight:
                                CanDirect ? FontWeight.w500 : FontWeight.w400,
                            fontFeatures: const [FontFeature.tabularFigures()],
                          ),
                        ),
                      ),
                    ],
                  ),
                ],
              ),
            ),
            const SizedBox(width: 10),
            Container(
              padding: const EdgeInsets.symmetric(horizontal: 13, vertical: 6.5),
              decoration: BoxDecoration(
                color: CanDirect
                    ? Mint
                    : Subtle,
                borderRadius: BorderRadius.circular(999),
              ),
              child: Text(
                CanDirect ? '直连' : '连接',
                style: TextStyle(
                  fontSize: 12,
                  fontWeight: FontWeight.w600,
                  color: CanDirect ? Colors.white : Ink,
                ),
              ),
            ),
          ],
        ),
      ),
    );
  }

  Widget _BuildNsdHostCard(
    BuildContext Context, {
    required Service Entry,
    required bool Dark,
    required Color Accent,
    required Color Surface,
    required Color Subtle,
    required Color Ink,
    required Color Muted,
  }) => SpringPressable(
    OnTap: () => widget.OnSelect(_Field(Entry, 'id')?.toLowerCase()),
    PressedScale: 0.985,
    BorderRadiusValue: 20,
    Child: Container(
      padding: const EdgeInsets.fromLTRB(15, 14, 13, 14),
      decoration: BoxDecoration(
        color: Surface,
        borderRadius: BorderRadius.circular(20),
        border: Border.all(
          color: Dark
              ? Colors.white.withValues(alpha: 0.07)
              : Colors.black.withValues(alpha: 0.05),
          width: 0.7,
        ),
        boxShadow: [
          BoxShadow(
            color: Colors.black.withValues(alpha: Dark ? 0.20 : 0.042),
            blurRadius: 16,
            spreadRadius: -3,
            offset: const Offset(0, 6),
          ),
        ],
      ),
      child: Row(
        children: [
          Container(
            width: 42,
            height: 42,
            decoration: BoxDecoration(
              color: Accent.withValues(alpha: Dark ? 0.18 : 0.10),
              borderRadius: BorderRadius.circular(13),
            ),
            child: Center(
              child: ColorOsIcon(
                ColorOsGlyph.Desktop,
                ColorValue: Accent,
                Size: 20,
              ),
            ),
          ),
          const SizedBox(width: 12),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              mainAxisSize: MainAxisSize.min,
              children: [
                Text(
                  _Field(Entry, 'name') ?? Entry.name ?? '电脑',
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(
                    fontSize: 15,
                    fontWeight: FontWeight.w600,
                    color: Ink,
                  ),
                ),
                const SizedBox(height: 3.5),
                Text(
                  Entry.addresses?.firstOrNull?.address ?? '正在解析地址',
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(fontSize: 12, color: Muted),
                ),
              ],
            ),
          ),
          const SizedBox(width: 10),
          Container(
            padding: const EdgeInsets.symmetric(horizontal: 13, vertical: 6.5),
            decoration: BoxDecoration(
              color: Subtle,
              borderRadius: BorderRadius.circular(999),
            ),
            child: Text(
              '连接',
              style: TextStyle(
                fontSize: 12,
                fontWeight: FontWeight.w600,
                color: Ink,
              ),
            ),
          ),
        ],
      ),
    ),
  );

  String? _Field(Service Entry, String Key) {
    final Bytes = Entry.txt?[Key];
    if (Bytes == null || Bytes.isEmpty || Bytes.length > 96) return null;
    final TextValue = utf8.decode(Bytes, allowMalformed: true);
    return TextValue.replaceAll(
      RegExp(r'[\x00-\x1f\x7f-\x9f\u2028-\u202e\u2066-\u2069]'),
      '',
    );
  }
}
