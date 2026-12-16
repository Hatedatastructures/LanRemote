import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace.dart';
import '../../workspace_controller.dart';
import '../../workspace_pages.dart';
import '../../workspace_session.dart';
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
    required this.Manage,
    this.SessionBanner,
    this.FeedbackBanner,
    this.ConnectionIssueBanner,
  });

  final WorkspaceController Model;
  final TextEditingController Search;
  final FocusNode FocusValue;
  final Object? SelectedId;
  final bool Browse, DeviceRail;
  final ValueChanged<RemoteDevice> Select;
  final VoidCallback ShowDirectory, Add;
  final DeviceAction Manage;
  final SessionArea? SessionBanner;
  final Widget? FeedbackBanner, ConnectionIssueBanner;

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
        final Filtered = View.SearchDesktops(Value.text);
        final Selected =
            widget.Browse ||
                (!identical(Filtered, Desktops) && Filtered.length != 1)
            ? null
            : Filtered.where(
                    (Device) => View.DirectoryKey(Device) == widget.SelectedId,
                  ).firstOrNull ??
                  Filtered.firstOrNull;
        return LayoutBuilder(
          builder: (Context, Bounds) {
            final Scale = MediaQuery.textScalerOf(Context).scale(1);
            final Wide = Bounds.maxWidth >= 600 * Scale;
            final Horizontal = WinUiPage.Gutter(Context);
            // 给标题和会话操作留出空间。
            final MaxContentWidth = ((Bounds.maxHeight - 116) * 16 / 9).clamp(
              WinUiPage.MaxWidth,
              1920.0,
            );
            final Embed =
                Selected != null &&
                Bounds.maxWidth >= 480 * Scale &&
                widget.SessionBanner?.CanEmbed(Selected) == true;
            final Gutter = ((Bounds.maxWidth - MaxContentWidth) / 2).clamp(
              Horizontal,
              double.infinity,
            );
            final Header = Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                _Header(View, Desktops, Selected, Wide),
                const SizedBox(height: WinUiPage.HeaderGap),
                if (widget.ConnectionIssueBanner case final Banner?)
                  Padding(
                    padding: const EdgeInsets.only(bottom: 10),
                    child: Banner,
                  ),
                if (!Embed && widget.SessionBanner != null)
                  widget.SessionBanner!,
                if (Embed && View.File.Stage != 'idle')
                  Padding(
                    padding: const EdgeInsets.only(bottom: 12),
                    child: WinUiSurface(
                      Radius: 8,
                      PaddingValue: const EdgeInsets.symmetric(
                        horizontal: 16,
                        vertical: 12,
                      ),
                      Child: FileControls(
                        widget.Model,
                        View.Generation,
                        InlineTransfer: true,
                      ),
                    ),
                  ),
                if (widget.FeedbackBanner case final Banner?) Banner,
                CommandIssue(widget.Model, 'devices'),
              ],
            );
            final Browse = Selected == null && Desktops.isNotEmpty;
            return AnimatedSwitcher(
              duration: const Duration(milliseconds: 130),
              switchInCurve: Curves.easeOutCubic,
              switchOutCurve: Curves.easeInCubic,
              layoutBuilder: (Current, Previous) => Stack(
                alignment: Alignment.topCenter,
                children: [
                  for (final Child in Previous)
                    IgnorePointer(child: ExcludeFocus(child: Child)),
                  if (Current != null) Current,
                ],
              ),
              transitionBuilder: (Child, Anim) =>
                  FadeTransition(opacity: Anim, child: Child),
              child: CustomScrollView(
                key: ValueKey(
                  Selected != null
                      ? 'workbench-centerpiece'
                      : Browse
                      ? 'workbench-directory'
                      : 'workbench-firstrun',
                ),
                primary: false,
                slivers: [
                  SliverPadding(
                    padding: EdgeInsets.fromLTRB(
                      Gutter,
                      WinUiPage.Top,
                      Gutter,
                      28,
                    ),
                    sliver: SliverMainAxisGroup(
                      slivers: [
                        SliverToBoxAdapter(child: Header),
                        if (Browse)
                          DeviceDirectoryView(
                            Model: widget.Model,
                            View: View,
                            Devices: Filtered,
                            Filter: _Filter,
                            OnFilterChanged: (Next) =>
                                setState(() => _Filter = Next),
                            Select: widget.Select,
                            Manage: widget.Manage,
                            Search: widget.Search,
                            FocusValue: widget.FocusValue,
                          ),
                        if (!Browse)
                          SliverToBoxAdapter(
                            child: Selected != null
                                ? DeviceCenterpiecePane(
                                    key: ValueKey(
                                      'selected-device-${Selected.Id}',
                                    ),
                                    Model: widget.Model,
                                    View: View,
                                    Device: Selected,
                                    Session: Embed
                                        ? widget.SessionBanner!.OnDeviceCover()
                                        : null,
                                    Manage: widget.Manage,
                                  )
                                : FirstRunEmptyState(
                                    View: View,
                                    PageHeight: Bounds.maxHeight,
                                    Add: widget.Add,
                                  ),
                          ),
                      ],
                    ),
                  ),
                ],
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
    final Title = Device?.Name ?? (Desktops.isEmpty ? '我的设备' : '全部设备');
    return Row(
      children: [
        if (!widget.DeviceRail && Device != null) ...[
          WinUiIconButton(
            Label: '全部设备',
            IconValue: WorkspaceSymbols.LayoutGrid,
            OnPressed: widget.ShowDirectory,
          ),
          const SizedBox(width: 8),
        ],
        Expanded(
          child: Row(
            children: [
              Flexible(
                child: Tooltip(
                  message: Device == null
                      ? Title
                      : '$Title · ${Device.Availability}',
                  excludeFromSemantics: true,
                  child: WinUiPage.Title(context, Title),
                ),
              ),
              if (Device != null) ...[
                const SizedBox(width: 6),
                DeviceActionMenu(
                  View: View,
                  Device: Device,
                  Manage: widget.Manage,
                ),
              ],
            ],
          ),
        ),
        if (Device != null && Device.PhoneHost) ...[
          const SizedBox(width: 6),
          PhoneActivationButton(
            key: ValueKey('phone-button-${Device.Id}'),
            Model: widget.Model,
            Device: Device,
            Compact: !Wide,
          ),
        ],
        if (Device == null && Desktops.isNotEmpty && View.CanConnect) ...[
          const SizedBox(width: 8),
          if (MediaQuery.sizeOf(context).width < 540 &&
              MediaQuery.textScalerOf(context).scale(1) > 1.25)
            WinUiIconButton(
              Label: '添加设备',
              IconValue: WorkspaceSymbols.Plus,
              OnPressed: widget.Add,
            )
          else
            WorkbenchAddDeviceButton(
              View: View,
              Add: widget.Add,
              Compact: !Wide,
            ),
        ],
      ],
    );
  }
}
