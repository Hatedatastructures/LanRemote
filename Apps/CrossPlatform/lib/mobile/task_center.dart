import 'dart:async';
import 'dart:convert';

import 'package:flutter/foundation.dart';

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

  Future<void> _Persist() async {
    try {
      final Payload = jsonEncode(
        AllTasks.take(60).map((T) => T.ToJson()).toList(),
      );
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
