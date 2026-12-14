import 'package:material_ui/material_ui.dart';

import 'tokens.dart';

/// 设备、协助、接收和设置共用的页边距与标题样式。
abstract final class WinUiPage {
  static const MaxWidth = 800.0;
  static const Top = 14.0;
  static const HeaderGap = 18.0;

  static double Gutter(BuildContext Context) =>
      MediaQuery.sizeOf(Context).width >= 760 ? 26 : 16;

  static Widget Title(BuildContext Context, String Label) => Semantics(
    header: true,
    child: Text(
      Label,
      maxLines: 1,
      overflow: TextOverflow.ellipsis,
      style: TextStyle(
        fontSize: MediaQuery.sizeOf(Context).width >= 760 ? 22 : 19,
        height: 1.35,
        fontWeight: FontWeight.w700,
        color: FluentTokens.FromContext(Context).Ink,
      ),
    ),
  );
}

/// 侧栏背景（开启系统透明效果时透出 Win11 原生 Mica 云母质感，关闭时平滑退回纯实底）。
class WinUiColorOsBackdrop extends StatelessWidget {
  const WinUiColorOsBackdrop({super.key, required this.Child});

  final Widget Child;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return ValueListenableBuilder<bool>(
      valueListenable: WinUiSystemTransparency,
      builder: (Context, Transparent, _) {
        if (Transparent) {
          return ColoredBox(color: Colors.transparent, child: Child);
        }
        return DecoratedBox(
          decoration: BoxDecoration(
            gradient: LinearGradient(
              begin: Alignment.topLeft,
              end: Alignment.bottomRight,
              colors: [T.MicaBase, T.MicaAlt],
            ),
          ),
          child: Child,
        );
      },
    );
  }
}

/// WinUI 3 TextBox 边框：4px 圆角 + 细描边 + 底部强调线。
class WinUiInputBorder extends OutlineInputBorder {
  const WinUiInputBorder({
    required this.BottomColor,
    required this.BottomWidth,
    super.borderSide,
    super.borderRadius = const BorderRadius.all(Radius.circular(4)),
  });

  final Color BottomColor;
  final double BottomWidth;

  @override
  WinUiInputBorder copyWith({
    BorderSide? borderSide,
    BorderRadius? borderRadius,
    double? gapPadding,
    Color? BottomColor,
    double? BottomWidth,
  }) => WinUiInputBorder(
    borderSide: borderSide ?? this.borderSide,
    borderRadius: borderRadius ?? this.borderRadius,
    BottomColor: BottomColor ?? this.BottomColor,
    BottomWidth: BottomWidth ?? this.BottomWidth,
  );

  @override
  void paint(
    Canvas CanvasValue,
    Rect RectValue, {
    double? gapStart,
    double gapExtent = 0.0,
    double gapPercentage = 0.0,
    TextDirection? textDirection,
  }) {
    super.paint(
      CanvasValue,
      RectValue,
      gapStart: gapStart,
      gapExtent: gapExtent,
      gapPercentage: gapPercentage,
      textDirection: textDirection,
    );
    final Clip = borderRadius.toRRect(RectValue);
    CanvasValue.save();
    CanvasValue.clipRRect(Clip);
    CanvasValue.drawRect(
      Rect.fromLTRB(
        RectValue.left,
        RectValue.bottom - BottomWidth,
        RectValue.right,
        RectValue.bottom,
      ),
      Paint()..color = BottomColor,
    );
    CanvasValue.restore();
  }
}

/// 自带裁剪和细边框的内容面板。
class WinUiSurface extends StatelessWidget {
  const WinUiSurface({
    super.key,
    required this.Child,
    this.PaddingValue,
    this.Radius = 10,
    this.Background,
    this.BorderColor,
    this.Elevated = false,
  });

  final Widget Child;
  final EdgeInsetsGeometry? PaddingValue;
  final double Radius;
  final Color? Background;
  final Color? BorderColor;
  final bool Elevated;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return Material(
      color: Background ?? T.CardBg,
      shape: RoundedRectangleBorder(
        borderRadius: BorderRadius.circular(Radius),
        side: BorderSide(color: BorderColor ?? T.CardStroke),
      ),
      clipBehavior: Clip.antiAlias,
      child: PaddingValue == null
          ? Child
          : Padding(padding: PaddingValue!, child: Child),
    );
  }
}

enum WinUiBadgeTone { Neutral, Success, Accent, Warning, Danger }

/// 简洁内联状态指示器（圆点 + 克制状态文字）。
class WinUiStatusBadge extends StatelessWidget {
  const WinUiStatusBadge({
    super.key,
    required this.Label,
    this.Active = false,
    this.Tone,
    this.ShowDot = true,
  });

  final String Label;
  final bool Active;
  final WinUiBadgeTone? Tone;
  final bool ShowDot;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Effective =
        Tone ?? (Active ? WinUiBadgeTone.Success : WinUiBadgeTone.Neutral);
    final Color Dot = switch (Effective) {
      WinUiBadgeTone.Success => T.Success,
      WinUiBadgeTone.Accent => T.Accent,
      WinUiBadgeTone.Warning => T.Warning,
      WinUiBadgeTone.Danger => T.Danger,
      WinUiBadgeTone.Neutral => T.InkTertiary,
    };
    final Color Ink = switch (Effective) {
      WinUiBadgeTone.Success => T.Success,
      WinUiBadgeTone.Accent => T.Accent,
      WinUiBadgeTone.Warning => T.Warning,
      WinUiBadgeTone.Danger => T.Danger,
      WinUiBadgeTone.Neutral => T.InkSecondary,
    };
    return Row(
      mainAxisSize: MainAxisSize.min,
      children: [
        if (ShowDot) ...[
          Container(
            width: 7,
            height: 7,
            decoration: BoxDecoration(shape: BoxShape.circle, color: Dot),
          ),
          const SizedBox(width: 6),
        ],
        Text(
          Label,
          style: TextStyle(
            fontSize: 12.5,
            height: 1.3,
            fontWeight: FontWeight.w400,
            color: Ink,
            fontFeatures: const [FontFeature.tabularFigures()],
          ),
        ),
      ],
    );
  }
}

/// 键值属性行。
class WinUiKeyValueRow extends StatelessWidget {
  const WinUiKeyValueRow({
    super.key,
    required this.Label,
    required this.Value,
    this.Trailing,
    this.Highlight = false,
    this.Divider = false,
  });

  final String Label;
  final String Value;
  final Widget? Trailing;
  final bool Highlight;
  final bool Divider;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return Column(
      mainAxisSize: MainAxisSize.min,
      children: [
        Padding(
          padding: const EdgeInsets.symmetric(vertical: 9),
          child: Row(
            children: [
              Text(
                Label,
                style: TextStyle(
                  fontSize: 13,
                  fontWeight: FontWeight.w400,
                  color: T.InkSecondary,
                ),
              ),
              const SizedBox(width: 16),
              Expanded(
                child: Align(
                  alignment: Alignment.centerRight,
                  child:
                      Trailing ??
                      Text(
                        Value,
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                        textAlign: TextAlign.end,
                        style: TextStyle(
                          fontSize: 13,
                          fontWeight: FontWeight.w400,
                          color: Highlight ? T.Accent : T.Ink,
                          fontFeatures: const [FontFeature.tabularFigures()],
                        ),
                      ),
                ),
              ),
            ],
          ),
        ),
        if (Divider) Container(height: 1, color: T.DividerStroke),
      ],
    );
  }
}

/// 共享面板卡片装饰。
BoxDecoration WinUiCardDecoration(BuildContext Context, {double Radius = 10}) {
  final T = FluentTokens.FromContext(Context);
  return BoxDecoration(
    color: T.CardBg,
    borderRadius: BorderRadius.circular(Radius),
    border: Border.all(color: T.CardStroke),
  );
}
