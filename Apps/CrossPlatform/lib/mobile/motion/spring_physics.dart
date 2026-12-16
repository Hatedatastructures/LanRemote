import 'dart:math' as math;

import 'package:flutter/gestures.dart' show kPrimaryButton;
import 'package:flutter/physics.dart';
import 'package:material_ui/material_ui.dart';

import '../native_bridges.dart';

/// iOS 26 + ColorOS 17 真实弹簧物理参数（基于质量/刚度/阻尼，可中途打断并继承速度）。
abstract final class FluidSprings {
  /// 胶囊滑动与开关弹簧：利落跟手、极轻柔过冲、无卡通晃动。
  static const LiquidPill = SpringDescription(
    mass: 1.0,
    stiffness: 420.0,
    damping: 30.0,
  );

  /// 触控按压与回弹弹簧：有分量感的阻尼压感 + 柔和弹性回弹。
  static const Tactile = SpringDescription(
    mass: 1.05,
    stiffness: 460.0,
    damping: 27.0,
  );

  /// 页面切换与容器展开弹簧：临界阻尼，顺滑稳定。
  static const Sheet = SpringDescription(
    mass: 1.0,
    stiffness: 320.0,
    damping: 34.0,
  );
}

/// ColorOS 17 / iOS 26 风格全局阻尼弹性滚动行为（安卓全列表与画廊统一丝滑过卷回弹）。
class ColorOsScrollBehavior extends MaterialScrollBehavior {
  const ColorOsScrollBehavior();

  @override
  ScrollPhysics getScrollPhysics(BuildContext Context) =>
      const BouncingScrollPhysics(
        decelerationRate: ScrollDecelerationRate.normal,
        parent: AlwaysScrollableScrollPhysics(),
      );

  @override
  Widget buildOverscrollIndicator(
    BuildContext Context,
    Widget Child,
    ScrollableDetails Details,
  ) => Child;
}

/// 控件和设备卡共用按压动画。触点按下立即给出反馈，确认点击仍由手势识别器决定。
abstract class _PressSurface extends StatefulWidget {
  const _PressSurface({
    super.key,
    required this.Child,
    required this.PressedScale,
    this.BorderRadiusValue = 20,
  });

  final Widget Child;
  final double PressedScale;
  final double BorderRadiusValue;

  @override
  State<_PressSurface> createState() => _PressSurfaceState();
}

class SpringPressable extends _PressSurface {
  const SpringPressable({
    super.key,
    required super.Child,
    required this.OnTap,
    super.PressedScale = 0.962,
    super.BorderRadiusValue,
    this.EnableHaptic = false,
  });

  final VoidCallback? OnTap;
  final bool EnableHaptic;
}

/// 只观察指针，不参与内部按钮、菜单和滚动区的手势竞争。
class TactilePressFrame extends _PressSurface {
  const TactilePressFrame({
    super.key,
    required super.Child,
    super.PressedScale = 0.972,
    super.BorderRadiusValue,
  });
}

void _SpringTo(
  BuildContext Context,
  AnimationController Controller,
  double Target, [
  SpringDescription Spring = FluidSprings.LiquidPill,
]) {
  if (MediaQuery.disableAnimationsOf(Context)) {
    Controller.value = Target;
    return;
  }
  Controller.animateWith(
    SpringSimulation(
      Spring,
      Controller.value,
      Target,
      Controller.velocity,
      snapToEnd: true,
    ),
  );
}

class _PressSurfaceState extends State<_PressSurface>
    with SingleTickerProviderStateMixin {
  late final _Scale = AnimationController.unbounded(vsync: this, value: 1);
  int? _Pointer;
  Offset _Start = Offset.zero;

  void _Release(PointerEvent Event) {
    if (Event.pointer != _Pointer) return;
    _Pointer = null;
    _SpringTo(context, _Scale, 1, FluidSprings.Tactile);
  }

  @override
  void didUpdateWidget(_PressSurface Old) {
    super.didUpdateWidget(Old);
    if (widget case SpringPressable(OnTap: null)) {
      _Pointer = null;
      _Scale.value = 1;
    }
  }

  @override
  void dispose() {
    _Scale.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) {
    final Surface = widget;
    final Button = Surface is SpringPressable ? Surface : null;
    if (Button != null && Button.OnTap == null) return Surface.Child;
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Range = (1.0 - Surface.PressedScale).abs().clamp(0.01, 0.2);
    final Opacity = Button == null
        ? (Dark ? 0.045 : 0.03)
        : (Dark ? 0.055 : 0.038);
    final Radius = BorderRadius.circular(Surface.BorderRadiusValue);
    // 只更新变换和前景，不重挂正在处理按压的子树。
    final Visual = AnimatedBuilder(
      animation: _Scale,
      child: Surface.Child,
      builder: (_, Child) {
        final Scale = Button == null
            ? _Scale.value.clamp(0.92, 1.02)
            : _Scale.value.clamp(0.90, 1.03);
        final Depth = ((1 - Scale) / Range).clamp(0.0, 1.0);
        return Transform.scale(
          scale: Scale,
          child: DecoratedBox(
            position: DecorationPosition.foreground,
            decoration: BoxDecoration(
              borderRadius: Radius,
              color: Depth <= 0.005
                  ? Colors.transparent
                  : (Dark ? Colors.white : Colors.black).withValues(
                      alpha: Depth * Opacity,
                    ),
            ),
            child: Child,
          ),
        );
      },
    );
    return Listener(
      behavior: HitTestBehavior.translucent,
      onPointerDown: (Event) {
        if (_Pointer != null ||
            (Button != null && Event.buttons != kPrimaryButton))
          return;
        _Pointer = Event.pointer;
        _Start = Event.position;
        _SpringTo(context, _Scale, Surface.PressedScale, FluidSprings.Tactile);
      },
      onPointerMove: (Event) {
        if (Event.pointer == _Pointer &&
            (Event.position - _Start).distanceSquared > 144) {
          _Release(Event);
        }
      },
      onPointerUp: _Release,
      onPointerCancel: _Release,
      child: Button == null
          ? Visual
          : GestureDetector(
              behavior: HitTestBehavior.opaque,
              onTap: () {
                if (Button.EnableHaptic) HapticCue.Detent();
                Button.OnTap?.call();
              },
              child: Visual,
            ),
    );
  }
}

/// 真实弹簧物理 OPPO 扁平开关（支持平滑弹性滑块 + 轻按拉伸）。
class ColorOsSwitch extends StatefulWidget {
  const ColorOsSwitch({
    super.key,
    required this.Value,
    required this.OnChanged,
    this.AutoHaptic = true,
  });

  final bool Value;
  final ValueChanged<bool>? OnChanged;
  final bool AutoHaptic;

  @override
  State<ColorOsSwitch> createState() => _ColorOsSwitchState();
}

class _ColorOsSwitchState extends State<ColorOsSwitch>
    with SingleTickerProviderStateMixin {
  late final AnimationController _Thumb = AnimationController.unbounded(
    vsync: this,
    value: widget.Value ? 1.0 : 0.0,
  );
  bool _Down = false;

  @override
  void didUpdateWidget(ColorOsSwitch Old) {
    super.didUpdateWidget(Old);
    if (Old.Value != widget.Value) {
      _SpringTo(context, _Thumb, widget.Value ? 1 : 0);
    }
  }

  @override
  void dispose() {
    _Thumb.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    // Apple iOS 原生 systemGreen 开关轨道 + 中性冷灰关闭态
    final OnColor = Dark ? const Color(0xFF30D158) : const Color(0xFF34C759);
    final OffColor = Dark ? const Color(0xFF39393D) : const Color(0xFFE5E5EA);
    final Disabled = widget.OnChanged == null;

    return Semantics(
      toggled: widget.Value,
      enabled: !Disabled,
      child: GestureDetector(
        onTapDown: Disabled ? null : (_) => setState(() => _Down = true),
        onTapCancel: () => setState(() => _Down = false),
        onTapUp: Disabled
            ? null
            : (_) {
                setState(() => _Down = false);
                final Next = !widget.Value;
                if (widget.AutoHaptic) HapticCue.Toggle(Next);
                widget.OnChanged!(Next);
              },
        child: AnimatedBuilder(
          animation: _Thumb,
          builder: (_, __) {
            final T = _Thumb.value.clamp(0.0, 1.0);
            final Track = Color.lerp(
              OffColor,
              OnColor,
              T,
            )!.withValues(alpha: Disabled ? 0.45 : 1.0);
            final ThumbW = _Down ? 27.0 : 24.0;
            final Left = 2.0 + T * (50.0 - 4.0 - ThumbW);
            return Container(
              width: 50,
              height: 28,
              decoration: BoxDecoration(
                color: Track,
                borderRadius: BorderRadius.circular(999),
              ),
              child: Stack(
                children: [
                  Positioned(
                    left: math.max(2.0, Left),
                    top: 2,
                    child: AnimatedContainer(
                      duration: const Duration(milliseconds: 120),
                      width: ThumbW,
                      height: 24,
                      decoration: BoxDecoration(
                        color: Colors.white,
                        borderRadius: BorderRadius.circular(999),
                        boxShadow: [
                          BoxShadow(
                            color: Colors.black.withValues(alpha: 0.15),
                            blurRadius: 4,
                            offset: const Offset(0, 1.5),
                          ),
                        ],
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
}

/// 真实弹簧物理扁平分栏胶囊（用于团队/批量等页签）。
class ColorOsSegmentedPill extends StatefulWidget {
  const ColorOsSegmentedPill({
    super.key,
    required this.Labels,
    required this.SelectedIndex,
    required this.OnChanged,
  });

  final List<String> Labels;
  final int SelectedIndex;
  final ValueChanged<int> OnChanged;

  @override
  State<ColorOsSegmentedPill> createState() => _ColorOsSegmentedPillState();
}

class _ColorOsSegmentedPillState extends State<ColorOsSegmentedPill>
    with SingleTickerProviderStateMixin {
  late final AnimationController _Pos = AnimationController.unbounded(
    vsync: this,
    value: widget.SelectedIndex.toDouble(),
  );

  @override
  void didUpdateWidget(ColorOsSegmentedPill Old) {
    super.didUpdateWidget(Old);
    if (Old.SelectedIndex != widget.SelectedIndex) {
      _SpringTo(context, _Pos, widget.SelectedIndex.toDouble());
    }
  }

  @override
  void dispose() {
    _Pos.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Count = widget.Labels.length;

    return Container(
      height: 40,
      padding: const EdgeInsets.all(3),
      decoration: BoxDecoration(
        color: Dark ? const Color(0xFF1C1C1E) : const Color(0xFFE5E5EA),
        borderRadius: BorderRadius.circular(12),
      ),
      child: LayoutBuilder(
        builder: (Context, Bounds) {
          final SegW = Bounds.maxWidth / Count;
          return AnimatedBuilder(
            animation: _Pos,
            builder: (_, __) {
              final P = _Pos.value.clamp(0.0, (Count - 1).toDouble());
              return Stack(
                children: [
                  Positioned(
                    left: P * SegW,
                    top: 0,
                    bottom: 0,
                    width: SegW,
                    child: Container(
                      decoration: BoxDecoration(
                        color: Dark ? const Color(0xFF3A3A3C) : Colors.white,
                        borderRadius: BorderRadius.circular(9),
                        boxShadow: [
                          BoxShadow(
                            color: Colors.black.withValues(
                              alpha: Dark ? 0.25 : 0.08,
                            ),
                            blurRadius: 4,
                            offset: const Offset(0, 1),
                          ),
                        ],
                      ),
                    ),
                  ),
                  Row(
                    children: [
                      for (var I = 0; I < Count; ++I)
                        Expanded(
                          child: GestureDetector(
                            behavior: HitTestBehavior.opaque,
                            onTap: () => widget.OnChanged(I),
                            child: Center(
                              child: Text(
                                widget.Labels[I],
                                style: TextStyle(
                                  fontSize: 13.5,
                                  fontWeight: (P - I).abs() < 0.5
                                      ? FontWeight.w600
                                      : FontWeight.w500,
                                  color: Color.lerp(
                                    Dark
                                        ? const Color(0xFF8E8E93)
                                        : const Color(0xFF6C6C70),
                                    Dark ? Colors.white : Colors.black,
                                    (1.0 - (P - I).abs()).clamp(0.0, 1.0),
                                  ),
                                ),
                              ),
                            ),
                          ),
                        ),
                    ],
                  ),
                ],
              );
            },
          );
        },
      ),
    );
  }
}
