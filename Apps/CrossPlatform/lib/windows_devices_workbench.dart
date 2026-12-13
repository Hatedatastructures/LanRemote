import 'dart:io' show File, Platform;

import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:material_ui/material_ui.dart';

import 'winui3_controls.dart';
import 'workspace.dart';
import 'workspace_controller.dart';
import 'workspace_pages.dart';
import 'workspace_widgets.dart';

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
        final Filtered = _FilterDevices(Desktops, Query);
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

List<RemoteDevice> _FilterDevices(List<RemoteDevice> Devices, String Query) =>
    Query.isEmpty
    ? Devices
    : Devices.where(
        (Device) => '${Device.Name} ${Device.Address} ${Device.System}'
            .toLowerCase()
            .contains(Query),
      ).toList(growable: false);

enum _DirectoryFilter { All, Online, Lan, Pinned }

/// 设备首页、选中的电脑和可筛选的全部设备目录。
class WindowsDevicesWorkbench extends StatefulWidget {
  const WindowsDevicesWorkbench({
    super.key,
    required this.Model,
    required this.Search,
    required this.FocusValue,
    required this.SelectedId,
    required this.Browse,
    required this.DeviceRail,
    required this.Select,
    required this.ShowDirectory,
    required this.Add,
    required this.Receive,
    required this.Manage,
    this.SignIn,
    this.SessionBanner,
    this.FeedbackBanner,
    this.ConnectionIssueBanner,
  });

  final WorkspaceController Model;
  final TextEditingController Search;
  final FocusNode FocusValue;
  final String? SelectedId;
  final bool Browse, DeviceRail;
  final ValueChanged<RemoteDevice> Select;
  final VoidCallback ShowDirectory, Add, Receive;
  final VoidCallback? SignIn;
  final DeviceAction Manage;
  final Widget? SessionBanner, FeedbackBanner, ConnectionIssueBanner;

  @override
  State<WindowsDevicesWorkbench> createState() =>
      _WindowsDevicesWorkbenchState();
}

class _WindowsDevicesWorkbenchState extends State<WindowsDevicesWorkbench> {
  _DirectoryFilter _Filter = _DirectoryFilter.All;

  @override
  Widget build(BuildContext Context) {
    final View = widget.Model.View!;
    final Desktops = View.DesktopDevices;
    final T = FluentTokens.FromContext(Context);
    return ValueListenableBuilder<TextEditingValue>(
      valueListenable: widget.Search,
      builder: (Context, Value, _) {
        final Query = Value.text.trim().toLowerCase();
        final Filtered = _FilterDevices(Desktops, Query);
        final Selected =
            widget.Browse || (Query.isNotEmpty && Filtered.length != 1)
            ? null
            : Filtered.where(
                    (Device) => Device.Id == widget.SelectedId,
                  ).firstOrNull ??
                  Filtered.firstOrNull;
        return LayoutBuilder(
          builder: (Context, Bounds) {
            final Scale = MediaQuery.textScalerOf(Context).scale(1);
            final Wide = Bounds.maxWidth >= 600 * Scale;
            final Horizontal = WinUiPage.Gutter(Context);
            return SingleChildScrollView(
              primary: false,
              padding: EdgeInsets.fromLTRB(
                Horizontal,
                WinUiPage.Top,
                Horizontal,
                28,
              ),
              child: Center(
                child: ConstrainedBox(
                  constraints: const BoxConstraints(
                    maxWidth: WinUiPage.MaxWidth,
                  ),
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    children: [
                      _Header(
                        T,
                        View,
                        Desktops,
                        Selected,
                        Wide,
                        Value.text.isNotEmpty,
                      ),
                      const SizedBox(height: WinUiPage.HeaderGap),
                      if (widget.ConnectionIssueBanner case final Banner?)
                        Padding(
                          padding: const EdgeInsets.only(bottom: 10),
                          child: Banner,
                        ),
                      if (widget.SessionBanner case final Banner?) Banner,
                      if (widget.FeedbackBanner case final Banner?) Banner,
                      CommandIssue(widget.Model, 'devices'),
                      AnimatedSwitcher(
                        duration: const Duration(milliseconds: 130),
                        switchInCurve: Curves.easeOutCubic,
                        switchOutCurve: Curves.easeInCubic,
                        layoutBuilder: (Current, Previous) => Stack(
                          alignment: Alignment.topCenter,
                          children: [
                            ...Previous,
                            if (Current != null) Current,
                          ],
                        ),
                        transitionBuilder: (Child, Anim) => FadeTransition(
                          opacity: Anim,
                          child: Child,
                        ),
                        child: Selected != null
                            ? KeyedSubtree(
                                key: const ValueKey('workbench-centerpiece'),
                                child: _DeviceCenterpiece(T, View, Selected),
                              )
                            : Filtered.isNotEmpty
                            ? KeyedSubtree(
                                key: const ValueKey('workbench-directory'),
                                child: _Directory(T, View, Filtered),
                              )
                            : Query.isNotEmpty
                            ? KeyedSubtree(
                                key: const ValueKey('workbench-empty-search'),
                                child: WinUiSurface(
                                  Elevated: false,
                                  PaddingValue: const EdgeInsets.symmetric(
                                    horizontal: 18,
                                    vertical: 16,
                                  ),
                                  Child: Row(
                                    children: [
                                      Expanded(
                                        child: Text(
                                          '没有匹配的电脑',
                                          style: TextStyle(color: T.InkSecondary),
                                        ),
                                      ),
                                      WinUiButton(
                                        Label: '清除搜索',
                                        Compact: true,
                                        OnPressed: widget.Search.clear,
                                      ),
                                    ],
                                  ),
                                ),
                              )
                            : KeyedSubtree(
                                key: const ValueKey('workbench-firstrun'),
                                child: _FirstRun(T, View, Bounds.maxHeight),
                              ),
                      ),
                    ],
                  ),
                ),
              ),
            );
          },
        );
      },
    );
  }

  Widget _Header(
    FluentTokens T,
    WorkspaceSnapshot View,
    List<RemoteDevice> Desktops,
    RemoteDevice? Device,
    bool Wide,
    bool CanClear,
  ) {
    final Online = Device != null && (Device.Nearby || Device.AccountOnline);
    final Title = Device?.Name ?? (Desktops.isEmpty ? '我的设备' : '全部设备');
    final ShowSignIn = Desktops.isEmpty && widget.SignIn != null;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        Row(
          children: [
            if (!widget.DeviceRail && Desktops.isNotEmpty) ...[
              WinUiIconButton(
                Label: '全部设备',
                IconValue: fluent.FluentIcons.view_all,
                OnPressed: widget.ShowDirectory,
              ),
              const SizedBox(width: 8),
            ],
            Expanded(
              child: Row(
                children: [
                  if (Device != null && Wide) ...[
                    OsDeviceIcon(Device.System, SizeValue: 20),
                    const SizedBox(width: 10),
                  ],
                  Flexible(
                    child: Tooltip(
                      message: Title,
                      excludeFromSemantics: true,
                      child: WinUiPage.Title(context, Title),
                    ),
                  ),
                  if (Device != null) ...[
                    if (Wide) ...[
                      const SizedBox(width: 12),
                      WinUiStatusBadge(
                        Label: Device.Availability,
                        Active: Online,
                      ),
                    ],
                    const SizedBox(width: 4),
                    _DeviceMenu(T, View, Device),
                  ],
                ],
              ),
            ),
            if (ShowSignIn && Wide) _SignIn(),
            const SizedBox(width: 8),
            WinUiIconButton(
              Label: '刷新设备',
              IconValue: fluent.FluentIcons.refresh,
              IconSize: 16,
              OnPressed: widget.Model.Busy('devices')
                  ? null
                  : () => widget.Model.Run('devices', 'discover'),
            ),
            if (Desktops.isNotEmpty) ...[
              const SizedBox(width: 8),
              if (MediaQuery.sizeOf(context).width < 540 &&
                  MediaQuery.textScalerOf(context).scale(1) > 1.25)
                WinUiIconButton(
                  Label: '添加设备',
                  IconValue: fluent.FluentIcons.add,
                  OnPressed: View.CanConnect ? widget.Add : null,
                )
              else
                _AddButton(View, Accent: Device == null, Compact: !Wide),
            ],
          ],
        ),
        if (ShowSignIn && !Wide)
          Align(alignment: Alignment.centerLeft, child: _SignIn()),
        if (!Wide && Device != null) ...[
          const SizedBox(height: 6),
          Align(
            alignment: Alignment.centerLeft,
            child: WinUiStatusBadge(Label: Device.Availability, Active: Online),
          ),
        ],
      ],
    );
  }

  Widget _SignIn() => WinUiButton(
    Label: '登录查看同账号设备',
    Hyperlink: true,
    Compact: true,
    OnPressed: widget.SignIn,
  );

  Widget _AddButton(
    WorkspaceSnapshot View, {
    bool Accent = true,
    bool Compact = false,
  }) => WinUiButton(
    Label: '添加设备',
    Accent: Accent,
    Compact: Compact,
    OnPressed: View.CanConnect ? widget.Add : null,
    Child: const Row(
      mainAxisSize: MainAxisSize.min,
      children: [
        Icon(fluent.FluentIcons.add, size: 13),
        SizedBox(width: 8),
        Text('添加设备'),
      ],
    ),
  );

  Widget _DeviceCenterpiece(
    FluentTokens T,
    WorkspaceSnapshot View,
    RemoteDevice Device,
  ) {
    final DirectReady =
        Device.Trusted || Device.Account || (Device.TrustedLanDirect && Device.Nearby);
    final CanConnect =
        View.CanConnect &&
        !widget.Model.Busy('device-${Device.Id}') &&
        (!Device.Account || Device.CanOpen);
    final ConnectLabel = DirectReady ? '连接桌面' : '配对';

    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        WinUiSurface(
          Radius: 12,
          Child: LayoutBuilder(
            builder: (Context, Bounds) {
              final BannerHeight = (Bounds.maxWidth * 9 / 16).clamp(
                180.0,
                344.0,
              );
              return SizedBox(
                height: BannerHeight,
                child: Stack(
                  fit: StackFit.expand,
                  children: [
                    const RepaintBoundary(child: _DesktopCoverWallpaper()),
                    const DecoratedBox(
                      decoration: BoxDecoration(
                        gradient: LinearGradient(
                          begin: Alignment.topCenter,
                          end: Alignment.bottomCenter,
                          colors: [
                            Color(0x00000000),
                            Color(0x14000000),
                            Color(0x76081426),
                          ],
                          stops: [0.0, 0.56, 1.0],
                        ),
                      ),
                    ),
                    Align(
                      alignment: Alignment.bottomCenter,
                      child: Padding(
                        padding: const EdgeInsets.only(bottom: 24),
                        child: _CoverConnectButton(
                          Label: ConnectLabel,
                          OnPressed: CanConnect
                              ? () => widget.Manage(Device, 'connect')
                              : null,
                        ),
                      ),
                    ),
                  ],
                ),
              );
            },
          ),
        ),
        CommandIssue(widget.Model, 'device-${Device.Id}'),
        if (View.SupportsHosting) ...[
          const SizedBox(height: 16),
          _LocalHostStrip(T, View),
        ],
      ],
    );
  }

  Widget _LocalHostStrip(FluentTokens T, WorkspaceSnapshot View) =>
      WinUiSurface(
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
                    OnPressed: widget.Receive,
                  )
                else
                  WinUiButton(
                    Label: '管理本机接收',
                    Subtle: true,
                    Compact: true,
                    OnPressed: widget.Receive,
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

  Widget _ConnectButton(WorkspaceSnapshot View, RemoteDevice Device) {
    final Paired =
        Device.Trusted || Device.Account || (Device.TrustedLanDirect && Device.Nearby);
    final CanConnect =
        View.CanConnect &&
        !widget.Model.Busy('device-${Device.Id}') &&
        (!Device.Account || Device.CanOpen);
    final Label = Paired ? '连接' : '配对';
    return WinUiButton(
      Label: Label,
      Accent: Paired,
      Compact: true,
      OnPressed: CanConnect ? () => widget.Manage(Device, 'connect') : null,
    );
  }

  Widget _DeviceMenu(
    FluentTokens T,
    WorkspaceSnapshot View,
    RemoteDevice Device,
  ) => PopupMenuButton<String>(
    tooltip: '管理 ${Device.Name}',
    icon: Icon(fluent.FluentIcons.more, size: 15, color: T.InkSecondary),
    style: IconButton.styleFrom(
      minimumSize: const Size(32, 32),
      padding: EdgeInsets.zero,
      tapTargetSize: MaterialTapTargetSize.shrinkWrap,
    ),
    onSelected: (Action) => widget.Manage(Device, Action),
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

  Widget _Directory(
    FluentTokens T,
    WorkspaceSnapshot View,
    List<RemoteDevice> Devices,
  ) {
    final Filtered = Devices.where(
      (Device) => switch (_Filter) {
        _DirectoryFilter.All => true,
        _DirectoryFilter.Online => Device.Nearby || Device.AccountOnline,
        _DirectoryFilter.Lan => Device.Nearby,
        _DirectoryFilter.Pinned => Device.Pinned,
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
              child: WinUiSelectorBar<_DirectoryFilter>(
                Selected: _Filter,
                OnChanged: (Next) => setState(() => _Filter = Next),
                ShowDivider: false,
                Segments: [
                  (
                    Value: _DirectoryFilter.All,
                    Label: '全部 (${Devices.length})',
                    Icon: null,
                  ),
                  (
                    Value: _DirectoryFilter.Online,
                    Label: '在线 ($OnlineCount)',
                    Icon: null,
                  ),
                  (Value: _DirectoryFilter.Lan, Label: '局域网', Icon: null),
                  (Value: _DirectoryFilter.Pinned, Label: '已置顶', Icon: null),
                ],
              ),
            ),
            if (widget.SignIn != null) _SignIn(),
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
                  OnPressed: () =>
                      setState(() => _Filter = _DirectoryFilter.All),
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
                            onTap: () => widget.Select(Filtered[I]),
                          ),
                        ),
                        const SizedBox(width: 8),
                        _ConnectButton(View, Filtered[I]),
                        const SizedBox(width: 2),
                        _DeviceMenu(T, View, Filtered[I]),
                      ],
                    ),
                  ),
                  CommandIssue(widget.Model, 'device-${Filtered[I].Id}'),
                ],
              ],
            ),
          ),
      ],
    );
  }

  Widget _FirstRun(FluentTokens T, WorkspaceSnapshot View, double PageHeight) {
    final Dark = Theme.of(context).brightness == Brightness.dark;
    final Start = Dark ? const Color(0xFF152942) : const Color(0xFFECF4FF);
    final End = Dark ? const Color(0xFF11233E) : const Color(0xFFD5E9FF);
    final Height = (PageHeight - 196).clamp(204.0, 344.0);
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        WinUiSurface(
          Radius: 12,
          BorderColor: T.LayerStroke,
          Background: Start,
          Child: LayoutBuilder(
            builder: (Context, Bounds) {
              final Compact =
                  Bounds.maxWidth <
                  540 * MediaQuery.textScalerOf(Context).scale(1);
              final Inset = Compact ? 20.0 : 36.0;
              return Stack(
                alignment: Alignment.centerLeft,
                children: [
                  const Positioned.fill(
                    child: FractionallySizedBox(
                      widthFactor: 0.78,
                      alignment: Alignment.centerRight,
                      child: _DesktopCoverWallpaper(),
                    ),
                  ),
                  Positioned.fill(
                    child: DecoratedBox(
                      decoration: BoxDecoration(
                        gradient: LinearGradient(
                          colors: [
                            Start,
                            Start,
                            End.withValues(alpha: Compact ? 0.90 : 0.70),
                            End.withValues(alpha: 0),
                          ],
                          stops: Compact
                              ? const [0, 0.40, 0.65, 1]
                              : const [0, 0.30, 0.5, 0.77],
                        ),
                      ),
                    ),
                  ),
                  ConstrainedBox(
                    constraints: BoxConstraints(minHeight: Height),
                    child: Padding(
                      padding: EdgeInsets.all(Inset),
                      child: SizedBox(
                        width: Compact ? Bounds.maxWidth * 0.64 : 250,
                        child: Column(
                          mainAxisSize: MainAxisSize.min,
                          mainAxisAlignment: MainAxisAlignment.center,
                          crossAxisAlignment: CrossAxisAlignment.start,
                          children: [
                            Text(
                              '连接另一台电脑',
                              style: TextStyle(
                                fontSize: Compact ? 20 : 26,
                                fontWeight: FontWeight.w700,
                                color: T.Ink,
                                height: 1.3,
                              ),
                            ),
                            const SizedBox(height: 12),
                            Text(
                              '在对方电脑上打开「本机接收」，\n生成添加码后在这里输入。',
                              style: TextStyle(
                                fontSize: 13,
                                height: 1.65,
                                color: T.InkSecondary,
                              ),
                            ),
                            SizedBox(height: Compact ? 18 : 28),
                            _AddButton(View),
                          ],
                        ),
                      ),
                    ),
                  ),
                ],
              );
            },
          ),
        ),
        if (View.SupportsHosting) ...[
          const SizedBox(height: 16),
          _LocalHostStrip(T, View),
        ],
      ],
    );
  }
}

/// 封面主按钮：半透明亚克力磨砂胶囊。
class _CoverConnectButton extends StatelessWidget {
  const _CoverConnectButton({required this.Label, required this.OnPressed});

  final String Label;
  final VoidCallback? OnPressed;

  @override
  Widget build(BuildContext Context) {
    final Disabled = OnPressed == null;
    return Semantics(
      container: true,
      button: true,
      enabled: !Disabled,
      label: Label,
      onTap: OnPressed,
      excludeSemantics: true,
      child: fluent.HoverButton(
        semanticLabel: Label,
        onPressed: OnPressed,
        builder: (Context, States) {
          final Bg = Disabled
              ? const Color(0x8A1C2738)
              : States.isPressed
              ? const Color(0xE00B264D)
              : States.isHovered
              ? const Color(0xCC0D2E5E)
              : const Color(0xB40A1F3D);
          return RepaintBoundary(
            child: AnimatedContainer(
              duration: const Duration(milliseconds: 110),
              curve: Curves.easeOutCubic,
              padding: const EdgeInsets.symmetric(
                horizontal: 26,
                vertical: 10,
              ),
              decoration: BoxDecoration(
                color: Bg,
                borderRadius: BorderRadius.circular(999),
                border: Border.all(
                  color: Colors.white.withValues(
                    alpha: States.isHovered ? 0.56 : 0.34,
                  ),
                ),
                boxShadow: const [
                  BoxShadow(
                    color: Color(0x40040B18),
                    blurRadius: 16,
                    offset: Offset(0, 6),
                  ),
                ],
              ),
              child: Row(
                mainAxisSize: MainAxisSize.min,
                children: [
                  Text(
                    Label,
                    style: TextStyle(
                      fontSize: 15,
                      fontWeight: FontWeight.w400,
                      color: Disabled ? Colors.white60 : Colors.white,
                    ),
                  ),
                  const SizedBox(width: 8),
                  SizedBox(
                    width: 14,
                    height: 14,
                    child: CustomPaint(
                      painter: _ArrowPainter(
                        Disabled ? Colors.white60 : Colors.white,
                      ),
                    ),
                  ),
                ],
              ),
            ),
          );
        },
      ),
    );
  }
}

class _ArrowPainter extends CustomPainter {
  const _ArrowPainter(this.ColorValue);
  final Color ColorValue;

  @override
  void paint(Canvas CanvasValue, Size SizeValue) {
    final Stroke = Paint()
      ..color = ColorValue
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1.6
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round;
    final MidY = SizeValue.height / 2;
    final PathValue = Path()
      ..moveTo(2, MidY)
      ..lineTo(SizeValue.width - 2.5, MidY)
      ..moveTo(SizeValue.width - 6.5, MidY - 4)
      ..lineTo(SizeValue.width - 2.2, MidY)
      ..lineTo(SizeValue.width - 6.5, MidY + 4);
    CanvasValue.drawPath(PathValue, Stroke);
  }

  @override
  bool shouldRepaint(covariant _ArrowPainter Old) =>
      Old.ColorValue != ColorValue;
}

/// Windows 11 原生默认 Bloom 壁纸（自动跟随浅色 img0.jpg / 深色 img19.jpg 切换，缺失时平滑回退）。
class _DesktopCoverWallpaper extends StatelessWidget {
  const _DesktopCoverWallpaper();

  static final File? _LightWallpaper = _FindWindowsWallpaper(false);
  static final File? _DarkWallpaper = _FindWindowsWallpaper(true);

  static File? _FindWindowsWallpaper(bool Dark) {
    if (!Platform.isWindows) return null;
    final Root = Platform.environment['SystemRoot'] ?? r'C:\Windows';
    final Primary = File(
      '$Root\\Web\\Wallpaper\\Windows\\${Dark ? 'img19.jpg' : 'img0.jpg'}',
    );
    if (Primary.existsSync()) return Primary;
    final Fallback = File('$Root\\Web\\Wallpaper\\Windows\\img0.jpg');
    return Fallback.existsSync() ? Fallback : null;
  }

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Dpr = MediaQuery.devicePixelRatioOf(Context);
    final TargetCacheWidth = (800 * Dpr).round().clamp(800, 1440);
    final SystemFile = Dark ? _DarkWallpaper : _LightWallpaper;
    final Widget Layer = SystemFile != null
        ? Image.file(
            SystemFile,
            key: ValueKey('win-wallpaper-$Dark'),
            fit: BoxFit.cover,
            cacheWidth: TargetCacheWidth,
            gaplessPlayback: true,
            excludeFromSemantics: true,
            errorBuilder: (_, _, _) => _FallbackCover(Dark),
          )
        : _FallbackCover(Dark);

    return Stack(
      fit: StackFit.expand,
      children: [
        DecoratedBox(
          decoration: BoxDecoration(
            gradient: LinearGradient(
              begin: Alignment.topLeft,
              end: Alignment.bottomRight,
              colors: Dark
                  ? const [
                      Color(0xFF061124),
                      Color(0xFF0A2A66),
                      Color(0xFF040B18),
                    ]
                  : const [
                      Color(0xFFBBDDF4),
                      Color(0xFF2874C8),
                      Color(0xFF0D356B),
                    ],
            ),
          ),
        ),
        AnimatedSwitcher(
          duration: const Duration(milliseconds: 220),
          child: SizedBox.expand(key: ValueKey(Dark), child: Layer),
        ),
      ],
    );
  }

  Widget _FallbackCover(bool Dark) => Stack(
    fit: StackFit.expand,
    children: [
      Image.asset(
        'assets/desktop/workspace-cover.webp',
        fit: BoxFit.cover,
        excludeFromSemantics: true,
        errorBuilder: (_, _, _) => const SizedBox.shrink(),
      ),
      if (Dark) const ColoredBox(color: Color(0x55061020)),
    ],
  );
}
