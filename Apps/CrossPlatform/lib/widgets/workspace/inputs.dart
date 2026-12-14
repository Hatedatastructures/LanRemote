import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:material_ui/material_ui.dart';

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
