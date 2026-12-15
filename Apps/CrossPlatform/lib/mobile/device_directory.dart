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
  bool Matches(String Query, PairedDevice Peer, [String Status = '']) => [
    Peer.Name,
    Peer.Address,
    Project,
    Location,
    Owner,
    MacAddress,
    Status,
  ].any((V) => V.toLowerCase().contains(Query.trim().toLowerCase()));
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
  final _Requests = <String, Object>{};
  bool _Disposed = false;

  String DisplayStatus(String Id) => switch (Status[Id]) {
    null => '检测中',
    '未确认能力，请核对接收端版本' => '能力未确认',
    final Value => Value,
  };

  Map<String, DeviceLabels> Labels = {};
  final Status = <String, String>{};
  final ValueNotifier<int> StatusRevision = ValueNotifier<int>(0);
  final Capabilities = <String, int>{};
  final ExtendedCapabilities = <String, int>{};
  final Thumbnails = <String, Uint8List>{};
  final HostSpecs = <String, HostHardwareInfo>{};

  Future<void> Load() async {
    final Value = await Store.Read('directory');
    final Data = Value == null
        ? <String, dynamic>{}
        : jsonDecode(Value) as Map<String, dynamic>;
    Labels = Data.map(
      (Key, V) =>
          MapEntry(Key, DeviceLabels.FromJson(V as Map<String, dynamic>)),
    );
    try {
      final RawThumbs = await Store.Read('wallpapers_v2');
      if (RawThumbs != null && RawThumbs.isNotEmpty) {
        final MapData = jsonDecode(RawThumbs) as Map<String, dynamic>;
        for (final Entry in MapData.entries) {
          if (Entry.value is String && (Entry.value as String).isNotEmpty) {
            Thumbnails[Entry.key] = base64Decode(Entry.value as String);
          }
        }
      }
    } catch (_) {}
    try {
      final RawSpecs = await Store.Read('host_specs');
      if (RawSpecs != null && RawSpecs.isNotEmpty) {
        final MapData = jsonDecode(RawSpecs) as Map<String, dynamic>;
        for (final Entry in MapData.entries) {
          if (Entry.value is Map<String, dynamic>) {
            final Parsed = HostHardwareInfo.FromJson(
              Entry.value as Map<String, dynamic>,
            );
            if (Parsed.HasAny) HostSpecs[Entry.key] = Parsed;
          }
        }
      }
    } catch (_) {}
  }

  /// 向受控主机拉取真实 CPU / GPU / RAM / 系统版本 / 主板 / 网卡 / 显示器规格并缓存。
  Future<HostHardwareInfo?> FetchHostSpecs(
    PairedDevice Peer,
    DeviceIdentity Identity,
  ) async {
    final Key = "specs:${Peer.Fingerprint}";
    final Request = _Requests[Key] = Object();
    bool Current() => !_Disposed && identical(_Requests[Key], Request);
    LanLink? Link;
    try {
      Link = await Peer.Open(Identity);
      await Link.Send(WireKind.HostInfoReq);
      final Reply = await Link.Read(const Duration(seconds: 4));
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
      if (!Current()) return null;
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
    } catch (_) {
      return null;
    } finally {
      Link?.Close();
    }
  }

  Future<void> SaveHostSpecs() async {
    try {
      final Encoded = <String, Map<String, Object>>{
        for (final Entry in HostSpecs.entries) Entry.key: Entry.value.ToJson(),
      };
      await Store.Write('host_specs', jsonEncode(Encoded));
    } catch (_) {}
  }

  /// 轻量拉取受控主机真实桌面壁纸（WireKind.PreviewSnapshotReq + [1]，非窗口截图），
  /// 并缓存到本地供「可控设备」与「设备详情」卡片展示电脑壁纸。
  Future<Uint8List?> FetchThumbnail(
    PairedDevice Peer,
    DeviceIdentity Identity,
  ) async {
    final Key = "image:${Peer.Fingerprint}";
    final Request = _Requests[Key] = Object();
    bool Current() => !_Disposed && identical(_Requests[Key], Request);
    LanLink? Link;
    try {
      Link = await Peer.Open(Identity);
      await Link.Send(WireKind.PreviewSnapshotReq, const [1]);
      final Reply = await Link.Read(const Duration(seconds: 4));
      if (Reply.Kind != WireKind.PreviewSnapshotData ||
          Reply.Body.length <= 12) {
        return null;
      }
      final Jpeg = Uint8List.fromList(Reply.Body.sublist(12));
      if (Jpeg.isEmpty || Jpeg.length > 350 * 1024) return null;
      if (!Current()) return null;
      final Prev = Thumbnails[Peer.Fingerprint];
      if (Prev != null && listEquals(Prev, Jpeg)) {
        return null;
      }
      Thumbnails[Peer.Fingerprint] = Jpeg;
      StatusRevision.value++;
      unawaited(SaveThumbnails());
      return Jpeg;
    } catch (_) {
      return null;
    } finally {
      Link?.Close();
    }
  }

  Future<void> SaveThumbnails() async {
    try {
      final Encoded = <String, String>{
        for (final Entry in Thumbnails.entries)
          Entry.key: base64Encode(Entry.value),
      };
      await Store.Write('wallpapers_v2', jsonEncode(Encoded));
    } catch (_) {}
  }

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
    _Requests.removeWhere((Key, _) => Key.endsWith(':$Fingerprint'));
    Labels.remove(Fingerprint);
    Status.remove(Fingerprint);
    Capabilities.remove(Fingerprint);
    ExtendedCapabilities.remove(Fingerprint);
    final HadThumb = Thumbnails.remove(Fingerprint) != null;
    final HadSpecs = HostSpecs.remove(Fingerprint) != null;
    StatusRevision.value++;
    await Save(Labels);
    if (HadThumb) await SaveThumbnails();
    if (HadSpecs) await SaveHostSpecs();
  }

  void Dispose() {
    _Disposed = true;
    StatusRevision.dispose();
  }

  bool HasVerifiedError(String Fingerprint) {
    final S = Status[Fingerprint];
    return S != null && S != '在线' && S != '离线';
  }

  bool SetOnline(String Fingerprint, bool Online) {
    if (_Disposed) return false;
    final Next = Online ? '在线' : '离线';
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

  Future<bool> Probe(PairedDevice Peer, DeviceIdentity Identity) async {
    if (Peer.Port == 45865) return false;
    final Id = Peer.Fingerprint;
    Capabilities.remove(Id);
    final Key = "probe:${Peer.Fingerprint}";
    final Request = _Requests[Key] = Object();
    bool Current() => !_Disposed && identical(_Requests[Key], Request);
    LanLink? Link;
    try {
      Link = await Peer.Open(Identity);
      await Link.Send(WireKind.ToolCapabilities, const [2]);
      final Reply = await Link.Read();
      if (Reply.Kind != WireKind.ToolCapabilitiesReply ||
          (Reply.Body.length != 1 && Reply.Body.length != 9)) {
        throw const MobileIssue('版本不兼容');
      }
      if (!Current()) return false;
      Capabilities[Id] = Reply.Body.first;
      if (Reply.Body.length == 9) {
        var Mask = 0;
        for (var I = 1; I < 9; ++I) {
          Mask = (Mask << 8) | Reply.Body[I];
        }
        ExtendedCapabilities[Id] = Mask;
      } else {
        ExtendedCapabilities.remove(Id);
      }
      SetOnline(Id, true);
      return true;
    } on PeerRejected catch (Error) {
      if (!Current()) return false;
      Status[Id] = Error.Code == 1 ? '未授权' : '主机拒绝请求';
      StatusRevision.value++;
    } on HandshakeException {
      if (!Current()) return false;
      Status[Id] = '身份核验未通过';
      StatusRevision.value++;
    } on SocketException {
      if (!Current()) return false;
      SetOnline(Id, false);
    } on TimeoutException {
      if (!Current()) return false;
      SetOnline(Id, false);
    } on LinkLost {
      if (!Current()) return false;
      Status[Id] = '未确认能力，请核对接收端版本';
      StatusRevision.value++;
    } catch (_) {
      if (!Current()) return false;
      SetOnline(Id, false);
    } finally {
      Link?.Close();
    }
    return false;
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
