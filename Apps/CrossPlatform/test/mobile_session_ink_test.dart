import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/desktop/session_ink.dart';
import 'package:material_ui/material_ui.dart';

void main() {
  testWidgets(
    'local pen consumes desktop touches and supports undo, clear and close',
    (Tester) async {
      var Forwarded = 0;
      var Closed = false;
      await Tester.pumpWidget(
        MaterialApp(
          home: Scaffold(
            body: Stack(
              fit: StackFit.expand,
              children: [
                Listener(
                  behavior: HitTestBehavior.opaque,
                  onPointerDown: (_) => Forwarded++,
                ),
                SessionInk(OnClose: () => Closed = true),
              ],
            ),
          ),
        ),
      );
      await Tester.dragFrom(const Offset(60, 50), const Offset(80, 25));
      await Tester.tap(find.byTooltip('撤销'));
      await Tester.tapAt(const Offset(70, 55));
      await Tester.tap(find.byTooltip('清空'));
      await Tester.tap(find.text('完成'));
      await Tester.pump();
      expect(Forwarded, 0);
      expect(Closed, isTrue);
      expect(Tester.takeException(), isNull);
    },
  );
}
