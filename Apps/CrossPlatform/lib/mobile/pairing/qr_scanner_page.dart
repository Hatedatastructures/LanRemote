import 'dart:async';
import 'dart:math' as math;
import 'dart:ui' show ImageFilter, lerpDouble;

import 'package:flutter/scheduler.dart';
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';
import 'package:mobile_scanner/mobile_scanner.dart';

import '../coloros_icons.dart';
import '../native_bridges.dart';

part 'qr_overlay_painter.dart';
part 'qr_scanner_controls.dart';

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

/// 大厂级动态贴合扫码页（融合 iOS 相机 + ColorOS 17 流体视觉）：
/// - 全屏沉浸相机 + 动态镂空暗角遮罩
/// - 120Hz 阻尼弹簧实时驱动矩形四角框：发现二维码时直接飞跃缩放并贴合至二维码真实位置
/// - 识别到有效 LanRemote 码后触发锁定脉冲、翠绿高光与触觉确认，随后自动完成配对
class QrScannerPage extends StatefulWidget {
  const QrScannerPage({super.key, this.AllowManualSwitch = false});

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
    );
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
  void didChangeDependencies() {
    super.didChangeDependencies();
    if (MediaQuery.disableAnimationsOf(context) || _Locked) {
      _SweepController.stop();
    } else if (!_SweepController.isAnimating) {
      _SweepController.repeat();
    }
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
                      OnManual: () =>
                          Navigator.pop(Context, const QrScanResult.Manual()),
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
                          builder: (_, Scale, Child) =>
                              Transform.scale(scale: Scale, child: Child),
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
