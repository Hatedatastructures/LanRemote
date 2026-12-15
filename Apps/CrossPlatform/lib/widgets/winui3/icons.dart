import 'dart:math' as math;

import 'package:material_ui/material_ui.dart';

import '../../os_icons.dart';
import '../../workspace_icons.dart';
import 'tokens.dart';

/// 已知平台使用对应系统标记，只有未知系统才回退到设备类型图标。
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
    final Type = System.trim().toLowerCase();
    final T = FluentTokens.FromContext(Context);
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Brand = switch (Type) {
      _ when Type.contains('android') => OsBrandIcons.Android,
      _
          when Type.contains('mac') ||
              Type.contains('darwin') ||
              Type.contains('ios') ||
              Type.contains('iphone') ||
              Type.contains('ipad') ||
              Type.contains('apple') =>
        OsBrandIcons.Apple,
      _ when Type.startsWith('win') || Type.contains('windows') =>
        OsBrandIcons.Windows,
      _ when Type.contains('ubuntu') => OsBrandIcons.Ubuntu,
      _ when Type.contains('debian') => OsBrandIcons.Debian,
      _ when Type.contains('fedora') => OsBrandIcons.Fedora,
      _ when Type.contains('arch linux') || Type.contains('archlinux') =>
        OsBrandIcons.ArchLinux,
      _ when Type.contains('linux') => OsBrandIcons.Linux,
      _ => null,
    };
    final Ink = switch (Brand) {
      OsBrandIcons.Windows =>
        Dark ? const Color(0xff58baff) : const Color(0xff0876da),
      OsBrandIcons.Android =>
        Dark ? const Color(0xff63d6a2) : const Color(0xff128358),
      OsBrandIcons.Ubuntu => const Color(0xffe95420),
      OsBrandIcons.Debian => const Color(0xffd5275e),
      OsBrandIcons.Fedora || OsBrandIcons.ArchLinux => T.Accent,
      _ => ColorOverride ?? T.Ink,
    };
    final Mark = Brand == null
        ? Icon(
            Type.contains('tablet')
                ? WorkspaceSymbols.Tablet
                : Type.contains('mobile') ||
                      Type.contains('phone') ||
                      Type.contains('harmony')
                ? WorkspaceSymbols.Smartphone
                : WorkspaceSymbols.Laptop,
            color: Ink,
            size: SizeValue,
          )
        : OsSvgIcon(Data: Brand, ColorValue: Ink, SizeValue: SizeValue);
    return Type.isEmpty ? Mark : Tooltip(message: System, child: Mark);
  }
}

/// 顶栏两枚图标共用 24 DIP 网格，轮廓与系统窗口按钮对齐。
class WirelessDisplayIcon extends StatelessWidget {
  const WirelessDisplayIcon({
    super.key,
    required this.Ink,
    this.SizeValue = 22,
  });
  final Color Ink;
  final double SizeValue;

  @override
  Widget build(BuildContext Context) => CustomPaint(
    size: Size.square(SizeValue),
    painter: _ToolbarPainter(Ink, Account: false),
  );
}

class AccountAvatar extends StatelessWidget {
  const AccountAvatar({super.key, required this.User, required this.Ink});
  final String User;
  final Color Ink;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return SizedBox.square(
      dimension: 22,
      child: Stack(
        children: [
          Positioned.fill(
            child: CustomPaint(painter: _ToolbarPainter(Ink, Account: true)),
          ),
          if (User.trim().isNotEmpty)
            Positioned(
              right: 0,
              bottom: 1,
              child: DecoratedBox(
                decoration: BoxDecoration(
                  shape: BoxShape.circle,
                  color: T.Accent,
                  border: Border.all(color: T.MicaBase, width: 1.5),
                ),
                child: const SizedBox.square(dimension: 5),
              ),
            ),
        ],
      ),
    );
  }
}

class _ToolbarPainter extends CustomPainter {
  const _ToolbarPainter(this.Ink, {required this.Account});
  final Color Ink;
  final bool Account;

  @override
  void paint(Canvas CanvasValue, Size SizeValue) {
    CanvasValue.save();
    CanvasValue.scale(SizeValue.width / 24);
    final Pen = Paint()
      ..color = Ink
      ..style = PaintingStyle.stroke
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round
      ..strokeWidth = 1.65;
    if (Account) {
      CanvasValue.drawCircle(const Offset(12, 6.8), 4, Pen);
      final Profile = Path()
        ..moveTo(6.5, 14)
        ..lineTo(17.5, 14)
        ..quadraticBezierTo(20, 14, 19.5, 16.1)
        ..cubicTo(18.2, 23.3, 5.8, 23.3, 4.5, 16.1)
        ..quadraticBezierTo(4, 14, 6.5, 14)
        ..close();
      CanvasValue.drawPath(Profile, Pen);
    } else {
      final Back = Path()
        ..moveTo(6, 6)
        ..quadraticBezierTo(6, 3.5, 8.5, 3.5)
        ..lineTo(19.5, 3.5)
        ..quadraticBezierTo(22, 3.5, 22, 6)
        ..lineTo(22, 13)
        ..quadraticBezierTo(22, 15.5, 19.5, 15.5);
      CanvasValue.drawPath(Back, Pen);
      CanvasValue.drawRRect(
        RRect.fromRectAndRadius(
          const Rect.fromLTRB(2, 8, 17, 20.5),
          const Radius.circular(2.5),
        ),
        Pen,
      );
      CanvasValue.drawLine(const Offset(8, 17.7), const Offset(11, 17.7), Pen);
    }
    CanvasValue.restore();
  }

  @override
  bool shouldRepaint(_ToolbarPainter Old) =>
      Old.Ink != Ink || Old.Account != Account;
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

class FluentLineIcon extends StatelessWidget {
  const FluentLineIcon(
    this.Glyph, {
    super.key,
    this.SizeValue = 17,
    this.ColorValue,
    this.Active = false,
  });

  final IconData Glyph;
  final double SizeValue;
  final Color? ColorValue;
  final bool Active;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return Icon(
      Glyph,
      size: SizeValue,
      color: ColorValue ?? (Active ? T.Accent : T.InkSecondary),
    );
  }
}
