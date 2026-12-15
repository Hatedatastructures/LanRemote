import 'dart:ui';

import 'package:flutter/foundation.dart' show ValueListenable;
import 'package:flutter/physics.dart';
import 'package:material_ui/material_ui.dart';

import '../coloros_icons.dart';
import '../native_bridges.dart';
import 'spring_physics.dart';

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
    if (MediaQuery.disableAnimationsOf(context)) {
      _Pos.value = Target;
      return;
    }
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
    final Tablet =
        ScreenWidth >= 600 && MediaQuery.sizeOf(Context).height >= 460;
    final Count = widget.Items.length;

    final Bar = ClipRRect(
      borderRadius: BorderRadius.circular(31),
      child: BackdropFilter(
        filter: ImageFilter.blur(sigmaX: 10, sigmaY: 10),
        child: Container(
          height: 62,
          padding: const EdgeInsets.all(4),
          decoration: BoxDecoration(
            borderRadius: BorderRadius.circular(31),
            color: Dark ? const Color(0xE8161C28) : const Color(0xF0FFFFFF),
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
                                  child: LiquidGlassTabSlot(
                                    Item: widget.Items[I],
                                    ActiveFraction: (1.0 - (P - I).abs()).clamp(
                                      0.0,
                                      1.0,
                                    ),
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
                constraints: BoxConstraints(maxWidth: Tablet ? 440 : 344),
                child: Bar,
              ),
            )
          : Bar,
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
