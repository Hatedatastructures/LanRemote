import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:async/async.dart';

import 'device_identity.dart';
import 'lan_link.dart';

final DeviceDigest = RegExp(r'^[0-9a-fA-F]{64}$');
bool ValidAddress(String Value) {
  final Parts = Value.split('.');
  return Parts.length == 4 &&
      Parts.every(
        (Part) =>
            RegExp(r'^(0|[1-9][0-9]{0,2})$').hasMatch(Part) &&
            int.parse(Part) <= 255,
      ) &&
      int.parse(Parts.first) > 0 &&
      int.parse(Parts.first) < 224;
}

class RelayProfile {
  const RelayProfile(this.Address, this.Port, this.Pin);
  final String Address, Pin;
  final int Port;

  Map<String, Object> ToJson() => {'host': Address, 'port': Port, 'pin': Pin};
  static RelayProfile FromJson(Map<String, dynamic> Fields) {
    final Host = Fields['host'], Port = Fields['port'], Pin = Fields['pin'];
    if (Host is! String ||
        !ValidAddress(Host) ||
        Port is! int ||
        Port < 1 ||
        Port > 65535 ||
        Pin is! String ||
        !DeviceDigest.hasMatch(Pin))
      throw const MobileIssue('中继地址或证书指纹无效。');
    return RelayProfile(Host, Port, Pin.toLowerCase());
  }

  static Future<RelayProfile> Enroll(
    String Value,
    DeviceIdentity Identity,
  ) async {
    final Fields = Value.trim().split(':');
    if (!(Fields.length == 4 && Fields[0] == 'LRH1' ||
        Fields.length == 5 &&
            Fields[0] == 'LRH2' &&
            DeviceDigest.hasMatch(Fields[4])))
      throw const MobileIssue('请输入服务提供者给出的 LRH1 或 LRH2 连接码。');
    final Profile = FromJson({
      'host': Fields[1],
      'port': int.tryParse(Fields[2]),
      'pin': Fields[3],
    });
    final Hub = await Profile.Connect(Identity);
    try {
      final Invite = Fields.length == 5;
      final Reply = await Hub.Command(Invite ? 'ENROLL ${Fields[4]}' : 'CREDS');
      if (Invite ? Reply != 'ENROLLED' : !Reply.startsWith('TURN ')) {
        throw const MobileIssue('服务端未确认登记，请重新核对服务码。');
      }
      return Profile;
    } finally {
      Hub.Close();
    }
  }

  Future<RelayConnection> Connect(
    DeviceIdentity Identity, {
    bool ReportTurnPort = false,
  }) async {
    final Raw = await Socket.connect(Address, Port, timeout: LanLink.SetupWait);
    final Offers = [
      if (ReportTurnPort) 'lanremote-hub/1+turn-port',
      'lanremote-hub/1',
    ];
    final Outer = await LanLink.Pinned(
      Raw,
      Address,
      Pin,
      Identity.Context(),
      Protocols: Offers,
    );
    if (!Offers.contains(Outer.selectedProtocol)) {
      Outer.destroy();
      throw const MobileIssue('此地址未提供 LanRemote 中继服务。');
    }
    return RelayConnection._(Outer, Identity, Address);
  }

  Future<LanLink> Dial(
    String Peer,
    DeviceIdentity Identity,
    String Purpose,
  ) async {
    final Hub = await Connect(Identity);
    try {
      if (await Hub.Command('DIAL $Peer $Purpose') != 'OK')
        throw const MobileIssue('中继无法连接目标设备。');
      return await Hub.PeerWire(Peer);
    } catch (_) {
      Hub.Close();
      rethrow;
    }
  }
}

class RelayConnection {
  RelayConnection._(this._Outer, this._Identity, this._Address)
    : _Reader = ChunkedStreamReader<int>(_Outer);
  final SecureSocket _Outer;
  final ChunkedStreamReader<int> _Reader;
  final DeviceIdentity _Identity;
  final String _Address;
  bool _Closed = false;
  bool get HasTurnPort =>
      _Outer.selectedProtocol == 'lanremote-hub/1+turn-port';

  Future<String> Command(String Request) async {
    final Body = ascii.encode(Request);
    final Header = ByteData(2)..setUint16(0, Body.length);
    _Outer.add([...Header.buffer.asUint8List(), ...Body]);
    await _Outer.flush().timeout(LanLink.SetupWait);
    final Size = await _Reader.readBytes(2).timeout(LanLink.SetupWait);
    if (Size.length != 2) throw const MobileIssue('中继连接已关闭。');
    final Count = ByteData.sublistView(Size).getUint16(0);
    if (Count == 0 || Count > 384) throw const MobileIssue('中继消息长度无效。');
    final Bytes = await _Reader.readBytes(Count).timeout(LanLink.SetupWait);
    if (Bytes.length != Count || Bytes.any((B) => B < 32 || B > 126))
      throw const MobileIssue('中继消息无效。');
    final Reply = ascii.decode(Bytes);
    if (Reply.startsWith('ERR '))
      throw MobileIssue(switch (Reply) {
        'ERR denied' || 'ERR invite' || 'ERR timeout' => '设备未获授权或添加码已失效。',
        'ERR busy' => '中继正忙，请稍后重试。',
        _ => '中继未能完成此请求。',
      });
    return Reply;
  }

  // The initiating peer sends the first inner TLS record after the final Hub response.
  Future<LanLink> PeerWire(String Pin) =>
      LanLink.Secure(_Outer, _Address, Pin, _Identity.Context(), ViaRelay:true);
  void Close() {
    if (_Closed) return;
    _Closed = true;
    _Reader.cancel().ignore();
    _Outer.destroy();
  }
}
