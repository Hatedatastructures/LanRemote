import 'dart:math' as math;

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

/// 真实弹簧物理触控容器：按下阻尼微缩 + 轻微压感微光遮罩，松手按真实弹簧动力学回弹（支持中途打断）。
class SpringPressable extends StatefulWidget {
  const SpringPressable({
    super.key,
    required this.Child,
    required this.OnTap,
    this.PressedScale = 0.962,
    this.BorderRadiusValue = 20,
    this.EnableHaptic = false,
  });

  final Widget Child;
  final VoidCallback? OnTap;
  final double PressedScale;
  final double BorderRadiusValue;
  final bool EnableHaptic;

  @override
  State<SpringPressable> createState() => _SpringPressableState();
}

class _SpringPressableState extends State<SpringPressable>
    with SingleTickerProviderStateMixin {
  late final AnimationController _Scale = AnimationController.unbounded(
    vsync: this,
    value: 1.0,
  );

  void _AnimateTo(double Target) {
    if (MediaQuery.disableAnimationsOf(context)) {
      _Scale.value = Target;
      return;
    }
    final Sim = SpringSimulation(
      FluidSprings.Tactile,
      _Scale.value,
      Target,
      _Scale.velocity,
    );
    _Scale.animateWith(Sim);
  }

  @override
  void dispose() {
    _Scale.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) {
    if (widget.OnTap == null) return widget.Child;
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Range = (1.0 - widget.PressedScale).abs().clamp(0.01, 0.2);
    return GestureDetector(
      behavior: HitTestBehavior.opaque,
      onTapDown: (_) => _AnimateTo(widget.PressedScale),
      onTapCancel: () => _AnimateTo(1.0),
      onTapUp: (_) => _AnimateTo(1.0),
      onTap: () {
        if (widget.EnableHaptic) HapticCue.Detent();
        widget.OnTap?.call();
      },
      child: AnimatedBuilder(
        animation: _Scale,
        builder: (_, Child) {
          final ScaleVal = _Scale.value.clamp(0.90, 1.03);
          final Depth = ((1.0 - ScaleVal) / Range).clamp(0.0, 1.0);
          // 保持子树拓扑恒定（DecoratedBox 前景层），绝不在按压中途切换 Stack/Child，
          // 避免子控件与手势识别器被重建。
          return Transform.scale(
            scale: ScaleVal,
            child: DecoratedBox(
              position: DecorationPosition.foreground,
              decoration: BoxDecoration(
                borderRadius: BorderRadius.circular(widget.BorderRadiusValue),
                color: Depth <= 0.005
                    ? Colors.transparent
                    : (Dark ? Colors.white : Colors.black).withValues(
                        alpha: Depth * (Dark ? 0.055 : 0.038),
                      ),
              ),
              child: Child,
            ),
          );
        },
        child: widget.Child,
      ),
    );
  }
}

/// 非侵入式全局弹簧按压容器：通过底层 Listener 感知指针按压与松手，不抢占子控件手势，
/// 让整张多分区设备卡片（壁纸区 + 信息区）在任意位置触碰都有统一的阻尼下压与弹性回弹质感。
class TactilePressFrame extends StatefulWidget {
  const TactilePressFrame({
    super.key,
    required this.Child,
    this.PressedScale = 0.972,
    this.BorderRadiusValue = 20,
  });

  final Widget Child;
  final double PressedScale;
  final double BorderRadiusValue;

  @override
  State<TactilePressFrame> createState() => _TactilePressFrameState();
}

class _TactilePressFrameState extends State<TactilePressFrame>
    with SingleTickerProviderStateMixin {
  late final AnimationController _Scale = AnimationController.unbounded(
    vsync: this,
    value: 1.0,
  );
  int? _ActivePointer;
  Offset? _DownPosition;

  void _AnimateTo(double Target) {
    if (MediaQuery.disableAnimationsOf(context)) {
      _Scale.value = Target;
      return;
    }
    final Sim = SpringSimulation(
      FluidSprings.Tactile,
      _Scale.value,
      Target,
      _Scale.velocity,
    );
    _Scale.animateWith(Sim);
  }

  void _Release() {
    if (_ActivePointer == null) return;
    _ActivePointer = null;
    _DownPosition = null;
    _AnimateTo(1.0);
  }

  @override
  void dispose() {
    _Scale.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Range = (1.0 - widget.PressedScale).abs().clamp(0.01, 0.2);
    return Listener(
      behavior: HitTestBehavior.translucent,
      onPointerDown: (Event) {
        if (_ActivePointer != null) return;
        _ActivePointer = Event.pointer;
        _DownPosition = Event.position;
        _AnimateTo(widget.PressedScale);
      },
      onPointerMove: (Event) {
        if (Event.pointer != _ActivePointer || _DownPosition == null) return;
        if ((Event.position - _DownPosition!).distance > 12.0) {
          _Release();
        }
      },
      onPointerUp: (Event) {
        if (Event.pointer == _ActivePointer) _Release();
      },
      onPointerCancel: (Event) {
        if (Event.pointer == _ActivePointer) _Release();
      },
      child: AnimatedBuilder(
        animation: _Scale,
        builder: (_, Child) {
          final ScaleVal = _Scale.value.clamp(0.92, 1.02);
          final Depth = ((1.0 - ScaleVal) / Range).clamp(0.0, 1.0);
          // 保持子树拓扑恒定，绝不在按压动画中切换 Child / Stack，防止吞掉内部 GestureDetector/InkWell 点击。
          return Transform.scale(
            scale: ScaleVal,
            child: DecoratedBox(
              position: DecorationPosition.foreground,
              decoration: BoxDecoration(
                borderRadius: BorderRadius.circular(widget.BorderRadiusValue),
                color: Depth <= 0.005
                    ? Colors.transparent
                    : (Dark ? Colors.white : Colors.black).withValues(
                        alpha: Depth * (Dark ? 0.045 : 0.03),
                      ),
              ),
              child: Child,
            ),
          );
        },
        child: widget.Child,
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
      if (MediaQuery.disableAnimationsOf(context)) {
        _Thumb.value = widget.Value ? 1 : 0;
        return;
      }
      final Sim = SpringSimulation(
        FluidSprings.LiquidPill,
        _Thumb.value,
        widget.Value ? 1.0 : 0.0,
        _Thumb.velocity,
      );
      _Thumb.animateWith(Sim);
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
      if (MediaQuery.disableAnimationsOf(context)) {
        _Pos.value = widget.SelectedIndex.toDouble();
        return;
      }
      final Sim = SpringSimulation(
        FluidSprings.LiquidPill,
        _Pos.value,
        widget.SelectedIndex.toDouble(),
        _Pos.velocity,
      );
      _Pos.animateWith(Sim);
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
