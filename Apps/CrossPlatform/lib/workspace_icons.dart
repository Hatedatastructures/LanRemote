import 'package:material_ui/material_ui.dart';

/// The workspace uses the same stroke and optical bounds for navigation,
/// device actions and settings. IconData remains the semantic component key.
class WorkspaceIcon extends StatelessWidget {
  const WorkspaceIcon(
    this.IconValue, {
    super.key,
    this.SizeValue = 20,
    this.ColorValue,
  });

  final IconData IconValue;
  final double SizeValue;
  final Color? ColorValue;

  static const _Drawn = [
    Icons.monitor_outlined,
    Icons.devices_outlined,
    Icons.laptop_windows_outlined,
    Icons.screen_share_outlined,
    Icons.handshake_outlined,
    Icons.settings_outlined,
    Icons.account_circle_outlined,
    Icons.person_outline_rounded,
    Icons.display_settings_outlined,
    Icons.tune,
    Icons.tune_outlined,
    Icons.contrast_outlined,
    Icons.lan_outlined,
    Icons.public,
    Icons.content_paste_outlined,
    Icons.folder_outlined,
    Icons.search,
    Icons.refresh,
    Icons.add,
    Icons.chevron_right,
    Icons.connected_tv_rounded,
    Icons.view_sidebar_outlined,
  ];

  @override
  Widget build(BuildContext Context) {
    final Ink =
        ColorValue ??
        IconTheme.of(Context).color ??
        Theme.of(Context).colorScheme.onSurface;
    // 统一采用自绘 1.7px 圆润现代几何矢量图标（Codex / 微信 4.0 风格），
    // 不再在 Windows 上回退到老旧 Win10 Segoe MDL2 细线字形。
    if (!_Drawn.contains(IconValue)) {
      return Icon(IconValue, size: SizeValue, color: ColorValue);
    }
    return Center(
      widthFactor: 1,
      heightFactor: 1,
      child: SizedBox.square(
        dimension: SizeValue,
        child: CustomPaint(painter: _WorkspaceIconPainter(IconValue, Ink)),
      ),
    );
  }
}

class _WorkspaceIconPainter extends CustomPainter {
  const _WorkspaceIconPainter(this.IconValue, this.ColorValue);

  final IconData IconValue;
  final Color ColorValue;

  @override
  void paint(Canvas CanvasValue, Size SizeValue) {
    CanvasValue.save();
    CanvasValue.scale(SizeValue.width / 24, SizeValue.height / 24);
    final Stroke = Paint()
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1.65
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round
      ..color = ColorValue;

    void Outline(double X, double Y, double W, double H, [double R = 2]) =>
        CanvasValue.drawRRect(
          RRect.fromRectAndRadius(
            Rect.fromLTWH(X, Y, W, H),
            Radius.circular(R),
          ),
          Stroke,
        );
    void Circle(double X, double Y, double R) =>
        CanvasValue.drawCircle(Offset(X, Y), R, Stroke);
    void Line(List<Offset> Points) {
      final PathValue = Path()..moveTo(Points.first.dx, Points.first.dy);
      for (final Point in Points.skip(1)) {
        PathValue.lineTo(Point.dx, Point.dy);
      }
      CanvasValue.drawPath(PathValue, Stroke);
    }

    switch (IconValue) {
      case Icons.monitor_outlined:
      case Icons.devices_outlined:
      case Icons.laptop_windows_outlined:
        Outline(2.5, 4, 19, 13);
        Line(const [Offset(12, 17), Offset(12, 21)]);
        Line(const [Offset(8, 21), Offset(16, 21)]);
      case Icons.screen_share_outlined:
        Outline(2.5, 4, 19, 14);
        Line(const [Offset(8, 21), Offset(16, 21)]);
        Line(const [Offset(8, 11), Offset(15, 11), Offset(12.5, 8.5)]);
        Line(const [Offset(15, 11), Offset(12.5, 13.5)]);
      case Icons.handshake_outlined:
        Outline(3, 9, 4.5, 7, 1.5);
        Outline(16.5, 9, 4.5, 7, 1.5);
        CanvasValue.drawArc(
          const Rect.fromLTWH(4.5, 3, 15, 15),
          3.14,
          3.14,
          false,
          Stroke,
        );
        Line(const [
          Offset(19, 16),
          Offset(19, 18),
          Offset(17, 20),
          Offset(12.5, 20),
        ]);
      case Icons.settings_outlined:
      case Icons.display_settings_outlined:
      case Icons.tune:
      case Icons.tune_outlined:
        Line(const [Offset(4, 6), Offset(8, 6)]);
        Line(const [Offset(12, 6), Offset(20, 6)]);
        Circle(10, 6, 2);
        Line(const [Offset(4, 12), Offset(14, 12)]);
        Line(const [Offset(18, 12), Offset(20, 12)]);
        Circle(16, 12, 2);
        Line(const [Offset(4, 18), Offset(7, 18)]);
        Line(const [Offset(11, 18), Offset(20, 18)]);
        Circle(9, 18, 2);
      case Icons.account_circle_outlined:
      case Icons.person_outline_rounded:
        Circle(12, 7.5, 3.5);
        CanvasValue.drawArc(
          const Rect.fromLTWH(5, 13, 14, 13),
          3.14,
          3.14,
          false,
          Stroke,
        );
      case Icons.contrast_outlined:
        Circle(12, 12, 8.5);
        Line(const [Offset(12, 3.5), Offset(12, 20.5)]);
        Line(const [Offset(12, 14), Offset(17, 9)]);
      case Icons.lan_outlined:
        Outline(9, 3, 6, 5, 1.2);
        Outline(3, 17, 5, 4, 1.2);
        Outline(16, 17, 5, 4, 1.2);
        Line(const [
          Offset(12, 8),
          Offset(12, 13),
          Offset(5.5, 13),
          Offset(5.5, 17),
        ]);
        Line(const [Offset(12, 13), Offset(18.5, 13), Offset(18.5, 17)]);
      case Icons.public:
        Circle(12, 12, 9);
        CanvasValue.drawOval(const Rect.fromLTWH(8, 3, 8, 18), Stroke);
        Line(const [Offset(3, 12), Offset(21, 12)]);
      case Icons.content_paste_outlined:
        Outline(5, 5, 14, 16);
        Outline(8.5, 3, 7, 3, 1.2);
        Line(const [Offset(9, 11), Offset(15, 11)]);
        Line(const [Offset(9, 15), Offset(13, 15)]);
      case Icons.folder_outlined:
        Line(const [
          Offset(3, 19),
          Offset(3, 5),
          Offset(9, 5),
          Offset(11, 8),
          Offset(21, 8),
          Offset(21, 19),
          Offset(3, 19),
        ]);
      case Icons.search:
        Circle(10.5, 10.5, 5.8);
        Line(const [Offset(15, 15), Offset(20, 20)]);
      case Icons.refresh:
        CanvasValue.drawArc(
          const Rect.fromLTWH(5, 5, 14, 14),
          -0.6,
          5.3,
          false,
          Stroke,
        );
        Line(const [Offset(19, 5), Offset(19, 9), Offset(15, 9)]);
      case Icons.add:
        Line(const [Offset(5, 12), Offset(19, 12)]);
        Line(const [Offset(12, 5), Offset(12, 19)]);
      case Icons.chevron_right:
        Line(const [Offset(9, 6), Offset(15, 12), Offset(9, 18)]);
      case Icons.connected_tv_rounded:
        Outline(2.5, 4, 14, 11, 2.3);
        Line(const [Offset(9.5, 15), Offset(9.5, 19), Offset(5.5, 19)]);
        Outline(15, 10, 6.5, 10, 1.6);
        Line(const [Offset(17.5, 16.5), Offset(19, 16.5)]);
      case Icons.view_sidebar_outlined:
        Outline(3, 4, 18, 16);
        Line(const [Offset(9, 4), Offset(9, 20)]);
      default:
        break;
    }
    CanvasValue.restore();
  }

  @override
  bool shouldRepaint(covariant _WorkspaceIconPainter Old) =>
      IconValue != Old.IconValue || ColorValue != Old.ColorValue;
}
