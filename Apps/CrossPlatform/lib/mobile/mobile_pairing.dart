import 'dart:convert';
import 'dart:async';
import 'dart:io';
import 'dart:typed_data';

import 'package:crypto/crypto.dart';

import 'device_identity.dart';
import 'lan_link.dart';
import 'relay.dart';

Uint8List _HexToBytes(String Hex) => Uint8List.fromList([
  for (int I = 0; I + 1 < Hex.length; I += 2)
    int.parse(Hex.substring(I, I + 2), radix: 16),
]);

/// 与 Windows C++ `ComputeAccountLanProof` 逐字节一致的同账号局域网鉴权 HMAC-SHA256。
Uint8List ComputeAccountLanProof(
  List<int> Secret,
  String ClientFingerprintHex,
  String ServerFingerprintHex,
) {
  final Prefix = utf8.encode('LanRemote-LanAccountAuth-v1');
  final Payload = <int>[
    ...Prefix,
    ..._HexToBytes(ClientFingerprintHex),
    ..._HexToBytes(ServerFingerprintHex),
  ];
  return Uint8List.fromList(Hmac(sha256, Secret).convert(Payload).bytes);
}

final _UnsafeName = RegExp(r'[\x00-\x1f\x7f-\x9f\u2028-\u202e\u2066-\u2069]');

class LanPairCode {
  LanPairCode._(
    this.Address,
    this.Port,
    this.Fingerprint,
    this.Token,
    this.RelayPin,
  );
  final String? RelayPin;
  final String Address, Fingerprint;
  final int Port;
  final Uint8List Token;

  static LanPairCode Parse(String Value) {
    final Fields = Value.trim().split(':');
    final Hub = Fields.first == 'LR2';
    if (Fields.length != (Hub ? 6 : 5) ||
        (!Hub && Fields.first != 'LR1') ||
        !ValidAddress(Fields[1]) ||
        !RegExp(r'^\d{1,5}$').hasMatch(Fields[2]) ||
        !DeviceDigest.hasMatch(Fields[3]) ||
        (Hub && !DeviceDigest.hasMatch(Fields[4])) ||
        !DeviceDigest.hasMatch(Fields.last)) {
      throw const MobileIssue('请输入被控电脑生成的完整添加码。');
    }
    final Port = int.parse(Fields[2]);
    if (Port == 0 || Port > 65535) throw const MobileIssue('添加码端口无效。');
    final Token = Uint8List.fromList([
      for (int I = 0; I < 64; I += 2)
        int.parse(Fields.last.substring(I, I + 2), radix: 16),
    ]);
    return LanPairCode._(
      Fields[1],
      Port,
      Fields[3].toLowerCase(),
      Token,
      Hub ? Fields[4].toLowerCase() : null,
    );
  }

  bool get Named =>
      Token[0] == 76 && Token[1] == 82 && Token[2] == 80 && Token[3] == 1;
}

class PairedDevice {
  const PairedDevice(
    this.Name,
    this.Address,
    this.Port,
    this.Fingerprint, {
    this.Relay,
    bool? HasLan,
    this.AccountLanSecret,
  }) : HasLan = HasLan ?? Relay == null;
  final bool HasLan;
  final RelayProfile? Relay;
  final String Name, Address, Fingerprint;
  final int Port;
  final List<int>? AccountLanSecret;

  /// 标准化局域网端点键（`ip:port`）；同一局域网端口同一时刻只可能对应一台主机。
  String get LanEndpointKey {
    if (!HasLan) return '';
    final Host = Address.trim().toLowerCase();
    if (Host.isEmpty || Port <= 0) return '';
    return '$Host:$Port';
  }

  /// 按证书指纹与局域网 `IP:Port` 双重去重（靠前项优先，自动继承旧记录的中继与账号密钥）。
  static List<PairedDevice> Deduplicate(Iterable<PairedDevice> Devices) {
    final Result = <PairedDevice>[];
    final ByFingerprint = <String, int>{};
    final ByLanEndpoint = <String, int>{};
    for (final Device in Devices) {
      final FpKey = Device.Fingerprint.trim().toLowerCase();
      final LanKey = Device.LanEndpointKey;
      final ExistingFpIdx = FpKey.isEmpty ? null : ByFingerprint[FpKey];
      if (ExistingFpIdx != null) {
        Result[ExistingFpIdx] = Result[ExistingFpIdx].Merge(Device);
        final MergedLan = Result[ExistingFpIdx].LanEndpointKey;
        if (MergedLan.isNotEmpty) {
          ByLanEndpoint.putIfAbsent(MergedLan, () => ExistingFpIdx);
        }
        continue;
      }
      final ExistingLanIdx = LanKey.isEmpty ? null : ByLanEndpoint[LanKey];
      if (ExistingLanIdx != null) {
        final Current = Result[ExistingLanIdx];
        Result[ExistingLanIdx] = PairedDevice(
          Current.Name.isNotEmpty ? Current.Name : Device.Name,
          Current.Address,
          Current.Port,
          Current.Fingerprint,
          Relay: Current.Relay ?? Device.Relay,
          HasLan: Current.HasLan || Device.HasLan,
          AccountLanSecret: Current.AccountLanSecret ?? Device.AccountLanSecret,
        );
        continue;
      }
      final NextIdx = Result.length;
      Result.add(Device);
      if (FpKey.isNotEmpty) ByFingerprint[FpKey] = NextIdx;
      if (LanKey.isNotEmpty) ByLanEndpoint[LanKey] = NextIdx;
    }
    return Result;
  }

  Map<String, Object> ToJson() => {
    'name': Name,
    'address': Address,
    'port': Port,
    'fingerprint': Fingerprint,
    'lan': HasLan,
    if (Relay != null) 'relay': Relay!.ToJson(),
  };

  PairedDevice Merge(PairedDevice? Previous) {
    if (Previous == null || Previous.Fingerprint != Fingerprint) return this;
    final Direct = HasLan ? this : Previous.HasLan ? Previous : this;
    return PairedDevice(
      Name,
      Direct.Address,
      Direct.Port,
      Fingerprint,
      Relay: Relay ?? Previous.Relay,
      HasLan: HasLan || Previous.HasLan,
      AccountLanSecret: AccountLanSecret ?? Previous.AccountLanSecret,
    );
  }

  Future<LanLink> Open(DeviceIdentity Identity, {bool PreferRelay = false}) async {
    final Hub = Relay;
    if (HasLan && (!PreferRelay || Hub == null)) {
      try {
        final Link = await LanLink.Open(Address, Port, Fingerprint, Identity.Context());
        try {
          if (AccountLanSecret != null && AccountLanSecret!.length == 32) {
            final Proof = ComputeAccountLanProof(
              AccountLanSecret!,
              Identity.Fingerprint,
              Fingerprint,
            );
            await Link.Send(WireKind.AccountLanAuth, Proof);
          }
          return Link;
        } catch (_) {
          Link.Close();
          rethrow;
        }
      } on SocketException {
        if (Hub == null) rethrow;
      } on TimeoutException {
        if (Hub == null) rethrow;
      }
    }
    if (Hub == null) throw const MobileIssue('设备缺少可用的连接地址，请重新配对。');
    return Hub.Dial(Fingerprint, Identity, 'control');
  }

  static PairedDevice FromJson(Map<String, dynamic> Row) {
    final Name = Row['name'],
        Address = Row['address'],
        Port = Row['port'],
        Pin = Row['fingerprint'];
    if (Name is! String ||
        Name.trim().isEmpty ||
        utf8.encode(Name).length > 96 ||
        _UnsafeName.hasMatch(Name) ||
        Address is! String ||
        !ValidAddress(Address) ||
        Port is! int ||
        Port <= 0 ||
        Port > 65535 ||
        Pin is! String ||
        !DeviceDigest.hasMatch(Pin)) {
      throw const MobileIssue('保存的设备信息无效。');
    }
    return PairedDevice(
      Name,
      Address,
      Port,
      Pin.toLowerCase(),
      HasLan: Row['lan'] as bool?,
      Relay: Row['relay'] == null
          ? null
          : RelayProfile.FromJson(Row['relay'] as Map<String, dynamic>),
    );
  }
}

String _PeerName(List<int> Bytes) {
  if (Bytes.isEmpty || Bytes.length > 96) throw const MobileIssue('设备名称无效。');
  final Name = utf8.decode(Bytes);
  if (Name.trim().isEmpty || _UnsafeName.hasMatch(Name))
    throw const MobileIssue('设备名称无效。');
  return Name;
}

class MobilePairing {
  LanLink? _Link;
  bool _Cancelled = false;

  void Cancel() {
    _Cancelled = true;
    _Link?.Close();
    _Link = null;
  }

  Future<PairedDevice> Pair(
    LanPairCode Code,
    DeviceIdentity Identity,
    void Function(String) ShowStatus, {
    RelayProfile? Relay,
  }) async {
    if (Code.RelayPin != null &&
        (Relay == null ||
            Relay.Address != Code.Address ||
            Relay.Port != Code.Port ||
            Relay.Pin != Code.RelayPin)) {
      throw const MobileIssue('添加码与当前中继不匹配，请先核验主机使用的自建服务。');
    }
    final Link = Code.RelayPin == null
        ? await LanLink.Open(
            Code.Address,
            Code.Port,
            Code.Fingerprint,
            Identity.Context(),
          )
        : await Relay!.Dial(Code.Fingerprint, Identity, 'pair');
    return _Finish(
      Code,
      Link,
      ShowStatus,
      Code.RelayPin == null ? null : Relay,
    );
  }

  Future<PairedDevice> Redeem(
    String Digits,
    RelayProfile Relay,
    DeviceIdentity Identity,
    void Function(String) ShowStatus,
  ) async {
    if (!RegExp(r'^[0-9]{8}$').hasMatch(Digits))
      throw const MobileIssue('请核对八位添加码。');
    final Hub = await Relay.Connect(Identity);
    try {
      if (_Cancelled) throw const MobileIssue('配对已取消。');
      final Fields = (await Hub.Command('PAIR-REDEEM $Digits')).split(' ');
      if (Fields.length != 3 || Fields.first != 'OK')
        throw const MobileIssue('中继配对响应无效。');
      final Code = LanPairCode.Parse(
        'LR2:${Relay.Address}:${Relay.Port}:${Fields[1]}:${Relay.Pin}:${Fields[2]}',
      );
      final Link = await Hub.PeerWire(Code.Fingerprint);
      return await _Finish(Code, Link, ShowStatus, Relay);
    } catch (_) {
      Hub.Close();
      rethrow;
    }
  }

  Future<PairedDevice> _Finish(
    LanPairCode Code,
    LanLink Link,
    void Function(String) ShowStatus,
    RelayProfile? Relay,
  ) async {
    _Link = Link;
    try {
      if (_Cancelled) throw const MobileIssue('配对已取消。');
      final Name = utf8.encode('LanRemote Mobile');
      await Link.Send(Code.Named ? WireKind.PairNamed : WireKind.Pair, [
        Name.length,
        ...Name,
        ...Code.Token,
      ]);
      var Reply = await Link.Read();
      String? ConfirmedName;
      if (Reply.Kind == WireKind.Pending) {
        if (Reply.Body.isNotEmpty) {
          if (!Code.Named) throw const MobileIssue('主机响应格式不兼容。');
          ConfirmedName = _PeerName(Reply.Body);
        }
        ShowStatus('请在${ConfirmedName ?? '被控电脑'}上确认配对。');
        Reply = await Link.Read(const Duration(seconds: 90));
      }
      if (Reply.Kind != WireKind.Paired ||
          Reply.Body.isEmpty ||
          Reply.Body.length != Reply.Body.first + 3) {
        throw const MobileIssue('主机未确认配对。');
      }
      final Peer = _PeerName(Reply.Body.sublist(1, Reply.Body.length - 2));
      final Port = ByteData.sublistView(
        Reply.Body,
      ).getUint16(Reply.Body.length - 2);
      if (_Cancelled ||
          Port == 0 ||
          ConfirmedName != null && Peer != ConfirmedName) {
        throw const MobileIssue('主机确认信息有变化，请重新核对。');
      }
      return PairedDevice(
        Peer,
        Code.Address,
        Port,
        Code.Fingerprint,
        Relay: Relay,
      );
    } finally {
      Link.Close();
      _Link = null;
    }
  }
}
