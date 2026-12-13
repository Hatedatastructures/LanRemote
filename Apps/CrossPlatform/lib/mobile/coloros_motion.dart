import 'dart:math' as math;
import 'dart:ui';

import 'package:flutter/foundation.dart' show ValueListenable;
import 'package:flutter/physics.dart';
import 'package:material_ui/material_ui.dart';

import 'coloros_icons.dart';
import 'native_bridges.dart';

/// iOS 26 + ColorOS 17 真实弹簧物理参数（基于质量/刚度/阻尼，可中途打断并继承速度）。
abstract final class FluidSprings {
  /// 胶囊滑动与开关弹簧：利落跟手、极轻柔过冲、无卡通晃动。
  static const LiquidPill = SpringDescription(mass: 1.0, stiffness: 420.0, damping: 30.0);

  /// 触控按压与回弹弹簧：有分量感的阻尼压感 + 柔和弹性回弹。
  static const Tactile = SpringDescription(mass: 1.05, stiffness: 460.0, damping: 27.0);

  /// 页面切换与容器展开弹簧：临界阻尼，顺滑稳定。
  static const Sheet = SpringDescription(mass: 1.0, stiffness: 320.0, damping: 34.0);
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

/// ColorOS 17 悬浮流体毛玻璃胶囊底部导航栏：
/// 真实弹簧物理滑块 + 按压缩放微反馈 + 横向指尖滑动跟手切换（含跨栏轻振与松手速度继承，无夸张果冻变形）。
class LiquidGlassTabBar extends StatefulWidget {
  const LiquidGlassTabBar({
    super.key,
    required this.Items,
    required this.SelectedIndex,
    required this.OnSelected,
    this.PageProgress,
    this.Compact = false,
  });

  final List<({ColorOsGlyph Glyph, String Label})> Items;
  final int SelectedIndex;
  final ValueChanged<int> OnSelected;
  final ValueListenable<double>? PageProgress;
  final bool Compact;

  @override
  State<LiquidGlassTabBar> createState() => _LiquidGlassTabBarState();
}

class _LiquidGlassTabBarState extends State<LiquidGlassTabBar>
    with SingleTickerProviderStateMixin {
  late final AnimationController _Pos = AnimationController.unbounded(
    vsync: this,
    value: widget.SelectedIndex.toDouble(),
  );
  bool _Dragging = false;
  int? _PressedIndex;
  int _LastHoverSlot = -1;

  @override
  void didUpdateWidget(LiquidGlassTabBar Old) {
    super.didUpdateWidget(Old);
    if (!_Dragging && Old.SelectedIndex != widget.SelectedIndex) {
      _SpringTo(widget.SelectedIndex.toDouble(), _Pos.velocity);
    }
  }

  void _SpringTo(double Target, [double Velocity = 0.0]) {
    final Sim = SpringSimulation(
      FluidSprings.LiquidPill,
      _Pos.value,
      Target,
      Velocity,
    );
    _Pos.animateWith(Sim);
  }

  @override
  void dispose() {
    _Pos.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Scheme = Theme.of(Context).colorScheme;
    final Accent = Scheme.primary;
    final Muted = Scheme.onSurfaceVariant;
    final BottomInset = MediaQuery.paddingOf(Context).bottom;
    final ScreenWidth = MediaQuery.sizeOf(Context).width;
    final CompactCapsule = ScreenWidth >= 520;
    final Count = widget.Items.length;

    final Bar = ClipRRect(
      borderRadius: BorderRadius.circular(31),
      child: BackdropFilter(
        filter: ImageFilter.blur(sigmaX: 24, sigmaY: 24),
        child: Container(
          height: 62,
          padding: const EdgeInsets.all(4),
          decoration: BoxDecoration(
            borderRadius: BorderRadius.circular(31),
            color: Dark
                ? const Color(0xE8161C28)
                : const Color(0xF0FFFFFF),
            border: Border.all(
              color: Dark
                  ? Colors.white.withValues(alpha: 0.11)
                  : Colors.white.withValues(alpha: 0.96),
              width: 0.9,
            ),
            boxShadow: [
              BoxShadow(
                color: Colors.black.withValues(alpha: Dark ? 0.42 : 0.085),
                blurRadius: 24,
                spreadRadius: -4,
                offset: const Offset(0, 8),
              ),
            ],
          ),
          child: ClipRRect(
            borderRadius: BorderRadius.circular(27),
            child: LayoutBuilder(
              builder: (Context, Bounds) {
                final SlotW = Bounds.maxWidth / Count;
                return GestureDetector(
                  behavior: HitTestBehavior.translucent,
                  onHorizontalDragStart: (Details) {
                    _Pos.stop();
                    final Index = (Details.localPosition.dx / SlotW)
                        .floor()
                        .clamp(0, Count - 1);
                    setState(() {
                      _Dragging = true;
                      _PressedIndex = Index;
                      _LastHoverSlot = Index;
                    });
                  },
                  onHorizontalDragUpdate: (Details) {
                    final Next = ((Details.localPosition.dx / SlotW) - 0.5)
                        .clamp(0.0, (Count - 1).toDouble());
                    _Pos.value = Next;
                    final Hover = Next.round().clamp(0, Count - 1);
                    if (Hover != _LastHoverSlot) {
                      _LastHoverSlot = Hover;
                      HapticCue.ModifierLock();
                      setState(() => _PressedIndex = Hover);
                    }
                  },
                  onHorizontalDragEnd: (Details) {
                    final VelSlots =
                        Details.velocity.pixelsPerSecond.dx / SlotW;
                    final Projected = (_Pos.value + VelSlots * 0.08)
                        .round()
                        .clamp(0, Count - 1);
                    setState(() {
                      _Dragging = false;
                      _PressedIndex = null;
                    });
                    _SpringTo(
                      Projected.toDouble(),
                      VelSlots.clamp(-14.0, 14.0),
                    );
                    if (Projected != widget.SelectedIndex) {
                      widget.OnSelected(Projected);
                    }
                  },
                  onHorizontalDragCancel: () {
                    setState(() {
                      _Dragging = false;
                      _PressedIndex = null;
                    });
                    _SpringTo(widget.SelectedIndex.toDouble());
                  },
                  child: AnimatedBuilder(
                    animation: _Pos,
                    builder: (_, __) {
                      // 严格限制在 [0, Count - 1] 并采用同心圆角（外 31 - 内边距 4 = 内 27），
                      // 确保滑到最左/最右贴边时圆弧严丝合缝贴合、永不出现矩形裁切或留缝。
                      final P = _Pos.value.clamp(0.0, (Count - 1).toDouble());
                      return Stack(
                        clipBehavior: Clip.none,
                        children: [
                          Positioned(
                            left: P * SlotW,
                            top: 0,
                            bottom: 0,
                            width: SlotW,
                            child: Container(
                              decoration: BoxDecoration(
                                borderRadius: BorderRadius.circular(27),
                                color: Dark
                                    ? Accent.withValues(
                                        alpha: _Dragging ? 0.26 : 0.22,
                                      )
                                    : Accent.withValues(
                                        alpha: _Dragging ? 0.15 : 0.11,
                                      ),
                                border: Border.all(
                                  color: Dark
                                      ? Accent.withValues(alpha: 0.28)
                                      : Accent.withValues(alpha: 0.14),
                                  width: 0.75,
                                ),
                              ),
                            ),
                          ),
                          Row(
                            children: [
                              for (var I = 0; I < Count; ++I)
                                Expanded(
                                  child: _TabSlot(
                                    Item: widget.Items[I],
                                    ActiveFraction: (1.0 - (P - I).abs())
                                        .clamp(0.0, 1.0),
                                    Pressed: _PressedIndex == I,
                                    Accent: Accent,
                                    Muted: Muted,
                                    OnTapDown: () =>
                                        setState(() => _PressedIndex = I),
                                    OnTapCancel: () =>
                                        setState(() => _PressedIndex = null),
                                    OnTap: () {
                                      setState(() => _PressedIndex = null);
                                      if (I != widget.SelectedIndex) {
                                        HapticCue.Detent();
                                      }
                                      _SpringTo(I.toDouble());
                                      widget.OnSelected(I);
                                    },
                                  ),
                                ),
                            ],
                          ),
                        ],
                      );
                    },
                  ),
                );
              },
            ),
          ),
        ),
      ),
    );

    return Padding(
      padding: EdgeInsets.fromLTRB(
        18,
        4,
        18,
        BottomInset > 0 ? BottomInset + 8 : 14,
      ),
      child: CompactCapsule
          ? Align(
              alignment: Alignment.bottomCenter,
              heightFactor: 1.0,
              child: ConstrainedBox(
                constraints: const BoxConstraints(maxWidth: 344),
                child: Bar,
              ),
            )
          : Bar,
    );
  }
}

/// 平板横屏左侧居中悬浮液态玻璃胶囊导航栏：
/// 与手机端 LiquidGlassTabBar 完全同源（毛玻璃实感、同心圆角、可竖向拖拽划选 + 真实弹簧阻尼），
/// 竖排居中悬浮于画布左侧，零边框割裂、零色差断层。
class ColorOsTabletRail extends StatefulWidget {
  const ColorOsTabletRail({
    super.key,
    required this.Items,
    required this.SelectedIndex,
    required this.OnSelected,
  });

  final List<({ColorOsGlyph Glyph, String Label})> Items;
  final int SelectedIndex;
  final ValueChanged<int> OnSelected;

  @override
  State<ColorOsTabletRail> createState() => _ColorOsTabletRailState();
}

class _ColorOsTabletRailState extends State<ColorOsTabletRail>
    with SingleTickerProviderStateMixin {
  static const double _CapsuleWidth = 70.0;
  static const double _InnerPad = 4.0;
  static const double _MinCapsuleHeight = 240.0;
  static const double _MaxCapsuleHeight = 468.0;

  late final AnimationController _Pos;
  bool _Dragging = false;
  int? _PressedIndex;
  int? _LastHoverSlot;

  @override
  void initState() {
    super.initState();
    _Pos = AnimationController.unbounded(
      vsync: this,
      value: widget.SelectedIndex.toDouble(),
    );
  }

  @override
  void didUpdateWidget(ColorOsTabletRail Old) {
    super.didUpdateWidget(Old);
    if (!_Dragging && Old.SelectedIndex != widget.SelectedIndex) {
      _SpringTo(widget.SelectedIndex.toDouble());
    }
  }

  void _SpringTo(double Target, [double Velocity = 0.0]) {
    final Sim = SpringSimulation(
      const SpringDescription(mass: 1.0, stiffness: 460.0, damping: 32.0),
      _Pos.value,
      Target,
      Velocity,
    );
    _Pos.animateWith(Sim);
  }

  @override
  void dispose() {
    _Pos.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Scheme = Theme.of(Context).colorScheme;
    final Accent = Scheme.primary;
    final Muted = Scheme.onSurfaceVariant;
    final Insets = MediaQuery.paddingOf(Context);
    final Count = widget.Items.length;
    const OuterRadius = _CapsuleWidth / 2; // 35
    const InnerRadius = OuterRadius - _InnerPad; // 31（严格同心圆角，顶底无缝贴合）

    return Padding(
      padding: EdgeInsets.fromLTRB(
        Insets.left + 16,
        Insets.top + 12,
        4,
        Insets.bottom + 12,
      ),
      child: LayoutBuilder(
        builder: (Context, OuterBounds) {
          final CapsuleHeight = (OuterBounds.maxHeight * 0.68).clamp(
            _MinCapsuleHeight,
            _MaxCapsuleHeight,
          );
          return Center(
            child: ClipRRect(
              borderRadius: BorderRadius.circular(OuterRadius),
              child: BackdropFilter(
                filter: ImageFilter.blur(sigmaX: 24, sigmaY: 24),
                child: Container(
                  width: _CapsuleWidth,
                  height: CapsuleHeight,
                  padding: const EdgeInsets.all(_InnerPad),
                  decoration: BoxDecoration(
                    borderRadius: BorderRadius.circular(OuterRadius),
                    color: Dark
                        ? const Color(0xE8161C28)
                        : const Color(0xF0FFFFFF),
                    border: Border.all(
                      color: Dark
                          ? Colors.white.withValues(alpha: 0.11)
                          : Colors.white.withValues(alpha: 0.96),
                      width: 0.9,
                    ),
                    boxShadow: [
                      BoxShadow(
                        color: Colors.black.withValues(
                          alpha: Dark ? 0.42 : 0.085,
                        ),
                        blurRadius: 24,
                        spreadRadius: -4,
                        offset: const Offset(0, 8),
                      ),
                    ],
                  ),
                  child: ClipRRect(
                    borderRadius: BorderRadius.circular(InnerRadius),
                    child: LayoutBuilder(
                      builder: (Context, Bounds) {
                        final SlotH = Bounds.maxHeight / Count;
                        return GestureDetector(
                          behavior: HitTestBehavior.translucent,
                          onVerticalDragStart: (Details) {
                            _Pos.stop();
                            final Index = (Details.localPosition.dy / SlotH)
                                .floor()
                                .clamp(0, Count - 1);
                            setState(() {
                              _Dragging = true;
                              _PressedIndex = Index;
                              _LastHoverSlot = Index;
                            });
                          },
                          onVerticalDragUpdate: (Details) {
                            final Next =
                                ((Details.localPosition.dy / SlotH) - 0.5)
                                    .clamp(0.0, (Count - 1).toDouble());
                            _Pos.value = Next;
                            final Hover = Next.round().clamp(0, Count - 1);
                            if (Hover != _LastHoverSlot) {
                              _LastHoverSlot = Hover;
                              HapticCue.ModifierLock();
                              setState(() => _PressedIndex = Hover);
                            }
                          },
                          onVerticalDragEnd: (Details) {
                            final VelSlots =
                                Details.velocity.pixelsPerSecond.dy / SlotH;
                            final Projected = (_Pos.value + VelSlots * 0.08)
                                .round()
                                .clamp(0, Count - 1);
                            setState(() {
                              _Dragging = false;
                              _PressedIndex = null;
                            });
                            _SpringTo(
                              Projected.toDouble(),
                              VelSlots.clamp(-14.0, 14.0),
                            );
                            if (Projected != widget.SelectedIndex) {
                              widget.OnSelected(Projected);
                            }
                          },
                          onVerticalDragCancel: () {
                            setState(() {
                              _Dragging = false;
                              _PressedIndex = null;
                            });
                            _SpringTo(widget.SelectedIndex.toDouble());
                          },
                          child: AnimatedBuilder(
                            animation: _Pos,
                            builder: (_, __) {
                              final P =
                                  _Pos.value.clamp(0.0, (Count - 1).toDouble());
                              return Stack(
                                clipBehavior: Clip.none,
                                children: [
                                  Positioned(
                                    left: 0,
                                    right: 0,
                                    top: P * SlotH,
                                    height: SlotH,
                                    child: Container(
                                      decoration: BoxDecoration(
                                        borderRadius: BorderRadius.circular(
                                          InnerRadius,
                                        ),
                                        color: Dark
                                            ? Accent.withValues(
                                                alpha: _Dragging ? 0.26 : 0.22,
                                              )
                                            : Accent.withValues(
                                                alpha: _Dragging ? 0.15 : 0.11,
                                              ),
                                        border: Border.all(
                                          color: Dark
                                              ? Accent.withValues(alpha: 0.28)
                                              : Accent.withValues(alpha: 0.14),
                                          width: 0.75,
                                        ),
                                      ),
                                    ),
                                  ),
                                  Column(
                                    children: [
                                      for (var I = 0; I < Count; ++I)
                                        Expanded(
                                          child: SizedBox(
                                            width: double.infinity,
                                            child: _TabSlot(
                                              Item: widget.Items[I],
                                              ActiveFraction:
                                                  (1.0 - (P - I).abs())
                                                      .clamp(0.0, 1.0),
                                              Pressed: _PressedIndex == I,
                                              Accent: Accent,
                                              Muted: Muted,
                                              OnTapDown: () => setState(
                                                () => _PressedIndex = I,
                                              ),
                                              OnTapCancel: () => setState(
                                                () => _PressedIndex = null,
                                              ),
                                              OnTap: () {
                                                setState(
                                                  () => _PressedIndex = null,
                                                );
                                                if (I != widget.SelectedIndex) {
                                                  HapticCue.Detent();
                                                }
                                                _SpringTo(I.toDouble());
                                                widget.OnSelected(I);
                                              },
                                            ),
                                          ),
                                        ),
                                    ],
                                  ),
                                ],
                              );
                            },
                          ),
                        );
                      },
                    ),
                  ),
                ),
              ),
            ),
          );
        },
      ),
    );
  }
}

class _TabSlot extends StatelessWidget {
  const _TabSlot({
    required this.Item,
    required this.ActiveFraction,
    required this.Pressed,
    required this.Accent,
    required this.Muted,
    required this.OnTapDown,
    required this.OnTapCancel,
    required this.OnTap,
  });

  final ({ColorOsGlyph Glyph, String Label}) Item;
  final double ActiveFraction;
  final bool Pressed;
  final Color Accent;
  final Color Muted;
  final VoidCallback OnTapDown;
  final VoidCallback OnTapCancel;
  final VoidCallback OnTap;

  @override
  Widget build(BuildContext Context) {
    final Active = ActiveFraction > 0.5;
    final Tint = Color.lerp(Muted, Accent, ActiveFraction)!;
    return Semantics(
      selected: Active,
      button: true,
      label: Item.Label,
      child: GestureDetector(
        behavior: HitTestBehavior.opaque,
        onTapDown: (_) => OnTapDown(),
        onTapCancel: OnTapCancel,
        onTap: OnTap,
        child: AnimatedScale(
          scale: Pressed ? 0.91 : 1.0,
          duration: const Duration(milliseconds: 110),
          curve: Curves.easeOut,
          child: Column(
            mainAxisAlignment: MainAxisAlignment.center,
            children: [
              ColorOsIcon(
                Item.Glyph,
                ColorValue: Tint,
                Size: 21,
                Filled: Active,
              ),
              const SizedBox(height: 2),
              Text(
                Item.Label,
                maxLines: 1,
                style: TextStyle(
                  fontSize: 11,
                  fontWeight: Active ? FontWeight.w600 : FontWeight.w400,
                  color: Tint,
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

/// 120Hz 顺滑横向推进路由（进出双向临界阻尼减速 + 柔和边缘景深，零抽搐、零闪跳）。
Route<T> ColorOsPageRoute<T>(WidgetBuilder Builder) => PageRouteBuilder<T>(
  transitionDuration: const Duration(milliseconds: 300),
  reverseTransitionDuration: const Duration(milliseconds: 260),
  maintainState: true,
  pageBuilder: (Context, _, __) => Builder(Context),
  transitionsBuilder: _BuildSlideTransition,
);

/// 全屏沉浸式远控桌面专用转场（阻尼缩放淡入淡出，底层主页全程常驻零黑闪、零抽搐）。
Route<T> ColorOsDesktopPageRoute<T>(WidgetBuilder Builder) =>
    PageRouteBuilder<T>(
      transitionDuration: const Duration(milliseconds: 280),
      reverseTransitionDuration: const Duration(milliseconds: 230),
      maintainState: true,
      opaque: false,
      pageBuilder: (Context, _, __) => Builder(Context),
      transitionsBuilder: (Context, Primary, _, Child) {
        const Forward = Cubic(0.22, 1.0, 0.36, 1.0);
        final CurveValue = Primary.status == AnimationStatus.reverse
            ? Forward.flipped
            : Forward;
        final Curved = Primary.drive(CurveTween(curve: CurveValue));
        final ScaleAnim = Curved.drive(Tween<double>(begin: 0.94, end: 1.0));
        return FadeTransition(
          opacity: Curved,
          child: ScaleTransition(scale: ScaleAnim, child: Child),
        );
      },
    );

/// 用于 Navigator.pages 的 120Hz 顺滑横向推进 Page（动态跟随 settings.Child 重建，零掉帧、零闪跳）。
class ColorOsTransitionPage<T> extends Page<T> {
  const ColorOsTransitionPage({
    required this.Child,
    super.key,
    super.name,
  });

  final Widget Child;

  @override
  Route<T> createRoute(BuildContext Context) => _ColorOsPageRoute<T>(this);
}

class _ColorOsPageRoute<T> extends PageRoute<T> {
  _ColorOsPageRoute(ColorOsTransitionPage<T> PageValue)
      : super(settings: PageValue);

  ColorOsTransitionPage<T> get _Page => settings as ColorOsTransitionPage<T>;

  @override
  bool get maintainState => true;

  @override
  Color? get barrierColor => null;

  @override
  String? get barrierLabel => null;

  @override
  Duration get transitionDuration => const Duration(milliseconds: 300);

  @override
  Duration get reverseTransitionDuration => const Duration(milliseconds: 260);

  @override
  Widget buildPage(
    BuildContext Context,
    Animation<double> Primary,
    Animation<double> Secondary,
  ) =>
      _Page.Child;

  @override
  Widget buildTransitions(
    BuildContext Context,
    Animation<double> Primary,
    Animation<double> Secondary,
    Widget Child,
  ) =>
      _BuildSlideTransition(Context, Primary, Secondary, Child);
}

Widget _BuildSlideTransition(
  BuildContext Context,
  Animation<double> Primary,
  Animation<double> Secondary,
  Widget Child,
) {
  const FluidCurve = Cubic(0.22, 1.0, 0.36, 1.0);
  // 关键：返回（reverse）时必须翻转曲线，确保离场同样是“初速干脆、尾段丝滑阻尼减速”，彻底杜绝卡顿后突然甩出抽搐。
  final InCurve = Primary.status == AnimationStatus.reverse
      ? FluidCurve.flipped
      : FluidCurve;
  final OutCurve = Secondary.status == AnimationStatus.reverse
      ? FluidCurve.flipped
      : FluidCurve;

  final SlideIn = Primary.drive(
    Tween<Offset>(
      begin: const Offset(1.0, 0.0),
      end: Offset.zero,
    ).chain(CurveTween(curve: InCurve)),
  );
  final SlideOut = Secondary.drive(
    Tween<Offset>(
      begin: Offset.zero,
      end: const Offset(-0.20, 0.0),
    ).chain(CurveTween(curve: OutCurve)),
  );
  final DimOut = Secondary.drive(
    Tween<double>(begin: 0.0, end: 0.14).chain(CurveTween(curve: OutCurve)),
  );

  return SlideTransition(
    position: SlideOut,
    child: SlideTransition(
      position: SlideIn,
      child: AnimatedBuilder(
        animation: DimOut,
        builder: (_, Content) => DimOut.value <= 0.002
            ? Content!
            : Stack(
                fit: StackFit.passthrough,
                children: [
                  Content!,
                  Positioned.fill(
                    child: IgnorePointer(
                      child: ColoredBox(
                        color: Colors.black.withValues(alpha: DimOut.value),
                      ),
                    ),
                  ),
                ],
              ),
        child: Child,
      ),
    ),
  );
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
            final Track = Color.lerp(OffColor, OnColor, T)!
                .withValues(alpha: Disabled ? 0.45 : 1.0);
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
                            color: Colors.black.withValues(alpha: Dark ? 0.25 : 0.08),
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
                                  fontWeight: (P - I).abs() < 0.5 ? FontWeight.w600 : FontWeight.w500,
                                  color: Color.lerp(
                                    Dark ? const Color(0xFF8E8E93) : const Color(0xFF6C6C70),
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
