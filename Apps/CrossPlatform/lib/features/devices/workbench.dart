import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace.dart';
import '../../workspace_controller.dart';
import '../../workspace_pages.dart';
import '../../workspace_widgets.dart';
import 'device_cards.dart';
import 'device_detail_pane.dart';
import 'empty_states.dart';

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
  WorkbenchDirectoryFilter _Filter = WorkbenchDirectoryFilter.All;

  @override
  Widget build(BuildContext Context) {
    final View = widget.Model.View!;
    final Desktops = View.DesktopDevices;
    return ValueListenableBuilder<TextEditingValue>(
      valueListenable: widget.Search,
      builder: (Context, Value, _) {
        final Query = Value.text.trim().toLowerCase();
        final Filtered = FilterDesktopDevices(Desktops, Query);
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
                      _Header(View, Desktops, Selected, Wide),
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
                                child: DeviceCenterpiecePane(
                                  Model: widget.Model,
                                  View: View,
                                  Device: Selected,
                                  Manage: widget.Manage,
                                  Receive: widget.Receive,
                                ),
                              )
                            : Filtered.isNotEmpty
                            ? KeyedSubtree(
                                key: const ValueKey('workbench-directory'),
                                child: DeviceDirectoryView(
                                  Model: widget.Model,
                                  View: View,
                                  Devices: Filtered,
                                  Filter: _Filter,
                                  OnFilterChanged: (Next) =>
                                      setState(() => _Filter = Next),
                                  Select: widget.Select,
                                  Manage: widget.Manage,
                                  SignIn: widget.SignIn,
                                ),
                              )
                            : Query.isNotEmpty
                            ? KeyedSubtree(
                                key: const ValueKey('workbench-empty-search'),
                                child: EmptySearchState(
                                  OnClear: widget.Search.clear,
                                ),
                              )
                            : KeyedSubtree(
                                key: const ValueKey('workbench-firstrun'),
                                child: FirstRunEmptyState(
                                  View: View,
                                  PageHeight: Bounds.maxHeight,
                                  Add: widget.Add,
                                  Receive: widget.Receive,
                                ),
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
    WorkspaceSnapshot View,
    List<RemoteDevice> Desktops,
    RemoteDevice? Device,
    bool Wide,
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
                    DeviceActionMenu(
                      View: View,
                      Device: Device,
                      Manage: widget.Manage,
                    ),
                  ],
                ],
              ),
            ),
            if (ShowSignIn && Wide)
              WorkbenchSignInButton(OnPressed: widget.SignIn),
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
                WorkbenchAddDeviceButton(
                  View: View,
                  Add: widget.Add,
                  Accent: Device == null,
                  Compact: !Wide,
                ),
            ],
          ],
        ),
        if (ShowSignIn && !Wide)
          Align(
            alignment: Alignment.centerLeft,
            child: WorkbenchSignInButton(OnPressed: widget.SignIn),
          ),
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
}
