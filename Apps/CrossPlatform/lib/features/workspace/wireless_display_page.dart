import 'dart:math' as math;

import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace.dart';
import '../../workspace_controller.dart';
import '../../workspace_widgets.dart';
import 'pairing_code_card.dart';

/// 保留原页面和选中设备，在标题栏按钮下显示移动端接收与配对操作。
class WirelessDisplayFlyout extends StatefulWidget {
  const WirelessDisplayFlyout({
    super.key,
    required this.Model,
    required this.Anchor,
    required this.Receive,
  });
  final WorkspaceController Model;
  final BuildContext Anchor;
  final VoidCallback Receive;

  @override
  State<WirelessDisplayFlyout> createState() => _WirelessDisplayFlyoutState();
}

class _WirelessDisplayFlyoutState extends State<WirelessDisplayFlyout> {
  bool _OthersOpen = true;
  String? _Selected;
  WorkspaceController get _Model => widget.Model;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Animations = !MediaQuery.disableAnimationsOf(Context);
    return LayoutBuilder(
      builder: (Context, Bounds) {
        final Anchor = widget.Anchor.mounted
            ? widget.Anchor.findRenderObject() as RenderBox?
            : null;
        final Point =
            Anchor?.localToGlobal(Anchor.size.bottomRight(Offset.zero)) ??
            Offset(Bounds.maxWidth, 44);
        final Width = math.min(330.0, math.max(0.0, Bounds.maxWidth - 16));
        final Left = (Point.dx + 4 - Width).clamp(
          8.0,
          math.max(8.0, Bounds.maxWidth - Width - 8),
        );
        return Padding(
          padding: EdgeInsets.fromLTRB(Left.toDouble(), Point.dy + 5, 8, 10),
          child: Align(
            alignment: Alignment.topLeft,
            child: Container(
              key: const ValueKey('wireless-display-flyout'),
              width: Width,
              decoration: BoxDecoration(
                borderRadius: BorderRadius.circular(12),
                boxShadow: [
                  BoxShadow(
                    color: T.ShadowColor.withValues(alpha: .16),
                    blurRadius: 26,
                    offset: const Offset(0, 8),
                  ),
                  BoxShadow(
                    color: T.ShadowColor.withValues(alpha: .07),
                    blurRadius: 4,
                    offset: const Offset(0, 1),
                  ),
                ],
              ),
              child: Material(
                color: T.CardBg,
                clipBehavior: Clip.antiAlias,
                shape: RoundedRectangleBorder(
                  borderRadius: BorderRadius.circular(12),
                  side: BorderSide(color: T.ControlStroke),
                ),
                child: AnimatedSize(
                  duration: Animations
                      ? const Duration(milliseconds: 145)
                      : Duration.zero,
                  alignment: Alignment.topCenter,
                  curve: Curves.easeOutCubic,
                  child: SingleChildScrollView(
                    primary: false,
                    child: ListenableBuilder(
                      listenable: _Model,
                      builder: (Context, _) => _Content(Context, T),
                    ),
                  ),
                ),
              ),
            ),
          ),
        );
      },
    );
  }

  Widget _Content(BuildContext Context, FluentTokens T) {
    final View = _Model.View;
    if (View == null || View.Approval != null) {
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (mounted && ModalRoute.of(context)?.isCurrent == true)
          Navigator.pop(context);
      });
      return const SizedBox.shrink();
    }
    final Connected = View.Hosting && View.Ready && View.WirelessDisplay;
    final Peer = View.Session.split(' · ').skip(1).join(' · ').trim();
    final Mobile = View.Devices.where(
      (D) => (D.IsMobile || D.PhoneHost) && (D.Account || D.Trusted),
    ).toList();
    final Online = Mobile.where((D) => D.AccountOnline || D.Nearby).toList();
    final Other = Mobile.where((D) => !D.AccountOnline && !D.Nearby).toList();
    final Ready =
        View.Accepting && !View.InstalledReception && View.VirtualAvailable;
    final Route = View.Network?.RouteMode;
    final Lan =
        Route == 'lan' ||
        (!View.LanPairingRestricted &&
            !(View.Hub['enabled'] == true &&
                const {'relay', 'proxy'}.contains(Route)));
    final Relay =
        Route != 'lan' &&
        View.Hub['enabled'] == true &&
        View.Hub['online'] == true;
    final Pairing = View.PairingCodePending || View.PairingCode.isNotEmpty;
    final Description = Connected
        ? '将窗口拖出主屏边缘，即可移至副屏。'
        : View.Active
        ? '请先结束当前会话，再连接手机或平板。'
        : View.InstalledReception
        ? '请在被控端管理中检查本机接收和虚拟显示器。'
        : !View.Accepting
        ? '开启本机接收后，就能把手机或平板用作电脑的第二块屏幕。'
        : !View.VirtualAvailable
        ? '使用手机或平板扩展桌面前，请检查本机虚拟显示驱动。'
        : '在手机或平板上选择「${View.Machine}」，\n轻点「无线副屏」扩展桌面。';
    final Muted = TextStyle(fontSize: 12.5, height: 1.5, color: T.InkSecondary);
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      mainAxisSize: MainAxisSize.min,
      children: [
        Padding(
          padding: const EdgeInsets.fromLTRB(17, 13, 9, 12),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              Row(
                children: [
                  Expanded(
                    child: Text(
                      '无线副屏',
                      style: TextStyle(
                        fontSize: 16,
                        color: T.Ink,
                        fontWeight: FontWeight.w600,
                      ),
                    ),
                  ),
                  WinUiIconButton(
                    Label: '刷新移动设备',
                    IconValue: WorkspaceSymbols.RefreshCw,
                    IconSize: 16,
                    SizeValue: 28,
                    OnPressed: _Model.Busy('devices')
                        ? null
                        : () => _Model.Run('devices', 'discover'),
                  ),
                ],
              ),
              Padding(
                padding: const EdgeInsets.only(top: 3, right: 9),
                child: Text(Description, style: Muted),
              ),
            ],
          ),
        ),
        Divider(height: 1, color: T.DividerStroke),
        CommandIssue(_Model, 'devices'),
        CommandIssue(_Model, 'code'),
        CommandIssue(_Model, 'displayLayout'),
        if (Connected) ...[
          Padding(
            padding: const EdgeInsets.fromLTRB(16, 12, 12, 12),
            child: Row(
              children: [
                Icon(WorkspaceSymbols.Tablet, color: T.Accent, size: 22),
                const SizedBox(width: 12),
                Expanded(
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      Text(
                        Peer.isEmpty ? '移动设备' : Peer,
                        overflow: TextOverflow.ellipsis,
                        maxLines: 1,
                      ),
                      Text('已扩展到移动设备', style: Muted.copyWith(color: T.Success)),
                    ],
                  ),
                ),
                WinUiButton(
                  Label: '断开副屏',
                  Compact: true,
                  OnPressed: _Model.Busy('session')
                      ? null
                      : () => _Model.Run('session', 'disconnect'),
                ),
              ],
            ),
          ),
          CommandIssue(_Model, 'session'),
        ] else if (Pairing && !View.Active) ...[
          Padding(
            padding: const EdgeInsets.all(16),
            child: View.PairingCode.isNotEmpty
                ? PairingCodeCard(
                    key: ValueKey(View.PairingCode),
                    Value: View.PairingCode,
                    Seconds: View.PairingSeconds,
                    Permanent: View.PairingPermanent,
                    Reusable: View.PairingReusable,
                    AutoApprovesPairing: View.AutoApprovesPairing,
                    Windowed: true,
                    Cancel: _Model.Busy('code')
                        ? null
                        : () => _Model.Run('code', 'cancelCode'),
                  )
                : InlineNotice(
                    '正在申请添加码…',
                    ActionLabel: '取消',
                    Action: () => _Model.Run('code', 'cancelCode'),
                  ),
          ),
        ] else ...[
          Padding(
            padding: const EdgeInsets.fromLTRB(17, 12, 16, 5),
            child: Text(
              '在线设备',
              style: Muted.copyWith(fontSize: 12, fontWeight: FontWeight.w500),
            ),
          ),
          if (Online.isEmpty)
            Padding(
              padding: const EdgeInsets.fromLTRB(17, 5, 16, 12),
              child: Text(
                Mobile.isEmpty ? '登录同一账号或配对后，手机和平板会显示在这里。' : '暂未发现在线的手机或平板',
                style: Muted,
              ),
            )
          else
            for (final Device in Online) _Row(Device, T, View, true),
          if (Other.isNotEmpty) ...[
            InkWell(
              onTap: () => setState(() => _OthersOpen = !_OthersOpen),
              child: Padding(
                padding: const EdgeInsets.fromLTRB(17, 10, 16, 7),
                child: Row(
                  children: [
                    Expanded(
                      child: Text(
                        '其他设备',
                        style: Muted.copyWith(
                          fontSize: 12,
                          fontWeight: FontWeight.w500,
                        ),
                      ),
                    ),
                    AnimatedRotation(
                      turns: _OthersOpen ? 0.25 : 0,
                      duration: MediaQuery.disableAnimationsOf(Context)
                          ? Duration.zero
                          : const Duration(milliseconds: 140),
                      child: Icon(
                        WorkspaceSymbols.ChevronRight,
                        color: T.InkSecondary,
                        size: 15,
                      ),
                    ),
                  ],
                ),
              ),
            ),
            if (_OthersOpen)
              for (final Device in Other) _Row(Device, T, View, false),
          ],
          const SizedBox(height: 8),
        ],
        Divider(height: 1, color: T.DividerStroke),
        if (!View.Active && !Pairing && View.SupportsHosting)
          if (!Ready || !(Lan || Relay))
            _Action(
              T,
              WorkspaceSymbols.Inbox,
              View.InstalledReception ? '打开被控端管理' : '前往本机接收',
              widget.Receive,
            )
          else
            _Action(
              T,
              WorkspaceSymbols.QrCode,
              '配对手机或平板',
              View.CanConnect && !_Model.Busy('code')
                  ? () => _Model.Run('code', 'makeCode', {
                      'public': !Lan,
                      'durationSeconds': 120,
                      'reusable': false,
                    })
                  : null,
            ),
        _Action(
          T,
          WorkspaceSymbols.MonitorCog,
          '布局方向',
          _Model.Busy('displayLayout')
              ? null
              : () async {
                  await _Model.Run('displayLayout', 'displayLayout');
                  if (mounted &&
                      _Model.Issue('displayLayout') == null &&
                      ModalRoute.of(context)?.isCurrent == true)
                    Navigator.pop(context);
                },
        ),
        const SizedBox(height: 5),
      ],
    );
  }

  Widget _Row(
    RemoteDevice Device,
    FluentTokens T,
    WorkspaceSnapshot View,
    bool Online,
  ) {
    final ExpandedRow = _Selected == Device.Id;
    final Hint = View.Active
        ? '请先结束当前会话。'
        : !View.Accepting
        ? '请先在电脑上开启本机接收。'
        : !View.VirtualAvailable
        ? '请先在本机接收中检查虚拟显示驱动。'
        : '在「${Device.Name}」打开 LanRemote，进入「我的设备」。找不到这台电脑时，请先配对或登录同一账号。';
    return Padding(
      padding: const EdgeInsets.symmetric(horizontal: 6),
      child: Material(
        color: ExpandedRow ? T.AccentSubtle : Colors.transparent,
        borderRadius: BorderRadius.circular(7),
        child: InkWell(
          borderRadius: BorderRadius.circular(7),
          onTap: () =>
              setState(() => _Selected = ExpandedRow ? null : Device.Id),
          child: Padding(
            padding: const EdgeInsets.symmetric(horizontal: 11, vertical: 7),
            child: Column(
              children: [
                Row(
                  children: [
                    Container(
                      width: 30,
                      height: 30,
                      alignment: Alignment.center,
                      decoration: BoxDecoration(
                        color: T.SubCard,
                        borderRadius: BorderRadius.circular(8),
                      ),
                      child: OsDeviceIcon(Device.System, SizeValue: 18),
                    ),
                    const SizedBox(width: 10),
                    Expanded(
                      child: Text(
                        Device.Name,
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(fontSize: 14, color: T.Ink),
                      ),
                    ),
                    const SizedBox(width: 6),
                    if (Online)
                      Container(
                        width: 7,
                        height: 7,
                        decoration: BoxDecoration(
                          shape: BoxShape.circle,
                          color: T.Success,
                        ),
                      )
                    else
                      Text(
                        Device.Account ? '同账号' : '已配对',
                        style: TextStyle(fontSize: 11.5, color: T.InkSecondary),
                      ),
                  ],
                ),
                if (ExpandedRow)
                  Padding(
                    padding: const EdgeInsets.only(left: 40, top: 5, bottom: 3),
                    child: Text(
                      Hint,
                      style: TextStyle(
                        color: T.InkSecondary,
                        fontSize: 12,
                        height: 1.5,
                      ),
                    ),
                  ),
              ],
            ),
          ),
        ),
      ),
    );
  }

  Widget _Action(
    FluentTokens T,
    IconData Symbol,
    String Label,
    VoidCallback? Action,
  ) => InkWell(
    onTap: Action,
    child: Padding(
      padding: const EdgeInsets.fromLTRB(18, 11, 16, 10),
      child: Row(
        children: [
          Icon(Symbol, size: 17, color: T.InkSecondary),
          const SizedBox(width: 11),
          Expanded(
            child: Text(
              Label,
              style: TextStyle(
                fontSize: 13,
                color: Action == null ? T.InkTertiary : T.Ink,
              ),
            ),
          ),
          Icon(WorkspaceSymbols.ChevronRight, size: 15, color: T.InkTertiary),
        ],
      ),
    ),
  );
}
