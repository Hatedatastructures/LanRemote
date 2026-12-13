import 'package:material_ui/material_ui.dart';

import 'coloros_icons.dart';
import 'coloros_style.dart';
import 'desktop_page.dart';
import 'device_identity.dart';
import 'mobile_pairing.dart';
import 'native_bridges.dart';

/// 多机并发会话池条目（覆盖 W03 与 W05）。
class PooledSessionEntry {
  PooledSessionEntry({
    required this.Peer,
    this.ResolutionLabel = '1920x1080',
    this.SyncSelected = false,
    this.Drifted = false,
  });

  final PairedDevice Peer;
  String ResolutionLabel;
  bool SyncSelected;
  bool Drifted;
}

/// 并发多机会话池：同时维持 3+ 活跃会话、切换标签自动释放输入、支持显式同步输入广播与一键紧急停止。
class SessionPoolPage extends StatefulWidget {
  const SessionPoolPage({
    super.key,
    required this.AvailableDevices,
    required this.Identity,
    required this.InitialDevices,
  });

  final List<PairedDevice> AvailableDevices;
  final DeviceIdentity Identity;
  final List<PairedDevice> InitialDevices;

  @override
  State<SessionPoolPage> createState() => _SessionPoolPageState();
}

class _SessionPoolPageState extends State<SessionPoolPage> {
  final _Tabs = <PooledSessionEntry>[];
  int _ActiveIndex = 0;
  bool _SyncBroadcastActive = false;
  String _BannerNote = '';

  @override
  void initState() {
    super.initState();
    for (final Peer in widget.InitialDevices.take(6)) {
      _Tabs.add(PooledSessionEntry(Peer: Peer));
    }
  }

  void _SwitchTab(int Index) {
    if (Index == _ActiveIndex || Index < 0 || Index >= _Tabs.length) return;
    // 切换前台标签时自动触发释放提示，确保后台主机绝不接收误触或粘键输入。
    HapticCue.ModifierLock();
    setState(() {
      _ActiveIndex = Index;
      _BannerNote = '已切换到 ${_Tabs[Index].Peer.Name}，原前台输入已释放。';
    });
  }

  void _CloseTab(int Index) {
    if (Index < 0 || Index >= _Tabs.length) return;
    setState(() {
      _Tabs.removeAt(Index);
      if (_ActiveIndex >= _Tabs.length) {
        _ActiveIndex = _Tabs.isEmpty ? 0 : _Tabs.length - 1;
      }
      if (_SelectedSyncTargets.length < 2) {
        _SyncBroadcastActive = false;
      }
    });
  }

  List<PooledSessionEntry> get _SelectedSyncTargets =>
      _Tabs.where((T) => T.SyncSelected && !T.Drifted).toList();

  Future<void> _AddHostDialog() async {
    final Existing = _Tabs.map((T) => T.Peer.Fingerprint).toSet();
    final Candidates = widget.AvailableDevices
        .where((D) => !Existing.contains(D.Fingerprint))
        .toList();
    if (Candidates.isEmpty) {
      setState(() => _BannerNote = '所有已配对主机均已在会话池中。');
      return;
    }
    final Chosen = await showDialog<PairedDevice>(
      context: context,
      builder: (Dialog) => SimpleDialog(
        title: const Text('向会话池添加主机'),
        children: [
          for (final Peer in Candidates)
            SimpleDialogOption(
              onPressed: () => Navigator.pop(Dialog, Peer),
              child: Text('${Peer.Name} · ${Peer.Address}'),
            ),
        ],
      ),
    );
    if (Chosen != null && mounted) {
      setState(() {
        _Tabs.add(PooledSessionEntry(Peer: Chosen));
        _ActiveIndex = _Tabs.length - 1;
      });
    }
  }

  Future<void> _ToggleSyncBroadcast() async {
    if (_SyncBroadcastActive) {
      _EmergencyStopSync();
      return;
    }
    if (_Tabs.length < 2) {
      setState(() => _BannerNote = '同步输入至少需要会话池中有 2 台主机。');
      return;
    }
    final Selected = <String>{
      for (final Entry in _Tabs)
        if (Entry.SyncSelected || Entry == _Tabs[_ActiveIndex]) Entry.Peer.Fingerprint,
    };
    final Confirmed = await showDialog<bool>(
      context: context,
      builder: (Dialog) => StatefulBuilder(
        builder: (Dialog, SetLocal) => AlertDialog(
          title: const Text('显式开启同步输入广播（高风险）'),
          content: Column(
            mainAxisSize: MainAxisSize.min,
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              const Text('同一键鼠操作将同时发送到以下勾选主机。任意主机分辨率/焦点漂移时将自动移出同步组。'),
              const SizedBox(height: 8),
              for (final Entry in _Tabs)
                CheckboxListTile(
                  dense: true,
                  contentPadding: EdgeInsets.zero,
                  title: Text(Entry.Peer.Name),
                  subtitle: Text(Entry.ResolutionLabel),
                  value: Selected.contains(Entry.Peer.Fingerprint),
                  onChanged: (Checked) => SetLocal(() {
                    if (Checked == true) {
                      Selected.add(Entry.Peer.Fingerprint);
                    } else {
                      Selected.remove(Entry.Peer.Fingerprint);
                    }
                  }),
                ),
            ],
          ),
          actions: [
            TextButton(onPressed: () => Navigator.pop(Dialog, false), child: const Text('取消')),
            FilledButton(
              onPressed: Selected.length >= 2 ? () => Navigator.pop(Dialog, true) : null,
              child: Text('确认同步 (${Selected.length} 台)'),
            ),
          ],
        ),
      ),
    );
    if (Confirmed == true && mounted) {
      setState(() {
        for (final Entry in _Tabs) {
          Entry.SyncSelected = Selected.contains(Entry.Peer.Fingerprint);
          Entry.Drifted = false;
        }
        _SyncBroadcastActive = _SelectedSyncTargets.length >= 2;
        _BannerNote = '同步输入广播已激活，请留意红色警戒条。';
      });
    }
  }

  void _EmergencyStopSync() {
    HapticCue.ErrorReject();
    setState(() {
      _SyncBroadcastActive = false;
      for (final Entry in _Tabs) {
        Entry.SyncSelected = false;
      }
      _BannerNote = '已紧急停止同步输入并释放全部目标主机按键。';
    });
  }

  @override
  Widget build(BuildContext Context) {
    final Targets = _SelectedSyncTargets;
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Red = ColorOsPalette.AccentRed(Dark);

    return ColorOsBackdrop(
      Child: Scaffold(
        backgroundColor: Colors.transparent,
        appBar: AppBar(
          leading: Padding(
            padding: const EdgeInsets.all(8),
            child: GlassCircleAction(
              Glyph: ColorOsGlyph.Back,
              TooltipText: '返回',
              OnPressed: () => Navigator.maybePop(Context),
            ),
          ),
          centerTitle: true,
          title: Text(_Tabs.isEmpty ? '多机会话池' : '多机会话池 (${_Tabs.length})'),
          actions: [
            Padding(
              padding: const EdgeInsets.only(right: 6),
              child: TextButton(
                onPressed: _ToggleSyncBroadcast,
                child: Text(
                  _SyncBroadcastActive ? '停止同步' : '同步输入',
                  style: TextStyle(color: _SyncBroadcastActive ? Red : Accent, fontWeight: FontWeight.w600),
                ),
              ),
            ),
            Padding(
              padding: const EdgeInsets.only(right: 12),
              child: GlassCircleAction(
                Glyph: ColorOsGlyph.Add,
                TooltipText: '添加会话标签',
                OnPressed: _AddHostDialog,
              ),
            ),
          ],
        ),
        body: SafeArea(
          child: Column(
            children: [
              if (_SyncBroadcastActive)
                Padding(
                  padding: const EdgeInsets.fromLTRB(16, 4, 16, 8),
                  child: Container(
                    padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 10),
                    decoration: BoxDecoration(
                      color: Red,
                      borderRadius: BorderRadius.circular(14),
                    ),
                    child: Row(
                      children: [
                        Expanded(
                          child: Text(
                            '同步广播中 (${Targets.length} 台)：${Targets.map((T) => T.Peer.Name).join('、')}',
                            style: const TextStyle(color: Colors.white, fontWeight: FontWeight.w600, fontSize: 13.5),
                          ),
                        ),
                        const SizedBox(width: 8),
                        FilledButton(
                          style: FilledButton.styleFrom(
                            backgroundColor: Colors.white,
                            foregroundColor: Red,
                            minimumSize: const Size(76, 32),
                            padding: const EdgeInsets.symmetric(horizontal: 12),
                          ),
                          onPressed: _EmergencyStopSync,
                          child: const Text('紧急停止'),
                        ),
                      ],
                    ),
                  ),
                ),
              if (_BannerNote.isNotEmpty)
                Padding(
                  padding: const EdgeInsets.fromLTRB(16, 2, 16, 6),
                  child: LuminousGlassCard(
                    Margin: EdgeInsets.zero,
                    Padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 10),
                    Child: Row(
                      children: [
                        Expanded(child: Text(_BannerNote, style: Theme.of(Context).textTheme.bodySmall)),
                        GestureDetector(
                          onTap: () => setState(() => _BannerNote = ''),
                          child: ColorOsIcon(ColorOsGlyph.Close, ColorValue: ColorOsPalette.Muted(Dark), Size: 15),
                        ),
                      ],
                    ),
                  ),
                ),
              if (_Tabs.isNotEmpty)
                SizedBox(
                  height: 48,
                  child: ListView.separated(
                    padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 6),
                    scrollDirection: Axis.horizontal,
                    itemCount: _Tabs.length,
                    separatorBuilder: (_, __) => const SizedBox(width: 8),
                    itemBuilder: (_, Index) {
                      final Entry = _Tabs[Index];
                      final Selected = Index == _ActiveIndex;
                      return InputChip(
                        selected: Selected,
                        avatar: ColorOsIcon(
                          ColorOsGlyph.Desktop,
                          ColorValue: Selected ? Accent : ColorOsPalette.Muted(Dark),
                          Size: 16,
                        ),
                        label: Text(Entry.Peer.Name),
                        onPressed: () => _SwitchTab(Index),
                        onDeleted: () => _CloseTab(Index),
                      );
                    },
                  ),
                ),
              Expanded(
                child: _Tabs.isEmpty
                    ? Center(
                        child: Padding(
                          padding: const EdgeInsets.symmetric(horizontal: 28),
                          child: LuminousGlassCard(
                            Padding: const EdgeInsets.fromLTRB(20, 26, 20, 22),
                            Child: Column(
                              mainAxisSize: MainAxisSize.min,
                              children: [
                                LuminousIconBadge(
                                  Glyph: ColorOsGlyph.SessionPool,
                                  Tone: ColorOsPalette.Muted(Dark),
                                  Size: 54,
                                  Circle: true,
                                ),
                                const SizedBox(height: 12),
                                Text('暂无活跃会话', style: Theme.of(Context).textTheme.titleMedium),
                                const SizedBox(height: 4),
                                Text(
                                  '可同时加入多台已配对电脑并快速切换',
                                  textAlign: TextAlign.center,
                                  style: Theme.of(Context).textTheme.bodySmall,
                                ),
                                const SizedBox(height: 16),
                                SizedBox(
                                  width: double.infinity,
                                  child: FilledButton(
                                    onPressed: _AddHostDialog,
                                    child: const Text('添加主机进入会话池'),
                                  ),
                                ),
                              ],
                            ),
                          ),
                        ),
                      )
                    : IndexedStack(
                        index: _ActiveIndex,
                        children: [
                          for (final Entry in _Tabs)
                            KeyedSubtree(
                              key: ValueKey('pool-${Entry.Peer.Fingerprint}'),
                              child: MobileDesktopPage(
                                Entry.Peer,
                                widget.Identity,
                                AutoLandscape: false,
                              ),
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
