import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:material_ui/material_ui.dart';

import 'tokens.dart';

/// 为窗口操作提供一个可访问性节点。
class WinUiButton extends StatelessWidget {
  const WinUiButton({
    super.key,
    required this.Label,
    required this.OnPressed,
    this.Child,
    this.Accent = false,
    this.Hyperlink = false,
    this.Subtle = false,
    this.Danger = false,
    this.Compact = false,
    this.Style,
  });

  final String Label;
  final VoidCallback? OnPressed;
  final Widget? Child;
  final bool Accent;
  final bool Hyperlink;
  final bool Subtle;
  final bool Danger;
  final bool Compact;
  final fluent.ButtonStyle? Style;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Content = Child ?? Text(Label);
    final Padding = Compact
        ? const EdgeInsets.symmetric(horizontal: 12, vertical: 6)
        : const EdgeInsets.symmetric(horizontal: 16, vertical: 8);
    final EffectiveStyle =
        Style ??
        fluent.ButtonStyle(
          backgroundColor: WidgetStateProperty.resolveWith((States) {
            if (States.isDisabled) {
              return Subtle || Hyperlink ? Colors.transparent : T.SubCard;
            }
            if (Accent) {
              if (States.isPressed) return T.AccentPressed;
              if (States.isHovered) return T.AccentHover;
              return T.Accent;
            }
            if (Danger && (States.isHovered || States.isPressed)) {
              return T.DangerBg;
            }
            if (Subtle || Hyperlink) {
              if (States.isPressed) return T.SubtlePressed;
              return States.isHovered ? T.SubtleHover : Colors.transparent;
            }
            if (States.isPressed) return T.ControlPressed;
            if (States.isHovered) return T.ControlHover;
            return T.ControlBg;
          }),
          foregroundColor: WidgetStateProperty.resolveWith((States) {
            if (States.isDisabled) return T.InkTertiary;
            if (Accent) return T.OnAccent;
            if (Danger) return T.Danger;
            if (Hyperlink) return T.Accent;
            return T.Ink;
          }),
          textStyle: const WidgetStatePropertyAll(
            TextStyle(fontSize: 13, height: 1.4, fontWeight: FontWeight.w400),
          ),
          shape: WidgetStatePropertyAll(
            RoundedRectangleBorder(
              borderRadius: BorderRadius.circular(7),
              side: Accent || Subtle || Hyperlink
                  ? BorderSide.none
                  : BorderSide(color: T.ControlStroke),
            ),
          ),
          padding: WidgetStatePropertyAll(Padding),
        );
    final Widget Button = Hyperlink
        ? fluent.HyperlinkButton(
            onPressed: OnPressed,
            style: EffectiveStyle,
            child: Content,
          )
        : Accent
        ? fluent.FilledButton(
            onPressed: OnPressed,
            style: EffectiveStyle,
            child: Content,
          )
        : fluent.Button(
            onPressed: OnPressed,
            style: EffectiveStyle,
            child: Content,
          );
    return Semantics(
      container: true,
      button: true,
      enabled: OnPressed != null,
      label: Label,
      onTap: OnPressed,
      excludeSemantics: true,
      child: Button,
    );
  }
}

/// WinUI 3 图标命令按钮。
class WinUiIconButton extends StatelessWidget {
  const WinUiIconButton({
    super.key,
    required this.Label,
    this.IconValue,
    this.IconBuilder,
    required this.OnPressed,
    this.Outlined = false,
    this.SizeValue = 32,
    this.IconSize = 17,
  }) : assert((IconValue == null) != (IconBuilder == null));

  final String Label;
  final IconData? IconValue;
  final Widget Function(Color Ink)? IconBuilder;
  final VoidCallback? OnPressed;
  final bool Outlined;
  final double SizeValue;
  final double IconSize;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return Tooltip(
      message: Label,
      excludeFromSemantics: true,
      child: Semantics(
        button: true,
        enabled: OnPressed != null,
        label: Label,
        onTap: OnPressed,
        excludeSemantics: true,
        child: fluent.HoverButton(
          semanticLabel: Label,
          onPressed: OnPressed,
          builder: (Context, States) {
            final Disabled = OnPressed == null;
            final Ink = Disabled
                ? T.InkTertiary
                : States.isHovered || States.isFocused
                ? T.Accent
                : T.Ink;
            final Bg = Disabled
                ? Colors.transparent
                : States.isPressed
                ? (Outlined ? T.ControlPressed : T.SubtlePressed)
                : States.isHovered
                ? (Outlined ? T.ControlHover : T.SubtleHover)
                : (Outlined ? T.ControlBg : Colors.transparent);
            return AnimatedContainer(
              duration: const Duration(milliseconds: 100),
              width: SizeValue,
              height: SizeValue,
              decoration: BoxDecoration(
                color: Bg,
                borderRadius: BorderRadius.circular(6),
                border: Outlined
                    ? Border.all(color: T.ControlBottomStroke)
                    : null,
              ),
              child: Center(
                child:
                    IconBuilder?.call(Ink) ??
                    Icon(IconValue, size: IconSize, color: Ink),
              ),
            );
          },
        ),
      ),
    );
  }
}

/// WinUI 3 现代凹槽式分段切换控件（用于 Settings 行内选项，单一整体轨道 + 选中浮起胶囊）。
class WinUiSegmentedControl<T> extends StatelessWidget {
  const WinUiSegmentedControl({
    super.key,
    required this.Segments,
    required this.Selected,
    required this.OnChanged,
  });

  final List<({T Value, String Label, IconData? Icon})> Segments;
  final T Selected;
  final ValueChanged<T>? OnChanged;

  @override
  Widget build(BuildContext Context) {
    final Tokens = FluentTokens.FromContext(Context);
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    return Container(
      padding: const EdgeInsets.all(3),
      decoration: BoxDecoration(
        color: Dark ? Tokens.MicaBase : Tokens.SubCard,
        borderRadius: BorderRadius.circular(6),
        border: Border.all(color: Tokens.DividerStroke),
      ),
      child: Wrap(
        spacing: 2,
        runSpacing: 3,
        children: [
          for (var I = 0; I < Segments.length; I++) ...[
            _WinUiChoicePill<T>(
              Tokens: Tokens,
              Dark: Dark,
              Label: Segments[I].Label,
              IconValue: Segments[I].Icon,
              Active: Segments[I].Value == Selected,
              OnTap: OnChanged == null
                  ? null
                  : () => OnChanged!(Segments[I].Value),
            ),
          ],
        ],
      ),
    );
  }
}

class _WinUiChoicePill<T> extends StatelessWidget {
  const _WinUiChoicePill({
    required this.Tokens,
    required this.Dark,
    required this.Label,
    required this.IconValue,
    required this.Active,
    required this.OnTap,
  });

  final FluentTokens Tokens;
  final bool Dark;
  final String Label;
  final IconData? IconValue;
  final bool Active;
  final VoidCallback? OnTap;

  @override
  Widget build(BuildContext Context) => Semantics(
    button: true,
    selected: Active,
    label: Label,
    onTap: OnTap,
    excludeSemantics: true,
    child: fluent.HoverButton(
      semanticLabel: Label,
      onPressed: OnTap,
      builder: (Context, States) {
        final ActiveBg = Dark ? Tokens.SubCard : Tokens.CardBg;
        final Bg = Active
            ? ActiveBg
            : States.isPressed
            ? Tokens.SubtlePressed
            : States.isHovered
            ? Tokens.SubtleHover
            : Colors.transparent;
        return AnimatedContainer(
          duration: const Duration(milliseconds: 110),
          constraints: const BoxConstraints(minHeight: 27),
          padding: const EdgeInsets.symmetric(horizontal: 11, vertical: 3),
          decoration: BoxDecoration(
            color: Bg,
            borderRadius: BorderRadius.circular(4),
            border: Active
                ? Border.all(
                    color: Dark ? Tokens.ControlStroke : Tokens.CardStroke,
                  )
                : Border.all(color: Colors.transparent),
            boxShadow: Active && !Dark
                ? const [
                    BoxShadow(
                      color: Color(0x0F000000),
                      blurRadius: 2,
                      offset: Offset(0, 1),
                    ),
                  ]
                : null,
          ),
          child: Row(
            mainAxisSize: MainAxisSize.min,
            children: [
              if (IconValue != null) ...[
                Icon(
                  IconValue,
                  size: 13,
                  color: Active ? Tokens.Accent : Tokens.InkSecondary,
                ),
                const SizedBox(width: 6),
              ],
              Text(
                Label,
                style: TextStyle(
                  fontSize: 12.5,
                  fontWeight: Active ? FontWeight.w600 : FontWeight.w400,
                  color: Active ? Tokens.Accent : Tokens.InkSecondary,
                ),
              ),
            ],
          ),
        );
      },
    ),
  );
}
