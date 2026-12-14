import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace.dart';
import 'device_cards.dart';
import 'device_detail_pane.dart';

class EmptySearchState extends StatelessWidget {
  const EmptySearchState({super.key, required this.OnClear});

  final VoidCallback OnClear;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return WinUiSurface(
      Elevated: false,
      PaddingValue: const EdgeInsets.symmetric(horizontal: 18, vertical: 16),
      Child: Row(
        children: [
          Expanded(
            child: Text('没有匹配的电脑', style: TextStyle(color: T.InkSecondary)),
          ),
          WinUiButton(Label: '清除搜索', Compact: true, OnPressed: OnClear),
        ],
      ),
    );
  }
}

class FirstRunEmptyState extends StatelessWidget {
  const FirstRunEmptyState({
    super.key,
    required this.View,
    required this.PageHeight,
    required this.Add,
    required this.Receive,
  });

  final WorkspaceSnapshot View;
  final double PageHeight;
  final VoidCallback Add;
  final VoidCallback Receive;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Start = Dark ? const Color(0xFF152942) : const Color(0xFFECF4FF);
    final End = Dark ? const Color(0xFF11233E) : const Color(0xFFD5E9FF);
    final Height = (PageHeight - 196).clamp(204.0, 344.0);
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        WinUiSurface(
          Radius: 12,
          BorderColor: T.LayerStroke,
          Background: Start,
          Child: LayoutBuilder(
            builder: (Context, Bounds) {
              final Compact =
                  Bounds.maxWidth <
                  540 * MediaQuery.textScalerOf(Context).scale(1);
              final Inset = Compact ? 20.0 : 36.0;
              return Stack(
                alignment: Alignment.centerLeft,
                children: [
                  const Positioned.fill(
                    child: FractionallySizedBox(
                      widthFactor: 0.78,
                      alignment: Alignment.centerRight,
                      child: DesktopCoverWallpaper(),
                    ),
                  ),
                  Positioned.fill(
                    child: DecoratedBox(
                      decoration: BoxDecoration(
                        gradient: LinearGradient(
                          colors: [
                            Start,
                            Start,
                            End.withValues(alpha: Compact ? 0.90 : 0.70),
                            End.withValues(alpha: 0),
                          ],
                          stops: Compact
                              ? const [0, 0.40, 0.65, 1]
                              : const [0, 0.30, 0.5, 0.77],
                        ),
                      ),
                    ),
                  ),
                  ConstrainedBox(
                    constraints: BoxConstraints(minHeight: Height),
                    child: Padding(
                      padding: EdgeInsets.all(Inset),
                      child: SizedBox(
                        width: Compact ? Bounds.maxWidth * 0.64 : 250,
                        child: Column(
                          mainAxisSize: MainAxisSize.min,
                          mainAxisAlignment: MainAxisAlignment.center,
                          crossAxisAlignment: CrossAxisAlignment.start,
                          children: [
                            Text(
                              '连接另一台电脑',
                              style: TextStyle(
                                fontSize: Compact ? 20 : 26,
                                fontWeight: FontWeight.w700,
                                color: T.Ink,
                                height: 1.3,
                              ),
                            ),
                            const SizedBox(height: 12),
                            Text(
                              '在对方电脑上打开「本机接收」，\n生成添加码后在这里输入。',
                              style: TextStyle(
                                fontSize: 13,
                                height: 1.65,
                                color: T.InkSecondary,
                              ),
                            ),
                            SizedBox(height: Compact ? 18 : 28),
                            WorkbenchAddDeviceButton(View: View, Add: Add),
                          ],
                        ),
                      ),
                    ),
                  ),
                ],
              );
            },
          ),
        ),
        if (View.SupportsHosting) ...[
          const SizedBox(height: 16),
          LocalHostStrip(View: View, Receive: Receive),
        ],
      ],
    );
  }
}
