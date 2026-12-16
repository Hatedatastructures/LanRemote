import 'dart:convert';
import 'dart:async';
import 'dart:io';

import 'package:flutter/foundation.dart';
import 'package:material_ui/material_ui.dart';

import 'device_identity.dart';
import 'lan_link.dart';
import 'mobile_pairing.dart';

class DeviceLabels {
  const DeviceLabels({
    this.Project = '',
    this.Location = '',
    this.Owner = '',
    this.MacAddress = '',
    this.LastSeen = 0,
  });
  final String Project, Location, Owner, MacAddress;
  final int LastSeen;
  Map<String, Object> ToJson() => {
    'project': Project,
    'location': Location,
    'owner': Owner,
    if (MacAddress.isNotEmpty) 'mac': MacAddress,
    'seen': LastSeen,
  };
  static DeviceLabels FromJson(Map<String, dynamic> Data) => DeviceLabels(
    Project: Data['project'] as String? ?? '',
    Location: Data['location'] as String? ?? '',
    Owner: Data['owner'] as String? ?? '',
    MacAddress: Data['mac'] as String? ?? '',
    LastSeen: Data['seen'] as int? ?? 0,
  );
  DeviceLabels SeenNow() => DeviceLabels(
    Project: Project,
    Location: Location,
    Owner: Owner,
    MacAddress: MacAddress,
    LastSeen: DateTime.now().millisecondsSinceEpoch,
  );
  bool _Matches(String Query, PairedDevice Peer, String Status) =>
      Peer.Name.toLowerCase().contains(Query) ||
      Peer.Address.toLowerCase().contains(Query) ||
      Project.toLowerCase().contains(Query) ||
      Location.toLowerCase().contains(Query) ||
      Owner.toLowerCase().contains(Query) ||
      MacAddress.toLowerCase().contains(Query) ||
      Status.toLowerCase().contains(Query);
}

/// 受控主机真实硬件与系统规格（通过 WireKind.HostInfoReq 拉取并持久化缓存）。
class HostHardwareInfo {
  const HostHardwareInfo({
    this.Os = '',
    this.Cpu = '',
    this.Gpu = '',
    this.Ram = '',
    this.Board = '',
    this.Nic = '',
    this.Display = '',
    this.Uptime = '',
    this.UpdatedAt = 0,
    this.VirtualDisplayReady = false,
    this.VirtualDisplayStatus = -1,
  });

  final String Os, Cpu, Gpu, Ram, Board, Nic, Display, Uptime;
  final int UpdatedAt;
  final bool VirtualDisplayReady;
  final int VirtualDisplayStatus;

  bool get HasAny =>
      Os.isNotEmpty ||
      Cpu.isNotEmpty ||
      Gpu.isNotEmpty ||
      Ram.isNotEmpty ||
      Board.isNotEmpty ||
      Nic.isNotEmpty ||
      Display.isNotEmpty;

  Map<String, Object> ToJson() => {
    if (Os.isNotEmpty) 'os': Os,
    if (Cpu.isNotEmpty) 'cpu': Cpu,
    if (Gpu.isNotEmpty) 'gpu': Gpu,
    if (Ram.isNotEmpty) 'ram': Ram,
    if (Board.isNotEmpty) 'board': Board,
    if (Nic.isNotEmpty) 'nic': Nic,
    if (Display.isNotEmpty) 'display': Display,
    if (Uptime.isNotEmpty) 'uptime': Uptime,
    if (UpdatedAt > 0) 'updatedAt': UpdatedAt,
    'virtualDisplayReady': VirtualDisplayReady,
    if (VirtualDisplayStatus >= 0) 'virtualDisplayStatus': VirtualDisplayStatus,
  };

  static HostHardwareInfo FromJson(Map<String, dynamic> Data) =>
      HostHardwareInfo(
        Os: (Data['os'] as String? ?? '').trim(),
        Cpu: (Data['cpu'] as String? ?? '').trim(),
        Gpu: (Data['gpu'] as String? ?? '').trim(),
        Ram: (Data['ram'] as String? ?? '').trim(),
        Board: (Data['board'] as String? ?? '').trim(),
        Nic: (Data['nic'] as String? ?? '').trim(),
        Display: (Data['display'] as String? ?? '').trim(),
        Uptime: (Data['uptime'] as String? ?? '').trim(),
        UpdatedAt: Data['updatedAt'] as int? ?? 0,
        VirtualDisplayReady: Data['virtualDisplayReady'] == true,
        VirtualDisplayStatus: Data['virtualDisplayStatus'] as int? ?? -1,
      );
}

class DeviceDirectory {
  final Store = MobileStore();
  final _Requests = <(int, String), VoidCallback>{};
  final _Queued = <String, Future<void>>{};
  Future<void>? _Loading;
  bool _Disposed = false;

  String DisplayStatus(String Id) => switch (Status[Id]) {
    null => '检测中',
    '未确认能力，请核对接收端版本' => '能力未确认',
    final Value => Value,
  };

  /// 只读取一次状态，组内保留设备的原顺序。空查询无需读取标签。
  Map<String, List<PairedDevice>> Groups(
    List<PairedDevice> Devices,
    String Query, {
    required bool Grouped,
  }) {
    final Search = Query.trim().toLowerCase();
    final Result = <String, List<PairedDevice>>{};
    for (final Peer in Devices) {
      final State = DisplayStatus(Peer.Fingerprint);
      if (Search.isNotEmpty && !For(Peer)._Matches(Search, Peer, State))
        continue;
      final Key = Grouped && State != '在线' ? '其他' : State;
      (Result[Key] ??= []).add(Peer);
    }
    return Result;
  }

  Map<String, DeviceLabels> Labels = {};
  final Status = <String, String>{};
  final ValueNotifier<int> StatusRevision = ValueNotifier<int>(0);
  final Capabilities = <String, int>{};
  final ExtendedCapabilities = <String, int>{};
  final Thumbnails = <String, Uint8List>{};
  final HostSpecs = <String, HostHardwareInfo>{};

  bool NeedsThumbnail(String Id) =>
      !_Disposed &&
      !Thumbnails.containsKey(Id) &&
      !_Requests.containsKey((WireKind.PreviewSnapshotReq, Id));
  bool NeedsSpecs(String Id) =>
      !_Disposed &&
      !HostSpecs.containsKey(Id) &&
      !_Requests.containsKey((WireKind.HostInfoReq, Id));

  Future<void> Load() => _Loading ??= _Load().whenComplete(() {
    _Loading = null;
  });

  Future<void> _Load() async {
    await Future.wait([
      _LoadLabels(),
      _LoadCache(
        'wallpapers_v2',
        Thumbnails,
        (Value) =>
            Value is String && Value.isNotEmpty ? base64Decode(Value) : null,
      ),
      _LoadCache('host_specs', HostSpecs, (Value) {
        if (Value is! Map<String, dynamic>) return null;
        final Info = HostHardwareInfo.FromJson(Value);
        return Info.HasAny ? Info : null;
      }),
    ]);
  }

  Future<void> _LoadLabels() async {
    final Value = await Store.ReadAfterWrites('directory');
    if (_Disposed) return;
    final Data = Value == null
        ? <String, dynamic>{}
        : jsonDecode(Value) as Map<String, dynamic>;
    Labels = Data.map(
      (Key, V) =>
          MapEntry(Key, DeviceLabels.FromJson(V as Map<String, dynamic>)),
    );
  }

  Future<void> _LoadCache<T>(
    String Key,
    Map<String, T> Target,
    T? Function(Object?) Decode,
  ) async {
    try {
      final Raw = await Store.ReadAfterWrites(Key);
      if (_Disposed || Raw == null || Raw.isEmpty) return;
      final Data = jsonDecode(Raw) as Map<String, dynamic>;
      for (final Entry in Data.entries) {
        try {
          final Item = Decode(Entry.value);
          if (Item != null) Target[Entry.key] = Item;
        } catch (_) {
          // 一个设备的缓存损坏不影响其余项。
        }
      }
    } catch (_) {}
  }

  // 写入开始前的变化共用同一份快照。写入过程中再次变化时，只排一次后续写入。
  Future<void> _SaveCache(String Key, Object Function() Snapshot) =>
      _Queued.putIfAbsent(
        Key,
        () => Store.WriteCurrent(Key, () {
          _Queued.remove(Key);
          return jsonEncode(Snapshot());
        }).catchError((Object _) {}),
      );

  /// 同一设备的同类读取只保留最新一次。关闭已经建立的旧连接，迟到的连接不能发包。
  Future<T> _Query<T>(
    PairedDevice Peer,
    DeviceIdentity Identity,
    int Kind,
    List<int> Body,
    T Fallback,
    T Function(LanFrame) Publish, {
    void Function(Object)? Failed,
  }) async {
    if (_Disposed) return Fallback;
    final Key = (Kind, Peer.Fingerprint);
    LanLink? Opened;
    void Cancel() {
      final Link = Opened;
      Opened = null;
      Link?.Close();
    }

    _Requests[Key]?.call();
    _Requests[Key] = Cancel;
    bool Current() => identical(_Requests[Key], Cancel);
    try {
      final Link = await Peer.Open(Identity);
      Opened = Link;
      if (!Current()) return Fallback;
      await Link.Send(Kind, Body);
      if (!Current()) return Fallback;
      final Reply = await Link.Read(
        Kind == WireKind.ToolCapabilities
            ? LanLink.SetupWait
            : const Duration(seconds: 4),
      );
      return Current() ? Publish(Reply) : Fallback;
    } catch (Error) {
      if (Current()) Failed?.call(Error);
      return Fallback;
    } finally {
      if (Current()) _Requests.remove(Key);
      Cancel();
    }
  }

  /// 查询当前设备的硬件规格。相同结果只更新缓存时间。
  Future<HostHardwareInfo?> FetchHostSpecs(
    PairedDevice Peer,
    DeviceIdentity Identity,
  ) => _Query<HostHardwareInfo?>(
    Peer,
    Identity,
    WireKind.HostInfoReq,
    const [],
    null,
    (Reply) {
      if (Reply.Kind != WireKind.HostInfoReply || Reply.Body.isEmpty) {
        return null;
      }
      final Decoded = jsonDecode(utf8.decode(Reply.Body));
      if (Decoded is! Map<String, dynamic>) return null;
      final Info = HostHardwareInfo.FromJson({
        ...Decoded,
        'updatedAt': DateTime.now().millisecondsSinceEpoch,
      });
      if (!Info.HasAny) return null;
      final Prev = HostSpecs[Peer.Fingerprint];
      final Same =
          Prev != null &&
          Prev.Os == Info.Os &&
          Prev.Cpu == Info.Cpu &&
          Prev.Gpu == Info.Gpu &&
          Prev.Ram == Info.Ram &&
          Prev.Board == Info.Board &&
          Prev.Nic == Info.Nic &&
          Prev.Display == Info.Display &&
          Prev.VirtualDisplayReady == Info.VirtualDisplayReady &&
          Prev.VirtualDisplayStatus == Info.VirtualDisplayStatus;
      HostSpecs[Peer.Fingerprint] = Info;
      unawaited(SaveHostSpecs());
      return Same ? null : Info;
    },
  );

  Future<void> SaveHostSpecs() => _SaveCache(
    'host_specs',
    () => HostSpecs.map((Key, Value) => MapEntry(Key, Value.ToJson())),
  );

  /// 参数 1 只读桌面壁纸。缓存持有独立字节，后续通知按这份数组的身份比较。
  Future<Uint8List?> FetchThumbnail(
    PairedDevice Peer,
    DeviceIdentity Identity,
  ) => _Query<Uint8List?>(
    Peer,
    Identity,
    WireKind.PreviewSnapshotReq,
    const [1],
    null,
    (Reply) {
      if (Reply.Kind != WireKind.PreviewSnapshotData ||
          Reply.Body.length <= 12) {
        return null;
      }
      if (Reply.Body.length - 12 > 350 * 1024) return null;
      final Bytes = Uint8List.sublistView(Reply.Body, 12);
      final Prev = Thumbnails[Peer.Fingerprint];
      if (Prev != null && listEquals(Prev, Bytes)) return null;
      final Jpeg = Uint8List.fromList(Bytes);
      Thumbnails[Peer.Fingerprint] = Jpeg;
      StatusRevision.value++;
      unawaited(SaveThumbnails());
      return Jpeg;
    },
  );

  Future<void> SaveThumbnails() => _SaveCache(
    'wallpapers_v2',
    () => Thumbnails.map((Key, Value) => MapEntry(Key, base64Encode(Value))),
  );

  DeviceLabels For(PairedDevice Peer) =>
      Labels[Peer.Fingerprint] ?? const DeviceLabels();
  Future<void> Save(Map<String, DeviceLabels> Next) async {
    Labels = Next;
    await Store.Write(
      'directory',
      jsonEncode(Next.map((K, V) => MapEntry(K, V.ToJson()))),
    );
  }

  Future<void> RemoveDevice(String Fingerprint) async {
    final Loading = _Loading;
    if (Loading != null) await Loading;
    for (final Kind in [
      WireKind.HostInfoReq,
      WireKind.PreviewSnapshotReq,
      WireKind.ToolCapabilities,
    ]) {
      _Requests.remove((Kind, Fingerprint))?.call();
    }
    Labels.remove(Fingerprint);
    Status.remove(Fingerprint);
    Capabilities.remove(Fingerprint);
    ExtendedCapabilities.remove(Fingerprint);
    final HadThumb = Thumbnails.remove(Fingerprint) != null;
    final HadSpecs = HostSpecs.remove(Fingerprint) != null;
    if (!_Disposed) StatusRevision.value++;
    await Future.wait([
      Save(Labels),
      if (HadThumb) SaveThumbnails(),
      if (HadSpecs) SaveHostSpecs(),
    ]);
  }

  void Dispose() {
    _Disposed = true;
    for (final Cancel in _Requests.values) {
      Cancel();
    }
    _Requests.clear();
    StatusRevision.dispose();
  }

  bool HasVerifiedError(String Fingerprint) {
    final S = Status[Fingerprint];
    return S != null && S != '在线' && S != '离线';
  }

  bool SetOnline(String Fingerprint, bool Online) =>
      _SetStatus(Fingerprint, Online ? '在线' : '离线');

  bool _SetStatus(String Fingerprint, String Next) {
    if (_Disposed) return false;
    if (Status[Fingerprint] == Next) return false;
    Status[Fingerprint] = Next;
    StatusRevision.value++;
    return true;
  }

  /// 极速局域网 TCP 端口探活（在线或进程关闭时通常 3-10ms 返回，断电/休眠最长 900ms 超时）。
  Future<bool> QuickPingLan(PairedDevice Peer) async {
    if (!Peer.HasLan ||
        Peer.Address.isEmpty ||
        Peer.Port <= 0 ||
        Peer.Port == 45865) {
      return false;
    }
    Socket? Sock;
    try {
      Sock = await Socket.connect(
        Peer.Address,
        Peer.Port,
        timeout: const Duration(milliseconds: 900),
      );
      return true;
    } catch (_) {
      return false;
    } finally {
      Sock?.destroy();
    }
  }

  Future<void>? _Refresh;
  bool get Refreshing => _Refresh != null;

  /// 最多三台设备同时刷新。调用方只整表替换设备，保留的对象在一轮中只读取一次。
  Future<void> Refresh(
    List<PairedDevice> Function() Devices,
    DeviceIdentity Identity,
    PairedDevice Function(PairedDevice) Prepare,
    VoidCallback Changed,
  ) => _Refresh ??= _RefreshDevices(Devices, Identity, Prepare, Changed)
      .whenComplete(() {
        _Refresh = null;
      });

  Future<void> _RefreshDevices(
    List<PairedDevice> Function() Devices,
    DeviceIdentity Identity,
    PairedDevice Function(PairedDevice) Prepare,
    VoidCallback Changed,
  ) async {
    if (_Disposed) return;
    var Snapshot = Devices();
    var Next = 0;
    final Started = Set<PairedDevice>.identity();
    final Seen = Set<PairedDevice>.identity();

    Future<void> Worker() async {
      while (!_Disposed) {
        final List = Devices();
        if (!identical(Snapshot, List)) {
          Snapshot = List;
          Next = 0;
        }
        if (Next >= List.length) return;
        final Peer = List[Next++];
        if (!Started.add(Peer)) continue;
        final Armed = Prepare(Peer);
        final Id = Peer.Fingerprint;
        final Before = Status[Id];
        final Online = await Probe(Armed, Identity);
        if (_Disposed ||
            (!identical(List, Devices()) && !Devices().contains(Peer)))
          continue;
        if (Before != Status[Id]) Changed();
        if (Online) {
          Seen.add(Peer);
          final Results = await Future.wait<Object?>([
            FetchThumbnail(Armed, Identity),
            FetchHostSpecs(Armed, Identity),
          ]);
          if (!_Disposed && Results.any((Item) => Item != null)) Changed();
        }
      }
    }

    await Future.wait([for (var I = 0; I < 3; I++) Worker()]);
    if (!_Disposed && Seen.isNotEmpty) {
      await Save({
        ...Labels,
        for (final Peer in Devices())
          if (Seen.contains(Peer)) Peer.Fingerprint: For(Peer).SeenNow(),
      });
    }
  }

  bool IsProbing(String Id) =>
      _Requests.containsKey((WireKind.ToolCapabilities, Id));

  Future<bool> Probe(PairedDevice Peer, DeviceIdentity Identity) {
    if (_Disposed || Peer.Port == 45865) return Future.value(false);
    final Id = Peer.Fingerprint;
    Capabilities.remove(Id);
    ExtendedCapabilities.remove(Id);
    return _Query(
      Peer,
      Identity,
      WireKind.ToolCapabilities,
      const [2],
      false,
      (Reply) {
        if (Reply.Kind != WireKind.ToolCapabilitiesReply ||
            (Reply.Body.length != 1 && Reply.Body.length != 9)) {
          throw const MobileIssue('版本不兼容');
        }
        Capabilities[Id] = Reply.Body.first;
        if (Reply.Body.length == 9) {
          ExtendedCapabilities[Id] = ByteData.sublistView(
            Reply.Body,
          ).getUint64(1);
        }
        SetOnline(Id, true);
        return true;
      },
      Failed: (Error) {
        final Message = switch (Error) {
          PeerRejected(Code: 1) => '未授权',
          PeerRejected() => '主机拒绝请求',
          HandshakeException() => '身份核验未通过',
          LinkLost() => '未确认能力，请核对接收端版本',
          _ => '离线',
        };
        _SetStatus(Id, Message);
      },
    );
  }
}

Future<DeviceLabels?> EditDeviceLabels(
  BuildContext Context,
  PairedDevice Peer,
  DeviceLabels Original,
) {
  var Project = Original.Project,
      Location = Original.Location,
      Owner = Original.Owner,
      MacAddress = Original.MacAddress;
  return showDialog<DeviceLabels>(
    context: Context,
    builder: (Dialog) => AlertDialog(
      title: Text('设备分组 · ${Peer.Name}'),
      content: SingleChildScrollView(
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            TextFormField(
              initialValue: Project,
              maxLength: 64,
              decoration: const InputDecoration(labelText: '项目'),
              onChanged: (V) => Project = V.trim(),
            ),
            TextFormField(
              initialValue: Location,
              maxLength: 64,
              decoration: const InputDecoration(labelText: '位置'),
              onChanged: (V) => Location = V.trim(),
            ),
            TextFormField(
              initialValue: Owner,
              maxLength: 64,
              decoration: const InputDecoration(labelText: '负责人'),
              onChanged: (V) => Owner = V.trim(),
            ),
            TextFormField(
              initialValue: MacAddress,
              maxLength: 17,
              decoration: const InputDecoration(
                labelText: '网卡 MAC（用于局域网远程唤醒）',
                hintText: 'AA:BB:CC:DD:EE:FF',
              ),
              onChanged: (V) => MacAddress = V.trim().toUpperCase(),
            ),
          ],
        ),
      ),
      actions: [
        TextButton(
          onPressed: () => Navigator.pop(Dialog),
          child: const Text('取消'),
        ),
        FilledButton(
          onPressed: () => Navigator.pop(
            Dialog,
            DeviceLabels(
              Project: Project,
              Location: Location,
              Owner: Owner,
              MacAddress: MacAddress,
              LastSeen: Original.LastSeen,
            ),
          ),
          child: const Text('保存'),
        ),
      ],
    ),
  );
}
