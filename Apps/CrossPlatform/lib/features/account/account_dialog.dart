import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace_controller.dart';
import '../../workspace_dialogs.dart';

class AccountDialog extends StatefulWidget {
  const AccountDialog(this.Model, {super.key});

  final WorkspaceController Model;

  @override
  State<AccountDialog> createState() => _AccountDialogState();
}

class _AccountDialogState extends State<AccountDialog> {
  final _User = TextEditingController();
  final _Password = TextEditingController();
  final _Invite = TextEditingController();
  bool _Register = false;
  bool _ShowPassword = false;

  @override
  void dispose() {
    _User.dispose();
    _Password.dispose();
    _Invite.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) {
    final HubEnabled =
        widget.Model.View?.Hub['enabled'] == true &&
        widget.Model.View?.Network?.RouteMode != 'lan';
    final Windows = defaultTargetPlatform == TargetPlatform.windows;
    final Register = HubEnabled && _Register;
    return CommandDialog(
      Width: Windows ? 350 : 430,
      WinUiActions: Windows,
      Title: !Windows
          ? (HubEnabled ? '登录服务账号' : '登录账号（局域网离线直连）')
          : Register
          ? '注册服务账号'
          : HubEnabled
          ? '登录服务账号'
          : '登录局域网账号',
      Description: !Windows
          ? (HubEnabled
                ? '登录同一自建服务账号后，跨设备自动同步在线状态。'
                : '两端输入相同账号密码即可在局域网离线自动发现并直连。')
          : Register
          ? '使用自建服务管理员提供的邀请码注册。'
          : HubEnabled
          ? '登录后，自动同步同一服务账号下的设备。'
          : '登录后，同账号设备可在局域网内免确认直连。',
      Action: !Windows
          ? '继续'
          : Register
          ? '注册并登录'
          : '登录',
      SendingAction: !Windows
          ? null
          : Register
          ? '正在注册…'
          : '正在登录…',
      Submit: () async {
        final User = _User.text.trim();
        if (User.isEmpty || _Password.text.isEmpty) return '请填写账号和密码。';
        if (HubEnabled && _Register && _Invite.text.trim().isEmpty) {
          return '请填写注册邀请码。';
        }
        final Result = await widget.Model.Submit('accountLogin', {
          'user': User,
          'password': _Password.text,
          'invite': HubEnabled && _Register ? _Invite.text.trim() : '',
        });
        if (mounted && Result == null) _Password.clear();
        return Result;
      },
      FieldsValue: (Submit) => Windows
          ? _WindowsFields(Context, Submit, HubEnabled)
          : Column(
              mainAxisSize: MainAxisSize.min,
              children: [
                TextField(
                  key: const Key('account-user'),
                  controller: _User,
                  autofocus: true,
                  autocorrect: false,
                  decoration: const InputDecoration(labelText: '账号'),
                ),
                const SizedBox(height: 12),
                TextField(
                  key: const Key('account-password'),
                  controller: _Password,
                  obscureText: true,
                  autocorrect: false,
                  enableSuggestions: false,
                  decoration: InputDecoration(
                    labelText: '密码',
                    helperText: HubEnabled
                        ? '12 至 96 个 UTF-8 字节'
                        : '至少 6 个字符；两端输入相同账号密码即可局域网自动发现直连',
                  ),
                  onSubmitted: (_) => Submit(),
                ),
                if (HubEnabled) ...[
                  const SizedBox(height: 8),
                  SwitchListTile(
                    contentPadding: EdgeInsets.zero,
                    title: const Text('使用邀请码注册'),
                    value: _Register,
                    onChanged: (Value) => setState(() => _Register = Value),
                  ),
                  if (_Register)
                    TextField(
                      key: const Key('account-invite'),
                      controller: _Invite,
                      obscureText: true,
                      autocorrect: false,
                      enableSuggestions: false,
                      decoration: const InputDecoration(labelText: '注册邀请码'),
                      onSubmitted: (_) => Submit(),
                    ),
                ],
              ],
            ),
    );
  }

  Widget _WindowsFields(
    BuildContext Context,
    VoidCallback Submit,
    bool HubEnabled,
  ) {
    final T = FluentTokens.FromContext(Context);
    final Register = HubEnabled && _Register;
    Widget Field(
      String Label,
      String Hint,
      TextEditingController Controller,
      String Id,
      IconData IconValue, {
      bool Secret = false,
      bool Last = false,
    }) {
      final Password = Controller == _Password;
      return Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Text(Label, style: TextStyle(fontSize: 13, color: T.Ink)),
          const SizedBox(height: 6),
          TextField(
            key: Key(Id),
            scrollPadding: const EdgeInsets.all(12),
            controller: Controller,
            autofocus: Controller == _User,
            autocorrect: false,
            enableSuggestions: false,
            obscureText: Secret && !(Password && _ShowPassword),
            textInputAction: Last ? TextInputAction.done : TextInputAction.next,
            onSubmitted: Last ? (_) => Submit() : null,
            decoration: InputDecoration(
              hintText: Hint,
              prefixIconConstraints: const BoxConstraints.tightFor(
                width: 38,
                height: 38,
              ),
              prefixIcon: Icon(IconValue, size: 15, color: T.InkSecondary),
              suffixIconConstraints: const BoxConstraints.tightFor(
                width: 38,
                height: 38,
              ),
              suffixIcon: Password
                  ? IconButton(
                      tooltip: _ShowPassword ? '隐藏密码' : '显示密码',
                      onPressed: () =>
                          setState(() => _ShowPassword = !_ShowPassword),
                      icon: Icon(
                        _ShowPassword
                            ? WorkspaceSymbols.EyeOff
                            : WorkspaceSymbols.Eye,
                        size: 16,
                        color: T.InkSecondary,
                      ),
                    )
                  : null,
            ),
          ),
        ],
      );
    }

    return AnimatedSize(
      duration: MediaQuery.disableAnimationsOf(Context)
          ? Duration.zero
          : const Duration(milliseconds: 150),
      curve: Curves.easeOutCubic,
      alignment: Alignment.topCenter,
      child: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Field('账号', '输入账号', _User, 'account-user', WorkspaceSymbols.User),
          const SizedBox(height: 14),
          Field(
            '密码',
            '输入密码',
            _Password,
            'account-password',
            WorkspaceSymbols.LockKeyhole,
            Secret: true,
            Last: !Register,
          ),
          const SizedBox(height: 6),
          Text(
            HubEnabled ? '密码长度为 12 至 96 个 UTF-8 字节' : '密码至少需要 6 个字符',
            style: TextStyle(color: T.InkSecondary, fontSize: 12),
          ),
          if (HubEnabled) ...[
            const SizedBox(height: 10),
            Align(
              alignment: Alignment.centerLeft,
              child: fluent.Checkbox(
                checked: _Register,
                content: const Text('使用邀请码注册'),
                onChanged: (Value) => setState(() => _Register = Value == true),
              ),
            ),
            if (Register) ...[
              const SizedBox(height: 12),
              Field(
                '注册邀请码',
                '输入邀请码',
                _Invite,
                'account-invite',
                WorkspaceSymbols.Ticket,
                Secret: true,
                Last: true,
              ),
            ],
          ],
        ],
      ),
    );
  }
}
