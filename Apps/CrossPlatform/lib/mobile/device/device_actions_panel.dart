part of 'device_detail_page.dart';

/// 主按钮 + 精简快捷模式区（独立实底贴合在壁纸正下方，避免底色渗入壁纸圆角）
class _DeviceActionsPanel extends StatelessWidget {
  const _DeviceActionsPanel({
    required this.Surface,
    required this.Subtle,
    required this.Ink,
    required this.Accent,
    required this.OnOpenMode,
  });

  final Color Surface;
  final Color Subtle;
  final Color Ink;
  final Color Accent;
  final ValueChanged<String> OnOpenMode;

  @override
  Widget build(BuildContext Context) => ColoredBox(
    color: Surface,
    child: Padding(
      padding: const EdgeInsets.fromLTRB(16, 15, 16, 16),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          SizedBox(
            height: 46,
            child: FilledButton.icon(
              style: FilledButton.styleFrom(
                backgroundColor: Accent,
                foregroundColor: Colors.white,
                shape: RoundedRectangleBorder(
                  borderRadius: BorderRadius.circular(14),
                ),
              ),
              onPressed: () {
                HapticCue.Confirm();
                OnOpenMode('桌面');
              },
              icon: const Icon(Icons.play_arrow_rounded, size: 20),
              label: const Text(
                '进入远程桌面',
                style: TextStyle(fontSize: 15.5, fontWeight: FontWeight.w600),
              ),
            ),
          ),
          const SizedBox(height: 10),
          Row(
            children: [
              Expanded(
                child: _CompactModeChip(
                  Glyph: ColorOsGlyph.Desktop,
                  Label: '无线副屏',
                  Bg: Subtle,
                  Ink: Ink,
                  Accent: Accent,
                  OnTap: () {
                    HapticCue.Confirm();
                    OnOpenMode('副屏');
                  },
                ),
              ),
              const SizedBox(width: 8),
              Expanded(
                child: _CompactModeChip(
                  Glyph: ColorOsGlyph.Terminal,
                  Label: '终端',
                  Bg: Subtle,
                  Ink: Ink,
                  Accent: Accent,
                  OnTap: () => OnOpenMode('终端'),
                ),
              ),
              const SizedBox(width: 8),
              Expanded(
                child: _CompactModeChip(
                  Glyph: ColorOsGlyph.Files,
                  Label: '文件',
                  Bg: Subtle,
                  Ink: Ink,
                  Accent: Accent,
                  OnTap: () => OnOpenMode('文件'),
                ),
              ),
              const SizedBox(width: 8),
              Expanded(
                child: _CompactModeChip(
                  Glyph: ColorOsGlyph.Desktop,
                  Label: '只看',
                  Bg: Subtle,
                  Ink: Ink,
                  Accent: Accent,
                  OnTap: () => OnOpenMode('只看'),
                ),
              ),
            ],
          ),
        ],
      ),
    ),
  );
}

class _CompactModeChip extends StatelessWidget {
  const _CompactModeChip({
    required this.Glyph,
    required this.Label,
    required this.Bg,
    required this.Ink,
    required this.Accent,
    required this.OnTap,
  });

  final ColorOsGlyph Glyph;
  final String Label;
  final Color Bg;
  final Color Ink;
  final Color Accent;
  final VoidCallback OnTap;

  @override
  Widget build(BuildContext Context) => SpringPressable(
    OnTap: OnTap,
    PressedScale: 0.96,
    BorderRadiusValue: 12,
    Child: Container(
      height: 38,
      decoration: BoxDecoration(
        color: Bg,
        borderRadius: BorderRadius.circular(12),
      ),
      child: Row(
        mainAxisAlignment: MainAxisAlignment.center,
        children: [
          ColorOsIcon(Glyph, ColorValue: Accent, Size: 15),
          const SizedBox(width: 5),
          Text(
            Label,
            style: TextStyle(
              fontSize: 13,
              fontWeight: FontWeight.w500,
              color: Ink,
            ),
          ),
        ],
      ),
    ),
  );
}

/// 低频维护操作（局域网唤醒、备注与 MAC、移除设备）收口至顶部「更多」菜单。
Future<void> _ShowDeviceMoreSheet({
  required BuildContext Context,
  required DeviceLabels Labels,
  required Future<void> Function() OnWake,
  required Future<void> Function() OnEdit,
  required Future<void> Function() OnRemove,
}) async {
  final Dark = Theme.of(Context).brightness == Brightness.dark;
  final Ink = ColorOsPalette.Ink(Dark);
  final Red = ColorOsPalette.AccentRed(Dark);
  final Accent = ColorOsPalette.Accent(Dark);
  final Hairline = ColorOsPalette.Hairline(Dark);

  await showModalBottomSheet<void>(
    context: Context,
    backgroundColor: ColorOsPalette.Surface(Dark),
    showDragHandle: true,
    builder: (Sheet) => SafeArea(
      child: Padding(
        padding: const EdgeInsets.fromLTRB(16, 0, 16, 18),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            Padding(
              padding: const EdgeInsets.fromLTRB(8, 2, 8, 10),
              child: Text(
                '更多操作',
                style: Theme.of(Sheet).textTheme.titleLarge,
              ),
            ),
            ListTile(
              shape: RoundedRectangleBorder(
                borderRadius: BorderRadius.circular(14),
              ),
              leading: Icon(
                Icons.power_settings_new_rounded,
                color: Accent,
                size: 21,
              ),
              title: Text(
                '局域网唤醒 (WoL)',
                style: TextStyle(
                  color: Ink,
                  fontSize: 15,
                  fontWeight: FontWeight.w500,
                ),
              ),
              subtitle: Text(
                Labels.MacAddress.isEmpty
                    ? '需先在备注中登记 MAC 地址'
                    : Labels.MacAddress,
                style: Theme.of(Sheet).textTheme.bodySmall,
              ),
              onTap: () {
                Navigator.pop(Sheet);
                OnWake();
              },
            ),
            ListTile(
              shape: RoundedRectangleBorder(
                borderRadius: BorderRadius.circular(14),
              ),
              leading: Icon(Icons.edit_outlined, color: Ink, size: 21),
              title: Text(
                '编辑备注与 MAC',
                style: TextStyle(
                  color: Ink,
                  fontSize: 15,
                  fontWeight: FontWeight.w500,
                ),
              ),
              onTap: () {
                Navigator.pop(Sheet);
                OnEdit();
              },
            ),
            Divider(height: 12, thickness: 0.5, color: Hairline),
            ListTile(
              shape: RoundedRectangleBorder(
                borderRadius: BorderRadius.circular(14),
              ),
              leading: Icon(
                Icons.delete_outline_rounded,
                color: Red,
                size: 21,
              ),
              title: Text(
                '移除此设备',
                style: TextStyle(
                  color: Red,
                  fontSize: 15,
                  fontWeight: FontWeight.w600,
                ),
              ),
              onTap: () {
                Navigator.pop(Sheet);
                OnRemove();
              },
            ),
          ],
        ),
      ),
    ),
  );
}
