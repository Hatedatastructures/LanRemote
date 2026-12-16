part of 'mobile_home.dart';

extension _HomeDeviceCards on _MobileHomeState {
  double _CardHeight(BuildContext Context, bool Compact) =>
      (Compact ? 78.0 : 92.0) +
      (MediaQuery.textScalerOf(Context).scale(16) - 16).clamp(0, 48) * 3;

  Widget _DeviceAddress(
    PairedDevice Peer,
    bool Online,
    Color Accent,
    Color Muted, {
    required bool Tablet,
  }) {
    final Owner = _Directory.For(Peer).Owner;
    final Edge = Tablet ? 15.0 : 16.0;
    return Row(
      children: [
        Container(
          width: Edge,
          height: Edge,
          decoration: BoxDecoration(
            color: Online
                ? Accent
                : Muted.withValues(alpha: Tablet ? 0.42 : 0.45),
            borderRadius: BorderRadius.circular(Tablet ? 4 : 4.5),
          ),
          child: Icon(
            Icons.window_rounded,
            size: Tablet ? 10 : 10.5,
            color: Colors.white,
          ),
        ),
        const SizedBox(width: 6),
        Expanded(
          child: Text(
            Owner.isEmpty ? Peer.Address : '${Peer.Address} · $Owner',
            maxLines: 1,
            overflow: TextOverflow.ellipsis,
            style: TextStyle(
              fontSize: Tablet ? 12 : 12.5,
              color: Muted,
              fontFeatures: const [FontFeature.tabularFigures()],
            ),
          ),
        ),
      ],
    );
  }

  /// 两种排版共享设备身份和点击行为。平板把状态放在壁纸上，手机放在名称旁。
  Widget _DeviceCard(
    BuildContext Context,
    PairedDevice Peer, {
    required bool Tablet,
    required bool Compact,
  }) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Ink = ColorOsPalette.Ink(Dark);
    final Muted = ColorOsPalette.Muted(Dark);
    final Surface = ColorOsPalette.Surface(Dark);
    final Status = _Directory.DisplayStatus(Peer.Fingerprint);
    final Online = Status == '在线';
    final Selected = Tablet && _InspectedPeerFingerprint == Peer.Fingerprint;
    final Badge = _DeviceBadge(Status, Online, Tablet, Dark);
    final Wallpaper = DeviceWallpaper(
      Bytes: _Directory.Thumbnails[Peer.Fingerprint],
      Online: Online,
    );

    void ShowDetails() =>
        unawaited(_OpenDeviceDetail(Peer, TabletDrawer: Tablet));
    void Connect() {
      if (!Online) return ShowDetails();
      HapticCue.Confirm();
      _Open(Peer, '桌面');
    }

    final Name = Text(
      Peer.Name,
      maxLines: 1,
      overflow: TextOverflow.ellipsis,
      style: TextStyle(
        fontSize: Tablet ? 15.5 : 16.5,
        fontWeight: Tablet ? FontWeight.w600 : FontWeight.w700,
        color: Online
            ? Ink
            : Tablet
            ? Ink.withValues(alpha: 0.62)
            : Muted,
        letterSpacing: Tablet ? null : -0.2,
      ),
    );
    final Arrow = ColorOsIcon(
      ColorOsGlyph.ChevronRight,
      ColorValue: Selected ? Accent : Muted,
      Size: Tablet ? 16 : 17,
      Filled: false,
    );
    final Details = InkWell(
      onTap: ShowDetails,
      child: Padding(
        padding: Tablet
            ? const EdgeInsets.fromLTRB(14, 11, 11, 12)
            : Compact
            ? const EdgeInsets.all(6)
            : const EdgeInsets.fromLTRB(12, 13, 14, 13),
        child: Row(
          children: [
            Expanded(
              child: Column(
                mainAxisSize: Tablet ? MainAxisSize.min : MainAxisSize.max,
                mainAxisAlignment: Tablet
                    ? MainAxisAlignment.start
                    : MainAxisAlignment.center,
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  if (Tablet)
                    Name
                  else
                    Row(
                      children: [
                        Flexible(child: Name),
                        const SizedBox(width: 8),
                        Flexible(
                          child: FittedBox(fit: BoxFit.scaleDown, child: Badge),
                        ),
                      ],
                    ),
                  SizedBox(height: Tablet ? 4 : 7),
                  _DeviceAddress(Peer, Online, Accent, Muted, Tablet: Tablet),
                ],
              ),
            ),
            const SizedBox(width: 8),
            if (Tablet)
              Container(
                width: 30,
                height: 30,
                decoration: BoxDecoration(
                  color: Selected
                      ? Accent.withValues(alpha: Dark ? 0.22 : 0.12)
                      : ColorOsPalette.SurfaceSubtle(Dark),
                  borderRadius: BorderRadius.circular(10),
                ),
                child: Center(child: Arrow),
              )
            else
              Arrow,
          ],
        ),
      ),
    );
    final Shadow = BoxShadow(
      color: Selected
          ? Accent.withValues(alpha: Dark ? 0.24 : 0.16)
          : Colors.black.withValues(
              alpha: Dark
                  ? 0.24
                  : Tablet
                  ? 0.055
                  : 0.045,
            ),
      blurRadius: Selected ? 22 : 18,
      spreadRadius: -3,
      offset: Offset(0, Tablet ? 7 : 6),
    );
    final Shape = BoxDecoration(
      color: Tablet ? null : Surface,
      borderRadius: BorderRadius.circular(20),
      boxShadow: [Shadow],
    );

    Widget Framed(Widget Content) {
      final Radius = BorderRadius.circular(Tablet ? 20 : 12);
      final Edge = Dark
          ? Colors.white.withValues(alpha: Tablet ? 0.08 : 0.10)
          : Colors.black.withValues(alpha: Tablet ? 0.055 : 0.06);
      return ClipRRect(
        borderRadius: Radius,
        child: DecoratedBox(
          position: DecorationPosition.foreground,
          decoration: BoxDecoration(
            borderRadius: Radius,
            border: Border.all(
              color: Selected ? Accent.withValues(alpha: 0.72) : Edge,
              width: Selected
                  ? 1.4
                  : Tablet
                  ? 0.7
                  : 0.6,
            ),
          ),
          child: Content,
        ),
      );
    }

    if (Tablet) {
      final Preview = GestureDetector(
        onTap: Connect,
        child: AspectRatio(
          aspectRatio: 16 / 9.5,
          child: Stack(
            fit: StackFit.expand,
            children: [
              const ColoredBox(color: Color(0xFF0F172A)),
              Wallpaper,
              const DecoratedBox(
                decoration: BoxDecoration(
                  gradient: LinearGradient(
                    begin: Alignment.topCenter,
                    end: Alignment.bottomCenter,
                    stops: [0, 0.45, 1],
                    colors: [
                      Color(0x28000000),
                      Color(0x00000000),
                      Color(0x3D000000),
                    ],
                  ),
                ),
              ),
              Positioned(left: 11, top: 10, child: Badge),
            ],
          ),
        ),
      );
      return TactilePressFrame(
        PressedScale: 0.974,
        BorderRadiusValue: 20,
        Child: DecoratedBox(
          decoration: Shape,
          child: Framed(
            Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                Preview,
                Material(color: Surface, child: Details),
              ],
            ),
          ),
        ),
      );
    }
    final Preview = Padding(
      padding: const EdgeInsets.fromLTRB(8, 8, 6, 8),
      child: SizedBox(
        width: Compact ? 76 : 100,
        child: GestureDetector(
          behavior: HitTestBehavior.opaque,
          onTap: Connect,
          child: Framed(Wallpaper),
        ),
      ),
    );
    return TactilePressFrame(
      PressedScale: 0.98,
      BorderRadiusValue: 20,
      Child: Container(
        decoration: Shape,
        clipBehavior: Clip.antiAlias,
        child: Material(
          color: Colors.transparent,
          child: SizedBox(
            height: _CardHeight(Context, Compact),
            child: Row(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                Preview,
                Expanded(child: Details),
              ],
            ),
          ),
        ),
      ),
    );
  }

  Widget _DeviceBadge(String Status, bool Online, bool Tablet, bool Dark) {
    final (Dot, TextColor, Background, BorderColor) = switch ((
      Tablet,
      Online,
      Dark,
    )) {
      (true, _, _) => (
        switch (Status) {
          '在线' => const Color(0xFF39DC96),
          '检测中' => const Color(0xFF87BAFF),
          '离线' => const Color(0xFFCCD5E2),
          _ => const Color(0xFFFFBD69),
        },
        Colors.white,
        Colors.black.withValues(alpha: 0.48),
        Colors.white.withValues(alpha: 0.16),
      ),
      (_, true, true) => const (
        Color(0xFF22C55E),
        Color(0xFF34D399),
        Color(0x2B22C55E),
        Color(0x5522C55E),
      ),
      (_, true, false) => const (
        Color(0xFF22C55E),
        Color(0xFF15803D),
        Color(0x1E16A34A),
        Color(0x3D16A34A),
      ),
      (_, false, true) => const (
        Color(0xFF64748B),
        Color(0xFF94A3B8),
        Color(0x2694A3B8),
        Color(0x3394A3B8),
      ),
      (_, false, false) => const (
        Color(0xFF94A3B8),
        Color(0xFF64748B),
        Color(0x1A64748B),
        Color(0x2964748B),
      ),
    };
    final Diameter = Tablet ? 6.0 : 6.5;
    final Glow = BoxShadow(
      color: Tablet ? Dot.withValues(alpha: 0.65) : const Color(0x8022C55E),
      blurRadius: 5,
      spreadRadius: Tablet ? 0 : 1,
    );
    return Container(
      padding: EdgeInsets.symmetric(
        horizontal: Tablet ? 8.5 : 8,
        vertical: Tablet ? 3.5 : 2.5,
      ),
      decoration: BoxDecoration(
        color: Background,
        borderRadius: BorderRadius.circular(999),
        border: Border.all(color: BorderColor, width: Tablet ? 0.6 : 0.8),
      ),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          Container(
            width: Diameter,
            height: Diameter,
            decoration: BoxDecoration(
              shape: BoxShape.circle,
              color: Dot,
              boxShadow: Online ? [Glow] : null,
            ),
          ),
          SizedBox(width: Tablet ? 5 : 4.5),
          Text(
            Status,
            style: TextStyle(
              fontSize: 11,
              fontWeight: Tablet ? FontWeight.w600 : FontWeight.w700,
              color: TextColor,
              height: 1.1,
            ),
          ),
        ],
      ),
    );
  }
}
