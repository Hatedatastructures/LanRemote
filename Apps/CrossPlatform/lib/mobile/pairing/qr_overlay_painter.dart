part of 'qr_scanner_page.dart';

/// 将相机图像空间内的二维码四角坐标精确映射到全屏 BoxFit.cover 视口矩形。
Rect? MapBarcodeCornersToViewport({
  required List<Offset> Corners,
  required Size CameraPreviewSize,
  required Size ViewportSize,
  required DeviceOrientation Orientation,
  double Padding = 12.0,
}) {
  if (Corners.length < 4 ||
      CameraPreviewSize.width <= 0 ||
      CameraPreviewSize.height <= 0 ||
      ViewportSize.width <= 0 ||
      ViewportSize.height <= 0) {
    return null;
  }

  final IsLandscape =
      Orientation == DeviceOrientation.landscapeLeft ||
      Orientation == DeviceOrientation.landscapeRight;
  final AdjustedPreview = IsLandscape
      ? CameraPreviewSize.flipped
      : CameraPreviewSize;

  final Scale = math.max(
    ViewportSize.width / AdjustedPreview.width,
    ViewportSize.height / AdjustedPreview.height,
  );
  final PadX = (AdjustedPreview.width * Scale - ViewportSize.width) / 2.0;
  final PadY = (AdjustedPreview.height * Scale - ViewportSize.height) / 2.0;

  var MinX = double.infinity;
  var MinY = double.infinity;
  var MaxX = double.negativeInfinity;
  var MaxY = double.negativeInfinity;
  for (final Pt in Corners) {
    final X = Pt.dx * Scale - PadX;
    final Y = Pt.dy * Scale - PadY;
    if (X < MinX) MinX = X;
    if (Y < MinY) MinY = Y;
    if (X > MaxX) MaxX = X;
    if (Y > MaxY) MaxY = Y;
  }
  if (!MinX.isFinite || !MinY.isFinite || !MaxX.isFinite || !MaxY.isFinite) {
    return null;
  }

  // 保证视觉最小贴合尺寸（远距离小码也能优雅呈现四角括号），并留出呼吸边距
  final RawW = MaxX - MinX;
  final RawH = MaxY - MinY;
  final Side = math.max(math.max(RawW, RawH), 64.0) + Padding * 2.0;
  final CenterX = (MinX + MaxX) / 2.0;
  final CenterY = (MinY + MaxY) / 2.0;

  final MaxSide = math.min(ViewportSize.width - 32.0, ViewportSize.height - 200.0);
  final FinalW = math.min(math.max(RawW + Padding * 2.0, Side * 0.88), MaxSide);
  final FinalH = math.min(math.max(RawH + Padding * 2.0, Side * 0.88), MaxSide);

  final Left = (CenterX - FinalW / 2.0)
      .clamp(16.0, math.max(16.0, ViewportSize.width - 16.0 - FinalW))
      .toDouble();
  final Top = (CenterY - FinalH / 2.0)
      .clamp(96.0, math.max(96.0, ViewportSize.height - 140.0 - FinalH))
      .toDouble();
  return Rect.fromLTWH(Left, Top, FinalW, FinalH);
}

/// 旗舰级动态取景框绘制器：
/// - 跟随 Frame 实时镂空的暗角遮罩（缩放贴合时焦点自然汇聚到二维码本体）
/// - 四角精密圆弧括号 + 呼吸微光
/// - 扫描态柔和流体激光束（锁定时平滑消隐并切换翠绿锁定高光）
class _FlagshipScannerPainter extends CustomPainter {
  const _FlagshipScannerPainter({
    required this.Frame,
    required this.SweepProgress,
    required this.LockProgress,
    required this.Locked,
    required this.ForeignDetected,
  });

  final Rect Frame;
  final double SweepProgress;
  final double LockProgress;
  final bool Locked;
  final bool ForeignDetected;

  @override
  void paint(Canvas Canvas, Size Size) {
    final CornerRadius = (Frame.shortestSide * 0.13).clamp(14.0, 26.0);
    final FrameRRect = RRect.fromRectAndRadius(
      Frame,
      Radius.circular(CornerRadius),
    );

    // 1. 柔和动态镂空遮罩（锁定瞬间背景略微压暗以突出主体二维码）
    final ScrimAlpha = lerpDouble(0.42, 0.62, LockProgress)!;
    final ScrimPath = Path()
      ..addRect(Offset.zero & Size)
      ..addRRect(FrameRRect)
      ..fillType = PathFillType.evenOdd;
    Canvas.drawPath(
      ScrimPath,
      Paint()..color = Colors.black.withValues(alpha: ScrimAlpha),
    );

    // 2. 极细外轮廓导引线
    final AccentColor = Locked
        ? const Color(0xFF00E082)
        : ForeignDetected
        ? const Color(0xFFFFB020)
        : Colors.white;
    Canvas.drawRRect(
      FrameRRect,
      Paint()
        ..style = PaintingStyle.stroke
        ..strokeWidth = Locked ? 1.8 : 1.0
        ..color = AccentColor.withValues(alpha: Locked ? 0.55 : 0.18),
    );

    // 3. 扫描流体光幕（仅未锁定时在取景框圆角内柔和往复扫动）
    final SweepOpacity = (1.0 - LockProgress * 1.4).clamp(0.0, 1.0);
    if (SweepOpacity > 0.02 && Frame.height > 72) {
      Canvas.save();
      Canvas.clipRRect(FrameRRect);

      // 正弦缓动让扫描光束在上下边缘自然减速并淡出
      final Wave = 0.5 - 0.5 * math.cos(SweepProgress * math.pi * 2.0);
      final EdgeFade = math.sin(SweepProgress * math.pi).clamp(0.0, 1.0);
      final LineY = Frame.top + 14.0 + (Frame.height - 28.0) * Wave;
      final TrailHeight = math.min(56.0, Frame.height * 0.28);
      final MovingDown = SweepProgress < 0.5;
      final BeamColor = ForeignDetected
          ? const Color(0xFFFFB020)
          : const Color(0xFF38BDF8);

      final TrailRect = MovingDown
          ? Rect.fromLTRB(Frame.left, LineY - TrailHeight, Frame.right, LineY)
          : Rect.fromLTRB(Frame.left, LineY, Frame.right, LineY + TrailHeight);

      final TrailPaint = Paint()
        ..shader = LinearGradient(
          begin: MovingDown ? Alignment.topCenter : Alignment.bottomCenter,
          end: MovingDown ? Alignment.bottomCenter : Alignment.topCenter,
          colors: [
            BeamColor.withValues(alpha: 0.0),
            BeamColor.withValues(alpha: 0.28 * EdgeFade * SweepOpacity),
          ],
        ).createShader(TrailRect);
      Canvas.drawRect(TrailRect, TrailPaint);

      // 纤细高光核心扫描线（两端渐隐）
      final CoreRect = Rect.fromLTWH(Frame.left + 8, LineY - 1.0, Frame.width - 16, 2.0);
      final CorePaint = Paint()
        ..shader = LinearGradient(
          colors: [
            BeamColor.withValues(alpha: 0.0),
            Colors.white.withValues(alpha: 0.88 * EdgeFade * SweepOpacity),
            BeamColor.withValues(alpha: 0.0),
          ],
          stops: const [0.0, 0.5, 1.0],
        ).createShader(CoreRect);
      Canvas.drawRRect(
        RRect.fromRectAndRadius(CoreRect, const Radius.circular(2)),
        CorePaint,
      );
      Canvas.restore();
    }

    // 4. 锁定瞬间的轻盈内部翠绿柔光
    if (LockProgress > 0.01) {
      Canvas.drawRRect(
        FrameRRect,
        Paint()
          ..color = const Color(
            0xFF00E082,
          ).withValues(alpha: 0.14 * LockProgress),
      );
    }

    // 5. 大厂级精密四角圆弧括号（外层柔和辉光 + 内层锐利实线）
    final BracketLen = (Frame.shortestSide * 0.14).clamp(18.0, 30.0);
    final BracketPath = _BuildCornerBrackets(Frame, CornerRadius, BracketLen);

    // 柔和外辉光
    Canvas.drawPath(
      BracketPath,
      Paint()
        ..style = PaintingStyle.stroke
        ..strokeWidth = 7.0
        ..strokeCap = StrokeCap.round
        ..strokeJoin = StrokeJoin.round
        ..maskFilter = const MaskFilter.blur(BlurStyle.normal, 5.0)
        ..color = AccentColor.withValues(alpha: Locked ? 0.52 : 0.24),
    );

    // 锐利主体括号
    Canvas.drawPath(
      BracketPath,
      Paint()
        ..style = PaintingStyle.stroke
        ..strokeWidth = Locked ? 4.2 : 3.6
        ..strokeCap = StrokeCap.round
        ..strokeJoin = StrokeJoin.round
        ..color = AccentColor,
    );
  }

  static Path _BuildCornerBrackets(Rect R, double CornerRad, double Arm) {
    final Path P = Path();
    final Rad = math.min(CornerRad, math.min(R.width, R.height) / 3.0);
    final Len = math.max(Arm, Rad + 6.0);

    // 左上角
    P.moveTo(R.left, R.top + Len);
    P.lineTo(R.left, R.top + Rad);
    P.arcToPoint(
      Offset(R.left + Rad, R.top),
      radius: Radius.circular(Rad),
    );
    P.lineTo(R.left + Len, R.top);

    // 右上角
    P.moveTo(R.right - Len, R.top);
    P.lineTo(R.right - Rad, R.top);
    P.arcToPoint(
      Offset(R.right, R.top + Rad),
      radius: Radius.circular(Rad),
    );
    P.lineTo(R.right, R.top + Len);

    // 右下角
    P.moveTo(R.right, R.bottom - Len);
    P.lineTo(R.right, R.bottom - Rad);
    P.arcToPoint(
      Offset(R.right - Rad, R.bottom),
      radius: Radius.circular(Rad),
    );
    P.lineTo(R.right - Len, R.bottom);

    // 左下角
    P.moveTo(R.left + Len, R.bottom);
    P.lineTo(R.left + Rad, R.bottom);
    P.arcToPoint(
      Offset(R.left, R.bottom - Rad),
      radius: Radius.circular(Rad),
    );
    P.lineTo(R.left, R.bottom - Len);

    return P;
  }

  @override
  bool shouldRepaint(covariant _FlagshipScannerPainter Old) =>
      Old.Frame != Frame ||
      Old.SweepProgress != SweepProgress ||
      Old.LockProgress != LockProgress ||
      Old.Locked != Locked ||
      Old.ForeignDetected != ForeignDetected;
}
