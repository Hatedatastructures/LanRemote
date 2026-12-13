import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import 'coloros_icons.dart';
import 'coloros_motion.dart';
import 'device_identity.dart';

export 'coloros_motion.dart';

/// 移动端全局外观模式真源（支持「跟随系统 / 浅色 / 深色」实时切换与持久化）。
final ValueNotifier<ThemeMode> MobileThemeMode = ValueNotifier<ThemeMode>(
  ThemeMode.system,
);

Future<void> LoadMobileThemeMode() async {
  try {
    final Stored = await MobileStore().Read('appearance');
    MobileThemeMode.value = switch (Stored) {
      'light' => ThemeMode.light,
      'dark' => ThemeMode.dark,
      _ => ThemeMode.system,
    };
  } catch (_) {}
}

Future<void> SetMobileThemeMode(ThemeMode Mode) async {
  MobileThemeMode.value = Mode;
  final Name = switch (Mode) {
    ThemeMode.light => 'light',
    ThemeMode.dark => 'dark',
    ThemeMode.system => 'system',
  };
  try {
    await MobileStore().Write('appearance', Name);
  } catch (_) {}
}

/// 网易 UU远程 移动端双色语义色阶（浅色冰白蓝白 + 深色深空蓝黑，极简高对比）。
abstract final class ColorOsPalette {
  static Color Accent(bool Dark) => Dark ? const Color(0xFF2B7FFF) : const Color(0xFF1677FF);
  static Color AccentMint(bool Dark) => Dark ? const Color(0xFF22C55E) : const Color(0xFF16A34A);
  static Color AccentViolet(bool Dark) => Dark ? const Color(0xFF8A96AC) : const Color(0xFF64728A);
  static Color AccentAmber(bool Dark) => Dark ? const Color(0xFF8A96AC) : const Color(0xFF64728A);
  static Color AccentRed(bool Dark) => Dark ? const Color(0xFFF43F5E) : const Color(0xFFE11D48);
  static Color AccentGray(bool Dark) => Dark ? const Color(0xFF8A96AC) : const Color(0xFF64728A);

  static Color Canvas(bool Dark) => Dark ? const Color(0xFF10141D) : const Color(0xFFF3F6FA);
  static Color Surface(bool Dark) => Dark ? const Color(0xFF1A2130) : const Color(0xFFFFFFFF);
  static Color SurfaceSubtle(bool Dark) =>
      Dark ? const Color(0xFF232C3E) : const Color(0xFFEEF2F6);
  static Color Hairline(bool Dark) =>
      Dark ? const Color(0xFF283244) : const Color(0xFFE5EAF2);

  static Color Ink(bool Dark) => Dark ? const Color(0xFFF0F4FA) : const Color(0xFF141B29);
  static Color Muted(bool Dark) => Dark ? const Color(0xFF8A96AC) : const Color(0xFF667085);
}

/// 专用于移动端（Android / iOS）的 OPPO ColorOS 17 扁平高可读 ThemeData。
ThemeData BuildColorOsTheme(Brightness BrightnessValue) {
  final Dark = BrightnessValue == Brightness.dark;
  final Accent = ColorOsPalette.Accent(Dark);
  final Canvas = ColorOsPalette.Canvas(Dark);
  final CardColor = ColorOsPalette.Surface(Dark);
  final Subtle = ColorOsPalette.SurfaceSubtle(Dark);
  final Ink = ColorOsPalette.Ink(Dark);
  final Muted = ColorOsPalette.Muted(Dark);
  final Hairline = ColorOsPalette.Hairline(Dark);

  final Scheme = ColorScheme.fromSeed(
    seedColor: Accent,
    brightness: BrightnessValue,
  ).copyWith(
    primary: Accent,
    onPrimary: Colors.white,
    primaryContainer: Dark ? const Color(0xFF2C2C2E) : const Color(0xFFEFEFF4),
    onPrimaryContainer: Accent,
    secondary: ColorOsPalette.AccentMint(Dark),
    secondaryContainer: Subtle,
    onSecondaryContainer: Accent,
    surface: Canvas,
    onSurface: Ink,
    onSurfaceVariant: Muted,
    outlineVariant: Hairline,
    outline: Dark ? const Color(0xFF3A3A3C) : const Color(0xFFD1D1D6),
    surfaceTint: Colors.transparent,
    surfaceContainerLowest: CardColor,
    surfaceContainerLow: Canvas,
    surfaceContainer: CardColor,
    surfaceContainerHigh: Subtle,
    surfaceContainerHighest: Dark ? const Color(0xFF3A3A3C) : const Color(0xFFE5E5EA),
  );

  final PillShape = RoundedRectangleBorder(borderRadius: BorderRadius.circular(999));
  final FieldBorder = OutlineInputBorder(
    borderRadius: BorderRadius.circular(14),
    borderSide: BorderSide.none,
  );

  return ThemeData(
    useMaterial3: true,
    colorScheme: Scheme,
    scaffoldBackgroundColor: Canvas,
    dividerColor: Hairline,
    fontFamilyFallback: const ['OPPO Sans', 'PingFang SC', 'Noto Sans CJK SC', 'sans-serif'],
    appBarTheme: AppBarTheme(
      backgroundColor: Colors.transparent,
      surfaceTintColor: Colors.transparent,
      elevation: 0,
      scrolledUnderElevation: 0,
      foregroundColor: Ink,
      titleTextStyle: TextStyle(
        color: Ink,
        fontSize: 19,
        fontWeight: FontWeight.w700,
        letterSpacing: -0.2,
      ),
    ),
    textTheme: TextTheme(
      headlineSmall: TextStyle(
        color: Ink,
        fontSize: 26,
        fontWeight: FontWeight.w700,
        letterSpacing: -0.4,
        height: 1.2,
        fontFeatures: const [FontFeature.tabularFigures()],
      ),
      titleLarge: TextStyle(
        color: Ink,
        fontSize: 18,
        fontWeight: FontWeight.w700,
        letterSpacing: -0.2,
        fontFeatures: const [FontFeature.tabularFigures()],
      ),
      titleMedium: TextStyle(
        color: Ink,
        fontSize: 15,
        fontWeight: FontWeight.w600,
        height: 1.35,
        fontFeatures: const [FontFeature.tabularFigures()],
      ),
      titleSmall: TextStyle(
        color: Muted,
        fontSize: 12.5,
        fontWeight: FontWeight.w600,
        letterSpacing: 0.2,
        fontFeatures: const [FontFeature.tabularFigures()],
      ),
      bodyLarge: TextStyle(
        color: Ink,
        fontSize: 15,
        height: 1.45,
        fontFeatures: const [FontFeature.tabularFigures()],
      ),
      bodyMedium: TextStyle(
        color: Ink,
        fontSize: 14,
        height: 1.42,
        fontFeatures: const [FontFeature.tabularFigures()],
      ),
      bodySmall: TextStyle(
        color: Muted,
        fontSize: 12.5,
        height: 1.4,
        fontFeatures: const [FontFeature.tabularFigures()],
      ),
    ),
    iconButtonTheme: IconButtonThemeData(
      style: IconButton.styleFrom(
        minimumSize: const Size(44, 44),
      ),
    ),
    cardTheme: CardThemeData(
      color: CardColor,
      surfaceTintColor: Colors.transparent,
      elevation: 0,
      margin: const EdgeInsets.only(bottom: 12),
      shape: RoundedRectangleBorder(
        borderRadius: BorderRadius.circular(14),
        side: BorderSide(color: Hairline, width: 0.6),
      ),
    ),
    inputDecorationTheme: InputDecorationTheme(
      filled: true,
      fillColor: Subtle,
      isDense: true,
      contentPadding: const EdgeInsets.symmetric(horizontal: 14, vertical: 12),
      border: FieldBorder,
      enabledBorder: FieldBorder,
      focusedBorder: OutlineInputBorder(
        borderRadius: BorderRadius.circular(14),
        borderSide: BorderSide(color: Accent, width: 1.4),
      ),
    ),
    filledButtonTheme: FilledButtonThemeData(
      style: FilledButton.styleFrom(
        elevation: 0,
        minimumSize: const Size(56, 44),
        padding: const EdgeInsets.symmetric(horizontal: 18, vertical: 10),
        shape: RoundedRectangleBorder(borderRadius: BorderRadius.circular(10)),
        textStyle: const TextStyle(fontSize: 14, fontWeight: FontWeight.w600),
      ),
    ),
    outlinedButtonTheme: OutlinedButtonThemeData(
      style: OutlinedButton.styleFrom(
        elevation: 0,
        minimumSize: const Size(52, 44),
        padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 10),
        side: BorderSide(color: Hairline, width: 0.75),
        backgroundColor: CardColor,
        foregroundColor: Ink,
        shape: RoundedRectangleBorder(borderRadius: BorderRadius.circular(10)),
        textStyle: const TextStyle(fontSize: 13.5, fontWeight: FontWeight.w600),
      ),
    ),
    textButtonTheme: TextButtonThemeData(
      style: TextButton.styleFrom(
        shape: PillShape,
        textStyle: const TextStyle(fontSize: 13.5, fontWeight: FontWeight.w600),
      ),
    ),
    dialogTheme: DialogThemeData(
      backgroundColor: CardColor,
      surfaceTintColor: Colors.transparent,
      shape: RoundedRectangleBorder(borderRadius: BorderRadius.circular(24)),
    ),
    bottomSheetTheme: BottomSheetThemeData(
      backgroundColor: CardColor,
      surfaceTintColor: Colors.transparent,
      shape: const RoundedRectangleBorder(
        borderRadius: BorderRadius.vertical(top: Radius.circular(26)),
      ),
    ),
    chipTheme: ChipThemeData(
      shape: PillShape,
      side: BorderSide.none,
      backgroundColor: CardColor,
      selectedColor: Scheme.primaryContainer,
      labelStyle: TextStyle(fontSize: 13, fontWeight: FontWeight.w600, color: Ink),
    ),
  );
}

/// ColorOS 17 极光漫射环境光底层画布：
/// 浅色呈现柔和天光冰蓝 + 淡紫云雾层次，深色呈现深邃蓝黑柔光，让毛玻璃卡片与悬浮底栏透出高级通透感。
class ColorOsBackdrop extends StatelessWidget {
  const ColorOsBackdrop({super.key, required this.Child});
  final Widget Child;

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Overlay = SystemUiOverlayStyle(
      statusBarColor: Colors.transparent,
      statusBarIconBrightness: Dark ? Brightness.light : Brightness.dark,
      statusBarBrightness: Dark ? Brightness.dark : Brightness.light,
      systemNavigationBarColor: Colors.transparent,
      systemNavigationBarDividerColor: Colors.transparent,
      systemNavigationBarIconBrightness:
          Dark ? Brightness.light : Brightness.dark,
      systemNavigationBarContrastEnforced: false,
      systemStatusBarContrastEnforced: false,
    );
    return AnnotatedRegion<SystemUiOverlayStyle>(
      value: Overlay,
      child: Stack(
        fit: StackFit.expand,
        children: [
          DecoratedBox(
            decoration: BoxDecoration(
              gradient: LinearGradient(
                begin: Alignment.topCenter,
                end: Alignment.bottomCenter,
                stops: const [0.0, 0.42, 1.0],
                colors: Dark
                    ? const [
                        Color(0xFF12192B),
                        Color(0xFF0E131F),
                        Color(0xFF0B0F18),
                      ]
                    : const [
                        Color(0xFFE9F1FC),
                        Color(0xFFF2F5FB),
                        Color(0xFFF6F7FB),
                      ],
              ),
            ),
          ),
          // 左上天光柔和光晕
          IgnorePointer(
            child: DecoratedBox(
              decoration: BoxDecoration(
                gradient: RadialGradient(
                  center: const Alignment(-0.75, -0.88),
                  radius: 0.95,
                  colors: Dark
                      ? [
                          const Color(0xFF1D4ED8).withValues(alpha: 0.22),
                          Colors.transparent,
                        ]
                      : [
                          const Color(0xFF93C5FD).withValues(alpha: 0.30),
                          Colors.transparent,
                        ],
                ),
              ),
            ),
          ),
          // 右上淡雾柔光层次
          IgnorePointer(
            child: DecoratedBox(
              decoration: BoxDecoration(
                gradient: RadialGradient(
                  center: const Alignment(0.85, -0.65),
                  radius: 0.85,
                  colors: Dark
                      ? [
                          const Color(0xFF0EA5E9).withValues(alpha: 0.12),
                          Colors.transparent,
                        ]
                      : [
                          const Color(0xFFC4B5FD).withValues(alpha: 0.16),
                          Colors.transparent,
                        ],
                ),
              ),
            ),
          ),
          Child,
        ],
      ),
    );
  }
}

/// ColorOS 17 实底纯白圆角卡片（带真实弹簧按压反馈，无冗余灰投影）。
class LuminousGlassCard extends StatelessWidget {
  const LuminousGlassCard({
    super.key,
    required this.Child,
    this.Padding = const EdgeInsets.all(16),
    this.Margin = const EdgeInsets.only(bottom: 12),
    this.OnTap,
    this.HeroGradient = false,
    this.Radius = 20,
  });

  final Widget Child;
  final EdgeInsetsGeometry Padding;
  final EdgeInsetsGeometry Margin;
  final VoidCallback? OnTap;
  final bool HeroGradient;
  final double Radius;

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final CardRadius = Radius;
    final RadiusObj = BorderRadius.circular(CardRadius);
    final Content = Container(
      margin: Margin,
      decoration: BoxDecoration(
        borderRadius: RadiusObj,
        boxShadow: [
          BoxShadow(
            color: Colors.black.withValues(alpha: Dark ? 0.22 : 0.042),
            blurRadius: 18,
            spreadRadius: -3,
            offset: const Offset(0, 6),
          ),
        ],
      ),
      child: ClipRRect(
        borderRadius: RadiusObj,
        clipBehavior: Clip.antiAlias,
        child: DecoratedBox(
          position: DecorationPosition.foreground,
          decoration: BoxDecoration(
            borderRadius: RadiusObj,
            border: Border.all(
              color: HeroGradient
                  ? Colors.white.withValues(alpha: 0.12)
                  : (Dark
                      ? Colors.white.withValues(alpha: 0.06)
                      : Colors.black.withValues(alpha: 0.04)),
              width: 0.65,
            ),
          ),
          child: Material(
            color: HeroGradient
                ? (Dark ? const Color(0xFF1F2937) : const Color(0xFF1F2328))
                : ColorOsPalette.Surface(Dark),
            child: Container(padding: Padding, child: Child),
          ),
        ),
      ),
    );
    if (OnTap == null) return Content;
    return SpringPressable(
      OnTap: OnTap,
      BorderRadiusValue: CardRadius,
      Child: Content,
    );
  }
}

/// ColorOS 17 大标题编辑感顶栏（严格 16px 网格对齐）。
class ColorOsHeader extends StatelessWidget {
  const ColorOsHeader({
    super.key,
    required this.Title,
    this.Subtitle,
    this.Actions = const [],
  });

  final String Title;
  final String? Subtitle;
  final List<Widget> Actions;

  @override
  Widget build(BuildContext Context) {
    final ThemeValue = Theme.of(Context);
    return Padding(
      padding: const EdgeInsets.fromLTRB(18, 12, 16, 10),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.center,
        children: [
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(Title, style: ThemeValue.textTheme.headlineSmall, maxLines: 1),
                if (Subtitle != null && Subtitle!.isNotEmpty) ...[
                  const SizedBox(height: 3),
                  Text(
                    Subtitle!,
                    style: ThemeValue.textTheme.bodySmall,
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                  ),
                ],
              ],
            ),
          ),
          for (final Action in Actions) ...[
            const SizedBox(width: 8),
            Action,
          ],
        ],
      ),
    );
  }
}

/// 扁平圆形图标按钮（真实弹簧按压 + 自绘矢量图标）。
class GlassCircleAction extends StatelessWidget {
  const GlassCircleAction({
    super.key,
    required this.Glyph,
    required this.TooltipText,
    required this.OnPressed,
  });

  final ColorOsGlyph Glyph;
  final String TooltipText;
  final VoidCallback? OnPressed;

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final IconColor = OnPressed == null
        ? ColorOsPalette.Muted(Dark).withValues(alpha: 0.4)
        : ColorOsPalette.Ink(Dark);
    return Tooltip(
      message: TooltipText,
      child: SpringPressable(
        OnTap: OnPressed,
        PressedScale: 0.88,
        BorderRadiusValue: 99,
        Child: Container(
          width: 44,
          height: 44,
          decoration: BoxDecoration(
            color: ColorOsPalette.Surface(Dark),
            shape: BoxShape.circle,
            border: Border.all(color: ColorOsPalette.Hairline(Dark), width: 0.6),
          ),
          child: Center(
            child: ColorOsIcon(Glyph, ColorValue: IconColor, Size: 19),
          ),
        ),
      ),
    );
  }
}

/// iOS 风格克制图标容器：
/// - `Solid == false`（内容页默认）：纯净中性灰圆底/圆角底 + 单色矢量图标（彻底告别廉价马卡龙淡彩框）。
/// - `Solid == true`（系统设置页）：经典 iOS Settings 实心纯色小圆角方砖 + 纯白矢量图标。
class LuminousIconBadge extends StatelessWidget {
  const LuminousIconBadge({
    super.key,
    required this.Glyph,
    required this.Tone,
    this.Size = 40,
    this.Solid = false,
    this.Circle = false,
  });

  final ColorOsGlyph Glyph;
  final Color Tone;
  final double Size;
  final bool Solid;
  final bool Circle;

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    // 极简克制单色容器：无论内容页还是设置页均使用中性微描边底 + 克制主字色/语意色图标，彻底告别彩虹块。
    final bool IsSemanticHighlight =
        Tone == ColorOsPalette.Accent(Dark) || Tone == ColorOsPalette.AccentRed(Dark);
    final Color IconInk = IsSemanticHighlight ? Tone : ColorOsPalette.Ink(Dark);
    return Container(
      width: Size,
      height: Size,
      decoration: BoxDecoration(
        borderRadius: BorderRadius.circular(Circle ? Size : Size * 0.28),
        color: ColorOsPalette.SurfaceSubtle(Dark),
        border: Border.all(color: ColorOsPalette.Hairline(Dark), width: 0.5),
      ),
      child: Center(
        child: ColorOsIcon(Glyph, ColorValue: IconInk, Size: Size * 0.54),
      ),
    );
  }
}

/// 工作台 2×2 扁平能力卡片（充裕留白、横向布局、绝不折断标题）。
class WorkbenchGridCard extends StatelessWidget {
  const WorkbenchGridCard({
    super.key,
    required this.Title,
    required this.Subtitle,
    required this.Glyph,
    required this.Tone,
    required this.OnTap,
  });

  final String Title;
  final String Subtitle;
  final ColorOsGlyph Glyph;
  final Color Tone;
  final VoidCallback? OnTap;

  @override
  Widget build(BuildContext Context) {
    final ThemeValue = Theme.of(Context);
    return LuminousGlassCard(
      Margin: EdgeInsets.zero,
      Padding: const EdgeInsets.all(15),
      OnTap: OnTap,
      Child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          LuminousIconBadge(Glyph: Glyph, Tone: Tone, Size: 38),
          const SizedBox(height: 12),
          Text(Title, maxLines: 1, overflow: TextOverflow.ellipsis, style: ThemeValue.textTheme.titleMedium),
          const SizedBox(height: 3),
          Text(Subtitle, maxLines: 1, overflow: TextOverflow.ellipsis, style: ThemeValue.textTheme.bodySmall),
        ],
      ),
    );
  }
}

/// 统一分组标题。
class ColorOsSectionTitle extends StatelessWidget {
  const ColorOsSectionTitle(this.Title, {super.key, this.Trailing});

  final String Title;
  final Widget? Trailing;

  @override
  Widget build(BuildContext Context) => Padding(
    padding: const EdgeInsets.fromLTRB(6, 8, 4, 8),
    child: Row(
      children: [
        Expanded(
          child: Text(Title, style: Theme.of(Context).textTheme.titleSmall),
        ),
        if (Trailing != null) Trailing!,
      ],
    ),
  );
}

/// 统一规范设置行（绝不让右侧按钮挤压标题导致中文单字换行）。
class ColorOsSettingRow extends StatelessWidget {
  const ColorOsSettingRow({
    super.key,
    required this.Glyph,
    required this.Tone,
    required this.Title,
    this.Subtitle,
    this.Trailing,
    this.OnTap,
  });

  final ColorOsGlyph Glyph;
  final Color Tone;
  final String Title;
  final String? Subtitle;
  final Widget? Trailing;
  final VoidCallback? OnTap;

  @override
  Widget build(BuildContext Context) {
    final ThemeValue = Theme.of(Context);
    final Dark = ThemeValue.brightness == Brightness.dark;
    final RowBody = Padding(
      padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 12),
      child: Row(
        children: [
          LuminousIconBadge(Glyph: Glyph, Tone: Tone, Size: 32, Solid: true),
          const SizedBox(width: 12),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  Title,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: ThemeValue.textTheme.titleMedium?.copyWith(fontSize: 15),
                ),
                if (Subtitle != null && Subtitle!.isNotEmpty) ...[
                  const SizedBox(height: 2),
                  Text(
                    Subtitle!,
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: ThemeValue.textTheme.bodySmall,
                  ),
                ],
              ],
            ),
          ),
          const SizedBox(width: 10),
          Trailing ?? ColorOsIcon(ColorOsGlyph.ChevronRight, ColorValue: ColorOsPalette.Muted(Dark), Size: 18),
        ],
      ),
    );
    if (OnTap == null) return RowBody;
    return Material(
      color: Colors.transparent,
      child: InkWell(onTap: OnTap, child: RowBody),
    );
  }
}

/// 局域网自动发现波纹雷达图标。
class AnimatedRadarBadge extends StatefulWidget {
  const AnimatedRadarBadge({super.key, required this.Scanning, required this.Tone});

  final bool Scanning;
  final Color Tone;

  @override
  State<AnimatedRadarBadge> createState() => _AnimatedRadarBadgeState();
}

class _AnimatedRadarBadgeState extends State<AnimatedRadarBadge>
    with SingleTickerProviderStateMixin {
  late final AnimationController _Pulse = AnimationController(
    vsync: this,
    duration: const Duration(milliseconds: 1400),
  );

  @override
  void initState() {
    super.initState();
    if (widget.Scanning) _Pulse.repeat();
  }

  @override
  void didUpdateWidget(AnimatedRadarBadge Old) {
    super.didUpdateWidget(Old);
    if (widget.Scanning && !_Pulse.isAnimating) {
      _Pulse.repeat();
    } else if (!widget.Scanning && _Pulse.isAnimating) {
      _Pulse.stop();
      _Pulse.reset();
    }
  }

  @override
  void dispose() {
    _Pulse.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) => SizedBox(
    width: 42,
    height: 42,
    child: Stack(
      alignment: Alignment.center,
      children: [
        if (widget.Scanning)
          AnimatedBuilder(
            animation: _Pulse,
            builder: (_, __) {
              final T = _Pulse.value;
              return Container(
                width: 24 + (18 * T),
                height: 24 + (18 * T),
                decoration: BoxDecoration(
                  shape: BoxShape.circle,
                  border: Border.all(
                    color: widget.Tone.withValues(alpha: (1 - T) * 0.65),
                    width: 2,
                  ),
                ),
              );
            },
          ),
        LuminousIconBadge(Glyph: ColorOsGlyph.Radar, Tone: widget.Tone, Size: 38, Circle: true),
      ],
    ),
  );
}

/// 状态光点扁平胶囊徽章。
class ColorOsStatusPill extends StatelessWidget {
  const ColorOsStatusPill({
    super.key,
    required this.Label,
    required this.Tone,
    this.Glowing = false,
  });

  final String Label;
  final Color Tone;
  final bool Glowing;

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 9, vertical: 3.5),
      decoration: BoxDecoration(
        color: Tone.withValues(alpha: Dark ? 0.22 : 0.11),
        borderRadius: BorderRadius.circular(999),
      ),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          Container(
            width: 6,
            height: 6,
            decoration: BoxDecoration(color: Tone, shape: BoxShape.circle),
          ),
          const SizedBox(width: 5),
          Text(
            Label,
            style: TextStyle(fontSize: 11.5, fontWeight: FontWeight.w600, color: Tone),
          ),
        ],
      ),
    );
  }
}
