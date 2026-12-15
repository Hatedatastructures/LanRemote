part of 'mobile_home.dart';

extension _HomeDevicesTab on _MobileHomeState {
  // ================= TAB 1：我的设备（手机横向分栏卡片 / 平板方案 A 大壁纸多列画廊） =================
  Widget _DevicesTab(
    BuildContext Context, {
    bool IsGrid = false,
    bool IsWide = false,
    bool CompactLandscape = false,
  }) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Surface = ColorOsPalette.Surface(Dark);
    final Muted = ColorOsPalette.Muted(Dark);
    final Ink = ColorOsPalette.Ink(Dark);
    final Window = MediaQuery.of(Context);
    final InlineSearch =
        (IsWide && Window.textScaler.scale(16) <= 22) ||
        (CompactLandscape &&
            Window.size.width - Window.padding.horizontal >= 580 &&
            Window.textScaler.scale(16) <= 20);
    final HorizontalPad = IsWide ? 28.0 : (IsGrid ? 22.0 : 16.0);
    final BottomPad = CompactLandscape ? 8.0 : (IsWide ? 36.0 : 112.0);

    final Filtered = _Devices.where(
      (Peer) => _Directory.For(
        Peer,
      ).Matches(_Query, Peer, _Directory.DisplayStatus(Peer.Fingerprint)),
    ).toList();
    // In a grid, keep non-online devices together. Each card retains its exact status.
    final Grouped = IsGrid || CompactLandscape;
    final ShowSearch = _Devices.length >= 4 || _Query.isNotEmpty;

    final EmptyHero = Container(
      padding: EdgeInsets.symmetric(
        horizontal: IsGrid ? 32 : 24,
        vertical: IsGrid ? 40 : 34,
      ),
      decoration: BoxDecoration(
        color: Surface,
        borderRadius: BorderRadius.circular(22),
        border: Border.all(
          color: Dark
              ? Colors.white.withValues(alpha: 0.06)
              : Colors.black.withValues(alpha: 0.04),
          width: 0.7,
        ),
        boxShadow: [
          BoxShadow(
            color: Colors.black.withValues(alpha: Dark ? 0.20 : 0.04),
            blurRadius: 20,
            spreadRadius: -4,
            offset: const Offset(0, 8),
          ),
        ],
      ),
      child: Column(
        children: [
          Container(
            width: 58,
            height: 58,
            decoration: BoxDecoration(
              color: Accent.withValues(alpha: 0.12),
              borderRadius: BorderRadius.circular(18),
            ),
            child: Icon(Icons.desktop_windows_rounded, color: Accent, size: 29),
          ),
          const SizedBox(height: 14),
          Text(
            _Query.isEmpty ? '暂无已配对电脑' : '没有匹配的设备',
            style: TextStyle(
              fontSize: 16.5,
              fontWeight: FontWeight.w700,
              color: Ink,
            ),
          ),
          const SizedBox(height: 6),
          Text(
            _Query.isEmpty
                ? '扫码输入电脑端添加码，或登录同账号在局域网内自动发现。'
                : '试试其他设备名或 IPv4 地址。',
            textAlign: TextAlign.center,
            style: TextStyle(fontSize: 13.5, color: Muted, height: 1.45),
          ),
          if (_Query.isEmpty) ...[
            const SizedBox(height: 20),
            Row(
              mainAxisSize: MainAxisSize.min,
              children: [
                FilledButton(
                  onPressed: _Busy ? null : _Add,
                  child: const Text('添加电脑'),
                ),
                if (IsGrid) ...[
                  const SizedBox(width: 10),
                  OutlinedButton.icon(
                    onPressed: _Busy ? null : _ScanAndAdd,
                    icon: const Icon(Icons.qr_code_scanner_rounded, size: 17),
                    label: const Text('扫码配对'),
                  ),
                ],
              ],
            ),
          ],
        ],
      ),
    );

    final DiscoverySection = NearbyDevices(
      (Id) => unawaited(_Add(Id)),
      LocalAccountTag: _AccountTag,
      PairedFingerprints: {for (final D in _Devices) D.Fingerprint},
      OnSelectLanHost: (Host) => unawaited(_SelectLanHost(Host)),
      OnHostsChanged: _OnLanHostsChanged,
      IsGrid: IsGrid,
      HasPairedDevices: Filtered.isNotEmpty,
    );

    return SafeArea(
      left: !IsWide,
      bottom: false,
      child: Column(
        children: [
          // 顶栏：大标题 +（平板内联搜索）+ 紧凑添加按钮
          Padding(
            padding: EdgeInsets.fromLTRB(
              HorizontalPad + (IsGrid ? 2 : 4),
              CompactLandscape ? 4 : (IsWide ? 18 : 14),
              HorizontalPad,
              CompactLandscape ? 4 : 10,
            ),
            child: Row(
              children: [
                Expanded(
                  child: Align(
                    alignment: Alignment.centerLeft,
                    child: FittedBox(
                      fit: BoxFit.scaleDown,
                      child: Text(
                        '可控设备',
                        style: TextStyle(
                          fontSize: CompactLandscape ? 22 : (IsWide ? 28 : 26),
                          fontWeight: FontWeight.w700,
                          color: Ink,
                          letterSpacing: -0.4,
                        ),
                      ),
                    ),
                  ),
                ),
                if (InlineSearch && ShowSearch) ...[
                  SizedBox(
                    width: 248,
                    height: 44,
                    child: TextField(
                      controller: _SearchText,
                      onChanged: (V) => _SetState(() => _Query = V.trim()),
                      style: TextStyle(fontSize: 13.5, color: Ink),
                      decoration: InputDecoration(
                        hintText: '搜索设备、地址或负责人',
                        hintStyle: TextStyle(fontSize: 13, color: Muted),
                        prefixIcon: Padding(
                          padding: const EdgeInsets.all(10),
                          child: ColorOsIcon(
                            ColorOsGlyph.Search,
                            ColorValue: Muted,
                            Size: 16,
                          ),
                        ),
                        filled: true,
                        fillColor: Surface.withValues(
                          alpha: Dark ? 0.88 : 0.92,
                        ),
                        contentPadding: const EdgeInsets.symmetric(
                          horizontal: 12,
                          vertical: 8,
                        ),
                        border: OutlineInputBorder(
                          borderRadius: BorderRadius.circular(999),
                          borderSide: BorderSide.none,
                        ),
                        enabledBorder: OutlineInputBorder(
                          borderRadius: BorderRadius.circular(999),
                          borderSide: BorderSide(
                            color: Dark
                                ? Colors.white.withValues(alpha: 0.08)
                                : Colors.black.withValues(alpha: 0.06),
                            width: 0.75,
                          ),
                        ),
                        focusedBorder: OutlineInputBorder(
                          borderRadius: BorderRadius.circular(999),
                          borderSide: BorderSide(color: Accent, width: 1.2),
                        ),
                      ),
                    ),
                  ),
                  const SizedBox(width: 10),
                ],
                SpringPressable(
                  OnTap: _Busy ? null : _Add,
                  PressedScale: 0.95,
                  BorderRadiusValue: 999,
                  Child: Container(
                    padding: EdgeInsets.symmetric(
                      horizontal: IsWide ? 13 : 10.5,
                      vertical: IsWide ? 7.5 : 5.5,
                    ),
                    decoration: BoxDecoration(
                      color: Surface.withValues(alpha: Dark ? 0.90 : 0.94),
                      borderRadius: BorderRadius.circular(999),
                      border: Border.all(
                        color: Dark
                            ? Colors.white.withValues(alpha: 0.08)
                            : Colors.black.withValues(alpha: 0.06),
                        width: 0.75,
                      ),
                      boxShadow: [
                        BoxShadow(
                          color: Colors.black.withValues(
                            alpha: Dark ? 0.16 : 0.035,
                          ),
                          blurRadius: 8,
                          offset: const Offset(0, 2),
                        ),
                      ],
                    ),
                    child: Row(
                      mainAxisSize: MainAxisSize.min,
                      children: [
                        ColorOsIcon(
                          ColorOsGlyph.Add,
                          ColorValue: Accent,
                          Size: IsWide ? 14 : 13,
                          Filled: false,
                        ),
                        const SizedBox(width: 4.5),
                        Text(
                          '添加设备',
                          style: TextStyle(
                            fontSize: IsWide ? 13 : 12,
                            fontWeight: FontWeight.w600,
                            color: Ink,
                          ),
                        ),
                      ],
                    ),
                  ),
                ),
              ],
            ),
          ),

          Expanded(
            child: RefreshIndicator(
              onRefresh: _Refresh,
              child: ListView(
                key: const PageStorageKey('device-scroll'),
                physics: const AlwaysScrollableScrollPhysics(),
                padding: EdgeInsets.fromLTRB(
                  HorizontalPad,
                  4,
                  HorizontalPad,
                  BottomPad,
                ),
                children: [
                  if (_Issue != null) ...[
                    _NoticeBanner(Context, Accent),
                    const SizedBox(height: 10),
                  ],

                  if (!InlineSearch && ShowSearch) ...[
                    TextField(
                      controller: _SearchText,
                      onChanged: (V) => _SetState(() => _Query = V.trim()),
                      decoration: InputDecoration(
                        hintText: '搜索设备、地址或负责人',
                        prefixIcon: Padding(
                          padding: const EdgeInsets.all(13),
                          child: ColorOsIcon(
                            ColorOsGlyph.Search,
                            ColorValue: Muted,
                            Size: 18,
                          ),
                        ),
                        filled: true,
                        fillColor: Surface,
                        contentPadding: const EdgeInsets.symmetric(
                          horizontal: 14,
                          vertical: 12,
                        ),
                        border: OutlineInputBorder(
                          borderRadius: BorderRadius.circular(12),
                          borderSide: BorderSide.none,
                        ),
                      ),
                    ),
                    const SizedBox(height: 14),
                  ],

                  if (!_InitialLoaded) ...[
                    const SizedBox(height: 12),
                  ] else if (Filtered.isNotEmpty) ...[
                    for (final Status
                        in Grouped
                            ? const ['在线', '其他']
                            : const [
                                '在线',
                                '检测中',
                                '未授权',
                                '身份核验未通过',
                                '主机拒绝请求',
                                '能力未确认',
                                '离线',
                              ])
                      ...() {
                        final Items = Filtered.where((Peer) {
                          final State = _Directory.DisplayStatus(
                            Peer.Fingerprint,
                          );
                          return Status == '其他'
                              ? State != '在线'
                              : State == Status;
                        }).toList();
                        if (Items.isEmpty) return <Widget>[];
                        final Expanded = !_CollapsedGroups.contains(Status);
                        return [
                          _GroupHeader(
                            Title:
                                Status == '其他' &&
                                    Items.every(
                                      (Peer) =>
                                          _Directory.DisplayStatus(
                                            Peer.Fingerprint,
                                          ) ==
                                          '离线',
                                    )
                                ? '离线设备 ${Items.length}'
                                : '${Status}设备 ${Items.length}',
                            Expanded: Expanded,
                            Muted: Muted,
                            DotColor: switch (Status) {
                              '在线' => const Color(0xFF22C55E),
                              '离线' || '其他' => Muted,
                              '检测中' => Accent,
                              _ => const Color(0xFFF59E0B),
                            },
                            OnTap: () => _SetState(() {
                              if (Expanded) {
                                _CollapsedGroups.add(Status);
                              } else {
                                _CollapsedGroups.remove(Status);
                              }
                            }),
                          ),
                          if (Expanded)
                            if (IsGrid || CompactLandscape)
                              _BuildDeviceGrid(Context, Items, CompactLandscape)
                            else
                              for (final Peer in Items)
                                Padding(
                                  key: ValueKey(Peer.Fingerprint),
                                  padding: const EdgeInsets.only(bottom: 12),
                                  child: _UuDeviceCard(Context, Peer),
                                ),
                        ];
                      }(),
                    const SizedBox(height: 6),
                    DiscoverySection,
                  ] else if (IsGrid) ...[
                    // 平板空态居中平衡排版：上方居中空态卡片，下方直接衔接画廊对齐的局域网发现网格
                    SizedBox(height: IsWide ? 24 : 14),
                    Center(
                      child: ConstrainedBox(
                        constraints: const BoxConstraints(maxWidth: 540),
                        child: EmptyHero,
                      ),
                    ),
                    const SizedBox(height: 22),
                    DiscoverySection,
                  ] else ...[
                    EmptyHero,
                    const SizedBox(height: 14),
                    DiscoverySection,
                  ],
                ],
              ),
            ),
          ),
        ],
      ),
    );
  }

  /// 矮横屏沿用手机信息行，按实际安全宽度分列；平板保留壁纸卡片。
  Widget _BuildDeviceGrid(
    BuildContext Context,
    List<PairedDevice> Peers,
    bool Compact,
  ) => LayoutBuilder(
    builder: (Context, Constraints) {
      final Columns = Compact
          ? (Constraints.maxWidth >= 560 &&
                    MediaQuery.textScalerOf(Context).scale(16) <= 20
                ? 2
                : 1)
          : (Constraints.maxWidth >= 900 ? 3 : 2);
      final Gap = Compact ? 10.0 : 16.0;
      final Rows = (Peers.length + Columns - 1) ~/ Columns;
      return Column(
        children: [
          for (var R = 0; R < Rows; ++R) ...[
            if (R > 0) SizedBox(height: Gap),
            Row(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                for (var C = 0; C < Columns; ++C) ...[
                  if (C > 0) SizedBox(width: Gap),
                  Expanded(
                    child: (R * Columns + C) < Peers.length
                        ? KeyedSubtree(
                            key: ValueKey<String>(
                              Peers[R * Columns + C].Fingerprint,
                            ),
                            child: Compact
                                ? _UuDeviceCard(
                                    Context,
                                    Peers[R * Columns + C],
                                    Compact: Columns == 2,
                                  )
                                : _TabletDeviceCard(
                                    Context,
                                    Peers[R * Columns + C],
                                  ),
                          )
                        : const SizedBox.shrink(),
                  ),
                ],
              ],
            ),
          ],
          const SizedBox(height: 12),
        ],
      );
    },
  );
}

class _GroupHeader extends StatelessWidget {
  const _GroupHeader({
    required this.Title,
    required this.Expanded,
    required this.Muted,
    this.DotColor,
    required this.OnTap,
  });

  final String Title;
  final bool Expanded;
  final Color Muted;
  final Color? DotColor;
  final VoidCallback OnTap;

  @override
  Widget build(BuildContext Context) => GestureDetector(
    behavior: HitTestBehavior.opaque,
    onTap: OnTap,
    child: Padding(
      padding: const EdgeInsets.fromLTRB(4, 4, 4, 9),
      child: Row(
        children: [
          if (DotColor != null) ...[
            Container(
              width: 6.5,
              height: 6.5,
              decoration: BoxDecoration(
                shape: BoxShape.circle,
                color: DotColor,
              ),
            ),
            const SizedBox(width: 6),
          ],
          Text(
            Title,
            style: TextStyle(
              fontSize: 13.5,
              fontWeight: FontWeight.w600,
              color: Muted,
              fontFeatures: const [FontFeature.tabularFigures()],
            ),
          ),
          const SizedBox(width: 3),
          AnimatedRotation(
            turns: Expanded ? 0.0 : -0.5,
            duration: const Duration(milliseconds: 180),
            curve: Curves.easeOutCubic,
            child: Icon(
              Icons.keyboard_arrow_up_rounded,
              size: 17,
              color: Muted,
            ),
          ),
        ],
      ),
    ),
  );
}
