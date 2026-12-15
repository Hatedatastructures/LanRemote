import 'dart:math' as math;

import 'package:material_ui/material_ui.dart';

/// OPPO ColorOS 风格扁平双色几何图标类型。
enum ColorOsGlyph {
  Devices,
  Tasks,
  Settings,
  ScreenWall,
  SessionPool,
  TeamShield,
  Assist,
  Add,
  Refresh,
  Radar,
  Desktop,
  Terminal,
  Files,
  Account,
  Relay,
  Lock,
  Haptics,
  Bell,
  Fingerprint,
  Search,
  ChevronRight,
  More,
  Play,
  ScreenOff,
  WirelessDebug,
  Battery,
  Developer,
  Clean,
  Back,
  PersonAdd,
  Close,
}

/// 自绘扁平双色几何矢量图标（1.9px 圆头描边 + 柔和扁平色块填充，替代原生 Material 图标）。
class ColorOsIcon extends StatelessWidget {
  const ColorOsIcon(
    this.Glyph, {
    super.key,
    required this.ColorValue,
    this.Size = 22,
    this.Filled = true,
    this.StrokeWidth,
  });

  final ColorOsGlyph Glyph;
  final Color ColorValue;
  final double Size;
  final bool Filled;
  final double? StrokeWidth;

  @override
  Widget build(BuildContext Context) => SizedBox.square(
    dimension: Size,
    child: CustomPaint(
      painter: _ColorOsIconPainter(
        Glyph: Glyph,
        StrokeColor: ColorValue,
        FillColor: Filled ? ColorValue.withValues(alpha: 0.16) : Colors.transparent,
        StrokeWidth: StrokeWidth,
      ),
    ),
  );
}

class _ColorOsIconPainter extends CustomPainter {
  const _ColorOsIconPainter({
    required this.Glyph,
    required this.StrokeColor,
    required this.FillColor,
    this.StrokeWidth,
  });

  final ColorOsGlyph Glyph;
  final Color StrokeColor;
  final Color FillColor;
  final double? StrokeWidth;

  @override
  void paint(Canvas CanvasValue, Size SizeValue) {
    final W = SizeValue.width;
    final H = SizeValue.height;
    final S = math.min(W, H);
    final Stroke = Paint()
      ..color = StrokeColor
      ..style = PaintingStyle.stroke
      ..strokeWidth = StrokeWidth ?? (S * 0.088).clamp(1.6, 2.5)
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round;
    final Fill = Paint()
      ..color = FillColor
      ..style = PaintingStyle.fill;
    final Solid = Paint()
      ..color = StrokeColor
      ..style = PaintingStyle.fill;

    Rect Box(double L, double T, double R, double B) =>
        Rect.fromLTRB(L * W, T * H, R * W, B * H);
    RRect RoundBox(double L, double T, double R, double B, double Rad) =>
        RRect.fromRectAndRadius(Box(L, T, R, B), Radius.circular(Rad * S));
    Offset Pt(double X, double Y) => Offset(X * W, Y * H);

    switch (Glyph) {
      case ColorOsGlyph.Devices:
        final Monitor = RoundBox(0.1, 0.18, 0.72, 0.64, 0.11);
        CanvasValue.drawRRect(Monitor, Fill);
        CanvasValue.drawRRect(Monitor, Stroke);
        CanvasValue.drawLine(Pt(0.32, 0.76), Pt(0.52, 0.76), Stroke);
        CanvasValue.drawLine(Pt(0.41, 0.64), Pt(0.41, 0.76), Stroke);
        final Phone = RoundBox(0.62, 0.36, 0.90, 0.84, 0.09);
        CanvasValue.drawRRect(Phone, Paint()..color = StrokeColor.withValues(alpha: 0.14));
        CanvasValue.drawRRect(Phone, Stroke);
        CanvasValue.drawCircle(Pt(0.76, 0.75), S * 0.032, Solid);

      case ColorOsGlyph.Tasks:
        final CircleRect = Box(0.14, 0.14, 0.86, 0.86);
        CanvasValue.drawOval(CircleRect, Fill);
        CanvasValue.drawArc(CircleRect, -math.pi * 0.25, math.pi * 1.85, false, Stroke);
        final Check = Path()
          ..moveTo(0.34 * W, 0.51 * H)
          ..lineTo(0.46 * W, 0.63 * H)
          ..lineTo(0.72 * W, 0.35 * H);
        CanvasValue.drawPath(Check, Stroke);

      case ColorOsGlyph.Settings:
        final Outer = Path();
        for (var I = 0; I < 6; ++I) {
          final Angle = (I * math.pi / 3) - math.pi / 6;
          final X = 0.5 + 0.36 * math.cos(Angle);
          final Y = 0.5 + 0.36 * math.sin(Angle);
          if (I == 0) {
            Outer.moveTo(X * W, Y * H);
          } else {
            Outer.lineTo(X * W, Y * H);
          }
        }
        Outer.close();
        CanvasValue.drawPath(Outer, Fill);
        CanvasValue.drawPath(Outer, Stroke);
        CanvasValue.drawCircle(Pt(0.5, 0.5), S * 0.14, Stroke);

      case ColorOsGlyph.ScreenWall:
        final Tiles = [
          RoundBox(0.12, 0.12, 0.45, 0.45, 0.10),
          RoundBox(0.55, 0.12, 0.88, 0.45, 0.10),
          RoundBox(0.12, 0.55, 0.45, 0.88, 0.10),
          RoundBox(0.55, 0.55, 0.88, 0.88, 0.10),
        ];
        CanvasValue.drawRRect(Tiles[0], Solid);
        CanvasValue.drawRRect(Tiles[1], Fill);
        CanvasValue.drawRRect(Tiles[2], Fill);
        CanvasValue.drawRRect(Tiles[3], Fill);
        for (var I = 1; I < 4; ++I) {
          CanvasValue.drawRRect(Tiles[I], Stroke);
        }

      case ColorOsGlyph.SessionPool:
        final Back = RoundBox(0.24, 0.14, 0.88, 0.62, 0.10);
        final Front = RoundBox(0.12, 0.34, 0.76, 0.84, 0.10);
        CanvasValue.drawRRect(Back, Stroke);
        CanvasValue.drawRRect(Front, Fill);
        CanvasValue.drawRRect(Front, Stroke);
        CanvasValue.drawLine(Pt(0.24, 0.50), Pt(0.54, 0.50), Stroke);

      case ColorOsGlyph.TeamShield:
        final Shield = Path()
          ..moveTo(0.50 * W, 0.11 * H)
          ..lineTo(0.84 * W, 0.24 * H)
          ..lineTo(0.84 * W, 0.50 * H)
          ..quadraticBezierTo(0.84 * W, 0.76 * H, 0.50 * W, 0.89 * H)
          ..quadraticBezierTo(0.16 * W, 0.76 * H, 0.16 * W, 0.50 * H)
          ..lineTo(0.16 * W, 0.24 * H)
          ..close();
        CanvasValue.drawPath(Shield, Fill);
        CanvasValue.drawPath(Shield, Stroke);
        final Check = Path()
          ..moveTo(0.36 * W, 0.50 * H)
          ..lineTo(0.46 * W, 0.60 * H)
          ..lineTo(0.65 * W, 0.40 * H);
        CanvasValue.drawPath(Check, Stroke);

      case ColorOsGlyph.Assist:
        // 现代远程协助跨屏互联图标：左下与右上双圆角节点 + 双向互联弧线
        final TopRight = RoundBox(0.50, 0.14, 0.86, 0.48, 0.11);
        final BottomLeft = RoundBox(0.14, 0.52, 0.50, 0.86, 0.11);
        CanvasValue.drawRRect(TopRight, Fill);
        CanvasValue.drawRRect(TopRight, Stroke);
        CanvasValue.drawRRect(BottomLeft, Fill);
        CanvasValue.drawRRect(BottomLeft, Stroke);
        // 左上互联弧线
        CanvasValue.drawArc(
          Box(0.17, 0.17, 0.62, 0.62),
          math.pi,
          math.pi * 0.5,
          false,
          Stroke,
        );
        // 右下互联弧线
        CanvasValue.drawArc(
          Box(0.38, 0.38, 0.83, 0.83),
          0,
          math.pi * 0.5,
          false,
          Stroke,
        );

      case ColorOsGlyph.Add:
        CanvasValue.drawLine(Pt(0.50, 0.20), Pt(0.50, 0.80), Stroke);
        CanvasValue.drawLine(Pt(0.20, 0.50), Pt(0.80, 0.50), Stroke);

      case ColorOsGlyph.Refresh:
        CanvasValue.drawArc(Box(0.18, 0.18, 0.82, 0.82), -math.pi * 0.65, math.pi * 1.55, false, Stroke);
        final Arrow = Path()
          ..moveTo(0.66 * W, 0.16 * H)
          ..lineTo(0.82 * W, 0.24 * H)
          ..lineTo(0.72 * W, 0.40 * H);
        CanvasValue.drawPath(Arrow, Stroke);

      case ColorOsGlyph.Radar:
        CanvasValue.drawCircle(Pt(0.50, 0.50), S * 0.36, Fill);
        CanvasValue.drawArc(Box(0.14, 0.14, 0.86, 0.86), -math.pi * 0.8, math.pi * 1.4, false, Stroke);
        CanvasValue.drawArc(Box(0.28, 0.28, 0.72, 0.72), -math.pi * 0.5, math.pi * 1.35, false, Stroke);
        CanvasValue.drawCircle(Pt(0.50, 0.50), S * 0.075, Solid);

      case ColorOsGlyph.Desktop:
        final Screen = RoundBox(0.12, 0.18, 0.88, 0.68, 0.11);
        CanvasValue.drawRRect(Screen, Fill);
        CanvasValue.drawRRect(Screen, Stroke);
        CanvasValue.drawLine(Pt(0.36, 0.82), Pt(0.64, 0.82), Stroke);
        CanvasValue.drawLine(Pt(0.50, 0.68), Pt(0.50, 0.82), Stroke);

      case ColorOsGlyph.Terminal:
        final Frame = RoundBox(0.12, 0.18, 0.88, 0.82, 0.12);
        CanvasValue.drawRRect(Frame, Fill);
        CanvasValue.drawRRect(Frame, Stroke);
        final Prompt = Path()
          ..moveTo(0.28 * W, 0.40 * H)
          ..lineTo(0.42 * W, 0.52 * H)
          ..lineTo(0.28 * W, 0.64 * H);
        CanvasValue.drawPath(Prompt, Stroke);
        CanvasValue.drawLine(Pt(0.52, 0.64), Pt(0.70, 0.64), Stroke);

      case ColorOsGlyph.Files:
        final Folder = Path()
          ..moveTo(0.14 * W, 0.30 * H)
          ..quadraticBezierTo(0.14 * W, 0.22 * H, 0.22 * W, 0.22 * H)
          ..lineTo(0.40 * W, 0.22 * H)
          ..lineTo(0.48 * W, 0.31 * H)
          ..lineTo(0.78 * W, 0.31 * H)
          ..quadraticBezierTo(0.86 * W, 0.31 * H, 0.86 * W, 0.39 * H)
          ..lineTo(0.86 * W, 0.72 * H)
          ..quadraticBezierTo(0.86 * W, 0.80 * H, 0.78 * W, 0.80 * H)
          ..lineTo(0.22 * W, 0.80 * H)
          ..quadraticBezierTo(0.14 * W, 0.80 * H, 0.14 * W, 0.72 * H)
          ..close();
        CanvasValue.drawPath(Folder, Fill);
        CanvasValue.drawPath(Folder, Stroke);

      case ColorOsGlyph.Account:
        CanvasValue.drawCircle(Pt(0.50, 0.34), S * 0.16, Fill);
        CanvasValue.drawCircle(Pt(0.50, 0.34), S * 0.16, Stroke);
        final Body = Path()
          ..moveTo(0.20 * W, 0.82 * H)
          ..quadraticBezierTo(0.22 * W, 0.60 * H, 0.50 * W, 0.60 * H)
          ..quadraticBezierTo(0.78 * W, 0.60 * H, 0.80 * W, 0.82 * H);
        CanvasValue.drawPath(Body, Fill);
        CanvasValue.drawPath(Body, Stroke);

      case ColorOsGlyph.Relay:
        final Top = RoundBox(0.14, 0.18, 0.86, 0.44, 0.09);
        final Bot = RoundBox(0.14, 0.56, 0.86, 0.82, 0.09);
        CanvasValue.drawRRect(Top, Fill);
        CanvasValue.drawRRect(Top, Stroke);
        CanvasValue.drawRRect(Bot, Fill);
        CanvasValue.drawRRect(Bot, Stroke);
        CanvasValue.drawCircle(Pt(0.28, 0.31), S * 0.04, Solid);
        CanvasValue.drawCircle(Pt(0.28, 0.69), S * 0.04, Solid);
        CanvasValue.drawLine(Pt(0.52, 0.31), Pt(0.72, 0.31), Stroke);
        CanvasValue.drawLine(Pt(0.52, 0.69), Pt(0.72, 0.69), Stroke);

      case ColorOsGlyph.Lock:
        CanvasValue.drawArc(Box(0.32, 0.15, 0.68, 0.52), math.pi, math.pi, false, Stroke);
        CanvasValue.drawLine(Pt(0.32, 0.34), Pt(0.32, 0.44), Stroke);
        CanvasValue.drawLine(Pt(0.68, 0.34), Pt(0.68, 0.44), Stroke);
        final Body = RoundBox(0.20, 0.44, 0.80, 0.84, 0.12);
        CanvasValue.drawRRect(Body, Fill);
        CanvasValue.drawRRect(Body, Stroke);
        CanvasValue.drawCircle(Pt(0.50, 0.64), S * 0.055, Solid);

      case ColorOsGlyph.Haptics:
        final Phone = RoundBox(0.32, 0.18, 0.68, 0.82, 0.10);
        CanvasValue.drawRRect(Phone, Fill);
        CanvasValue.drawRRect(Phone, Stroke);
        CanvasValue.drawLine(Pt(0.18, 0.34), Pt(0.18, 0.66), Stroke);
        CanvasValue.drawLine(Pt(0.82, 0.34), Pt(0.82, 0.66), Stroke);

      case ColorOsGlyph.Bell:
        final Dome = Path()
          ..moveTo(0.26 * W, 0.66 * H)
          ..lineTo(0.26 * W, 0.44 * H)
          ..quadraticBezierTo(0.26 * W, 0.18 * H, 0.50 * W, 0.18 * H)
          ..quadraticBezierTo(0.74 * W, 0.18 * H, 0.74 * W, 0.44 * H)
          ..lineTo(0.74 * W, 0.66 * H)
          ..lineTo(0.82 * W, 0.72 * H)
          ..lineTo(0.18 * W, 0.72 * H)
          ..close();
        CanvasValue.drawPath(Dome, Fill);
        CanvasValue.drawPath(Dome, Stroke);
        CanvasValue.drawArc(Box(0.41, 0.72, 0.59, 0.86), 0, math.pi, false, Stroke);

      case ColorOsGlyph.Fingerprint:
        CanvasValue.drawArc(Box(0.16, 0.14, 0.84, 0.86), math.pi * 1.12, math.pi * 0.76, false, Stroke);
        CanvasValue.drawArc(Box(0.28, 0.26, 0.72, 0.78), math.pi * 1.05, math.pi * 1.15, false, Stroke);
        CanvasValue.drawArc(Box(0.39, 0.38, 0.61, 0.74), math.pi * 0.9, math.pi * 1.35, false, Stroke);
        CanvasValue.drawLine(Pt(0.50, 0.52), Pt(0.50, 0.76), Stroke);

      case ColorOsGlyph.Search:
        CanvasValue.drawCircle(Pt(0.45, 0.45), S * 0.27, Fill);
        CanvasValue.drawCircle(Pt(0.45, 0.45), S * 0.27, Stroke);
        CanvasValue.drawLine(Pt(0.66, 0.66), Pt(0.84, 0.84), Stroke);

      case ColorOsGlyph.ChevronRight:
        final Chev = Path()
          ..moveTo(0.38 * W, 0.26 * H)
          ..lineTo(0.64 * W, 0.50 * H)
          ..lineTo(0.38 * W, 0.74 * H);
        CanvasValue.drawPath(Chev, Stroke);

      case ColorOsGlyph.More:
        CanvasValue.drawCircle(Pt(0.24, 0.50), S * 0.065, Solid);
        CanvasValue.drawCircle(Pt(0.50, 0.50), S * 0.065, Solid);
        CanvasValue.drawCircle(Pt(0.76, 0.50), S * 0.065, Solid);

      case ColorOsGlyph.Play:
        final Tri = Path()
          ..moveTo(0.32 * W, 0.22 * H)
          ..lineTo(0.78 * W, 0.50 * H)
          ..lineTo(0.32 * W, 0.78 * H)
          ..close();
        CanvasValue.drawPath(Tri, Solid);

      case ColorOsGlyph.ScreenOff:
        final Phone = RoundBox(0.27, 0.07, 0.73, 0.93, 0.1);
        CanvasValue.drawRRect(Phone, Fill);
        CanvasValue.drawRRect(Phone, Stroke);
        CanvasValue.drawLine(Pt(0.45, 0.81), Pt(0.55, 0.81), Stroke);
        CanvasValue.drawLine(Pt(0.1, 0.12), Pt(0.9, 0.88), Stroke);
      case ColorOsGlyph.WirelessDebug:
        for (final Radius in [0.34, 0.55]) {
          CanvasValue.drawArc(
            Rect.fromCircle(center: Pt(0.5, 0.68), radius: Radius * S),
            -math.pi * 0.75,
            math.pi / 2,
            false,
            Stroke,
          );
        }
        CanvasValue.drawLine(Pt(0.38, 0.59), Pt(0.23, 0.74), Stroke);
        CanvasValue.drawLine(Pt(0.23, 0.74), Pt(0.38, 0.89), Stroke);
        CanvasValue.drawLine(Pt(0.62, 0.59), Pt(0.77, 0.74), Stroke);
        CanvasValue.drawLine(Pt(0.77, 0.74), Pt(0.62, 0.89), Stroke);
      case ColorOsGlyph.Battery:
        final Shell = RoundBox(0.07, 0.25, 0.82, 0.75, 0.1);
        CanvasValue.drawRRect(Shell, Fill);
        CanvasValue.drawRRect(Shell, Stroke);
        CanvasValue.drawLine(Pt(0.95, 0.43), Pt(0.95, 0.57), Stroke);
        CanvasValue.drawRRect(RoundBox(0.19, 0.37, 0.55, 0.63, 0.04), Solid);
      case ColorOsGlyph.Developer:
        CanvasValue.drawLine(Pt(0.29, 0.27), Pt(0.08, 0.5), Stroke);
        CanvasValue.drawLine(Pt(0.08, 0.5), Pt(0.29, 0.73), Stroke);
        CanvasValue.drawLine(Pt(0.71, 0.27), Pt(0.92, 0.5), Stroke);
        CanvasValue.drawLine(Pt(0.92, 0.5), Pt(0.71, 0.73), Stroke);
        CanvasValue.drawLine(Pt(0.58, 0.14), Pt(0.42, 0.86), Stroke);
      case ColorOsGlyph.Clean:
        CanvasValue.drawLine(Pt(0.22, 0.78), Pt(0.78, 0.22), Stroke);
        CanvasValue.drawCircle(Pt(0.32, 0.32), S * 0.06, Solid);
        CanvasValue.drawCircle(Pt(0.72, 0.68), S * 0.08, Fill);
        CanvasValue.drawCircle(Pt(0.72, 0.68), S * 0.08, Stroke);

      case ColorOsGlyph.Back:
        final Arrow = Path()
          ..moveTo(0.60 * W, 0.22 * H)
          ..lineTo(0.32 * W, 0.50 * H)
          ..lineTo(0.60 * W, 0.78 * H);
        CanvasValue.drawPath(Arrow, Stroke);

      case ColorOsGlyph.PersonAdd:
        CanvasValue.drawCircle(Pt(0.40, 0.34), S * 0.14, Fill);
        CanvasValue.drawCircle(Pt(0.40, 0.34), S * 0.14, Stroke);
        final Body = Path()
          ..moveTo(0.14 * W, 0.80 * H)
          ..quadraticBezierTo(0.16 * W, 0.60 * H, 0.40 * W, 0.60 * H)
          ..quadraticBezierTo(0.62 * W, 0.60 * H, 0.64 * W, 0.80 * H);
        CanvasValue.drawPath(Body, Fill);
        CanvasValue.drawPath(Body, Stroke);
        CanvasValue.drawLine(Pt(0.76, 0.36), Pt(0.76, 0.58), Stroke);
        CanvasValue.drawLine(Pt(0.65, 0.47), Pt(0.87, 0.47), Stroke);
      case ColorOsGlyph.Close:
        CanvasValue.drawLine(Pt(0.24, 0.24), Pt(0.76, 0.76), Stroke);
        CanvasValue.drawLine(Pt(0.76, 0.24), Pt(0.24, 0.76), Stroke);
    }
  }

  @override
  bool shouldRepaint(covariant _ColorOsIconPainter Old) =>
      Old.Glyph != Glyph ||
      Old.StrokeColor != StrokeColor ||
      Old.FillColor != FillColor ||
      Old.StrokeWidth != StrokeWidth;
}
