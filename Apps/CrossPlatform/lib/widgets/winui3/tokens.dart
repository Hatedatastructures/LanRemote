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

  /// 浅色主题。
  static const Light = FluentTokens(
    MicaBase: Color(0xFFEDF2FA),
    MicaAlt: Color(0xFFF1F4FA),
    LayerCanvas: Color(0xFFF7F9FC),
    LayerStroke: Color(0xFFE0E5EE),
    CardBg: Color(0xFFFFFFFF),
    CardSecondary: Color(0xFFF6F8FB),
    SubCard: Color(0xFFF1F3F7),
    SubCardHover: Color(0xFFE7EBF2),
    ControlBg: Color(0xFFFFFFFF),
    ControlHover: Color(0xFFF9FAFC),
    ControlPressed: Color(0xFFF2F4F8),
    SubtleHover: Color(0x0B000000),
    SubtlePressed: Color(0x12000000),
    CardStroke: Color(0xFFE1E5ED),
    ControlStroke: Color(0xFFD5DAE3),
    ControlBottomStroke: Color(0xFFB8C0CC),
    DividerStroke: Color(0xFFE5E9F0),
    Ink: Color(0xFF182338),
    InkSecondary: Color(0xFF56657B),
    InkTertiary: Color(0xFF718096),
    Accent: Color(0xFF0067C0),
    AccentHover: Color(0xFF1975C5),
    AccentPressed: Color(0xFF0055A0),
    AccentSubtle: Color(0xFFEBF3FC),
    AccentBorder: Color(0xFF9AC5EB),
    OnAccent: Color(0xFFFFFFFF),
    Success: Color(0xFF087B58),
    SuccessBg: Color(0xFFDFF6DD),
    SuccessStroke: Color(0xFFA7DFA5),
    Warning: Color(0xFF9D5D00),
    WarningBg: Color(0xFFFFF4CE),
    WarningStroke: Color(0xFFE7CE82),
    Danger: Color(0xFFC42B1C),
    DangerBg: Color(0xFFFDE7E9),
    DangerStroke: Color(0xFFF0B4BA),
    ShadowColor: Color(0x00000000),
  );

  /// 深色主题。
  static const Dark = FluentTokens(
    MicaBase: Color(0xFF1C1F26),
    MicaAlt: Color(0xFF171A21),
    LayerCanvas: Color(0xFF22262F),
    LayerStroke: Color(0xFF313744),
    CardBg: Color(0xFF2B303B),
    CardSecondary: Color(0xFF323845),
    SubCard: Color(0xFF343A47),
    SubCardHover: Color(0xFF3D4454),
    ControlBg: Color(0xFF333946),
    ControlHover: Color(0xFF3C4352),
    ControlPressed: Color(0xFF2A2F3A),
    SubtleHover: Color(0x11FFFFFF),
    SubtlePressed: Color(0x0AFFFFFF),
    CardStroke: Color(0xFF3A404F),
    ControlStroke: Color(0xFF454C5C),
    ControlBottomStroke: Color(0xFF535B6E),
    DividerStroke: Color(0xFF343A47),
    Ink: Color(0xFFFFFFFF),
    InkSecondary: Color(0xFFC5CBD6),
    InkTertiary: Color(0xFF8E96A6),
    Accent: Color(0xFF60CDFF),
    AccentHover: Color(0xFF77D5FF),
    AccentPressed: Color(0xFF4CC2F0),
    AccentSubtle: Color(0xFF1E3346),
    AccentBorder: Color(0xFF3A6A91),
    OnAccent: Color(0xFF000000),
    Success: Color(0xFF6CCB5F),
    SuccessBg: Color(0xFF1E3524),
    SuccessStroke: Color(0xFF335C3E),
    Warning: Color(0xFFFCE100),
    WarningBg: Color(0xFF3D3418),
    WarningStroke: Color(0xFF665726),
    Danger: Color(0xFFFF99A4),
    DangerBg: Color(0xFF442726),
    DangerStroke: Color(0xFF733F3E),
    ShadowColor: Color(0x00000000),
  );

  static FluentTokens Of(Brightness Value, {Color? SystemAccent}) {
    final Base = Value == Brightness.dark ? Dark : Light;
    if (SystemAccent == null) return Base;
    final DarkMode = Value == Brightness.dark;
    final Hsl = HSLColor.fromColor(SystemAccent);
    final Adjusted = Hsl.withLightness(
      DarkMode
          ? Hsl.lightness.clamp(0.62, 0.76)
          : Hsl.lightness.clamp(0.36, 0.50),
    ).toColor();
    final OnColor = Adjusted.computeLuminance() > 0.19
        ? const Color(0xFF061325)
        : const Color(0xFFFFFFFF);
    return FluentTokens(
      MicaBase: Base.MicaBase,
      MicaAlt: Base.MicaAlt,
      LayerCanvas: Base.LayerCanvas,
      LayerStroke: Base.LayerStroke,
      CardBg: Base.CardBg,
      CardSecondary: Base.CardSecondary,
      SubCard: Base.SubCard,
      SubCardHover: Base.SubCardHover,
      ControlBg: Base.ControlBg,
      ControlHover: Base.ControlHover,
      ControlPressed: Base.ControlPressed,
      SubtleHover: Base.SubtleHover,
      SubtlePressed: Base.SubtlePressed,
      CardStroke: Base.CardStroke,
      ControlStroke: Base.ControlStroke,
      ControlBottomStroke: Base.ControlBottomStroke,
      DividerStroke: Base.DividerStroke,
      Ink: Base.Ink,
      InkSecondary: Base.InkSecondary,
      InkTertiary: Base.InkTertiary,
      Accent: Adjusted,
      AccentHover: Adjusted.withValues(alpha: 0.90),
      AccentPressed: Adjusted.withValues(alpha: 0.80),
      AccentSubtle: Adjusted.withValues(alpha: DarkMode ? 0.18 : 0.10),
      AccentBorder: Adjusted.withValues(alpha: DarkMode ? 0.36 : 0.24),
      OnAccent: OnColor,
      Success: Base.Success,
      SuccessBg: Base.SuccessBg,
      SuccessStroke: Base.SuccessStroke,
      Warning: Base.Warning,
      WarningBg: Base.WarningBg,
      WarningStroke: Base.WarningStroke,
      Danger: Base.Danger,
      DangerBg: Base.DangerBg,
      DangerStroke: Base.DangerStroke,
      ShadowColor: Base.ShadowColor,
    );
  }

  static FluentTokens FromContext(BuildContext Context) {
    final Scope = Context.dependOnInheritedWidgetOfExactType<FluentTokensScope>();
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
  const Tabular = [FontFeature.tabularFigures()];

  return fluent.FluentThemeData(
    brightness: BrightnessValue,
    accentColor: Accent,
    micaBackgroundColor: TransparentBackdrop ? Colors.transparent : T.MicaBase,
    scaffoldBackgroundColor:
        TransparentBackdrop ? Colors.transparent : T.MicaBase,
    cardColor: T.CardBg,
    fontFamily: 'Microsoft YaHei UI',
    fasterAnimationDuration: const Duration(milliseconds: 83),
    fastAnimationDuration: const Duration(milliseconds: 140),
    mediumAnimationDuration: const Duration(milliseconds: 187),
    slowAnimationDuration: const Duration(milliseconds: 250),
    visualDensity: VisualDensity.standard,
    typography: fluent.Typography.raw(
      caption: TextStyle(
        fontSize: 12,
        height: 1.35,
        fontWeight: FontWeight.w400,
        color: T.InkSecondary,
        fontFeatures: Tabular,
      ),
      body: TextStyle(
        fontSize: 14,
        height: 1.4,
        fontWeight: FontWeight.w400,
        color: T.Ink,
        fontFeatures: Tabular,
      ),
      bodyStrong: TextStyle(
        fontSize: 14,
        height: 1.4,
        fontWeight: FontWeight.w700,
        color: T.Ink,
        fontFeatures: Tabular,
      ),
      bodyLarge: TextStyle(
        fontSize: 16,
        height: 1.4,
        fontWeight: FontWeight.w400,
        color: T.Ink,
        fontFeatures: Tabular,
      ),
      subtitle: TextStyle(
        fontSize: 18,
        height: 1.35,
        fontWeight: FontWeight.w700,
        color: T.Ink,
        fontFeatures: Tabular,
      ),
      title: TextStyle(
        fontSize: 22,
        height: 1.28,
        fontWeight: FontWeight.w700,
        color: T.Ink,
        fontFeatures: Tabular,
      ),
      titleLarge: TextStyle(
        fontSize: 28,
        height: 1.22,
        fontWeight: FontWeight.w700,
        color: T.Ink,
        fontFeatures: Tabular,
      ),
      display: TextStyle(
        fontSize: 36,
        height: 1.18,
        fontWeight: FontWeight.w700,
        color: T.Ink,
        fontFeatures: Tabular,
      ),
    ),
  );
}
