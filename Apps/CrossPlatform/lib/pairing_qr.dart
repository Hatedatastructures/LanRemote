import 'package:flutter/widgets.dart';
import 'package:qr/qr.dart';

class PairingQr extends StatelessWidget {
  PairingQr(String Value, {super.key})
    : _Image = QrImage(QrCode(payload: QrPayload.fromString(Value)));
  final QrImage _Image;

  @override
  Widget build(BuildContext Context) => Semantics(
    label: '一次性配对二维码',
    image: true,
    child: RepaintBoundary(
      child: CustomPaint(
        size: const Size.square(224),
        isComplex: true,
        willChange: false,
        painter: _QrPainter(_Image),
      ),
    ),
  );
}

class _QrPainter extends CustomPainter {
  _QrPainter(this.Image);
  final QrImage Image;
  Path? _CachedPath;
  double _CachedSide = -1;

  @override
  void paint(Canvas CanvasValue, Size SizeValue) {
    final Ink = Paint()
      ..isAntiAlias = false
      ..color = const Color(0xffffffff);
    CanvasValue.drawRect(Offset.zero & SizeValue, Ink);
    final Side = SizeValue.shortestSide;
    if (_CachedPath == null || _CachedSide != Side) {
      // Four blank modules surround the symbol so a camera can locate its edges.
      final Unit = Side / (Image.moduleCount + 8);
      final Combined = Path();
      for (var Y = 0; Y < Image.moduleCount; ++Y) {
        for (var X = 0; X < Image.moduleCount; ++X) {
          if (Image.isDark(Y, X)) {
            Combined.addRect(
              Rect.fromLTRB(
                (X + 4) * Unit,
                (Y + 4) * Unit,
                (X + 5) * Unit,
                (Y + 5) * Unit,
              ),
            );
          }
        }
      }
      _CachedPath = Combined;
      _CachedSide = Side;
    }
    Ink.color = const Color(0xff000000);
    CanvasValue.drawPath(_CachedPath!, Ink);
  }

  @override
  bool shouldRepaint(_QrPainter Old) => Image != Old.Image;
}
