part of 'device_detail_page.dart';

/// 桌面直连与二级工具菜单。菜单关闭后再打开选定的会话。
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

  Future<void> _ChooseTool(BuildContext Context) async {
    const Tools = [
      ('只看', '观看模式', Icons.visibility_outlined),
      ('副屏', '无线副屏', Icons.add_to_queue_rounded),
      ('文件', '文件', Icons.folder_outlined),
      ('终端', '终端', Icons.terminal_rounded),
    ];
    final Mode = await showModalBottomSheet<String>(
      context: Context,
      useSafeArea: true,
      isScrollControlled: true,
      showDragHandle: true,
      backgroundColor: Surface,
      builder: (Sheet) => SafeArea(
        child: ListView(
          shrinkWrap: true,
          padding: const EdgeInsets.fromLTRB(12, 0, 12, 12),
          children: [
            for (final Tool in Tools)
              ListTile(
                leading: Icon(Tool.$3, color: Accent),
                title: Text(Tool.$2),
                onTap: () => Navigator.pop(Sheet, Tool.$1),
              ),
          ],
        ),
      ),
    );
    if (Context.mounted && Mode != null) {
      HapticCue.Confirm();
      OnOpenMode(Mode);
    }
  }

  @override
  Widget build(BuildContext Context) => ColoredBox(
    color: Surface,
    child: Padding(
      padding: const EdgeInsets.all(12),
      child: Row(
        children: [
          Expanded(
            child: FilledButton(
              style: FilledButton.styleFrom(
                backgroundColor: Accent,
                foregroundColor: Colors.white,
                padding: const EdgeInsets.symmetric(horizontal: 8),
                minimumSize: const Size(0, 48),
              ),
              onPressed: () {
                HapticCue.Confirm();
                OnOpenMode('桌面');
              },
              child: const Text('进入远程桌面'),
            ),
          ),
          const SizedBox(width: 8),
          TextButton.icon(
            style: TextButton.styleFrom(
              backgroundColor: Subtle,
              foregroundColor: Ink,
              padding: const EdgeInsets.symmetric(horizontal: 12),
              minimumSize: const Size(0, 48),
            ),
            onPressed: () => _ChooseTool(Context),
            icon: const Icon(Icons.grid_view_rounded, size: 18),
            label: const Text('工具'),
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
              child: Text('更多操作', style: Theme.of(Sheet).textTheme.titleLarge),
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
              leading: Icon(Icons.delete_outline_rounded, color: Red, size: 21),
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
