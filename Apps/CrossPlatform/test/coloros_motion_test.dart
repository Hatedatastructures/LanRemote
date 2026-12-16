import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/coloros_icons.dart';
import 'package:lanremote_workspace/mobile/coloros_motion.dart';
import 'package:lanremote_workspace/mobile/motion/tab_bar.dart'
    show LiquidGlassTabSlot;
import 'package:material_ui/material_ui.dart';

class _LifecycleProbe extends StatefulWidget {
  const _LifecycleProbe({
    required this.OnInit,
    required this.OnDispose,
    required this.Child,
  });

  final VoidCallback OnInit;
  final VoidCallback OnDispose;
  final Widget Child;

  @override
  State<_LifecycleProbe> createState() => _LifecycleProbeState();
}

class _LifecycleProbeState extends State<_LifecycleProbe> {
  @override
  void initState() {
    super.initState();
    widget.OnInit();
  }

  @override
  void dispose() {
    widget.OnDispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) => widget.Child;
}

void main() {
  testWidgets('手机与平板的导航拖动被取消时保留原页，选中项精确停在目标槽', (Tester) async {
    const Items = [
      (Glyph: ColorOsGlyph.Devices, Label: '设备'),
      (Glyph: ColorOsGlyph.Assist, Label: '协助'),
      (Glyph: ColorOsGlyph.Settings, Label: '设置'),
    ];
    for (final Vertical in [false, true]) {
      for (final Reduced in [false, true]) {
        var Page = 0;
        final Calls = <int>[];
        await Tester.pumpWidget(
          MaterialApp(
            home: MediaQuery(
              data: MediaQueryData(
                size: const Size(800, 600),
                disableAnimations: Reduced,
              ),
              child: StatefulBuilder(
                builder: (_, Update) {
                  void Select(int I) => Update(() {
                    Page = I;
                    Calls.add(I);
                  });
                  return Center(
                    child: Vertical
                        ? ColorOsTabletRail(
                            Items: Items,
                            SelectedIndex: Page,
                            OnSelected: Select,
                          )
                        : LiquidGlassTabBar(
                            Items: Items,
                            SelectedIndex: Page,
                            OnSelected: Select,
                          ),
                  );
                },
              ),
            ),
          ),
        );
        final Slots = find.byType(LiquidGlassTabSlot);
        for (final Target in [2, 1, 0]) {
          await Tester.tap(Slots.at(Target));
          await Tester.pumpAndSettle();
          final A = Tester.getCenter(Slots.at(Target));
          final B = Tester.getCenter(Slots.at(Target == 0 ? 2 : 0));
          final Drag = await Tester.startGesture(A);
          await Drag.moveTo(Offset.lerp(A, B, 0.6)!);
          await Drag.moveTo(B);
          await Tester.pump(const Duration(milliseconds: 16));
          await Drag.cancel();
          await Tester.pumpAndSettle();
          expect(Page, Target);
          expect(
            Tester.widget<LiquidGlassTabSlot>(Slots.at(Target)).ActiveFraction,
            1,
          );
        }
        expect(Calls, [2, 1, 0]);
        await Tester.pumpWidget(const SizedBox.shrink());
      }
    }
  });

  testWidgets('press feedback starts before the scroll arena resolves', (
    Tester,
  ) async {
    const Surface = ValueKey('press');
    const Child = SizedBox(width: 140, height: 90);
    double Scale() => Tester.widget<Transform>(
      find.descendant(
        of: find.byKey(Surface),
        matching: find.byType(Transform),
      ),
    ).transform.storage.first;
    for (final Reduce in [false, true]) {
      for (final Frame in [false, true]) {
        for (final End in ['tap', 'cancel', 'scroll']) {
          var Calls = 0;
          await Tester.pumpWidget(
            MaterialApp(
              home: MediaQuery(
                data: MediaQueryData(disableAnimations: Reduce),
                child: ListView(
                  children: [
                    Frame
                        ? TactilePressFrame(
                            key: Surface,
                            Child: GestureDetector(
                              behavior: HitTestBehavior.opaque,
                              onTap: () => Calls++,
                              child: Child,
                            ),
                          )
                        : SpringPressable(
                            key: Surface,
                            OnTap: () => Calls++,
                            Child: Child,
                          ),
                    const SizedBox(height: 1600),
                  ],
                ),
              ),
            ),
          );
          final Pointer = await Tester.startGesture(
            Tester.getCenter(find.byKey(Surface)),
          );
          await Tester.pump();
          await Tester.pump(const Duration(milliseconds: 16));
          expect(Scale(), lessThan(1));
          expect(Calls, 0);
          if (End == 'scroll') await Pointer.moveBy(const Offset(64, 0));
          if (End == 'cancel') {
            await Pointer.cancel();
          } else {
            await Pointer.up();
          }
          await Tester.pumpAndSettle();
          expect(Scale(), 1);
          expect(Calls, End == 'tap' ? 1 : 0);
          await Tester.pumpWidget(const SizedBox.shrink());
        }
      }
    }
  });

  testWidgets(
    'TactilePressFrame preserves inner GestureDetector and InkWell across real-duration touch',
    (Tester) async {
      var TopTapped = 0;
      var BottomTapped = 0;
      var InitCount = 0;
      var DisposeCount = 0;

      await Tester.pumpWidget(
        MaterialApp(
          home: Scaffold(
            body: Center(
              child: SizedBox(
                width: 300,
                child: TactilePressFrame(
                  Child: _LifecycleProbe(
                    OnInit: () => InitCount++,
                    OnDispose: () => DisposeCount++,
                    Child: Material(
                      child: Column(
                        mainAxisSize: MainAxisSize.min,
                        children: [
                          GestureDetector(
                            behavior: HitTestBehavior.opaque,
                            onTap: () => TopTapped++,
                            child: const SizedBox(
                              height: 120,
                              child: Center(child: Text('壁纸区')),
                            ),
                          ),
                          InkWell(
                            onTap: () => BottomTapped++,
                            child: const SizedBox(
                              height: 64,
                              child: Center(child: Text('详情区')),
                            ),
                          ),
                        ],
                      ),
                    ),
                  ),
                ),
              ),
            ),
          ),
        ),
      );

      // 模拟真实手指按住 100ms（跨 6 帧动画）再松手
      final TopGesture = await Tester.startGesture(
        Tester.getCenter(find.text('壁纸区')),
      );
      for (var I = 0; I < 6; ++I) {
        await Tester.pump(const Duration(milliseconds: 16));
      }
      await TopGesture.up();
      await Tester.pumpAndSettle();

      final BottomGesture = await Tester.startGesture(
        Tester.getCenter(find.text('详情区')),
      );
      for (var I = 0; I < 6; ++I) {
        await Tester.pump(const Duration(milliseconds: 16));
      }
      await BottomGesture.up();
      await Tester.pumpAndSettle();

      expect(TopTapped, 1);
      expect(BottomTapped, 1);
      expect(InitCount, 1);
      expect(DisposeCount, 0);
    },
  );

  testWidgets(
    'SpringPressable never remounts child during press and fires OnTap after 100ms hold',
    (Tester) async {
      var Tapped = 0;
      var InitCount = 0;
      var DisposeCount = 0;

      await Tester.pumpWidget(
        MaterialApp(
          home: Scaffold(
            body: Center(
              child: SpringPressable(
                OnTap: () => Tapped++,
                Child: _LifecycleProbe(
                  OnInit: () => InitCount++,
                  OnDispose: () => DisposeCount++,
                  Child: const Padding(
                    padding: EdgeInsets.all(16),
                    child: Text('添加设备'),
                  ),
                ),
              ),
            ),
          ),
        ),
      );

      final Gesture = await Tester.startGesture(
        Tester.getCenter(find.text('添加设备')),
      );
      for (var I = 0; I < 6; ++I) {
        await Tester.pump(const Duration(milliseconds: 16));
      }
      await Gesture.up();
      await Tester.pumpAndSettle();

      expect(Tapped, 1);
      expect(InitCount, 1);
      expect(DisposeCount, 0);
    },
  );
}
