import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/coloros_style.dart';
import 'package:lanremote_workspace/mobile/desktop/session_style.dart';
import 'package:material_ui/material_ui.dart';

void main() {
  testWidgets('Session follows app overrides and system brightness in place', (
    Tester,
  ) async {
    final Window = Tester.binding.platformDispatcher;
    addTearDown(Window.clearPlatformBrightnessTestValue);
    Window.platformBrightnessTestValue = Brightness.dark;
    final Mode = ValueNotifier(ThemeMode.system);
    addTearDown(Mode.dispose);
    late SessionStyle Style;
    await Tester.pumpWidget(
      ValueListenableBuilder<ThemeMode>(
        valueListenable: Mode,
        builder: (_, Choice, _) => MaterialApp(
          themeMode: Choice,
          theme: BuildColorOsTheme(Brightness.light),
          darkTheme: BuildColorOsTheme(Brightness.dark),
          home: Builder(
            builder: (Context) {
              Style = SessionStyle.of(Context);
              return Theme(
                data: Style.PanelTheme(Theme.of(Context)),
                child: Material(
                  color: Style.Panel,
                  child: const SessionSwitchRow(
                    Title: '麦克风',
                    Glyph: Icons.mic_none_rounded,
                    Value: false,
                    OnChanged: null,
                  ),
                ),
              );
            },
          ),
        ),
      ),
    );
    void Check(bool Dark) {
      expect(Style.Dark, Dark);
      final ThemeValue = Theme.of(Tester.element(find.byType(Switch)));
      expect(ThemeValue.brightness, Dark ? Brightness.dark : Brightness.light);
      final Track = ThemeValue.switchTheme.trackColor!;
      expect(Track.resolve({WidgetState.selected}), Style.Toggle);
      expect(Track.resolve({}), Style.Inactive);
      expect(Style.Panel.a, lessThan(1));
      for (final Backdrop in [Colors.black, Colors.white]) {
        final Panel = Color.alphaBlend(Style.Panel, Backdrop);
        final Surface = Color.alphaBlend(Style.Surface, Panel);
        for (final TextColor in [Style.Ink, Style.Muted, Style.Accent]) {
          final Ratio =
              (TextColor.computeLuminance() + .05) /
              (Surface.computeLuminance() + .05);
          expect(Dark ? Ratio : 1 / Ratio, greaterThanOrEqualTo(4.5));
        }
      }
    }

    Check(true);
    Mode.value = ThemeMode.light;
    await Tester.pumpAndSettle();
    Check(false);
    Mode.value = ThemeMode.dark;
    Window.platformBrightnessTestValue = Brightness.light;
    await Tester.pumpAndSettle();
    Check(true);
    Mode.value = ThemeMode.system;
    await Tester.pumpAndSettle();
    Check(false);
    Window.platformBrightnessTestValue = Brightness.dark;
    await Tester.pumpAndSettle();
    Check(true);
  });

  testWidgets('row and switch dispatch once and respect disabled state', (
    Tester,
  ) async {
    final Events = <bool>[];
    Future<void> Show(bool Value, bool Enabled) => Tester.pumpWidget(
      MaterialApp(
        home: Scaffold(
          body: SessionSwitchRow(
            Title: '电脑声音',
            Glyph: Icons.volume_up_outlined,
            Value: Value,
            OnChanged: Enabled ? Events.add : null,
          ),
        ),
      ),
    );
    await Show(false, true);
    await Tester.tap(find.text('电脑声音'));
    expect(Events, [true]);
    await Show(true, true);
    await Tester.pumpAndSettle();
    await Tester.tap(find.byType(Switch));
    expect(Events, [true, false]);
    await Show(false, false);
    await Tester.tap(find.text('电脑声音'));
    expect(Events, [true, false]);
  });
}
