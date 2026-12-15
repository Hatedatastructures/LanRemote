import 'package:material_ui/material_ui.dart';

/// Local controls sit over changing video, so their surfaces need predictable
/// contrast in both modes. Never apply these colors to the remote texture.
class SessionStyle {
  const SessionStyle._(this.Dark);
  final bool Dark;

  static SessionStyle of(BuildContext Context) =>
      Theme.of(Context).brightness == Brightness.dark
      ? const SessionStyle._(true)
      : const SessionStyle._(false);

  Color get Ink => Dark ? const Color(0xFFF2F5FB) : const Color(0xFF152238);
  Color get Muted => Dark ? const Color(0xFFB1BED0) : const Color(0xFF51627A);
  Color get Disabled =>
      Dark ? const Color(0xFF8A98AD) : const Color(0xFF728096);
  Color get Accent => Dark ? const Color(0xFF8CBBFF) : const Color(0xFF135AC8);
  Color get Toggle => Dark ? const Color(0xFF427FE5) : const Color(0xFF2068DF);
  Color get Inactive =>
      Dark ? const Color(0xFF566276) : const Color(0xFFC2CCDA);
  Color get Selected =>
      Dark ? const Color(0xFF274365) : const Color(0xFFDCEBFF);
  Color get Panel => Dark ? const Color(0xEF131923) : const Color(0xEBF2F5FA);
  Color get Surface => Dark ? const Color(0xED262F3F) : const Color(0xE8FFFFFF);
  Color get Floating =>
      Dark ? const Color(0xEE202A39) : const Color(0xEDF7FAFF);
  Color get Rail => Dark ? const Color(0xD9101620) : const Color(0xE6E3EAF4);
  Color get Thumb => Dark ? const Color(0xFF334660) : Colors.white;
  Color get Line => Dark ? const Color(0x21CCDEFC) : const Color(0x1C334866);
  Color get Danger => Dark ? const Color(0xFFFFA49F) : const Color(0xFFB92F32);
  Color get DangerSurface =>
      Dark ? const Color(0xFF462C36) : const Color(0xFFFFE9E7);

  ThemeData PanelTheme(ThemeData Base) => Base.copyWith(
    splashFactory: InkRipple.splashFactory,
    switchTheme: SwitchThemeData(
      trackOutlineColor: const WidgetStatePropertyAll(Colors.transparent),
      thumbColor: WidgetStateProperty.resolveWith(
        (States) =>
            States.contains(WidgetState.disabled) ? Disabled : Colors.white,
      ),
      trackColor: WidgetStateProperty.resolveWith((States) {
        final ColorValue = States.contains(WidgetState.selected)
            ? Toggle
            : Inactive;
        return States.contains(WidgetState.disabled)
            ? ColorValue.withValues(alpha: .45)
            : ColorValue;
      }),
    ),
    expansionTileTheme: ExpansionTileThemeData(
      iconColor: Accent,
      collapsedIconColor: Muted,
      shape: const Border(),
      collapsedShape: const Border(),
    ),
  );
}

/// A single accessible toggle with a full-row touch target. Disabled rows
/// preserve their explanation without advertising an action.
class SessionSwitchRow extends StatelessWidget {
  const SessionSwitchRow({
    super.key,
    required this.Title,
    required this.Glyph,
    required this.Value,
    required this.OnChanged,
    this.Note,
  });
  final String Title;
  final IconData Glyph;
  final String? Note;
  final bool Value;
  final ValueChanged<bool>? OnChanged;

  @override
  Widget build(BuildContext context) {
    final Style = SessionStyle.of(context);
    final Changed = OnChanged;
    return MergeSemantics(
      child: InkWell(
        onTap: Changed == null ? null : () => Changed(!Value),
        excludeFromSemantics: true,
        borderRadius: BorderRadius.circular(14),
        child: Padding(
          padding: const EdgeInsets.fromLTRB(14, 4, 8, 4),
          child: Row(
            children: [
              Icon(
                Glyph,
                size: 21,
                color: Changed == null
                    ? Style.Disabled
                    : Value
                    ? Style.Accent
                    : Style.Muted,
              ),
              const SizedBox(width: 12),
              Expanded(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Text(
                      Title,
                      style: TextStyle(
                        color: Changed == null ? Style.Muted : Style.Ink,
                        fontSize: 14.5,
                        fontWeight: FontWeight.w500,
                      ),
                    ),
                    if (Note != null)
                      Text(
                        Note!,
                        style: TextStyle(
                          color: Style.Muted,
                          fontSize: 12,
                          height: 1.35,
                        ),
                      ),
                  ],
                ),
              ),
              Switch(value: Value, onChanged: Changed),
            ],
          ),
        ),
      ),
    );
  }
}
