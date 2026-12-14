import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace.dart';
import '../../workspace_controller.dart';
import '../../workspace_pages.dart';
import '../../workspace_widgets.dart';

enum WorkbenchDirectoryFilter { All, Online, Lan, Pinned }

List<RemoteDevice> FilterDesktopDevices(
  List<RemoteDevice> Devices,
  String Query,
) => Query.isEmpty
    ? Devices
    : Devices.where(
        (Device) => '${Device.Name} ${Device.Address} ${Device.System}'
            .toLowerCase()
            .contains(Query),
      ).toList(growable: false);

/// 搜索与快捷列表只收录可控电脑。移动主控在接收页管理。
class WindowsDeviceEntries extends StatelessWidget {
  const WindowsDeviceEntries({
    super.key,
    required this.Devices,
    required this.Search,
    required this.FocusValue,
    required this.SelectedId,
    required this.ShowAll,
    required this.Select,
    required this.ShowDirectory,
  });

  final List<RemoteDevice> Devices;
  final TextEditingController Search;
  final FocusNode FocusValue;
  final String? SelectedId;
  final bool ShowAll;
  final ValueChanged<RemoteDevice> Select;
  final VoidCallback ShowDirectory;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Desktops = Devices;
    return ValueListenableBuilder<TextEditingValue>(
      valueListenable: Search,
      builder: (Context, Value, _) {
        final Query = Value.text.trim().toLowerCase();
        final Filtered = FilterDesktopDevices(Desktops, Query);
        final Selected = SelectedId == null || ShowAll
            ? null
            : Query.isEmpty
            ? Filtered.where((Device) => Device.Id == SelectedId).firstOrNull ??
                  Filtered.firstOrNull
            : Filtered.length == 1
            ? Filtered.single
            : null;
        return Padding(
          padding: const EdgeInsets.fromLTRB(6, 6, 0, 8),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              Flexible(
                child: ConstrainedBox(
                  constraints: BoxConstraints(
                    maxHeight: Filtered.length * 38.0,
                  ),
                  child: ListView.builder(
                    primary: false,
                    padding: EdgeInsets.zero,
                    itemCount: Filtered.length,
                    itemExtent: 38,
                    itemBuilder: (Context, Index) {
                      final Device = Filtered[Index];
                      return _RailDeviceItem(
                        T,
                        KeyValue: ValueKey('device-row-${Device.Id}'),
                        Label: Device.Name,
                        System: Device.System,
                        Description: Device.Availability,
                        Selected: Selected?.Id == Device.Id,
                        Online: Device.Nearby || Device.AccountOnline,
                        Pinned: Device.Pinned,
                        Open: () => Select(Device),
                      );
                    },
                  ),
                ),
              ),
              _RailDeviceItem(
                T,
                KeyValue: const ValueKey('all-devices'),
                Label: '全部设备',
                IsAll: true,
                Selected: ShowAll || (SelectedId != null && Selected == null),
                Open: ShowDirectory,
              ),
            ],
          ),
        );
      },
    );
  }

  Widget _RailDeviceItem(
    FluentTokens T, {
    Key? KeyValue,
    required String Label,
    String System = '',
    String? Description,
    bool IsAll = false,
    required bool Selected,
    bool Online = false,
    bool Pinned = false,
    required VoidCallback Open,
  }) {
    final Name = Description == null ? Label : '$Label，$Description';
    return Padding(
      key: KeyValue,
      padding: const EdgeInsets.only(bottom: 2),
      child: Semantics(
        button: true,
        selected: Selected,
        label: Name,
        onTap: Open,
        excludeSemantics: true,
        child: Tooltip(
          message: Name,
          excludeFromSemantics: true,
          child: fluent.HoverButton(
            semanticLabel: Name,
            onPressed: Open,
            builder: (Context, States) {
              final Bg = States.isPressed
                  ? T.SubtlePressed
                  : Selected
                  ? T.Accent.withValues(alpha: 0.10)
                  : States.isHovered
                  ? T.SubtleHover
                  : Colors.transparent;
              return AnimatedContainer(
                duration: const Duration(milliseconds: 90),
                height: 36,
                decoration: BoxDecoration(
                  color: Bg,
                  borderRadius: BorderRadius.circular(8),
                ),
                child: Stack(
                  alignment: Alignment.centerLeft,
                  children: [
                    if (Selected)
                      Positioned(
                        left: 0,
                        top: 9,
                        bottom: 9,
                        child: Container(
                          width: 3,
                          decoration: BoxDecoration(
                            color: T.Accent,
                            borderRadius: BorderRadius.circular(2),
                          ),
                        ),
                      ),
                    Padding(
                      padding: const EdgeInsets.symmetric(horizontal: 10),
                      child: Row(
                        children: [
                          if (IsAll) ...[
                            const SizedBox(width: 11),
                            FluentLineIcon(
                              FluentLineGlyph.AllDevices,
                              SizeValue: 15,
                              Active: Selected,
                            ),
                            const SizedBox(width: 10),
                          ] else ...[
                            Container(
                              width: 6,
                              height: 6,
                              margin: const EdgeInsets.only(right: 6),
                              decoration: BoxDecoration(
                                shape: BoxShape.circle,
                                color: Online
                                    ? T.Success
                                    : T.InkTertiary.withValues(alpha: 0.45),
                              ),
                            ),
                            OsDeviceIcon(System, SizeValue: 15),
                            const SizedBox(width: 9),
                          ],
                          Expanded(
                            child: Text(
                              Label,
                              maxLines: 1,
                              overflow: TextOverflow.ellipsis,
                              style: TextStyle(
                                fontSize: 13,
                                color: Selected ? T.Accent : T.Ink,
                                fontWeight: Selected
                                    ? FontWeight.w600
                                    : FontWeight.w400,
                              ),
                            ),
                          ),
                          if (Pinned) ...[
                            const SizedBox(width: 4),
                            Icon(
                              fluent.FluentIcons.pinned,
                              size: 10,
                              color: T.InkTertiary,
                            ),
                          ],
                        ],
                      ),
                    ),
                  ],
                ),
              );
            },
          ),
        ),
      ),
    );
  }
}

class WorkbenchSignInButton extends StatelessWidget {
  const WorkbenchSignInButton({super.key, required this.OnPressed});

  final VoidCallback? OnPressed;

  @override
  Widget build(BuildContext Context) => WinUiButton(
    Label: '登录查看同账号设备',
    Hyperlink: true,
    Compact: true,
    OnPressed: OnPressed,
  );
}

class WorkbenchAddDeviceButton extends StatelessWidget {
  const WorkbenchAddDeviceButton({
    super.key,
    required this.View,
    required this.Add,
    this.Accent = true,
    this.Compact = false,
  });

  final WorkspaceSnapshot View;
  final VoidCallback Add;
  final bool Accent;
  final bool Compact;

  @override
  Widget build(BuildContext Context) => WinUiButton(
    Label: '添加设备',
    Accent: Accent,
    Compact: Compact,
    OnPressed: View.CanConnect ? Add : null,
    Child: const Row(
      mainAxisSize: MainAxisSize.min,
      children: [
        Icon(fluent.FluentIcons.add, size: 13),
        SizedBox(width: 8),
        Text('添加设备'),
      ],
    ),
  );
}

class LocalHostStrip extends StatelessWidget {
  const LocalHostStrip({
    super.key,
    required this.View,
    required this.Receive,
  });

  final WorkspaceSnapshot View;
  final VoidCallback Receive;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return WinUiSurface(
      PaddingValue: const EdgeInsets.symmetric(horizontal: 18, vertical: 15),
      Child: LayoutBuilder(
        builder: (Context, Bounds) {
          final Small =
              Bounds.maxWidth <
              368 * MediaQuery.textScalerOf(Context).scale(1);
          return Row(
            children: [
              if (!Small) ...[
                Icon(
                  fluent.FluentIcons.this_p_c,
                  size: 22,
                  color: T.InkSecondary,
                ),
                const SizedBox(width: 14),
              ],
              Expanded(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Text(
                      '本机 · ${View.Machine}',
                      maxLines: 1,
                      overflow: TextOverflow.ellipsis,
                      style: TextStyle(
                        fontSize: 14,
                        fontWeight: FontWeight.w600,
                        color: T.Ink,
                      ),
                    ),
                    const SizedBox(height: 4),
                    WinUiStatusBadge(
                      Label: View.Accepting ? '接收已开启' : '未开启接收',
                      Active: View.Accepting,
                    ),
                  ],
                ),
              ),
              const SizedBox(width: 8),
              if (Small)
                WinUiIconButton(
                  Label: '管理本机接收',
                  IconValue: fluent.FluentIcons.chevron_right,
                  OnPressed: Receive,
                )
              else
                WinUiButton(
                  Label: '管理本机接收',
                  Subtle: true,
                  Compact: true,
                  OnPressed: Receive,
                  Child: Row(
                    mainAxisSize: MainAxisSize.min,
                    children: [
                      const Text('管理本机接收'),
                      const SizedBox(width: 10),
                      Icon(
                        fluent.FluentIcons.chevron_right,
                        size: 10,
                        color: T.InkSecondary,
                      ),
                    ],
                  ),
                ),
            ],
          );
        },
      ),
    );
  }
}

class DeviceConnectButton extends StatelessWidget {
  const DeviceConnectButton({
    super.key,
    required this.Model,
    required this.View,
    required this.Device,
    required this.Manage,
  });

  final WorkspaceController Model;
  final WorkspaceSnapshot View;
  final RemoteDevice Device;
  final DeviceAction Manage;

  @override
  Widget build(BuildContext Context) {
    final DirectPhoneHost =
        Device.PhoneHost &&
        Device.Nearby &&
        (Device.Account || Device.LanShare || Device.TrustedLanDirect);
    final Paired =
        Device.Trusted ||
        Device.Account ||
        (Device.TrustedLanDirect && Device.Nearby) ||
        DirectPhoneHost;
    final CanConnect =
        View.CanConnect &&
        !Model.Busy('device-${Device.Id}') &&
        (!Device.Account || Device.CanOpen);
    final Label = Paired ? '连接' : '配对';
    return WinUiButton(
      Label: Label,
      Accent: Paired,
      Compact: true,
      OnPressed: CanConnect ? () => Manage(Device, 'connect') : null,
    );
  }
}

class DeviceActionMenu extends StatelessWidget {
  const DeviceActionMenu({
    super.key,
    required this.View,
    required this.Device,
    required this.Manage,
  });

  final WorkspaceSnapshot View;
  final RemoteDevice Device;
  final DeviceAction Manage;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return PopupMenuButton<String>(
      tooltip: '管理 ${Device.Name}',
      icon: Icon(fluent.FluentIcons.more, size: 15, color: T.InkSecondary),
      style: IconButton.styleFrom(
        minimumSize: const Size(32, 32),
        padding: EdgeInsets.zero,
        tapTargetSize: MaterialTapTargetSize.shrinkWrap,
      ),
      onSelected: (Action) => Manage(Device, Action),
      itemBuilder: (_) => [
        const PopupMenuItem(value: 'details', child: Text('设备详情')),
        if (Device.Trusted || Device.Account) ...[
          if (View.SupportsDevicePreferences) ...[
            const PopupMenuItem(value: 'rename', child: Text('编辑备注')),
            PopupMenuItem(
              value: 'pin',
              child: Text(Device.Pinned ? '取消置顶' : '置顶'),
            ),
          ],
          if (View.SupportsHosting && Device.Trusted)
            PopupMenuItem(
              value: 'direct',
              child: Text(Device.Direct ? '恢复逐次确认' : '允许直接访问本机'),
            ),
          if (Device.Trusted && !Device.Hub)
            const PopupMenuItem(value: 'address', child: Text('手动 IPv4')),
          if (Device.Trusted)
            const PopupMenuItem(value: 'revoke', child: Text('撤销信任')),
          if (Device.Account)
            const PopupMenuItem(value: 'accountRemove', child: Text('移出账号')),
        ],
      ],
    );
  }
}

class DeviceDirectoryView extends StatelessWidget {
  const DeviceDirectoryView({
    super.key,
    required this.Model,
    required this.View,
    required this.Devices,
    required this.Filter,
    required this.OnFilterChanged,
    required this.Select,
    required this.Manage,
    this.SignIn,
  });

  final WorkspaceController Model;
  final WorkspaceSnapshot View;
  final List<RemoteDevice> Devices;
  final WorkbenchDirectoryFilter Filter;
  final ValueChanged<WorkbenchDirectoryFilter> OnFilterChanged;
  final ValueChanged<RemoteDevice> Select;
  final DeviceAction Manage;
  final VoidCallback? SignIn;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Filtered = Devices.where(
      (Device) => switch (Filter) {
        WorkbenchDirectoryFilter.All => true,
        WorkbenchDirectoryFilter.Online =>
          Device.Nearby || Device.AccountOnline,
        WorkbenchDirectoryFilter.Lan => Device.Nearby,
        WorkbenchDirectoryFilter.Pinned => Device.Pinned,
      },
    ).toList();
    final OnlineCount = Devices.where(
      (Device) => Device.Nearby || Device.AccountOnline,
    ).length;

    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        Row(
          crossAxisAlignment: CrossAxisAlignment.end,
          children: [
            Expanded(
              child: WinUiSelectorBar<WorkbenchDirectoryFilter>(
                Selected: Filter,
                OnChanged: OnFilterChanged,
                ShowDivider: false,
                Segments: [
                  (
                    Value: WorkbenchDirectoryFilter.All,
                    Label: '全部 (${Devices.length})',
                    Icon: null,
                  ),
                  (
                    Value: WorkbenchDirectoryFilter.Online,
                    Label: '在线 ($OnlineCount)',
                    Icon: null,
                  ),
                  (
                    Value: WorkbenchDirectoryFilter.Lan,
                    Label: '局域网',
                    Icon: null,
                  ),
                  (
                    Value: WorkbenchDirectoryFilter.Pinned,
                    Label: '已置顶',
                    Icon: null,
                  ),
                ],
              ),
            ),
            if (SignIn != null) WorkbenchSignInButton(OnPressed: SignIn),
          ],
        ),
        Container(height: 1, color: T.DividerStroke),
        const SizedBox(height: 12),
        if (Filtered.isEmpty)
          WinUiSurface(
            Elevated: false,
            PaddingValue: const EdgeInsets.all(18),
            Child: Row(
              children: [
                Expanded(
                  child: Text(
                    '当前筛选条件下没有电脑。',
                    style: TextStyle(color: T.InkSecondary),
                  ),
                ),
                WinUiButton(
                  Label: '显示全部',
                  Compact: true,
                  OnPressed: () => OnFilterChanged(WorkbenchDirectoryFilter.All),
                ),
              ],
            ),
          )
        else
          WinUiSurface(
            Elevated: false,
            Child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                for (var I = 0; I < Filtered.length; I++) ...[
                  if (I > 0) Container(height: 1, color: T.DividerStroke),
                  Padding(
                    padding: const EdgeInsets.symmetric(
                      horizontal: 10,
                      vertical: 4,
                    ),
                    child: Row(
                      children: [
                        Expanded(
                          child: ListTile(
                            dense: true,
                            shape: RoundedRectangleBorder(
                              borderRadius: BorderRadius.circular(6),
                            ),
                            horizontalTitleGap: 12,
                            leading: OsDeviceIcon(
                              Filtered[I].System,
                              SizeValue: 20,
                            ),
                            title: Row(
                              children: [
                                Flexible(
                                  child: Text(
                                    Filtered[I].Name,
                                    maxLines: 1,
                                    overflow: TextOverflow.ellipsis,
                                    style: TextStyle(
                                      fontWeight: FontWeight.w400,
                                      fontSize: 14,
                                      color: T.Ink,
                                    ),
                                  ),
                                ),
                                if (Filtered[I].Pinned) ...[
                                  const SizedBox(width: 6),
                                  Icon(
                                    fluent.FluentIcons.pinned,
                                    size: 11,
                                    color: T.InkTertiary,
                                  ),
                                ],
                              ],
                            ),
                            subtitle: Text(
                              [
                                Filtered[I].Availability,
                                Filtered[I].System,
                                if (Filtered[I].Address.isNotEmpty)
                                  Filtered[I].Address,
                              ].join(' · '),
                              maxLines: 1,
                              overflow: TextOverflow.ellipsis,
                              style: TextStyle(
                                fontSize: 12,
                                color: T.InkSecondary,
                              ),
                            ),
                            onTap: () => Select(Filtered[I]),
                          ),
                        ),
                        const SizedBox(width: 8),
                        if (Filtered[I].PhoneHost && !Filtered[I].PhoneReady) ...[
                          WinUiButton(
                            Label: Model.Busy('phoneActivate-${Filtered[I].Id}')
                                ? '激活中…'
                                : '一键激活',
                            Accent: true,
                            Compact: true,
                            OnPressed: Model.Busy('phoneActivate-${Filtered[I].Id}')
                                ? null
                                : () => Model.Run(
                                    'phoneActivate-${Filtered[I].Id}',
                                    'activatePhoneHost',
                                    {
                                      'id': Filtered[I].Id,
                                      'address': Filtered[I].Address,
                                      'name': Filtered[I].Name,
                                    },
                                  ),
                          ),
                          const SizedBox(width: 6),
                        ],
                        DeviceConnectButton(
                          Model: Model,
                          View: View,
                          Device: Filtered[I],
                          Manage: Manage,
                        ),
                        const SizedBox(width: 2),
                        DeviceActionMenu(
                          View: View,
                          Device: Filtered[I],
                          Manage: Manage,
                        ),
                      ],
                    ),
                  ),
                  CommandIssue(Model, 'phoneActivate-${Filtered[I].Id}'),
                  CommandIssue(Model, 'device-${Filtered[I].Id}'),
                ],
              ],
            ),
          ),
      ],
    );
  }
}
