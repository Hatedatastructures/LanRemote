import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:crypto/crypto.dart';
import 'package:material_ui/material_ui.dart';

import 'device_identity.dart';
import 'live_island.dart';
import 'task_center.dart';

enum TransferDirection { Upload, Download }

enum TransferState {
  Queued,
  Running,
  Paused,
  NeedsConfirm,
  Completed,
  Failed,
  Cancelled,
}

/// 多文件可断点续传队列项（覆盖 O02）。
class TransferEntry {
  const TransferEntry({
    required this.Id,
    required this.DeviceFingerprint,
    required this.DeviceName,
    required this.Direction,
    required this.FileName,
    required this.LocalPath,
    required this.TotalBytes,
    this.TransferredBytes = 0,
    this.Sha256Hex = '',
    this.SourceModifiedMs = 0,
    this.State = TransferState.Queued,
    this.Message = '',
    this.Version = 1,
  });

  final String Id;
  final String DeviceFingerprint;
  final String DeviceName;
  final TransferDirection Direction;
  final String FileName;
  final String LocalPath;
  final int TotalBytes;
  final int TransferredBytes;
  final String Sha256Hex;
  final int SourceModifiedMs;
  final TransferState State;
  final String Message;
  final int Version;

  bool get Finished =>
      State == TransferState.Cancelled || State == TransferState.Completed;

  double get Progress =>
      TotalBytes <= 0 ? 0 : (TransferredBytes / TotalBytes).clamp(0, 1);

  TransferEntry CopyWith({
    int? TransferredBytes,
    String? Sha256Hex,
    TransferState? State,
    String? Message,
    int? Version,
  }) => TransferEntry(
    Id: Id,
    DeviceFingerprint: DeviceFingerprint,
    DeviceName: DeviceName,
    Direction: Direction,
    FileName: FileName,
    LocalPath: LocalPath,
    TotalBytes: TotalBytes,
    TransferredBytes: TransferredBytes ?? this.TransferredBytes,
    Sha256Hex: Sha256Hex ?? this.Sha256Hex,
    SourceModifiedMs: SourceModifiedMs,
    State: State ?? this.State,
    Message: Message ?? this.Message,
    Version: Version ?? (this.Version + 1),
  );

  Map<String, Object> ToJson() => {
    'id': Id,
    'peer': DeviceFingerprint,
    'name': DeviceName,
    'dir': Direction.name,
    'file': FileName,
    'path': LocalPath,
    'total': TotalBytes,
    'done': TransferredBytes,
    'sha256': Sha256Hex,
    'mtime': SourceModifiedMs,
    'state': State.name,
    'msg': Message,
    'ver': Version,
  };

  static TransferEntry FromJson(Map<String, dynamic> Data) => TransferEntry(
    Id: Data['id'] as String? ?? '',
    DeviceFingerprint: Data['peer'] as String? ?? '',
    DeviceName: Data['name'] as String? ?? '',
    Direction: Data['dir'] == 'Download'
        ? TransferDirection.Download
        : TransferDirection.Upload,
    FileName: Data['file'] as String? ?? '',
    LocalPath: Data['path'] as String? ?? '',
    TotalBytes: Data['total'] as int? ?? 0,
    TransferredBytes: Data['done'] as int? ?? 0,
    Sha256Hex: Data['sha256'] as String? ?? '',
    SourceModifiedMs: Data['mtime'] as int? ?? 0,
    State: TransferState.values.firstWhere(
      (S) => S.name == Data['state'],
      orElse: () => TransferState.Paused,
    ),
    Message: Data['msg'] as String? ?? '',
    Version: Data['ver'] as int? ?? 1,
  );
}

/// 持久化多文件队列控制器：支持暂停、断点续传、源文件变更重确认及取消清理残片。
class TransferQueueController extends ChangeNotifier {
  TransferQueueController({MobileStore? Store, TaskCenterController? Tasks})
    : _Store = Store ?? MobileStore(),
      _Tasks = Tasks;

  final MobileStore _Store;
  final TaskCenterController? _Tasks;
  final _Entries = <String, TransferEntry>{};

  List<TransferEntry> ForDevice(String Fingerprint) =>
      _Entries.values.where((E) => E.DeviceFingerprint == Fingerprint).toList();

  TransferEntry? Find(String Id) => _Entries[Id];

  List<TransferEntry> get All => _Entries.values.toList();

  Future<void> PurgeDevice(String Fingerprint) async {
    for (final Entry in ForDevice(Fingerprint)) {
      _Entries.remove(Entry.Id);
      LiveIslandController.Instance.Remove('xfer_${Entry.Id}');
    }
    notifyListeners();
    await _Store.Write(
      'transfers',
      jsonEncode([for (final Entry in _Entries.values) Entry.ToJson()]),
    );
  }

  Future<void> Load() async {
    try {
      final Raw = await _Store.Read('transfers');
      if (Raw == null || Raw.isEmpty) return;
      final Rows = jsonDecode(Raw) as List<dynamic>;
      _Entries.clear();
      for (final Row in Rows.whereType<Map<String, dynamic>>()) {
        final Entry = TransferEntry.FromJson(Row);
        if (Entry.Id.isNotEmpty) {
          // 进程重启后，原先运行中的项自动转入可续传的暂停态。
          _Entries[Entry.Id] = Entry.State == TransferState.Running
              ? Entry.CopyWith(
                  State: TransferState.Paused,
                  Message: '上次会话已结束，需重传',
                )
              : Entry;
        }
      }
      notifyListeners();
    } catch (_) {}
  }

  Future<TransferEntry> Enqueue({
    required String DeviceFingerprint,
    required String DeviceName,
    required TransferDirection Direction,
    required String FileName,
    required String LocalPath,
    required int TotalBytes,
    int SourceModifiedMs = 0,
  }) async {
    final Id =
        'xfer-${DateTime.now().microsecondsSinceEpoch}-${_Entries.length}';
    final Entry = TransferEntry(
      Id: Id,
      DeviceFingerprint: DeviceFingerprint,
      DeviceName: DeviceName,
      Direction: Direction,
      FileName: FileName,
      LocalPath: LocalPath,
      TotalBytes: TotalBytes,
      SourceModifiedMs: SourceModifiedMs,
      State: TransferState.Queued,
      Message: '排队中',
    );
    _Entries[Id] = Entry;
    while (_Entries.length > 60) {
      final OldestKey = _Entries.keys.first;
      _Entries.remove(OldestKey);
      LiveIslandController.Instance.Remove('xfer_$OldestKey');
    }
    await _SyncAndPersist(Entry);
    return Entry;
  }

  Future<void> Advance(
    String Id,
    int TransferredBytes, {
    String Message = '传输中',
  }) async {
    final Existing = _Entries[Id];
    if (Existing == null ||
        (Existing.State != TransferState.Queued &&
            Existing.State != TransferState.Running))
      return;
    final Next = Existing.CopyWith(
      TransferredBytes: TransferredBytes.clamp(0, Existing.TotalBytes),
      State: TransferState.Running,
      Message: Message,
    );
    _Entries[Id] = Next;
    await _SyncAndPersist(Next);
    if (!identical(_Entries[Id], Next)) return;
    final Pct = (Next.Progress * 100).round().clamp(0, 100);
    final Arrow = Next.Direction == TransferDirection.Download ? '↓' : '↑';
    LiveIslandController.Instance.Upsert(
      LiveIslandItem(
        Id: 'xfer_${Next.Id}',
        Kind: LiveIslandKind.Transfer,
        Title:
            '${Next.Direction == TransferDirection.Download ? '下载' : '上传'} ${Next.FileName}',
        Body: '${Next.DeviceName} · $Message · $Pct%',
        ShortText: '$Arrow $Pct%',
        Progress: Pct,
        Max: 100,
        StartedAtMs: DateTime.now().millisecondsSinceEpoch,
        PrimaryLabel: '查看传输',
        SecondaryLabel: '取消传输',
        DeepLink: 'lanremote://transfer/${Uri.encodeComponent(Next.Id)}',
        OnSecondary: () => unawaited(Cancel(Next.Id)),
      ),
    );
  }

  Future<void> _Change(
    String Id,
    TransferState State,
    String Message, {
    String? Digest,
  }) async {
    final Existing = _Entries[Id];
    if (Existing == null || Existing.Finished) return;
    final Completed = State == TransferState.Completed;
    if (State != TransferState.Cancelled &&
        (Existing.State == TransferState.Failed ||
            Existing.State == TransferState.NeedsConfirm))
      return;
    final Next = Existing.CopyWith(
      State: State,
      Message: Message,
      Sha256Hex: Digest,
      TransferredBytes: Completed ? Existing.TotalBytes : null,
    );
    _Entries[Id] = Next;
    LiveIslandController.Instance.Remove('xfer_$Id');
    await _SyncAndPersist(
      Next,
      NotifySystem: Completed || State == TransferState.Failed,
    );
  }

  Future<void> Pause(String Id, {String Reason = '已暂停，当前会话内可继续'}) =>
      _Change(Id, TransferState.Paused, Reason);

  /// 文件检查期间可能发生取消或设备移除。只提交同一条记录的恢复结果。
  Future<TransferState> PrepareResume(String Id) async {
    final Existing = _Entries[Id];
    if (Existing == null || Existing.Finished)
      return Existing?.State ?? TransferState.Cancelled;
    var State = TransferState.Queued;
    var Message = '等待继续传输';
    if (Existing.Direction == TransferDirection.Upload &&
        Existing.LocalPath.isNotEmpty) {
      final Stat = await File(Existing.LocalPath).stat();
      if (!identical(_Entries[Id], Existing))
        return _Entries[Id]?.State ?? TransferState.Cancelled;
      if (Stat.type != FileSystemEntityType.file) {
        State = TransferState.Failed;
        Message = '源文件已不存在';
      } else if (Existing.SourceModifiedMs > 0 &&
          (Stat.size != Existing.TotalBytes ||
              Stat.modified.millisecondsSinceEpoch !=
                  Existing.SourceModifiedMs)) {
        State = TransferState.NeedsConfirm;
        Message = '源文件已变化，请确认是否重新发送';
      }
    }
    final Next = Existing.CopyWith(
      State: State,
      Message: Message,
      TransferredBytes: State == TransferState.NeedsConfirm ? 0 : null,
    );
    _Entries[Id] = Next;
    await _SyncAndPersist(Next);
    return _Entries[Id]?.State ?? TransferState.Cancelled;
  }

  Future<void> Complete(String Id, {String Sha256Hex = ''}) => _Change(
    Id,
    TransferState.Completed,
    Sha256Hex.isEmpty ? '传输完成' : '已完成 · SHA-256 校验通过',
    Digest: Sha256Hex,
  );

  Future<void> Fail(String Id, String Reason) =>
      _Change(Id, TransferState.Failed, Reason);

  /// 先发布取消状态，避免清理残片期间的迟到进度重开任务。
  Future<void> Cancel(String Id, {String? PartialPath}) async {
    if (_Entries[Id]?.Finished != false) return;
    final Saved = _Change(Id, TransferState.Cancelled, '已取消并清理残片');
    if (PartialPath != null && PartialPath.isNotEmpty) {
      try {
        final Partial = File(PartialPath);
        if (await Partial.exists()) await Partial.delete();
      } catch (_) {}
    }
    await Saved;
  }

  /// 构造协议层 `Kind::FileResumeOffer` 负载：[8字节总长][8字节续传偏移][UTF-8 文件名]。
  static Uint8List EncodeResumeOffer(
    String FileName,
    int TotalBytes,
    int OffsetBytes,
  ) {
    final NameBytes = utf8.encode(FileName);
    final Packet = Uint8List(16 + NameBytes.length);
    final View = ByteData.sublistView(Packet);
    View.setUint64(0, TotalBytes);
    View.setUint64(8, OffsetBytes);
    Packet.setRange(16, Packet.length, NameBytes);
    return Packet;
  }

  /// 计算本地文件 SHA-256，用于续传完成后校验一致性。
  static Future<String> ComputeFileSha256(File Target) async {
    final DigestValue = await sha256.bind(Target.openRead()).first;
    return DigestValue.toString();
  }

  @override
  void dispose() {
    for (final Id in _Entries.keys) {
      LiveIslandController.Instance.Remove('xfer_$Id');
    }
    super.dispose();
  }

  Future<void> _SyncAndPersist(
    TransferEntry Entry, {
    bool NotifySystem = false,
  }) async {
    notifyListeners();
    try {
      final Recent = _Entries.values.skip(
        (_Entries.length - 60).clamp(0, _Entries.length),
      );
      await _Store.Write(
        'transfers',
        jsonEncode([for (final E in Recent) E.ToJson()]),
      );
    } catch (_) {}
    if (!identical(_Entries[Entry.Id], Entry)) return;
    if (_Tasks != null) {
      final Status = switch (Entry.State) {
        TransferState.Queued || TransferState.Running => TaskStatus.Running,
        TransferState.Paused || TransferState.NeedsConfirm => TaskStatus.Paused,
        TransferState.Completed => TaskStatus.Completed,
        TransferState.Failed => TaskStatus.Failed,
        TransferState.Cancelled => TaskStatus.Cancelled,
      };
      await _Tasks.Upsert(
        TaskItem(
          Id: Entry.Id,
          Kind: TaskKind.Transfer,
          DeviceFingerprint: Entry.DeviceFingerprint,
          DeviceName: Entry.DeviceName,
          Title:
              '${Entry.Direction == TransferDirection.Upload ? '发送' : '接收'} ${Entry.FileName}',
          Detail:
              '${Entry.Message} (${Entry.TransferredBytes}/${Entry.TotalBytes} 字节)',
          Status: Status,
          UpdatedAtMs: DateTime.now().millisecondsSinceEpoch,
          Progress: Entry.Progress,
          Version: Entry.Version,
        ),
        SendNotification: NotifySystem,
      );
    }
  }
}
