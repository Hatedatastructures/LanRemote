part of 'mobile_home.dart';

extension _HomeDeviceCards on _MobileHomeState {
  /// 方案 A 平板大壁纸画廊设备卡片：
  /// 上半 16:9.5 全贴边桌面壁纸（点击直接全屏远控），下半克制信息条（点击滑出右侧详情抽屉）。
  Widget _TabletDeviceCard(BuildContext Context, PairedDevice Peer) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Surface = ColorOsPalette.Surface(Dark);
    final Subtle = ColorOsPalette.SurfaceSubtle(Dark);
    final Ink = ColorOsPalette.Ink(Dark);
    final Muted = ColorOsPalette.Muted(Dark);
    final Accent = ColorOsPalette.Accent(Dark);
    final Status = _Directory.DisplayStatus(Peer.Fingerprint);
    final Online = Status == '在线';
    final Selected = _InspectedPeerFingerprint == Peer.Fingerprint;
    final Meta = _Directory.For(Peer);
    final StatusColor = switch (Status) {
      '在线' => const Color(0xFF39DC96),
      '检测中' => const Color(0xFF87BAFF),
      '离线' => const Color(0xFFCCD5E2),
      _ => const Color(0xFFFFBD69),
    };
    final Thumb = _Directory.Thumbnails[Peer.Fingerprint];
    final CardRadius = BorderRadius.circular(20);

    final Wallpaper = DeviceWallpaper(Bytes: Thumb, Online: Online);
    return TactilePressFrame(
      PressedScale: 0.974,
      BorderRadiusValue: 20,
      Child: DecoratedBox(
        decoration: BoxDecoration(
          borderRadius: CardRadius,
          boxShadow: [
            BoxShadow(
              color: Selected
                  ? Accent.withValues(alpha: Dark ? 0.24 : 0.16)
                  : Colors.black.withValues(alpha: Dark ? 0.24 : 0.055),
              blurRadius: Selected ? 22 : 18,
              spreadRadius: -3,
              offset: const Offset(0, 7),
            ),
          ],
        ),
        child: ClipRRect(
          borderRadius: CardRadius,
          clipBehavior: Clip.antiAlias,
          child: DecoratedBox(
            position: DecorationPosition.foreground,
            decoration: BoxDecoration(
              borderRadius: CardRadius,
              border: Border.all(
                color: Selected
                    ? Accent.withValues(alpha: 0.72)
                    : (Dark
                          ? Colors.white.withValues(alpha: 0.08)
                          : Colors.black.withValues(alpha: 0.055)),
                width: Selected ? 1.4 : 0.7,
              ),
            ),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                // 上半：16:9.5 实时桌面壁纸（点击直接全屏远控）
                GestureDetector(
                  onTap: () {
                    if (!Online) {
                      unawaited(_OpenDeviceDetail(Peer, TabletDrawer: true));
                      return;
                    }
                    HapticCue.Confirm();
                    _Open(Peer, '桌面');
                  },
                  child: AspectRatio(
                    aspectRatio: 16 / 9.5,
                    child: Stack(
                      fit: StackFit.expand,
                      children: [
                        const ColoredBox(color: Color(0xFF0F172A)),
                        Wallpaper,
                        // 顶部/底部轻微压暗，确保胶囊与播放标在任意壁纸下清晰
                        const DecoratedBox(
                          decoration: BoxDecoration(
                            gradient: LinearGradient(
                              begin: Alignment.topCenter,
                              end: Alignment.bottomCenter,
                              stops: [0.0, 0.45, 1.0],
                              colors: [
                                Color(0x28000000),
                                Color(0x00000000),
                                Color(0x3D000000),
                              ],
                            ),
                          ),
                        ),
                        // 左上角在线状态胶囊
                        Positioned(
                          left: 11,
                          top: 10,
                          child: Container(
                            padding: const EdgeInsets.symmetric(
                              horizontal: 8.5,
                              vertical: 3.5,
                            ),
                            decoration: BoxDecoration(
                              color: Colors.black.withValues(alpha: 0.48),
                              borderRadius: BorderRadius.circular(999),
                              border: Border.all(
                                color: Colors.white.withValues(alpha: 0.16),
                                width: 0.6,
                              ),
                            ),
                            child: Row(
                              mainAxisSize: MainAxisSize.min,
                              children: [
                                Container(
                                  width: 6,
                                  height: 6,
                                  decoration: BoxDecoration(
                                    shape: BoxShape.circle,
                                    color: StatusColor,
                                    boxShadow: Online
                                        ? [
                                            BoxShadow(
                                              color: StatusColor.withValues(
                                                alpha: 0.65,
                                              ),
                                              blurRadius: 5,
                                            ),
                                          ]
                                        : null,
                                  ),
                                ),
                                const SizedBox(width: 5),
                                Text(
                                  Status,
                                  style: const TextStyle(
                                    fontSize: 11,
                                    fontWeight: FontWeight.w600,
                                    color: Colors.white,
                                    height: 1.1,
                                  ),
                                ),
                              ],
                            ),
                          ),
                        ),
                      ],
                    ),
                  ),
                ),
                // 下半：克制设备信息条（点击滑出右侧详情抽屉）
                Material(
                  color: Surface,
                  child: InkWell(
                    onTap: () =>
                        unawaited(_OpenDeviceDetail(Peer, TabletDrawer: true)),
                    child: Padding(
                      padding: const EdgeInsets.fromLTRB(14, 11, 11, 12),
                      child: Row(
                        children: [
                          Expanded(
                            child: Column(
                              crossAxisAlignment: CrossAxisAlignment.start,
                              mainAxisSize: MainAxisSize.min,
                              children: [
                                Text(
                                  Peer.Name,
                                  maxLines: 1,
                                  overflow: TextOverflow.ellipsis,
                                  style: TextStyle(
                                    fontSize: 15.5,
                                    fontWeight: FontWeight.w600,
                                    color: Online
                                        ? Ink
                                        : Ink.withValues(alpha: 0.62),
                                  ),
                                ),
                                const SizedBox(height: 4),
                                Row(
                                  children: [
                                    Container(
                                      width: 15,
                                      height: 15,
                                      decoration: BoxDecoration(
                                        color: Online
                                            ? Accent
                                            : Muted.withValues(alpha: 0.42),
                                        borderRadius: BorderRadius.circular(4),
                                      ),
                                      child: const Icon(
                                        Icons.window_rounded,
                                        size: 10,
                                        color: Colors.white,
                                      ),
                                    ),
                                    const SizedBox(width: 6),
                                    Expanded(
                                      child: Text(
                                        Meta.Owner.isNotEmpty
                                            ? '${Peer.Address} · ${Meta.Owner}'
                                            : Peer.Address,
                                        maxLines: 1,
                                        overflow: TextOverflow.ellipsis,
                                        style: TextStyle(
                                          fontSize: 12,
                                          color: Muted,
                                          fontFeatures: const [
                                            FontFeature.tabularFigures(),
                                          ],
                                        ),
                                      ),
                                    ),
                                  ],
                                ),
                              ],
                            ),
                          ),
                          const SizedBox(width: 8),
                          Container(
                            width: 30,
                            height: 30,
                            decoration: BoxDecoration(
                              color: Selected
                                  ? Accent.withValues(alpha: Dark ? 0.22 : 0.12)
                                  : Subtle,
                              borderRadius: BorderRadius.circular(10),
                            ),
                            child: Center(
                              child: ColorOsIcon(
                                ColorOsGlyph.ChevronRight,
                                ColorValue: Selected ? Accent : Muted,
                                Size: 16,
                                Filled: false,
                              ),
                            ),
                          ),
                        ],
                      ),
                    ),
                  ),
                ),
              ],
            ),
          ),
        ),
      ),
    );
  }

  /// 网易 UU远程克制分栏设备卡片：
  /// 左侧紧凑壁纸缩略图（100dp 宽，离线自动去色变暗；在线高亮显示），右侧留出充裕空白与醒目在线状态胶囊。
  Widget _UuDeviceCard(
    BuildContext Context,
    PairedDevice Peer, {
    bool Compact = false,
  }) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Surface = ColorOsPalette.Surface(Dark);
    final Ink = ColorOsPalette.Ink(Dark);
    final Muted = ColorOsPalette.Muted(Dark);
    final Accent = ColorOsPalette.Accent(Dark);
    final Status = _Directory.DisplayStatus(Peer.Fingerprint);
    final Online = Status == '在线';
    final Meta = _Directory.For(Peer);
    final StatusColor = Online
        ? (Dark ? const Color(0xFF34D399) : const Color(0xFF15803D))
        : (Dark ? const Color(0xFF94A3B8) : const Color(0xFF64748B));
    final StatusDot = Online
        ? const Color(0xFF22C55E)
        : (Dark ? const Color(0xFF64748B) : const Color(0xFF94A3B8));
    final StatusBg = Online
        ? (Dark ? const Color(0x2B22C55E) : const Color(0x1E16A34A))
        : (Dark ? const Color(0x2694A3B8) : const Color(0x1A64748B));
    final StatusBorder = Online
        ? (Dark ? const Color(0x5522C55E) : const Color(0x3D16A34A))
        : (Dark ? const Color(0x3394A3B8) : const Color(0x2964748B));

    final Thumb = _Directory.Thumbnails[Peer.Fingerprint];
    final WallpaperContent = DeviceWallpaper(Bytes: Thumb, Online: Online);
    return TactilePressFrame(
      PressedScale: 0.98,
      BorderRadiusValue: 20,
      Child: Container(
        decoration: BoxDecoration(
          color: Surface,
          borderRadius: BorderRadius.circular(20),
          boxShadow: [
            BoxShadow(
              color: Colors.black.withValues(alpha: Dark ? 0.24 : 0.045),
              blurRadius: 18,
              spreadRadius: -3,
              offset: const Offset(0, 6),
            ),
          ],
        ),
        clipBehavior: Clip.antiAlias,
        child: Material(
          color: Colors.transparent,
          child: SizedBox(
            height:
                (Compact ? 78 : 92) +
                (MediaQuery.textScalerOf(Context).scale(16) - 16).clamp(0, 48) *
                    3,
            child: Row(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                // 矮横屏使用更小的壁纸，给设备名和状态留出空间。
                Padding(
                  padding: const EdgeInsets.fromLTRB(8, 8, 6, 8),
                  child: SizedBox(
                    width: Compact ? 76 : 100,
                    child: GestureDetector(
                      behavior: HitTestBehavior.opaque,
                      onTap: () {
                        if (!Online) {
                          unawaited(
                            _OpenDeviceDetail(Peer, TabletDrawer: false),
                          );
                          return;
                        }
                        HapticCue.Confirm();
                        _Open(Peer, '桌面');
                      },
                      child: ClipRRect(
                        borderRadius: BorderRadius.circular(12),
                        child: DecoratedBox(
                          position: DecorationPosition.foreground,
                          decoration: BoxDecoration(
                            borderRadius: BorderRadius.circular(12),
                            border: Border.all(
                              color: Dark
                                  ? Colors.white.withValues(alpha: 0.10)
                                  : Colors.black.withValues(alpha: 0.06),
                              width: 0.6,
                            ),
                          ),
                          child: WallpaperContent,
                        ),
                      ),
                    ),
                  ),
                ),
                // 右侧充裕信息区（近 70% 宽度）+ 醒目在线/离线状态胶囊
                Expanded(
                  child: InkWell(
                    onTap: () => unawaited(_OpenDeviceDetail(Peer)),
                    child: Padding(
                      padding: Compact
                          ? const EdgeInsets.symmetric(
                              horizontal: 6,
                              vertical: 6,
                            )
                          : const EdgeInsets.fromLTRB(12, 13, 14, 13),
                      child: Row(
                        children: [
                          Expanded(
                            child: Column(
                              mainAxisAlignment: MainAxisAlignment.center,
                              crossAxisAlignment: CrossAxisAlignment.start,
                              children: [
                                Row(
                                  children: [
                                    Flexible(
                                      child: Text(
                                        Peer.Name,
                                        maxLines: 1,
                                        overflow: TextOverflow.ellipsis,
                                        style: TextStyle(
                                          fontSize: 16.5,
                                          fontWeight: FontWeight.w700,
                                          color: Online ? Ink : Muted,
                                          letterSpacing: -0.2,
                                        ),
                                      ),
                                    ),
                                    const SizedBox(width: 8),
                                    Flexible(
                                      child: FittedBox(
                                        fit: BoxFit.scaleDown,
                                        child: Container(
                                          padding: const EdgeInsets.symmetric(
                                            horizontal: 8,
                                            vertical: 2.5,
                                          ),
                                          decoration: BoxDecoration(
                                            color: StatusBg,
                                            borderRadius: BorderRadius.circular(
                                              999,
                                            ),
                                            border: Border.all(
                                              color: StatusBorder,
                                              width: 0.8,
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
                                                  color: StatusDot,
                                                  boxShadow: Online
                                                      ? const [
                                                          BoxShadow(
                                                            color: Color(
                                                              0x8022C55E,
                                                            ),
                                                            blurRadius: 5,
                                                            spreadRadius: 1,
                                                          ),
                                                        ]
                                                      : null,
                                                ),
                                              ),
                                              const SizedBox(width: 4.5),
                                              Text(
                                                Status,
                                                style: TextStyle(
                                                  fontSize: 11,
                                                  fontWeight: FontWeight.w700,
                                                  color: StatusColor,
                                                  height: 1.1,
                                                ),
                                              ),
                                            ],
                                          ),
                                        ),
                                      ),
                                    ),
                                  ],
                                ),
                                const SizedBox(height: 7),
                                Row(
                                  children: [
                                    Container(
                                      width: 16,
                                      height: 16,
                                      decoration: BoxDecoration(
                                        color: Online
                                            ? Accent
                                            : Muted.withValues(alpha: 0.45),
                                        borderRadius: BorderRadius.circular(
                                          4.5,
                                        ),
                                      ),
                                      child: const Icon(
                                        Icons.window_rounded,
                                        size: 10.5,
                                        color: Colors.white,
                                      ),
                                    ),
                                    const SizedBox(width: 6),
                                    Expanded(
                                      child: Text(
                                        Meta.Owner.isNotEmpty
                                            ? '${Peer.Address} · ${Meta.Owner}'
                                            : Peer.Address,
                                        maxLines: 1,
                                        overflow: TextOverflow.ellipsis,
                                        style: TextStyle(
                                          fontSize: 12.5,
                                          color: Muted,
                                          fontFeatures: const [
                                            FontFeature.tabularFigures(),
                                          ],
                                        ),
                                      ),
                                    ),
                                  ],
                                ),
                              ],
                            ),
                          ),
                          const SizedBox(width: 8),
                          ColorOsIcon(
                            ColorOsGlyph.ChevronRight,
                            ColorValue: Muted,
                            Size: 17,
                            Filled: false,
                          ),
                        ],
                      ),
                    ),
                  ),
                ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}
