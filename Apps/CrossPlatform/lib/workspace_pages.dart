import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import 'pairing_qr.dart';
import 'winui3_controls.dart';
import 'workspace.dart';
import 'workspace_controller.dart';
import 'workspace_icons.dart';
import 'workspace_widgets.dart';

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
        (Device) => '${Device.Name} ${Device.Address} ${Device.System}'
            .toLowerCase()
            .contains(Query),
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
                  if (Windowed && Query.isEmpty)
                    _FirstRun(
                      Add: View.CanConnect ? Add : null,
                      Receive: View.SupportsHosting ? Receive : null,
                      Accepting: View.Accepting,
                    )
                  else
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
                      final Spacing = 14.0;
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
            Child: Row(
              mainAxisSize: MainAxisSize.min,
              children: const [
                Icon(fluent.FluentIcons.contact, size: 13),
                SizedBox(width: 7),
                Text('登录查看同账号设备'),
              ],
            ),
          )
        : TextButton.icon(
            onPressed: Login,
            icon: const Icon(Icons.person_outline_rounded, size: 18),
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
                    : Padding(
                        padding: const EdgeInsets.all(9),
                        child: WorkspaceIcon(Icons.search, SizeValue: 19),
                      ),
                contentPadding: Windowed
                    ? const EdgeInsets.symmetric(vertical: 8, horizontal: 12)
                    : null,
                fillColor: Windowed ? T!.ControlBg : null,
                hintText: Windowed ? '搜索设备' : '搜索名称或地址',
                suffixIcon: Value.text.isEmpty
                    ? (Windowed
                          ? Icon(
                              fluent.FluentIcons.search,
                              size: 13,
                              color: T!.InkSecondary,
                            )
                          : null)
                    : IconButton(
                        tooltip: '清除搜索',
                        icon: Icon(
                          Windowed ? fluent.FluentIcons.clear : Icons.close,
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
              Child: const Icon(fluent.FluentIcons.refresh, size: 14),
            ),
          )
        else
          IconButton(
            tooltip: '刷新设备',
            onPressed: Model.Busy('devices')
                ? null
                : () => Model.Run('devices', 'discover'),
            icon: const WorkspaceIcon(Icons.refresh, SizeValue: 18),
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
        ? const Icon(fluent.FluentIcons.more, size: 15)
        : const Icon(Icons.more_horiz),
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
              fluent.FluentIcons.t_v_monitor,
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
          leading: const WorkspaceGlyph(Icons.monitor_outlined, SizeValue: 30),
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
                    Icons.push_pin_outlined,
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
                  icon: const Icon(Icons.add, size: 17),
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

class _FirstRun extends StatelessWidget {
  const _FirstRun({
    required this.Add,
    required this.Receive,
    required this.Accepting,
  });

  final VoidCallback? Add, Receive;
  final bool Accepting;

  @override
  Widget build(BuildContext Context) {
    Widget Tile({
      required IconData IconValue,
      required String Title,
      required String Detail,
      required Widget Action,
      required bool Compact,
    }) {
      final Fluent = fluent.FluentTheme.of(Context);
      final T = FluentTokens.FromContext(Context);
      final IconView = Icon(IconValue, size: 20, color: T.Accent);
      return WinUiSurface(
        PaddingValue: EdgeInsets.all(Compact ? 16 : 20),
        Child: Compact
            ? Row(
                children: [
                  Container(
                    width: 38,
                    height: 38,
                    decoration: BoxDecoration(
                      color: T.AccentSubtle,
                      borderRadius: BorderRadius.circular(8),
                      border: Border.all(color: T.AccentBorder),
                    ),
                    child: Center(child: IconView),
                  ),
                  const SizedBox(width: 14),
                  Expanded(
                    child: Column(
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        Text(Title, style: Fluent.typography.bodyStrong),
                        const SizedBox(height: 2),
                        Text(Detail, style: Fluent.typography.caption),
                      ],
                    ),
                  ),
                  const SizedBox(width: 12),
                  Action,
                ],
              )
            : Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                mainAxisAlignment: MainAxisAlignment.spaceBetween,
                children: [
                  Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      Container(
                        width: 36,
                        height: 36,
                        decoration: BoxDecoration(
                          color: T.AccentSubtle,
                          borderRadius: BorderRadius.circular(8),
                          border: Border.all(color: T.AccentBorder),
                        ),
                        child: Center(child: IconView),
                      ),
                      const SizedBox(height: 14),
                      Text(Title, style: Fluent.typography.bodyStrong),
                      const SizedBox(height: 5),
                      Text(Detail, style: Fluent.typography.caption),
                    ],
                  ),
                  Padding(
                    padding: const EdgeInsets.only(top: 16),
                    child: Action,
                  ),
                ],
              ),
      );
    }

    Widget Connect({bool Compact = false}) => Tile(
      IconValue: fluent.FluentIcons.t_v_monitor,
      Title: '连接另一台电脑',
      Detail: '开启接收的同网设备会自动出现，也可以使用对方的添加码。',
      Action: WinUiButton(
        Label: '添加设备',
        Accent: true,
        OnPressed: Add,
        Child: Row(
          mainAxisSize: MainAxisSize.min,
          children: const [
            Icon(fluent.FluentIcons.add, size: 12),
            SizedBox(width: 8),
            Text('添加设备'),
          ],
        ),
      ),
      Compact: Compact,
    );
    if (Receive == null) return Connect();
    Widget Listen({bool Compact = false}) => Tile(
      IconValue: fluent.FluentIcons.share,
      Title: '让别人连接这台电脑',
      Detail: Accepting ? '接收已开启，可以生成添加码。' : '开启接收后，可以生成限时添加码。',
      Action: WinUiButton(Label: '管理本机接收', OnPressed: Receive),
      Compact: Compact,
    );
    return LayoutBuilder(
      builder: (Context, Bounds) {
        final Split =
            Bounds.maxWidth >= 660 * MediaQuery.textScalerOf(Context).scale(1);
        if (Split) {
          return IntrinsicHeight(
            child: Row(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                Expanded(child: Connect()),
                const SizedBox(width: 14),
                Expanded(child: Listen()),
              ],
            ),
          );
        }
        final Compact =
            Bounds.maxWidth >= 394 * MediaQuery.textScalerOf(Context).scale(1);
        return Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            Connect(Compact: Compact),
            const SizedBox(height: 12),
            Listen(Compact: Compact),
          ],
        );
      },
    );
  }
}

class ReceiveControls extends StatefulWidget {
  const ReceiveControls(
    this.Model, {
    super.key,
    required this.ConfigureHub,
    this.Windowed = false,
    this.RevokeMobile,
  });
  final WorkspaceController Model;
  final VoidCallback ConfigureHub;
  final bool Windowed;
  final DeviceAction? RevokeMobile;

  @override
  State<ReceiveControls> createState() => _ReceiveControlsState();
}

class _ReceiveControlsState extends State<ReceiveControls> {
  // Hub 数字码和 Windows 安装版代理只提供 2 分钟的短期码。
  static const _ShortCodeSeconds = 120;
  // 便携版局域网码。0 表示永久有效，-1 表示自定义，正数为秒数。
  int _TtlPreset = 0;
  final _CustomValue = TextEditingController(text: '24');
  String _CustomUnit = 'hours'; // minutes | hours | days

  @override
  void dispose() {
    _CustomValue.dispose();
    super.dispose();
  }

  int? _ResolveDurationSeconds() {
    if (_TtlPreset >= 0) return _TtlPreset;
    final Raw = int.tryParse(_CustomValue.text.trim()) ?? 0;
    if (Raw <= 0) return null;
    final Factor = switch (_CustomUnit) {
      'minutes' => 60,
      'days' => 86400,
      _ => 3600,
    };
    // 原生运行时达到 50 年会转为永久码，不把用户指定的期限静默改成永久。
    const PermanentThreshold = 50 * 365 * 86400;
    return Raw < PermanentThreshold ~/ Factor ? Raw * Factor : null;
  }

  Widget _PairingOptions({
    required bool Enabled,
    required bool Relay,
    required bool Lan,
  }) {
    final Model = widget.Model;
    final View = Model.View!;
    final Duration = View.CanChooseLanCodeDuration
        ? _ResolveDurationSeconds()
        : _ShortCodeSeconds;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        if (Relay || !Lan)
          WinUiSettingsCard(
            IconWidget: const Icon(fluent.FluentIcons.globe, size: 18),
            Title: '中继添加码',
            Description: !View.Accepting
                ? '开启接收后可生成 2 分钟有效的添加码。'
                : View.AutoApprovesPairing
                ? '2 分钟内有效，持码者可自动配对并远控'
                : '通过中继接收连接，2 分钟内有效',
            Trailing: WinUiButton(
              Label: '生成添加码',
              Accent: true,
              OnPressed: Enabled && Relay
                  ? () => Model.Run('code', 'makeCode', {
                      'public': true,
                      'durationSeconds': _ShortCodeSeconds,
                      'reusable': false,
                    })
                  : null,
            ),
          ),
        if (Lan)
          WinUiSettingsCard(
            IconWidget: const FluentLineIcon(
              FluentLineGlyph.QrCode,
              SizeValue: 18,
            ),
            Title: Relay || !View.CanChooseLanCodeDuration
                ? '局域网添加码'
                : '添加码有效期',
            Description: !View.Accepting
                ? '开启接收后可生成添加码。'
                : View.AutoApprovesPairing
                ? '同一局域网内，持码者可自动配对并远控'
                : View.CanChooseLanCodeDuration
                ? '接收同一局域网的连接'
                : '仅限同一局域网，2 分钟内有效',
            Footer: View.CanChooseLanCodeDuration
                ? _BuildTtlSelector(context)
                : null,
            Trailing: WinUiButton(
              Label: Relay ? '生成局域网添加码' : '生成添加码',
              Accent: !Relay,
              OnPressed: Enabled && Duration != null
                  ? () => Model.Run('code', 'makeCode', {
                      'public': false,
                      if (Duration > 0 && View.CanChooseLanCodeDuration) ...{
                        'durationSeconds': Duration,
                        'reusable': true,
                      },
                    })
                  : null,
            ),
          ),
      ],
    );
  }

  Widget _BuildTtlSelector(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        WinUiSegmentedControl<int>(
          Segments: const [
            (Value: 0, Label: '永久有效', Icon: null),
            (Value: 600, Label: '10 分钟', Icon: null),
            (Value: 3600, Label: '1 小时', Icon: null),
            (Value: 86400, Label: '24 小时', Icon: null),
            (Value: 604800, Label: '7 天', Icon: null),
            (Value: -1, Label: '自定义', Icon: null),
          ],
          Selected: _TtlPreset,
          OnChanged: (Value) => setState(() => _TtlPreset = Value),
        ),
        if (_TtlPreset == -1) ...[
          const SizedBox(height: 10),
          Wrap(
            spacing: 10,
            runSpacing: 8,
            crossAxisAlignment: WrapCrossAlignment.center,
            children: [
              SizedBox(
                width: 104,
                child: fluent.TextBox(
                  controller: _CustomValue,
                  keyboardType: TextInputType.number,
                  inputFormatters: [FilteringTextInputFormatter.digitsOnly],
                  placeholder: '正整数',
                  onChanged: (_) => setState(() {}),
                ),
              ),
              WinUiSegmentedControl<String>(
                Selected: _CustomUnit,
                Segments: const [
                  (Value: 'minutes', Label: '分钟', Icon: null),
                  (Value: 'hours', Label: '小时', Icon: null),
                  (Value: 'days', Label: '天', Icon: null),
                ],
                OnChanged: (Value) => setState(() => _CustomUnit = Value),
              ),
              if (_ResolveDurationSeconds() == null)
                Text(
                  '请输入正整数，有效期须短于 50 年',
                  style: TextStyle(fontSize: 12, color: T.Danger),
                ),
            ],
          ),
        ],
      ],
    );
  }

  @override
  Widget build(BuildContext Context) {
    final Model = widget.Model;
    final ConfigureHub = widget.ConfigureHub;
    final Windowed = widget.Windowed;
    final RevokeMobile = widget.RevokeMobile;
    final View = Model.View!;
    if (View.InstalledReception) {
      return Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          if (Windowed)
            WinUiSettingsCard(
              IconWidget: const FluentLineIcon(
                FluentLineGlyph.Receive,
                SizeValue: 18,
              ),
              Title: '由 Windows 服务管理',
              Description: '在被控电脑上确认新的连接请求。',
              Trailing: WinUiButton(
                Label: '打开被控端管理',
                Accent: true,
                OnPressed: Model.Busy('accept')
                    ? null
                    : () => Model.Run('accept', 'openInstalledReceiver'),
              ),
            )
          else ...[
            const Text('本机接收由 Windows 服务管理。新会话在被控机上确认。'),
            const SizedBox(height: 10),
            FilledButton(
              onPressed: Model.Busy('accept')
                  ? null
                  : () => Model.Run('accept', 'openInstalledReceiver'),
              child: const Text('打开被控端管理'),
            ),
          ],
          CommandIssue(Model, 'accept'),
        ],
      );
    }
    final CanMakeCode =
        View.Accepting &&
        !View.PairingCodePending &&
        View.PairingCode.isEmpty &&
        View.Approval == null &&
        !Model.Busy('code');
    final RouteMode = View.Network?.RouteMode;
    final LanOnly = RouteMode == 'lan';
    final HubEnabled = View.Hub['enabled'] == true;
    final UseRelay = !LanOnly && HubEnabled && View.Hub['online'] == true;
    final RelayOnly =
        HubEnabled && const {'relay', 'proxy'}.contains(RouteMode);
    final LanRestricted = View.LanPairingRestricted && !LanOnly;
    final CanUseLan = !RelayOnly && !LanRestricted;
    final HasPairingRoute = UseRelay || CanUseLan;
    final Content = Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        if (!Windowed) const Divider(height: 1),
        if (View.InstalledReceiverAvailable)
          InlineNotice(
            '操作管理员窗口时，请使用安装版接收端。',
            ActionLabel: '打开安装版接收管理',
            Action: Model.Busy('accept')
                ? null
                : () => Model.Run('accept', 'openInstalledReceiver'),
          ),
        if (Windowed) ...[
          Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              WinUiToggleCard(
                IconWidget: const FluentLineIcon(
                  FluentLineGlyph.Receive,
                  SizeValue: 18,
                ),
                Title: '允许远控',
                Description:
                    '${View.Machine} · ${UseRelay ? (CanUseLan ? '局域网直连 · 中继在线' : '仅中继在线') : (CanUseLan ? '局域网直连' : '等待可用路由')}',
                Value: View.Accepting,
                OnChanged: Model.Busy('accept')
                    ? null
                    : (Enabled) => Model.Run('accept', 'accept', {
                        'enabled': Enabled,
                        'interface': Model.SelectedInterface,
                      }),
              ),
              CommandIssue(Model, 'accept'),
              CommandIssue(Model, 'code'),
              if (View.PairingCodePending)
                InlineNotice(
                  '正在申请数字添加码…',
                  ActionLabel: '取消',
                  Action: Model.Busy('code')
                      ? null
                      : () => Model.Run('code', 'cancelCode'),
                )
              else if (View.PairingCode.isNotEmpty)
                Padding(
                  padding: const EdgeInsets.only(bottom: 10),
                  child: WinUiSurface(
                    Elevated: false,
                    PaddingValue: const EdgeInsets.fromLTRB(16, 14, 16, 14),
                    Child: _PairingCode(
                      key: ValueKey(View.PairingCode),
                      Value: View.PairingCode,
                      Seconds: View.PairingSeconds,
                      Permanent: View.PairingPermanent,
                      Reusable: View.PairingReusable,
                      AutoApprovesPairing: View.AutoApprovesPairing,
                      Windowed: true,
                      Cancel: Model.Busy('code')
                          ? null
                          : () => Model.Run('code', 'cancelCode'),
                    ),
                  ),
                )
              else if (View.Accepting && !HasPairingRoute)
                InlineNotice(
                  LanRestricted ? '当前网络的防火墙阻止所有入站连接，请通过中继配对。' : '中继尚未就绪。',
                  ActionLabel:
                      View.SupportsHub && !View.SupportsUnattendedAccess
                      ? '设置中继'
                      : null,
                  Action: View.SupportsHub && !View.SupportsUnattendedAccess
                      ? ConfigureHub
                      : null,
                )
              else
                _PairingOptions(
                  Enabled: CanMakeCode,
                  Relay: UseRelay,
                  Lan: CanUseLan,
                ),
              if (View.VirtualAvailable || View.VirtualStatus != null) ...[
                WinUiSettingsCard(
                  IconWidget: const FluentLineIcon(
                    FluentLineGlyph.MyDevices,
                    SizeValue: 18,
                  ),
                  Title: '独立虚拟屏幕',
                  Description: View.VirtualAvailable
                      ? '按手机屏幕比例显示，支持独立桌面'
                      : View.VirtualStatus ==
                            WorkspaceDisplayStatus.DriverMissing
                      ? '使用独立屏幕需要安装 SudoVDA 驱动'
                      : (VirtualDriverNotice(View.VirtualStatus) ??
                            '正在检测虚拟屏驱动状态'),
                  Trailing: View.VirtualAvailable
                      ? const WinUiStatusBadge(Label: '已就绪', Active: true)
                      : View.VirtualStatus ==
                                WorkspaceDisplayStatus.DriverMissing &&
                            View.VirtualInstallerAvailable
                      ? WinUiButton(
                          Label: Model.Busy('virtualInstall')
                              ? '正在安装…'
                              : '一键安装驱动',
                          Accent: true,
                          Compact: true,
                          OnPressed: Model.Busy('virtualInstall')
                              ? null
                              : () => Model.Run(
                                  'virtualInstall',
                                  'installVirtualDisplay',
                                ),
                        )
                      : WinUiButton(
                          Label: '重新检测',
                          Compact: true,
                          OnPressed: Model.Busy('virtualInstall')
                              ? null
                              : () => Model.Run(
                                  'virtualInstall',
                                  'refreshVirtualDisplay',
                                ),
                        ),
                ),
                CommandIssue(Model, 'virtualInstall'),
              ],
              if (View.SupportsHub) ...[
                const SectionLabel('连接选项'),
                WinUiSettingsCard(
                  IconWidget: const Icon(fluent.FluentIcons.globe, size: 18),
                  Title: '自建中继',
                  Description: HubEnabled
                      ? (View.Hub['online'] == true ? '已上线' : '等待上线')
                      : '未启用',
                  Trailing: WinUiButton(
                    Label: '中继设置',
                    OnPressed: ConfigureHub,
                  ),
                ),
              ],
              if (View.Terminals.isNotEmpty) ...[
                const SectionLabel('活跃终端'),
                for (final Terminal in View.Terminals)
                  WinUiSettingsCard(
                    IconWidget: const Icon(
                      fluent.FluentIcons.command_prompt,
                      size: 18,
                    ),
                    Title:
                        '${Terminal['peer']} · PowerShell ${Terminal['pid']}',
                    Description: Terminal['attached'] == true
                        ? '已连接'
                        : '已分离，最多保留 10 分钟',
                    Trailing: WinUiButton(
                      Label: '结束终端',
                      Danger: true,
                      OnPressed: Model.Busy('terminal')
                          ? null
                          : () => Model.Run('terminal', 'endTerminal', {
                              'id': Terminal['id'],
                            }),
                    ),
                  ),
                CommandIssue(Model, 'terminal'),
              ],
              if (RevokeMobile != null &&
                  View.MobileControllers.isNotEmpty) ...[
                const SectionLabel('已授权移动主控'),
                for (final Mobile in View.MobileControllers) ...[
                  WinUiSettingsCard(
                    IconWidget: OsDeviceIcon(Mobile.System, SizeValue: 18),
                    Title: Mobile.Name,
                    Description: Mobile.Trusted ? '已配对，可连接此电脑' : '同账号移动设备',
                    Trailing: Mobile.Trusted
                        ? WinUiButton(
                            Label: '撤销配对',
                            Danger: true,
                            Subtle: true,
                            Compact: true,
                            OnPressed: () => RevokeMobile(Mobile, 'revoke'),
                          )
                        : null,
                  ),
                  CommandIssue(Model, 'device-${Mobile.Id}'),
                ],
              ],
            ],
          ),
        ] else ...[
          SwitchListTile(
            contentPadding: EdgeInsets.zero,
            title: const Text('允许远控'),
            subtitle: Text(View.Machine),
            value: View.Accepting,
            onChanged: Model.Busy('accept')
                ? null
                : (Enabled) => Model.Run('accept', 'accept', {
                    'enabled': Enabled,
                    'interface': Model.SelectedInterface,
                  }),
          ),
          CommandIssue(Model, 'accept'),
          if (View.SupportsHub)
            ListTile(
              contentPadding: EdgeInsets.zero,
              title: const Text('自建中继'),
              subtitle: Text(
                HubEnabled
                    ? (View.Hub['online'] == true ? '已上线' : '等待上线')
                    : '未启用',
              ),
              trailing: TextButton(
                onPressed: ConfigureHub,
                child: const Text('中继设置'),
              ),
            ),
          const Divider(height: 1),
          const SizedBox(height: 14),
          CommandIssue(Model, 'code'),
          for (final Terminal in View.Terminals)
            ListTile(
              title: Text(
                '${Terminal['peer']} · PowerShell ${Terminal['pid']}',
              ),
              subtitle: Text(
                Terminal['attached'] == true ? '已连接' : '已分离，最多保留 10 分钟',
              ),
              trailing: TextButton(
                onPressed: () => Model.Run('terminal', 'endTerminal', {
                  'id': Terminal['id'],
                }),
                child: const Text('结束终端'),
              ),
            ),
          if (View.PairingCodePending)
            InlineNotice(
              '正在申请数字添加码…',
              ActionLabel: '取消',
              Action: Model.Busy('code')
                  ? null
                  : () => Model.Run('code', 'cancelCode'),
            )
          else if (View.PairingCode.isNotEmpty)
            _PairingCode(
              key: ValueKey(View.PairingCode),
              Value: View.PairingCode,
              Seconds: View.PairingSeconds,
              Permanent: View.PairingPermanent,
              Reusable: View.PairingReusable,
              Cancel: Model.Busy('code')
                  ? null
                  : () => Model.Run('code', 'cancelCode'),
            )
          else if (View.Accepting && !HasPairingRoute)
            InlineNotice(
              LanRestricted ? '当前网络的防火墙阻止所有入站连接，请通过中继配对。' : '中继尚未就绪。',
              ActionLabel: View.SupportsHub && !View.SupportsUnattendedAccess
                  ? '设置中继'
                  : null,
              Action: View.SupportsHub && !View.SupportsUnattendedAccess
                  ? ConfigureHub
                  : null,
            )
          else ...[
            Wrap(
              spacing: 8,
              runSpacing: 6,
              children: [
                FilledButton(
                  onPressed: CanMakeCode
                      ? () =>
                            Model.Run('code', 'makeCode', {'public': UseRelay})
                      : null,
                  child: const Text('生成添加码'),
                ),
                if (UseRelay && CanUseLan)
                  OutlinedButton(
                    onPressed: CanMakeCode
                        ? () => Model.Run('code', 'makeCode', {'public': false})
                        : null,
                    child: const Text('生成局域网添加码'),
                  ),
              ],
            ),
            Padding(
              padding: const EdgeInsets.only(top: 8),
              child: Text(
                !View.Accepting
                    ? '开启接收后可生成添加码。'
                    : UseRelay
                    ? '通过中继接收连接'
                    : '接收同一局域网的连接',
                style: TextStyle(
                  color: Theme.of(Context).colorScheme.onSurfaceVariant,
                ),
              ),
            ),
          ],
          const SizedBox(height: 14),
        ],
      ],
    );
    return Content;
  }
}

class _PairingCode extends StatefulWidget {
  const _PairingCode({
    super.key,
    required this.Value,
    required this.Seconds,
    required this.Cancel,
    this.Permanent = false,
    this.Reusable = false,
    this.AutoApprovesPairing = false,
    this.Windowed = false,
  });

  final String Value;
  final int Seconds;
  final VoidCallback? Cancel;
  final bool Permanent;
  final bool Reusable;
  final bool AutoApprovesPairing;
  final bool Windowed;

  @override
  State<_PairingCode> createState() => _PairingCodeState();
}

class _PairingCodeState extends State<_PairingCode> {
  bool _Copied = false;
  bool _ShowQr = false;
  late final Widget _Qr = PairingQr(widget.Value);
  late final int _InitialSeconds = widget.Seconds;
  String? _CopyError;

  Future<void> _Copy() async {
    try {
      await Clipboard.setData(ClipboardData(text: widget.Value));
      if (mounted) {
        setState(() {
          _Copied = true;
          _CopyError = null;
        });
      }
    } on PlatformException {
      if (mounted) {
        setState(() {
          _CopyError = '无法复制，可选中添加码后手动复制。';
        });
      }
    }
  }

  String _DurationCaption(String Route) {
    if (widget.Permanent || widget.Seconds < 0) {
      return '${Route}添加码 · 永久有效';
    }
    if (widget.Seconds <= 120) {
      return '${Route}添加码 · 剩余 ${widget.Seconds} 秒';
    }
    if (widget.Seconds < 3600) {
      return '${Route}添加码 · 剩余 ${widget.Seconds ~/ 60} 分 ${widget.Seconds % 60} 秒';
    }
    final Days = widget.Seconds ~/ 86400;
    final Hours = (widget.Seconds % 86400) ~/ 3600;
    final Minutes = (widget.Seconds % 3600) ~/ 60;
    if (Days > 0) {
      return '${Route}添加码 · 剩余 $Days 天 $Hours 小时';
    }
    return '${Route}添加码 · 剩余 $Hours 小时 $Minutes 分钟';
  }

  @override
  Widget build(BuildContext Context) {
    final Route = widget.Value.startsWith('LR1:') ? '局域网' : '中继';
    final Numeric = RegExp(r'^[0-9]{8}$').hasMatch(widget.Value);
    final Caption = _DurationCaption(Route);
    final IsPermanent = widget.Permanent || widget.Seconds < 0;
    if (widget.Windowed) {
      final T = FluentTokens.FromContext(Context);
      final Progress = _InitialSeconds > 0
          ? (widget.Seconds / _InitialSeconds).clamp(0.0, 1.0)
          : 0.0;
      return Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Row(
            children: [
              Icon(fluent.FluentIcons.q_r_code, size: 16, color: T.Ink),
              const SizedBox(width: 10),
              Expanded(
                child: Text(
                  Caption,
                  style: TextStyle(
                    fontSize: 13.5,
                    fontWeight: FontWeight.w400,
                    color: T.Ink,
                    fontFeatures: const [FontFeature.tabularFigures()],
                  ),
                ),
              ),
              Text(
                widget.Reusable || IsPermanent ? '可重复使用' : '一次性',
                style: TextStyle(fontSize: 12, color: T.InkSecondary),
              ),
            ],
          ),
          if (widget.AutoApprovesPairing) ...[
            const SizedBox(height: 6),
            Text(
              '配对后可直接远控本机，请只将添加码发给可信的人。',
              style: TextStyle(fontSize: 12, color: T.InkSecondary),
            ),
          ],
          if (!IsPermanent) ...[
            const SizedBox(height: 10),
            ClipRRect(
              borderRadius: BorderRadius.circular(1.5),
              child: LinearProgressIndicator(
                value: Progress,
                minHeight: 2.5,
                backgroundColor: T.DividerStroke,
                valueColor: AlwaysStoppedAnimation(T.Accent),
              ),
            ),
          ],
          const SizedBox(height: 14),
          Container(
            padding: EdgeInsets.symmetric(
              horizontal: 14,
              vertical: Numeric ? 16 : 12,
            ),
            decoration: BoxDecoration(
              color: T.CardSecondary,
              borderRadius: BorderRadius.circular(4),
              border: Border.all(color: T.CardStroke),
            ),
            child: Center(
              child: SelectableText(
                widget.Value,
                textAlign: Numeric ? TextAlign.center : TextAlign.start,
                style: TextStyle(
                  fontFamily: 'Consolas',
                  fontSize: Numeric ? 24 : 12.5,
                  letterSpacing: Numeric ? 4 : 0.2,
                  fontWeight: Numeric ? FontWeight.w700 : FontWeight.w400,
                  color: T.Ink,
                ),
              ),
            ),
          ),
          const SizedBox(height: 12),
          Wrap(
            spacing: 8,
            runSpacing: 6,
            children: [
              WinUiButton(
                Label: _Copied ? '已复制' : '复制添加码',
                Accent: true,
                Compact: true,
                OnPressed: _Copy,
                Child: Row(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    Icon(
                      _Copied
                          ? fluent.FluentIcons.check_mark
                          : fluent.FluentIcons.copy,
                      size: 12,
                    ),
                    const SizedBox(width: 6),
                    Text(_Copied ? '已复制' : '复制添加码'),
                  ],
                ),
              ),
              WinUiButton(
                Label: _ShowQr ? '收起二维码' : '手机扫码',
                Compact: true,
                OnPressed: () => setState(() => _ShowQr = !_ShowQr),
              ),
              WinUiButton(
                Label: '使添加码失效',
                Subtle: true,
                Compact: true,
                OnPressed: widget.Cancel,
              ),
            ],
          ),
          if (_ShowQr) ...[
            const SizedBox(height: 12),
            Center(
              child: Container(
                padding: const EdgeInsets.all(10),
                decoration: BoxDecoration(
                  color: Colors.white,
                  borderRadius: BorderRadius.circular(8),
                  border: Border.all(color: T.CardStroke),
                ),
                child: _Qr,
              ),
            ),
          ],
          if (_CopyError case final Error?) ...[
            const SizedBox(height: 8),
            InlineNotice(Error, Error: true),
          ],
        ],
      );
    }
    final ColorsValue = Theme.of(Context).colorScheme;
    return Padding(
      padding: const EdgeInsets.only(top: 12),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Text(Caption, style: TextStyle(color: ColorsValue.onSurfaceVariant)),
          const SizedBox(height: 8),
          DecoratedBox(
            decoration: BoxDecoration(
              color: ColorsValue.surfaceContainerHigh,
              borderRadius: BorderRadius.circular(8),
            ),
            child: Padding(
              padding: const EdgeInsets.all(10),
              child: SelectableText(
                widget.Value,
                style: const TextStyle(fontFamily: 'Consolas', fontSize: 12),
              ),
            ),
          ),
          const SizedBox(height: 4),
          Wrap(
            spacing: 6,
            children: [
              TextButton.icon(
                onPressed: _Copy,
                icon: Icon(
                  _Copied ? Icons.check : Icons.copy_outlined,
                  size: 15,
                ),
                label: Text(_Copied ? '已复制' : '复制添加码'),
              ),
              TextButton(onPressed: widget.Cancel, child: const Text('使添加码失效')),
              TextButton(
                onPressed: () => setState(() => _ShowQr = !_ShowQr),
                child: Text(_ShowQr ? '收起二维码' : '手机扫码'),
              ),
            ],
          ),
          if (_ShowQr) Center(child: _Qr),
          if (_CopyError case final Error?) InlineNotice(Error, Error: true),
        ],
      ),
    );
  }
}

enum _Category { Control, Network, Device, Account }

class SettingsRows extends StatelessWidget {
  const SettingsRows(
    this.Model, {
    super.key,
    required this.Hub,
    required this.Technical,
    required this.Certificate,
    this.Windowed = false,
    this.Appearance = ThemeMode.system,
    this.ChangeAppearance,
    this.AppearanceIssue,
    this.NetworkPreferencesValue,
    this.ClipboardPreferencesValue,
    this.Account,
  });
  final WorkspaceController Model;
  final VoidCallback Hub, Technical, Certificate;
  final bool Windowed;
  final ThemeMode Appearance;
  final ValueChanged<ThemeMode>? ChangeAppearance;
  final String? AppearanceIssue;
  final NetworkPreferences? NetworkPreferencesValue;
  final ClipboardPreferences? ClipboardPreferencesValue;
  final Widget? Account;

  Widget _Row(
    IconData IconValue,
    String Title,
    String? Detail,
    VoidCallback? Open,
  ) => Windowed
      ? WinUiSettingsCard(
          IconWidget: WorkspaceGlyph(IconValue),
          Title: Title,
          Description: Detail,
          OnTap: Open,
        )
      : ListTile(
          contentPadding: EdgeInsets.zero,
          leading: WorkspaceIcon(IconValue),
          title: Text(Title),
          subtitle: Detail == null ? null : Text(Detail),
          trailing: Open == null
              ? null
              : const WorkspaceIcon(Icons.chevron_right, SizeValue: 18),
          onTap: Open,
        );

  @override
  Widget build(BuildContext Context) {
    final View = Model.View!;
    final Receiving = View.SupportsHosting && View.SupportsEvents;
    final HostSession = View.Ready && View.Hosting;
    final Pin = View.Hub['localPin'] is String
        ? View.Hub['localPin'] as String
        : null;
    final Network = View.Network;
    final NetworkEditor =
        NetworkPreferencesValue ??
        (Network != null && Network.HasOptions
            ? NetworkPreferences(
                Value: Network,
                OnSave: (Changes) => Model.Submit('network', Changes),
              )
            : null);

    if (Windowed) {
      final T = FluentTokens.FromContext(Context);
      final HubOnline = View.Hub['online'] == true;
      final HubStatus = HubOnline
          ? '已注册'
          : View.Hub['enabled'] == true
          ? (View.Accepting ? '等待服务注册' : '可发起中转连接')
          : '尚未启用';
      final QualityMode = View.Quality.Mode;
      final QualityDesc = switch (QualityMode) {
        'performance' => '跟随远端分辨率，自动选择编码器',
        'compatibility' => '使用 H.264 编码，优先保留原分辨率',
        _ => '当前使用自定义画质 · ${View.Quality.Summary}',
      };

      final GeneralRows = <Widget>[
        Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            WinUiSettingsRow(
              IconValue: fluent.FluentIcons.color,
              Title: '界面主题',
              Description: '应用于主窗口和远控会话',
              Trailing: WinUiThemePicker(
                Selected: Appearance,
                OnChanged: ChangeAppearance,
              ),
            ),
            if (AppearanceIssue case final Issue?)
              Padding(
                padding: const EdgeInsets.fromLTRB(18, 0, 18, 12),
                child: InlineNotice(Issue, Error: true),
              ),
          ],
        ),
        if (QualityMode != null)
          Column(
            mainAxisSize: MainAxisSize.min,
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              WinUiSettingsRow(
                IconValue: fluent.FluentIcons.this_p_c,
                Title: '默认画质',
                Description: QualityDesc,
                Trailing: WinUiSegmentedControl<String?>(
                  Selected:
                      QualityMode == 'performance' ||
                          QualityMode == 'compatibility'
                      ? QualityMode
                      : null,
                  OnChanged: Model.Busy('quality')
                      ? null
                      : (Next) {
                          if (Next != null && Next != QualityMode) {
                            Model.Run('quality', 'quality', {'mode': Next});
                          }
                        },
                  Segments: const [
                    (Value: 'performance', Label: '高性能', Icon: null),
                    (Value: 'compatibility', Label: '兼容模式', Icon: null),
                  ],
                ),
              ),
              Padding(
                padding: const EdgeInsets.symmetric(horizontal: 18),
                child: CommandIssue(Model, 'quality'),
              ),
            ],
          ),
        if (Receiving && HostSession && ClipboardPreferencesValue != null)
          Padding(
            padding: const EdgeInsets.symmetric(horizontal: 18, vertical: 10),
            child: ClipboardPreferencesValue!,
          ),
        if (View.FileLimitKbps case final Limit?)
          _FileLimitControl(
            Model: Model,
            Limit: Limit,
            File: View.File,
            Windowed: true,
          ),
      ];

      final NetworkRows = <Widget>[
        if (View.SupportsHosting && View.Interfaces.isNotEmpty)
          WinUiSettingsRow(
            IconValue: fluent.FluentIcons.network_tower,
            Title: '局域网接口',
            Description: View.Accepting ? '关闭本机接收后可更换接口' : '选择本机接收与发现使用的网卡',
            Trailing: ConstrainedBox(
              constraints: const BoxConstraints(maxWidth: 224),
              child: fluent.ComboBox<String>(
                value: View.Interfaces.contains(Model.SelectedInterface)
                    ? Model.SelectedInterface
                    : null,
                placeholder: Align(
                  alignment: Alignment.centerLeft,
                  child: Text(
                    '选择接口',
                    style: TextStyle(fontSize: 13, color: T.InkSecondary),
                  ),
                ),
                icon: SizedBox(
                  width: 10,
                  height: 10,
                  child: CustomPaint(
                    painter: _ChevronDownPainter(T.InkSecondary),
                  ),
                ),
                isExpanded: true,
                items: [
                  for (final Address in View.Interfaces)
                    fluent.ComboBoxItem<String>(
                      value: Address,
                      child: Text(
                        Address,
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(fontSize: 13, color: T.Ink),
                      ),
                    ),
                ],
                onChanged: View.Accepting ? null : Model.ChooseInterface,
              ),
            ),
          ),
        if (View.SupportsHub)
          WinUiSettingsRow(
            IconValue: fluent.FluentIcons.globe,
            Title: '自建服务',
            Description: '配置公网中继与跨网设备发现',
            Trailing: _SettingsNavTrailing(
              Label: HubStatus,
              DotColor: HubOnline ? T.Success : null,
            ),
            OnTap: Hub,
          ),
        if (NetworkEditor != null) NetworkEditor,
      ];

      final DeviceRows = <Widget>[
        WinUiSettingsRow(
          IconValue: fluent.FluentIcons.this_p_c,
          Title: '设备名称',
          Description: View.Accepting ? '本机接收已开启' : '当前设备在局域网中的标识',
          Trailing: Text(
            View.Machine,
            style: TextStyle(
              fontSize: 13.5,
              fontWeight: FontWeight.w500,
              color: T.InkSecondary,
            ),
          ),
        ),
        if (Pin != null && Pin.isNotEmpty)
          WinUiSettingsRow(
            IconValue: fluent.FluentIcons.certificate,
            Title: '本机证书',
            Description: View.SupportsHub ? '自建服务管理员登记时使用' : '查看此设备的证书指纹',
            Trailing: const _SettingsNavTrailing(Label: '查看指纹'),
            OnTap: Certificate,
          ),
        WinUiSettingsRow(
          IconValue: fluent.FluentIcons.diagnostic,
          Title: '连接诊断',
          Description: '查看会话阶段和服务消息',
          Trailing: const _SettingsNavTrailing(Label: '查看状态'),
          OnTap: Technical,
        ),
      ];

      return _WindowsSettings(
        Account: Account,
        General: GeneralRows,
        Network: NetworkRows,
        Device: DeviceRows,
      );
    }

    final Categories =
        <_Category, ({String Label, IconData Icon, List<Widget> Rows})>{
          if (Receiving && HostSession && ClipboardPreferencesValue != null)
            _Category.Control: (
              Label: '接收权限',
              Icon: Icons.shield_outlined,
              Rows: [ClipboardPreferencesValue!],
            ),
          _Category.Network: (
            Label: '网络',
            Icon: Icons.lan_outlined,
            Rows: [
              if (View.SupportsHosting && View.Interfaces.isNotEmpty)
                Padding(
                  padding: const EdgeInsets.symmetric(vertical: 10),
                  child: WorkspaceSelect<String>(
                    Label: '局域网接口',
                    Value: View.Interfaces.contains(Model.SelectedInterface)
                        ? Model.SelectedInterface
                        : null,
                    Hint: '选择接收使用的接口',
                    Items: [
                      for (final Address in View.Interfaces)
                        DropdownMenuItem(value: Address, child: Text(Address)),
                    ],
                    OnChanged: View.Accepting ? null : Model.ChooseInterface,
                  ),
                ),
              if (View.Accepting && View.Interfaces.isNotEmpty)
                const Text('关闭本机接收后可更换接口。'),
              if (View.SupportsHub)
                _Row(
                  Icons.public,
                  '自建服务',
                  View.Hub['online'] == true
                      ? '已注册'
                      : View.Hub['enabled'] == true
                      ? (View.Accepting ? '等待服务注册' : '可发起中转连接')
                      : '尚未启用',
                  Hub,
                ),
              if (NetworkEditor != null) NetworkEditor,
              if (View.FileLimitKbps case final Limit?)
                _FileLimitControl(Model: Model, Limit: Limit, File: View.File),
              _Row(
                Icons.monitor_heart_outlined,
                '连接诊断',
                '查看会话阶段和服务消息',
                Technical,
              ),
            ],
          ),
          _Category.Device: (
            Label: '本机设备',
            Icon: Icons.devices_outlined,
            Rows: [
              _Row(Icons.laptop_windows_outlined, '设备名称', View.Machine, null),
              if (Pin != null && Pin.isNotEmpty)
                _Row(
                  Icons.verified_user_outlined,
                  '本机证书',
                  View.SupportsHub ? '自建服务管理员登记时使用' : '查看此设备的证书指纹',
                  Certificate,
                ),
            ],
          ),
          if (Account case final Content?)
            _Category.Account: (
              Label: '账号',
              Icon: Icons.person_outline_rounded,
              Rows: [Content],
            ),
        };
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        for (final Group in Categories.values) ...[
          SectionLabel(Group.Label),
          const Divider(height: 1),
          ...Group.Rows,
        ],
      ],
    );
  }
}

class _FileLimitControl extends StatefulWidget {
  const _FileLimitControl({
    required this.Model,
    required this.Limit,
    required this.File,
    this.Windowed = false,
  });
  final WorkspaceController Model;
  final int Limit;
  final WorkspaceFile File;
  final bool Windowed;

  @override
  State<_FileLimitControl> createState() => _FileLimitControlState();
}

enum _SettingsSection { General, Network, Device }

/// 分组切换保持表单草稿，固定尺寸下默认页的常用选项均在首屏。
class _WindowsSettings extends StatefulWidget {
  const _WindowsSettings({
    required this.Account,
    required this.General,
    required this.Network,
    required this.Device,
  });

  final Widget? Account;
  final List<Widget> General, Network, Device;

  @override
  State<_WindowsSettings> createState() => _WindowsSettingsState();
}

class _WindowsSettingsState extends State<_WindowsSettings> {
  _SettingsSection _Section = _SettingsSection.General;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    final Sections = [
      (Value: _SettingsSection.General, Label: '常规', Rows: widget.General),
      if (widget.Network.isNotEmpty)
        (Value: _SettingsSection.Network, Label: '网络与服务', Rows: widget.Network),
      (Value: _SettingsSection.Device, Label: '本机与诊断', Rows: widget.Device),
    ];
    final Active =
        _Section == _SettingsSection.Network && widget.Network.isEmpty
        ? _SettingsSection.General
        : _Section;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        WinUiSelectorBar<_SettingsSection>(
          Selected: Active,
          OnChanged: (Value) => setState(() => _Section = Value),
          Segments: [
            for (final Group in Sections)
              (Value: Group.Value, Label: Group.Label, Icon: null),
          ],
        ),
        const SizedBox(height: 14),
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
            child: SlideTransition(
              position: Tween<Offset>(
                begin: const Offset(0, 0.015),
                end: Offset.zero,
              ).animate(Anim),
              child: Child,
            ),
          ),
          child: () {
            final Group = Sections.firstWhere(
              (Item) => Item.Value == Active,
              orElse: () => Sections.first,
            );
            return Column(
              key: ValueKey(Group.Value),
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                if (Group.Value == _SettingsSection.General &&
                    widget.Account != null) ...[
                  widget.Account!,
                  const SizedBox(height: 12),
                ],
                WinUiSurface(
                  Child: Column(
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    children: [
                      for (var I = 0; I < Group.Rows.length; I++) ...[
                        if (I > 0)
                          Divider(
                            height: 1,
                            indent: 18,
                            endIndent: 18,
                            color: T.DividerStroke,
                          ),
                        Group.Rows[I],
                      ],
                    ],
                  ),
                ),
              ],
            );
          }(),
        ),
      ],
    );
  }
}

/// 设置导航行右侧状态与右箭头（替代笨重的小方框按钮）。
class _SettingsNavTrailing extends StatelessWidget {
  const _SettingsNavTrailing({required this.Label, this.DotColor});

  final String Label;
  final Color? DotColor;

  @override
  Widget build(BuildContext Context) {
    final T = FluentTokens.FromContext(Context);
    return Row(
      mainAxisSize: MainAxisSize.min,
      children: [
        if (DotColor != null) ...[
          Container(
            width: 7,
            height: 7,
            decoration: BoxDecoration(color: DotColor, shape: BoxShape.circle),
          ),
          const SizedBox(width: 7),
        ],
        Text(
          Label,
          style: TextStyle(
            fontSize: 13,
            fontWeight: FontWeight.w400,
            color: T.InkSecondary,
          ),
        ),
        const SizedBox(width: 8),
        SizedBox(
          width: 7,
          height: 12,
          child: CustomPaint(painter: _ChevronRightPainter(T.InkTertiary)),
        ),
      ],
    );
  }
}

class _ChevronRightPainter extends CustomPainter {
  const _ChevronRightPainter(this.ColorValue);
  final Color ColorValue;

  @override
  void paint(Canvas CanvasValue, Size SizeValue) {
    final Stroke = Paint()
      ..color = ColorValue
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1.35
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round;
    final P = Path()
      ..moveTo(1.2, 1.5)
      ..lineTo(SizeValue.width - 1.2, SizeValue.height / 2)
      ..lineTo(1.2, SizeValue.height - 1.5);
    CanvasValue.drawPath(P, Stroke);
  }

  @override
  bool shouldRepaint(covariant _ChevronRightPainter Old) =>
      Old.ColorValue != ColorValue;
}

class _ChevronDownPainter extends CustomPainter {
  const _ChevronDownPainter(this.ColorValue);
  final Color ColorValue;

  @override
  void paint(Canvas CanvasValue, Size SizeValue) {
    final Stroke = Paint()
      ..color = ColorValue
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1.35
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round;
    final P = Path()
      ..moveTo(1.5, 3.2)
      ..lineTo(SizeValue.width / 2, SizeValue.height - 3.0)
      ..lineTo(SizeValue.width - 1.5, 3.2);
    CanvasValue.drawPath(P, Stroke);
  }

  @override
  bool shouldRepaint(covariant _ChevronDownPainter Old) =>
      Old.ColorValue != ColorValue;
}

class _FileLimitControlState extends State<_FileLimitControl> {
  final _Kbps = TextEditingController();
  bool _Editing = false, _Auto = true, _Saving = false;
  String? _Error;

  @override
  void dispose() {
    _Kbps.dispose();
    super.dispose();
  }

  void _Edit() {
    setState(() {
      _Auto = widget.Limit == 0;
      _Kbps.text = _Auto ? '' : widget.Limit.toString();
      _Error = null;
      _Editing = true;
    });
  }

  Future<void> _Apply() async {
    if (_Saving) return;
    final Kbps = _Auto ? 0 : int.tryParse(_Kbps.text.trim());
    if (Kbps == null || (!_Auto && (Kbps < 32 || Kbps > 1000000))) {
      setState(() => _Error = '手动限速应为 32 至 1,000,000 Kbps。');
      return;
    }
    setState(() {
      _Saving = true;
      _Error = null;
    });
    final Issue = await widget.Model.Submit('fileLimit', {'kbps': Kbps});
    if (!mounted) return;
    setState(() {
      _Saving = false;
      _Error = Issue;
      _Editing = Issue != null;
    });
  }

  void _Cancel() {
    if (!_Saving) setState(() => _Editing = false);
  }

  @override
  Widget build(BuildContext Context) {
    final File = widget.File;
    final Measured = File.Moving && File.Kbps != null
        ? ' · 当前实测 ${File.Kbps} Kbps'
        : '';
    final Limit = widget.Limit == 0 ? '自动' : '${widget.Limit} Kbps';
    if (widget.Windowed) {
      final T = FluentTokens.FromContext(Context);
      return Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          WinUiSettingsRow(
            IconValue: fluent.FluentIcons.speed_high,
            Title: '文件传输限速',
            Description: Measured.isNotEmpty
                ? '限制单次文件传输带宽$Measured'
                : '设置文件传输的速度上限',
            Trailing: _Editing ? null : _SettingsNavTrailing(Label: Limit),
            OnTap: _Editing ? null : _Edit,
          ),
          if (_Editing)
            Container(
              margin: const EdgeInsets.fromLTRB(18, 0, 18, 14),
              padding: const EdgeInsets.all(14),
              decoration: BoxDecoration(
                color: T.SubCard,
                borderRadius: BorderRadius.circular(6),
                border: Border.all(color: T.DividerStroke),
              ),
              child: CallbackShortcuts(
                bindings: {
                  const SingleActivator(LogicalKeyboardKey.escape): _Cancel,
                  const SingleActivator(
                    LogicalKeyboardKey.enter,
                    control: true,
                  ): _Apply,
                },
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: [
                    Align(
                      alignment: Alignment.centerLeft,
                      child: WinUiSegmentedControl<bool>(
                        Selected: _Auto,
                        OnChanged: _Saving
                            ? null
                            : (V) => setState(() {
                                _Auto = V;
                                _Error = null;
                              }),
                        Segments: const [
                          (Value: true, Label: '自动', Icon: null),
                          (Value: false, Label: '手动', Icon: null),
                        ],
                      ),
                    ),
                    if (!_Auto)
                      Padding(
                        padding: const EdgeInsets.only(top: 10),
                        child: TextField(
                          controller: _Kbps,
                          enabled: !_Saving,
                          keyboardType: TextInputType.number,
                          textInputAction: TextInputAction.done,
                          onSubmitted: (_) => _Apply(),
                          decoration: const InputDecoration(
                            labelText: '文件上限（Kbps）',
                            helperText: '32 至 1,000,000 Kbps',
                          ),
                        ),
                      ),
                    if (_Error case final Issue?)
                      InlineNotice(Issue, Error: true),
                    const SizedBox(height: 10),
                    Wrap(
                      alignment: WrapAlignment.end,
                      spacing: 8,
                      children: [
                        WinUiButton(
                          Label: '取消',
                          Compact: true,
                          OnPressed: _Saving ? null : _Cancel,
                        ),
                        WinUiButton(
                          Label: '保存限速',
                          Accent: true,
                          Compact: true,
                          OnPressed: _Saving ? null : _Apply,
                        ),
                      ],
                    ),
                  ],
                ),
              ),
            ),
        ],
      );
    }
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        ListTile(
          contentPadding: EdgeInsets.zero,
          title: const Text('文件传输限速'),
          subtitle: Text('$Limit$Measured'),
          trailing: _Editing ? null : const Icon(Icons.edit_outlined, size: 18),
          onTap: _Editing ? null : _Edit,
        ),
        if (_Editing)
          CallbackShortcuts(
            bindings: {
              const SingleActivator(LogicalKeyboardKey.escape): _Cancel,
              const SingleActivator(LogicalKeyboardKey.enter, control: true):
                  _Apply,
            },
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                SegmentedButton<bool>(
                  segments: const [
                    ButtonSegment(value: true, label: Text('自动')),
                    ButtonSegment(value: false, label: Text('手动')),
                  ],
                  selected: {_Auto},
                  showSelectedIcon: false,
                  onSelectionChanged: _Saving
                      ? null
                      : (V) => setState(() {
                          _Auto = V.single;
                          _Error = null;
                        }),
                ),
                if (!_Auto)
                  Padding(
                    padding: const EdgeInsets.only(top: 10),
                    child: TextField(
                      controller: _Kbps,
                      enabled: !_Saving,
                      keyboardType: TextInputType.number,
                      textInputAction: TextInputAction.done,
                      onSubmitted: (_) => _Apply(),
                      decoration: const InputDecoration(
                        labelText: '文件上限（Kbps）',
                        helperText: '32 至 1,000,000 Kbps',
                      ),
                    ),
                  ),
                if (_Error case final Issue?) InlineNotice(Issue, Error: true),
                Padding(
                  padding: const EdgeInsets.symmetric(vertical: 8),
                  child: Wrap(
                    alignment: WrapAlignment.end,
                    spacing: 6,
                    children: [
                      TextButton(
                        onPressed: _Saving ? null : _Cancel,
                        child: const Text('取消'),
                      ),
                      FilledButton(
                        onPressed: _Saving ? null : _Apply,
                        child: const Text('保存限速'),
                      ),
                    ],
                  ),
                ),
              ],
            ),
          ),
      ],
    );
  }
}
