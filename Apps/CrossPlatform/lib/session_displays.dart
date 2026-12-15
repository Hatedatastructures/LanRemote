import 'dart:math' as math;

import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import 'winui3_controls.dart';
import 'workspace.dart';
import 'workspace_controller.dart';
import 'workspace_widgets.dart';

class SessionDisplays extends StatefulWidget {
  const SessionDisplays(this.Model, this.View, this.Close, {super.key});

  final WorkspaceController Model;
  final WorkspaceSnapshot View;
  final VoidCallback Close;

  @override
  State<SessionDisplays> createState() => _SessionDisplaysState();
}

class _SessionDisplaysState extends State<SessionDisplays> {
  static const _Presets = {
    '1080p': (1920, 1080),
    '2K QHD': (2560, 1440),
    '4K': (3840, 2160),
  };
  static const _Follow = '跟随主控屏幕';
  static const _Custom = '自定义';
  final _Width = TextEditingController(text: '1920');
  final _Height = TextEditingController(text: '1080');
  String _Preset = '1080p';
  bool _Portrait = false, _Submitting = false;
  int _Refresh = 60;
  String? _Error;

  @override
  void dispose() {
    _Width.dispose();
    _Height.dispose();
    super.dispose();
  }

  Future<void> _Send(String Action, [Fields Arguments = const {}]) async {
    if (_Submitting) return;
    setState(() {
      _Submitting = true;
      _Error = null;
    });
    final Error = await widget.Model.Submit(Action, {
      ...Arguments,
      'generation': widget.View.Generation,
    });
    if (mounted)
      setState(() {
        _Submitting = false;
        _Error = Error;
      });
  }

  (int, int) _RequestedSize(String Preset) {
    final View = widget.View;
    final (Width, Height) =
        _Presets[Preset] ??
        (Preset == _Follow
            ? (View.ViewerWidth & ~1, View.ViewerHeight & ~1)
            : (
                int.tryParse(_Width.text) ?? 0,
                int.tryParse(_Height.text) ?? 0,
              ));
    if (Preset == _Custom || Preset == _Follow) return (Width, Height);
    final Long = math.max(Width, Height), Short = math.min(Width, Height);
    return _Portrait ? (Short, Long) : (Long, Short);
  }

  String _PresetLabel(String Choice) {
    final (Width, Height) = _RequestedSize(Choice);
    return switch (widget.View.ExtensionAttempts[(Width, Height, _Refresh)]) {
      true => '$Choice · 已确认',
      false => '$Choice · 上次未通过',
      null => Choice,
    };
  }

  @override
  Widget build(BuildContext Context) {
    final View = widget.View;
    final CurrentDisplay = View.DisplayModes.where(
      (Mode) => View.ActiveDisplay == 0
          ? Mode.Primary
          : Mode.Id == View.ActiveDisplay,
    ).firstOrNull;
    final Available =
        View.Ready &&
        !View.Hosting &&
        View.VideoTransition.isEmpty &&
        !View.DisplayPending &&
        !_Submitting;
    final Status = View.DisplayStatus;
    final CanCreate =
        View.ManagedDisplays &&
        View.OwnedDisplay == 0 &&
        (Status == WorkspaceDisplayStatus.Available ||
            Status == WorkspaceDisplayStatus.ModeRejected);
    final CanEditCreate = Available && CanCreate;
    final (Width, Height) = _RequestedSize(_Preset);
    final Tested = View.ExtensionAttempts.containsKey((
      Width,
      Height,
      _Refresh,
    ));
    final ValidSize =
        Width >= 180 &&
        Height >= 180 &&
        math.max(Width, Height) >= 320 &&
        Width <= 7680 &&
        Height <= 7680 &&
        Width.isEven &&
        Height.isEven &&
        Width * Height <= 7680 * 4320;
    final Message = View.VideoTransition.isNotEmpty
        ? View.VideoTransition
        : View.DisplayPending
        ? '正在核对 Windows 显示器…'
        : !View.ManagedDisplays
        ? '升级被控端后可创建扩展虚拟屏。'
        : switch (Status) {
            WorkspaceDisplayStatus.DriverMissing ||
            WorkspaceDisplayStatus.DriverBusy ||
            WorkspaceDisplayStatus.DriverIncompatible ||
            WorkspaceDisplayStatus.DriverUnavailable => VirtualDriverNotice(
              Status,
            ),
            WorkspaceDisplayStatus.Denied => '请在被控端设置中允许使用虚拟显示器。',
            WorkspaceDisplayStatus.ModeRejected =>
              View.OwnedDisplay > 0
                  ? 'Windows 尚未确认这次虚拟屏操作。可切回其他显示器后再次尝试。'
                  : 'Windows 未能用所选模式扩展桌面。可尝试其他尺寸或刷新率，也可以继续使用列表里的显示器。',
            WorkspaceDisplayStatus.SwitchFirst => '请切回其他显示器，再删除本次会话的虚拟屏。',
            WorkspaceDisplayStatus.AlreadyCreated => '本次会话已有虚拟屏。',
            WorkspaceDisplayStatus.Available => null,
            null => '正在读取显示能力…',
          };
    return CallbackShortcuts(
      bindings: {
        const SingleActivator(LogicalKeyboardKey.escape): widget.Close,
      },
      child: WorkspaceDialog(
        Title: '虚拟屏',
        IconValue: WorkspaceSymbols.Monitor,
        Width: 520,
        Inline: true,
        Content: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            if (CurrentDisplay != null)
              ListTile(
                contentPadding: EdgeInsets.zero,
                title: Text(switch ((
                  CurrentDisplay.Virtual,
                  CurrentDisplay.Primary,
                )) {
                  (true, true) => '虚拟主显示器',
                  (true, false) => '虚拟屏 ${CurrentDisplay.Id}',
                  (false, true) => '主显示器',
                  (false, false) =>
                    '显示器 ${View.DisplayModes.indexOf(CurrentDisplay) + 1}',
                }),
                subtitle: Text(
                  '当前 · ${CurrentDisplay.Width} × ${CurrentDisplay.Height}'
                  ' · ${CurrentDisplay.Refresh} Hz',
                ),
              ),
            if (Message != null) InlineNotice(Message),
            if (View.QualityFallback.isNotEmpty)
              InlineNotice(View.QualityFallback, Error: true),
            if (_Error case final Error?) InlineNotice(Error, Error: true),
            if (CanCreate) ...[
              const Text('创建后，从窗口顶部切换到新屏幕。'),
              const SizedBox(height: 10),
              Wrap(
                spacing: 8,
                runSpacing: 4,
                children: [
                  for (final Choice in [..._Presets.keys, _Follow, _Custom])
                    ChoiceChip(
                      label: Text(_PresetLabel(Choice)),
                      selected: Choice == _Preset,
                      onSelected: CanEditCreate
                          ? (_) => setState(() => _Preset = Choice)
                          : null,
                    ),
                ],
              ),
              if (_Preset == _Custom)
                Row(
                  children: [
                    Expanded(
                      child: _SizeField(_Width, '宽度（像素）', CanEditCreate),
                    ),
                    const SizedBox(width: 12),
                    Expanded(
                      child: _SizeField(_Height, '高度（像素）', CanEditCreate),
                    ),
                  ],
                ),
              const SizedBox(height: 16),
              Wrap(
                spacing: 24,
                runSpacing: 12,
                children: [
                  if (_Preset != _Custom)
                    _DisplayChoice<bool>(
                      '屏幕方向',
                      const {false: '横屏', true: '竖屏'},
                      _Portrait,
                      CanEditCreate
                          ? (Value) => setState(() => _Portrait = Value)
                          : null,
                    ),
                  _DisplayChoice<int>(
                    '刷新率',
                    const {60: '60 Hz', 30: '30 Hz'},
                    _Refresh,
                    CanEditCreate
                        ? (Value) => setState(() => _Refresh = Value)
                        : null,
                  ),
                ],
              ),
              const SizedBox(height: 18),
              if (ValidSize)
                Text(
                  '$Width × $Height · $_Refresh Hz'
                  '${Tested ? '' : ' · 创建时确认'}',
                )
              else
                const Text('请输入有效的偶数宽高，或选择一个尺寸。'),
              const SizedBox(height: 10),
              FilledButton(
                onPressed: CanEditCreate && ValidSize
                    ? () => _Send('displayCreate', {
                        'width': Width,
                        'height': Height,
                        'refresh': _Refresh,
                      })
                    : null,
                child: const Text('创建虚拟屏'),
              ),
            ],
            if (View.OwnedDisplay > 0) ...[
              const SizedBox(height: 8),
              if (View.OwnedDisplay == View.ActiveDisplay)
                const Text('切换到其他屏幕后即可删除。'),
              OutlinedButton(
                onPressed: Available && View.OwnedDisplay != View.ActiveDisplay
                    ? () => _Send('displayRemove')
                    : null,
                child: const Text('删除本次会话的虚拟屏'),
              ),
            ],
          ],
        ),
        Actions: [
          if (View.ManagedDisplays)
            TextButton(
              onPressed: Available ? () => _Send('displayList') : null,
              child: const Text('刷新显示器'),
            ),
          FilledButton(onPressed: widget.Close, child: const Text('完成')),
        ],
      ),
    );
  }

  Widget _DisplayChoice<T>(
    String Label,
    Map<T, String> Options,
    T Selected,
    ValueChanged<T>? OnChanged,
  ) => Column(
    crossAxisAlignment: CrossAxisAlignment.start,
    children: [
      Text(Label),
      const SizedBox(height: 6),
      if (defaultTargetPlatform == TargetPlatform.windows)
        WinUiSegmentedControl<T>(
          Segments: [
            for (final Option in Options.entries)
              (Value: Option.key, Label: Option.value, Icon: null),
          ],
          Selected: Selected,
          OnChanged: OnChanged,
        )
      else
        Wrap(
          spacing: 8,
          children: [
            for (final Option in Options.entries)
              ChoiceChip(
                label: Text(Option.value),
                selected: Option.key == Selected,
                onSelected: OnChanged == null
                    ? null
                    : (_) => OnChanged(Option.key),
              ),
          ],
        ),
    ],
  );

  Widget _SizeField(
    TextEditingController Controller,
    String Label,
    bool Enabled,
  ) => TextField(
    controller: Controller,
    enabled: Enabled,
    decoration: InputDecoration(labelText: Label),
    keyboardType: TextInputType.number,
    onChanged: (_) => setState(() {}),
  );
}
