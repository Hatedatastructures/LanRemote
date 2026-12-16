import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace.dart';
import '../../workspace_controller.dart';
import '../../workspace_pages.dart';
import '../../workspace_widgets.dart';

enum WorkbenchDirectoryFilter { All, Online, Lan, Pinned }

/// 搜索与快捷列表只收录可控电脑。移动主控在接收页管理。
class WindowsDeviceEntries extends StatelessWidget {
  const WindowsDeviceEntries({
    super.key,
    required this.View,
    required this.Search,
    required this.FocusValue,
    required this.SelectedId,
    required this.ShowAll,
    required this.Select,
    required this.ShowDirectory,
  });

  final WorkspaceSnapshot View;
  final TextEditingController Search;
  final FocusNode FocusValue;
  final Object? SelectedId;
  final bool ShowAll;
  final ValueChanged<RemoteDevice> Select;
  final VoidCallback ShowDirectory;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return ValueListenableBuilder<TextEditingValue>(
      valueListenable: Search,
      builder: (Context, Value, _) {
        final Filtered = View.SearchDesktops(Value.text);
        final Selected = SelectedId == null || ShowAll
            ? null
            : identical(Filtered, View.DesktopDevices)
            ? Filtered.where(
                    (Device) => View.DirectoryKey(Device) == SelectedId,
                  ).firstOrNull ??
                  Filtered.firstOrNull
            : Filtered.length == 1
            ? Filtered.single
            : null;
        return Padding(
          padding: const EdgeInsets.symmetric(vertical: 6),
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
                      final RowKey = View.DirectoryKey(Device);
                      return _RailDeviceItem(
                        T,
                        KeyValue: RowKey is String
                            ? ValueKey('device-row-$RowKey')
                            : ValueKey(RowKey),
                        Label: Device.Name,
                        System: Device.System,
                        Description: Device.Availability,
                        Selected: identical(Selected, Device),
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
                      padding: const EdgeInsets.fromLTRB(8, 0, 6, 0),
                      child: Row(
                        children: [
                          if (IsAll) ...[
                            const SizedBox(width: 12),
                            FluentLineIcon(
                              WorkspaceSymbols.LayoutGrid,
                              SizeValue: 17,
                              Active: Selected,
                            ),
                            const SizedBox(width: 7),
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
                            OsDeviceIcon(
                              System,
                              SizeValue: 17,
                              ColorOverride: Selected
                                  ? T.Accent
                                  : T.InkSecondary,
                            ),
                            const SizedBox(width: 7),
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
                              WorkspaceSymbols.Pin,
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
        Icon(WorkspaceSymbols.Plus, size: 17),
        SizedBox(width: 8),
        Text('添加设备'),
      ],
    ),
  );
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
    return WinUiButton(
      Label: Device.NeedsPairing ? '配对' : '连接',
      Accent: false,
      Compact: true,
      OnPressed: Model.CanStartConnection(View, Device)
          ? () => Manage(Device, 'connect')
          : null,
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
      icon: Icon(WorkspaceSymbols.EllipsisVertical, size: 18, color: T.Ink),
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
    required this.Search,
    required this.FocusValue,
  });

  final WorkspaceController Model;
  final WorkspaceSnapshot View;
  final List<RemoteDevice> Devices;
  final WorkbenchDirectoryFilter Filter;
  final ValueChanged<WorkbenchDirectoryFilter> OnFilterChanged;
  final ValueChanged<RemoteDevice> Select;
  final DeviceAction Manage;
  final TextEditingController Search;
  final FocusNode FocusValue;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Filtered = Filter == WorkbenchDirectoryFilter.All
        ? Devices
        : Devices.where(
            (Device) => switch (Filter) {
              WorkbenchDirectoryFilter.All => true,
              WorkbenchDirectoryFilter.Online =>
                Device.Nearby || Device.AccountOnline,
              WorkbenchDirectoryFilter.Lan => Device.Nearby,
              WorkbenchDirectoryFilter.Pinned => Device.Pinned,
            },
          ).toList(growable: false);
    final OnlineCount = identical(Devices, View.DesktopDevices)
        ? View.OnlineDesktops
        : Filter == WorkbenchDirectoryFilter.Online
        ? Filtered.length
        : Devices.where(
            (Device) => Device.Nearby || Device.AccountOnline,
          ).length;

    final Filters = WinUiSegmentedControl<WorkbenchDirectoryFilter>(
      Selected: Filter,
      OnChanged: OnFilterChanged,
      Segments: [
        (
          Value: WorkbenchDirectoryFilter.All,
          Label: '全部 ${Devices.length}',
          Icon: null,
        ),
        (
          Value: WorkbenchDirectoryFilter.Online,
          Label: '在线 $OnlineCount',
          Icon: null,
        ),
        (Value: WorkbenchDirectoryFilter.Lan, Label: '局域网', Icon: null),
        (Value: WorkbenchDirectoryFilter.Pinned, Label: '置顶', Icon: null),
      ],
    );
    final SearchBox = fluent.TextBox(
      key: const ValueKey('directory-search'),
      controller: Search,
      focusNode: FocusValue,
      placeholder: '搜索名称、系统或 IP',
      prefix: Padding(
        padding: const EdgeInsets.only(left: 10),
        child: Icon(WorkspaceSymbols.Search, size: 16, color: T.InkSecondary),
      ),
      suffix: Search.text.isEmpty
          ? null
          : WinUiIconButton(
              Label: '清空搜索',
              IconValue: WorkspaceSymbols.X,
              OnPressed: Search.clear,
              SizeValue: 28,
            ),
      style: TextStyle(fontSize: 13, color: T.Ink),
    );
    final Controls = Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        LayoutBuilder(
          builder: (Context, Bounds) {
            final Scale = MediaQuery.textScalerOf(Context).scale(1);
            if (Bounds.maxWidth < 530 * Scale)
              return Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: [
                  SearchBox,
                  const SizedBox(height: 10),
                  Align(alignment: Alignment.centerLeft, child: Filters),
                ],
              );
            return Row(
              children: [
                Filters,
                const Spacer(),
                SizedBox(width: 205, child: SearchBox),
              ],
            );
          },
        ),
        const SizedBox(height: 18),
        if (Filtered.isEmpty)
          WinUiSurface(
            PaddingValue: const EdgeInsets.symmetric(
              vertical: 36,
              horizontal: 20,
            ),
            Child: Column(
              children: [
                Icon(WorkspaceSymbols.Search, color: T.InkTertiary, size: 25),
                const SizedBox(height: 12),
                Text(
                  Search.text.isEmpty ? '此分类暂无设备' : '没有匹配的设备',
                  style: TextStyle(color: T.InkSecondary),
                ),
                const SizedBox(height: 8),
                WinUiButton(
                  Label: '显示全部',
                  Hyperlink: true,
                  OnPressed: () {
                    Search.clear();
                    OnFilterChanged(WorkbenchDirectoryFilter.All);
                  },
                ),
              ],
            ),
          ),
      ],
    );
    // 列表和搜索框共用外层滚动视口。设备顺序变化时，焦点和操作提示仍跟随原设备。
    late final Positions = {
      for (var I = 0; I < Filtered.length; I++)
        View.DirectoryKey(Filtered[I]): I,
    };
    final Rows = SliverChildBuilderDelegate(
      (Context, Index) {
        final Device = Filtered[Index];
        return Column(
          key: ValueKey(View.DirectoryKey(Device)),
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            _DeviceRow(
              key: ValueKey('directory-${Device.Id}'),
              Device: Device,
              View: View,
              Model: Model,
              Manage: Manage,
              Select: Select,
            ),
            CommandIssue(Model, 'phoneActivate-${Device.Id}'),
            CommandIssue(Model, 'device-${Device.Id}'),
            const SizedBox(height: 8),
          ],
        );
      },
      childCount: Filtered.length,
      findChildIndexCallback: (KeyValue) =>
          KeyValue is ValueKey<Object> ? Positions[KeyValue.value] : null,
    );
    return SliverMainAxisGroup(
      slivers: [
        SliverToBoxAdapter(child: Controls),
        SliverLayoutBuilder(
          builder: (Context, Bounds) {
            // 宽窗常规字号的行高由图标、上下内边距和行距决定。跳转到末尾无需布局中间行。
            final Scale = MediaQuery.textScalerOf(Context);
            if (Bounds.crossAxisExtent >= 540 &&
                Scale.scale(14) <= 14 &&
                Scale.scale(12) <= 12 &&
                !Model.HasDeviceIssues) {
              return SliverFixedExtentList(
                itemExtent: 42 + 14 * 2 + 8,
                delegate: Rows,
              );
            }
            return SliverList(delegate: Rows);
          },
        ),
      ],
    );
  }
}

class _DeviceRow extends StatelessWidget {
  const _DeviceRow({
    super.key,
    required this.Device,
    required this.View,
    required this.Model,
    required this.Manage,
    required this.Select,
  });
  final RemoteDevice Device;
  final WorkspaceSnapshot View;
  final WorkspaceController Model;
  final DeviceAction Manage;
  final ValueChanged<RemoteDevice> Select;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Detail = [
      if (Device.System.isNotEmpty) Device.System,
      Device.Availability,
      if (Device.Address.isNotEmpty) Device.Address,
    ].join('  ·  ');
    final Info = InkWell(
      onTap: () => Select(Device),
      borderRadius: BorderRadius.circular(8),
      child: Padding(
        padding: const EdgeInsets.fromLTRB(16, 14, 8, 14),
        child: Row(
          children: [
            Container(
              width: 42,
              height: 42,
              alignment: Alignment.center,
              decoration: BoxDecoration(
                color: T.SubCard,
                borderRadius: BorderRadius.circular(10),
              ),
              child: OsDeviceIcon(Device.System, SizeValue: 24),
            ),
            const SizedBox(width: 14),
            Expanded(
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Row(
                    children: [
                      Flexible(
                        child: Tooltip(
                          message: Device.Name,
                          excludeFromSemantics: true,
                          child: Text(
                            Device.Name,
                            maxLines: 1,
                            overflow: TextOverflow.ellipsis,
                            style: TextStyle(
                              fontSize: 14,
                              fontWeight: FontWeight.w600,
                              color: T.Ink,
                            ),
                          ),
                        ),
                      ),
                      if (Device.Pinned) ...[
                        const SizedBox(width: 6),
                        Icon(WorkspaceSymbols.Pin, size: 13, color: T.Accent),
                      ],
                    ],
                  ),
                  const SizedBox(height: 4),
                  Tooltip(
                    message: Detail,
                    excludeFromSemantics: true,
                    child: Text(
                      Detail,
                      maxLines: 1,
                      overflow: TextOverflow.ellipsis,
                      style: TextStyle(fontSize: 12, color: T.InkSecondary),
                    ),
                  ),
                ],
              ),
            ),
          ],
        ),
      ),
    );
    final Busy = Model.Busy('phoneActivate-${Device.Id}');
    final Activate = Device.PhoneHost && !Device.PhoneReady;
    final Actions = Wrap(
      spacing: 6,
      crossAxisAlignment: WrapCrossAlignment.center,
      children: [
        if (Activate)
          WinUiButton(
            Label: Busy ? '激活中…' : '一键激活',
            Compact: true,
            OnPressed: Busy
                ? null
                : () => Model.Run(
                    'phoneActivate-${Device.Id}',
                    'activatePhoneHost',
                    {
                      'id': Device.Id,
                      'address': Device.Address,
                      'name': Device.ActivationName,
                    },
                  ),
          ),
        DeviceConnectButton(
          Model: Model,
          View: View,
          Device: Device,
          Manage: Manage,
        ),
        DeviceActionMenu(View: View, Device: Device, Manage: Manage),
      ],
    );
    return WinUiSurface(
      Radius: 9,
      Child: LayoutBuilder(
        builder: (Context, Bounds) {
          final Narrow =
              Bounds.maxWidth <
              (Activate ? 540 : 390) *
                  MediaQuery.textScalerOf(Context).scale(1);
          if (Narrow)
            return Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                Info,
                Padding(
                  padding: const EdgeInsets.fromLTRB(12, 0, 12, 10),
                  child: Align(
                    alignment: Alignment.centerRight,
                    child: Actions,
                  ),
                ),
              ],
            );
          return Row(
            children: [
              Expanded(child: Info),
              Actions,
              const SizedBox(width: 10),
            ],
          );
        },
      ),
    );
  }
}
