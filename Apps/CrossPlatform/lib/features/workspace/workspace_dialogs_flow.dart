part of 'workspace_shell.dart';

mixin _WorkspaceDialogsFlow on State<WorkspaceScreen> {
  WorkspaceController get _Model;
  int get _Page;
  void _PageTo(int Next);

  bool _DialogOpen = false;
  ({String Panel, int Generation})? _PendingPanel, _VisiblePanel;
  Object? _DismissedNotice;
  Object? _WindowsNotice;
  int _NoticePage = 0;
  Map<String, String>? _LastConnect;

  void _SchedulePanel() {
    if (_PendingPanel == null || _DialogOpen) return;
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (!mounted || _DialogOpen || _PendingPanel == null) return;
      final Lifecycle = WidgetsBinding.instance.lifecycleState;
      if (Lifecycle == AppLifecycleState.paused ||
          Lifecycle == AppLifecycleState.hidden) {
        return;
      }
      final Request = _PendingPanel!;
      _PendingPanel = null;
      final View = _Model.View!;
      if (!View.Ready || View.Generation != Request.Generation) return;
      if (Request.Panel == 'files') {
        _OpenFiles();
      } else if (!View.Hosting) {
        _Dialog(
          (_) => QualityDialog(
            _Model,
            View.SessionQuality,
            SessionGeneration: View.Generation,
          ),
          Panel: 'quality',
        );
      }
    });
  }

  Future<void> _Dialog(
    WidgetBuilder Builder, {
    String Area = 'dialog',
    String? Panel,
    bool AllowHostControl = false,
    bool Flyout = false,
  }) async {
    if (_DialogOpen || !mounted) return;
    _DialogOpen = true;
    if (Panel != null) {
      _VisiblePanel = (Panel: Panel, Generation: _Model.View!.Generation);
    }
    bool Engaged = false;
    try {
      if (!AllowHostControl || _Model.View?.Hosting != true) {
        await _Model.Bridge.Command('localDialog', {'engaged': true});
        Engaged = true;
      }
      if (!mounted) return;
      if (Flyout) {
        await showGeneralDialog<void>(
          context: context,
          barrierDismissible: true,
          barrierLabel: '关闭无线副屏',
          barrierColor: Colors.transparent,
          transitionDuration: MediaQuery.disableAnimationsOf(context)
              ? Duration.zero
              : const Duration(milliseconds: 145),
          pageBuilder: (Context, _, _) => Builder(Context),
          transitionBuilder: (Context, AnimationValue, _, Child) {
            final Curve = AnimationValue.drive(
              CurveTween(curve: Curves.easeOutCubic),
            );
            return FadeTransition(
              opacity: Curve,
              child: SlideTransition(
                position: Tween(
                  begin: const Offset(0, -.012),
                  end: Offset.zero,
                ).animate(Curve),
                child: Child,
              ),
            );
          },
        );
      } else {
        await showDialog<bool>(
          context: context,
          barrierColor: MediaQuery.highContrastOf(context)
              ? null
              : Theme.of(context).brightness == Brightness.dark
              ? const Color(0x9c080a12)
              : const Color(0x661c2033),
          builder: (Context) => Builder(Context),
          barrierLabel: '关闭对话框',
        );
      }
    } on Exception catch (Error) {
      _Model.Report(Area, CommandMessage(Error));
    } finally {
      if (Engaged) {
        try {
          await _Model.Bridge.Command('localDialog', {'engaged': false});
        } on Exception catch (Error) {
          _Model.Report(Area, CommandMessage(Error));
        }
      }
      _VisiblePanel = null;
      _DialogOpen = false;
      if (mounted && _PendingPanel != null) {
        setState(() {});
        _SchedulePanel();
      }
    }
  }

  void _OpenFiles() {
    final View = _Model.View!;
    _Dialog((_) => FileTransferDialog(_Model, View.Generation), Panel: 'files');
  }

  void _Add([RemoteDevice? Device]) {
    _LastConnect = null;
    _Dialog((_) => AddDeviceDialog(_Model, Device: Device), Area: 'devices');
  }

  Future<void> _SignInToDevices() async {
    await _Dialog((_) => AccountDialog(_Model), Area: 'account');
  }

  void _Manage(RemoteDevice Device, String Action) {
    final Scope = 'device-${Device.Id}';
    final Data = {'id': Device.Id};
    switch (Action) {
      case 'connect':
        if (!_Model.View!.CanConnect) return;
        final DirectPhoneHost =
            Device.PhoneHost &&
            Device.Nearby &&
            (Device.Account || Device.LanShare || Device.TrustedLanDirect);
        if (!Device.Trusted &&
            !Device.Account &&
            !(Device.TrustedLanDirect && Device.Nearby) &&
            !DirectPhoneHost) {
          _Add(Device);
          return;
        }
        if (Device.PhoneHost) Data['phoneDisplayName'] = Device.Name;
        _LastConnect = Data;
        _Model.Run(Scope, 'connect', Data);
      case 'pin':
        _Model.Run(Scope, 'pin', {...Data, 'enabled': !Device.Pinned});
      case 'details':
        final Time = Device.LastConnected > 0
            ? DateTime.fromMillisecondsSinceEpoch(Device.LastConnected * 1000)
            : null;
        _Dialog(
          (_) => InfoDialog(
            Device.Name,
            Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              mainAxisSize: MainAxisSize.min,
              children: [
                Fact('系统', Device.System),
                if (Device.Address.isNotEmpty) Fact('连接地址', Device.Address),
                if (Device.Account) Fact('账号状态', Device.Availability),
                if (Device.Trusted || Device.Account) ...[
                  if (Device.Trusted && _Model.View!.SupportsHosting)
                    Fact('访问本机', Device.Direct ? '允许直接连接' : '每次确认'),
                  Fact(
                    '上次连接',
                    Time == null
                        ? '尚未连接'
                        : '${Time.year}年${Time.month}月${Time.day}日',
                  ),
                  Fact('设备证书指纹', Device.Id),
                ],
              ],
            ),
          ),
          Area: Scope,
          AllowHostControl: true,
        );
      case 'rename' || 'address':
        final Rename = Action == 'rename';
        var Value = Rename ? Device.Name : Device.Address;
        _Dialog(
          (_) => CommandDialog(
            Title: Rename ? '设备备注' : '通过 IPv4 连接',
            Action: Rename ? '保存' : '连接',
            FieldsValue: (Submit) => TextFormField(
              initialValue: Value,
              autofocus: true,
              decoration: InputDecoration(labelText: Rename ? '名称' : '远端 IPv4'),
              onChanged: (TextValue) => Value = TextValue,
              onFieldSubmitted: (_) => Submit(),
            ),
            Submit: () async {
              if (!Rename && Value.trim().isEmpty) return '请输入对方的局域网 IPv4。';
              final Args = {
                ...Data,
                (Rename ? 'name' : 'address'): Value.trim(),
              };
              if (!Rename) _LastConnect = Args;
              return _Model.Submit(Rename ? 'rename' : 'connect', Args);
            },
          ),
          Area: Scope,
          AllowHostControl: Rename,
        );
      case 'direct' || 'revoke':
        final Revoke = Action == 'revoke';
        if (!Revoke && Device.Direct) {
          _Model.Run(Scope, 'direct', {...Data, 'enabled': false});
          return;
        }
        _Dialog(
          (_) => CommandDialog(
            Title: Revoke ? '撤销 ${Device.Name} 的信任？' : '允许直接访问本机？',
            Action: Revoke ? '撤销' : '允许',
            FieldsValue: (_) => Text(
              Revoke
                  ? '当前连接会结束，下次连接需要重新配对。'
                  : '开启接收时，${Device.Name} 可以直接远控本机。你可以随时撤销。',
            ),
            Submit: () =>
                _Model.Submit(Action, {...Data, if (!Revoke) 'enabled': true}),
          ),
          Area: Scope,
        );
      case 'accountRemove':
        _Dialog(
          (_) => CommandDialog(
            Title: '从账号移出设备？',
            Action: '移出',
            FieldsValue: (_) =>
                Text('将结束 ${Device.Name} 的账号会话。再次使用账号连接时，需在该设备重新登录。'),
            Submit: () => _Model.Submit('accountRemove', Data),
          ),
          Area: Scope,
        );
    }
  }

  void _ShowDiagnostics() => _Dialog(
    (_) => InfoDialog(
      '连接诊断',
      ListenableBuilder(
        listenable: _Model,
        builder: (_, _) {
          final Current = _Model.View!;
          return Column(
            mainAxisSize: MainAxisSize.min,
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              Fact('本机', Current.Machine),
              Fact('局域网接口', Current.Interface),
              Fact('会话阶段', Current.Phase),
              Fact('会话代次', Current.Generation.toString()),
              Fact('状态代码', Current.ErrorCode ?? ''),
              Fact('服务消息', Current.Status),
            ],
          );
        },
      ),
    ),
    Area: 'settings',
  );

  Object _NoticeIdentity(WorkspaceSnapshot View) =>
      (View.ErrorCode, View.Status, View.PairedDevice, View.Generation);

  Widget _Feedback(WorkspaceSnapshot View) {
    final Code = View.ErrorCode;
    final Name = View.PairedDevice;
    final Identity = _NoticeIdentity(View);
    final Windows = defaultTargetPlatform == TargetPlatform.windows;
    if (Identity == _DismissedNotice ||
        View.Approval != null ||
        (Windows && _NoticePage != _Page && !View.Active)) {
      return const SizedBox.shrink();
    }
    final Fallback = switch (Code) {
      'paired' => Name == null || Name.isEmpty ? '设备已配对。' : '$Name 已配对。',
      'pairing-confirmation' when !View.Adding =>
        Name == null || Name.isEmpty ? '请在对方设备上确认配对。' : '等待 $Name 确认配对。',
      'pairing-expired' => '添加码已过期，请对方生成新码。',
      'pairing-replayed' => '添加码已使用。已配对设备可直接连接，再次配对请使用新码。',
      'pairing-cancelled' => '已取消配对请求。',
      'peer-offline' => '对方已离线。请对方开启接收，待服务注册后重试。',
      'authorization' => '请求未获批准。请对方核对请求后重试。',
      'trust' => '设备身份未通过验证。请与对方核对设备并重新配对。',
      'desktop' => '对方桌面暂不可用。请对方解锁电脑并开启接收。',
      'peer-unavailable' => '被控端暂时无法准备画面。请确认对方已解锁并开启接收，然后重试。',
      'media' => '画面连接中断。请确认对端桌面仍可用，再重试。',
      'network' => '无法连接对方。请检查网络和接收开关后重试。',
      'operation' => Windows ? '操作未完成。' : '操作未完成，可在「设置」查看连接诊断。',
      null when !View.SupportsEvents && View.Status.isNotEmpty => View.Status,
      _ => null,
    };
    if (Fallback == null) return const SizedBox.shrink();
    final Failed =
        Code != null &&
        !const {
          'paired',
          'pairing-confirmation',
          'pairing-cancelled',
        }.contains(Code);
    final ProductStatus = View.Status.split('详情 ').first.trim();
    final Message =
        (Failed || Code == 'pairing-cancelled') &&
            RegExp(r'[\u3400-\u9fff]').hasMatch(ProductStatus)
        ? ProductStatus
        : Fallback;
    final Matches = View.Devices.where(
      (D) => D.Trusted && (D.Id == Name || D.Name == Name),
    );
    final Paired = Code == 'paired' && Matches.length == 1
        ? Matches.first
        : null;
    final LastConnect = _LastConnect;
    String? ActionLabel;
    VoidCallback? Action;
    if (View.CanConnect) {
      if (Paired != null) {
        ActionLabel = '连接';
        Action = () => _Manage(Paired, 'connect');
      } else if (Code == 'pairing-expired' || Code == 'pairing-replayed') {
        ActionLabel = '输入新码';
        Action = () => _Add();
      } else if (Code == 'trust') {
        ActionLabel = '重新配对';
        Action = () => _Add();
      } else if (Failed &&
          LastConnect != null &&
          View.Devices.any(
            (D) =>
                (D.Trusted || D.Account || (D.TrustedLanDirect && D.Nearby)) &&
                D.Id == LastConnect['id'],
          )) {
        ActionLabel = '重试';
        Action = () =>
            _Model.Run('device-${LastConnect['id']}', 'connect', LastConnect);
      } else if (Code == 'peer-offline' && View.SupportsHub) {
        ActionLabel = '查看服务设置';
        Action = Windows
            ? () => _Dialog((_) => HubDialog(_Model), Area: 'settings')
            : () => _PageTo(2);
      } else if (Code == 'network' || Code == 'authorization') {
        ActionLabel = '重新添加';
        Action = () => _Add();
      }
    }
    if (Windows && Code == 'operation' && Action == null) {
      ActionLabel = '查看诊断';
      Action = _ShowDiagnostics;
    }
    return InlineNotice(
      Message,
      Error: Failed,
      IconValue: Code == 'paired'
          ? WorkspaceSymbols.CircleCheck
          : WorkspaceSymbols.Info,
      ActionLabel: ActionLabel,
      Action: Action,
      Dismiss: () => setState(() => _DismissedNotice = Identity),
    );
  }
}
