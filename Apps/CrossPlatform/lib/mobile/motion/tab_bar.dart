import 'dart:ui';

import 'package:flutter/foundation.dart' show ValueListenable;
import 'package:flutter/physics.dart';
import 'package:material_ui/material_ui.dart';

import '../coloros_icons.dart';
import '../native_bridges.dart';
import 'spring_physics.dart';

/// 手机底栏和平板侧栏共用一个拖动与弹簧控制器。
class LiquidGlassTabBar extends StatefulWidget {
  const LiquidGlassTabBar({
    super.key,
    required this.Items,
    required this.SelectedIndex,
    required this.OnSelected,
    this.PageProgress,
    this.Compact = false,
    this.Direction = Axis.horizontal,
  });

  final List<({ColorOsGlyph Glyph, String Label})> Items;
  final int SelectedIndex;
  final ValueChanged<int> OnSelected;
  final ValueListenable<double>? PageProgress;
  final bool Compact;
  final Axis Direction;

  @override
  State<LiquidGlassTabBar> createState() => _LiquidGlassTabBarState();
}

class _LiquidGlassTabBarState extends State<LiquidGlassTabBar>
    with SingleTickerProviderStateMixin {
  late final AnimationController _Pos = AnimationController.unbounded(
    vsync: this,
    value: widget.SelectedIndex.toDouble(),
  );
  bool get _Vertical => widget.Direction == Axis.vertical;
  bool _Dragging = false;
  int? _PressedIndex;
  int _LastHoverSlot = -1;

  @override
  void didUpdateWidget(LiquidGlassTabBar Old) {
    super.didUpdateWidget(Old);
    if (!_Dragging && Old.SelectedIndex != widget.SelectedIndex) {
      _SpringTo(widget.SelectedIndex.toDouble(), _Vertical ? 0 : _Pos.velocity);
    }
  }

  void _SpringTo(double Target, [double Velocity = 0.0]) {
    if (MediaQuery.disableAnimationsOf(context)) {
      _Pos.value = Target;
      return;
    }
    final Sim = SpringSimulation(
      _Vertical
          ? const SpringDescription(mass: 1, stiffness: 460, damping: 32)
          : FluidSprings.LiquidPill,
      _Pos.value,
      Target,
      Velocity,
      snapToEnd: true,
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
    final Insets = MediaQuery.paddingOf(Context);
    if (_Vertical) {
      return Padding(
        padding: EdgeInsets.fromLTRB(
          Insets.left + 16,
          Insets.top + 12,
          4,
          Insets.bottom + 12,
        ),
        child: LayoutBuilder(
          builder: (Context, Bounds) => Center(
            child: _Capsule(
              Context,
              (Bounds.maxHeight * 0.54).clamp(272.0, 372.0),
            ),
          ),
        ),
      );
    }
    final Screen = MediaQuery.sizeOf(Context);
    final Bar = _Capsule(Context, 62);
    return Padding(
      padding: EdgeInsets.fromLTRB(
        18,
        4,
        18,
        Insets.bottom > 0 ? Insets.bottom + 8 : 14,
      ),
      child: Screen.width >= 520
          ? Align(
              alignment: Alignment.bottomCenter,
              heightFactor: 1,
              child: ConstrainedBox(
                constraints: BoxConstraints(
                  maxWidth: Screen.width >= 600 && Screen.height >= 460
                      ? 440
                      : 344,
                ),
                child: Bar,
              ),
            )
          : Bar,
    );
  }

  Widget _Capsule(BuildContext Context, double Height) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Radius = _Vertical ? 35.0 : 31.0;
    final Outer = BorderRadius.circular(Radius);
    final Inner = BorderRadius.circular(Radius - 4);
    return ClipRRect(
      borderRadius: Outer,
      child: BackdropFilter(
        filter: ImageFilter.blur(sigmaX: 10, sigmaY: 10),
        child: Container(
          width: _Vertical ? 70 : null,
          height: Height,
          padding: const EdgeInsets.all(4),
          decoration: BoxDecoration(
            borderRadius: Outer,
            color: Dark ? const Color(0xE8161C28) : const Color(0xF0FFFFFF),
            border: Border.all(
              color: Colors.white.withValues(alpha: Dark ? 0.11 : 0.96),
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
            borderRadius: Inner,
            child: LayoutBuilder(
              builder: (Context, Bounds) => _Track(Context, Bounds, Inner),
            ),
          ),
        ),
      ),
    );
  }

  Widget _Track(
    BuildContext Context,
    BoxConstraints Bounds,
    BorderRadius Radius,
  ) {
    final ThemeValue = Theme.of(Context);
    final Dark = ThemeValue.brightness == Brightness.dark;
    final Accent = ThemeValue.colorScheme.primary;
    final Count = widget.Items.length;
    final Slot = (_Vertical ? Bounds.maxHeight : Bounds.maxWidth) / Count;
    double Position(Offset Point) => (_Vertical ? Point.dy : Point.dx) / Slot;

    void Start(DragStartDetails Details) {
      _Pos.stop();
      setState(() {
        _Dragging = true;
        _LastHoverSlot = Position(
          Details.localPosition,
        ).floor().clamp(0, Count - 1);
        _PressedIndex = _LastHoverSlot;
      });
    }

    void Update(DragUpdateDetails Details) {
      if (!_Dragging) return;
      final Next = (Position(Details.localPosition) - 0.5).clamp(
        0.0,
        (Count - 1).toDouble(),
      );
      _Pos.value = Next;
      final Hover = Next.round();
      if (Hover != _LastHoverSlot) {
        _LastHoverSlot = Hover;
        HapticCue.ModifierLock();
        setState(() => _PressedIndex = Hover);
      }
    }

    void Finish([DragEndDetails? Details]) {
      if (!_Dragging) return;
      final Speed = Details == null
          ? 0.0
          : Position(Details.velocity.pixelsPerSecond);
      final Target = Details == null
          ? widget.SelectedIndex
          : (_Pos.value + Speed * 0.08).round().clamp(0, Count - 1);
      setState(() {
        _Dragging = false;
        _PressedIndex = null;
      });
      _SpringTo(Target.toDouble(), Speed.clamp(-14.0, 14.0));
      if (Target != widget.SelectedIndex) widget.OnSelected(Target);
    }

    Widget Item(int I, double Active) {
      final Tab = LiquidGlassTabSlot(
        Item: widget.Items[I],
        ActiveFraction: Active,
        Pressed: _PressedIndex == I,
        Accent: Accent,
        Muted: ThemeValue.colorScheme.onSurfaceVariant,
        OnTapDown: () => setState(() => _PressedIndex = I),
        OnTapCancel: () => setState(() => _PressedIndex = null),
        OnTap: () {
          setState(() => _PressedIndex = null);
          if (I != widget.SelectedIndex) HapticCue.Detent();
          _SpringTo(I.toDouble());
          widget.OnSelected(I);
        },
      );
      return Expanded(
        child: _Vertical ? SizedBox(width: double.infinity, child: Tab) : Tab,
      );
    }

    // 每帧只有滑块两侧的页签需要插值，其他页签与滑块装饰可以复用。
    final Inactive = List.generate(Count, (I) => Item(I, 0), growable: false);
    return Listener(
      // Flutter 对已识别的拖动可能在系统取消后仍分派 DragEnd。先回到原页并忽略后续结束。
      onPointerCancel: (_) => Finish(),
      child: GestureDetector(
        behavior: HitTestBehavior.translucent,
        onHorizontalDragStart: _Vertical ? null : Start,
        onHorizontalDragUpdate: _Vertical ? null : Update,
        onHorizontalDragEnd: _Vertical ? null : Finish,
        onHorizontalDragCancel: _Vertical ? null : Finish,
        onVerticalDragStart: _Vertical ? Start : null,
        onVerticalDragUpdate: _Vertical ? Update : null,
        onVerticalDragEnd: _Vertical ? Finish : null,
        onVerticalDragCancel: _Vertical ? Finish : null,
        child: AnimatedBuilder(
          animation: _Pos,
          child: DecoratedBox(
            decoration: BoxDecoration(
              borderRadius: Radius,
              color: Accent.withValues(
                alpha: Dark
                    ? (_Dragging ? 0.26 : 0.22)
                    : (_Dragging ? 0.15 : 0.11),
              ),
              border: Border.all(
                color: Accent.withValues(alpha: Dark ? 0.28 : 0.14),
                width: 0.75,
              ),
            ),
          ),
          builder: (_, Indicator) {
            final P = _Pos.value.clamp(0.0, (Count - 1).toDouble());
            return Stack(
              clipBehavior: Clip.none,
              children: [
                Positioned(
                  left: _Vertical ? 0 : P * Slot,
                  top: _Vertical ? P * Slot : 0,
                  right: _Vertical ? 0 : null,
                  bottom: _Vertical ? null : 0,
                  height: _Vertical ? Slot : null,
                  width: _Vertical ? null : Slot,
                  child: Indicator!,
                ),
                Flex(
                  direction: widget.Direction,
                  children: [
                    for (var I = 0; I < Count; ++I)
                      (P - I).abs() >= 1
                          ? Inactive[I]
                          : Item(I, 1 - (P - I).abs()),
                  ],
                ),
              ],
            );
          },
        ),
      ),
    );
  }
}

/// 导航栏与侧边胶囊共享的单个页签槽位。
class LiquidGlassTabSlot extends StatelessWidget {
  const LiquidGlassTabSlot({
    super.key,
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
          duration: MediaQuery.disableAnimationsOf(Context)
              ? Duration.zero
              : const Duration(milliseconds: 110),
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
