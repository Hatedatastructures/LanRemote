import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace.dart';
import '../../workspace_controller.dart';
import '../../workspace_icons.dart';
import '../../workspace_widgets.dart';

typedef DeviceAction = void Function(RemoteDevice Device, String Action);

class ReceiverPeers extends StatelessWidget {
  const ReceiverPeers(this.Model, {super.key, required this.Revoke});

  final WorkspaceController Model;
  final ValueChanged<RemoteDevice> Revoke;

  @override
  Widget build(BuildContext Context) {
    final View = Model.View!;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        for (final Device in View.Devices.where((Item) => Item.Trusted)) ...[
          ListTile(
            title: Text(Device.Name),
            subtitle: const Text('已配对 · 可直接远控'),
            trailing: TextButton(
              onPressed: () => Revoke(Device),
              child: const Text('撤销配对'),
            ),
          ),
          CommandIssue(Model, 'device-${Device.Id}'),
        ],
      ],
    );
  }
}

class DevicesSliver extends StatelessWidget {
  const DevicesSliver(
    this.Model, {
    super.key,
    required this.Search,
    required this.FocusValue,
    required this.Add,
    required this.Receive,
    required this.Manage,
    this.SignIn,
    this.Windowed = false,
  });

  final WorkspaceController Model;
  final TextEditingController Search;
  final FocusNode FocusValue;
  final VoidCallback Add, Receive;
  final VoidCallback? SignIn;
  final DeviceAction Manage;
  final bool Windowed;

  @override
  Widget build(
    BuildContext Context,
  ) => ValueListenableBuilder<TextEditingValue>(
    valueListenable: Search,
    builder: (_, Value, _) {
      final View = Model.View!;
      final Query = Value.text.trim().toLowerCase();
      final Devices = View.Devices.where(
        (Device) => Device.MatchesSearch(Query),
      );
      final Paired = Devices.where(
        (Device) => Device.Trusted && !Device.Account,
      ).toList();
      final Account = Devices.where((Device) => Device.Account).toList();
      final Nearby = Devices.where(
        (Device) => !Device.Trusted && !Device.Account,
      ).toList();
      return SliverMainAxisGroup(
        slivers: [
          SliverToBoxAdapter(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                _DeviceCommands(
                  Context,
                  Value,
                  !Windowed || View.Devices.isNotEmpty || Query.isNotEmpty,
                ),
                CommandIssue(Model, 'devices'),
                if (Paired.isEmpty && Nearby.isEmpty && Account.isEmpty)
                  _Empty(Context, View, Query),
              ],
            ),
          ),
          for (final Group in [
            ('同账号设备', Account),
            ('已配对', Paired),
            ('附近的设备', Nearby),
          ])
            if (Group.$2.isNotEmpty) ...[
              SliverToBoxAdapter(
                child: Padding(
                  padding: const EdgeInsets.only(top: 6, bottom: 10),
                  child: Row(
                    children: [
                      Text(
                        Group.$1,
                        style: TextStyle(
                          fontSize: 12.5,
                          fontWeight: FontWeight.w700,
                          color: Windowed
                              ? FluentTokens.FromContext(Context).InkSecondary
                              : Theme.of(Context).colorScheme.onSurfaceVariant,
                        ),
                      ),
                      const SizedBox(width: 8),
                      Text(
                        '${Group.$2.length}',
                        style: TextStyle(
                          fontSize: 12,
                          fontWeight: FontWeight.w400,
                          color: Windowed
                              ? FluentTokens.FromContext(Context).InkTertiary
                              : Theme.of(Context).colorScheme.onSurfaceVariant,
                          fontFeatures: const [FontFeature.tabularFigures()],
                        ),
                      ),
                    ],
                  ),
                ),
              ),
              if (Windowed)
                SliverToBoxAdapter(
                  child: LayoutBuilder(
                    builder: (Context, Bounds) {
                      final Cols = Bounds.maxWidth >= 980
                          ? 3
                          : Bounds.maxWidth >= 600
                          ? 2
                          : 1;
                      const Spacing = 14.0;
                      final CardWidth =
                          (Bounds.maxWidth - Spacing * (Cols - 1)) / Cols;
                      return Wrap(
                        spacing: Spacing,
                        runSpacing: Spacing,
                        children: [
                          for (final Device in Group.$2)
                            SizedBox(
                              width: CardWidth,
                              child: _DeviceRow(Context, View, Device, false),
                            ),
                        ],
                      );
                    },
                  ),
                )
              else
                SliverList.builder(
                  itemCount: Group.$2.length,
                  itemBuilder: (Context, Index) =>
                      _DeviceRow(Context, View, Group.$2[Index], Index > 0),
                ),
            ],
        ],
      );
    },
  );

  Widget _DeviceCommands(
    BuildContext Context,
    TextEditingValue Value,
    bool SearchVisible,
  ) {
    final SearchBar = SearchVisible ? _SearchBar(Context, Value) : null;
    final Login = SignIn;
    if (Login == null) return SearchBar ?? const SizedBox.shrink();
    final Account = Windowed
        ? WinUiButton(
            Label: '登录查看同账号设备',
            OnPressed: Login,
            Child: const Row(
              mainAxisSize: MainAxisSize.min,
              children: [
                Icon(WorkspaceSymbols.User, size: 13),
                SizedBox(width: 7),
                Text('登录查看同账号设备'),
              ],
            ),
          )
        : TextButton.icon(
            onPressed: Login,
            icon: const Icon(WorkspaceSymbols.User, size: 18),
            label: const Text('登录查看同账号设备'),
          );
    return Padding(
      padding: const EdgeInsets.only(bottom: 12),
      child: LayoutBuilder(
        builder: (_, Bounds) {
          if (Windowed && SearchBar != null && Bounds.maxWidth >= 540) {
            return Row(
              children: [
                Expanded(child: SearchBar),
                Account,
              ],
            );
          }
          return Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [if (SearchBar != null) SearchBar, Account],
          );
        },
      ),
    );
  }

  Widget _SearchBar(BuildContext Context, TextEditingValue Value) {
    final ThemeValue = Theme.of(Context);
    final T = Windowed ? FluentTokens.FromContext(Context) : null;
    return Row(
      children: [
        Flexible(
          child: ConstrainedBox(
            constraints: BoxConstraints(
              maxWidth: Windowed ? 280 : double.infinity,
            ),
            child: TextField(
              controller: Search,
              focusNode: FocusValue,
              style: Windowed ? ThemeValue.textTheme.bodyMedium : null,
              decoration: InputDecoration(
                prefixIcon: Windowed
                    ? null
                    : const Padding(
                        padding: EdgeInsets.all(9),
                        child: WorkspaceIcon(
                          WorkspaceSymbols.Search,
                          SizeValue: 19,
                        ),
                      ),
                contentPadding: Windowed
                    ? const EdgeInsets.symmetric(vertical: 8, horizontal: 12)
                    : null,
                fillColor: Windowed ? T!.ControlBg : null,
                hintText: Windowed ? '搜索设备' : '搜索名称或地址',
                suffixIcon: Value.text.isEmpty
                    ? (Windowed
                          ? Icon(
                              WorkspaceSymbols.Search,
                              size: 13,
                              color: T!.InkSecondary,
                            )
                          : null)
                    : IconButton(
                        tooltip: '清除搜索',
                        icon: Icon(
                          WorkspaceSymbols.X,
                          size: Windowed ? 12 : 16,
                        ),
                        onPressed: Search.clear,
                      ),
              ),
            ),
          ),
        ),
        const SizedBox(width: 8),
        if (Windowed)
          Tooltip(
            message: '刷新设备',
            excludeFromSemantics: true,
            child: WinUiButton(
              Label: '刷新设备',
              OnPressed: Model.Busy('devices')
                  ? null
                  : () => Model.Run('devices', 'discover'),
              Style: const fluent.ButtonStyle(
                padding: WidgetStatePropertyAll(
                  EdgeInsets.symmetric(horizontal: 10, vertical: 7),
                ),
              ),
              Child: const Icon(WorkspaceSymbols.RefreshCw, size: 14),
            ),
          )
        else
          IconButton(
            tooltip: '刷新设备',
            onPressed: Model.Busy('devices')
                ? null
                : () => Model.Run('devices', 'discover'),
            icon: const WorkspaceIcon(
              WorkspaceSymbols.RefreshCw,
              SizeValue: 18,
            ),
          ),
      ],
    );
  }

  Widget _DeviceMenu(
    WorkspaceSnapshot View,
    RemoteDevice Device, {
    bool Compact = false,
  }) => PopupMenuButton<String>(
    tooltip: '管理 ${Device.Name}',
    icon: Windowed
        ? const Icon(WorkspaceSymbols.Ellipsis, size: 15)
        : const Icon(WorkspaceSymbols.Ellipsis),
    iconSize: Compact ? 18 : null,
    // PopupMenuButton's padding alone does not change its IconButton bounds.
    style: Compact
        ? IconButton.styleFrom(
            minimumSize: const Size(32, 32),
            padding: EdgeInsets.zero,
            tapTargetSize: MaterialTapTargetSize.shrinkWrap,
          )
        : null,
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
        if (Device.Trusted && !Device.Hub)
          const PopupMenuItem(value: 'address', child: Text('手动 IPv4')),
        if (Device.Trusted)
          const PopupMenuItem(value: 'revoke', child: Text('撤销信任')),
        if (Device.Account)
          const PopupMenuItem(value: 'accountRemove', child: Text('移出账号')),
      ],
    ],
  );

  Widget _DeviceRow(
    BuildContext Context,
    WorkspaceSnapshot View,
    RemoteDevice Device,
    bool Separated,
  ) {
    final ColorsValue = Theme.of(Context).colorScheme;
    final Scope = 'device-${Device.Id}';
    final Connect =
        View.CanConnect &&
            !Model.Busy(Scope) &&
            (!Device.Account || Device.CanOpen)
        ? () => Manage(Device, 'connect')
        : null;
    final DirectReady = Device.TrustedLanDirect && Device.Nearby;
    final Action = Device.Trusted || Device.Account
        ? '连接'
        : DirectReady
        ? '直连'
        : '配对';
    if (Windowed) {
      final T = FluentTokens.FromContext(Context);
      final Online = Device.Nearby || Device.AccountOnline;
      return Column(
        key: ValueKey(Scope),
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          WinUiSettingsCard(
            IconWidget: Icon(
              WorkspaceSymbols.Monitor,
              size: 17,
              color: Online ? T.Accent : T.Ink,
            ),
            Title: Device.Pinned ? '${Device.Name}  ★' : Device.Name,
            Description: '${Device.Availability} · ${Device.System}',
            Trailing: Row(
              mainAxisSize: MainAxisSize.min,
              children: [
                Tooltip(
                  message: '$Action ${Device.Name}',
                  excludeFromSemantics: true,
                  child: WinUiButton(
                    Label: Action,
                    Accent: Device.Trusted || Device.Account || DirectReady,
                    OnPressed: Connect,
                  ),
                ),
                const SizedBox(width: 4),
                _DeviceMenu(View, Device, Compact: true),
              ],
            ),
          ),
          CommandIssue(Model, Scope),
        ],
      );
    }
    return Column(
      key: ValueKey(Scope),
      children: [
        if (Separated) const Divider(height: 1),
        ListTile(
          contentPadding: const EdgeInsets.symmetric(horizontal: 4),
          horizontalTitleGap: 14,
          onTap: Connect,
          leading: const WorkspaceGlyph(
            WorkspaceSymbols.Monitor,
            SizeValue: 30,
          ),
          title: Row(
            children: [
              Flexible(
                child: Tooltip(
                  message: Device.Name,
                  child: Text(
                    Device.Name,
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: const TextStyle(
                      fontSize: 14,
                      fontWeight: FontWeight.w400,
                    ),
                  ),
                ),
              ),
              if (Device.Pinned)
                Padding(
                  padding: const EdgeInsets.only(left: 6),
                  child: Icon(
                    WorkspaceSymbols.Pin,
                    size: 14,
                    color: ColorsValue.outline,
                  ),
                ),
            ],
          ),
          subtitle: Text(
            '${Device.Availability} · ${Device.System}',
            maxLines: 1,
            overflow: TextOverflow.ellipsis,
          ),
          trailing: Row(
            mainAxisSize: MainAxisSize.min,
            children: [
              Tooltip(
                message: '$Action ${Device.Name}',
                child: OutlinedButton(
                  onPressed: Connect,
                  style: OutlinedButton.styleFrom(
                    minimumSize: const Size(64, 32),
                    padding: const EdgeInsets.symmetric(horizontal: 14),
                    tapTargetSize: MaterialTapTargetSize.shrinkWrap,
                  ),
                  child: Text(Action),
                ),
              ),
              const SizedBox(width: 4),
              _DeviceMenu(View, Device, Compact: false),
            ],
          ),
        ),
        CommandIssue(Model, Scope),
      ],
    );
  }

  Widget _Empty(BuildContext Context, WorkspaceSnapshot View, String Query) {
    final ThemeValue = Theme.of(Context);
    final ColorsValue = ThemeValue.colorScheme;
    return Padding(
      padding: const EdgeInsets.symmetric(vertical: 24),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Text(
            Query.isEmpty ? '还没有设备' : '没有匹配的设备',
            style: ThemeValue.textTheme.titleMedium,
          ),
          const SizedBox(height: 6),
          Text(
            Query.isEmpty
                ? View.SupportsHosting
                      ? '输入对方的添加码，或开启本机接收。'
                      : '输入被控电脑生成的局域网添加码。'
                : '试试设备名、备注或 IPv4 地址。',
            style: TextStyle(color: ColorsValue.onSurfaceVariant),
          ),
          const SizedBox(height: 12),
          if (Query.isEmpty)
            Wrap(
              spacing: 8,
              runSpacing: 6,
              children: [
                FilledButton.icon(
                  onPressed: View.CanConnect ? Add : null,
                  icon: const Icon(WorkspaceSymbols.Plus, size: 17),
                  label: const Text('添加设备'),
                ),
                if (View.SupportsHosting)
                  OutlinedButton(
                    onPressed: Receive,
                    child: const Text('让别人连接这台电脑'),
                  ),
              ],
            )
          else
            TextButton(onPressed: Search.clear, child: const Text('清除搜索')),
        ],
      ),
    );
  }
}
