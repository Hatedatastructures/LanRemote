import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace.dart';
import '../../workspace_controller.dart';
import '../../workspace_widgets.dart';
import 'windows_settings_panel.dart';

class FileLimitControl extends StatefulWidget {
  const FileLimitControl({
    super.key,
    required this.Model,
    required this.Limit,
    required this.File,
    this.Windowed = false,
  });
  final WorkspaceController Model;
  final int Limit;
  final WorkspaceFile File;
  final bool Windowed;

  @override
  State<FileLimitControl> createState() => _FileLimitControlState();
}

class _FileLimitControlState extends State<FileLimitControl> {
  final _Kbps = TextEditingController();
  bool _Editing = false, _Auto = true, _Saving = false;
  String? _Error;

  @override
  void dispose() {
    _Kbps.dispose();
    super.dispose();
  }

  void _Edit() {
    setState(() {
      _Auto = widget.Limit == 0;
      _Kbps.text = _Auto ? '' : widget.Limit.toString();
      _Error = null;
      _Editing = true;
    });
  }

  Future<void> _Apply() async {
    if (_Saving) return;
    final Kbps = _Auto ? 0 : int.tryParse(_Kbps.text.trim());
    if (Kbps == null || (!_Auto && (Kbps < 32 || Kbps > 1000000))) {
      setState(() => _Error = '手动限速应为 32 至 1,000,000 Kbps。');
      return;
    }
    setState(() {
      _Saving = true;
      _Error = null;
    });
    final Issue = await widget.Model.Submit('fileLimit', {'kbps': Kbps});
    if (!mounted) return;
    setState(() {
      _Saving = false;
      _Error = Issue;
      _Editing = Issue != null;
    });
  }

  void _Cancel() {
    if (!_Saving) setState(() => _Editing = false);
  }

  @override
  Widget build(BuildContext Context) {
    final File = widget.File;
    final Measured = File.Moving && File.Kbps != null
        ? ' · 当前实测 ${File.Kbps} Kbps'
        : '';
    final Limit = widget.Limit == 0 ? '自动' : '${widget.Limit} Kbps';
    if (widget.Windowed) {
      final T = FluentTokens.FromContext(Context);
      return Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          WinUiSettingsRow(
            IconValue: fluent.FluentIcons.speed_high,
            Title: '文件传输限速',
            Description: Measured.isNotEmpty
                ? '限制单次文件传输带宽$Measured'
                : '设置文件传输的速度上限',
            Trailing: _Editing ? null : SettingsNavTrailing(Label: Limit),
            OnTap: _Editing ? null : _Edit,
          ),
          if (_Editing)
            Container(
              margin: const EdgeInsets.fromLTRB(18, 0, 18, 14),
              padding: const EdgeInsets.all(14),
              decoration: BoxDecoration(
                color: T.SubCard,
                borderRadius: BorderRadius.circular(6),
                border: Border.all(color: T.DividerStroke),
              ),
              child: CallbackShortcuts(
                bindings: {
                  const SingleActivator(LogicalKeyboardKey.escape): _Cancel,
                  const SingleActivator(
                    LogicalKeyboardKey.enter,
                    control: true,
                  ): _Apply,
                },
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: [
                    Align(
                      alignment: Alignment.centerLeft,
                      child: WinUiSegmentedControl<bool>(
                        Selected: _Auto,
                        OnChanged: _Saving
                            ? null
                            : (V) => setState(() {
                                _Auto = V;
                                _Error = null;
                              }),
                        Segments: const [
                          (Value: true, Label: '自动', Icon: null),
                          (Value: false, Label: '手动', Icon: null),
                        ],
                      ),
                    ),
                    if (!_Auto)
                      Padding(
                        padding: const EdgeInsets.only(top: 10),
                        child: TextField(
                          controller: _Kbps,
                          enabled: !_Saving,
                          keyboardType: TextInputType.number,
                          textInputAction: TextInputAction.done,
                          onSubmitted: (_) => _Apply(),
                          decoration: const InputDecoration(
                            labelText: '文件上限（Kbps）',
                            helperText: '32 至 1,000,000 Kbps',
                          ),
                        ),
                      ),
                    if (_Error case final Issue?)
                      InlineNotice(Issue, Error: true),
                    const SizedBox(height: 10),
                    Wrap(
                      alignment: WrapAlignment.end,
                      spacing: 8,
                      children: [
                        WinUiButton(
                          Label: '取消',
                          Compact: true,
                          OnPressed: _Saving ? null : _Cancel,
                        ),
                        WinUiButton(
                          Label: '保存限速',
                          Accent: true,
                          Compact: true,
                          OnPressed: _Saving ? null : _Apply,
                        ),
                      ],
                    ),
                  ],
                ),
              ),
            ),
        ],
      );
    }
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        ListTile(
          contentPadding: EdgeInsets.zero,
          title: const Text('文件传输限速'),
          subtitle: Text('$Limit$Measured'),
          trailing: _Editing ? null : const Icon(Icons.edit_outlined, size: 18),
          onTap: _Editing ? null : _Edit,
        ),
        if (_Editing)
          CallbackShortcuts(
            bindings: {
              const SingleActivator(LogicalKeyboardKey.escape): _Cancel,
              const SingleActivator(LogicalKeyboardKey.enter, control: true):
                  _Apply,
            },
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                SegmentedButton<bool>(
                  segments: const [
                    ButtonSegment(value: true, label: Text('自动')),
                    ButtonSegment(value: false, label: Text('手动')),
                  ],
                  selected: {_Auto},
                  showSelectedIcon: false,
                  onSelectionChanged: _Saving
                      ? null
                      : (V) => setState(() {
                          _Auto = V.single;
                          _Error = null;
                        }),
                ),
                if (!_Auto)
                  Padding(
                    padding: const EdgeInsets.only(top: 10),
                    child: TextField(
                      controller: _Kbps,
                      enabled: !_Saving,
                      keyboardType: TextInputType.number,
                      textInputAction: TextInputAction.done,
                      onSubmitted: (_) => _Apply(),
                      decoration: const InputDecoration(
                        labelText: '文件上限（Kbps）',
                        helperText: '32 至 1,000,000 Kbps',
                      ),
                    ),
                  ),
                if (_Error case final Issue?) InlineNotice(Issue, Error: true),
                Padding(
                  padding: const EdgeInsets.symmetric(vertical: 8),
                  child: Wrap(
                    alignment: WrapAlignment.end,
                    spacing: 6,
                    children: [
                      TextButton(
                        onPressed: _Saving ? null : _Cancel,
                        child: const Text('取消'),
                      ),
                      FilledButton(
                        onPressed: _Saving ? null : _Apply,
                        child: const Text('保存限速'),
                      ),
                    ],
                  ),
                ),
              ],
            ),
          ),
      ],
    );
  }
}
