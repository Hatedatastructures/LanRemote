import 'package:flutter_test/flutter_test.dart';
import 'package:material_ui/material_ui.dart';
import 'package:lanremote_workspace/mobile/desktop/performance_hud.dart';

void main() {
  const Sample = DesktopTelemetry({
    'path': 'UDP LAN',
    'presentFps': 1,
    'bps': 920200,
    'rttMs': 1,
    'frameMs': 1,
    'lossPercent': 0,
    'width': 1920,
    'height': 1080,
  });

  test(
    'eight lines follow the reference, with independent timing and loss fields',
    () {
      expect(
        Sample.Lines(const Duration(minutes: 21, seconds: 50)),
        '00:21:50\nUDP LAN\n1 fps\n920.2 Kbps\n1 ms\n1 ms frm.\n0.0% loss\n1080P',
      );
      const Unknown = DesktopTelemetry({
        'fps': 60,
        'decodeMs': 5,
        'jbMs': 4,
        'rttMs': -1,
        'bps': double.nan,
      });
      expect(Unknown.Lines(null).split('\n'), List.filled(8, '--'));
      const Idle = DesktopTelemetry({
        'presentFps': 0,
        'bps': 1000000,
        'width': 900,
        'height': 1440,
      });
      expect(Idle.Lines(const Duration(hours: 101)).split('\n'), [
        '101:00:00',
        '--',
        '0 fps',
        '1.0 Mbps',
        '--',
        '--',
        '--',
        '900P',
      ]);
    },
  );

  testWidgets(
    'compact display and eight-line detail switch without remounting the session',
    (Tester) async {
      final Source = ValueNotifier(Sample);
      var Hits = 0;
      Future<void> Show(bool Detailed) => Tester.pumpWidget(
        MaterialApp(
          home: Stack(
            children: [
              Positioned.fill(
                child: GestureDetector(
                  behavior: HitTestBehavior.opaque,
                  onTap: () => Hits++,
                ),
              ),
              Positioned(
                left: 12,
                right: 12,
                top: 8,
                child: PerformanceHud(
                  Source: Source,
                  StartedAtMs: 0,
                  Detailed: Detailed,
                ),
              ),
            ],
          ),
        ),
      );
      await Show(false);
      expect(find.text(Sample.Compact), findsOneWidget);
      expect(Sample.Compact, contains('1 ms'));
      expect(Sample.Compact, contains('1 fps'));
      expect(Sample.Compact, contains('920.2 Kbps'));
      expect(Sample.Compact, contains('1080P'));
      expect(Sample.Compact, isNot(contains('\n')));
      expect(
        const DesktopTelemetry({'fps': 50}).Compact,
        isNot(contains('fps')),
      );
      await Tester.tap(find.byType(PerformanceHud), warnIfMissed: false);
      expect(Hits, 1);
      await Show(true);
      expect(find.text(Sample.Lines(null)), findsOneWidget);
      await Tester.pumpWidget(const SizedBox());
      Source.dispose();
    },
  );

  test('HUD preference defaults off and honors the saved per-device flag', () {
    expect(PerformanceHud.EnabledFor(null), isFalse);
    expect(PerformanceHud.EnabledFor({'follow': true}), isFalse);
    expect(PerformanceHud.EnabledFor({'showPerfHud': false}), isFalse);
    expect(PerformanceHud.EnabledFor({'showPerfHud': true}), isTrue);
  });

  testWidgets(
    'overlay is transparent to pointers, samples at 4 Hz and stops on removal',
    (Tester) async {
      final Source = ValueNotifier(Sample);
      var Hits = 0;
      await Tester.pumpWidget(
        MaterialApp(
          home: Stack(
            children: [
              Positioned.fill(
                child: GestureDetector(
                  behavior: HitTestBehavior.opaque,
                  onTap: () => Hits++,
                ),
              ),
              PerformanceHud(Source: Source, StartedAtMs: 0),
            ],
          ),
        ),
      );
      expect(find.textContaining('UDP LAN'), findsOneWidget);
      await Tester.tapAt(const Offset(9, 9));
      expect(Hits, 1);
      Source.value = const DesktopTelemetry({'path': 'TURN TLS'});
      await Tester.pump(const Duration(milliseconds: 249));
      expect(find.textContaining('TURN TLS'), findsNothing);
      await Tester.pump(const Duration(milliseconds: 1));
      expect(find.textContaining('TURN TLS'), findsOneWidget);
      expect(find.textContaining('Kbps'), findsNothing);
      Source.value = DesktopTelemetry(
        Sample.Sample,
        DateTime.now().subtract(const Duration(seconds: 5)),
      );
      await Tester.pump(const Duration(milliseconds: 250));
      expect(find.textContaining('UDP LAN'), findsNothing);
      await Tester.pumpWidget(const SizedBox());
      Source.dispose();
      await Tester.pump(const Duration(seconds: 1));
      expect(Tester.takeException(), isNull);
    },
  );
}
