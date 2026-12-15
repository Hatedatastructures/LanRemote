import 'dart:ui';

import 'package:flutter/physics.dart';
import 'package:material_ui/material_ui.dart';

import '../coloros_icons.dart';
import '../native_bridges.dart';
import 'tab_bar.dart';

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
  static const double _MinCapsuleHeight = 272.0;
  static const double _MaxCapsuleHeight = 372.0;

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
    if (MediaQuery.disableAnimationsOf(context)) {
      _Pos.value = Target;
      return;
    }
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
          final CapsuleHeight = (OuterBounds.maxHeight * 0.54).clamp(
            _MinCapsuleHeight,
            _MaxCapsuleHeight,
          );
          return Center(
            child: ClipRRect(
              borderRadius: BorderRadius.circular(OuterRadius),
              child: BackdropFilter(
                filter: ImageFilter.blur(sigmaX: 10, sigmaY: 10),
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
                              final P = _Pos.value.clamp(
                                0.0,
                                (Count - 1).toDouble(),
                              );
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
                                            child: LiquidGlassTabSlot(
                                              Item: widget.Items[I],
                                              ActiveFraction:
                                                  (1.0 - (P - I).abs()).clamp(
                                                    0.0,
                                                    1.0,
                                                  ),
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
