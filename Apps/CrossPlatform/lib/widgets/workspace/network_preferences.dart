import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace.dart';
import 'layout_helpers.dart';
import 'notices.dart';

class NetworkPreferences extends StatefulWidget {
  const NetworkPreferences({
    super.key,
    required this.Value,
    required this.OnSave,
  });
  final WorkspaceNetwork Value;
  final Future<String?> Function(Map<String, Object> Changes) OnSave;

  @override
  State<NetworkPreferences> createState() => _NetworkPreferencesState();
}

class _NetworkPreferencesState extends State<NetworkPreferences> {
  static const Routes = {
    'auto': '自动选路',
    'lan': '仅局域网',
    'direct': '直连',
    'relay': '仅中继',
    'proxy': '经代理连接',
  };
  static const Kinds = {
    'none': '不使用代理',
    'http': 'HTTP CONNECT',
    'socks5': 'SOCKS5',
  };
  static const Mappings = {'off': '关闭映射', 'auto': '自动映射', 'manual': '手动映射'};

  WorkspaceNetwork? _Original;
  String? _Route, _Kind, _Mapping, _Error;
  final _Host = TextEditingController(),
      _Port = TextEditingController(),
      _User = TextEditingController(),
      _Password = TextEditingController(),
      _MappedAddress = TextEditingController();
  bool _ClearPassword = false, _Saving = false;

  @override
  void dispose() {
    for (final C in [_Host, _Port, _User, _Password, _MappedAddress]) {
      C.dispose();
    }
    super.dispose();
  }

  void _Edit() {
    final V = widget.Value;
    setState(() {
      _Original = V;
      _Route = V.RouteMode;
      _Kind = V.ProxyKind;
      _Mapping = V.PortMapping;
      _Host.text = V.ProxyHost ?? '';
      _Port.text = V.ProxyPort == null || V.ProxyPort == 0
          ? ''
          : V.ProxyPort.toString();
      _User.text = V.ProxyUser ?? '';
      _MappedAddress.text = V.MappedAddress ?? '';
      _Password.clear();
      _ClearPassword = false;
      _Error = null;
    });
  }

  void _Close() {
    if (_Saving) return;
    _Password.clear();
    setState(() => _Original = null);
  }

  Future<void> _Save() async {
    final Original = _Original;
    if (_Saving || Original == null) return;
    final Changes = <String, Object>{};
    void Change(String KeyValue, Object? Value, Object? Before) {
      if (Value != null && Before != null && Value != Before) {
        Changes[KeyValue] = Value;
      }
    }

    Change('routeMode', _Route, Original.RouteMode);
    Change('proxyKind', _Kind, Original.ProxyKind);
    Change('portMapping', _Mapping, Original.PortMapping);
    if (_Mapping == 'manual' && Original.MappedAddress != null) {
      final Address = _MappedAddress.text.trim();
      if (Address.isEmpty) {
        setState(() => _Error = '请输入路由器的公网 IPv4。');
        return;
      }
      Change('mappedAddress', Address, Original.MappedAddress);
    }
    if (_Route == 'proxy' && _Kind == 'none') {
      setState(() => _Error = '请先选择 HTTP CONNECT 或 SOCKS5 代理。');
      return;
    }
    if (_Kind == 'http' || _Kind == 'socks5') {
      final HostValue = _Host.text.trim(),
          Port = int.tryParse(_Port.text.trim());
      if (Original.ProxyHost != null && HostValue.isEmpty) {
        setState(() => _Error = '请输入代理服务器的主机名或 IP 地址。');
        return;
      }
      if (Original.ProxyPort != null &&
          (Port == null || Port < 1 || Port > 65535)) {
        setState(() => _Error = '代理端口应为 1 至 65535。');
        return;
      }
      final HasPassword =
          !_ClearPassword &&
          (_Password.text.isNotEmpty || Original.ProxyHasPassword == true);
      if (Original.ProxyUser != null && Original.ProxyHasPassword != null) {
        if (HasPassword && _User.text.isEmpty) {
          setState(() => _Error = '使用代理密码时请填写用户名。');
          return;
        }
        if (_Kind == 'socks5' && _User.text.isNotEmpty && !HasPassword) {
          setState(() => _Error = 'SOCKS5 用户认证需要用户名和密码。');
          return;
        }
      }
      Change('proxyHost', HostValue, Original.ProxyHost);
      Change('proxyPort', Port, Original.ProxyPort);
      Change('proxyUser', _User.text, Original.ProxyUser);
      if (_Password.text.isNotEmpty) Changes['proxyPassword'] = _Password.text;
    }
    if (_ClearPassword) Changes['proxyPassword'] = '';
    if (Changes.isEmpty) {
      _Close();
      return;
    }
    setState(() {
      _Saving = true;
      _Error = null;
    });
    final Issue = await widget.OnSave(Changes);
    if (!mounted) return;
    setState(() {
      _Saving = false;
      _Error = Issue;
      if (Issue == null) {
        _Password.clear();
        _Original = null;
      }
    });
  }

  Widget _Select(
    String Label,
    String Value,
    Map<String, String> Options,
    ValueChanged<String> Select,
  ) {
    if (defaultTargetPlatform == TargetPlatform.windows &&
        Options.containsKey(Value)) {
      final T = FluentTokens.FromContext(context);
      final Selector = WinUiSegmentedControl<String>(
        Selected: Value,
        Segments: [
          for (final Option in Options.entries)
            (Value: Option.key, Label: Option.value, Icon: null),
        ],
        OnChanged: _Saving ? null : (Next) => setState(() => Select(Next)),
      );
      return Padding(
        padding: const EdgeInsets.only(bottom: 10),
        child: Wrap(
          crossAxisAlignment: WrapCrossAlignment.center,
          runSpacing: 6,
          children: [
            SizedBox(
              width: 96,
              child: Text(
                Label,
                style: TextStyle(fontSize: 13, color: T.InkSecondary),
              ),
            ),
            Selector,
          ],
        ),
      );
    }
    return Padding(
      padding: const EdgeInsets.only(bottom: 12),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Text(Label, style: Theme.of(context).textTheme.labelLarge),
          const SizedBox(height: 6),
          Wrap(
            spacing: 6,
            runSpacing: 6,
            children: [
              for (final Entry in Options.entries)
                ChoiceChip(
                  label: Text(Entry.value),
                  selected: Entry.key == Value,
                  showCheckmark: false,
                  onSelected: _Saving
                      ? null
                      : (_) => setState(() => Select(Entry.key)),
                ),
              if (!Options.containsKey(Value)) Chip(label: Text(Value)),
            ],
          ),
        ],
      ),
    );
  }

  @override
  Widget build(BuildContext Context) {
    final Original = _Original;
    if (Original == null) {
      final V = widget.Value;
      final Summary = [
        if (V.RouteMode != null) Routes[V.RouteMode] ?? V.RouteMode!,
        if (V.ProxyKind != null) Kinds[V.ProxyKind] ?? V.ProxyKind!,
        if (V.PortMapping != null) Mappings[V.PortMapping] ?? V.PortMapping!,
      ].join(' · ');
      if (defaultTargetPlatform == TargetPlatform.windows) {
        return WinUiSettingsRow(
          IconValue: fluent.FluentIcons.settings,
          Title: '网络偏好',
          Description: Summary,
          Trailing: Icon(
            fluent.FluentIcons.chevron_right,
            size: 11,
            color: FluentTokens.FromContext(Context).InkTertiary,
          ),
          OnTap: _Edit,
        );
      }
      return ListTile(
        contentPadding: EdgeInsets.zero,
        title: const Text('网络偏好'),
        subtitle: Text(Summary),
        trailing: const Icon(Icons.edit_outlined, size: 18),
        onTap: _Edit,
      );
    }
    final Editor = CallbackShortcuts(
      bindings: {
        const SingleActivator(LogicalKeyboardKey.escape): _Close,
        const SingleActivator(LogicalKeyboardKey.enter, control: true): _Save,
      },
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          if (defaultTargetPlatform == TargetPlatform.windows)
            const Padding(
              padding: EdgeInsets.symmetric(vertical: 12),
              child: Text('网络偏好', style: TextStyle(fontSize: 14)),
            )
          else
            const SectionLabel('网络偏好'),
          if (_Route case final Route?)
            _Select('连接路径', Route, Routes, (V) => _Route = V),
          if (_Kind case final Kind?)
            _Select('代理类型', Kind, Kinds, (V) {
              _Kind = V;
              if (V == 'none') _Password.clear();
            }),
          if (_Kind == 'http' || _Kind == 'socks5') ...[
            if (Original.ProxyHost != null)
              TextField(
                controller: _Host,
                enabled: !_Saving,
                textInputAction: TextInputAction.next,
                decoration: const InputDecoration(
                  labelText: '代理服务器',
                  hintText: '主机名或 IP 地址',
                ),
              ),
            if (Original.ProxyPort != null)
              Padding(
                padding: const EdgeInsets.only(top: 10),
                child: TextField(
                  controller: _Port,
                  enabled: !_Saving,
                  keyboardType: TextInputType.number,
                  textInputAction: TextInputAction.next,
                  decoration: const InputDecoration(labelText: '代理端口'),
                ),
              ),
            if (Original.ProxyUser != null)
              Padding(
                padding: const EdgeInsets.only(top: 10),
                child: TextField(
                  controller: _User,
                  enabled: !_Saving,
                  textInputAction: TextInputAction.next,
                  decoration: const InputDecoration(labelText: '代理用户名（可选）'),
                ),
              ),
            if (Original.ProxyHasPassword != null)
              Padding(
                padding: const EdgeInsets.only(top: 10),
                child: TextField(
                  controller: _Password,
                  enabled: !_Saving && !_ClearPassword,
                  obscureText: true,
                  enableSuggestions: false,
                  autocorrect: false,
                  enableIMEPersonalizedLearning: false,
                  decoration: InputDecoration(
                    labelText: '代理密码',
                    helperText: Original.ProxyHasPassword == true
                        ? '留空保留已保存的密码'
                        : null,
                  ),
                ),
              ),
            const SizedBox(height: 12),
          ],
          if (Original.ProxyHasPassword == true)
            CheckboxListTile(
              contentPadding: EdgeInsets.zero,
              title: const Text('清除已保存的代理密码'),
              value: _ClearPassword,
              onChanged: _Saving
                  ? null
                  : (V) => setState(() {
                      _ClearPassword = V == true;
                      if (_ClearPassword) _Password.clear();
                    }),
            ),
          if (_Mapping case final Mapping?)
            _Select('端口映射', Mapping, Mappings, (V) => _Mapping = V),
          if (_Mapping == 'auto' && Original.MappedAddress != null)
            const Text('直连时尝试向支持 PCP 的路由器申请临时 UDP 映射。'),
          if (_Mapping == 'manual' && Original.MappedAddress != null)
            TextField(
              controller: _MappedAddress,
              enabled: !_Saving,
              decoration: const InputDecoration(
                labelText: '路由器公网 IPv4',
                helperText: '在路由器将 UDP 45900–45931 原端口转发到本机。',
                helperMaxLines: 2,
              ),
            ),
          if (_Error case final Error?) InlineNotice(Error, Error: true),
          Padding(
            padding: const EdgeInsets.symmetric(vertical: 6),
            child: Wrap(
              alignment: WrapAlignment.end,
              spacing: 6,
              children: [
                if (defaultTargetPlatform == TargetPlatform.windows) ...[
                  WinUiButton(Label: '取消', OnPressed: _Saving ? null : _Close),
                  WinUiButton(
                    Label: '保存网络偏好',
                    Accent: true,
                    OnPressed: _Saving ? null : _Save,
                  ),
                ] else ...[
                  TextButton(
                    onPressed: _Saving ? null : _Close,
                    child: const Text('取消'),
                  ),
                  FilledButton(
                    onPressed: _Saving ? null : _Save,
                    child: const Text('保存网络偏好'),
                  ),
                ],
              ],
            ),
          ),
        ],
      ),
    );
    return defaultTargetPlatform == TargetPlatform.windows
        ? Padding(
            padding: const EdgeInsets.symmetric(horizontal: 18, vertical: 4),
            child: Editor,
          )
        : Editor;
  }
}
