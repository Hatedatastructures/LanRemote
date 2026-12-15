import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/coloros_style.dart';
import 'package:lanremote_workspace/mobile/desktop/session_viewport.dart';
import 'package:lanremote_workspace/mobile/desktop_page.dart';
import 'package:lanremote_workspace/mobile/device_identity.dart';
import 'package:lanremote_workspace/mobile/mobile_pairing.dart';
import 'package:lanremote_workspace/mobile/phone_host/phone_host_page.dart';
import 'package:material_ui/material_ui.dart';

void main() {
  test('all desktop entry modes start landscape', () {
    final Peer = PairedDevice('Fixture', '127.0.0.1', 45861, '0' * 64);
    final Identity = DeviceIdentity('fixture', 'fixture');
    expect(MobileDesktopPage(Peer, Identity).AutoLandscape, isTrue);
    expect(
      MobileDesktopPage(Peer, Identity, ViewOnly: true).AutoLandscape,
      isTrue,
    );
    expect(
      MobileDesktopPage(Peer, Identity, ExtendSecondScreen: true).AutoLandscape,
      isTrue,
    );
  });

  testWidgets(
    'session rotates only while requested and actual window axes differ',
    (Tester) async {
      Tester.view.devicePixelRatio = 1;
      addTearDown(Tester.view.resetPhysicalSize);
      addTearDown(Tester.view.resetDevicePixelRatio);
      late MediaQueryData View;
      Offset? Hit;
      Future<void> Show(Size Window, bool Landscape) async {
        Tester.view.physicalSize = Window;
        await Tester.pumpWidget(
          MediaQuery(
            data: MediaQueryData(
              size: Window,
              padding: const EdgeInsets.fromLTRB(1, 2, 3, 4),
            ),
            child: SessionViewport(
              Landscape: Landscape,
              Child: Builder(
                builder: (Context) {
                  View = MediaQuery.of(Context);
                  return Listener(
                    behavior: HitTestBehavior.opaque,
                    onPointerDown: (Event) => Hit = Event.localPosition,
                    child: const SizedBox.expand(),
                  );
                },
              ),
            ),
          ),
        );
        await Tester.pump();
      }

      for (final Window in [const Size(390, 844), const Size(800, 1180)]) {
        await Show(Window, true);
        expect(View.size, Window.flipped);
        expect(View.padding, const EdgeInsets.fromLTRB(2, 3, 4, 1));
        await Tester.tapAt(Offset(Window.width - 40, 75));
        expect(Hit!.dx, closeTo(75, .01));
        expect(Hit!.dy, closeTo(40, .01));
        await Show(Window.flipped, true);
        expect(View.size, Window.flipped);
        expect(View.padding, const EdgeInsets.fromLTRB(1, 2, 3, 4));
        await Show(Window.flipped, false);
        expect(View.size, Window);
        expect(View.padding, const EdgeInsets.fromLTRB(4, 1, 2, 3));
        await Show(Window, false);
        expect(View.size, Window);
      }
    },
  );

  testWidgets('phone host actions each have a distinct glyph', (Tester) async {
    Tester.view.devicePixelRatio = 1;
    Tester.view.physicalSize = const Size(412, 1450);
    addTearDown(Tester.view.resetPhysicalSize);
    addTearDown(Tester.view.resetDevicePixelRatio);
    await Tester.pumpWidget(
      MaterialApp(
        theme: BuildColorOsTheme(Brightness.light),
        home: const PhoneHostPage(),
      ),
    );
    await Tester.pumpAndSettle();
    final Rows = Tester.widgetList<ColorOsSettingRow>(
      find.byType(ColorOsSettingRow),
    );
    expect(Rows.length, 7);
    expect(Rows.map((Row) => Row.Glyph).toSet().length, Rows.length);
    expect(find.text('电脑远控本机'), findsOneWidget);
  });
}
