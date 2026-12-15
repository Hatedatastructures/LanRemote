import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import 'winui3_controls.dart';
import 'workspace.dart';
import 'workspace_controller.dart';
import 'workspace_widgets.dart';

class CommandDialog extends StatefulWidget {
  const CommandDialog({
    super.key,
    required this.Title,
    required this.Action,
    required this.FieldsValue,
    required this.Submit,
    this.IconValue = WorkspaceSymbols.SlidersHorizontal,
    this.Description,
    this.SendingAction,
    this.Unavailable,
    this.Width = 430,
    this.WinUiActions = false,
    this.OnClose,
    this.Inline = false,
  });
  final String Title, Action;
  final IconData IconValue;
  final String? Description, SendingAction;
  final Widget Function(VoidCallback Submit) FieldsValue;
  final Future<String?> Function() Submit;
  final String? Unavailable;
  final double Width;
  final bool WinUiActions;
  final VoidCallback? OnClose;
  final bool Inline;

  @override
  State<CommandDialog> createState() => _CommandDialogState();
}

class _CommandDialogState extends State<CommandDialog> {
  final _Notice = GlobalKey();
  bool _Sending = false;
  String? _Error;

  Future<void> _Submit() async {
    if (_Sending || widget.Unavailable != null) return;
    setState(() {
      _Sending = true;
      _Error = null;
    });
    final Error = await widget.Submit();
    if (!mounted) return;
    setState(() {
      _Sending = false;
      _Error = Error;
    });
    if (Error == null) {
      if (widget.OnClose case final Close?) {
        Close();
      } else {
        Navigator.pop(context, true);
      }
    } else {
      WidgetsBinding.instance.addPostFrameCallback((_) {
        final Notice = _Notice.currentContext;
        if (Notice != null) Scrollable.ensureVisible(Notice);
      });
    }
  }

  List<Widget> _Actions(BuildContext Context) {
    final Cancel = _Sending
        ? null
        : widget.OnClose ?? () => Navigator.pop(Context);
    final Confirm = _Sending || widget.Unavailable != null ? null : _Submit;
    final Label = _Sending
        ? widget.SendingAction ?? widget.Action
        : widget.Action;
    if (widget.WinUiActions) {
      final Width = (widget.Width - 8) / 2;
      return [
        SizedBox(
          width: Width,
          child: WinUiButton(Label: Label, Accent: true, OnPressed: Confirm),
        ),
        SizedBox(
          width: Width,
          child: WinUiButton(Label: '取消', OnPressed: Cancel),
        ),
      ];
    }
    return [
      TextButton(onPressed: Cancel, child: const Text('取消')),
      FilledButton(onPressed: Confirm, child: Text(Label)),
    ];
  }

  @override
  Widget build(BuildContext Context) => CallbackShortcuts(
    bindings: {
      const SingleActivator(LogicalKeyboardKey.enter, control: true): _Submit,
      if (widget.OnClose case final Close?)
        const SingleActivator(LogicalKeyboardKey.escape): () {
          if (!_Sending) Close();
        },
    },
    child: PopScope(
      canPop: !_Sending,
      child: WorkspaceDialog(
        Title: widget.Title,
        IconValue: widget.IconValue,
        Description: widget.Description,
        Width: widget.Width,
        Inline: widget.Inline,
        Content: Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            widget.FieldsValue(_Submit),
            if (widget.Unavailable ?? _Error case final Message?)
              Padding(
                padding: const EdgeInsets.only(top: 8),
                child: InlineNotice(Message, key: _Notice, Error: true),
              ),
          ],
        ),
        Actions: _Actions(Context),
      ),
    ),
  );
}

class InfoDialog extends StatelessWidget {
  const InfoDialog(
    this.Title,
    this.Content, {
    super.key,
    this.IconValue = WorkspaceSymbols.Info,
  });
  final String Title;
  final Widget Content;
  final IconData IconValue;

  @override
  Widget build(BuildContext Context) => WorkspaceDialog(
    Title: Title,
    IconValue: IconValue,
    Content: Content,
    Actions: [
      TextButton(
        onPressed: () => Navigator.pop(Context),
        child: const Text('关闭'),
      ),
    ],
  );
}

class AddDeviceDialog extends StatefulWidget {
  const AddDeviceDialog(this.Model, {super.key, this.Device});
  final WorkspaceController Model;
  final RemoteDevice? Device;

  @override
  State<AddDeviceDialog> createState() => _AddDeviceDialogState();
}

class _AddDeviceDialogState extends State<AddDeviceDialog> {
  static final _NumericCode = RegExp(r'^[0-9]{8}$');
  bool _Remote = false;
  String? _PasteError;
  final _Code = TextEditingController();

  @override
  void dispose() {
    _Code.dispose();
    super.dispose();
  }

  Future<String?> _Pair() async {
    final Code = _Code.text.trim();
    if (Code.isEmpty) return '请输入对方生成的完整添加码。';
    final Numeric = _NumericCode.hasMatch(Code);
    if (widget.Model.View?.SupportsHub == false &&
        (Code.startsWith('LR2:') || Numeric)) {
      return '请在被控机的「本机接收」生成局域网添加码。';
    }
    if (Numeric && widget.Model.View?.Hub['enabled'] != true) {
      return '请先启用双方使用的自建中继。';
    }
    final Device = widget.Device;
    if (Device != null &&
        (!Code.startsWith('LR1:') || Code.split(':')[1] != Device.Address)) {
      return '请使用 ${Device.Name} 生成的局域网添加码。';
    }
    if (widget.Model.View?.CanConnect != true) return '请先结束当前请求或会话。';
    return widget.Model.Submit('pair', {'code': Code});
  }

  void _EditCode(String TextValue) {
    final Code = TextValue.trimLeft();
    var Remote = _Remote;
    if (widget.Device == null && widget.Model.View?.SupportsHub != false) {
      if (Code.startsWith('LR1:')) Remote = false;
      if (Code.startsWith('LR2:') || _NumericCode.hasMatch(Code)) Remote = true;
    }
    if (Remote != _Remote || _PasteError != null) {
      setState(() {
        _Remote = Remote;
        _PasteError = null;
      });
    }
  }

  Future<void> _Paste() async {
    try {
      final Code = (await Clipboard.getData(
        Clipboard.kTextPlain,
      ))?.text?.trim();
      if (!mounted) return;
      if (Code == null || Code.isEmpty) {
        setState(() => _PasteError = '剪贴板没有可粘贴的文本。');
        return;
      }
      _Code.value = TextEditingValue(
        text: Code,
        selection: TextSelection.collapsed(offset: Code.length),
      );
      _EditCode(Code);
    } on PlatformException {
      if (mounted) setState(() => _PasteError = '无法读取剪贴板，请手动粘贴。');
    }
  }

  @override
  Widget build(BuildContext Context) => CommandDialog(
    Title: widget.Device == null ? '添加设备' : '配对 ${widget.Device!.Name}',
    IconValue: WorkspaceSymbols.MonitorSmartphone,
    Description: widget.Device == null
        ? '输入或粘贴被控电脑生成的添加码'
        : widget.Device!.Address,
    Action: '核对设备',
    Submit: _Pair,
    FieldsValue: (_) => Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        TextField(
          key: const ValueKey('pair-code'),
          controller: _Code,
          autofocus: true,
          minLines: 2,
          maxLines: 4,
          autocorrect: false,
          enableSuggestions: false,
          onChanged: _EditCode,
          decoration: InputDecoration(
            labelText: '添加码',
            suffixIcon: IconButton(
              tooltip: '粘贴添加码',
              onPressed: _Paste,
              icon: const Icon(WorkspaceSymbols.Clipboard, size: 17),
            ),
          ),
        ),
        const SizedBox(height: 8),
        InlineNotice(
          _Remote ? '已识别异地添加码。两端需配置同一自建服务。' : '请对方在「本机接收」生成添加码。',
          ActionLabel: _Remote && widget.Model.View?.Hub['enabled'] != true
              ? '配置自建服务'
              : null,
          Action: _Remote && widget.Model.View?.Hub['enabled'] != true
              ? () => showDialog<bool>(
                  context: Context,
                  builder: (_) => HubDialog(widget.Model, Enable: true),
                )
              : null,
        ),
        if (_PasteError case final Error?) InlineNotice(Error, Error: true),
      ],
    ),
  );
}

class HubDialog extends StatefulWidget {
  const HubDialog(this.Model, {super.key, this.Enable = false});
  final WorkspaceController Model;
  final bool Enable;

  @override
  State<HubDialog> createState() => _HubDialogState();
}

class _HubDialogState extends State<HubDialog> {
  late final _Hub = widget.Model.View!.Hub;
  late final bool _HasSaved =
      (_Hub['address'] as String? ?? '').isNotEmpty &&
      (_Hub['pin'] as String? ?? '').isNotEmpty;
  late bool _Enabled = widget.Enable || _Hub['enabled'] == true;
  bool _Replacing = false;
  final _ConnectionCode = TextEditingController();
  String? _PasteError;

  @override
  void dispose() {
    _ConnectionCode.dispose();
    super.dispose();
  }

  bool get _ValidCode {
    final Match = RegExp(
      r'^LRH([12]):([0-9.]{7,15}):([0-9]{1,5}):[0-9a-fA-F]{64}(:[0-9a-fA-F]{64})?$',
    ).firstMatch(_ConnectionCode.text.trim());
    if (Match == null || (Match.group(1) == '2') != (Match.group(4) != null)) {
      return false;
    }
    final Parts = Match.group(2)!.split('.');
    final Port = int.tryParse(Match.group(3)!) ?? 0;
    return Port >= 1 &&
        Port <= 65535 &&
        Parts.length == 4 &&
        Parts.every((Part) {
          final Octet = int.tryParse(Part);
          return Octet != null &&
              Part.length <= 3 &&
              Octet >= 0 &&
              Octet <= 255;
        });
  }

  Future<void> _Paste() async {
    String? Code;
    try {
      Code = (await Clipboard.getData(Clipboard.kTextPlain))?.text?.trim();
    } on Exception {
      // An unavailable clipboard uses the same recovery as an empty one.
    }
    if (!mounted) return;
    setState(() {
      if (Code == null || Code.isEmpty) {
        _PasteError = '剪贴板没有文本，请复制服务提供者发来的连接码。';
        return;
      }
      _ConnectionCode.text = Code;
      _PasteError = null;
    });
  }

  Future<String?> _Save() async {
    if (!_HasSaved || (_Enabled && _Replacing)) {
      if (!_ValidCode) return '请重新粘贴完整的连接码。';
      return widget.Model.Submit('joinRelay', {
        'connectionCode': _ConnectionCode.text.trim(),
      });
    }
    if (_Enabled == (_Hub['enabled'] == true)) return null;
    return widget.Model.Submit('hub', {
      'enabled': _Enabled,
      'address': _Hub['address'],
      'port': _Hub['port'],
      'pin': _Hub['pin'],
    });
  }

  @override
  Widget build(BuildContext Context) => CommandDialog(
    Title: '连接中转服务',
    IconValue: WorkspaceSymbols.Globe,
    Action: !_HasSaved || (_Enabled && _Replacing) ? '验证并连接' : '保存',
    SendingAction: '正在验证连接…',
    Submit: _Save,
    FieldsValue: (Submit) => Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        if (_HasSaved)
          SwitchListTile(
            contentPadding: EdgeInsets.zero,
            title: const Text('启用中转服务'),
            subtitle: Text('已保存的服务 · ${_Hub['address']}:${_Hub['port']}'),
            value: _Enabled,
            onChanged: (Value) => setState(() => _Enabled = Value),
          ),
        if (_HasSaved && _Enabled && !_Replacing)
          Align(
            alignment: Alignment.centerLeft,
            child: TextButton(
              onPressed: () => setState(() => _Replacing = true),
              child: const Text('更换中继'),
            ),
          ),
        if (!_HasSaved || (_Enabled && _Replacing)) ...[
          const Text('请向你信任的服务提供者获取这台电脑专用的连接码。'),
          const SizedBox(height: 12),
          TextField(
            controller: _ConnectionCode,
            autofocus: !_HasSaved,
            autocorrect: false,
            enableSuggestions: false,
            obscureText: true,
            decoration: InputDecoration(
              labelText: '服务连接码',
              errorText: _ConnectionCode.text.trim().isNotEmpty && !_ValidCode
                  ? '连接码不完整或格式有误，请重新复制。'
                  : null,
              errorMaxLines: 2,
            ),
            onChanged: (_) => setState(() => _PasteError = null),
            onSubmitted: (_) => Submit(),
          ),
          Align(
            alignment: Alignment.centerLeft,
            child: TextButton.icon(
              onPressed: _Paste,
              icon: const Icon(WorkspaceSymbols.ClipboardPaste),
              label: const Text('粘贴连接码'),
            ),
          ),
          if (_PasteError case final Error?) InlineNotice(Error, Error: true),
        ],
      ],
    ),
  );
}
