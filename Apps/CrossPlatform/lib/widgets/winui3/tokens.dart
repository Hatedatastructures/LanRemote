import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:material_ui/material_ui.dart';

/// Windows 工作区共享的主题色。
class FluentTokens {
  const FluentTokens({
    required this.MicaBase,
    required this.MicaAlt,
    required this.LayerCanvas,
    required this.LayerStroke,
    required this.CardBg,
    required this.CardSecondary,
    required this.SubCard,
    required this.SubCardHover,
    required this.ControlBg,
    required this.ControlHover,
    required this.ControlPressed,
    required this.SubtleHover,
    required this.SubtlePressed,
    required this.CardStroke,
    required this.ControlStroke,
    required this.ControlBottomStroke,
    required this.DividerStroke,
    required this.Ink,
    required this.InkSecondary,
    required this.InkTertiary,
    required this.Accent,
    required this.AccentHover,
    required this.AccentPressed,
    required this.AccentSubtle,
    required this.AccentBorder,
    required this.OnAccent,
    required this.Success,
    required this.SuccessBg,
    required this.SuccessStroke,
    required this.Warning,
    required this.WarningBg,
    required this.WarningStroke,
    required this.Danger,
    required this.DangerBg,
    required this.DangerStroke,
    required this.ShadowColor,
  });

  const FluentTokens._(
    bool Night, {
    required this.Accent,
    required this.AccentHover,
    required this.AccentPressed,
    required this.AccentSubtle,
    required this.AccentBorder,
    required this.OnAccent,
  }) : MicaBase = Night ? const Color(0xFF1C1F26) : const Color(0xFFEDF2FA),
       MicaAlt = Night ? const Color(0xFF171A21) : const Color(0xFFF1F4FA),
       LayerCanvas = Night ? const Color(0xFF22262F) : const Color(0xFFF7F9FC),
       LayerStroke = Night ? const Color(0xFF313744) : const Color(0xFFE0E5EE),
       CardBg = Night ? const Color(0xFF2B303B) : const Color(0xFFFFFFFF),
       CardSecondary = Night
           ? const Color(0xFF323845)
           : const Color(0xFFF6F8FB),
       SubCard = Night ? const Color(0xFF343A47) : const Color(0xFFF1F3F7),
       SubCardHover = Night ? const Color(0xFF3D4454) : const Color(0xFFE7EBF2),
       ControlBg = Night ? const Color(0xFF333946) : const Color(0xFFFFFFFF),
       ControlHover = Night ? const Color(0xFF3C4352) : const Color(0xFFF9FAFC),
       ControlPressed = Night
           ? const Color(0xFF2A2F3A)
           : const Color(0xFFF2F4F8),
       SubtleHover = Night ? const Color(0x11FFFFFF) : const Color(0x0B000000),
       SubtlePressed = Night
           ? const Color(0x0AFFFFFF)
           : const Color(0x12000000),
       CardStroke = Night ? const Color(0xFF3A404F) : const Color(0xFFE1E5ED),
       ControlStroke = Night
           ? const Color(0xFF454C5C)
           : const Color(0xFFD5DAE3),
       ControlBottomStroke = Night
           ? const Color(0xFF535B6E)
           : const Color(0xFFB8C0CC),
       DividerStroke = Night
           ? const Color(0xFF343A47)
           : const Color(0xFFE5E9F0),
       Ink = Night ? const Color(0xFFFFFFFF) : const Color(0xFF182338),
       InkSecondary = Night ? const Color(0xFFC5CBD6) : const Color(0xFF56657B),
       InkTertiary = Night ? const Color(0xFF8E96A6) : const Color(0xFF718096),
       Success = Night ? const Color(0xFF6CCB5F) : const Color(0xFF087B58),
       SuccessBg = Night ? const Color(0xFF1E3524) : const Color(0xFFDFF6DD),
       SuccessStroke = Night
           ? const Color(0xFF335C3E)
           : const Color(0xFFA7DFA5),
       Warning = Night ? const Color(0xFFFCE100) : const Color(0xFF9D5D00),
       WarningBg = Night ? const Color(0xFF3D3418) : const Color(0xFFFFF4CE),
       WarningStroke = Night
           ? const Color(0xFF665726)
           : const Color(0xFFE7CE82),
       Danger = Night ? const Color(0xFFFF99A4) : const Color(0xFFC42B1C),
       DangerBg = Night ? const Color(0xFF442726) : const Color(0xFFFDE7E9),
       DangerStroke = Night ? const Color(0xFF733F3E) : const Color(0xFFF0B4BA),
       ShadowColor = const Color(0x00000000);

  final Color MicaBase;
  final Color MicaAlt;
  final Color LayerCanvas;
  final Color LayerStroke;
  final Color CardBg;
  final Color CardSecondary;
  final Color SubCard;
  final Color SubCardHover;
  final Color ControlBg;
  final Color ControlHover;
  final Color ControlPressed;
  final Color SubtleHover;
  final Color SubtlePressed;
  final Color CardStroke;
  final Color ControlStroke;
  final Color ControlBottomStroke;
  final Color DividerStroke;
  final Color Ink;
  final Color InkSecondary;
  final Color InkTertiary;
  final Color Accent;
  final Color AccentHover;
  final Color AccentPressed;
  final Color AccentSubtle;
  final Color AccentBorder;
  final Color OnAccent;
  final Color Success;
  final Color SuccessBg;
  final Color SuccessStroke;
  final Color Warning;
  final Color WarningBg;
  final Color WarningStroke;
  final Color Danger;
  final Color DangerBg;
  final Color DangerStroke;
  final Color ShadowColor;

  static const Light = FluentTokens._(
    false,
    Accent: Color(0xFF0067C0),
    AccentHover: Color(0xFF1975C5),
    AccentPressed: Color(0xFF0055A0),
    AccentSubtle: Color(0xFFEBF3FC),
    AccentBorder: Color(0xFF9AC5EB),
    OnAccent: Color(0xFFFFFFFF),
  );

  static const Dark = FluentTokens._(
    true,
    Accent: Color(0xFF60CDFF),
    AccentHover: Color(0xFF77D5FF),
    AccentPressed: Color(0xFF4CC2F0),
    AccentSubtle: Color(0xFF1E3346),
    AccentBorder: Color(0xFF3A6A91),
    OnAccent: Color(0xFF000000),
  );

  // 两种亮度各保留最近一次系统强调色，主题与弹窗复用同一份不可变颜色。
  static (Color, FluentTokens)? _LightAccent;
  static (Color, FluentTokens)? _DarkAccent;

  static FluentTokens Of(Brightness Value, {Color? SystemAccent}) {
    final DarkMode = Value == Brightness.dark;
    if (SystemAccent == null) return DarkMode ? Dark : Light;
    final Cached = DarkMode ? _DarkAccent : _LightAccent;
    if (Cached != null && Cached.$1 == SystemAccent) return Cached.$2;
    final Hsl = HSLColor.fromColor(SystemAccent);
    final Adjusted = Hsl.withLightness(
      DarkMode
          ? Hsl.lightness.clamp(0.62, 0.76)
          : Hsl.lightness.clamp(0.36, 0.50),
    ).toColor();
    final OnColor = Adjusted.computeLuminance() > 0.19
        ? const Color(0xFF061325)
        : const Color(0xFFFFFFFF);
    final Tokens = FluentTokens._(
      DarkMode,
      Accent: Adjusted,
      AccentHover: Adjusted.withValues(alpha: 0.90),
      AccentPressed: Adjusted.withValues(alpha: 0.80),
      AccentSubtle: Adjusted.withValues(alpha: DarkMode ? 0.18 : 0.10),
      AccentBorder: Adjusted.withValues(alpha: DarkMode ? 0.36 : 0.24),
      OnAccent: OnColor,
    );
    if (DarkMode) {
      _DarkAccent = (SystemAccent, Tokens);
    } else {
      _LightAccent = (SystemAccent, Tokens);
    }
    return Tokens;
  }

  static FluentTokens FromContext(BuildContext Context) {
    final Scope =
        Context.dependOnInheritedWidgetOfExactType<FluentTokensScope>();
    if (Scope != null) return Scope.Tokens;
    final ThemeData = Theme.of(Context);
    final BrightnessValue = ThemeData.brightness;
    final Primary = ThemeData.colorScheme.primary;
    final DefaultAccent = BrightnessValue == Brightness.dark
        ? Dark.Accent
        : Light.Accent;
    return Of(
      BrightnessValue,
      SystemAccent: Primary == DefaultAccent ? null : Primary,
    );
  }
}

/// 顶层缓存并向整棵 Windows 树 O(1) 透传 FluentTokens，消除每帧数十次 HSL/luminance 重复计算与分配。
class FluentTokensScope extends InheritedWidget {
  const FluentTokensScope({
    super.key,
    required this.Tokens,
    required this.TransparentBackdrop,
    required super.child,
  });

  final FluentTokens Tokens;
  final bool TransparentBackdrop;

  @override
  bool updateShouldNotify(FluentTokensScope Old) =>
      Old.Tokens != Tokens || Old.TransparentBackdrop != TransparentBackdrop;
}

/// Windows 11 系统「个性化 → 颜色 → 透明效果」状态真源（开启时透出真实 DWM Mica，关闭时自动退回纯实底）。
final ValueNotifier<bool> WinUiSystemTransparency = ValueNotifier<bool>(false);

/// 构造 Windows 11 WinUI 3 FluentTheme。
fluent.FluentThemeData BuildFluentTheme(
  Brightness BrightnessValue, {
  Color? SystemAccent,
  bool TransparentBackdrop = false,
}) {
  final T = FluentTokens.Of(BrightnessValue, SystemAccent: SystemAccent);
  final Accent = T.Accent.toAccentColor();
  TextStyle Style(double Size, double Height, FontWeight Weight, Color Ink) =>
      TextStyle(
        fontSize: Size,
        height: Height,
        fontWeight: Weight,
        color: Ink,
        fontFeatures: const [FontFeature.tabularFigures()],
      );

  return fluent.FluentThemeData(
    brightness: BrightnessValue,
    accentColor: Accent,
    micaBackgroundColor: TransparentBackdrop ? Colors.transparent : T.MicaBase,
    scaffoldBackgroundColor: TransparentBackdrop
        ? Colors.transparent
        : T.MicaBase,
    cardColor: T.CardBg,
    fontFamily: 'Microsoft YaHei UI',
    fasterAnimationDuration: const Duration(milliseconds: 83),
    fastAnimationDuration: const Duration(milliseconds: 140),
    mediumAnimationDuration: const Duration(milliseconds: 187),
    slowAnimationDuration: const Duration(milliseconds: 250),
    visualDensity: VisualDensity.standard,
    typography: fluent.Typography.raw(
      caption: Style(12, 1.35, FontWeight.w400, T.InkSecondary),
      body: Style(14, 1.4, FontWeight.w400, T.Ink),
      bodyStrong: Style(14, 1.4, FontWeight.w700, T.Ink),
      bodyLarge: Style(16, 1.4, FontWeight.w400, T.Ink),
      subtitle: Style(18, 1.35, FontWeight.w700, T.Ink),
      title: Style(22, 1.28, FontWeight.w700, T.Ink),
      titleLarge: Style(28, 1.22, FontWeight.w700, T.Ink),
      display: Style(36, 1.18, FontWeight.w700, T.Ink),
    ),
  );
}
