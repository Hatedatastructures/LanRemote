import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:material_ui/material_ui.dart';

import 'tokens.dart';

/// WinUI 3 官方 `SelectorBar`（扁平页签 + 底部 3px 主题蓝指示条）。
class WinUiSelectorBar<T> extends StatelessWidget {
  const WinUiSelectorBar({
    super.key,
    required this.Segments,
    required this.Selected,
    required this.OnChanged,
    this.ShowDivider = true,
  });

  final List<({T Value, String Label, IconData? Icon})> Segments;
  final T Selected;
  final ValueChanged<T>? OnChanged;
  final bool ShowDivider;

  @override
  Widget build(BuildContext Context) {
    final Tokens = FluentTokens.FromContext(Context);
    return Column(
      mainAxisSize: MainAxisSize.min,
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        SingleChildScrollView(
          scrollDirection: Axis.horizontal,
          child: Row(
            mainAxisSize: MainAxisSize.min,
            children: [
              for (final Item in Segments)
                _SelectorBarItem<T>(
                  Tokens: Tokens,
                  Label: Item.Label,
                  IconValue: Item.Icon,
                  Active: Item.Value == Selected,
                  OnTap: OnChanged == null
                      ? null
                      : () => OnChanged!(Item.Value),
                ),
            ],
          ),
        ),
        if (ShowDivider) Container(height: 1, color: Tokens.DividerStroke),
      ],
    );
  }
}

class _SelectorBarItem<T> extends StatelessWidget {
  const _SelectorBarItem({
    required this.Tokens,
    required this.Label,
    required this.IconValue,
    required this.Active,
    required this.OnTap,
  });

  final FluentTokens Tokens;
  final String Label;
  final IconData? IconValue;
  final bool Active;
  final VoidCallback? OnTap;

  @override
  Widget build(BuildContext Context) => Padding(
    padding: const EdgeInsets.only(right: 4),
    child: Semantics(
      button: true,
      selected: Active,
      label: Label,
      onTap: OnTap,
      excludeSemantics: true,
      child: fluent.HoverButton(
        semanticLabel: Label,
        onPressed: OnTap,
        builder: (Context, States) {
          final Bg = States.isPressed
              ? Tokens.SubtlePressed
              : States.isHovered
              ? Tokens.SubtleHover
              : Colors.transparent;
          return AnimatedContainer(
            duration: const Duration(milliseconds: 100),
            constraints: const BoxConstraints(minHeight: 38),
            padding: const EdgeInsets.symmetric(horizontal: 12),
            decoration: BoxDecoration(
              color: Bg,
              borderRadius: BorderRadius.circular(6),
            ),
            child: Stack(
              alignment: Alignment.center,
              children: [
                Row(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    if (IconValue != null) ...[
                      Icon(
                        IconValue,
                        size: 14,
                        color: Active ? Tokens.Accent : Tokens.InkSecondary,
                      ),
                      const SizedBox(width: 7),
                    ],
                    Text(
                      Label,
                      style: TextStyle(
                        fontSize: 13.5,
                        fontWeight: Active ? FontWeight.w700 : FontWeight.w400,
                        color: Active ? Tokens.Accent : Tokens.InkSecondary,
                      ),
                    ),
                  ],
                ),
                if (Active)
                  Positioned(
                    bottom: 0,
                    child: Container(
                      width: 18,
                      height: 3,
                      decoration: BoxDecoration(
                        color: Tokens.Accent,
                        borderRadius: BorderRadius.circular(2),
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

/// 懒加载保活页面栈 + 130ms WinUI 3 GPU 合成微入场动效：切页不销毁状态、不重解码壁纸，丝滑无卡顿。
class WinUiPageDeck extends StatefulWidget {
  const WinUiPageDeck({
    super.key,
    required this.ActiveIndex,
    required this.Children,
  });

  final int ActiveIndex;
  final List<Widget> Children;

  @override
  State<WinUiPageDeck> createState() => _WinUiPageDeckState();
}

class _WinUiPageDeckState extends State<WinUiPageDeck>
    with SingleTickerProviderStateMixin {
  late final AnimationController _Anim = AnimationController(
    vsync: this,
    duration: const Duration(milliseconds: 130),
    value: 1.0,
  );
  late final Animation<double> _Opacity = CurvedAnimation(
    parent: _Anim,
    curve: Curves.easeOutCubic,
  );
  late final Animation<Offset> _Slide = Tween<Offset>(
    begin: const Offset(0, 0.012),
    end: Offset.zero,
  ).animate(CurvedAnimation(parent: _Anim, curve: Curves.easeOutCubic));

  @override
  void didUpdateWidget(covariant WinUiPageDeck Old) {
    super.didUpdateWidget(Old);
    if (Old.ActiveIndex != widget.ActiveIndex) {
      _Anim.forward(from: 0.0);
    }
  }

  @override
  void dispose() {
    _Anim.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) => FadeTransition(
    opacity: _Opacity,
    child: SlideTransition(
      position: _Slide,
      child: IndexedStack(index: widget.ActiveIndex, children: widget.Children),
    ),
  );
}
