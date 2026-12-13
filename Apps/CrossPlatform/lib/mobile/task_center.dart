import 'dart:async';
import 'dart:convert';

import 'package:material_ui/material_ui.dart';

import 'coloros_icons.dart';
import 'coloros_style.dart';
import 'device_identity.dart';
import 'live_island.dart';
import 'native_bridges.dart';

enum TaskKind { Transfer, Terminal, Batch, Session }

enum TaskStatus { Running, Paused, Detached, Completed, Failed, Cancelled }

/// 统一任务中心单条记录（覆盖 O01/O02/T03/T06/M01/M02）。
class TaskItem {
  const TaskItem({
    required this.Id,
    required this.Kind,
    required this.DeviceFingerprint,
    required this.DeviceName,
    required this.Title,
    required this.Detail,
    required this.Status,
    required this.UpdatedAtMs,
    this.Progress = 0,
    this.Version = 1,
    this.ExpiresAtMs = 0,
  });

  final String Id;
  final TaskKind Kind;
  final String DeviceFingerprint;
  final String DeviceName;
  final String Title;
  final String Detail;
  final TaskStatus Status;
  final int UpdatedAtMs;
  final double Progress;
  final int Version;
  final int ExpiresAtMs;

  bool get Active =>
      Status == TaskStatus.Running ||
      Status == TaskStatus.Paused ||
      Status == TaskStatus.Detached;

  Map<String, Object> ToJson() => {
    'id': Id,
    'kind': Kind.name,
    'peer': DeviceFingerprint,
    'name': DeviceName,
    'title': Title,
    'detail': Detail,
    'status': Status.name,
    'updated': UpdatedAtMs,
    'progress': Progress,
    'version': Version,
    'expires': ExpiresAtMs,
  };

  static TaskItem FromJson(Map<String, dynamic> Data) => TaskItem(
    Id: Data['id'] as String? ?? '',
    Kind: TaskKind.values.firstWhere(
      (V) => V.name == Data['kind'],
      orElse: () => TaskKind.Transfer,
    ),
    DeviceFingerprint: Data['peer'] as String? ?? '',
    DeviceName: Data['name'] as String? ?? '',
    Title: Data['title'] as String? ?? '',
    Detail: Data['detail'] as String? ?? '',
    Status: TaskStatus.values.firstWhere(
      (V) => V.name == Data['status'],
      orElse: () => TaskStatus.Completed,
    ),
    UpdatedAtMs: Data['updated'] as int? ?? 0,
    Progress: (Data['progress'] as num?)?.toDouble().clamp(0, 1) ?? 0,
    Version: Data['version'] as int? ?? 1,
    ExpiresAtMs: Data['expires'] as int? ?? 0,
  );
}

/// 持久化任务中心控制器：统一聚合传输、离线保留终端与批量作业，按事件版本去重并联动系统通知。
class TaskCenterController extends ChangeNotifier {
  TaskCenterController([MobileStore? Store]) : _Store = Store ?? MobileStore();

  final MobileStore _Store;
  final _Items = <String, TaskItem>{};
  bool _NotificationsEnabled = false;

  bool get NotificationsEnabled => _NotificationsEnabled;

  List<TaskItem> get AllTasks {
    final List = _Items.values.toList()
      ..sort((A, B) => B.UpdatedAtMs.compareTo(A.UpdatedAtMs));
    return List;
  }

  List<TaskItem> get ActiveTasks => AllTasks.where((T) => T.Active).toList();
  List<TaskItem> get FinishedTasks => AllTasks.where((T) => !T.Active).toList();

  Future<void> Load() async {
    try {
      final Raw = await _Store.Read('tasks');
      if (Raw != null && Raw.isNotEmpty) {
        final Decoded = jsonDecode(Raw) as List<dynamic>;
        _Items.clear();
        for (final Row in Decoded.whereType<Map<String, dynamic>>()) {
          final Item = TaskItem.FromJson(Row);
          if (Item.Id.isNotEmpty) _Items[Item.Id] = Item;
        }
      }
      _NotificationsEnabled = await TaskNotificationBridge.HasPermission();
      notifyListeners();
    } catch (_) {}
  }

  Future<bool> EnableNotifications() async {
    _NotificationsEnabled = await TaskNotificationBridge.RequestPermission();
    notifyListeners();
    return _NotificationsEnabled;
  }

  Future<void> Upsert(TaskItem Item, {bool SendNotification = false}) async {
    final Existing = _Items[Item.Id];
    if (Existing != null && Item.Version < Existing.Version) {
      return;
    }
    _Items[Item.Id] = Item;
    if (_Items.length > 60) {
      final Sorted = _Items.values.toList()
        ..sort((A, B) => B.UpdatedAtMs.compareTo(A.UpdatedAtMs));
      final Keep = Sorted.take(60).map((E) => E.Id).toSet();
      _Items.removeWhere((K, _) => !Keep.contains(K));
    }
    notifyListeners();
    if (Item.Kind == TaskKind.Terminal) {
      if (Item.Active) {
        LiveIslandController.Instance.Upsert(
          LiveIslandItem(
            Id: 'term_${Item.Id}',
            Kind: LiveIslandKind.Terminal,
            Title: Item.Title,
            Body: '${Item.DeviceName} · ${StatusText(Item.Status)}',
            ShortText: '>_ 运行中',
            StartedAtMs: Item.UpdatedAtMs > 0
                ? Item.UpdatedAtMs
                : DateTime.now().millisecondsSinceEpoch,
            ShowChronometer: true,
            PrimaryLabel: '查看终端',
            SecondaryLabel: '隐藏提醒',
            DeepLink: 'lanremote://tasks/${Item.Id}',
          ),
        );
      } else {
        LiveIslandController.Instance.Remove('term_${Item.Id}');
      }
    }
    await _Persist();
    if (SendNotification && _NotificationsEnabled) {
      final Channel = switch (Item.Kind) {
        TaskKind.Transfer => 'transfer',
        TaskKind.Session => 'session',
        TaskKind.Terminal || TaskKind.Batch => 'task',
      };
      // 锁屏与通知栏仅使用非敏感摘要，正文不暴露命令行或凭据。
      await TaskNotificationBridge.Notify(
        Id: Item.Id,
        Channel: Channel,
        Title: Item.Title,
        Body: '${Item.DeviceName} · ${StatusText(Item.Status)}',
        Progress: Item.Status == TaskStatus.Running
            ? (Item.Progress * 100).round()
            : -1,
        Ongoing: Item.Status == TaskStatus.Running,
        Version: Item.Version,
        DeepLink: 'lanremote://tasks/${Item.Id}',
      );
    }
  }

  Future<void> Remove(String Id) async {
    _Items.remove(Id);
    LiveIslandController.Instance.Remove('term_$Id');
    notifyListeners();
    await TaskNotificationBridge.Cancel(Id);
    await _Persist();
  }

  /// 撤销设备信任或撤权时立即清理其全部任务与通知，防止旧通知回跳。
  Future<void> PurgeDevice(String DeviceFingerprint) async {
    final RemovedIds = _Items.values
        .where((T) => T.DeviceFingerprint == DeviceFingerprint)
        .map((T) => T.Id)
        .toList();
    for (final Id in RemovedIds) {
      _Items.remove(Id);
      LiveIslandController.Instance.Remove('term_$Id');
      await TaskNotificationBridge.Cancel(Id);
    }
    if (RemovedIds.isNotEmpty) {
      notifyListeners();
      await _Persist();
    }
  }

  Future<void> ClearFinished() async {
    _Items.removeWhere((_, Item) => !Item.Active);
    notifyListeners();
    await _Persist();
  }

  Future<void> _Persist() async {
    try {
      final Payload = jsonEncode(AllTasks.take(60).map((T) => T.ToJson()).toList());
      await _Store.Write('tasks', Payload);
    } catch (_) {}
  }

  static String StatusText(TaskStatus Status) => switch (Status) {
    TaskStatus.Running => '进行中',
    TaskStatus.Paused => '已暂停',
    TaskStatus.Detached => '后台保留中',
    TaskStatus.Completed => '已完成',
    TaskStatus.Failed => '执行失败',
    TaskStatus.Cancelled => '已取消',
  };
}

/// 移动端“任务”页：集中展示传输队列、终端保留倒计时与任务完成提醒。
class TaskCenterView extends StatelessWidget {
  const TaskCenterView({
    super.key,
    required this.Controller,
    required this.OnOpenTask,
  });

  final TaskCenterController Controller;
  final void Function(TaskItem Item) OnOpenTask;

  @override
  Widget build(BuildContext Context) => ListenableBuilder(
    listenable: Controller,
    builder: (Context, _) {
      final Active = Controller.ActiveTasks;
      final Finished = Controller.FinishedTasks;
      final Dark = Theme.of(Context).brightness == Brightness.dark;
      final Accent = ColorOsPalette.Accent(Dark);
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
            title: const Text('任务中心'),
            actions: [
              if (!Controller.NotificationsEnabled)
                Padding(
                  padding: const EdgeInsets.only(right: 8),
                  child: FilledButton.tonalIcon(
                    onPressed: () => unawaited(Controller.EnableNotifications()),
                    icon: ColorOsIcon(ColorOsGlyph.Bell, ColorValue: Accent, Size: 16),
                    label: const Text('开启提醒'),
                  ),
                ),
              if (Finished.isNotEmpty)
                Padding(
                  padding: const EdgeInsets.only(right: 12),
                  child: GlassCircleAction(
                    Glyph: ColorOsGlyph.Clean,
                    TooltipText: '清理已完成记录',
                    OnPressed: () => unawaited(Controller.ClearFinished()),
                  ),
                ),
            ],
          ),
          body: SafeArea(
            child: ListView(
              padding: const EdgeInsets.fromLTRB(16, 4, 16, 24),
              children: [
                if (Active.isEmpty && Finished.isEmpty)
                  LuminousGlassCard(
                    Padding: const EdgeInsets.all(20),
                    Child: Row(
                      children: [
                        LuminousIconBadge(
                          Glyph: ColorOsGlyph.Tasks,
                          Tone: ColorOsPalette.AccentMint(Dark),
                          Size: 48,
                        ),
                        const SizedBox(width: 14),
                        Expanded(
                          child: Column(
                            crossAxisAlignment: CrossAxisAlignment.start,
                            children: [
                              Text('当前没有后台任务', style: Theme.of(Context).textTheme.titleMedium),
                              const SizedBox(height: 4),
                              Text(
                                '发起文件传输、后台保留终端或批量维护任务后，进度和一键续接入口会实时聚合在这里。',
                                style: Theme.of(Context).textTheme.bodySmall,
                              ),
                            ],
                          ),
                        ),
                      ],
                    ),
                  ),
                if (Active.isNotEmpty) ...[
                  ColorOsSectionTitle('进行中与可续接 (${Active.length})'),
                  for (final Item in Active) _TaskCard(Context, Item, Accent, Dark),
                ],
                if (Finished.isNotEmpty) ...[
                  ColorOsSectionTitle('最近完成与记录 (${Finished.length})'),
                  for (final Item in Finished) _TaskCard(Context, Item, Accent, Dark),
                ],
              ],
            ),
          ),
        ),
      );
    },
  );

  Widget _TaskCard(BuildContext Context, TaskItem Item, Color Accent, bool Dark) {
    final ColorOsGlyph Glyph = switch (Item.Kind) {
      TaskKind.Transfer => ColorOsGlyph.Files,
      TaskKind.Terminal => ColorOsGlyph.Terminal,
      TaskKind.Batch => ColorOsGlyph.TeamShield,
      TaskKind.Session => ColorOsGlyph.Desktop,
    };
    final Tone = switch (Item.Status) {
      TaskStatus.Completed => ColorOsPalette.AccentMint(Dark),
      TaskStatus.Failed => Colors.redAccent,
      TaskStatus.Paused || TaskStatus.Detached => ColorOsPalette.AccentAmber(Dark),
      _ => Accent,
    };
    final RemainingMin = Item.ExpiresAtMs > 0
        ? ((Item.ExpiresAtMs - DateTime.now().millisecondsSinceEpoch) / 60000).ceil()
        : 0;
    final Extra = Item.Status == TaskStatus.Detached && RemainingMin > 0
        ? ' · 剩余约 $RemainingMin 分钟'
        : '';
    return LuminousGlassCard(
      OnTap: () => OnOpenTask(Item),
      Padding: const EdgeInsets.all(15),
      Child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Row(
            children: [
              LuminousIconBadge(Glyph: Glyph, Tone: Tone, Size: 42),
              const SizedBox(width: 12),
              Expanded(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Row(
                      children: [
                        Expanded(
                          child: Text(
                            Item.Title,
                            maxLines: 1,
                            overflow: TextOverflow.ellipsis,
                            style: Theme.of(Context).textTheme.titleMedium,
                          ),
                        ),
                        const SizedBox(width: 6),
                        ColorOsStatusPill(
                          Label: TaskCenterController.StatusText(Item.Status),
                          Tone: Tone,
                          Glowing: Item.Status == TaskStatus.Running,
                        ),
                      ],
                    ),
                    const SizedBox(height: 3),
                    Text(
                      '${Item.DeviceName}$Extra · ${Item.Detail}',
                      maxLines: 2,
                      overflow: TextOverflow.ellipsis,
                      style: Theme.of(Context).textTheme.bodySmall,
                    ),
                  ],
                ),
              ),
              const SizedBox(width: 6),
              ColorOsIcon(ColorOsGlyph.ChevronRight, ColorValue: ColorOsPalette.Muted(Dark), Size: 18),
            ],
          ),
          if (Item.Status == TaskStatus.Running) ...[
            const SizedBox(height: 10),
            ClipRRect(
              borderRadius: BorderRadius.circular(99),
              child: LinearProgressIndicator(
                minHeight: 6,
                value: Item.Progress > 0 ? Item.Progress : null,
              ),
            ),
          ],
        ],
      ),
    );
  }
}
