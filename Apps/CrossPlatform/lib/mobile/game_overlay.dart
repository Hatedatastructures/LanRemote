import 'dart:async';
import 'dart:convert';

import 'package:material_ui/material_ui.dart';

import 'device_identity.dart';
import 'lan_link.dart';
import 'mobile_pairing.dart';
import 'native_bridges.dart';

/// 主机受控游戏库条目（覆盖 G05）。
class HostGameEntry {
  const HostGameEntry({
    required this.Id,
    required this.Title,
    required this.LayoutPresetId,
    required this.Installed,
  });

  final String Id;
  final String Title;
  final String LayoutPresetId;
  final bool Installed;

  static List<HostGameEntry> ParseTsv(List<int> Bytes) {
    final Text = utf8.decode(Bytes, allowMalformed: true);
    final Result = <HostGameEntry>[];
    for (final Line in Text.split('\n')) {
      final Trimmed = Line.trim();
      if (Trimmed.isEmpty) continue;
      final Parts = Trimmed.split('\t');
      if (Parts.length < 4) continue;
      Result.add(
        HostGameEntry(
          Id: Parts[0],
          Title: Parts[1],
          LayoutPresetId: Parts[2],
          Installed: Parts[3] == '1',
        ),
      );
    }
    return Result;
  }
}

/// 查询主机已批准的受控游戏列表。
Future<List<HostGameEntry>> FetchHostGameLibrary(
  PairedDevice Peer,
  DeviceIdentity Identity,
) async {
  LanLink? Link;
  try {
    Link = await Peer.Open(Identity);
    await Link.Send(WireKind.GameLibraryReq);
    final Reply = await Link.Read(const Duration(seconds: 5));
    if (Reply.Kind != WireKind.GameLibraryReply) return const [];
    return HostGameEntry.ParseTsv(Reply.Body);
  } catch (_) {
    return const [];
  } finally {
    Link?.Close();
  }
}

/// 游戏串流控制中心（覆盖 G01 高帧率诊断、G02 屏幕键位安全区、G03 外接手柄与震动、G05 游戏库入口）。
Future<void> ShowGameHubSheet({
  required BuildContext Context,
  required PairedDevice Peer,
  required DeviceIdentity Identity,
  required bool HighRefresh120,
  required ValueChanged<bool> OnHighRefreshChanged,
  required VoidCallback OnOpenOverlayConfig,
  required VoidCallback OnRestoreDesktopInput,
  required String StatsSummary,
}) async {
  final Controllers = await GamepadNativeBridge.ListDevices();
  final Games = await FetchHostGameLibrary(Peer, Identity);
  if (!Context.mounted) return;
  await showModalBottomSheet<void>(
    context: Context,
    useSafeArea: true,
    constraints: const BoxConstraints(maxWidth: 640),
    showDragHandle: true,
    isScrollControlled: true,
    builder: (SheetContext) {
      var Local120 = HighRefresh120;
      return StatefulBuilder(
        builder: (SheetContext, SetLocal) => SafeArea(
          child: Padding(
            padding: const EdgeInsets.fromLTRB(16, 0, 16, 16),
            child: SingleChildScrollView(
              child: Column(
                mainAxisSize: MainAxisSize.min,
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Text(
                    '游戏串流与控制器',
                    style: Theme.of(SheetContext).textTheme.titleMedium,
                  ),
                  if (StatsSummary.isNotEmpty)
                    Padding(
                      padding: const EdgeInsets.only(top: 6),
                      child: Text(
                        StatsSummary,
                        style: Theme.of(SheetContext).textTheme.bodySmall,
                      ),
                    ),
                  SwitchListTile(
                    contentPadding: EdgeInsets.zero,
                    title: const Text('高帧率优先'),
                    subtitle: const Text('网络抖动或设备过热时自动安全回落至 60Hz/均衡档'),
                    value: Local120,
                    onChanged: (Value) {
                      SetLocal(() => Local120 = Value);
                      OnHighRefreshChanged(Value);
                    },
                  ),
                  Wrap(
                    spacing: 8,
                    children: [
                      FilledButton.tonalIcon(
                        onPressed: () {
                          Navigator.pop(SheetContext);
                          OnOpenOverlayConfig();
                        },
                        icon: const Icon(Icons.gamepad_outlined),
                        label: const Text('屏幕映射键位'),
                      ),
                      OutlinedButton.icon(
                        onPressed: () {
                          Navigator.pop(SheetContext);
                          OnRestoreDesktopInput();
                        },
                        icon: const Icon(Icons.mouse_outlined),
                        label: const Text('恢复桌面输入'),
                      ),
                    ],
                  ),
                  const Divider(height: 20),
                  Row(
                    children: [
                      Expanded(
                        child: Text(
                          '外接蓝牙/USB 手柄 (${Controllers.length})',
                          style: Theme.of(SheetContext).textTheme.titleSmall,
                        ),
                      ),
                      TextButton(
                        onPressed: () =>
                            unawaited(GamepadNativeBridge.Rumble()),
                        child: const Text('测试震动'),
                      ),
                    ],
                  ),
                  if (Controllers.isEmpty)
                    const Text('未检测到外接手柄。连接蓝牙/USB 手柄后会自动启用直通，断连瞬间自动归零防粘键。')
                  else
                    for (final Pad in Controllers)
                      ListTile(
                        dense: true,
                        contentPadding: EdgeInsets.zero,
                        leading: const Icon(Icons.sports_esports),
                        title: Text(Pad['name'] as String? ?? '外接手柄'),
                        subtitle: Text(
                          '槽位 ${(Pad['slot'] as int? ?? 0) + 1} · 已就绪',
                        ),
                      ),
                  const Divider(height: 20),
                  Text(
                    '主机受控游戏库 (${Games.length})',
                    style: Theme.of(SheetContext).textTheme.titleSmall,
                  ),
                  const SizedBox(height: 6),
                  if (Games.isEmpty)
                    const Text('主机暂未登记快捷游戏条目，可直接在桌面模式启动游戏并使用屏幕键位映射。')
                  else
                    for (final Game in Games)
                      ListTile(
                        dense: true,
                        contentPadding: EdgeInsets.zero,
                        leading: Icon(
                          Game.Installed
                              ? Icons.play_circle_outline
                              : Icons.error_outline,
                        ),
                        title: Text(Game.Title),
                        subtitle: Text(
                          Game.Installed
                              ? '预设键位：${Game.LayoutPresetId.isEmpty ? '默认' : Game.LayoutPresetId}'
                              : '已卸载或可执行文件缺失',
                        ),
                        trailing: Game.Installed
                            ? TextButton(
                                onPressed: () {
                                  Navigator.pop(SheetContext);
                                  OnOpenOverlayConfig();
                                },
                                child: const Text('进入'),
                              )
                            : null,
                      ),
                ],
              ),
            ),
          ),
        ),
      );
    },
  );
}
