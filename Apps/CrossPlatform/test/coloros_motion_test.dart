import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/coloros_motion.dart';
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
