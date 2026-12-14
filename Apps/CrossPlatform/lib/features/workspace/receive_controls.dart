import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace.dart';
import '../../workspace_controller.dart';
import '../../workspace_widgets.dart';
import 'devices_sliver.dart';
import 'pairing_code_card.dart';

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
                    Child: PairingCodeCard(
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
              const SectionLabel('局域网远控手机'),
              WinUiSettingsCard(
                IconWidget: const Icon(fluent.FluentIcons.cell_phone, size: 18),
                Title: '手机真息屏被控激活',
                Description: '首次用 USB 连接手机并点击激活，授予自动无线调试权限并推送真息屏引擎，之后即可拔线局域网免批直连',
                Trailing: WinUiButton(
                  Label: Model.Busy('phoneHostActivate')
                      ? '正在激活…'
                      : '一键激活 USB 手机',
                  Accent: true,
                  Compact: true,
                  OnPressed: Model.Busy('phoneHostActivate')
                      ? null
                      : () => Model.Run(
                          'phoneHostActivate',
                          'activatePhoneHost',
                        ),
                ),
              ),
              CommandIssue(Model, 'phoneHostActivate'),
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
            PairingCodeCard(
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
