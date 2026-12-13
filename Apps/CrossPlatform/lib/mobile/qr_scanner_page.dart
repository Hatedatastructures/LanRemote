import 'dart:async';
import 'dart:math' as math;
import 'dart:ui' show ImageFilter, lerpDouble;

import 'package:flutter/scheduler.dart';
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';
import 'package:mobile_scanner/mobile_scanner.dart';

import 'coloros_icons.dart';
import 'native_bridges.dart';

/// 扫码页返回结果：要么扫到有效的 LanRemote 添加码，要么用户切换为手动输入。
class QrScanResult {
  const QrScanResult.Code(this.Code) : SwitchToManual = false;
  const QrScanResult.Manual() : Code = null, SwitchToManual = true;

  final String? Code;
  final bool SwitchToManual;
}

/// 校验扫码文本是否为 LanRemote 合法配对/中继添加码。
bool IsLanRemotePairCode(String Value) {
  final Trimmed = Value.trim();
  return Trimmed.startsWith('LR1:') ||
      Trimmed.startsWith('LR2:') ||
      RegExp(r'^\d{8}$').hasMatch(Trimmed);
}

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

/// 大厂级动态贴合扫码页（融合 iOS 相机 + ColorOS 17 流体视觉）：
/// - 全屏沉浸相机 + 动态镂空暗角遮罩
/// - 120Hz 阻尼弹簧实时驱动矩形四角框：发现二维码时直接飞跃缩放并贴合至二维码真实位置
/// - 识别到有效 LanRemote 码后触发锁定脉冲、翠绿高光与触觉确认，随后自动完成配对
class QrScannerPage extends StatefulWidget {
  const QrScannerPage({
    super.key,
    this.AllowManualSwitch = false,
  });

  final bool AllowManualSwitch;

  @override
  State<QrScannerPage> createState() => _QrScannerPageState();
}

class _QrScannerPageState extends State<QrScannerPage>
    with TickerProviderStateMixin {
  late final MobileScannerController _Controller;
  late final Ticker _PhysicsTicker;
  late final AnimationController _SweepController;
  late final AnimationController _LockController;
  late final CurvedAnimation _LockScale;

  // 120Hz 物理弹簧状态（四条边独立阻尼追踪，天然支持可中断动画与速度连续性）
  Rect? _CurrentRect;
  Rect? _TargetRect;
  double _VelL = 0, _VelT = 0, _VelR = 0, _VelB = 0;
  Duration _LastTick = Duration.zero;
  Size _ViewportSize = Size.zero;

  // 追踪与锁定状态
  bool _Locked = false;
  bool _TrackingValid = false;
  bool _TrackingForeign = false;
  DateTime? _LastDetectionAt;
  Timer? _IdleResetTimer;
  Timer? _PopTimer;

  // 变焦与点击对焦反馈
  double _ZoomNormalized = 0.0;
  double _PinchStartZoom = 0.0;
  bool _ShowZoomPill = false;
  Timer? _ZoomPillTimer;
  Offset? _FocusPoint;
  Timer? _FocusRingTimer;

  @override
  void initState() {
    super.initState();
    _Controller = MobileScannerController(
      formats: const [BarcodeFormat.qrCode],
      detectionSpeed: DetectionSpeed.normal,
      detectionTimeoutMs: 36,
      cameraResolution: const Size(1280, 720),
      autoZoom: true,
    );
    _SweepController = AnimationController(
      vsync: this,
      duration: const Duration(milliseconds: 2200),
    )..repeat();
    _LockController = AnimationController(
      vsync: this,
      duration: const Duration(milliseconds: 340),
    );
    _LockScale = CurvedAnimation(
      parent: _LockController,
      curve: Curves.easeOutBack,
    );
    _PhysicsTicker = createTicker(_OnPhysicsTick)..start();
  }

  @override
  void dispose() {
    _IdleResetTimer?.cancel();
    _PopTimer?.cancel();
    _ZoomPillTimer?.cancel();
    _FocusRingTimer?.cancel();
    _PhysicsTicker.dispose();
    _SweepController.dispose();
    _LockScale.dispose();
    _LockController.dispose();
    _Controller.dispose();
    super.dispose();
  }

  Rect _DefaultIdleRect(Size Viewport) {
    final Side = (Viewport.shortestSide * 0.64).clamp(216.0, 268.0).toDouble();
    final Left = (Viewport.width - Side) / 2.0;
    final Top = (Viewport.height * 0.43 - Side / 2.0)
        .clamp(110.0, math.max(110.0, Viewport.height - Side - 190.0))
        .toDouble();
    return Rect.fromLTWH(Left, Top, Side, Side);
  }

  void _OnPhysicsTick(Duration Elapsed) {
    if (_LastTick == Duration.zero) {
      _LastTick = Elapsed;
      return;
    }
    final RawDt = (Elapsed - _LastTick).inMicroseconds / 1e6;
    _LastTick = Elapsed;
    if (RawDt <= 0 || _CurrentRect == null || _TargetRect == null) return;
    final Dt = RawDt.clamp(0.001, 0.033);

    // 锁定瞬间提高刚度让四角框利落收紧贴合；常规追踪保持顺滑弹性
    final Stiffness = _Locked ? 420.0 : 230.0;
    final Damping = _Locked ? 34.0 : 25.5;

    final Cur = _CurrentRect!;
    final Tgt = _TargetRect!;

    final (NextL, NextVL) = _StepSpring(
      Cur.left,
      Tgt.left,
      _VelL,
      Stiffness,
      Damping,
      Dt,
    );
    final (NextT, NextVT) = _StepSpring(
      Cur.top,
      Tgt.top,
      _VelT,
      Stiffness,
      Damping,
      Dt,
    );
    final (NextR, NextVR) = _StepSpring(
      Cur.right,
      Tgt.right,
      _VelR,
      Stiffness,
      Damping,
      Dt,
    );
    final (NextB, NextVB) = _StepSpring(
      Cur.bottom,
      Tgt.bottom,
      _VelB,
      Stiffness,
      Damping,
      Dt,
    );

    _VelL = NextVL;
    _VelT = NextVT;
    _VelR = NextVR;
    _VelB = NextVB;

    final NextRect = Rect.fromLTRB(
      NextL,
      NextT,
      math.max(NextL + 48.0, NextR),
      math.max(NextT + 48.0, NextB),
    );
    final Delta =
        (NextRect.left - Cur.left).abs() +
        (NextRect.top - Cur.top).abs() +
        (NextRect.right - Cur.right).abs() +
        (NextRect.bottom - Cur.bottom).abs();
    if (Delta > 0.05) {
      setState(() => _CurrentRect = NextRect);
    }
  }

  static (double, double) _StepSpring(
    double Value,
    double Target,
    double Velocity,
    double Stiffness,
    double Damping,
    double Dt,
  ) {
    final Force = -Stiffness * (Value - Target) - Damping * Velocity;
    final NextVel = Velocity + Force * Dt;
    final NextVal = Value + NextVel * Dt;
    if ((NextVal - Target).abs() < 0.08 && NextVel.abs() < 0.5) {
      return (Target, 0.0);
    }
    return (NextVal, NextVel);
  }

  void _ScheduleIdleReset() {
    _IdleResetTimer?.cancel();
    _IdleResetTimer = Timer(const Duration(milliseconds: 340), () {
      if (!mounted || _Locked) return;
      final Last = _LastDetectionAt;
      if (Last != null &&
          DateTime.now().difference(Last) < const Duration(milliseconds: 300)) {
        return;
      }
      if (_ViewportSize != Size.zero) {
        setState(() {
          _TargetRect = _DefaultIdleRect(_ViewportSize);
          _TrackingValid = false;
          _TrackingForeign = false;
        });
      }
    });
  }

  void _OnDetect(BarcodeCapture Capture) {
    if (_Locked || !mounted || _ViewportSize == Size.zero) return;
    if (Capture.barcodes.isEmpty) return;

    Barcode? ValidCode;
    Barcode? AnyQr;
    for (final Code in Capture.barcodes) {
      final Raw = Code.rawValue;
      if (Raw != null && IsLanRemotePairCode(Raw)) {
        ValidCode = Code;
        break;
      }
      AnyQr ??= Code;
    }

    final Chosen = ValidCode ?? AnyQr;
    if (Chosen == null) return;

    _LastDetectionAt = DateTime.now();
    final Mapped = MapBarcodeCornersToViewport(
      Corners: Chosen.corners,
      CameraPreviewSize: Capture.size,
      ViewportSize: _ViewportSize,
      Orientation: _Controller.value.deviceOrientation,
    );

    if (ValidCode != null) {
      final CodeText = ValidCode.rawValue!.trim();
      _IdleResetTimer?.cancel();
      HapticCue.Grab();
      setState(() {
        _Locked = true;
        _TrackingValid = true;
        _TrackingForeign = false;
        if (Mapped != null) {
          _TargetRect = Mapped;
        }
      });
      _SweepController.stop();
      _LockController.forward(from: 0.0);
      unawaited(_Controller.pause());
      _PopTimer?.cancel();
      _PopTimer = Timer(const Duration(milliseconds: 420), () {
        if (mounted) {
          Navigator.pop(context, QrScanResult.Code(CodeText));
        }
      });
      return;
    }

    // 非 LanRemote 二维码也实时贴合追踪并温和提示，手感连贯不卡死
    if (Mapped != null) {
      setState(() {
        _TargetRect = Mapped;
        _TrackingValid = false;
        _TrackingForeign = true;
      });
      _ScheduleIdleReset();
    }
  }

  Future<void> _SetZoom(double Value) async {
    final Clamped = Value.clamp(0.0, 0.85);
    setState(() {
      _ZoomNormalized = Clamped;
      _ShowZoomPill = true;
    });
    _ZoomPillTimer?.cancel();
    _ZoomPillTimer = Timer(const Duration(milliseconds: 1400), () {
      if (mounted) setState(() => _ShowZoomPill = false);
    });
    try {
      await _Controller.setZoomScale(Clamped);
    } catch (_) {}
  }

  Future<void> _TapFocus(TapUpDetails Details) async {
    if (_Locked || _ViewportSize == Size.zero) return;
    final Local = Details.localPosition;
    // 避开顶部栏和底部操作区
    if (Local.dy < 110 || Local.dy > _ViewportSize.height - 170) return;
    setState(() => _FocusPoint = Local);
    _FocusRingTimer?.cancel();
    _FocusRingTimer = Timer(const Duration(milliseconds: 680), () {
      if (mounted) setState(() => _FocusPoint = null);
    });
    try {
      await _Controller.setFocusPoint(
        Offset(
          (Local.dx / _ViewportSize.width).clamp(0.05, 0.95),
          (Local.dy / _ViewportSize.height).clamp(0.05, 0.95),
        ),
      );
    } catch (_) {}
  }

  @override
  Widget build(BuildContext Context) {
    final SafeTop = MediaQuery.paddingOf(Context).top;
    final SafeBottom = MediaQuery.paddingOf(Context).bottom;

    return AnnotatedRegion<SystemUiOverlayStyle>(
      value: SystemUiOverlayStyle.light,
      child: Scaffold(
        backgroundColor: const Color(0xFF05070B),
        body: LayoutBuilder(
          builder: (Context, Constraints) {
            final SizeNow = Size(Constraints.maxWidth, Constraints.maxHeight);
            if (_ViewportSize != SizeNow) {
              _ViewportSize = SizeNow;
              final Idle = _DefaultIdleRect(SizeNow);
              _CurrentRect ??= Idle;
              if (!_Locked && !_TrackingValid && !_TrackingForeign) {
                _TargetRect = Idle;
              }
            }
            final ActiveRect = _CurrentRect ?? _DefaultIdleRect(SizeNow);

            return GestureDetector(
              behavior: HitTestBehavior.opaque,
              onTapUp: _TapFocus,
              onDoubleTap: () {
                HapticCue.ModifierLock();
                _SetZoom(_ZoomNormalized < 0.25 ? 0.42 : 0.0);
              },
              onScaleStart: (_) => _PinchStartZoom = _ZoomNormalized,
              onScaleUpdate: (Details) {
                if ((Details.scale - 1.0).abs() > 0.02) {
                  _SetZoom(_PinchStartZoom + (Details.scale - 1.0) * 0.35);
                }
              },
              child: Stack(
                fit: StackFit.expand,
                children: [
                  // 1. 全屏相机预览层
                  MobileScanner(
                    controller: _Controller,
                    fit: BoxFit.cover,
                    onDetect: _OnDetect,
                    errorBuilder: (_, Error) => _CameraErrorFallback(
                      AllowManualSwitch: widget.AllowManualSwitch,
                      OnManual: () => Navigator.pop(
                        Context,
                        const QrScanResult.Manual(),
                      ),
                    ),
                  ),

                  // 2. 动态镂空暗角 + 自适应缩放四角追踪框 + 流光扫描束
                  IgnorePointer(
                    child: AnimatedBuilder(
                      animation: Listenable.merge([
                        _SweepController,
                        _LockController,
                      ]),
                      builder: (_, __) => CustomPaint(
                        size: SizeNow,
                        painter: _FlagshipScannerPainter(
                          Frame: ActiveRect,
                          SweepProgress: _SweepController.value,
                          LockProgress: _LockController.value,
                          Locked: _Locked,
                          ForeignDetected: _TrackingForeign,
                        ),
                      ),
                    ),
                  ),

                  // 3. 锁定瞬间二维码正中浮现的苹果/ColorOS 式确认徽标
                  if (_Locked)
                    Positioned(
                      left: ActiveRect.center.dx - 24,
                      top: ActiveRect.center.dy - 24,
                      child: ScaleTransition(
                        scale: _LockScale,
                        child: Container(
                          width: 48,
                          height: 48,
                          decoration: BoxDecoration(
                            shape: BoxShape.circle,
                            color: const Color(0xFF00C875),
                            boxShadow: [
                              BoxShadow(
                                color: const Color(
                                  0xFF00C875,
                                ).withValues(alpha: 0.45),
                                blurRadius: 18,
                                spreadRadius: 2,
                              ),
                            ],
                          ),
                          child: const Icon(
                            Icons.check_rounded,
                            color: Colors.white,
                            size: 28,
                          ),
                        ),
                      ),
                    ),

                  // 4. 点击对焦光学环反馈
                  if (_FocusPoint != null)
                    Positioned(
                      left: _FocusPoint!.dx - 30,
                      top: _FocusPoint!.dy - 30,
                      child: IgnorePointer(
                        child: TweenAnimationBuilder<double>(
                          key: ValueKey(_FocusPoint),
                          tween: Tween(begin: 1.35, end: 1.0),
                          duration: const Duration(milliseconds: 220),
                          curve: Curves.easeOutCubic,
                          builder: (_, Scale, Child) => Transform.scale(
                            scale: Scale,
                            child: Child,
                          ),
                          child: Container(
                            width: 60,
                            height: 60,
                            decoration: BoxDecoration(
                              shape: BoxShape.circle,
                              border: Border.all(
                                color: Colors.white.withValues(alpha: 0.78),
                                width: 1.5,
                              ),
                            ),
                          ),
                        ),
                      ),
                    ),

                  // 5. 顶部磨砂玻璃导航栏（Stack 保证标题绝对光学居中，不受右侧「手动输入」胶囊宽度影响）
                  Positioned(
                    top: SafeTop + 10,
                    left: 16,
                    right: 16,
                    child: SizedBox(
                      height: 44,
                      child: Stack(
                        alignment: Alignment.center,
                        children: [
                          const Text(
                            '扫一扫',
                            textAlign: TextAlign.center,
                            style: TextStyle(
                              color: Colors.white,
                              fontSize: 17,
                              fontWeight: FontWeight.w600,
                              letterSpacing: 0.2,
                              shadows: [
                                Shadow(
                                  color: Color(0x66000000),
                                  blurRadius: 10,
                                ),
                              ],
                            ),
                          ),
                          Row(
                            mainAxisAlignment: MainAxisAlignment.spaceBetween,
                            children: [
                              _FrostedCircleButton(
                                TooltipText: '返回',
                                OnTap: () => Navigator.maybePop(Context),
                                Child: const ColorOsIcon(
                                  ColorOsGlyph.Back,
                                  ColorValue: Colors.white,
                                  Size: 19,
                                ),
                              ),
                              if (widget.AllowManualSwitch)
                                _FrostedPillButton(
                                  Label: '手动输入',
                                  OnTap: () {
                                    HapticCue.ModifierLock();
                                    Navigator.pop(
                                      Context,
                                      const QrScanResult.Manual(),
                                    );
                                  },
                                )
                              else
                                const SizedBox(width: 42),
                            ],
                          ),
                        ],
                      ),
                    ),
                  ),

                  // 6. 变焦倍率悬浮提示
                  if (_ShowZoomPill)
                    Positioned(
                      top: SafeTop + 66,
                      left: 0,
                      right: 0,
                      child: Center(
                        child: _FrostedHintPill(
                          TextValue:
                              '${(1.0 + _ZoomNormalized * 3.0).toStringAsFixed(1)}×',
                          Compact: true,
                        ),
                      ),
                    ),

                  // 7. 底部动态引导语 + 手电筒 / 变焦快捷控件
                  Positioned(
                    left: 20,
                    right: 20,
                    bottom: SafeBottom + 28,
                    child: Column(
                      mainAxisSize: MainAxisSize.min,
                      children: [
                        AnimatedSwitcher(
                          duration: const Duration(milliseconds: 220),
                          child: _FrostedHintPill(
                            key: ValueKey(
                              _Locked
                                  ? 'locked'
                                  : _TrackingForeign
                                  ? 'foreign'
                                  : 'idle',
                            ),
                            TextValue: _Locked
                                ? '已识别添加码，正在建立安全配对…'
                                : _TrackingForeign
                                ? '非 LanRemote 添加码，请扫描电脑端二维码'
                                : '将电脑端二维码放入取景区域，自动贴合识别',
                            AccentColor: _Locked
                                ? const Color(0xFF00D67E)
                                : _TrackingForeign
                                ? const Color(0xFFFFB020)
                                : null,
                          ),
                        ),
                        const SizedBox(height: 22),
                        ValueListenableBuilder<MobileScannerState>(
                          valueListenable: _Controller,
                          builder: (_, State, __) {
                            final TorchOn = State.torchState == TorchState.on;
                            final TorchAvailable =
                                State.torchState != TorchState.unavailable;
                            final Zoomed = _ZoomNormalized >= 0.25;
                            return Row(
                              mainAxisAlignment: MainAxisAlignment.center,
                              children: [
                                _ScannerActionControl(
                                  IconDataValue: TorchOn
                                      ? Icons.flashlight_on_rounded
                                      : Icons.flashlight_off_rounded,
                                  Label: TorchOn ? '关闭照明' : '轻触照亮',
                                  Active: TorchOn,
                                  ActiveColor: const Color(0xFFFFD60A),
                                  Enabled: TorchAvailable,
                                  OnTap: () async {
                                    HapticCue.ModifierLock();
                                    try {
                                      await _Controller.toggleTorch();
                                    } catch (_) {}
                                  },
                                ),
                                const SizedBox(width: 44),
                                _ScannerActionControl(
                                  IconDataValue: Zoomed
                                      ? Icons.zoom_out_rounded
                                      : Icons.zoom_in_rounded,
                                  Label: Zoomed ? '1.0× 广角' : '2.0× 拉近',
                                  Active: Zoomed,
                                  ActiveColor: const Color(0xFF38BDF8),
                                  Enabled: true,
                                  OnTap: () {
                                    HapticCue.ModifierLock();
                                    _SetZoom(Zoomed ? 0.0 : 0.42);
                                  },
                                ),
                              ],
                            );
                          },
                        ),
                      ],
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

class _FrostedCircleButton extends StatelessWidget {
  const _FrostedCircleButton({
    required this.TooltipText,
    required this.OnTap,
    required this.Child,
  });

  final String TooltipText;
  final VoidCallback OnTap;
  final Widget Child;

  @override
  Widget build(BuildContext Context) => Tooltip(
    message: TooltipText,
    child: ClipOval(
      child: BackdropFilter(
        filter: ImageFilter.blur(sigmaX: 16, sigmaY: 16),
        child: Material(
          color: Colors.black.withValues(alpha: 0.34),
          shape: CircleBorder(
            side: BorderSide(
              color: Colors.white.withValues(alpha: 0.16),
              width: 0.7,
            ),
          ),
          child: InkWell(
            onTap: OnTap,
            customBorder: const CircleBorder(),
            child: SizedBox(width: 42, height: 42, child: Center(child: Child)),
          ),
        ),
      ),
    ),
  );
}

class _FrostedPillButton extends StatelessWidget {
  const _FrostedPillButton({required this.Label, required this.OnTap});

  final String Label;
  final VoidCallback OnTap;

  @override
  Widget build(BuildContext Context) => ClipRRect(
    borderRadius: BorderRadius.circular(999),
    child: BackdropFilter(
      filter: ImageFilter.blur(sigmaX: 16, sigmaY: 16),
      child: Material(
        color: Colors.black.withValues(alpha: 0.34),
        shape: StadiumBorder(
          side: BorderSide(
            color: Colors.white.withValues(alpha: 0.16),
            width: 0.7,
          ),
        ),
        child: InkWell(
          onTap: OnTap,
          borderRadius: BorderRadius.circular(999),
          child: Padding(
            padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 9),
            child: Text(
              Label,
              style: const TextStyle(
                color: Colors.white,
                fontSize: 13.5,
                fontWeight: FontWeight.w500,
              ),
            ),
          ),
        ),
      ),
    ),
  );
}

class _FrostedHintPill extends StatelessWidget {
  const _FrostedHintPill({
    super.key,
    required this.TextValue,
    this.AccentColor,
    this.Compact = false,
  });

  final String TextValue;
  final Color? AccentColor;
  final bool Compact;

  @override
  Widget build(BuildContext Context) => ClipRRect(
    borderRadius: BorderRadius.circular(999),
    child: BackdropFilter(
      filter: ImageFilter.blur(sigmaX: 14, sigmaY: 14),
      child: Container(
        padding: EdgeInsets.symmetric(
          horizontal: Compact ? 12 : 16,
          vertical: Compact ? 5 : 8,
        ),
        decoration: BoxDecoration(
          color: Colors.black.withValues(alpha: 0.42),
          borderRadius: BorderRadius.circular(999),
          border: Border.all(
            color: (AccentColor ?? Colors.white).withValues(
              alpha: AccentColor != null ? 0.45 : 0.14,
            ),
            width: 0.8,
          ),
        ),
        child: Text(
          TextValue,
          textAlign: TextAlign.center,
          style: TextStyle(
            color: AccentColor ?? Colors.white.withValues(alpha: 0.92),
            fontSize: Compact ? 12.5 : 13,
            fontWeight: FontWeight.w500,
          ),
        ),
      ),
    ),
  );
}

class _ScannerActionControl extends StatelessWidget {
  const _ScannerActionControl({
    required this.IconDataValue,
    required this.Label,
    required this.Active,
    required this.ActiveColor,
    required this.Enabled,
    required this.OnTap,
  });

  final IconData IconDataValue;
  final String Label;
  final bool Active;
  final Color ActiveColor;
  final bool Enabled;
  final VoidCallback OnTap;

  @override
  Widget build(BuildContext Context) => Opacity(
    opacity: Enabled ? 1.0 : 0.4,
    child: GestureDetector(
      onTap: Enabled ? OnTap : null,
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          ClipOval(
            child: BackdropFilter(
              filter: ImageFilter.blur(sigmaX: 16, sigmaY: 16),
              child: AnimatedContainer(
                duration: const Duration(milliseconds: 200),
                width: 54,
                height: 54,
                decoration: BoxDecoration(
                  shape: BoxShape.circle,
                  color: Active
                      ? ActiveColor.withValues(alpha: 0.24)
                      : Colors.black.withValues(alpha: 0.36),
                  border: Border.all(
                    color: Active
                        ? ActiveColor.withValues(alpha: 0.72)
                        : Colors.white.withValues(alpha: 0.18),
                    width: 1.0,
                  ),
                ),
                child: Icon(
                  IconDataValue,
                  color: Active ? ActiveColor : Colors.white,
                  size: 24,
                ),
              ),
            ),
          ),
          const SizedBox(height: 7),
          Text(
            Label,
            style: TextStyle(
              color: Active
                  ? ActiveColor
                  : Colors.white.withValues(alpha: 0.84),
              fontSize: 12,
              fontWeight: FontWeight.w500,
              shadows: const [
                Shadow(color: Color(0x88000000), blurRadius: 6),
              ],
            ),
          ),
        ],
      ),
    ),
  );
}

class _CameraErrorFallback extends StatelessWidget {
  const _CameraErrorFallback({
    required this.AllowManualSwitch,
    required this.OnManual,
  });

  final bool AllowManualSwitch;
  final VoidCallback OnManual;

  @override
  Widget build(BuildContext Context) => Center(
    child: Padding(
      padding: const EdgeInsets.symmetric(horizontal: 32),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          Icon(
            Icons.videocam_off_rounded,
            size: 42,
            color: Colors.white.withValues(alpha: 0.65),
          ),
          const SizedBox(height: 14),
          const Text(
            '无法打开相机',
            style: TextStyle(
              color: Colors.white,
              fontSize: 16,
              fontWeight: FontWeight.w600,
            ),
          ),
          const SizedBox(height: 6),
          Text(
            '请在系统权限中允许相机访问，或改用手动输入添加码。',
            textAlign: TextAlign.center,
            style: TextStyle(
              color: Colors.white.withValues(alpha: 0.68),
              fontSize: 13.5,
            ),
          ),
          if (AllowManualSwitch) ...[
            const SizedBox(height: 18),
            FilledButton(
              onPressed: OnManual,
              child: const Text('改为手动输入'),
            ),
          ],
        ],
      ),
    ),
  );
}
