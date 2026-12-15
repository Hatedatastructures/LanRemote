import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import '../../workspace_icons.dart';

const _Radius = BorderRadius.all(Radius.circular(5));

Color _Surface(BuildContext Context) =>
    Theme.of(Context).brightness == Brightness.dark
    ? const Color(0xff2c2c2c)
    : Colors.white;

class QualityMenu extends StatefulWidget {
  const QualityMenu({
    super.key,
    required this.Rows,
    required this.Submit,
    required this.Close,
    this.Unavailable,
  });
  final List<Widget> Rows;
  final Future<String?> Function() Submit;
  final VoidCallback Close;
  final String? Unavailable;
  @override
  State<QualityMenu> createState() => _QualityMenuState();
}

class _QualityMenuState extends State<QualityMenu> {
  bool _Saving = false;
  String? _Error;

  Future<void> _Apply() async {
    if (_Saving || widget.Unavailable != null) return;
    setState(() => _Saving = true);
    final Result = await widget.Submit();
    if (!mounted) return;
    setState(() {
      _Saving = false;
      _Error = Result;
    });
    if (Result == null) widget.Close();
  }

  @override
  Widget build(BuildContext Context) {
    final ColorsValue = Theme.of(Context).colorScheme;
    final Issue = widget.Unavailable ?? _Error;
    return CallbackShortcuts(
      bindings: {
        const SingleActivator(LogicalKeyboardKey.escape): () {
          if (!_Saving) widget.Close();
        },
        const SingleActivator(LogicalKeyboardKey.enter, control: true): _Apply,
      },
      child: Material(
        color: _Surface(Context),
        child: Focus(
          autofocus: true,
          child: Column(
            children: [
              Expanded(
                child: IgnorePointer(
                  ignoring: _Saving,
                  child: ListView(
                    padding: const EdgeInsets.symmetric(
                      vertical: 6,
                      horizontal: 6,
                    ),
                    children: widget.Rows,
                  ),
                ),
              ),
              if (Issue != null)
                Padding(
                  padding: const EdgeInsets.fromLTRB(16, 4, 16, 8),
                  child: Text(
                    Issue,
                    style: TextStyle(fontSize: 12, color: ColorsValue.error),
                  ),
                ),
              Divider(
                height: 1,
                thickness: 1,
                color: ColorsValue.onSurface.withValues(alpha: 0.1),
              ),
              Padding(
                padding: const EdgeInsets.symmetric(
                  horizontal: 12,
                  vertical: 7,
                ),
                child: Row(
                  mainAxisAlignment: MainAxisAlignment.end,
                  children: [
                    TextButton(
                      onPressed: _Saving ? null : widget.Close,
                      style: TextButton.styleFrom(
                        foregroundColor: ColorsValue.onSurface,
                      ),
                      child: const Text('取消'),
                    ),
                    const SizedBox(width: 6),
                    TextButton(
                      onPressed: _Saving || widget.Unavailable != null
                          ? null
                          : _Apply,
                      child: Text(_Saving ? '正在应用…' : '应用到本次会话'),
                    ),
                  ],
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

class QualityMenuRow extends StatelessWidget {
  const QualityMenuRow(
    this.Label, {
    super.key,
    this.IconValue,
    this.Value,
    this.Checked,
    this.Press,
    this.Editor,
    this.Arrow = false,
    this.Disabled = false,
  });
  final String Label;
  final IconData? IconValue;
  final String? Value;
  final bool? Checked;
  final Widget? Editor;
  final VoidCallback? Press;
  final bool Arrow, Disabled;
  @override
  Widget build(BuildContext Context) {
    final Ink = Theme.of(Context).colorScheme.onSurface;
    final Muted = Ink.withValues(alpha: 0.69);
    final Body = ConstrainedBox(
      constraints: const BoxConstraints(minHeight: 34),
      child: Padding(
        padding: const EdgeInsets.only(left: 10, right: 10),
        child: Row(
          children: [
            SizedBox(
              width: 17,
              child: IconValue != null
                  ? WorkspaceIcon(IconValue!, SizeValue: 15, ColorValue: Ink)
                  : Checked == true
                  ? Center(
                      child: Container(
                        width: 4,
                        height: 4,
                        decoration: BoxDecoration(
                          color: Ink,
                          shape: BoxShape.circle,
                        ),
                      ),
                    )
                  : null,
            ),
            const SizedBox(width: 7),
            Expanded(
              child: Text(
                Label,
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: TextStyle(
                  fontSize: 14,
                  color: Ink,
                  fontWeight: FontWeight.w400,
                ),
              ),
            ),
            if (Editor != null) Editor!,
            if (Value != null)
              Padding(
                padding: const EdgeInsets.only(left: 6),
                child: Text(
                  Value!,
                  style: TextStyle(fontSize: 12.5, color: Muted),
                ),
              ),
            if (Arrow)
              Padding(
                padding: const EdgeInsets.only(left: 4),
                child: WorkspaceIcon(
                  WorkspaceSymbols.ChevronRight,
                  SizeValue: 12,
                  ColorValue: Muted,
                ),
              ),
          ],
        ),
      ),
    );
    return Padding(
      padding: const EdgeInsets.symmetric(vertical: 1),
      child: Opacity(
        opacity: Disabled ? 0.46 : 1,
        child: Press == null
            ? Body
            : Semantics(
                checked: Checked,
                child: InkWell(
                  borderRadius: _Radius,
                  onTap: Disabled ? null : Press,
                  child: Body,
                ),
              ),
      ),
    );
  }
}

class QualityMenuChoice<T> extends StatelessWidget {
  const QualityMenuChoice(
    this.Label,
    this.IconValue,
    this.Value,
    this.Options,
    this.Choose, {
    super.key,
    this.Disabled = const {},
    this.Detail,
  });
  final String Label;
  final IconData IconValue;
  final T Value;
  final Map<T, String> Options;
  final Set<T> Disabled;
  final ValueChanged<T>? Choose;
  final String? Detail;
  @override
  Widget build(BuildContext Context) {
    final Enabled = Choose != null;
    return PopupMenuButton<T>(
      tooltip: Label,
      enabled: Enabled,
      onSelected: Choose,
      position: PopupMenuPosition.under,
      color: _Surface(Context),
      surfaceTintColor: Colors.transparent,
      menuPadding: const EdgeInsets.all(4),
      shape: RoundedRectangleBorder(
        borderRadius: BorderRadius.circular(8),
        side: BorderSide(
          color: Theme.of(Context).colorScheme.onSurface.withValues(alpha: 0.1),
        ),
      ),
      constraints: const BoxConstraints(minWidth: 210, maxWidth: 264),
      itemBuilder: (_) => [
        for (final Option in Options.entries)
          PopupMenuItem<T>(
            value: Option.key,
            enabled: !Disabled.contains(Option.key),
            height: 36,
            padding: EdgeInsets.zero,
            child: QualityMenuRow(
              Option.value,
              Checked: Value == Option.key,
              Disabled: Disabled.contains(Option.key),
            ),
          ),
      ],
      child: QualityMenuRow(
        Label,
        IconValue: IconValue,
        Value: Detail ?? Options[Value],
        Arrow: Enabled,
        Disabled: !Enabled,
      ),
    );
  }
}

class QualityMenuNumber extends StatelessWidget {
  const QualityMenuNumber(
    this.Label,
    this.Controller,
    this.Unit, {
    super.key,
    this.OnChanged,
    this.IconValue,
  });
  final String Label, Unit;
  final TextEditingController Controller;
  final ValueChanged<String>? OnChanged;
  final IconData? IconValue;
  @override
  Widget build(BuildContext Context) {
    final Ink = Theme.of(Context).colorScheme.onSurface;
    return QualityMenuRow(
      Label,
      IconValue: IconValue,
      Value: Unit,
      Editor: SizedBox(
        width: 74,
        child: TextField(
          controller: Controller,
          textAlign: TextAlign.end,
          onTap: () => Controller.selection = TextSelection(
            baseOffset: 0,
            extentOffset: Controller.text.length,
          ),
          onChanged: OnChanged,
          keyboardType: TextInputType.numberWithOptions(
            decimal: Unit == 'Mbps',
          ),
          style: TextStyle(fontSize: 13, color: Ink),
          decoration: InputDecoration(
            isDense: true,
            filled: false,
            hintText: "—",
            contentPadding: const EdgeInsets.symmetric(
              vertical: 4,
              horizontal: 3,
            ),
            enabledBorder: UnderlineInputBorder(
              borderSide: BorderSide(color: Ink.withValues(alpha: 0.18)),
            ),
            focusedBorder: UnderlineInputBorder(
              borderSide: BorderSide(
                color: Theme.of(Context).colorScheme.primary,
                width: 2,
              ),
            ),
          ),
        ),
      ),
    );
  }
}
