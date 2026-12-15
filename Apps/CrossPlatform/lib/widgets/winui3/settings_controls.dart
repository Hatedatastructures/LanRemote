import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:material_ui/material_ui.dart';

import '../../workspace_icons.dart';
import 'tokens.dart';

/// 主题选择器以工作区的实际左右分栏展示浅色、深色和跟随系统。
class WinUiThemePicker extends StatelessWidget {
  const WinUiThemePicker({
    super.key,
    required this.Selected,
    required this.OnChanged,
  });

  final ThemeMode Selected;
  final ValueChanged<ThemeMode>? OnChanged;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return Wrap(
      spacing: 12,
      runSpacing: 10,
      alignment: WrapAlignment.end,
      children: [
        for (final (Mode, Label) in const [
          (ThemeMode.system, '跟随系统'),
          (ThemeMode.light, '浅色'),
          (ThemeMode.dark, '深色'),
        ])
          _Option(T, Mode, Label),
      ],
    );
  }

  Widget _Option(FluentTokens T, ThemeMode Mode, String Label) {
    final Active = Mode == Selected;
    final Action = OnChanged == null ? null : () => OnChanged!(Mode);
    return Semantics(
      button: true,
      label: Label,
      enabled: Action != null,
      selected: Active,
      onTap: Action,
      excludeSemantics: true,
      child: fluent.HoverButton(
        semanticLabel: Label,
        onPressed: Action,
        builder: (Context, States) => Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            AnimatedContainer(
              duration: const Duration(milliseconds: 110),
              width: 72,
              height: 44,
              clipBehavior: Clip.antiAlias,
              foregroundDecoration: BoxDecoration(
                borderRadius: BorderRadius.circular(7),
                border: Border.all(
                  color: Active || States.isHovered
                      ? T.Accent
                      : T.ControlStroke,
                  width: Active ? 2 : 1,
                ),
              ),
              decoration: BoxDecoration(borderRadius: BorderRadius.circular(7)),
              child: Stack(
                fit: StackFit.expand,
                children: [
                  CustomPaint(painter: _ThemePreview(Mode, T.Accent)),
                  if (Active)
                    Positioned(
                      right: 5,
                      bottom: 5,
                      child: CircleAvatar(
                        radius: 7,
                        backgroundColor: T.Accent,
                        child: Icon(
                          WorkspaceSymbols.Check,
                          size: 8,
                          color: T.OnAccent,
                        ),
                      ),
                    ),
                ],
              ),
            ),
            const SizedBox(height: 5),
            Text(
              Label,
              style: TextStyle(
                fontSize: 12,
                color: Active ? T.Accent : T.InkSecondary,
                fontWeight: Active ? FontWeight.w600 : FontWeight.w400,
              ),
            ),
          ],
        ),
      ),
    );
  }
}

class _ThemePreview extends CustomPainter {
  const _ThemePreview(this.Mode, this.Accent);

  final ThemeMode Mode;
  final Color Accent;

  @override
  void paint(Canvas CanvasValue, Size SizeValue) {
    void Panel(FluentTokens T) {
      final Fill = Paint();
      CanvasValue.drawRect(
        Offset.zero & SizeValue,
        Fill..color = T.LayerCanvas,
      );
      CanvasValue.drawRect(
        const Rect.fromLTWH(0, 0, 19, 44),
        Fill..color = T.MicaBase,
      );
      void Line(double X, double Y, double Width, double Height, Color Ink) {
        CanvasValue.drawRRect(
          RRect.fromRectAndRadius(
            Rect.fromLTWH(X, Y, Width, Height),
            const Radius.circular(2),
          ),
          Fill..color = Ink,
        );
      }

      Line(4, 8, 11, 3, Accent);
      Line(4, 15, 9, 2, T.InkTertiary.withValues(alpha: 0.48));
      Line(4, 21, 10, 2, T.InkTertiary.withValues(alpha: 0.48));
      Line(25, 8, 17, 3, T.InkSecondary);
      Line(25, 15, 40, 9, T.DividerStroke);
      Line(25, 28, 40, 9, T.DividerStroke);
    }

    if (Mode != ThemeMode.dark) Panel(FluentTokens.Light);
    if (Mode == ThemeMode.light) return;
    CanvasValue.save();
    if (Mode == ThemeMode.system) {
      CanvasValue.clipPath(
        Path()
          ..moveTo(45, 0)
          ..lineTo(72, 0)
          ..lineTo(72, 44)
          ..lineTo(27, 44)
          ..close(),
      );
    }
    Panel(FluentTokens.Dark);
    CanvasValue.restore();
  }

  @override
  bool shouldRepaint(_ThemePreview Old) =>
      Old.Mode != Mode || Old.Accent != Accent;
}

/// 设置分组内的行。窄窗口和大字号下将右侧控件移到下一行。
class WinUiSettingsRow extends StatelessWidget {
  const WinUiSettingsRow({
    super.key,
    required this.Title,
    required this.IconValue,
    this.Description,
    this.Trailing,
    this.OnTap,
  });

  final String Title;
  final IconData IconValue;
  final String? Description;
  final Widget? Trailing;
  final VoidCallback? OnTap;

  Widget _BuildContent(BuildContext Context, FluentTokens T) {
    final Header = Row(
      children: [
        SizedBox(
          width: 22,
          child: Icon(IconValue, size: 17, color: T.InkSecondary),
        ),
        const SizedBox(width: 13),
        Expanded(
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            mainAxisSize: MainAxisSize.min,
            children: [
              Text(
                Title,
                style: TextStyle(
                  fontSize: 14,
                  height: 1.35,
                  fontWeight: FontWeight.w400,
                  color: T.Ink,
                ),
              ),
              if (Description != null && Description!.isNotEmpty) ...[
                const SizedBox(height: 2),
                Text(
                  Description!,
                  style: TextStyle(
                    fontSize: 12,
                    height: 1.35,
                    color: T.InkSecondary,
                  ),
                ),
              ],
            ],
          ),
        ),
      ],
    );
    return LayoutBuilder(
      builder: (Context, Bounds) {
        final Narrow =
            Bounds.maxWidth < 482 * MediaQuery.textScalerOf(Context).scale(1);
        if (Narrow && Trailing != null) {
          return Padding(
            padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 12),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Header,
                const SizedBox(height: 10),
                Align(alignment: Alignment.centerRight, child: Trailing!),
              ],
            ),
          );
        }
        return Padding(
          padding: const EdgeInsets.symmetric(horizontal: 18, vertical: 12),
          child: Row(
            crossAxisAlignment: CrossAxisAlignment.center,
            children: [
              Expanded(child: Header),
              if (Trailing != null) ...[
                const SizedBox(width: 16),
                ConstrainedBox(
                  constraints: BoxConstraints(maxWidth: Bounds.maxWidth * 0.55),
                  child: Trailing!,
                ),
              ],
            ],
          ),
        );
      },
    );
  }

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Content = _BuildContent(Context, T);
    if (OnTap == null) return Content;
    return Semantics(
      button: true,
      label: Title,
      hint: Description,
      onTap: OnTap,
      excludeSemantics: true,
      child: fluent.HoverButton(
        onPressed: OnTap,
        builder: (Context, States) {
          final Bg = States.isPressed
              ? T.SubtlePressed
              : States.isHovered
              ? T.SubtleHover
              : Colors.transparent;
          return AnimatedContainer(
            duration: const Duration(milliseconds: 90),
            color: Bg,
            child: Content,
          );
        },
      ),
    );
  }
}

/// 共用图标、标题和操作列。窄窗口把操作移到说明下方。
class WinUiSettingsCard extends StatelessWidget {
  const WinUiSettingsCard({
    super.key,
    this.IconWidget,
    required this.Title,
    this.Description,
    this.Trailing,
    this.Footer,
    this.OnTap,
    this.BottomSpacing = 10,
    this.AccentIcon = false,
  });

  final Widget? IconWidget;
  final String Title;
  final String? Description;
  final Widget? Trailing;
  final Widget? Footer;
  final VoidCallback? OnTap;
  final double BottomSpacing;
  final bool AccentIcon;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Heading = Column(
      mainAxisSize: MainAxisSize.min,
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        Text(Title, style: TextStyle(fontSize: 14, height: 1.4, color: T.Ink)),
        if (Description != null && Description!.isNotEmpty) ...[
          const SizedBox(height: 3),
          Text(
            Description!,
            style: TextStyle(fontSize: 12, height: 1.45, color: T.InkSecondary),
          ),
        ],
      ],
    );
    final Action =
        Trailing ??
        (OnTap == null
            ? null
            : Icon(
                WorkspaceSymbols.ChevronRight,
                size: 11,
                color: T.InkSecondary,
              ));
    final RowContent = Row(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        if (IconWidget != null) ...[
          SizedBox(
            width: 24,
            height: Description == null ? 24 : 40,
            child: Center(
              child: IconTheme(
                data: IconThemeData(
                  size: 18,
                  color: AccentIcon ? T.Accent : T.InkSecondary,
                ),
                child: IconWidget!,
              ),
            ),
          ),
          const SizedBox(width: 12),
        ],
        Expanded(
          child: LayoutBuilder(
            builder: (Context, Bounds) {
              final StackAction =
                  Bounds.maxWidth <
                  440 * MediaQuery.textScalerOf(Context).scale(1);
              return Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Row(
                    children: [
                      Expanded(child: Heading),
                      if (!StackAction && Action != null) ...[
                        const SizedBox(width: 12),
                        Action,
                      ],
                    ],
                  ),
                  if (Footer != null) ...[const SizedBox(height: 12), Footer!],
                  if (StackAction && Action != null) ...[
                    const SizedBox(height: 12),
                    Action,
                  ],
                ],
              );
            },
          ),
        ),
      ],
    );

    Widget BuildStaticSurface(Color Bg) => Container(
      decoration: BoxDecoration(
        color: Bg,
        borderRadius: BorderRadius.circular(10),
        border: Border.all(color: T.CardStroke),
      ),
      padding: const EdgeInsets.symmetric(horizontal: 17, vertical: 13),
      child: RowContent,
    );

    Widget BuildInteractiveSurface(Color Bg) => AnimatedContainer(
      duration: const Duration(milliseconds: 90),
      decoration: BoxDecoration(
        color: Bg,
        borderRadius: BorderRadius.circular(10),
        border: Border.all(color: T.CardStroke),
      ),
      padding: const EdgeInsets.symmetric(horizontal: 17, vertical: 13),
      child: RowContent,
    );

    return Padding(
      padding: EdgeInsets.only(bottom: BottomSpacing),
      child: OnTap == null
          ? BuildStaticSurface(T.CardBg)
          : Semantics(
              button: true,
              label: Title,
              onTap: OnTap,
              excludeSemantics: true,
              child: fluent.HoverButton(
                semanticLabel: Title,
                onPressed: OnTap,
                builder: (Context, States) => BuildInteractiveSurface(
                  States.isHovered || States.isPressed
                      ? T.CardSecondary
                      : T.CardBg,
                ),
              ),
            ),
    );
  }
}

/// Windows 11 Settings 开关卡片。
class WinUiToggleCard extends StatelessWidget {
  const WinUiToggleCard({
    super.key,
    this.IconWidget,
    required this.Title,
    this.Description,
    required this.Value,
    required this.OnChanged,
    this.BottomSpacing = 10,
    this.AccentIcon = false,
  });

  final Widget? IconWidget;
  final String Title;
  final String? Description;
  final bool Value;
  final ValueChanged<bool>? OnChanged;
  final double BottomSpacing;
  final bool AccentIcon;

  @override
  Widget build(BuildContext Context) {
    return WinUiSettingsCard(
      IconWidget: IconWidget,
      Title: Title,
      Description: Description,
      BottomSpacing: BottomSpacing,
      AccentIcon: AccentIcon,
      Trailing: Semantics(
        toggled: Value,
        enabled: OnChanged != null,
        label: Title,
        onTap: OnChanged == null ? null : () => OnChanged!(!Value),
        excludeSemantics: true,
        child: fluent.ToggleSwitch(
          checked: Value,
          onChanged: OnChanged,
          semanticLabel: Title,
        ),
      ),
    );
  }
}
