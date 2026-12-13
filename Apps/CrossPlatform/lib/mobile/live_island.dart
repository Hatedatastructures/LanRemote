import 'dart:async';

import 'package:material_ui/material_ui.dart';

import 'native_bridges.dart';

/// 系统实况通知任务类型（严格通过系统官方 Live Updates 接口呈现，不自绘悬浮窗）。
enum LiveIslandKind {
  Reconnecting,
  Session,
  Transfer,
  Terminal,
}

/// 单条系统实况活动快照。
class LiveIslandItem {
  const LiveIslandItem({
    required this.Id,
    required this.Kind,
    required this.Title,
    required this.Body,
    required this.ShortText,
    this.Progress = -1,
    this.Max = 100,
    required this.StartedAtMs,
    this.ShowChronometer = false,
    this.PrimaryLabel = '回到画面',
    this.SecondaryLabel = '断开连接',
    this.DeepLink = 'lanremote://live',
    this.OnPrimary,
    this.OnSecondary,
  });

  final String Id;
  final LiveIslandKind Kind;
  final String Title;
  final String Body;
  final String ShortText;
  final int Progress;
  final int Max;
  final int StartedAtMs;
  final bool ShowChronometer;
  final String PrimaryLabel;
  final String SecondaryLabel;
  final String DeepLink;
  final VoidCallback? OnPrimary;
  final VoidCallback? OnSecondary;

  int get Priority => switch (Kind) {
    LiveIslandKind.Reconnecting => 4,
    LiveIslandKind.Session => 3,
    LiveIslandKind.Transfer => 2,
    LiveIslandKind.Terminal => 1,
  };

  String get WireKindName => switch (Kind) {
    LiveIslandKind.Reconnecting => 'reconnecting',
    LiveIslandKind.Session => 'session',
    LiveIslandKind.Transfer => 'transfer',
    LiveIslandKind.Terminal => 'terminal',
  };
}

/// 全局系统实况通知状态机：
/// 自动按优先级挑选主实况任务（重连 > 远控会话 > 文件传输 > 终端任务），
/// 直接调用 Android 16 官方 Live Updates 接口（Android 14/15 优雅降级为系统常驻实况卡片与前台保活）。
class LiveIslandController extends ChangeNotifier {
  LiveIslandController._() {
    TaskNotificationBridge.RegisterLiveActionHandler(_HandleNativeAction);
  }

  static final LiveIslandController Instance = LiveIslandController._();

  final _Items = <String, LiveIslandItem>{};
  Timer? _DemoTimer;
  String? _LastSyncedSignature;

  bool get HasActive => _Items.isNotEmpty;
  int get ActiveCount => _Items.length;

  LiveIslandItem? get Active {
    if (_Items.isEmpty) return null;
    LiveIslandItem? Best;
    for (final Item in _Items.values) {
      if (Best == null || Item.Priority > Best.Priority) {
        Best = Item;
      }
    }
    return Best;
  }

  void Upsert(LiveIslandItem Item, {bool SyncNative = true}) {
    _Items[Item.Id] = Item;
    notifyListeners();
    if (SyncNative) _SyncNative();
  }

  void Remove(String Id, {bool SyncNative = true}) {
    final Removed = _Items.remove(Id);
    if (Removed == null) return;
    notifyListeners();
    if (SyncNative) _SyncNative();
  }

  void ClearAll({bool SyncNative = true}) {
    _DemoTimer?.cancel();
    _DemoTimer = null;
    if (_Items.isEmpty) return;
    _Items.clear();
    notifyListeners();
    if (SyncNative) _SyncNative();
  }

  void _HandleNativeAction(String Action, String Id) {
    final Target = _Items[Id] ?? Active;
    if (Target == null) return;
    if (Action == 'disconnect' || Action == 'cancel') {
      Target.OnSecondary?.call();
      Remove(Target.Id, SyncNative: true);
    } else if (Action == 'open') {
      Target.OnPrimary?.call();
    }
  }

  void _SyncNative() {
    final Current = Active;
    if (Current == null) {
      if (_LastSyncedSignature != null) {
        _LastSyncedSignature = null;
        unawaited(TaskNotificationBridge.StopLiveActivity());
      }
      return;
    }
    final Sig =
        '${Current.Id}|${Current.WireKindName}|${Current.Title}|${Current.Body}|${Current.ShortText}|${Current.Progress}/${Current.Max}';
    if (Sig == _LastSyncedSignature) return;
    _LastSyncedSignature = Sig;
    unawaited(
      TaskNotificationBridge.UpdateLiveActivity(
        Id: Current.Id,
        Kind: Current.WireKindName,
        Title: Current.Title,
        Body: Current.Body,
        ShortText: Current.ShortText,
        Progress: Current.Progress,
        Max: Current.Max,
        StartedAtMs: Current.StartedAtMs,
        ShowChronometer: Current.ShowChronometer,
        PrimaryLabel: Current.PrimaryLabel,
        SecondaryLabel: Current.SecondaryLabel,
        DeepLink: Current.DeepLink,
      ),
    );
  }

  /// 向系统实况通知接口发送一条 6 秒三态实况测试（远控计时 → 文件传输进度 → 结束），供用户在系统状态栏/通知栏验收。
  void StartSystemNotificationTest() {
    _DemoTimer?.cancel();
    final Started = DateTime.now().millisecondsSinceEpoch;
    var Step = 0;

    void Emit() {
      if (Step == 0) {
        Upsert(
          LiveIslandItem(
            Id: 'live_test',
            Kind: LiveIslandKind.Session,
            Title: '正在远控 WANG',
            Body: '局域网免中继直连 · 键鼠触控已就绪',
            ShortText: 'WANG',
            StartedAtMs: Started,
            ShowChronometer: true,
            PrimaryLabel: '回到画面',
            SecondaryLabel: '结束测试',
            OnSecondary: StopSystemNotificationTest,
          ),
        );
      } else if (Step >= 1 && Step <= 3) {
        final Pct = Step * 30;
        Upsert(
          LiveIslandItem(
            Id: 'live_test',
            Kind: LiveIslandKind.Transfer,
            Title: '正在传输 LanRemote-0.6.50.zip',
            Body: '局域网直传 · $Pct%',
            ShortText: '↓ $Pct%',
            Progress: Pct,
            Max: 100,
            StartedAtMs: Started,
            PrimaryLabel: '查看传输',
            SecondaryLabel: '取消测试',
            OnSecondary: StopSystemNotificationTest,
          ),
        );
      } else {
        StopSystemNotificationTest();
        return;
      }
      Step++;
    }

    Emit();
    _DemoTimer = Timer.periodic(const Duration(milliseconds: 1600), (_) => Emit());
  }

  void StopSystemNotificationTest() {
    _DemoTimer?.cancel();
    _DemoTimer = null;
    Remove('live_test');
  }
}
