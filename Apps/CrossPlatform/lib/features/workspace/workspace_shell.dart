import 'dart:async';

import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import '../../quality_dialog.dart';
import '../../windows_devices_workbench.dart';
import '../../windows_workspace.dart';
import '../../winui3_controls.dart';
import '../../workspace.dart';
import '../../workspace_controller.dart';
import '../../workspace_dialogs.dart';
import '../../workspace_icons.dart';
import '../../workspace_online.dart';
import '../../workspace_pages.dart';
import '../../workspace_session.dart';
import '../../workspace_widgets.dart';

part 'workspace_dialogs_flow.dart';

const _Pages = ['我的设备', '本机接收', '设置', '远程协助'];
const _Icons = [
  Icons.monitor_outlined,
  Icons.screen_share_outlined,
  Icons.settings_outlined,
  Icons.handshake_outlined,
];

class WorkspaceScreen extends StatefulWidget {
  const WorkspaceScreen({
    super.key,
    this.WorkspaceValue = const Workspace(),
    this.Appearance = ThemeMode.system,
    this.ChangeAppearance,
    this.AppearanceIssue,
    this.ReceiverOnly = false,
  });
  final Workspace WorkspaceValue;
  final ThemeMode Appearance;
  final ValueChanged<ThemeMode>? ChangeAppearance;
  final String? AppearanceIssue;
  final bool ReceiverOnly;

  @override
  State<WorkspaceScreen> createState() => _WorkspaceScreenState();
}

class _WorkspaceScreenState extends State<WorkspaceScreen>
    with WidgetsBindingObserver, _WorkspaceDialogsFlow {
  @override
  late final _Model = WorkspaceController(widget.WorkspaceValue);
  final _Search = TextEditingController();
  final _SearchFocus = FocusNode(debugLabel: '设备搜索');
  @override
  late int _Page = widget.ReceiverOnly ? 1 : 0;
  late final Set<int> _VisitedWindowsPages = <int>{widget.ReceiverOnly ? 1 : 0};
  String? _WindowsDeviceId;
  bool _BrowseWindowsDevices = false;
  int _PanelRevision = 0;
  String? _LastPanel;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _Model.addListener(_Changed);
    unawaited(_Model.Refresh());
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState StateValue) {
    if (StateValue == AppLifecycleState.resumed) {
      unawaited(_Model.Refresh());
      _SchedulePanel();
    }
  }

  void _Changed() {
    final View = _Model.View;
    if (View != null) {
      if (_Page == 1 && !View.SupportsHosting) _Page = 0;
      final Panel = View.OpenPanel;
      if ((Panel == 'quality' || Panel == 'files') &&
          View.OpenPanelRevision > 0 &&
          (View.OpenPanelRevision > _PanelRevision ||
              (View.OpenPanelRevision == _PanelRevision &&
                  Panel != _LastPanel))) {
        _PanelRevision = View.OpenPanelRevision;
        _LastPanel = Panel;
        final Request = (Panel: Panel!, Generation: View.Generation);
        _PendingPanel = Request == _VisiblePanel ? null : Request;
      }
      if (defaultTargetPlatform == TargetPlatform.windows) {
        if (View.DesktopDevices.isEmpty) {
          _WindowsDeviceId = null;
          _BrowseWindowsDevices = false;
          if (_Search.text.isNotEmpty) _Search.clear();
        }
        // 同一条快照可能随设备、会话和倒计时刷新。仅在收到新结果时记录来源页。
        final Identity = _NoticeIdentity(View);
        if (Identity != _WindowsNotice) {
          _WindowsNotice = Identity;
          _NoticePage = _Page;
          _DismissedNotice = null;
        }
      } else if (View.Status.isEmpty &&
          (View.ErrorCode == null || View.ErrorCode == 'ok')) {
        _DismissedNotice = null;
      }
    }
    setState(() {});
    _SchedulePanel();
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _Model.removeListener(_Changed);
    _Model.dispose();
    _Search.dispose();
    _SearchFocus.dispose();
    super.dispose();
  }

  @override
  void _PageTo(int Next) {
    if (widget.ReceiverOnly) return;
    if (_Page != Next) setState(() => _Page = Next);
    if (Next == 1 && _Model.View?.InstalledReception == true) {
      unawaited(_Model.Run('accept', 'openInstalledReceiver'));
    }
  }

  void _ShowWindowsDevice(RemoteDevice Device) {
    _Search.clear();
    setState(() {
      _WindowsDeviceId = Device.Id;
      _BrowseWindowsDevices = false;
      _Page = 0;
    });
  }

  void _ShowWindowsDirectory() {
    setState(() {
      _BrowseWindowsDevices = true;
      _Page = 0;
    });
  }

  void _OpenWindowsPage(int Page) {
    if (Page == 0 && _BrowseWindowsDevices) {
      setState(() => _BrowseWindowsDevices = false);
    }
    _PageTo(Page);
  }

  void _FocusSearch() {
    if (_Model.View == null ||
        (defaultTargetPlatform == TargetPlatform.windows &&
            _Model.View!.DesktopDevices.isEmpty)) {
      return;
    }
    _PageTo(0);
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted) _SearchFocus.requestFocus();
    });
    WidgetsBinding.instance.scheduleFrame();
  }

  Widget _Status(WorkspaceSnapshot? View) {
    final Label = View == null
        ? '接收状态待获取'
        : View.Accepting
        ? '接收已开启'
        : '接收已关闭';
    final ColorsValue = Theme.of(context).colorScheme;
    return TextButton.icon(
      onPressed: () => _PageTo(1),
      icon: Icon(
        Icons.circle,
        size: 9,
        color: View?.Accepting == true
            ? ColorsValue.primary
            : ColorsValue.outline,
      ),
      label: Text(Label, style: TextStyle(color: ColorsValue.onSurface)),
    );
  }

  Widget _Brand(BuildContext Context) => Row(
    mainAxisSize: MainAxisSize.min,
    children: [
      Icon(
        Icons.desktop_windows_outlined,
        size: 20,
        color: Theme.of(Context).colorScheme.primary,
      ),
      const SizedBox(width: 8),
      const Flexible(
        child: Text(
          'LanRemote',
          maxLines: 1,
          overflow: TextOverflow.ellipsis,
          style: TextStyle(fontWeight: FontWeight.w600),
        ),
      ),
    ],
  );

  Widget _Sidebar(BuildContext Context, List<int> Pages) {
    final ColorsValue = Theme.of(Context).colorScheme;
    return Material(
      color: ColorsValue.surfaceContainerLow,
      child: SizedBox(
        width: 188,
        child: Padding(
          padding: const EdgeInsets.fromLTRB(10, 18, 10, 10),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              Padding(
                padding: const EdgeInsets.only(left: 10, bottom: 18),
                child: _Brand(Context),
              ),
              for (final I in Pages)
                ListTile(
                  dense: true,
                  contentPadding: const EdgeInsets.symmetric(horizontal: 10),
                  leading: Icon(_Icons[I], size: 20),
                  title: Text(_Pages[I]),
                  selected: _Page == I,
                  selectedColor: ColorsValue.primary,
                  selectedTileColor: ColorsValue.secondaryContainer,
                  shape: RoundedRectangleBorder(
                    borderRadius: BorderRadius.circular(6),
                  ),
                  onTap: () => _PageTo(I),
                ),
              const Spacer(),
              const Divider(),
              if (_Model.View?.SupportsHosting != false) _Status(_Model.View),
              if (_Model.View case final View?)
                Center(
                  child: Text(
                    View.Machine,
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: Theme.of(Context).textTheme.bodySmall?.copyWith(
                      color: ColorsValue.onSurfaceVariant,
                    ),
                  ),
                ),
            ],
          ),
        ),
      ),
    );
  }

  Widget _Body(
    BuildContext Context,
    bool Desktop, {
    bool Windowed = false,
    bool DeviceRail = false,
    int? OverridePage,
  }) {
    final ActivePage = OverridePage ?? _Page;
    final View = _Model.View;
    final Horizontal = Windowed
        ? WinUiPage.Gutter(Context)
        : Desktop
        ? 24.0
        : 16.0;
    final Session = View == null
        ? null
        : SessionArea(
            _Model,
            Windowed: Windowed,
            OpenFiles: _OpenFiles,
            Fingerprint: (Value) => _Dialog(
              (_) => InfoDialog('对方的证书指纹', SelectableText(Value)),
              Area: 'approval',
            ),
          );
    if (Windowed && ActivePage == 0 && View != null && !widget.ReceiverOnly) {
      return WindowsDevicesWorkbench(
        Model: _Model,
        Search: _Search,
        FocusValue: _SearchFocus,
        SelectedId: _WindowsDeviceId,
        Browse: _BrowseWindowsDevices,
        DeviceRail: DeviceRail,
        Select: _ShowWindowsDevice,
        ShowDirectory: _ShowWindowsDirectory,
        Add: () => _Add(),
        Receive: () => _PageTo(1),
        SignIn:
            View.Account != null &&
                (View.Account!['user'] as String? ?? '').isEmpty
            ? _SignInToDevices
            : null,
        Manage: _Manage,
        SessionBanner: Session,
        FeedbackBanner: _Feedback(View),
        ConnectionIssueBanner: _Model.ConnectionIssue != null
            ? InlineNotice(
                _Model.ConnectionIssue!,
                Error: true,
                ActionLabel: '重试',
                Action: _Model.Refresh,
              )
            : null,
      );
    }
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        if (!Desktop)
          Material(
            color: Theme.of(Context).colorScheme.surfaceContainerLow,
            child: Padding(
              padding: EdgeInsets.symmetric(
                horizontal: 16,
                vertical: View?.SupportsHosting == false ? 8 : 0,
              ),
              child: Row(
                children: [
                  Expanded(child: _Brand(Context)),
                  if (View?.SupportsHosting != false) _Status(View),
                ],
              ),
            ),
          ),
        if (Windowed)
          Padding(
            padding: EdgeInsets.fromLTRB(
              Horizontal,
              WinUiPage.Top,
              Horizontal,
              WinUiPage.HeaderGap,
            ),
            child: Center(
              child: ConstrainedBox(
                constraints: const BoxConstraints(
                  maxWidth: WinUiPage.MaxWidth,
                  minHeight: 32,
                ),
                child: Row(
                  children: [
                    Expanded(child: WinUiPage.Title(Context, _Pages[ActivePage])),
                    if (widget.ReceiverOnly)
                      WinUiButton(
                        Label: '返回主窗口',
                        OnPressed: () =>
                            _Model.Run('accept', 'closeInstalledReceiver'),
                      ),
                  ],
                ),
              ),
            ),
          )
        else
          Padding(
            padding: EdgeInsets.fromLTRB(Horizontal, 12, Horizontal, 10),
            child: PageHeading(
              _Pages[ActivePage],
              Prominent: false,
              Action: widget.ReceiverOnly
                  ? TextButton.icon(
                      onPressed: () =>
                          _Model.Run('accept', 'closeInstalledReceiver'),
                      icon: const Icon(Icons.arrow_back),
                      label: const Text('返回主窗口'),
                    )
                  : ActivePage == 0 && View != null && View.Devices.isNotEmpty
                  ? FilledButton.icon(
                      onPressed: View.CanConnect ? () => _Add() : null,
                      icon: const WorkspaceIcon(Icons.add, SizeValue: 18),
                      label: const Text('添加设备'),
                    )
                  : null,
            ),
          ),
        Expanded(
          child: CustomScrollView(
            key: PageStorageKey(ActivePage),
            slivers: [
              SliverPadding(
                padding: EdgeInsets.fromLTRB(Horizontal, 0, Horizontal, 28),
                sliver: SliverToBoxAdapter(
                  child: Center(
                    child: ConstrainedBox(
                      constraints: BoxConstraints(
                        maxWidth: Windowed
                            ? WinUiPage.MaxWidth
                            : double.infinity,
                      ),
                      child: Column(
                        crossAxisAlignment: CrossAxisAlignment.stretch,
                        children: [
                          if (_Model.ConnectionIssue case final Issue?)
                            InlineNotice(
                              Issue,
                              Error: true,
                              ActionLabel: '重试',
                              Action: _Model.Refresh,
                            ),
                          if (View == null &&
                              ActivePage == 1 &&
                              !widget.ReceiverOnly &&
                              _Model.InstalledReceiverAvailableOnError) ...[
                            Align(
                              alignment: Alignment.centerLeft,
                              child: FilledButton(
                                onPressed: _Model.Busy('accept')
                                    ? null
                                    : () => _Model.Run(
                                        'accept',
                                        'openInstalledReceiver',
                                      ),
                                child: const Text('打开被控端管理'),
                              ),
                            ),
                            CommandIssue(_Model, 'accept'),
                          ],
                          if (View == null && _Model.ConnectionIssue == null)
                            const LinearProgressIndicator(
                              semanticsLabel: '正在读取设备状态',
                            ),
                          CommandIssue(_Model, 'dialog'),
                          if (View != null) ...[
                            if (Windowed) Session!,
                            if (ActivePage == 1) ...[
                              ReceiveControls(
                                _Model,
                                Windowed: Windowed,
                                RevokeMobile: widget.ReceiverOnly
                                    ? null
                                    : _Manage,
                                ConfigureHub: () => _Dialog(
                                  (_) => HubDialog(_Model, Enable: true),
                                  Area: 'code',
                                ),
                              ),
                              if (widget.ReceiverOnly)
                                ReceiverPeers(
                                  _Model,
                                  Revoke: (Device) => _Manage(Device, 'revoke'),
                                ),
                            ],
                            if (ActivePage == 3 && View.Assistance != null)
                              AssistanceControls(
                                _Model,
                                Receive: () => _PageTo(1),
                                Configure: () => _Dialog(
                                  (_) => HubDialog(_Model, Enable: true),
                                  Area: 'assistance',
                                ),
                              ),
                            if (!Windowed) Session!,
                            _Feedback(View),
                          ],
                          if (View != null && ActivePage == 2) ...[
                            CommandIssue(_Model, 'settings'),
                            SettingsRows(
                              _Model,
                              Windowed: Windowed,
                              Appearance: widget.Appearance,
                              ChangeAppearance: widget.ChangeAppearance,
                              AppearanceIssue: widget.AppearanceIssue,
                              Account: View.Account == null
                                  ? null
                                  : AccountControls(
                                      _Model,
                                      SignIn: _SignInToDevices,
                                      Configure: _SignInToDevices,
                                    ),
                              Hub: () => _Dialog(
                                (_) => HubDialog(_Model),
                                Area: 'settings',
                              ),
                              Certificate: () => _Dialog(
                                (_) => InfoDialog(
                                  '本机证书指纹',
                                  SelectableText(
                                    View.Hub['localPin'] as String? ?? '',
                                  ),
                                ),
                                Area: 'settings',
                              ),
                              Technical: _ShowDiagnostics,
                            ),
                          ],
                        ],
                      ),
                    ),
                  ),
                ),
              ),
              if (View != null && ActivePage == 0)
                SliverPadding(
                  padding: EdgeInsets.fromLTRB(Horizontal, 0, Horizontal, 24),
                  sliver: DevicesSliver(
                    _Model,
                    Search: _Search,
                    FocusValue: _SearchFocus,
                    Add: () => _Add(),
                    Receive: () => _PageTo(1),
                    Manage: _Manage,
                    SignIn:
                        View.Account != null &&
                            (View.Account!['user'] as String? ?? '').isEmpty
                        ? _SignInToDevices
                        : null,
                    Windowed: Windowed,
                  ),
                ),
            ],
          ),
        ),
      ],
    );
  }

  @override
  Widget build(BuildContext Context) => CallbackShortcuts(
    bindings: {
      const SingleActivator(LogicalKeyboardKey.keyF, control: true):
          _FocusSearch,
      const SingleActivator(LogicalKeyboardKey.keyF, meta: true): _FocusSearch,
      if (!widget.ReceiverOnly)
        const SingleActivator(LogicalKeyboardKey.keyN, control: true): () {
          if (_Model.View?.CanConnect == true) _Add();
        },
      const SingleActivator(LogicalKeyboardKey.f5): () {
        if (_Model.View != null) _Model.Run('devices', 'discover');
      },
      const SingleActivator(LogicalKeyboardKey.escape): () {
        if (_SearchFocus.hasFocus) {
          _Search.clear();
          _SearchFocus.unfocus();
        }
      },
    },
    child: FocusScope(
      autofocus: true,
      child: LayoutBuilder(
        builder: (Context, Bounds) {
          final Desktop = Bounds.maxWidth >= 760;
          final Pages = widget.ReceiverOnly
              ? [1]
              : [
                  0,
                  if (_Model.View?.Assistance != null) 3,
                  if (_Model.View?.SupportsHosting != false) 1,
                  2,
                ];
          if (defaultTargetPlatform == TargetPlatform.windows) {
            final View = _Model.View;
            final Desktops = View?.DesktopDevices ?? const <RemoteDevice>[];
            final OnlineCount = Desktops.where(
              (D) => D.Nearby || D.AccountOnline,
            ).length;
            final ActiveSessionLabel = View != null && View.Ready
                ? (View.Hosting ? '正在被远控' : '远控会话中')
                : null;
            return ValueListenableBuilder<bool>(
              valueListenable: WinUiSystemTransparency,
              builder: (Context, Transparent, _) => Scaffold(
                backgroundColor: Transparent ? Colors.transparent : null,
                body: WindowsWorkspace(
                  Destinations: [
                    for (final I in Pages)
                      (Id: I, Icon: _Icons[I], Title: _Pages[I]),
                  ],
                  Selected: _Page,
                  OnSelect: _OpenWindowsPage,
                  Accepting: View?.Accepting == true,
                  OnlineCount: OnlineCount,
                  ActiveSessionLabel: ActiveSessionLabel,
                  HasSelectedDeviceEntry: _Page == 0 && Desktops.isNotEmpty,
                  DeviceEntries: widget.ReceiverOnly || Desktops.isEmpty
                      ? null
                      : WindowsDeviceEntries(
                          Devices: Desktops,
                          Search: _Search,
                          FocusValue: _SearchFocus,
                          SelectedId: _Page == 0 && !_BrowseWindowsDevices
                              ? _WindowsDeviceId ?? Desktops.firstOrNull?.Id
                              : null,
                          ShowAll: _Page == 0 && _BrowseWindowsDevices,
                          Select: _ShowWindowsDevice,
                          ShowDirectory: _ShowWindowsDirectory,
                        ),
                  Content: (DeviceRail) {
                    _VisitedWindowsPages.add(_Page);
                    final ActiveIndex = Pages.indexOf(_Page);
                    return WinUiPageDeck(
                      ActiveIndex: ActiveIndex < 0 ? 0 : ActiveIndex,
                      Children: [
                        for (final PageId in Pages)
                          _VisitedWindowsPages.contains(PageId)
                              ? RepaintBoundary(
                                  key: ValueKey('win-page-$PageId'),
                                  child: _Body(
                                    Context,
                                    true,
                                    Windowed: true,
                                    DeviceRail: DeviceRail,
                                    OverridePage: PageId,
                                  ),
                                )
                              : const SizedBox.shrink(),
                      ],
                    );
                  },
                ),
              ),
            );
          }
          return Scaffold(
            body: SafeArea(
              child: Desktop
                  ? Row(
                      crossAxisAlignment: CrossAxisAlignment.stretch,
                      children: [
                        _Sidebar(Context, Pages),
                        const VerticalDivider(width: 1),
                        Expanded(child: _Body(Context, true)),
                      ],
                    )
                  : _Body(Context, false),
            ),
            bottomNavigationBar: Desktop
                ? null
                : NavigationBar(
                    height: 62,
                    selectedIndex: Pages.indexOf(_Page),
                    onDestinationSelected: (Index) => _PageTo(Pages[Index]),
                    destinations: [
                      for (final I in Pages)
                        NavigationDestination(
                          icon: Icon(_Icons[I], size: 21),
                          label: _Pages[I],
                        ),
                    ],
                  ),
          );
        },
      ),
    ),
  );
}
