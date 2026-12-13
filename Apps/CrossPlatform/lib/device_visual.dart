import 'dart:math' as math;

import 'package:material_ui/material_ui.dart';

/// Illustrates a device or a connection without suggesting a live preview.
class DeviceVisual extends StatelessWidget {
  const DeviceVisual({super.key, this.DeviceId = '', this.Linked = false});

  final String DeviceId;
  final bool Linked;

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Variant = DeviceId.codeUnits.fold(0, (N, Unit) => (N + Unit) % 3);
    final (Paper, Shade, Accent) = Linked
        ? Dark
              ? (
                  const Color(0xff25283c),
                  const Color(0xff353b57),
                  const Color(0xffacb7ef),
                )
              : (
                  const Color(0xfff0f1fa),
                  const Color(0xffdae0f5),
                  const Color(0xff6e7bb1),
                )
        : switch ((Variant, Dark)) {
            (1, false) => (
              const Color(0xffe7eaf1),
              const Color(0xffcbd6e6),
              const Color(0xff748caf),
            ),
            (1, true) => (
              const Color(0xff242c39),
              const Color(0xff354659),
              const Color(0xffa2b9de),
            ),
            (2, false) => (
              const Color(0xfff0e8db),
              const Color(0xffdfcfb6),
              const Color(0xffaf8660),
            ),
            (2, true) => (
              const Color(0xff362d25),
              const Color(0xff4d3b2d),
              const Color(0xffd9b18d),
            ),
            (_, false) => (
              const Color(0xffe9e7f3),
              const Color(0xffd5cdea),
              const Color(0xff8377ae),
            ),
            (_, true) => (
              const Color(0xff29263a),
              const Color(0xff413857),
              const Color(0xffb5a9db),
            ),
          };
    return ExcludeSemantics(
      child: RepaintBoundary(
        child: CustomPaint(
          painter: _DevicePainter(Paper, Shade, Accent, Linked),
          child: const SizedBox.expand(),
        ),
      ),
    );
  }
}

class _DevicePainter extends CustomPainter {
  const _DevicePainter(this.Paper, this.Shade, this.Accent, this.Linked);

  final Color Paper, Shade, Accent;
  final bool Linked;

  @override
  void paint(Canvas CanvasValue, Size SizeValue) {
    if (SizeValue.isEmpty) return;
    final Bounds = Offset.zero & SizeValue;
    CanvasValue.save();
    CanvasValue.clipRect(Bounds);
    CanvasValue.drawRect(
      Bounds,
      Paint()
        ..shader = RadialGradient(
          center: const Alignment(0.26, 0.44),
          radius: 0.85,
          colors: [Shade, Paper],
        ).createShader(Bounds),
    );
    final Grid = Paint();
    for (var X = SizeValue.width % 16 / 2; X < SizeValue.width; X += 16) {
      for (var Y = SizeValue.height % 16 / 2; Y < SizeValue.height; Y += 16) {
        final Opacity = Linked
            ? math.min(1.0, math.min(X, SizeValue.height - Y) / 38)
            : 1.0;
        Grid.color = Accent.withValues(alpha: 0.29 * Opacity);
        CanvasValue.drawCircle(Offset(X, Y), 0.7, Grid);
      }
    }

    final Diagram = Linked ? const Size(340, 188) : const Size(140, 94);
    final Scale = math.min(
      SizeValue.width / Diagram.width,
      SizeValue.height / Diagram.height,
    );
    CanvasValue.translate(
      (SizeValue.width - Diagram.width * Scale) / 2,
      (SizeValue.height - Diagram.height * Scale) / 2,
    );
    CanvasValue.scale(Scale);
    if (Linked) {
      final Wire = Paint()
        ..style = PaintingStyle.stroke
        ..strokeWidth = 1.1
        ..color = Accent.withValues(alpha: 0.7);
      CanvasValue.drawPath(
        Path()
          ..moveTo(102, 104)
          ..lineTo(102, 143)
          ..quadraticBezierTo(102, 154, 113, 154)
          ..lineTo(242, 154)
          ..quadraticBezierTo(253, 154, 253, 143)
          ..lineTo(253, 120),
        Wire,
      );
      CanvasValue.drawCircle(
        const Offset(176, 154),
        12,
        Paint()..color = Paper,
      );
      CanvasValue.drawCircle(const Offset(176, 154), 11.5, Wire);
      final Chevron = Paint()
        ..strokeWidth = 1.4
        ..strokeCap = StrokeCap.round
        ..style = PaintingStyle.stroke
        ..color = Accent;
      CanvasValue.drawPath(
        Path()
          ..moveTo(171, 154)
          ..lineTo(181, 154)
          ..moveTo(177, 150)
          ..lineTo(181, 154)
          ..lineTo(177, 158),
        Chevron,
      );
      _Monitor(CanvasValue, const Rect.fromLTWH(21, 29, 162, 91));
      _Laptop(CanvasValue, const Rect.fromLTWH(200, 63, 106, 65));
    } else {
      _Monitor(CanvasValue, const Rect.fromLTWH(13, 9, 114, 64));
    }
    CanvasValue.restore();
  }

  void _Monitor(Canvas CanvasValue, Rect Frame) {
    final Pedestal = Rect.fromLTWH(
      Frame.center.dx - Frame.width * 0.075,
      Frame.bottom - 2,
      Frame.width * 0.15,
      Frame.width * 0.12,
    );
    final Foot = Rect.fromCenter(
      center: Offset(Frame.center.dx, Pedestal.bottom),
      width: Frame.width * 0.36,
      height: 4,
    );
    _Metal(CanvasValue, Pedestal, 2);
    _Metal(CanvasValue, Foot, 2);
    _Screen(CanvasValue, Frame);
  }

  void _Laptop(Canvas CanvasValue, Rect Frame) {
    _Screen(CanvasValue, Frame);
    _Metal(
      CanvasValue,
      Rect.fromLTRB(
        Frame.left - 9,
        Frame.bottom - 1,
        Frame.right + 9,
        Frame.bottom + 4,
      ),
      2.5,
    );
  }

  void _Metal(Canvas CanvasValue, Rect RectValue, double RadiusValue) {
    CanvasValue.drawRRect(
      RRect.fromRectAndRadius(RectValue, Radius.circular(RadiusValue)),
      Paint()
        ..shader = const LinearGradient(
          colors: [Color(0xff454954), Color(0xff798091), Color(0xff373a45)],
        ).createShader(RectValue),
    );
  }

  void _Screen(Canvas CanvasValue, Rect Frame) {
    final Shape = RRect.fromRectAndRadius(Frame, const Radius.circular(6));
    CanvasValue.drawShadow(Path()..addRRect(Shape), Colors.black54, 6, true);
    CanvasValue.drawRRect(Shape, Paint()..color = const Color(0xff21232b));
    CanvasValue.drawRRect(
      Shape.deflate(0.5),
      Paint()
        ..style = PaintingStyle.stroke
        ..color = Colors.white.withValues(alpha: 0.25),
    );

    final Screen = Frame.deflate(4);
    CanvasValue.save();
    CanvasValue.clipRRect(
      RRect.fromRectAndRadius(Screen, const Radius.circular(2)),
    );
    final Ink = const Color(0xff1a1e31);
    CanvasValue.drawRect(
      Screen,
      Paint()
        ..shader = LinearGradient(
          begin: Alignment.topLeft,
          end: Alignment.bottomRight,
          colors: [Color.lerp(Ink, Accent, 0.45)!, Ink],
        ).createShader(Screen),
    );
    final Orbit = Paint()
      ..style = PaintingStyle.stroke
      ..strokeWidth = 0.85;
    final CenterValue = Offset(Screen.right - 5, Screen.bottom + 10);
    for (var I = 0; I < 9; I++) {
      Orbit.color = Accent.withValues(alpha: 0.77 - I * 0.058);
      CanvasValue.drawOval(
        Rect.fromCenter(
          center: CenterValue.translate(-5.0 * I, -5.0 * I),
          width: Screen.width * 0.98 + 4 * I,
          height: Screen.height * 1.27 + 5 * I,
        ),
        Orbit,
      );
    }
    CanvasValue.drawRRect(
      RRect.fromRectAndRadius(
        Rect.fromLTWH(Screen.left + 7, Screen.top + 7, 14, 3),
        const Radius.circular(1.5),
      ),
      Paint()..color = Colors.white.withValues(alpha: 0.44),
    );
    CanvasValue.restore();
  }

  @override
  bool shouldRepaint(covariant _DevicePainter Old) =>
      Paper != Old.Paper ||
      Shade != Old.Shade ||
      Accent != Old.Accent ||
      Linked != Old.Linked;
}
