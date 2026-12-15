import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace_controller.dart';
import '../../workspace_icons.dart';
import '../../workspace_widgets.dart';
import 'windows_settings_panel.dart';

enum _Category { Network, Device, Account }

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
    this.Account,
  });
  final WorkspaceController Model;
  final VoidCallback Hub, Technical, Certificate;
  final bool Windowed;
  final ThemeMode Appearance;
  final ValueChanged<ThemeMode>? ChangeAppearance;
  final String? AppearanceIssue;
  final NetworkPreferences? NetworkPreferencesValue;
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
              : const WorkspaceIcon(
                  WorkspaceSymbols.ChevronRight,
                  SizeValue: 18,
                ),
          onTap: Open,
        );

  @override
  Widget build(BuildContext Context) {
    final View = Model.View!;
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
        'performance' => '自动选择编码器，跟随远端分辨率',
        'compatibility' => '使用 H.264，优先保留原分辨率',
        _ => '当前使用自定义画质 · ${View.Quality.Summary}',
      };

      final GeneralRows = <Widget>[
        Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            WinUiSettingsRow(
              IconValue: WorkspaceSymbols.Palette,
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
                IconValue: WorkspaceSymbols.Image,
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
      ];

      final NetworkRows = <Widget>[
        if (View.SupportsHosting && View.Interfaces.isNotEmpty)
          WinUiSettingsRow(
            IconValue: WorkspaceSymbols.Network,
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
                    painter: ChevronDownPainter(T.InkSecondary),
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
            IconValue: WorkspaceSymbols.Globe,
            Title: '自建服务',
            Description: '配置公网中继与跨网设备发现',
            Trailing: SettingsNavTrailing(
              Label: HubStatus,
              DotColor: HubOnline ? T.Success : null,
            ),
            OnTap: Hub,
          ),
        if (NetworkEditor != null) NetworkEditor,
      ];

      final DeviceRows = <Widget>[
        WinUiSettingsRow(
          IconValue: WorkspaceSymbols.Monitor,
          Title: '设备名称',
          Description: View.Accepting ? '本机接收已开启' : '当前设备在局域网中的标识',
          Trailing: Text(
            View.Machine,
            maxLines: 1,
            overflow: TextOverflow.ellipsis,
            style: TextStyle(
              fontSize: 13.5,
              fontWeight: FontWeight.w500,
              color: T.InkSecondary,
            ),
          ),
        ),
        if (Pin != null && Pin.isNotEmpty)
          WinUiSettingsRow(
            IconValue: WorkspaceSymbols.ShieldCheck,
            Title: '本机证书',
            Description: View.SupportsHub ? '自建服务管理员登记时使用' : '查看此设备的证书指纹',
            Trailing: const SettingsNavTrailing(Label: '查看指纹'),
            OnTap: Certificate,
          ),
        WinUiSettingsRow(
          IconValue: WorkspaceSymbols.Activity,
          Title: '连接诊断',
          Description: '查看会话阶段和服务消息',
          Trailing: const SettingsNavTrailing(Label: '查看状态'),
          OnTap: Technical,
        ),
      ];

      return WindowsSettingsPanel(
        General: GeneralRows,
        Network: NetworkRows,
        Device: DeviceRows,
      );
    }

    final Categories =
        <_Category, ({String Label, IconData Icon, List<Widget> Rows})>{
          _Category.Network: (
            Label: '网络',
            Icon: WorkspaceSymbols.Network,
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
                  WorkspaceSymbols.Globe,
                  '自建服务',
                  View.Hub['online'] == true
                      ? '已注册'
                      : View.Hub['enabled'] == true
                      ? (View.Accepting ? '等待服务注册' : '可发起中转连接')
                      : '尚未启用',
                  Hub,
                ),
              if (NetworkEditor != null) NetworkEditor,
              _Row(WorkspaceSymbols.Activity, '连接诊断', '查看会话阶段和服务消息', Technical),
            ],
          ),
          _Category.Device: (
            Label: '本机设备',
            Icon: WorkspaceSymbols.MonitorSmartphone,
            Rows: [
              _Row(WorkspaceSymbols.LaptopMinimal, '设备名称', View.Machine, null),
              if (Pin != null && Pin.isNotEmpty)
                _Row(
                  WorkspaceSymbols.ShieldCheck,
                  '本机证书',
                  View.SupportsHub ? '自建服务管理员登记时使用' : '查看此设备的证书指纹',
                  Certificate,
                ),
            ],
          ),
          if (Account case final Content?)
            _Category.Account: (
              Label: '账号',
              Icon: WorkspaceSymbols.User,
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
