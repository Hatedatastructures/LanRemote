import 'package:material_ui/material_ui.dart';

import 'coloros_icons.dart';
import 'coloros_style.dart';

/// 移动端临时协助加入页（覆盖 O07：默认只看模式、控制权需对方二次同意、对方随时可撤权）。
class TempAssistancePage extends StatefulWidget {
  const TempAssistancePage({super.key, required this.OnJoin});

  final void Function(String DeviceId, String AccessKey, bool RequestControl) OnJoin;

  @override
  State<TempAssistancePage> createState() => _TempAssistancePageState();
}

class _TempAssistancePageState extends State<TempAssistancePage> {
  final _DeviceId = TextEditingController();
  final _AccessKey = TextEditingController();
  bool _RequestControl = false;
  String? _Hint;

  @override
  void dispose() {
    _DeviceId.dispose();
    _AccessKey.dispose();
    super.dispose();
  }

  void _Submit() {
    final Id = _DeviceId.text.trim();
    final Key = _AccessKey.text.trim();
    if (Id.length < 4 || Key.length < 4) {
      setState(() => _Hint = '请输入协助方提供的完整设备码和临时密码。');
      return;
    }
    widget.OnJoin(Id, Key, _RequestControl);
    Navigator.pop(context);
  }

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    return ColorOsBackdrop(
      Child: Scaffold(
        backgroundColor: Colors.transparent,
        appBar: AppBar(
          leading: Padding(
            padding: const EdgeInsets.all(8),
            child: GlassCircleAction(
              Glyph: ColorOsGlyph.Back,
              TooltipText: '返回',
              OnPressed: () => Navigator.maybePop(Context),
            ),
          ),
          title: const Text('临时协助'),
        ),
        body: SafeArea(
          child: ListView(
            padding: const EdgeInsets.all(16),
            children: [
              LuminousGlassCard(
                Child: Row(
                  children: [
                    LuminousIconBadge(
                      Glyph: ColorOsGlyph.TeamShield,
                      Tone: ColorOsPalette.AccentMint(Dark),
                      Size: 44,
                    ),
                    const SizedBox(width: 12),
                    Expanded(
                      child: Column(
                        crossAxisAlignment: CrossAxisAlignment.start,
                        children: [
                          Text('默认以“只看模式”进入', style: Theme.of(Context).textTheme.titleMedium),
                          const SizedBox(height: 3),
                          Text(
                            '只有对方在电脑端再次确认后才授予鼠标键盘控制权，且对方随时可一键断开。',
                            style: Theme.of(Context).textTheme.bodySmall,
                          ),
                        ],
                      ),
                    ),
                  ],
                ),
              ),
              LuminousGlassCard(
                Child: Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: [
                    TextField(
                      controller: _DeviceId,
                      decoration: const InputDecoration(
                        labelText: '对方设备码',
                        hintText: '输入 9 位设备码或局域网地址',
                      ),
                    ),
                    const SizedBox(height: 12),
                    TextField(
                      controller: _AccessKey,
                      obscureText: true,
                      decoration: const InputDecoration(
                        labelText: '临时协助口令',
                        hintText: '单次有效，协助结束后立即失效',
                      ),
                    ),
                    const SizedBox(height: 8),
                    ListTile(
                      contentPadding: EdgeInsets.zero,
                      title: const Text('进入后向对方请求控制权'),
                      subtitle: const Text('关闭时仅观看画面协助排查问题'),
                      trailing: ColorOsSwitch(
                        Value: _RequestControl,
                        OnChanged: (V) => setState(() => _RequestControl = V),
                      ),
                    ),
                    if (_Hint != null)
                      Padding(
                        padding: const EdgeInsets.only(bottom: 10),
                        child: Text(_Hint!, style: TextStyle(color: Theme.of(Context).colorScheme.error)),
                      ),
                    const SizedBox(height: 6),
                    FilledButton.icon(
                      onPressed: _Submit,
                      icon: const ColorOsIcon(ColorOsGlyph.Assist, ColorValue: Colors.white, Size: 18),
                      label: Text(_RequestControl ? '连接并申请控制权' : '以只看模式加入协助'),
                    ),
                  ],
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}
