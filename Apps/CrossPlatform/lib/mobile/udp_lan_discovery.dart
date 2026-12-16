import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/foundation.dart' show visibleForTesting;

import 'native_bridges.dart';

/// 局域网离线发现的同网段主机（兼容 Windows Discovery.cpp UDP 45863 信标）。
class DiscoveredLanHost {
  const DiscoveredLanHost({
    required this.Name,
    required this.Address,
    required this.Port,
    required this.Fingerprint,
    this.AccountTag = '',
    this.System = 'Windows',
    this.TrustedLanDirect = false,
    required this.SeenAtMs,
  });

  final String Name;
  final String Address;
  final int Port;
  final String Fingerprint;
  final String AccountTag;
  final String System;
  final bool TrustedLanDirect;
  final int SeenAtMs;

  bool MatchesAccount(String LocalTag) =>
      LocalTag.isNotEmpty && AccountTag.isNotEmpty && AccountTag == LocalTag;

  bool CanDirectConnect(String LocalTag) =>
      MatchesAccount(LocalTag) || TrustedLanDirect;
}

/// 基于 UDP 45863（组播 239.255.76.82 + 子网广播 + 单播应答）的离线自动发现服务。
class UdpLanDiscovery {
  static const int DiscoveryPort = 45863;
  static const String MulticastAddress = '239.255.76.82';

  /// 组件测试在内存里模拟两个端口，不创建真实监听或发送局域网广播。
  @visibleForTesting
  static Future<RawDatagramSocket> Function(int) Bind = (Port) =>
      RawDatagramSocket.bind(InternetAddress.anyIPv4, Port, reuseAddress: true);

  @visibleForTesting
  static Future<List<NetworkInterface>> Function() ListInterfaces = () =>
      NetworkInterface.list(
        type: InternetAddressType.IPv4,
        includeLoopback: false,
      );

  RawDatagramSocket? _ListenSocket;
  RawDatagramSocket? _ProbeSocket;
  Timer? _ProbeTimer;
  Timer? _BurstTimer;
  Timer? _EmitTimer;
  bool _Starting = false;
  bool _Disposed = false;
  int _Generation = 0;
  final _Hosts = <String, DiscoveredLanHost>{};
  final _Controller = StreamController<List<DiscoveredLanHost>>.broadcast();

  Stream<List<DiscoveredLanHost>> get StreamHosts => _Controller.stream;
  List<DiscoveredLanHost> get CurrentHosts => _Hosts.values.toList();

  // 绑定成功后由这里接管，完成监听才移交给当前一轮发现。
  bool _Listen(RawDatagramSocket Socket, int Gen) {
    if (_Disposed || Gen != _Generation) {
      Socket.close();
      return false;
    }
    try {
      Socket.broadcastEnabled = true;
      Socket.listen((Event) => _HandleSocketEvent(Socket, Event));
      return true;
    } catch (_) {
      Socket.close();
      rethrow;
    }
  }

  Future<void> Start() async {
    if (_Disposed) return;
    if (_ProbeSocket != null || _ListenSocket != null) {
      TriggerProbe();
      return;
    }
    if (_Starting) return;
    _Starting = true;
    final Gen = ++_Generation;
    unawaited(DisplayModeBridge.SetMulticastLock(true));
    try {
      // 1) 绑定 45863 被动监听端口并加入组播组，直接接收 Windows 每 2.5s 发出的 LRDISC2 广播/组播信标
      try {
        final Listener = await Bind(DiscoveryPort);
        if (!_Listen(Listener, Gen)) return;
        _ListenSocket = Listener;
        unawaited(_JoinMulticastOnInterfaces(Listener));
      } catch (_) {
        // 端口被占时依赖下方临时探测端口的单播应答即可正常工作
      }

      if (_Disposed || Gen != _Generation) return;

      // 2) 独立主动探测端口：发送 LRPROBE2 并接收 Windows 直回单播应答（即使路由器丢弃组播也能秒发现）
      final Probe = await Bind(0);
      if (!_Listen(Probe, Gen)) return;
      _ProbeSocket = Probe;

      if (_Hosts.isNotEmpty) {
        _PruneStale();
        _Emit();
      }
      TriggerProbe();
      _ProbeTimer?.cancel();
      _ProbeTimer = Timer.periodic(const Duration(milliseconds: 2000), (_) {
        _PruneStale();
        _SendProbe();
      });
    } catch (_) {
      if (Gen == _Generation) Stop();
    } finally {
      if (Gen == _Generation) _Starting = false;
    }
  }

  /// 立即发送两轮短脉冲探测（0ms + 350ms），显著降低 Wi-Fi 偶发丢包带来的发现延迟。
  void TriggerProbe() {
    if (_Disposed || (_ProbeSocket == null && _ListenSocket == null)) return;
    _SendProbe();
    _BurstTimer?.cancel();
    _BurstTimer = Timer(const Duration(milliseconds: 350), _SendProbe);
  }

  void _HandleSocketEvent(RawDatagramSocket Socket, RawSocketEvent Event) {
    if (Event != RawSocketEvent.read || !_Current(Socket)) return;
    while (true) {
      final Datagram = Socket.receive();
      if (Datagram == null) break;
      final Parsed = ParseBeacon(Datagram.data, Datagram.address.address);
      if (Parsed != null) {
        final Prev = _Hosts[Parsed.Fingerprint];
        _Hosts[Parsed.Fingerprint] = Parsed;
        if (Prev == null ||
            Prev.Address != Parsed.Address ||
            Prev.Port != Parsed.Port ||
            Prev.Name != Parsed.Name ||
            Prev.System != Parsed.System ||
            Prev.AccountTag != Parsed.AccountTag ||
            Prev.TrustedLanDirect != Parsed.TrustedLanDirect) {
          _Emit();
        }
      }
    }
  }

  bool _Current(RawDatagramSocket Socket) =>
      identical(Socket, _ListenSocket) || identical(Socket, _ProbeSocket);

  Future<void> _JoinMulticastOnInterfaces(RawDatagramSocket Socket) async {
    final Group = InternetAddress(MulticastAddress);
    try {
      final Interfaces = await ListInterfaces();
      if (!_Current(Socket)) return;
      for (final Nic in Interfaces) {
        try {
          Socket.joinMulticast(Group, Nic);
        } catch (_) {}
      }
    } catch (_) {}
    if (!_Current(Socket)) return;
    try {
      Socket.joinMulticast(Group);
    } catch (_) {}
  }

  void _SendProbe() {
    final Socket = _ProbeSocket ?? _ListenSocket;
    if (Socket == null) return;
    final Payload = utf8.encode('LRPROBE2\n');
    try {
      Socket.send(Payload, InternetAddress(MulticastAddress), DiscoveryPort);
    } catch (_) {}
    try {
      Socket.send(Payload, InternetAddress('255.255.255.255'), DiscoveryPort);
    } catch (_) {}
    unawaited(_SendSubnetBroadcasts(Socket, Payload));
  }

  Future<void> _SendSubnetBroadcasts(
    RawDatagramSocket Socket,
    List<int> Payload,
  ) async {
    try {
      final Interfaces = await ListInterfaces();
      if (!_Current(Socket)) return;
      final Sent = <String>{};
      for (final Nic in Interfaces) {
        for (final Addr in Nic.addresses) {
          final Parts = Addr.address.split('.');
          if (Parts.length == 4) {
            final Broadcast = '${Parts[0]}.${Parts[1]}.${Parts[2]}.255';
            if (Sent.add(Broadcast)) {
              try {
                Socket.send(Payload, InternetAddress(Broadcast), DiscoveryPort);
              } catch (_) {}
            }
          }
        }
      }
    } catch (_) {}
  }

  void _PruneStale() {
    final Cutoff = DateTime.now().millisecondsSinceEpoch - 6500;
    final Before = _Hosts.length;
    _Hosts.removeWhere((_, Host) => Host.SeenAtMs < Cutoff);
    if (_Hosts.length != Before) _Emit();
  }

  void _Emit() {
    // 一次批量更新的截止时间从首个变化算起，持续到来的变化不能让列表一直等待。
    if (_Controller.isClosed || _EmitTimer != null) return;
    _EmitTimer = Timer(const Duration(milliseconds: 16), () {
      _EmitTimer = null;
      if (!_Controller.isClosed) {
        final List = _Hosts.values.toList()
          ..sort((A, B) => A.Name.compareTo(B.Name));
        _Controller.add(List);
      }
    });
  }

  void Stop() {
    ++_Generation;
    _Starting = false;
    _ProbeTimer?.cancel();
    _ProbeTimer = null;
    _BurstTimer?.cancel();
    _BurstTimer = null;
    _EmitTimer?.cancel();
    _EmitTimer = null;
    _ProbeSocket?.close();
    _ProbeSocket = null;
    _ListenSocket?.close();
    _ListenSocket = null;
    unawaited(DisplayModeBridge.SetMulticastLock(false));
  }

  void Dispose() {
    _Disposed = true;
    Stop();
    unawaited(_Controller.close());
  }

  static final _Controls = RegExp(r'[\x00-\x1F\x7F]');

  static String _SanitizeName(String Raw) {
    final Cleaned = Raw.replaceAll(_Controls, ' ').trim();
    if (Cleaned.length <= 32) return Cleaned;
    final Encoded = utf8.encode(Cleaned);
    if (Encoded.length <= 96) return Cleaned;
    var End = 96;
    while ((Encoded[End] & 0xc0) == 0x80) {
      End--;
    }
    return utf8.decode(Encoded.sublist(0, End)).trimRight();
  }

  /// 解析 Windows `Discovery.cpp` 发出的 `LRDISC2` 信标：
  /// 1) 标准换行格式：`LRDISC2\nPort\nFingerprint\nAccountTag\nSystem\nName\n`
  /// 2) 兼容旧制表符格式：`LRDISC2\tFingerprint\tPort\tName\tIp[\tAccountTag]`
  static DiscoveredLanHost? ParseBeacon(List<int> Bytes, String FallbackIp) {
    final Text = utf8.decode(Bytes, allowMalformed: true).trim();
    final Legacy = Text.startsWith('LRDISC2\t');
    if (!Legacy &&
        !Text.startsWith('LRDISC2\n') &&
        !Text.startsWith('LRDISC2\r\n'))
      return null;
    final Fields = Text.split(Legacy ? '\t' : '\n');
    if (Fields.length < (Legacy ? 5 : 6)) return null;
    final Port = int.tryParse(Fields[Legacy ? 2 : 1].trim()) ?? 0;
    final Fingerprint = Fields[Legacy ? 1 : 2].trim().toLowerCase();
    final System = Legacy ? 'Windows' : Fields[4].trim();
    if (Port <= 0 ||
        Port > 65535 ||
        Port == 45865 ||
        Fingerprint.length != 64 ||
        System.toLowerCase().contains('android')) {
      return null;
    }
    final Name = _SanitizeName(Fields[Legacy ? 3 : 5]);
    if (Name.isEmpty) return null;
    final ReportedIp = Legacy ? Fields[4].trim() : '';
    final Tag = Fields.length > 5
        ? Fields[Legacy ? 5 : 3].trim().toLowerCase()
        : '';
    final Flags = !Legacy && Fields.length > 6
        ? Fields[6].trim().toLowerCase()
        : '';
    return DiscoveredLanHost(
      Name: Name,
      Address: ReportedIp.isEmpty ? FallbackIp : ReportedIp,
      Port: Port,
      Fingerprint: Fingerprint,
      AccountTag: !Legacy && Tag == '-' ? '' : Tag,
      System: System.isEmpty ? 'Windows' : System,
      TrustedLanDirect: Flags.contains('lan_open=1') || Flags == '1',
      SeenAtMs: DateTime.now().millisecondsSinceEpoch,
    );
  }
}
