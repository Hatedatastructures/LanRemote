import 'package:material_ui/material_ui.dart';

/// 系统未按请求旋转窗口时，在会话内同步旋转画面、控件和输入坐标。
/// 方向取自外层窗口，键盘引起的内容高度变化不应触发旋转。
class SessionViewport extends StatelessWidget {
  const SessionViewport({
    super.key,
    required this.Landscape,
    required this.Child,
  });

  final bool Landscape;
  final Widget Child;

  static int Turns(Size Window, bool Landscape) {
    if (Window.isEmpty || Window.width == Window.height) return 0;
    if ((Window.width > Window.height) == Landscape) return 0;
    return Landscape ? 1 : 3;
  }

  @override
  Widget build(BuildContext context) {
    final Data = MediaQuery.of(context);
    final Turn = Turns(Data.size, Landscape);
    EdgeInsets Rotate(EdgeInsets Value) => Turn == 1
        ? EdgeInsets.fromLTRB(Value.top, Value.right, Value.bottom, Value.left)
        : EdgeInsets.fromLTRB(Value.bottom, Value.left, Value.top, Value.right);

    // 保持子树层级不变，系统随后完成转屏时不重建视频和输入状态。
    return RotatedBox(
      quarterTurns: Turn,
      child: MediaQuery(
        data: Turn == 0
            ? Data
            : Data.copyWith(
                size: Data.size.flipped,
                padding: Rotate(Data.padding),
                viewPadding: Rotate(Data.viewPadding),
                viewInsets: Rotate(Data.viewInsets),
                systemGestureInsets: Rotate(Data.systemGestureInsets),
              ),
        child: Child,
      ),
    );
  }
}
