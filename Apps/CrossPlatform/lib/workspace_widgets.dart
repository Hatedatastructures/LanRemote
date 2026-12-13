import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import 'winui3_controls.dart';
import 'workspace.dart';
import 'workspace_controller.dart';
import 'workspace_icons.dart';

BoxDecoration WorkspacePanel(BuildContext Context) {
  if (defaultTargetPlatform == TargetPlatform.windows) {
    return WinUiCardDecoration(Context);
  }
  final ThemeValue = Theme.of(Context);
  final ColorsValue = ThemeValue.colorScheme;
  return BoxDecoration(
    color: ColorsValue.surfaceContainerLowest,
    border: Border.all(color: ColorsValue.outlineVariant),
    borderRadius: BorderRadius.circular(8),
  );
}

class WorkspaceGlyph extends StatelessWidget {
  const WorkspaceGlyph(this.IconValue, {super.key, this.SizeValue = 36});
  final IconData IconValue;
  final double SizeValue;

  @override
  Widget build(BuildContext Context) {
    if (defaultTargetPlatform == TargetPlatform.windows) {
      final Fluent = fluent.FluentTheme.of(Context);
      // Windows 11 SettingsCard 官方规范：直接呈现 20px Segoe Fluent 图标，无多余色块方框。
      return ExcludeSemantics(
        child: SizedBox(
          width: 24,
          height: 24,
          child: Center(
            child: WorkspaceIcon(
              IconValue,
              SizeValue: 20,
              ColorValue: Fluent.resources.textFillColorPrimary,
            ),
          ),
        ),
      );
    }
    final ColorsValue = Theme.of(Context).colorScheme;
    return ExcludeSemantics(
      child: Container(
        width: SizeValue,
        height: SizeValue,
        decoration: BoxDecoration(
          color: ColorsValue.primaryContainer,
          borderRadius: BorderRadius.circular(6),
        ),
        child: WorkspaceIcon(
          IconValue,
          SizeValue: SizeValue * 0.56,
          ColorValue: ColorsValue.primary,
        ),
      ),
    );
  }
}

class WorkspaceDialog extends StatefulWidget {
  const WorkspaceDialog({
    super.key,
    required this.Title,
    required this.IconValue,
    required this.Content,
    required this.Actions,
    this.Description,
    this.Width = 430,
    this.Inline = false,
  });

  final String Title;
  final String? Description;
  final IconData IconValue;
  final Widget Content;
  final List<Widget> Actions;
  final double Width;
  final bool Inline;

  @override
  State<WorkspaceDialog> createState() => _WorkspaceDialogState();
}

class _WorkspaceDialogState extends State<WorkspaceDialog> {
  final _Scroll = ScrollController();

  @override
  void dispose() {
    _Scroll.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) {
    final ThemeValue = Theme.of(Context);
    final ColorsValue = ThemeValue.colorScheme;
    final Dark = ThemeValue.brightness == Brightness.dark;
    final Windows = defaultTargetPlatform == TargetPlatform.windows;
    final T = Windows ? FluentTokens.FromContext(Context) : null;
    final Shape = RoundedRectangleBorder(
      borderRadius: BorderRadius.circular(Windows ? 8 : 14),
      side: BorderSide(
        color: Windows ? T!.CardStroke : ColorsValue.outlineVariant,
      ),
    );
    final Header = Row(
      children: [
        if (!widget.Inline && !Windows) ...[
          WorkspaceGlyph(widget.IconValue, SizeValue: 34),
          const SizedBox(width: 12),
        ],
        Expanded(
          child: Column(
            mainAxisSize: MainAxisSize.min,
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              Text(
                widget.Title,
                style: (widget.Inline && Windows
                        ? ThemeValue.textTheme.titleSmall?.copyWith(
                            fontSize: 14.5,
                            fontWeight: FontWeight.w600,
                          )
                        : ThemeValue.textTheme.titleLarge?.copyWith(
                            fontWeight: FontWeight.w700,
                          )),
                maxLines: 2,
                overflow: TextOverflow.ellipsis,
                semanticsLabel: widget.Title,
              ),
              if (widget.Description case final TextValue?) ...[
                const SizedBox(height: 4),
                Text(
                  TextValue,
                  style: ThemeValue.textTheme.bodySmall?.copyWith(
                    color: ColorsValue.onSurfaceVariant,
                  ),
                ),
              ],
            ],
          ),
        ),
      ],
    );
    final Body = SizedBox(
      width: widget.Width,
      child: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          if (!Windows) const Divider(height: 1),
          Flexible(
            child: RawScrollbar(
              controller: _Scroll,
              thumbVisibility: true,
              radius: const Radius.circular(4),
              thickness: 4,
              thumbColor: ColorsValue.outline,
              child: ScrollConfiguration(
                behavior: ScrollConfiguration.of(
                  Context,
                ).copyWith(scrollbars: false),
                child: SingleChildScrollView(
                  controller: _Scroll,
                  padding: EdgeInsets.fromLTRB(0, Windows ? 12 : 14, 8, 12),
                  child: widget.Content,
                ),
              ),
            ),
          ),
        ],
      ),
    );
    if (widget.Inline) {
      // Windows 远控会话中的二级弹出面板（虚拟屏设置 / 详细画质）统一采用与 Win32 1/2/3 级菜单
      // 完全一致的实底色阶，外框圆角与边框由宿主 Win11 DWM（DWMWCP_ROUND + DWMWA_BORDER_COLOR）统一绘制。
      final FlyoutSurface = Windows
          ? (Dark ? const Color(0xFF2C2C2C) : const Color(0xFFFFFFFF))
          : ColorsValue.surfaceContainerLowest;
      final FlyoutDivider = Windows
          ? (Dark ? const Color(0xFF3D3D3D) : const Color(0xFFE5E5E5))
          : ColorsValue.outlineVariant;
      return Material(
        color: FlyoutSurface,
        shape: Windows ? const RoundedRectangleBorder() : Shape,
        clipBehavior: Clip.antiAlias,
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            Expanded(
              child: Padding(
                padding: EdgeInsets.fromLTRB(
                  Windows ? 16 : 20,
                  Windows ? 14 : 16,
                  Windows ? 16 : 20,
                  10,
                ),
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: [
                    Header,
                    Expanded(child: Body),
                  ],
                ),
              ),
            ),
            if (Windows)
              Container(
                decoration: BoxDecoration(
                  color: FlyoutSurface,
                  border: Border(top: BorderSide(color: FlyoutDivider)),
                ),
                padding: const EdgeInsets.symmetric(
                  horizontal: 16,
                  vertical: 12,
                ),
                child: OverflowBar(
                  alignment: MainAxisAlignment.end,
                  spacing: 8,
                  children: widget.Actions,
                ),
              )
            else
              Padding(
                padding: const EdgeInsets.fromLTRB(16, 6, 16, 10),
                child: OverflowBar(
                  alignment: MainAxisAlignment.end,
                  spacing: 8,
                  children: widget.Actions,
                ),
              ),
          ],
        ),
      );
    }
    if (Windows) {
      // 官方 WinUI 3 ContentDialog 双段结构（基于 AlertDialog 以保留原生语义与测试契约）。
      return AlertDialog(
        insetPadding: const EdgeInsets.symmetric(horizontal: 24, vertical: 20),
        titlePadding: EdgeInsets.zero,
        contentPadding: EdgeInsets.zero,
        actionsPadding: EdgeInsets.zero,
        backgroundColor: T!.CardBg,
        surfaceTintColor: Colors.transparent,
        elevation: 16,
        shadowColor: Colors.black.withValues(alpha: Dark ? 0.5 : 0.2),
        shape: Shape,
        clipBehavior: Clip.antiAlias,
        content: ConstrainedBox(
          constraints: BoxConstraints(
            maxWidth: widget.Width + 48,
            maxHeight: 620,
          ),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              Flexible(
                child: Padding(
                  padding: const EdgeInsets.fromLTRB(24, 22, 24, 14),
                  child: Column(
                    mainAxisSize: MainAxisSize.min,
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    children: [
                      Header,
                      Flexible(child: Body),
                    ],
                  ),
                ),
              ),
              Material(
                color: T.MicaBase,
                child: Container(
                  decoration: BoxDecoration(
                    border: Border(top: BorderSide(color: T.CardStroke)),
                  ),
                  padding: const EdgeInsets.symmetric(
                    horizontal: 24,
                    vertical: 14,
                  ),
                  child: OverflowBar(
                    alignment: MainAxisAlignment.end,
                    spacing: 8,
                    children: widget.Actions,
                  ),
                ),
              ),
            ],
          ),
        ),
      );
    }
    return AlertDialog(
      insetPadding: const EdgeInsets.symmetric(horizontal: 20, vertical: 16),
      titlePadding: const EdgeInsets.fromLTRB(20, 16, 20, 12),
      contentPadding: const EdgeInsets.symmetric(horizontal: 20),
      actionsPadding: const EdgeInsets.fromLTRB(20, 8, 20, 15),
      shape: Shape,
      surfaceTintColor: Colors.transparent,
      title: Header,
      content: Body,
      actions: widget.Actions,
    );
  }
}

class PageHeading extends StatelessWidget {
  const PageHeading(
    this.Title, {
    super.key,
    this.Action,
    this.Prominent = false,
  });
  final String Title;
  final Widget? Action;
  final bool Prominent;

  @override
  Widget build(BuildContext Context) {
    final TextValue = Theme.of(Context).textTheme;
    return Row(
      children: [
        Expanded(
          child: Semantics(
            header: true,
            child: Text(
              Title,
              style: Prominent ? TextValue.headlineSmall : TextValue.titleLarge,
            ),
          ),
        ),
        if (Action != null) Action!,
      ],
    );
  }
}

class SectionLabel extends StatelessWidget {
  const SectionLabel(this.Label, {super.key});
  final String Label;

  @override
  Widget build(BuildContext Context) {
    final Windows = defaultTargetPlatform == TargetPlatform.windows;
    return Padding(
      padding: EdgeInsets.only(top: Windows ? 12 : 16, bottom: Windows ? 8 : 6),
      child: Semantics(
        header: true,
        child: Text(
          Label,
          style: Windows
              ? TextStyle(
                  fontSize: 13,
                  fontWeight: FontWeight.w600,
                  color: FluentTokens.FromContext(Context).InkSecondary,
                )
              : Theme.of(Context).textTheme.labelLarge?.copyWith(
                  color: Theme.of(Context).colorScheme.onSurfaceVariant,
                ),
        ),
      ),
    );
  }
}

class InlineNotice extends StatelessWidget {
  const InlineNotice(
    this.Message, {
    super.key,
    this.Error = false,
    this.Action,
    this.ActionLabel,
    this.Dismiss,
    this.IconValue = Icons.info_outline,
  });
  final String Message;
  final bool Error;
  final IconData IconValue;
  final VoidCallback? Action, Dismiss;
  final String? ActionLabel;

  @override
  Widget build(BuildContext Context) {
    final Windows = defaultTargetPlatform == TargetPlatform.windows;
    if (Windows) {
      final T = FluentTokens.FromContext(Context);
      final HasAction = Action != null && ActionLabel != null;
      final Compact =
          MediaQuery.sizeOf(Context).width <
          560 * MediaQuery.textScalerOf(Context).scale(1);
      final Button = HasAction
          ? WinUiButton(
              Label: ActionLabel!,
              Compact: true,
              Subtle: true,
              OnPressed: Action,
            )
          : null;
      return Padding(
        padding: const EdgeInsets.symmetric(vertical: 5),
        child: DecoratedBox(
          decoration: BoxDecoration(
            color: Error
                ? Color.alphaBlend(T.Danger.withValues(alpha: 0.055), T.CardBg)
                : T.AccentSubtle,
            borderRadius: BorderRadius.circular(8),
          ),
          child: Padding(
            padding: const EdgeInsets.fromLTRB(14, 6, 8, 6),
            child: Row(
              children: [
                Icon(
                  Error ? Icons.error_outline_rounded : IconValue,
                  size: 17,
                  color: Error ? T.Danger : T.Accent,
                ),
                const SizedBox(width: 10),
                Expanded(
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      Padding(
                        padding: const EdgeInsets.symmetric(vertical: 5),
                        child: Semantics(
                          liveRegion: true,
                          child: Text(
                            Message,
                            style: TextStyle(
                              fontSize: 13,
                              height: 1.45,
                              color: T.Ink,
                            ),
                          ),
                        ),
                      ),
                      if (Compact && Button != null) Button,
                    ],
                  ),
                ),
                if (!Compact && Button != null) Button,
                if (Dismiss != null)
                  WinUiIconButton(
                    Label: '关闭提示',
                    IconValue: fluent.FluentIcons.chrome_close,
                    IconSize: 11,
                    SizeValue: 30,
                    OnPressed: Dismiss,
                  ),
              ],
            ),
          ),
        ),
      );
    }
    final ColorsValue = Theme.of(Context).colorScheme;
    return Padding(
      padding: const EdgeInsets.symmetric(vertical: 4),
      child: Material(
        color: Error
            ? ColorsValue.errorContainer
            : ColorsValue.surfaceContainerHigh,
        borderRadius: BorderRadius.circular(6),
        child: Padding(
          padding: const EdgeInsetsDirectional.only(
            start: 12,
            end: 4,
            top: 4,
            bottom: 4,
          ),
          child: Row(
            children: [
              Icon(
                Error ? Icons.error_outline : IconValue,
                size: 18,
                color: Error
                    ? ColorsValue.onErrorContainer
                    : ColorsValue.primary,
              ),
              const SizedBox(width: 10),
              Expanded(
                child: Semantics(
                  liveRegion: true,
                  child: Text(
                    Message,
                    style: TextStyle(
                      color: Error
                          ? ColorsValue.onErrorContainer
                          : ColorsValue.onSurface,
                    ),
                  ),
                ),
              ),
              if (Action != null && ActionLabel != null)
                TextButton(onPressed: Action, child: Text(ActionLabel!)),
              if (Dismiss != null)
                IconButton(
                  tooltip: '关闭提示',
                  onPressed: Dismiss,
                  icon: const Icon(Icons.close, size: 18),
                ),
            ],
          ),
        ),
      ),
    );
  }
}

class CommandIssue extends StatelessWidget {
  const CommandIssue(this.Model, this.Area, {super.key});
  final WorkspaceController Model;
  final String Area;

  @override
  Widget build(BuildContext Context) {
    final Message = Model.Issue(Area);
    if (Message == null) return const SizedBox.shrink();
    return InlineNotice(
      Message,
      Error: true,
      Dismiss: () => Model.Report(Area, null),
    );
  }
}

class Fact extends StatelessWidget {
  const Fact(this.Label, this.Value, {super.key});
  final String Label, Value;

  @override
  Widget build(BuildContext Context) => Padding(
    padding: const EdgeInsets.symmetric(vertical: 5),
    child: Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        Text(
          Label,
          style: Theme.of(Context).textTheme.labelMedium?.copyWith(
            color: Theme.of(Context).colorScheme.onSurfaceVariant,
          ),
        ),
        SelectableText(Value.isEmpty ? '暂无' : Value),
      ],
    ),
  );
}

/// A controlled selection. The displayed value also follows native updates
/// while keyboard focus stays on the same control.
class WorkspaceSelect<T> extends StatefulWidget {
  const WorkspaceSelect({
    super.key,
    required this.Label,
    required this.Value,
    required this.Items,
    required this.OnChanged,
    this.Hint,
  });
  final String Label;
  final T? Value;
  final List<DropdownMenuItem<T>> Items;
  final ValueChanged<T?>? OnChanged;
  final String? Hint;

  @override
  State<WorkspaceSelect<T>> createState() => _WorkspaceSelectState<T>();
}

class _WorkspaceSelectState<T> extends State<WorkspaceSelect<T>> {
  bool _Focused = false;

  @override
  Widget build(BuildContext Context) {
    if (defaultTargetPlatform == TargetPlatform.windows) {
      // 真正的 WinUI 3 fluent.ComboBox + InfoLabel
      return fluent.InfoLabel(
        label: widget.Label,
        child: fluent.ComboBox<T>(
          value: widget.Value,
          isExpanded: true,
          placeholder: widget.Hint == null ? null : Text(widget.Hint!),
          items: [
            for (final Item in widget.Items)
              fluent.ComboBoxItem<T>(
                value: Item.value,
                enabled: Item.enabled,
                child: Item.child,
              ),
          ],
          onChanged: widget.OnChanged,
        ),
      );
    }
    return Focus(
      canRequestFocus: false,
      onFocusChange: (Focused) => setState(() => _Focused = Focused),
      child: InputDecorator(
        isFocused: _Focused,
        isEmpty: widget.Value == null && widget.Hint == null,
        decoration: InputDecoration(
          labelText: widget.Label,
          enabled: widget.OnChanged != null,
        ),
        child: DropdownButtonHideUnderline(
          child: DropdownButton<T>(
            value: widget.Value,
            isExpanded: true,
            isDense: true,
            hint: widget.Hint == null ? null : Text(widget.Hint!),
            menuMaxHeight: 340,
            items: widget.Items,
            onChanged: widget.OnChanged,
          ),
        ),
      ),
    );
  }
}

class NetworkPreferences extends StatefulWidget {
  const NetworkPreferences({
    super.key,
    required this.Value,
    required this.OnSave,
  });
  final WorkspaceNetwork Value;
  final Future<String?> Function(Map<String, Object> Changes) OnSave;

  @override
  State<NetworkPreferences> createState() => _NetworkPreferencesState();
}

class _NetworkPreferencesState extends State<NetworkPreferences> {
  static const Routes = {
    'auto': '自动选路',
    'lan': '仅局域网',
    'direct': '直连',
    'relay': '仅中继',
    'proxy': '经代理连接',
  };
  static const Kinds = {
    'none': '不使用代理',
    'http': 'HTTP CONNECT',
    'socks5': 'SOCKS5',
  };
  static const Mappings = {'off': '关闭映射', 'auto': '自动映射', 'manual': '手动映射'};

  WorkspaceNetwork? _Original;
  String? _Route, _Kind, _Mapping, _Error;
  final _Host = TextEditingController(),
      _Port = TextEditingController(),
      _User = TextEditingController(),
      _Password = TextEditingController(),
      _MappedAddress = TextEditingController();
  bool _ClearPassword = false, _Saving = false;

  @override
  void dispose() {
    for (final C in [_Host, _Port, _User, _Password, _MappedAddress]) {
      C.dispose();
    }
    super.dispose();
  }

  void _Edit() {
    final V = widget.Value;
    setState(() {
      _Original = V;
      _Route = V.RouteMode;
      _Kind = V.ProxyKind;
      _Mapping = V.PortMapping;
      _Host.text = V.ProxyHost ?? '';
      _Port.text = V.ProxyPort == null || V.ProxyPort == 0
          ? ''
          : V.ProxyPort.toString();
      _User.text = V.ProxyUser ?? '';
      _MappedAddress.text = V.MappedAddress ?? '';
      _Password.clear();
      _ClearPassword = false;
      _Error = null;
    });
  }

  void _Close() {
    if (_Saving) return;
    _Password.clear();
    setState(() => _Original = null);
  }

  Future<void> _Save() async {
    final Original = _Original;
    if (_Saving || Original == null) return;
    final Changes = <String, Object>{};
    void Change(String KeyValue, Object? Value, Object? Before) {
      if (Value != null && Before != null && Value != Before)
        Changes[KeyValue] = Value;
    }

    Change('routeMode', _Route, Original.RouteMode);
    Change('proxyKind', _Kind, Original.ProxyKind);
    Change('portMapping', _Mapping, Original.PortMapping);
    if (_Mapping == 'manual' && Original.MappedAddress != null) {
      final Address = _MappedAddress.text.trim();
      if (Address.isEmpty) {
        setState(() => _Error = '请输入路由器的公网 IPv4。');
        return;
      }
      Change('mappedAddress', Address, Original.MappedAddress);
    }
    if (_Route == 'proxy' && _Kind == 'none') {
      setState(() => _Error = '请先选择 HTTP CONNECT 或 SOCKS5 代理。');
      return;
    }
    if (_Kind == 'http' || _Kind == 'socks5') {
      final HostValue = _Host.text.trim(),
          Port = int.tryParse(_Port.text.trim());
      if (Original.ProxyHost != null && HostValue.isEmpty) {
        setState(() => _Error = '请输入代理服务器的主机名或 IP 地址。');
        return;
      }
      if (Original.ProxyPort != null &&
          (Port == null || Port < 1 || Port > 65535)) {
        setState(() => _Error = '代理端口应为 1 至 65535。');
        return;
      }
      final HasPassword =
          !_ClearPassword &&
          (_Password.text.isNotEmpty || Original.ProxyHasPassword == true);
      if (Original.ProxyUser != null && Original.ProxyHasPassword != null) {
        if (HasPassword && _User.text.isEmpty) {
          setState(() => _Error = '使用代理密码时请填写用户名。');
          return;
        }
        if (_Kind == 'socks5' && _User.text.isNotEmpty && !HasPassword) {
          setState(() => _Error = 'SOCKS5 用户认证需要用户名和密码。');
          return;
        }
      }
      Change('proxyHost', HostValue, Original.ProxyHost);
      Change('proxyPort', Port, Original.ProxyPort);
      Change('proxyUser', _User.text, Original.ProxyUser);
      if (_Password.text.isNotEmpty) Changes['proxyPassword'] = _Password.text;
    }
    if (_ClearPassword) Changes['proxyPassword'] = '';
    if (Changes.isEmpty) {
      _Close();
      return;
    }
    setState(() {
      _Saving = true;
      _Error = null;
    });
    final Issue = await widget.OnSave(Changes);
    if (!mounted) return;
    setState(() {
      _Saving = false;
      _Error = Issue;
      if (Issue == null) {
        _Password.clear();
        _Original = null;
      }
    });
  }

  Widget _Select(
    String Label,
    String Value,
    Map<String, String> Options,
    ValueChanged<String> Select,
  ) {
    if (defaultTargetPlatform == TargetPlatform.windows &&
        Options.containsKey(Value)) {
      final T = FluentTokens.FromContext(context);
      final Selector = WinUiSegmentedControl<String>(
        Selected: Value,
        Segments: [
          for (final Option in Options.entries)
            (Value: Option.key, Label: Option.value, Icon: null),
        ],
        OnChanged: _Saving ? null : (Next) => setState(() => Select(Next)),
      );
      return Padding(
        padding: const EdgeInsets.only(bottom: 10),
        child: Wrap(
          crossAxisAlignment: WrapCrossAlignment.center,
          runSpacing: 6,
          children: [
            SizedBox(
              width: 96,
              child: Text(
                Label,
                style: TextStyle(fontSize: 13, color: T.InkSecondary),
              ),
            ),
            Selector,
          ],
        ),
      );
    }
    return Padding(
      padding: const EdgeInsets.only(bottom: 12),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Text(Label, style: Theme.of(context).textTheme.labelLarge),
          const SizedBox(height: 6),
          Wrap(
            spacing: 6,
            runSpacing: 6,
            children: [
              for (final Entry in Options.entries)
                ChoiceChip(
                  label: Text(Entry.value),
                  selected: Entry.key == Value,
                  showCheckmark: false,
                  onSelected: _Saving
                      ? null
                      : (_) => setState(() => Select(Entry.key)),
                ),
              if (!Options.containsKey(Value)) Chip(label: Text(Value)),
            ],
          ),
        ],
      ),
    );
  }

  @override
  Widget build(BuildContext Context) {
    final Original = _Original;
    if (Original == null) {
      final V = widget.Value;
      final Summary = [
        if (V.RouteMode != null) Routes[V.RouteMode] ?? V.RouteMode!,
        if (V.ProxyKind != null) Kinds[V.ProxyKind] ?? V.ProxyKind!,
        if (V.PortMapping != null) Mappings[V.PortMapping] ?? V.PortMapping!,
      ].join(' · ');
      if (defaultTargetPlatform == TargetPlatform.windows) {
        return WinUiSettingsRow(
          IconValue: fluent.FluentIcons.settings,
          Title: '网络偏好',
          Description: Summary,
          Trailing: Icon(
            fluent.FluentIcons.chevron_right,
            size: 11,
            color: FluentTokens.FromContext(Context).InkTertiary,
          ),
          OnTap: _Edit,
        );
      }
      return ListTile(
        contentPadding: EdgeInsets.zero,
        title: const Text('网络偏好'),
        subtitle: Text(Summary),
        trailing: const Icon(Icons.edit_outlined, size: 18),
        onTap: _Edit,
      );
    }
    final Editor = CallbackShortcuts(
      bindings: {
        const SingleActivator(LogicalKeyboardKey.escape): _Close,
        const SingleActivator(LogicalKeyboardKey.enter, control: true): _Save,
      },
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          if (defaultTargetPlatform == TargetPlatform.windows)
            const Padding(
              padding: EdgeInsets.symmetric(vertical: 12),
              child: Text('网络偏好', style: TextStyle(fontSize: 14)),
            )
          else
            const SectionLabel('网络偏好'),
          if (_Route case final Route?)
            _Select('连接路径', Route, Routes, (V) => _Route = V),
          if (_Kind case final Kind?)
            _Select('代理类型', Kind, Kinds, (V) {
              _Kind = V;
              if (V == 'none') _Password.clear();
            }),
          if (_Kind == 'http' || _Kind == 'socks5') ...[
            if (Original.ProxyHost != null)
              TextField(
                controller: _Host,
                enabled: !_Saving,
                textInputAction: TextInputAction.next,
                decoration: const InputDecoration(
                  labelText: '代理服务器',
                  hintText: '主机名或 IP 地址',
                ),
              ),
            if (Original.ProxyPort != null)
              Padding(
                padding: const EdgeInsets.only(top: 10),
                child: TextField(
                  controller: _Port,
                  enabled: !_Saving,
                  keyboardType: TextInputType.number,
                  textInputAction: TextInputAction.next,
                  decoration: const InputDecoration(labelText: '代理端口'),
                ),
              ),
            if (Original.ProxyUser != null)
              Padding(
                padding: const EdgeInsets.only(top: 10),
                child: TextField(
                  controller: _User,
                  enabled: !_Saving,
                  textInputAction: TextInputAction.next,
                  decoration: const InputDecoration(labelText: '代理用户名（可选）'),
                ),
              ),
            if (Original.ProxyHasPassword != null)
              Padding(
                padding: const EdgeInsets.only(top: 10),
                child: TextField(
                  controller: _Password,
                  enabled: !_Saving && !_ClearPassword,
                  obscureText: true,
                  enableSuggestions: false,
                  autocorrect: false,
                  enableIMEPersonalizedLearning: false,
                  decoration: InputDecoration(
                    labelText: '代理密码',
                    helperText: Original.ProxyHasPassword == true
                        ? '留空保留已保存的密码'
                        : null,
                  ),
                ),
              ),
            const SizedBox(height: 12),
          ],
          if (Original.ProxyHasPassword == true)
            CheckboxListTile(
              contentPadding: EdgeInsets.zero,
              title: const Text('清除已保存的代理密码'),
              value: _ClearPassword,
              onChanged: _Saving
                  ? null
                  : (V) => setState(() {
                      _ClearPassword = V == true;
                      if (_ClearPassword) _Password.clear();
                    }),
            ),
          if (_Mapping case final Mapping?)
            _Select('端口映射', Mapping, Mappings, (V) => _Mapping = V),
          if (_Mapping == 'auto' && Original.MappedAddress != null)
            const Text('直连时尝试向支持 PCP 的路由器申请临时 UDP 映射。'),
          if (_Mapping == 'manual' && Original.MappedAddress != null)
            TextField(
              controller: _MappedAddress,
              enabled: !_Saving,
              decoration: const InputDecoration(
                labelText: '路由器公网 IPv4',
                helperText: '在路由器将 UDP 45900–45931 原端口转发到本机。',
                helperMaxLines: 2,
              ),
            ),
          if (_Error case final Error?) InlineNotice(Error, Error: true),
          Padding(
            padding: const EdgeInsets.symmetric(vertical: 6),
            child: Wrap(
              alignment: WrapAlignment.end,
              spacing: 6,
              children: [
                if (defaultTargetPlatform == TargetPlatform.windows) ...[
                  WinUiButton(Label: '取消', OnPressed: _Saving ? null : _Close),
                  WinUiButton(
                    Label: '保存网络偏好',
                    Accent: true,
                    OnPressed: _Saving ? null : _Save,
                  ),
                ] else ...[
                  TextButton(
                    onPressed: _Saving ? null : _Close,
                    child: const Text('取消'),
                  ),
                  FilledButton(
                    onPressed: _Saving ? null : _Save,
                    child: const Text('保存网络偏好'),
                  ),
                ],
              ],
            ),
          ),
        ],
      ),
    );
    return defaultTargetPlatform == TargetPlatform.windows
        ? Padding(
            padding: const EdgeInsets.symmetric(horizontal: 18, vertical: 4),
            child: Editor,
          )
        : Editor;
  }
}

enum WorkspaceClipboardType {
  TextValue('文本'),
  Image('图片'),
  Html('HTML'),
  Files('文件列表');

  const WorkspaceClipboardType(this.Label);
  final String Label;
}

/// Only negotiated types are shown. The caller owns the grant and its lifetime.
class ClipboardPreferences extends StatelessWidget {
  const ClipboardPreferences({super.key, required this.Types, this.OnChanged});
  final Map<WorkspaceClipboardType, bool> Types;
  final void Function(WorkspaceClipboardType Type, bool Allowed)? OnChanged;

  @override
  Widget build(BuildContext Context) => Column(
    children: [
      for (final Entry in Types.entries)
        SwitchListTile(
          contentPadding: EdgeInsets.zero,
          title: Text('${Entry.key.Label}剪贴板'),
          value: Entry.value,
          onChanged: OnChanged == null ? null : (V) => OnChanged!(Entry.key, V),
        ),
    ],
  );
}

class AccountAssistSettings extends StatelessWidget {
  const AccountAssistSettings({
    super.key,
    this.AccountSummary,
    this.DeviceSummary,
    this.OnManageAccount,
    this.OnManageDevices,
    this.OnCreateAssist,
    this.OnJoinAssist,
    this.AssistCode,
    this.AssistSeconds,
    this.OnRevokeAssist,
  });
  final String? AccountSummary, DeviceSummary, AssistCode;
  final int? AssistSeconds;
  final VoidCallback? OnManageAccount,
      OnManageDevices,
      OnCreateAssist,
      OnJoinAssist,
      OnRevokeAssist;

  @override
  Widget build(BuildContext Context) {
    final HasCode =
        AssistCode?.isNotEmpty == true &&
        (AssistSeconds == null || AssistSeconds! > 0);
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        if (AccountSummary != null || OnManageAccount != null)
          ListTile(
            contentPadding: EdgeInsets.zero,
            title: const Text('账号'),
            subtitle: AccountSummary == null ? null : Text(AccountSummary!),
            trailing: OnManageAccount == null
                ? null
                : const Icon(Icons.chevron_right),
            onTap: OnManageAccount,
          ),
        if (DeviceSummary != null || OnManageDevices != null)
          ListTile(
            contentPadding: EdgeInsets.zero,
            title: const Text('账号设备'),
            subtitle: DeviceSummary == null ? null : Text(DeviceSummary!),
            trailing: OnManageDevices == null
                ? null
                : const Icon(Icons.chevron_right),
            onTap: OnManageDevices,
          ),
        if (HasCode)
          Fact(
            AssistSeconds == null ? '临时协助码' : '临时协助码 · 剩余 $AssistSeconds 秒',
            AssistCode!,
          ),
        if (OnJoinAssist != null ||
            (!HasCode && OnCreateAssist != null) ||
            (HasCode && OnRevokeAssist != null))
          Padding(
            padding: const EdgeInsets.symmetric(vertical: 8),
            child: Wrap(
              spacing: 8,
              runSpacing: 6,
              children: [
                if (!HasCode && OnCreateAssist != null)
                  OutlinedButton(
                    onPressed: OnCreateAssist,
                    child: const Text('生成临时协助码'),
                  ),
                if (HasCode && OnRevokeAssist != null)
                  TextButton(
                    onPressed: OnRevokeAssist,
                    child: const Text('使协助码失效'),
                  ),
                if (OnJoinAssist != null)
                  OutlinedButton(
                    onPressed: OnJoinAssist,
                    child: const Text('协助对方'),
                  ),
              ],
            ),
          ),
      ],
    );
  }
}
