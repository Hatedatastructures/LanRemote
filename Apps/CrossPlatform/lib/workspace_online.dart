import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import 'device_visual.dart';
import 'winui3_controls.dart';
import 'workspace_controller.dart';
import 'workspace_dialogs.dart';
import 'workspace_widgets.dart';

class AccountControls extends StatelessWidget {
  const AccountControls(
    this.Model, {
    super.key,
    required this.SignIn,
    required this.Configure,
  });

  final WorkspaceController Model;
  final VoidCallback SignIn, Configure;

  @override
  Widget build(BuildContext Context) {
    final View = Model.View!;
    final Account = View.Account!;
    final User = Account['user'] as String? ?? '';
    final Busy = Account['busy'] == true || Model.Busy('account');
    final Status = Account['status'] as String? ?? '';
    final HubEnabled =
        View.Hub['enabled'] == true && View.Network?.RouteMode != 'lan';
    final Online = Account['online'] == true;
    final Description = Busy
        ? '正在与服务同步'
        : User.isEmpty
        ? (HubEnabled
              ? '登录后，同账号设备局域网免中继直连，公网可经中继/P2P连接'
              : '登录后，同局域网登录相同账号即可离线自动发现并免确认直连')
        : HubEnabled
        ? (Online ? '同账号设备支持局域网离线直连与公网免确认连接' : '同账号局域网自动发现已启用，中继同步中')
        : '同账号局域网离线发现已启用，同一局域网免中继直连';
    if (defaultTargetPlatform == TargetPlatform.windows) {
      final T = FluentTokens.FromContext(Context);
      return Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          WinUiSurface(
            Background: Color.alphaBlend(
              T.Accent.withValues(alpha: 0.045),
              T.CardBg,
            ),
            BorderColor: T.Accent.withValues(alpha: 0.13),
            PaddingValue: const EdgeInsets.symmetric(
              horizontal: 18,
              vertical: 16,
            ),
            Child: Row(
              children: [
                Container(
                  width: 42,
                  height: 42,
                  decoration: BoxDecoration(
                    color: T.CardBg,
                    shape: BoxShape.circle,
                  ),
                  child: Center(
                    child: User.isEmpty
                        ? Icon(
                            fluent.FluentIcons.contact,
                            size: 20,
                            color: T.Accent,
                          )
                        : Text(
                            User.characters.first.toUpperCase(),
                            style: TextStyle(
                              fontSize: 15,
                              fontWeight: FontWeight.w700,
                              color: T.Accent,
                            ),
                          ),
                  ),
                ),
                const SizedBox(width: 14),
                Expanded(
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      Wrap(
                        spacing: 8,
                        runSpacing: 4,
                        crossAxisAlignment: WrapCrossAlignment.center,
                        children: [
                          Text(
                            User.isEmpty ? '未登录' : User,
                            maxLines: 1,
                            overflow: TextOverflow.ellipsis,
                            style: TextStyle(
                              fontSize: 15,
                              fontWeight: FontWeight.w600,
                              color: T.Ink,
                            ),
                          ),
                          if (User.isNotEmpty)
                            WinUiStatusBadge(
                              Label: HubEnabled
                                  ? (Online ? '已同步' : '同步中')
                                  : '局域网直连',
                              Tone: Online || !HubEnabled
                                  ? WinUiBadgeTone.Success
                                  : WinUiBadgeTone.Accent,
                            ),
                        ],
                      ),
                      const SizedBox(height: 4),
                      Text(
                        User.isEmpty && !Busy ? '登录后，自动发现同账号的电脑' : Description,
                        maxLines: 2,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(fontSize: 12, color: T.InkSecondary),
                      ),
                    ],
                  ),
                ),
                const SizedBox(width: 14),
                if (User.isEmpty)
                  ConstrainedBox(
                    constraints: const BoxConstraints(minWidth: 76),
                    child: WinUiButton(
                      Label: '登录',
                      Accent: true,
                      OnPressed: Busy ? null : SignIn,
                    ),
                  )
                else
                  WinUiButton(
                    Label: '退出登录',
                    Danger: true,
                    Compact: true,
                    OnPressed: Busy
                        ? null
                        : () => Model.Run('account', 'accountLogout'),
                  ),
              ],
            ),
          ),
          if (Status.isNotEmpty) ...[
            const SizedBox(height: 8),
            InlineNotice(Status, Error: true),
          ],
          CommandIssue(Model, 'account'),
        ],
      );
    }
    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        DecoratedBox(
          decoration: WorkspacePanel(Context),
          child: ListTile(
            minVerticalPadding: 14,
            leading: const WorkspaceGlyph(
              Icons.person_outline_rounded,
              SizeValue: 42,
            ),
            title: Text(
              User.isEmpty ? '账号' : User,
              style: const TextStyle(fontWeight: FontWeight.w400),
            ),
            subtitle: Text(Description),
            trailing: User.isEmpty
                ? OutlinedButton(
                    onPressed: Busy ? null : SignIn,
                    child: const Text('登录'),
                  )
                : TextButton(
                    onPressed: Busy
                        ? null
                        : () => Model.Run('account', 'accountLogout'),
                    child: const Text('退出登录'),
                  ),
          ),
        ),
        if (Status.isNotEmpty) InlineNotice(Status, Error: true),
        CommandIssue(Model, 'account'),
      ],
    );
  }
}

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

/// 首次使用时按协助方向解释缺少的条件，入口仍调用现有配置和接收流程。
class _AssistanceSetup extends StatelessWidget {
  const _AssistanceSetup({
    required this.HelpOther,
    required this.ServiceReady,
    required this.Action,
  });

  final bool HelpOther;
  final bool ServiceReady;
  final VoidCallback Action;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Compact = MediaQuery.sizeOf(Context).height < 500;
    final Heading = HelpOther ? '连接对方的电脑' : '邀请对方协助';
    final Step = HelpOther
        ? '输入对方的设备 ID 和协助密钥，由对方确认连接。'
        : '将设备 ID 和协助密钥发给对方，每次连接都由你确认。';
    return Column(
      children: [
        if (!Compact)
          SizedBox(
            height: 146,
            width: double.infinity,
            child: Transform.flip(
              flipX: !HelpOther,
              child: const DeviceVisual(Linked: true),
            ),
          ),
        Padding(
          padding: EdgeInsets.symmetric(
            horizontal: 24,
            vertical: Compact ? 18 : 26,
          ),
          child: Column(
            children: [
              Text(
                Heading,
                style: TextStyle(
                  fontSize: 18,
                  fontWeight: FontWeight.w700,
                  color: T.Ink,
                ),
              ),
              const SizedBox(height: 8),
              Text(
                ServiceReady
                    ? '开启本机接收后，可创建协助密钥。'
                    : '双方需使用同一个自建服务，请先核对服务地址和证书指纹。',
                textAlign: TextAlign.center,
                style: TextStyle(
                  fontSize: 13,
                  height: 1.65,
                  color: T.InkSecondary,
                ),
              ),
              Text(
                Step,
                textAlign: TextAlign.center,
                style: TextStyle(
                  fontSize: 13,
                  height: 1.65,
                  color: T.InkSecondary,
                ),
              ),
              const SizedBox(height: 20),
              WinUiButton(
                Label: ServiceReady ? '打开本机接收' : '配置服务',
                Accent: true,
                OnPressed: Action,
              ),
            ],
          ),
        ),
      ],
    );
  }
}

class AssistanceControls extends StatefulWidget {
  const AssistanceControls(
    this.Model, {
    super.key,
    required this.Receive,
    required this.Configure,
  });

  final WorkspaceController Model;
  final VoidCallback Receive, Configure;

  @override
  State<AssistanceControls> createState() => _AssistanceControlsState();
}

class _AssistanceControlsState extends State<AssistanceControls> {
  final _Id = TextEditingController();
  final _Key = TextEditingController();
  final _Invite = TextEditingController();
  bool _HelpOther = false, _Fixed = false, _UseInvite = false;
  bool _CopiedId = false, _CopiedKey = false;

  @override
  void dispose() {
    _Id.dispose();
    _Key.dispose();
    _Invite.dispose();
    super.dispose();
  }

  Future<void> _Enable({bool Rotate = false}) async {
    final Model = widget.Model;
    if (_UseInvite && _Invite.text.trim().isEmpty) {
      Model.Report('assistance', '请填写协助邀请码。');
      return;
    }
    await Model.Run('assistance', 'assistanceStart', {
      'invite': _UseInvite ? _Invite.text.trim() : '',
      'fixed': Rotate || _Fixed,
      'rotate': Rotate,
    });
  }

  Future<void> _CopyText(String Value, bool IsKey) async {
    await Clipboard.setData(ClipboardData(text: Value));
    if (!mounted) return;
    setState(() {
      if (IsKey) {
        _CopiedKey = true;
      } else {
        _CopiedId = true;
      }
    });
  }

  @override
  Widget build(BuildContext Context) {
    final Model = widget.Model;
    final View = Model.View!;
    final Assistance = View.Assistance!;
    final ServiceReady =
        View.Hub['enabled'] == true && View.Network?.RouteMode != 'lan';
    final Pending = Assistance['busy'] == true || Model.Busy('assistance');
    final Enabled = Assistance['enabled'] == true;
    final Fixed = Assistance['fixed'] == true;
    final KeyValue = Assistance['key'] as String? ?? '';
    final Device = Assistance['device'] as String? ?? '';
    final Remaining = Assistance['seconds'] as int? ?? 0;
    final Minutes = Remaining ~/ 60, Seconds = Remaining % 60;
    final Status = Assistance['status'] as String? ?? '';

    if (defaultTargetPlatform == TargetPlatform.windows) {
      final T = FluentTokens.FromContext(Context);
      final NeedReceive = !_HelpOther && !View.Accepting;
      final NeedsSetup = !ServiceReady || NeedReceive;
      final PrimaryCard = WinUiSurface(
        PaddingValue: NeedsSetup ? EdgeInsets.zero : const EdgeInsets.all(22),
        Child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            if (NeedsSetup)
              _AssistanceSetup(
                HelpOther: _HelpOther,
                ServiceReady: ServiceReady,
                Action: ServiceReady ? widget.Receive : widget.Configure,
              )
            else if (_HelpOther) ...[
              Text(
                '连接到需要协助的电脑',
                style: TextStyle(
                  fontSize: 15,
                  fontWeight: FontWeight.w700,
                  color: T.Ink,
                ),
              ),
              const SizedBox(height: 4),
              Text(
                '输入对方分享的设备 ID 和协助密钥，对方在本机确认后即可开始协助。',
                style: TextStyle(fontSize: 12.5, color: T.InkSecondary),
              ),
              const SizedBox(height: 16),
              TextField(
                key: const Key('assistance-device-id'),
                controller: _Id,
                autocorrect: false,
                decoration: const InputDecoration(labelText: '对方设备 ID'),
              ),
              const SizedBox(height: 12),
              TextField(
                key: const Key('assistance-key'),
                controller: _Key,
                obscureText: true,
                autocorrect: false,
                enableSuggestions: false,
                decoration: const InputDecoration(labelText: '协助密钥'),
              ),
              const SizedBox(height: 16),
              Align(
                alignment: Alignment.centerLeft,
                child: WinUiButton(
                  Label: '请求协助连接',
                  Accent: true,
                  OnPressed: !View.CanConnect || Pending
                      ? null
                      : () => Model.Run('assistance', 'assistanceConnect', {
                          'id': _Id.text.trim(),
                          'key': _Key.text.trim(),
                        }),
                ),
              ),
            ] else ...[
              Row(
                children: [
                  Expanded(
                    child: Column(
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        Text(
                          '生成本机协助密钥',
                          style: TextStyle(
                            fontSize: 15,
                            fontWeight: FontWeight.w700,
                            color: T.Ink,
                          ),
                        ),
                        const SizedBox(height: 3),
                        Text(
                          '每次连接都需要本机确认。对方可查看和操作桌面。',
                          style: TextStyle(
                            fontSize: 12.5,
                            color: T.InkSecondary,
                          ),
                        ),
                      ],
                    ),
                  ),
                  if (Enabled)
                    WinUiStatusBadge(
                      Label: Fixed ? '固定密钥生效中' : '剩余 $Minutes 分 $Seconds 秒',
                      Tone: WinUiBadgeTone.Success,
                    ),
                ],
              ),
              const SizedBox(height: 14),
              if (!Enabled) ...[
                WorkspaceSelect<bool>(
                  Label: '密钥方式',
                  Value: _Fixed,
                  Items: const [
                    DropdownMenuItem(value: false, child: Text('一次性密钥')),
                    DropdownMenuItem(value: true, child: Text('固定密钥')),
                  ],
                  OnChanged: Pending
                      ? null
                      : (Value) => setState(() => _Fixed = Value ?? false),
                ),
                const SizedBox(height: 8),
              ],
              if (!Enabled || Fixed)
                CheckboxListTile(
                  dense: true,
                  contentPadding: EdgeInsets.zero,
                  title: const Text('使用协助邀请码'),
                  value: _UseInvite,
                  onChanged: Pending
                      ? null
                      : (Value) => setState(() => _UseInvite = Value ?? false),
                ),
              if (_UseInvite && (!Enabled || Fixed)) ...[
                const SizedBox(height: 4),
                TextField(
                  controller: _Invite,
                  obscureText: true,
                  autocorrect: false,
                  enableSuggestions: false,
                  decoration: const InputDecoration(labelText: '协助邀请码'),
                ),
              ],
              if (KeyValue.isNotEmpty) ...[
                const SizedBox(height: 14),
                Container(
                  padding: const EdgeInsets.all(14),
                  decoration: BoxDecoration(
                    color: T.CardSecondary,
                    borderRadius: BorderRadius.circular(8),
                    border: Border.all(color: T.CardStroke),
                  ),
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    children: [
                      WinUiKeyValueRow(
                        Label: '接收状态',
                        Value: Fixed
                            ? '已开启 · 每次本机确认'
                            : '等待请求 · $Minutes 分 $Seconds 秒',
                        Divider: true,
                      ),
                      WinUiKeyValueRow(
                        Label: '本机设备 ID',
                        Value: Device,
                        Divider: true,
                      ),
                      WinUiKeyValueRow(
                        Label: '协助密钥',
                        Value: KeyValue,
                        Highlight: true,
                      ),
                      const SizedBox(height: 10),
                      Wrap(
                        spacing: 8,
                        runSpacing: 6,
                        children: [
                          WinUiButton(
                            Label: _CopiedId ? '已复制设备 ID' : '复制设备 ID',
                            Compact: true,
                            OnPressed: () => _CopyText(Device, false),
                          ),
                          WinUiButton(
                            Label: _CopiedKey ? '已复制协助密钥' : '复制协助密钥',
                            Accent: true,
                            Compact: true,
                            OnPressed: () => _CopyText(KeyValue, true),
                          ),
                        ],
                      ),
                    ],
                  ),
                ),
              ],
              const SizedBox(height: 16),
              Wrap(
                spacing: 8,
                runSpacing: 8,
                children: [
                  if (!Enabled)
                    WinUiButton(
                      Label: Pending ? '正在开启' : '开启协助',
                      Accent: true,
                      OnPressed: Pending ? null : () => _Enable(),
                    )
                  else ...[
                    WinUiButton(
                      Label: '结束接收协助',
                      Danger: true,
                      OnPressed: Pending
                          ? null
                          : () => Model.Run('assistance', 'assistanceStop'),
                    ),
                    if (Fixed)
                      WinUiButton(
                        Label: '轮换固定密钥',
                        OnPressed: Pending || View.Active
                            ? null
                            : () => _Enable(Rotate: true),
                      ),
                  ],
                ],
              ),
            ],
          ],
        ),
      );

      return Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          WinUiSelectorBar<bool>(
            Selected: _HelpOther,
            OnChanged: (Value) => setState(() => _HelpOther = Value),
            Segments: const [
              (Value: false, Label: '请别人协助', Icon: fluent.FluentIcons.share),
              (Value: true, Label: '协助别人', Icon: fluent.FluentIcons.remote),
            ],
          ),
          const SizedBox(height: 14),
          PrimaryCard,
          if (Status.isNotEmpty) InlineNotice(Status, Error: true),
          CommandIssue(Model, 'assistance'),
        ],
      );
    }

    return Align(
      alignment: Alignment.topLeft,
      child: ConstrainedBox(
        constraints: const BoxConstraints(maxWidth: 600),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            SegmentedButton<bool>(
              segments: const [
                ButtonSegment(value: false, label: Text('请别人协助')),
                ButtonSegment(value: true, label: Text('协助别人')),
              ],
              selected: {_HelpOther},
              onSelectionChanged: (Value) =>
                  setState(() => _HelpOther = Value.single),
            ),
            const SizedBox(height: 18),
            if (!ServiceReady)
              InlineNotice(
                '双方使用同一个自建服务。先核对服务地址和证书指纹。',
                ActionLabel: '配置服务',
                Action: widget.Configure,
              )
            else if (_HelpOther) ...[
              TextField(
                key: const Key('assistance-device-id'),
                controller: _Id,
                autocorrect: false,
                decoration: const InputDecoration(labelText: '对方设备 ID'),
              ),
              const SizedBox(height: 12),
              TextField(
                key: const Key('assistance-key'),
                controller: _Key,
                obscureText: true,
                autocorrect: false,
                enableSuggestions: false,
                decoration: const InputDecoration(labelText: '协助密钥'),
              ),
              const SizedBox(height: 14),
              FilledButton(
                onPressed: !View.CanConnect || Pending
                    ? null
                    : () => Model.Run('assistance', 'assistanceConnect', {
                        'id': _Id.text.trim(),
                        'key': _Key.text.trim(),
                      }),
                child: const Text('请求协助连接'),
              ),
            ] else if (!View.Accepting)
              InlineNotice(
                '开启本机接收后，可创建协助密钥。',
                ActionLabel: '打开本机接收',
                Action: widget.Receive,
              )
            else ...[
              if (!Enabled)
                WorkspaceSelect<bool>(
                  Label: '密钥方式',
                  Value: _Fixed,
                  Items: const [
                    DropdownMenuItem(value: false, child: Text('一次性密钥')),
                    DropdownMenuItem(value: true, child: Text('固定密钥')),
                  ],
                  OnChanged: Pending
                      ? null
                      : (Value) => setState(() => _Fixed = Value ?? false),
                ),
              if (!Enabled || Fixed)
                CheckboxListTile(
                  dense: true,
                  contentPadding: EdgeInsets.zero,
                  title: const Text('使用协助邀请码'),
                  value: _UseInvite,
                  onChanged: Pending
                      ? null
                      : (Value) => setState(() => _UseInvite = Value ?? false),
                ),
              if (_UseInvite && (!Enabled || Fixed))
                TextField(
                  controller: _Invite,
                  obscureText: true,
                  autocorrect: false,
                  enableSuggestions: false,
                  decoration: const InputDecoration(labelText: '协助邀请码'),
                ),
              const SizedBox(height: 10),
              const Text('每次连接都需要本机确认。对方可查看和操作桌面。'),
              if (KeyValue.isNotEmpty) ...[
                const SizedBox(height: 12),
                Fact(
                  '接收状态',
                  Fixed ? '已开启 · 每次本机确认' : '等待请求 · $Minutes 分 $Seconds 秒',
                ),
                const SizedBox(height: 8),
                Wrap(
                  spacing: 8,
                  runSpacing: 8,
                  children: [
                    OutlinedButton.icon(
                      icon: const Icon(Icons.copy_outlined, size: 17),
                      label: const Text('复制设备 ID'),
                      onPressed: () =>
                          Clipboard.setData(ClipboardData(text: Device)),
                    ),
                    FilledButton.tonalIcon(
                      icon: const Icon(Icons.key_outlined, size: 17),
                      label: const Text('复制协助密钥'),
                      onPressed: () =>
                          Clipboard.setData(ClipboardData(text: KeyValue)),
                    ),
                  ],
                ),
              ],
              const SizedBox(height: 12),
              Wrap(
                spacing: 8,
                runSpacing: 8,
                children: [
                  if (!Enabled)
                    FilledButton(
                      onPressed: Pending ? null : () => _Enable(),
                      child: Text(Pending ? '正在开启' : '开启协助'),
                    )
                  else ...[
                    OutlinedButton(
                      onPressed: Pending
                          ? null
                          : () => Model.Run('assistance', 'assistanceStop'),
                      child: const Text('结束接收协助'),
                    ),
                    if (Fixed)
                      TextButton(
                        onPressed: Pending || View.Active
                            ? null
                            : () => _Enable(Rotate: true),
                        child: const Text('轮换固定密钥'),
                      ),
                  ],
                ],
              ),
            ],
            if (Status.isNotEmpty) InlineNotice(Status, Error: true),
            CommandIssue(Model, 'assistance'),
          ],
        ),
      ),
    );
  }
}
