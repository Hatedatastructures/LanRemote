import 'package:material_ui/material_ui.dart';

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
    return CommandDialog(
      Title: HubEnabled ? '登录服务账号' : '登录账号（局域网离线直连）',
      Description: HubEnabled
          ? '登录同一自建服务账号后，跨设备自动同步在线状态。'
          : '两端输入相同账号密码即可在局域网离线自动发现并直连。',
      Action: '继续',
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
      FieldsValue: (Submit) => Column(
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
}
