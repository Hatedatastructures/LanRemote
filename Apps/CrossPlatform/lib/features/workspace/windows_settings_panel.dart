import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';

enum _SettingsSection { General, Network, Device }

/// 分组切换保持表单草稿，固定尺寸下默认页的常用选项均在首屏。
class WindowsSettingsPanel extends StatefulWidget {
  const WindowsSettingsPanel({
    super.key,
    required this.Account,
    required this.General,
    required this.Network,
    required this.Device,
  });

  final Widget? Account;
  final List<Widget> General, Network, Device;

  @override
  State<WindowsSettingsPanel> createState() => _WindowsSettingsPanelState();
}

class _WindowsSettingsPanelState extends State<WindowsSettingsPanel> {
  _SettingsSection _Section = _SettingsSection.General;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Sections = [
      (Value: _SettingsSection.General, Label: '常规', Rows: widget.General),
      if (widget.Network.isNotEmpty)
        (Value: _SettingsSection.Network, Label: '网络与服务', Rows: widget.Network),
      (Value: _SettingsSection.Device, Label: '本机与诊断', Rows: widget.Device),
    ];
    final Active =
        _Section == _SettingsSection.Network && widget.Network.isEmpty
        ? _SettingsSection.General
        : _Section;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        WinUiSelectorBar<_SettingsSection>(
          Selected: Active,
          OnChanged: (Value) => setState(() => _Section = Value),
          Segments: [
            for (final Group in Sections)
              (Value: Group.Value, Label: Group.Label, Icon: null),
          ],
        ),
        const SizedBox(height: 14),
        AnimatedSwitcher(
          duration: const Duration(milliseconds: 130),
          switchInCurve: Curves.easeOutCubic,
          switchOutCurve: Curves.easeInCubic,
          layoutBuilder: (Current, Previous) => Stack(
            alignment: Alignment.topCenter,
            children: [
              ...Previous,
              if (Current != null) Current,
            ],
          ),
          transitionBuilder: (Child, Anim) => FadeTransition(
            opacity: Anim,
            child: SlideTransition(
              position: Tween<Offset>(
                begin: const Offset(0, 0.015),
                end: Offset.zero,
              ).animate(Anim),
              child: Child,
            ),
          ),
          child: () {
            final Group = Sections.firstWhere(
              (Item) => Item.Value == Active,
              orElse: () => Sections.first,
            );
            return Column(
              key: ValueKey(Group.Value),
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                if (Group.Value == _SettingsSection.General &&
                    widget.Account != null) ...[
                  widget.Account!,
                  const SizedBox(height: 12),
                ],
                WinUiSurface(
                  Child: Column(
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    children: [
                      for (var I = 0; I < Group.Rows.length; I++) ...[
                        if (I > 0)
                          Divider(
                            height: 1,
                            indent: 18,
                            endIndent: 18,
                            color: T.DividerStroke,
                          ),
                        Group.Rows[I],
                      ],
                    ],
                  ),
                ),
              ],
            );
          }(),
        ),
      ],
    );
  }
}

/// 设置导航行右侧状态与右箭头（替代笨重的小方框按钮）。
class SettingsNavTrailing extends StatelessWidget {
  const SettingsNavTrailing({super.key, required this.Label, this.DotColor});

  final String Label;
  final Color? DotColor;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return Row(
      mainAxisSize: MainAxisSize.min,
      children: [
        if (DotColor != null) ...[
          Container(
            width: 7,
            height: 7,
            decoration: BoxDecoration(color: DotColor, shape: BoxShape.circle),
          ),
          const SizedBox(width: 7),
        ],
        Text(
          Label,
          style: TextStyle(
            fontSize: 13,
            fontWeight: FontWeight.w400,
            color: T.InkSecondary,
          ),
        ),
        const SizedBox(width: 8),
        SizedBox(
          width: 7,
          height: 12,
          child: CustomPaint(painter: _ChevronRightPainter(T.InkTertiary)),
        ),
      ],
    );
  }
}

class _ChevronRightPainter extends CustomPainter {
  const _ChevronRightPainter(this.ColorValue);
  final Color ColorValue;

  @override
  void paint(Canvas CanvasValue, Size SizeValue) {
    final Stroke = Paint()
      ..color = ColorValue
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1.35
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round;
    final P = Path()
      ..moveTo(1.2, 1.5)
      ..lineTo(SizeValue.width - 1.2, SizeValue.height / 2)
      ..lineTo(1.2, SizeValue.height - 1.5);
    CanvasValue.drawPath(P, Stroke);
  }

  @override
  bool shouldRepaint(covariant _ChevronRightPainter Old) =>
      Old.ColorValue != ColorValue;
}

class ChevronDownPainter extends CustomPainter {
  const ChevronDownPainter(this.ColorValue);
  final Color ColorValue;

  @override
  void paint(Canvas CanvasValue, Size SizeValue) {
    final Stroke = Paint()
      ..color = ColorValue
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1.35
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round;
    final P = Path()
      ..moveTo(1.5, 3.2)
      ..lineTo(SizeValue.width / 2, SizeValue.height - 3.0)
      ..lineTo(SizeValue.width - 1.5, 3.2);
    CanvasValue.drawPath(P, Stroke);
  }

  @override
  bool shouldRepaint(covariant ChevronDownPainter Old) =>
      Old.ColorValue != ColorValue;
}
