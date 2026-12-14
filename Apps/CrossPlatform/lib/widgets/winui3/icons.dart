import 'dart:math' as math;

import 'package:material_ui/material_ui.dart';

import '../../mobile/coloros_icons.dart';
import '../../os_icons.dart';
import 'tokens.dart';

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
