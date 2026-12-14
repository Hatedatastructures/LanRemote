import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace_controller.dart';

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
