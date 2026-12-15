import 'package:material_ui/material_ui.dart';

import 'session_style.dart';

/// 只在本地视频上标记，退出时丢弃笔迹。不会将绘画转换成远端触点。
class SessionInk extends StatefulWidget {
  const SessionInk({super.key, required this.OnClose});
  final VoidCallback OnClose;

  @override
  State<SessionInk> createState() => _SessionInkState();
}

class _SessionInkState extends State<SessionInk> {
  final _Paths = <Path>[];
  final _Revision = ValueNotifier<int>(0);
  int? _Pointer;

  void _Undo() {
    _Pointer = null;
    if (_Paths.isEmpty) return;
    _Paths.removeLast();
    ++_Revision.value;
  }

  @override
  void dispose() {
    _Revision.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) => Stack(
    fit: StackFit.expand,
    children: [
      Listener(
        behavior: HitTestBehavior.opaque,
        onPointerDown: (Event) {
          if (_Pointer != null) return;
          _Pointer = Event.pointer;
          if (_Paths.length == 80) _Paths.removeAt(0);
          final P = Event.localPosition;
          _Paths.add(
            Path()
              ..moveTo(P.dx, P.dy)
              ..lineTo(P.dx + 0.1, P.dy),
          );
          ++_Revision.value;
        },
        onPointerMove: (Event) {
          if (_Pointer != Event.pointer) return;
          _Paths.last.lineTo(Event.localPosition.dx, Event.localPosition.dy);
          ++_Revision.value;
        },
        onPointerUp: (Event) {
          if (_Pointer == Event.pointer) _Pointer = null;
        },
        onPointerCancel: (Event) {
          if (_Pointer == Event.pointer) _Pointer = null;
        },
        child: RepaintBoundary(
          child: CustomPaint(painter: _InkPainter(_Paths, _Revision)),
        ),
      ),
      SafeArea(
        minimum: const EdgeInsets.all(10),
        child: Align(
          alignment: Alignment.bottomCenter,
          child: Material(
            color: SessionStyle.of(context).Floating,
            borderRadius: BorderRadius.circular(26),
            child: Row(
              mainAxisSize: MainAxisSize.min,
              children: [
                IconButton(
                  tooltip: '撤销',
                  onPressed: _Undo,
                  icon: const Icon(Icons.undo_rounded),
                ),
                Text(
                  '本地批注',
                  style: TextStyle(
                    color: SessionStyle.of(context).Ink,
                    fontSize: 13,
                  ),
                ),
                IconButton(
                  tooltip: '清空',
                  onPressed: () {
                    _Pointer = null;
                    _Paths.clear();
                    ++_Revision.value;
                  },
                  icon: const Icon(Icons.delete_outline),
                ),
                TextButton(
                  onPressed: widget.OnClose,
                  child: Text(
                    '完成',
                    style: TextStyle(color: SessionStyle.of(context).Accent),
                  ),
                ),
              ],
            ),
          ),
        ),
      ),
    ],
  );
}

class _InkPainter extends CustomPainter {
  _InkPainter(this.Paths, Listenable Changes) : super(repaint: Changes);
  final List<Path> Paths;

  @override
  void paint(Canvas canvas, Size size) {
    final Pen = Paint()
      ..color = const Color(0xFFFF6047)
      ..strokeWidth = 4
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round
      ..style = PaintingStyle.stroke;
    for (final Line in Paths) {
      canvas.drawPath(Line, Pen);
    }
  }

  @override
  bool shouldRepaint(_InkPainter oldDelegate) => oldDelegate.Paths != Paths;
}
