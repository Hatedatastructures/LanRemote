import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace_icons.dart';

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
        elevation: 8,
        shadowColor: Colors.black.withValues(alpha: Dark ? 0.38 : 0.14),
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
