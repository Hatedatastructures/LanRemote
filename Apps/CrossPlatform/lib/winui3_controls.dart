import 'dart:math' as math;

import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:material_ui/material_ui.dart';

import 'mobile/coloros_icons.dart';
import 'os_icons.dart';

/// Windows 工作区共享的主题色。
class FluentTokens {
  const FluentTokens({
    required this.MicaBase,
    required this.MicaAlt,
    required this.LayerCanvas,
    required this.LayerStroke,
    required this.CardBg,
    required this.CardSecondary,
    required this.SubCard,
    required this.SubCardHover,
    required this.ControlBg,
    required this.ControlHover,
    required this.ControlPressed,
    required this.SubtleHover,
    required this.SubtlePressed,
    required this.CardStroke,
    required this.ControlStroke,
    required this.ControlBottomStroke,
    required this.DividerStroke,
    required this.Ink,
    required this.InkSecondary,
    required this.InkTertiary,
    required this.Accent,
    required this.AccentHover,
    required this.AccentPressed,
    required this.AccentSubtle,
    required this.AccentBorder,
    required this.OnAccent,
    required this.Success,
    required this.SuccessBg,
    required this.SuccessStroke,
    required this.Warning,
    required this.WarningBg,
    required this.WarningStroke,
    required this.Danger,
    required this.DangerBg,
    required this.DangerStroke,
    required this.ShadowColor,
  });

  final Color MicaBase;
  final Color MicaAlt;
  final Color LayerCanvas;
  final Color LayerStroke;
  final Color CardBg;
  final Color CardSecondary;
  final Color SubCard;
  final Color SubCardHover;
  final Color ControlBg;
  final Color ControlHover;
  final Color ControlPressed;
  final Color SubtleHover;
  final Color SubtlePressed;
  final Color CardStroke;
  final Color ControlStroke;
  final Color ControlBottomStroke;
  final Color DividerStroke;
  final Color Ink;
  final Color InkSecondary;
  final Color InkTertiary;
  final Color Accent;
  final Color AccentHover;
  final Color AccentPressed;
  final Color AccentSubtle;
  final Color AccentBorder;
  final Color OnAccent;
  final Color Success;
  final Color SuccessBg;
  final Color SuccessStroke;
  final Color Warning;
  final Color WarningBg;
  final Color WarningStroke;
  final Color Danger;
  final Color DangerBg;
  final Color DangerStroke;
  final Color ShadowColor;

  /// 浅色主题。
  static const Light = FluentTokens(
    MicaBase: Color(0xFFEDF2FA),
    MicaAlt: Color(0xFFF1F4FA),
    LayerCanvas: Color(0xFFF7F9FC),
    LayerStroke: Color(0xFFE0E5EE),
    CardBg: Color(0xFFFFFFFF),
    CardSecondary: Color(0xFFF6F8FB),
    SubCard: Color(0xFFF1F3F7),
    SubCardHover: Color(0xFFE7EBF2),
    ControlBg: Color(0xFFFFFFFF),
    ControlHover: Color(0xFFF9FAFC),
    ControlPressed: Color(0xFFF2F4F8),
    SubtleHover: Color(0x0B000000),
    SubtlePressed: Color(0x12000000),
    CardStroke: Color(0xFFE1E5ED),
    ControlStroke: Color(0xFFD5DAE3),
    ControlBottomStroke: Color(0xFFB8C0CC),
    DividerStroke: Color(0xFFE5E9F0),
    Ink: Color(0xFF182338),
    InkSecondary: Color(0xFF56657B),
    InkTertiary: Color(0xFF718096),
    Accent: Color(0xFF0067C0),
    AccentHover: Color(0xFF1975C5),
    AccentPressed: Color(0xFF0055A0),
    AccentSubtle: Color(0xFFEBF3FC),
    AccentBorder: Color(0xFF9AC5EB),
    OnAccent: Color(0xFFFFFFFF),
    Success: Color(0xFF087B58),
    SuccessBg: Color(0xFFDFF6DD),
    SuccessStroke: Color(0xFFA7DFA5),
    Warning: Color(0xFF9D5D00),
    WarningBg: Color(0xFFFFF4CE),
    WarningStroke: Color(0xFFE7CE82),
    Danger: Color(0xFFC42B1C),
    DangerBg: Color(0xFFFDE7E9),
    DangerStroke: Color(0xFFF0B4BA),
    ShadowColor: Color(0x00000000),
  );

  /// 深色主题。
  static const Dark = FluentTokens(
    MicaBase: Color(0xFF1C1F26),
    MicaAlt: Color(0xFF171A21),
    LayerCanvas: Color(0xFF22262F),
    LayerStroke: Color(0xFF313744),
    CardBg: Color(0xFF2B303B),
    CardSecondary: Color(0xFF323845),
    SubCard: Color(0xFF343A47),
    SubCardHover: Color(0xFF3D4454),
    ControlBg: Color(0xFF333946),
    ControlHover: Color(0xFF3C4352),
    ControlPressed: Color(0xFF2A2F3A),
    SubtleHover: Color(0x11FFFFFF),
    SubtlePressed: Color(0x0AFFFFFF),
    CardStroke: Color(0xFF3A404F),
    ControlStroke: Color(0xFF454C5C),
    ControlBottomStroke: Color(0xFF535B6E),
    DividerStroke: Color(0xFF343A47),
    Ink: Color(0xFFFFFFFF),
    InkSecondary: Color(0xFFC5CBD6),
    InkTertiary: Color(0xFF8E96A6),
    Accent: Color(0xFF60CDFF),
    AccentHover: Color(0xFF77D5FF),
    AccentPressed: Color(0xFF4CC2F0),
    AccentSubtle: Color(0xFF1E3346),
    AccentBorder: Color(0xFF3A6A91),
    OnAccent: Color(0xFF000000),
    Success: Color(0xFF6CCB5F),
    SuccessBg: Color(0xFF1E3524),
    SuccessStroke: Color(0xFF335C3E),
    Warning: Color(0xFFFCE100),
    WarningBg: Color(0xFF3D3418),
    WarningStroke: Color(0xFF665726),
    Danger: Color(0xFFFF99A4),
    DangerBg: Color(0xFF442726),
    DangerStroke: Color(0xFF733F3E),
    ShadowColor: Color(0x00000000),
  );

  static FluentTokens Of(Brightness Value, {Color? SystemAccent}) {
    final Base = Value == Brightness.dark ? Dark : Light;
    if (SystemAccent == null) return Base;
    final DarkMode = Value == Brightness.dark;
    final Hsl = HSLColor.fromColor(SystemAccent);
    final Adjusted = Hsl.withLightness(
      DarkMode
          ? Hsl.lightness.clamp(0.62, 0.76)
          : Hsl.lightness.clamp(0.36, 0.50),
    ).toColor();
    final OnColor = Adjusted.computeLuminance() > 0.19
        ? const Color(0xFF061325)
        : const Color(0xFFFFFFFF);
    return FluentTokens(
      MicaBase: Base.MicaBase,
      MicaAlt: Base.MicaAlt,
      LayerCanvas: Base.LayerCanvas,
      LayerStroke: Base.LayerStroke,
      CardBg: Base.CardBg,
      CardSecondary: Base.CardSecondary,
      SubCard: Base.SubCard,
      SubCardHover: Base.SubCardHover,
      ControlBg: Base.ControlBg,
      ControlHover: Base.ControlHover,
      ControlPressed: Base.ControlPressed,
      SubtleHover: Base.SubtleHover,
      SubtlePressed: Base.SubtlePressed,
      CardStroke: Base.CardStroke,
      ControlStroke: Base.ControlStroke,
      ControlBottomStroke: Base.ControlBottomStroke,
      DividerStroke: Base.DividerStroke,
      Ink: Base.Ink,
      InkSecondary: Base.InkSecondary,
      InkTertiary: Base.InkTertiary,
      Accent: Adjusted,
      AccentHover: Adjusted.withValues(alpha: 0.90),
      AccentPressed: Adjusted.withValues(alpha: 0.80),
      AccentSubtle: Adjusted.withValues(alpha: DarkMode ? 0.18 : 0.10),
      AccentBorder: Adjusted.withValues(alpha: DarkMode ? 0.36 : 0.24),
      OnAccent: OnColor,
      Success: Base.Success,
      SuccessBg: Base.SuccessBg,
      SuccessStroke: Base.SuccessStroke,
      Warning: Base.Warning,
      WarningBg: Base.WarningBg,
      WarningStroke: Base.WarningStroke,
      Danger: Base.Danger,
      DangerBg: Base.DangerBg,
      DangerStroke: Base.DangerStroke,
      ShadowColor: Base.ShadowColor,
    );
  }

  static FluentTokens FromContext(BuildContext Context) {
    final Scope = Context.dependOnInheritedWidgetOfExactType<FluentTokensScope>();
    if (Scope != null) return Scope.Tokens;
    final ThemeData = Theme.of(Context);
    final BrightnessValue = ThemeData.brightness;
    final Primary = ThemeData.colorScheme.primary;
    final DefaultAccent = BrightnessValue == Brightness.dark
        ? Dark.Accent
        : Light.Accent;
    return Of(
      BrightnessValue,
      SystemAccent: Primary == DefaultAccent ? null : Primary,
    );
  }
}

/// 顶层缓存并向整棵 Windows 树 O(1) 透传 FluentTokens，消除每帧数十次 HSL/luminance 重复计算与分配。
class FluentTokensScope extends InheritedWidget {
  const FluentTokensScope({
    super.key,
    required this.Tokens,
    required this.TransparentBackdrop,
    required super.child,
  });

  final FluentTokens Tokens;
  final bool TransparentBackdrop;

  @override
  bool updateShouldNotify(FluentTokensScope Old) =>
      Old.Tokens != Tokens || Old.TransparentBackdrop != TransparentBackdrop;
}

/// 设备、协助、接收和设置共用的页边距与标题样式。
abstract final class WinUiPage {
  static const MaxWidth = 800.0;
  static const Top = 14.0;
  static const HeaderGap = 18.0;

  static double Gutter(BuildContext Context) =>
      MediaQuery.sizeOf(Context).width >= 760 ? 26 : 16;

  static Widget Title(BuildContext Context, String Label) => Semantics(
    header: true,
    child: Text(
      Label,
      maxLines: 1,
      overflow: TextOverflow.ellipsis,
      style: TextStyle(
        fontSize: MediaQuery.sizeOf(Context).width >= 760 ? 22 : 19,
        height: 1.35,
        fontWeight: FontWeight.w700,
        color: FluentTokens.FromContext(Context).Ink,
      ),
    ),
  );
}

/// Windows 11 系统「个性化 → 颜色 → 透明效果」状态真源（开启时透出真实 DWM Mica，关闭时自动退回纯实底）。
final ValueNotifier<bool> WinUiSystemTransparency = ValueNotifier<bool>(false);

/// 侧栏背景（开启系统透明效果时透出 Win11 原生 Mica 云母质感，关闭时平滑退回纯实底）。
class WinUiColorOsBackdrop extends StatelessWidget {
  const WinUiColorOsBackdrop({super.key, required this.Child});

  final Widget Child;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return ValueListenableBuilder<bool>(
      valueListenable: WinUiSystemTransparency,
      builder: (Context, Transparent, _) {
        if (Transparent) {
          return ColoredBox(color: Colors.transparent, child: Child);
        }
        return DecoratedBox(
          decoration: BoxDecoration(
            gradient: LinearGradient(
              begin: Alignment.topLeft,
              end: Alignment.bottomRight,
              colors: [T.MicaBase, T.MicaAlt],
            ),
          ),
          child: Child,
        );
      },
    );
  }
}

/// 构造 Windows 11 WinUI 3 FluentTheme。
fluent.FluentThemeData BuildFluentTheme(
  Brightness BrightnessValue, {
  Color? SystemAccent,
  bool TransparentBackdrop = false,
}) {
  final T = FluentTokens.Of(BrightnessValue, SystemAccent: SystemAccent);
  final Accent = T.Accent.toAccentColor();
  const Tabular = [FontFeature.tabularFigures()];

  return fluent.FluentThemeData(
    brightness: BrightnessValue,
    accentColor: Accent,
    micaBackgroundColor: TransparentBackdrop ? Colors.transparent : T.MicaBase,
    scaffoldBackgroundColor:
        TransparentBackdrop ? Colors.transparent : T.MicaBase,
    cardColor: T.CardBg,
    fontFamily: 'Microsoft YaHei UI',
    fasterAnimationDuration: const Duration(milliseconds: 83),
    fastAnimationDuration: const Duration(milliseconds: 140),
    mediumAnimationDuration: const Duration(milliseconds: 187),
    slowAnimationDuration: const Duration(milliseconds: 250),
    visualDensity: VisualDensity.standard,
    typography: fluent.Typography.raw(
      caption: TextStyle(
        fontSize: 12,
        height: 1.35,
        fontWeight: FontWeight.w400,
        color: T.InkSecondary,
        fontFeatures: Tabular,
      ),
      body: TextStyle(
        fontSize: 14,
        height: 1.4,
        fontWeight: FontWeight.w400,
        color: T.Ink,
        fontFeatures: Tabular,
      ),
      bodyStrong: TextStyle(
        fontSize: 14,
        height: 1.4,
        fontWeight: FontWeight.w700,
        color: T.Ink,
        fontFeatures: Tabular,
      ),
      bodyLarge: TextStyle(
        fontSize: 16,
        height: 1.4,
        fontWeight: FontWeight.w400,
        color: T.Ink,
        fontFeatures: Tabular,
      ),
      subtitle: TextStyle(
        fontSize: 18,
        height: 1.35,
        fontWeight: FontWeight.w700,
        color: T.Ink,
        fontFeatures: Tabular,
      ),
      title: TextStyle(
        fontSize: 22,
        height: 1.28,
        fontWeight: FontWeight.w700,
        color: T.Ink,
        fontFeatures: Tabular,
      ),
      titleLarge: TextStyle(
        fontSize: 28,
        height: 1.22,
        fontWeight: FontWeight.w700,
        color: T.Ink,
        fontFeatures: Tabular,
      ),
      display: TextStyle(
        fontSize: 36,
        height: 1.18,
        fontWeight: FontWeight.w700,
        color: T.Ink,
        fontFeatures: Tabular,
      ),
    ),
  );
}

/// 操作系统原生品牌矢量图标（基于 Simple Icons / Font Awesome Brands 标准矢量路径）。
enum DeviceOsKind {
  Windows,
  MacOs,
  Ubuntu,
  Debian,
  ArchLinux,
  Fedora,
  Linux,
  Android,
  Ios,
  Mobile,
  Desktop,
}

DeviceOsKind DetectDeviceOs(String System) {
  final Low = System.trim().toLowerCase();
  if (Low.contains('win')) return DeviceOsKind.Windows;
  if (Low.contains('mac') || Low.contains('darwin') || Low.contains('osx')) {
    return DeviceOsKind.MacOs;
  }
  if (Low.contains('ubuntu')) return DeviceOsKind.Ubuntu;
  if (Low.contains('debian')) return DeviceOsKind.Debian;
  if (Low.contains('arch') || Low.contains('manjaro')) {
    return DeviceOsKind.ArchLinux;
  }
  if (Low.contains('fedora')) return DeviceOsKind.Fedora;
  if (Low.contains('linux') ||
      Low.contains('nixos') ||
      Low.contains('opensuse') ||
      Low.contains('centos') ||
      Low.contains('rhel')) {
    return DeviceOsKind.Linux;
  }
  if (Low.contains('android') || Low.contains('harmony')) {
    return DeviceOsKind.Android;
  }
  if (Low.contains('ios') || Low.contains('iphone') || Low.contains('ipad')) {
    return DeviceOsKind.Ios;
  }
  if (Low.contains('mobile')) return DeviceOsKind.Mobile;
  return DeviceOsKind.Desktop;
}

class OsDeviceIcon extends StatelessWidget {
  const OsDeviceIcon(
    this.System, {
    super.key,
    this.SizeValue = 18,
    this.ColorOverride,
  });

  final String System;
  final double SizeValue;
  final Color? ColorOverride;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Kind = DetectDeviceOs(System);
    final Color Ink =
        ColorOverride ??
        switch (Kind) {
          DeviceOsKind.Windows =>
            Dark ? const Color(0xFF4CC2FF) : const Color(0xFF0078D4),
          DeviceOsKind.MacOs || DeviceOsKind.Ios =>
            Dark ? const Color(0xFFDCE4F0) : const Color(0xFF27303F),
          DeviceOsKind.Ubuntu ||
          DeviceOsKind.Debian ||
          DeviceOsKind.ArchLinux ||
          DeviceOsKind.Fedora ||
          DeviceOsKind.Linux =>
            Dark ? const Color(0xFFDCE4F0) : const Color(0xFF2D3748),
          DeviceOsKind.Android ||
          DeviceOsKind.Mobile ||
          DeviceOsKind.Desktop => T.InkSecondary,
        };
    final OsSvgIconData? BrandData = switch (Kind) {
      DeviceOsKind.Windows => OsBrandIcons.Windows,
      DeviceOsKind.MacOs || DeviceOsKind.Ios => OsBrandIcons.Apple,
      DeviceOsKind.Ubuntu => OsBrandIcons.Ubuntu,
      DeviceOsKind.Debian => OsBrandIcons.Debian,
      DeviceOsKind.ArchLinux => OsBrandIcons.ArchLinux,
      DeviceOsKind.Fedora => OsBrandIcons.Fedora,
      DeviceOsKind.Linux => OsBrandIcons.Linux,
      DeviceOsKind.Android => OsBrandIcons.Android,
      DeviceOsKind.Mobile || DeviceOsKind.Desktop => null,
    };
    if (BrandData != null) {
      return OsSvgIcon(Data: BrandData, ColorValue: Ink, SizeValue: SizeValue);
    }
    return FluentLineIcon(
      Kind == DeviceOsKind.Mobile
          ? FluentLineGlyph.Phone
          : FluentLineGlyph.MyDevices,
      SizeValue: SizeValue,
      ColorValue: Ink,
    );
  }
}

/// LanRemote 纯矢量蓝 × 浅蓝双菱环互扣品牌徽标（与 SVG / Android VectorDrawable / Windows AppIcon.ico 几何完全一致）。
class LanRemoteBrandMark extends StatelessWidget {
  const LanRemoteBrandMark({super.key, this.SizeValue = 20});

  final double SizeValue;

  @override
  Widget build(BuildContext Context) => RepaintBoundary(
    child: SizedBox.square(
      dimension: SizeValue,
      child: const CustomPaint(
        isComplex: true,
        willChange: false,
        painter: _LanRemoteBrandMarkPainter(),
      ),
    ),
  );
}

class _LanRemoteBrandMarkPainter extends CustomPainter {
  const _LanRemoteBrandMarkPainter();

  static Path _BuildDiamondRing(double Cx, double Cy) {
    final Outer = Path()
      ..addRRect(
        RRect.fromRectAndRadius(
          const Rect.fromLTRB(-5.5, -5.5, 5.5, 5.5),
          const Radius.circular(3.0),
        ),
      );
    final Inner = Path()
      ..addRRect(
        RRect.fromRectAndRadius(
          const Rect.fromLTRB(-3.0, -3.0, 3.0, 3.0),
          const Radius.circular(1.0),
        ),
      );
    final Ring = Path.combine(PathOperation.difference, Outer, Inner);
    final Matrix = Matrix4.identity()
      ..translateByDouble(Cx, Cy, 0, 1)
      ..rotateZ(math.pi / 4);
    return Ring.transform(Matrix.storage);
  }

  static final Path _LeftRing = _BuildDiamondRing(9.3, 12.0);
  static final Path _RightRing = _BuildDiamondRing(14.7, 12.0);
  static final Path _Overlap = Path.combine(
    PathOperation.intersect,
    _LeftRing,
    _RightRing,
  );
  static final Paint _CobaltPaint = Paint()
    ..shader = const LinearGradient(
      begin: Alignment.topLeft,
      end: Alignment.bottomRight,
      colors: [Color(0xFF2076FF), Color(0xFF0A44E8)],
    ).createShader(const Rect.fromLTWH(2, 4, 15, 16))
    ..isAntiAlias = true;
  static final Paint _SkyPaint = Paint()
    ..shader = const LinearGradient(
      begin: Alignment.bottomLeft,
      end: Alignment.topRight,
      colors: [Color(0xFF2AB6FF), Color(0xFF7CE2FF)],
    ).createShader(const Rect.fromLTWH(7, 4, 15, 16))
    ..isAntiAlias = true;
  static final Paint _GlowTopPaint = Paint()
    ..shader = const LinearGradient(
      begin: Alignment.topCenter,
      end: Alignment.bottomCenter,
      colors: [Color(0xFF5CF2FF), Color(0xFF1ACCFF)],
    ).createShader(const Rect.fromLTWH(8, 4, 8, 8))
    ..isAntiAlias = true;

  @override
  void paint(Canvas CanvasValue, Size SizeValue) {
    CanvasValue.save();
    CanvasValue.scale(SizeValue.width / 24, SizeValue.height / 24);

    // 底层：右侧浅蓝环 + 左侧深蓝环（下半区深蓝压浅蓝）
    CanvasValue.drawPath(_RightRing, _SkyPaint);
    CanvasValue.drawPath(_LeftRing, _CobaltPaint);

    // 上半区：浅蓝环穿插压过深蓝环，并叠加通透青蓝交集高光
    CanvasValue.save();
    CanvasValue.clipRect(const Rect.fromLTWH(0, 0, 24, 12));
    CanvasValue.drawPath(_RightRing, _SkyPaint);
    CanvasValue.drawPath(_Overlap, _GlowTopPaint);
    CanvasValue.restore();

    CanvasValue.restore();
  }

  @override
  bool shouldRepaint(covariant _LanRemoteBrandMarkPainter Old) => false;
}

/// 极简单色导航与功能图标（与 Android 端 ColorOsIcon 共享同一套矢量几何语言，零花哨配色）。
enum FluentLineGlyph {
  Brand,
  MyDevices,
  AllDevices,
  Receive,
  Assist,
  Settings,
  QrCode,
  Phone,
}

class FluentLineIcon extends StatelessWidget {
  const FluentLineIcon(
    this.Glyph, {
    super.key,
    this.SizeValue = 17,
    this.ColorValue,
    this.Active = false,
  });

  final FluentLineGlyph Glyph;
  final double SizeValue;
  final Color? ColorValue;
  final bool Active;

  @override
  Widget build(BuildContext Context) {
    if (Glyph == FluentLineGlyph.Brand) {
      return LanRemoteBrandMark(SizeValue: SizeValue);
    }
    final T = FluentTokens.FromContext(Context);
    final Ink = ColorValue ?? (Active ? T.Accent : T.InkSecondary);
    // 与 Android 端（mobile_home.dart）使用完全一致的 ColorOsGlyph：
    // 我的设备 -> ColorOsGlyph.Devices，远程协助 -> ColorOsGlyph.Assist，设置 -> ColorOsGlyph.Settings
    final ColorOsGlyph? Shared = switch (Glyph) {
      FluentLineGlyph.MyDevices => ColorOsGlyph.Devices,
      FluentLineGlyph.Assist => ColorOsGlyph.Assist,
      FluentLineGlyph.Settings => ColorOsGlyph.Settings,
      _ => null,
    };
    if (Shared != null) {
      return ColorOsIcon(
        Shared,
        ColorValue: Ink,
        Size: SizeValue,
        Filled: Active,
        StrokeWidth: 1.35,
      );
    }
    return SizedBox.square(
      dimension: SizeValue,
      child: CustomPaint(
        painter: _FluentLineIconPainter(
          Glyph: Glyph,
          ColorValue: Ink,
          Active: Active,
        ),
      ),
    );
  }
}

class _FluentLineIconPainter extends CustomPainter {
  const _FluentLineIconPainter({
    required this.Glyph,
    required this.ColorValue,
    required this.Active,
  });

  final FluentLineGlyph Glyph;
  final Color ColorValue;
  final bool Active;

  @override
  void paint(Canvas CanvasValue, Size SizeValue) {
    CanvasValue.save();
    CanvasValue.scale(SizeValue.width / 24, SizeValue.height / 24);
    final Stroke = Paint()
      ..color = ColorValue
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1.45
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round
      ..isAntiAlias = true;
    final SoftFill = Paint()
      ..color = ColorValue.withValues(alpha: Active ? 0.18 : 0.08)
      ..style = PaintingStyle.fill
      ..isAntiAlias = true;
    final Solid = Paint()
      ..color = ColorValue
      ..style = PaintingStyle.fill
      ..isAntiAlias = true;

    switch (Glyph) {
      case FluentLineGlyph.AllDevices:
        void Dot(double X, double Y) {
          final Box = RRect.fromRectAndRadius(
            Rect.fromLTWH(X, Y, 6.2, 6.2),
            const Radius.circular(1.8),
          );
          if (Active) CanvasValue.drawRRect(Box, SoftFill);
          CanvasValue.drawRRect(Box, Stroke);
        }
        Dot(4.2, 4.2);
        Dot(13.6, 4.2);
        Dot(4.2, 13.6);
        Dot(13.6, 13.6);

      case FluentLineGlyph.Receive:
        final Box = RRect.fromRectAndRadius(
          const Rect.fromLTWH(3.5, 4.2, 17.0, 15.6),
          const Radius.circular(2.8),
        );
        if (Active) CanvasValue.drawRRect(Box, SoftFill);
        CanvasValue.drawRRect(Box, Stroke);
        final Arrow = Path()
          ..moveTo(12.0, 8.2)
          ..lineTo(12.0, 15.4)
          ..moveTo(8.8, 12.5)
          ..lineTo(12.0, 15.6)
          ..lineTo(15.2, 12.5);
        CanvasValue.drawPath(Arrow, Stroke);

      case FluentLineGlyph.QrCode:
        void Corner(double X, double Y) => CanvasValue.drawRRect(
          RRect.fromRectAndRadius(
            Rect.fromLTWH(X, Y, 6.2, 6.2),
            const Radius.circular(1.3),
          ),
          Stroke,
        );
        Corner(3.8, 3.8);
        Corner(14.0, 3.8);
        Corner(3.8, 14.0);
        CanvasValue.drawRRect(
          RRect.fromRectAndRadius(
            const Rect.fromLTWH(14.0, 14.0, 2.5, 2.5),
            const Radius.circular(0.6),
          ),
          Solid,
        );
        CanvasValue.drawRRect(
          RRect.fromRectAndRadius(
            const Rect.fromLTWH(17.7, 17.7, 2.5, 2.5),
            const Radius.circular(0.6),
          ),
          Solid,
        );

      case FluentLineGlyph.Phone:
        CanvasValue.drawRRect(
          RRect.fromRectAndRadius(
            const Rect.fromLTWH(6.5, 2.8, 11.0, 18.4),
            const Radius.circular(2.4),
          ),
          Stroke,
        );
        CanvasValue.drawLine(
          const Offset(10.5, 18.2),
          const Offset(13.5, 18.2),
          Stroke,
        );

      case FluentLineGlyph.Brand:
      case FluentLineGlyph.MyDevices:
      case FluentLineGlyph.Assist:
      case FluentLineGlyph.Settings:
        break;
    }
    CanvasValue.restore();
  }

  @override
  bool shouldRepaint(covariant _FluentLineIconPainter Old) =>
      Old.Glyph != Glyph ||
      Old.ColorValue != ColorValue ||
      Old.Active != Active;
}

/// WinUI 3 TextBox 边框：4px 圆角 + 细描边 + 底部强调线。
class WinUiInputBorder extends OutlineInputBorder {
  const WinUiInputBorder({
    required this.BottomColor,
    required this.BottomWidth,
    super.borderSide,
    super.borderRadius = const BorderRadius.all(Radius.circular(4)),
  });

  final Color BottomColor;
  final double BottomWidth;

  @override
  WinUiInputBorder copyWith({
    BorderSide? borderSide,
    BorderRadius? borderRadius,
    double? gapPadding,
    Color? BottomColor,
    double? BottomWidth,
  }) => WinUiInputBorder(
    borderSide: borderSide ?? this.borderSide,
    borderRadius: borderRadius ?? this.borderRadius,
    BottomColor: BottomColor ?? this.BottomColor,
    BottomWidth: BottomWidth ?? this.BottomWidth,
  );

  @override
  void paint(
    Canvas CanvasValue,
    Rect RectValue, {
    double? gapStart,
    double gapExtent = 0.0,
    double gapPercentage = 0.0,
    TextDirection? textDirection,
  }) {
    super.paint(
      CanvasValue,
      RectValue,
      gapStart: gapStart,
      gapExtent: gapExtent,
      gapPercentage: gapPercentage,
      textDirection: textDirection,
    );
    final Clip = borderRadius.toRRect(RectValue);
    CanvasValue.save();
    CanvasValue.clipRRect(Clip);
    CanvasValue.drawRect(
      Rect.fromLTRB(
        RectValue.left,
        RectValue.bottom - BottomWidth,
        RectValue.right,
        RectValue.bottom,
      ),
      Paint()..color = BottomColor,
    );
    CanvasValue.restore();
  }
}

/// 自带裁剪和细边框的内容面板。
class WinUiSurface extends StatelessWidget {
  const WinUiSurface({
    super.key,
    required this.Child,
    this.PaddingValue,
    this.Radius = 10,
    this.Background,
    this.BorderColor,
    this.Elevated = false,
  });

  final Widget Child;
  final EdgeInsetsGeometry? PaddingValue;
  final double Radius;
  final Color? Background;
  final Color? BorderColor;
  final bool Elevated;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return Material(
      color: Background ?? T.CardBg,
      shape: RoundedRectangleBorder(
        borderRadius: BorderRadius.circular(Radius),
        side: BorderSide(color: BorderColor ?? T.CardStroke),
      ),
      clipBehavior: Clip.antiAlias,
      child: PaddingValue == null
          ? Child
          : Padding(padding: PaddingValue!, child: Child),
    );
  }
}

/// 主题选择器以工作区的实际左右分栏展示浅色、深色和跟随系统。
class WinUiThemePicker extends StatelessWidget {
  const WinUiThemePicker({
    super.key,
    required this.Selected,
    required this.OnChanged,
  });

  final ThemeMode Selected;
  final ValueChanged<ThemeMode>? OnChanged;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return Wrap(
      spacing: 12,
      runSpacing: 10,
      alignment: WrapAlignment.end,
      children: [
        for (final (Mode, Label) in const [
          (ThemeMode.system, '跟随系统'),
          (ThemeMode.light, '浅色'),
          (ThemeMode.dark, '深色'),
        ])
          _Option(T, Mode, Label),
      ],
    );
  }

  Widget _Option(FluentTokens T, ThemeMode Mode, String Label) {
    final Active = Mode == Selected;
    final Action = OnChanged == null ? null : () => OnChanged!(Mode);
    return Semantics(
      button: true,
      label: Label,
      enabled: Action != null,
      selected: Active,
      onTap: Action,
      excludeSemantics: true,
      child: fluent.HoverButton(
        semanticLabel: Label,
        onPressed: Action,
        builder: (Context, States) => Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            AnimatedContainer(
              duration: const Duration(milliseconds: 110),
              width: 72,
              height: 44,
              clipBehavior: Clip.antiAlias,
              foregroundDecoration: BoxDecoration(
                borderRadius: BorderRadius.circular(7),
                border: Border.all(
                  color: Active || States.isHovered
                      ? T.Accent
                      : T.ControlStroke,
                  width: Active ? 2 : 1,
                ),
              ),
              decoration: BoxDecoration(borderRadius: BorderRadius.circular(7)),
              child: Stack(
                fit: StackFit.expand,
                children: [
                  CustomPaint(painter: _ThemePreview(Mode, T.Accent)),
                  if (Active)
                    Positioned(
                      right: 5,
                      bottom: 5,
                      child: CircleAvatar(
                        radius: 7,
                        backgroundColor: T.Accent,
                        child: Icon(
                          fluent.FluentIcons.check_mark,
                          size: 8,
                          color: T.OnAccent,
                        ),
                      ),
                    ),
                ],
              ),
            ),
            const SizedBox(height: 5),
            Text(
              Label,
              style: TextStyle(
                fontSize: 12,
                color: Active ? T.Accent : T.InkSecondary,
                fontWeight: Active ? FontWeight.w600 : FontWeight.w400,
              ),
            ),
          ],
        ),
      ),
    );
  }
}

class _ThemePreview extends CustomPainter {
  const _ThemePreview(this.Mode, this.Accent);

  final ThemeMode Mode;
  final Color Accent;

  @override
  void paint(Canvas CanvasValue, Size SizeValue) {
    void Panel(FluentTokens T) {
      final Fill = Paint();
      CanvasValue.drawRect(
        Offset.zero & SizeValue,
        Fill..color = T.LayerCanvas,
      );
      CanvasValue.drawRect(
        const Rect.fromLTWH(0, 0, 19, 44),
        Fill..color = T.MicaBase,
      );
      void Line(double X, double Y, double Width, double Height, Color Ink) {
        CanvasValue.drawRRect(
          RRect.fromRectAndRadius(
            Rect.fromLTWH(X, Y, Width, Height),
            const Radius.circular(2),
          ),
          Fill..color = Ink,
        );
      }

      Line(4, 8, 11, 3, Accent);
      Line(4, 15, 9, 2, T.InkTertiary.withValues(alpha: 0.48));
      Line(4, 21, 10, 2, T.InkTertiary.withValues(alpha: 0.48));
      Line(25, 8, 17, 3, T.InkSecondary);
      Line(25, 15, 40, 9, T.DividerStroke);
      Line(25, 28, 40, 9, T.DividerStroke);
    }

    if (Mode != ThemeMode.dark) Panel(FluentTokens.Light);
    if (Mode == ThemeMode.light) return;
    CanvasValue.save();
    if (Mode == ThemeMode.system) {
      CanvasValue.clipPath(
        Path()
          ..moveTo(45, 0)
          ..lineTo(72, 0)
          ..lineTo(72, 44)
          ..lineTo(27, 44)
          ..close(),
      );
    }
    Panel(FluentTokens.Dark);
    CanvasValue.restore();
  }

  @override
  bool shouldRepaint(_ThemePreview Old) =>
      Old.Mode != Mode || Old.Accent != Accent;
}

/// 设置分组内的行。窄窗口和大字号下将右侧控件移到下一行。
class WinUiSettingsRow extends StatelessWidget {
  const WinUiSettingsRow({
    super.key,
    required this.Title,
    required this.IconValue,
    this.Description,
    this.Trailing,
    this.OnTap,
  });

  final String Title;
  final IconData IconValue;
  final String? Description;
  final Widget? Trailing;
  final VoidCallback? OnTap;

  Widget _BuildContent(BuildContext Context, FluentTokens T) {
    final Header = Row(
      children: [
        SizedBox(
          width: 22,
          child: Icon(IconValue, size: 17, color: T.InkSecondary),
        ),
        const SizedBox(width: 13),
        Expanded(
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            mainAxisSize: MainAxisSize.min,
            children: [
              Text(
                Title,
                style: TextStyle(
                  fontSize: 14,
                  height: 1.35,
                  fontWeight: FontWeight.w400,
                  color: T.Ink,
                ),
              ),
              if (Description != null && Description!.isNotEmpty) ...[
                const SizedBox(height: 2),
                Text(
                  Description!,
                  style: TextStyle(
                    fontSize: 12,
                    height: 1.35,
                    color: T.InkSecondary,
                  ),
                ),
              ],
            ],
          ),
        ),
      ],
    );
    return LayoutBuilder(
      builder: (Context, Bounds) {
        final Narrow =
            Bounds.maxWidth < 482 * MediaQuery.textScalerOf(Context).scale(1);
        if (Narrow && Trailing != null) {
          return Padding(
            padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 12),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Header,
                const SizedBox(height: 10),
                Align(alignment: Alignment.centerRight, child: Trailing!),
              ],
            ),
          );
        }
        return Padding(
          padding: const EdgeInsets.symmetric(horizontal: 18, vertical: 12),
          child: Row(
            crossAxisAlignment: CrossAxisAlignment.center,
            children: [
              Expanded(child: Header),
              if (Trailing != null) ...[
                const SizedBox(width: 16),
                ConstrainedBox(
                  constraints: BoxConstraints(maxWidth: Bounds.maxWidth * 0.55),
                  child: Trailing!,
                ),
              ],
            ],
          ),
        );
      },
    );
  }

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Content = _BuildContent(Context, T);
    if (OnTap == null) return Content;
    return Semantics(
      button: true,
      label: Title,
      hint: Description,
      onTap: OnTap,
      excludeSemantics: true,
      child: fluent.HoverButton(
        onPressed: OnTap,
        builder: (Context, States) {
          final Bg = States.isPressed
              ? T.SubtlePressed
              : States.isHovered
              ? T.SubtleHover
              : Colors.transparent;
          return AnimatedContainer(
            duration: const Duration(milliseconds: 90),
            color: Bg,
            child: Content,
          );
        },
      ),
    );
  }
}

/// 共用图标、标题和操作列。窄窗口把操作移到说明下方。
class WinUiSettingsCard extends StatelessWidget {
  const WinUiSettingsCard({
    super.key,
    this.IconWidget,
    required this.Title,
    this.Description,
    this.Trailing,
    this.Footer,
    this.OnTap,
    this.BottomSpacing = 10,
    this.AccentIcon = false,
  });

  final Widget? IconWidget;
  final String Title;
  final String? Description;
  final Widget? Trailing;
  final Widget? Footer;
  final VoidCallback? OnTap;
  final double BottomSpacing;
  final bool AccentIcon;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Heading = Column(
      mainAxisSize: MainAxisSize.min,
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        Text(Title, style: TextStyle(fontSize: 14, height: 1.4, color: T.Ink)),
        if (Description != null && Description!.isNotEmpty) ...[
          const SizedBox(height: 3),
          Text(
            Description!,
            style: TextStyle(fontSize: 12, height: 1.45, color: T.InkSecondary),
          ),
        ],
      ],
    );
    final Action =
        Trailing ??
        (OnTap == null
            ? null
            : Icon(
                fluent.FluentIcons.chevron_right,
                size: 11,
                color: T.InkSecondary,
              ));
    final RowContent = Row(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        if (IconWidget != null) ...[
          SizedBox(
            width: 24,
            height: Description == null ? 24 : 40,
            child: Center(
              child: IconTheme(
                data: IconThemeData(
                  size: 18,
                  color: AccentIcon ? T.Accent : T.InkSecondary,
                ),
                child: IconWidget!,
              ),
            ),
          ),
          const SizedBox(width: 12),
        ],
        Expanded(
          child: LayoutBuilder(
            builder: (Context, Bounds) {
              final StackAction =
                  Bounds.maxWidth <
                  440 * MediaQuery.textScalerOf(Context).scale(1);
              return Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Row(
                    children: [
                      Expanded(child: Heading),
                      if (!StackAction && Action != null) ...[
                        const SizedBox(width: 12),
                        Action,
                      ],
                    ],
                  ),
                  if (Footer != null) ...[const SizedBox(height: 12), Footer!],
                  if (StackAction && Action != null) ...[
                    const SizedBox(height: 12),
                    Action,
                  ],
                ],
              );
            },
          ),
        ),
      ],
    );

    Widget BuildStaticSurface(Color Bg) => Container(
      decoration: BoxDecoration(
        color: Bg,
        borderRadius: BorderRadius.circular(10),
        border: Border.all(color: T.CardStroke),
      ),
      padding: const EdgeInsets.symmetric(horizontal: 17, vertical: 13),
      child: RowContent,
    );

    Widget BuildInteractiveSurface(Color Bg) => AnimatedContainer(
      duration: const Duration(milliseconds: 90),
      decoration: BoxDecoration(
        color: Bg,
        borderRadius: BorderRadius.circular(10),
        border: Border.all(color: T.CardStroke),
      ),
      padding: const EdgeInsets.symmetric(horizontal: 17, vertical: 13),
      child: RowContent,
    );

    return Padding(
      padding: EdgeInsets.only(bottom: BottomSpacing),
      child: OnTap == null
          ? BuildStaticSurface(T.CardBg)
          : Semantics(
              button: true,
              label: Title,
              onTap: OnTap,
              excludeSemantics: true,
              child: fluent.HoverButton(
                semanticLabel: Title,
                onPressed: OnTap,
                builder: (Context, States) => BuildInteractiveSurface(
                  States.isHovered || States.isPressed
                      ? T.CardSecondary
                      : T.CardBg,
                ),
              ),
            ),
    );
  }
}

/// Windows 11 Settings 开关卡片。
class WinUiToggleCard extends StatelessWidget {
  const WinUiToggleCard({
    super.key,
    this.IconWidget,
    required this.Title,
    this.Description,
    required this.Value,
    required this.OnChanged,
    this.BottomSpacing = 10,
    this.AccentIcon = false,
  });

  final Widget? IconWidget;
  final String Title;
  final String? Description;
  final bool Value;
  final ValueChanged<bool>? OnChanged;
  final double BottomSpacing;
  final bool AccentIcon;

  @override
  Widget build(BuildContext Context) {
    return WinUiSettingsCard(
      IconWidget: IconWidget,
      Title: Title,
      Description: Description,
      BottomSpacing: BottomSpacing,
      AccentIcon: AccentIcon,
      Trailing: Semantics(
        toggled: Value,
        enabled: OnChanged != null,
        label: Title,
        onTap: OnChanged == null ? null : () => OnChanged!(!Value),
        excludeSemantics: true,
        child: fluent.ToggleSwitch(
          checked: Value,
          onChanged: OnChanged,
          semanticLabel: Title,
        ),
      ),
    );
  }
}

enum WinUiBadgeTone { Neutral, Success, Accent, Warning, Danger }

/// 简洁内联状态指示器（圆点 + 克制状态文字）。
class WinUiStatusBadge extends StatelessWidget {
  const WinUiStatusBadge({
    super.key,
    required this.Label,
    this.Active = false,
    this.Tone,
    this.ShowDot = true,
  });

  final String Label;
  final bool Active;
  final WinUiBadgeTone? Tone;
  final bool ShowDot;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Effective =
        Tone ?? (Active ? WinUiBadgeTone.Success : WinUiBadgeTone.Neutral);
    final Color Dot = switch (Effective) {
      WinUiBadgeTone.Success => T.Success,
      WinUiBadgeTone.Accent => T.Accent,
      WinUiBadgeTone.Warning => T.Warning,
      WinUiBadgeTone.Danger => T.Danger,
      WinUiBadgeTone.Neutral => T.InkTertiary,
    };
    final Color Ink = switch (Effective) {
      WinUiBadgeTone.Success => T.Success,
      WinUiBadgeTone.Accent => T.Accent,
      WinUiBadgeTone.Warning => T.Warning,
      WinUiBadgeTone.Danger => T.Danger,
      WinUiBadgeTone.Neutral => T.InkSecondary,
    };
    return Row(
      mainAxisSize: MainAxisSize.min,
      children: [
        if (ShowDot) ...[
          Container(
            width: 7,
            height: 7,
            decoration: BoxDecoration(shape: BoxShape.circle, color: Dot),
          ),
          const SizedBox(width: 6),
        ],
        Text(
          Label,
          style: TextStyle(
            fontSize: 12.5,
            height: 1.3,
            fontWeight: FontWeight.w400,
            color: Ink,
            fontFeatures: const [FontFeature.tabularFigures()],
          ),
        ),
      ],
    );
  }
}

/// 为窗口操作提供一个可访问性节点。
class WinUiButton extends StatelessWidget {
  const WinUiButton({
    super.key,
    required this.Label,
    required this.OnPressed,
    this.Child,
    this.Accent = false,
    this.Hyperlink = false,
    this.Subtle = false,
    this.Danger = false,
    this.Compact = false,
    this.Style,
  });

  final String Label;
  final VoidCallback? OnPressed;
  final Widget? Child;
  final bool Accent;
  final bool Hyperlink;
  final bool Subtle;
  final bool Danger;
  final bool Compact;
  final fluent.ButtonStyle? Style;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Content = Child ?? Text(Label);
    final Padding = Compact
        ? const EdgeInsets.symmetric(horizontal: 12, vertical: 6)
        : const EdgeInsets.symmetric(horizontal: 16, vertical: 8);
    final EffectiveStyle =
        Style ??
        fluent.ButtonStyle(
          backgroundColor: WidgetStateProperty.resolveWith((States) {
            if (States.isDisabled)
              return Subtle || Hyperlink ? Colors.transparent : T.SubCard;
            if (Accent) {
              if (States.isPressed) return T.AccentPressed;
              if (States.isHovered) return T.AccentHover;
              return T.Accent;
            }
            if (Danger && (States.isHovered || States.isPressed))
              return T.DangerBg;
            if (Subtle || Hyperlink) {
              if (States.isPressed) return T.SubtlePressed;
              return States.isHovered ? T.SubtleHover : Colors.transparent;
            }
            if (States.isPressed) return T.ControlPressed;
            if (States.isHovered) return T.ControlHover;
            return T.ControlBg;
          }),
          foregroundColor: WidgetStateProperty.resolveWith((States) {
            if (States.isDisabled) return T.InkTertiary;
            if (Accent) return T.OnAccent;
            if (Danger) return T.Danger;
            if (Hyperlink) return T.Accent;
            return T.Ink;
          }),
          textStyle: const WidgetStatePropertyAll(
            TextStyle(fontSize: 13, height: 1.4, fontWeight: FontWeight.w400),
          ),
          shape: WidgetStatePropertyAll(
            RoundedRectangleBorder(
              borderRadius: BorderRadius.circular(7),
              side: Accent || Subtle || Hyperlink
                  ? BorderSide.none
                  : BorderSide(color: T.ControlStroke),
            ),
          ),
          padding: WidgetStatePropertyAll(Padding),
        );
    final Widget Button = Hyperlink
        ? fluent.HyperlinkButton(
            onPressed: OnPressed,
            style: EffectiveStyle,
            child: Content,
          )
        : Accent
        ? fluent.FilledButton(
            onPressed: OnPressed,
            style: EffectiveStyle,
            child: Content,
          )
        : fluent.Button(
            onPressed: OnPressed,
            style: EffectiveStyle,
            child: Content,
          );
    return Semantics(
      container: true,
      button: true,
      enabled: OnPressed != null,
      label: Label,
      onTap: OnPressed,
      excludeSemantics: true,
      child: Button,
    );
  }
}

/// WinUI 3 图标命令按钮。
class WinUiIconButton extends StatelessWidget {
  const WinUiIconButton({
    super.key,
    required this.Label,
    required this.IconValue,
    required this.OnPressed,
    this.Outlined = false,
    this.SizeValue = 32,
    this.IconSize = 14,
  });

  final String Label;
  final IconData IconValue;
  final VoidCallback? OnPressed;
  final bool Outlined;
  final double SizeValue;
  final double IconSize;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return Tooltip(
      message: Label,
      excludeFromSemantics: true,
      child: Semantics(
        button: true,
        enabled: OnPressed != null,
        label: Label,
        onTap: OnPressed,
        excludeSemantics: true,
        child: fluent.HoverButton(
          semanticLabel: Label,
          onPressed: OnPressed,
          builder: (Context, States) {
            final Disabled = OnPressed == null;
            final Bg = Disabled
                ? Colors.transparent
                : States.isPressed
                ? (Outlined ? T.ControlPressed : T.SubtlePressed)
                : States.isHovered
                ? (Outlined ? T.ControlHover : T.SubtleHover)
                : (Outlined ? T.ControlBg : Colors.transparent);
            return AnimatedContainer(
              duration: const Duration(milliseconds: 100),
              width: SizeValue,
              height: SizeValue,
              decoration: BoxDecoration(
                color: Bg,
                borderRadius: BorderRadius.circular(6),
                border: Outlined
                    ? Border.all(color: T.ControlBottomStroke)
                    : null,
              ),
              child: Center(
                child: Icon(
                  IconValue,
                  size: IconSize,
                  color: Disabled ? T.InkTertiary : T.Ink,
                ),
              ),
            );
          },
        ),
      ),
    );
  }
}

/// WinUI 3 官方 `SelectorBar`（扁平页签 + 底部 3px 主题蓝指示条）。
class WinUiSelectorBar<T> extends StatelessWidget {
  const WinUiSelectorBar({
    super.key,
    required this.Segments,
    required this.Selected,
    required this.OnChanged,
    this.ShowDivider = true,
  });

  final List<({T Value, String Label, IconData? Icon})> Segments;
  final T Selected;
  final ValueChanged<T>? OnChanged;
  final bool ShowDivider;

  @override
  Widget build(BuildContext Context) {
    final Tokens = FluentTokens.FromContext(Context);
    return Column(
      mainAxisSize: MainAxisSize.min,
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        SingleChildScrollView(
          scrollDirection: Axis.horizontal,
          child: Row(
            mainAxisSize: MainAxisSize.min,
            children: [
              for (final Item in Segments)
                _SelectorBarItem<T>(
                  Tokens: Tokens,
                  Label: Item.Label,
                  IconValue: Item.Icon,
                  Active: Item.Value == Selected,
                  OnTap: OnChanged == null
                      ? null
                      : () => OnChanged!(Item.Value),
                ),
            ],
          ),
        ),
        if (ShowDivider) Container(height: 1, color: Tokens.DividerStroke),
      ],
    );
  }
}

class _SelectorBarItem<T> extends StatelessWidget {
  const _SelectorBarItem({
    required this.Tokens,
    required this.Label,
    required this.IconValue,
    required this.Active,
    required this.OnTap,
  });

  final FluentTokens Tokens;
  final String Label;
  final IconData? IconValue;
  final bool Active;
  final VoidCallback? OnTap;

  @override
  Widget build(BuildContext Context) => Padding(
    padding: const EdgeInsets.only(right: 4),
    child: Semantics(
      button: true,
      selected: Active,
      label: Label,
      onTap: OnTap,
      excludeSemantics: true,
      child: fluent.HoverButton(
        semanticLabel: Label,
        onPressed: OnTap,
        builder: (Context, States) {
          final Bg = States.isPressed
              ? Tokens.SubtlePressed
              : States.isHovered
              ? Tokens.SubtleHover
              : Colors.transparent;
          return AnimatedContainer(
            duration: const Duration(milliseconds: 100),
            constraints: const BoxConstraints(minHeight: 38),
            padding: const EdgeInsets.symmetric(horizontal: 12),
            decoration: BoxDecoration(
              color: Bg,
              borderRadius: BorderRadius.circular(6),
            ),
            child: Stack(
              alignment: Alignment.center,
              children: [
                Row(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    if (IconValue != null) ...[
                      Icon(
                        IconValue,
                        size: 14,
                        color: Active ? Tokens.Accent : Tokens.InkSecondary,
                      ),
                      const SizedBox(width: 7),
                    ],
                    Text(
                      Label,
                      style: TextStyle(
                        fontSize: 13.5,
                        fontWeight: Active ? FontWeight.w700 : FontWeight.w400,
                        color: Active ? Tokens.Accent : Tokens.InkSecondary,
                      ),
                    ),
                  ],
                ),
                if (Active)
                  Positioned(
                    bottom: 0,
                    child: Container(
                      width: 18,
                      height: 3,
                      decoration: BoxDecoration(
                        color: Tokens.Accent,
                        borderRadius: BorderRadius.circular(2),
                      ),
                    ),
                  ),
              ],
            ),
          );
        },
      ),
    ),
  );
}

/// WinUI 3 现代凹槽式分段切换控件（用于 Settings 行内选项，单一整体轨道 + 选中浮起胶囊）。
class WinUiSegmentedControl<T> extends StatelessWidget {
  const WinUiSegmentedControl({
    super.key,
    required this.Segments,
    required this.Selected,
    required this.OnChanged,
  });

  final List<({T Value, String Label, IconData? Icon})> Segments;
  final T Selected;
  final ValueChanged<T>? OnChanged;

  @override
  Widget build(BuildContext Context) {
    final Tokens = FluentTokens.FromContext(Context);
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    return Container(
      padding: const EdgeInsets.all(3),
      decoration: BoxDecoration(
        color: Dark ? Tokens.MicaBase : Tokens.SubCard,
        borderRadius: BorderRadius.circular(6),
        border: Border.all(color: Tokens.DividerStroke),
      ),
      child: Wrap(
        spacing: 2,
        runSpacing: 3,
        children: [
          for (var I = 0; I < Segments.length; I++) ...[
            _WinUiChoicePill<T>(
              Tokens: Tokens,
              Dark: Dark,
              Label: Segments[I].Label,
              IconValue: Segments[I].Icon,
              Active: Segments[I].Value == Selected,
              OnTap: OnChanged == null
                  ? null
                  : () => OnChanged!(Segments[I].Value),
            ),
          ],
        ],
      ),
    );
  }
}

class _WinUiChoicePill<T> extends StatelessWidget {
  const _WinUiChoicePill({
    required this.Tokens,
    required this.Dark,
    required this.Label,
    required this.IconValue,
    required this.Active,
    required this.OnTap,
  });

  final FluentTokens Tokens;
  final bool Dark;
  final String Label;
  final IconData? IconValue;
  final bool Active;
  final VoidCallback? OnTap;

  @override
  Widget build(BuildContext Context) => Semantics(
    button: true,
    selected: Active,
    label: Label,
    onTap: OnTap,
    excludeSemantics: true,
    child: fluent.HoverButton(
      semanticLabel: Label,
      onPressed: OnTap,
      builder: (Context, States) {
        final ActiveBg = Dark ? Tokens.SubCard : Tokens.CardBg;
        final Bg = Active
            ? ActiveBg
            : States.isPressed
            ? Tokens.SubtlePressed
            : States.isHovered
            ? Tokens.SubtleHover
            : Colors.transparent;
        return AnimatedContainer(
          duration: const Duration(milliseconds: 110),
          constraints: const BoxConstraints(minHeight: 27),
          padding: const EdgeInsets.symmetric(horizontal: 11, vertical: 3),
          decoration: BoxDecoration(
            color: Bg,
            borderRadius: BorderRadius.circular(4),
            border: Active
                ? Border.all(
                    color: Dark ? Tokens.ControlStroke : Tokens.CardStroke,
                  )
                : Border.all(color: Colors.transparent),
            boxShadow: Active && !Dark
                ? const [
                    BoxShadow(
                      color: Color(0x0F000000),
                      blurRadius: 2,
                      offset: Offset(0, 1),
                    ),
                  ]
                : null,
          ),
          child: Row(
            mainAxisSize: MainAxisSize.min,
            children: [
              if (IconValue != null) ...[
                Icon(
                  IconValue,
                  size: 13,
                  color: Active ? Tokens.Accent : Tokens.InkSecondary,
                ),
                const SizedBox(width: 6),
              ],
              Text(
                Label,
                style: TextStyle(
                  fontSize: 12.5,
                  fontWeight: Active ? FontWeight.w600 : FontWeight.w400,
                  color: Active ? Tokens.Accent : Tokens.InkSecondary,
                ),
              ),
            ],
          ),
        );
      },
    ),
  );
}

/// 键值属性行。
class WinUiKeyValueRow extends StatelessWidget {
  const WinUiKeyValueRow({
    super.key,
    required this.Label,
    required this.Value,
    this.Trailing,
    this.Highlight = false,
    this.Divider = false,
  });

  final String Label;
  final String Value;
  final Widget? Trailing;
  final bool Highlight;
  final bool Divider;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return Column(
      mainAxisSize: MainAxisSize.min,
      children: [
        Padding(
          padding: const EdgeInsets.symmetric(vertical: 9),
          child: Row(
            children: [
              Text(
                Label,
                style: TextStyle(
                  fontSize: 13,
                  fontWeight: FontWeight.w400,
                  color: T.InkSecondary,
                ),
              ),
              const SizedBox(width: 16),
              Expanded(
                child: Align(
                  alignment: Alignment.centerRight,
                  child:
                      Trailing ??
                      Text(
                        Value,
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                        textAlign: TextAlign.end,
                        style: TextStyle(
                          fontSize: 13,
                          fontWeight: FontWeight.w400,
                          color: Highlight ? T.Accent : T.Ink,
                          fontFeatures: const [FontFeature.tabularFigures()],
                        ),
                      ),
                ),
              ),
            ],
          ),
        ),
        if (Divider) Container(height: 1, color: T.DividerStroke),
      ],
    );
  }
}

/// 共享面板卡片装饰。
BoxDecoration WinUiCardDecoration(BuildContext Context, {double Radius = 10}) {
  final T = FluentTokens.FromContext(Context);
  return BoxDecoration(
    color: T.CardBg,
    borderRadius: BorderRadius.circular(Radius),
    border: Border.all(color: T.CardStroke),
  );
}
