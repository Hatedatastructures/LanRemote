import 'dart:async';
import 'dart:convert';
import 'dart:io';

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
        final Listener = await RawDatagramSocket.bind(
          InternetAddress.anyIPv4,
          DiscoveryPort,
          reuseAddress: true,
        );
        if (_Disposed || Gen != _Generation) {
          Listener.close();
          return;
        }
        Listener.broadcastEnabled = true;
        _ListenSocket = Listener;
        unawaited(_JoinMulticastOnInterfaces(Listener));
        Listener.listen((Event) => _HandleSocketEvent(Listener, Event));
      } catch (_) {
        // 端口被占时依赖下方临时探测端口的单播应答即可正常工作
      }

      if (_Disposed || Gen != _Generation) {
        Stop();
        return;
      }

      // 2) 独立主动探测端口：发送 LRPROBE2 并接收 Windows 直回单播应答（即使路由器丢弃组播也能秒发现）
      final Probe = await RawDatagramSocket.bind(
        InternetAddress.anyIPv4,
        0,
        reuseAddress: true,
      );
      if (_Disposed || Gen != _Generation) {
        Probe.close();
        Stop();
        return;
      }
      Probe.broadcastEnabled = true;
      _ProbeSocket = Probe;
      Probe.listen((Event) => _HandleSocketEvent(Probe, Event));

      TriggerProbe();
      _ProbeTimer?.cancel();
      _ProbeTimer = Timer.periodic(const Duration(milliseconds: 2000), (_) {
        _PruneStale();
        _SendProbe();
      });
    } catch (_) {
      Stop();
    } finally {
      _Starting = false;
    }
  }

  /// 立即发送两轮短脉冲探测（0ms + 350ms），显著降低 Wi-Fi 偶发丢包带来的发现延迟。
  void TriggerProbe() {
    _SendProbe();
    _BurstTimer?.cancel();
    _BurstTimer = Timer(const Duration(milliseconds: 350), _SendProbe);
  }

  void _HandleSocketEvent(RawDatagramSocket Socket, RawSocketEvent Event) {
    if (Event != RawSocketEvent.read) return;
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
            Prev.AccountTag != Parsed.AccountTag ||
            Prev.TrustedLanDirect != Parsed.TrustedLanDirect) {
          _Emit();
        }
      }
    }
  }

  Future<void> _JoinMulticastOnInterfaces(RawDatagramSocket Socket) async {
    final Group = InternetAddress(MulticastAddress);
    try {
      final Interfaces = await NetworkInterface.list(
        type: InternetAddressType.IPv4,
        includeLoopback: false,
      );
      for (final Nic in Interfaces) {
        try {
          Socket.joinMulticast(Group, Nic);
        } catch (_) {}
      }
    } catch (_) {}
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
      final Interfaces = await NetworkInterface.list(
        type: InternetAddressType.IPv4,
        includeLoopback: false,
      );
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
    if (_Controller.isClosed) return;
    _EmitTimer?.cancel();
    _EmitTimer = Timer(const Duration(milliseconds: 90), () {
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

  static String _SanitizeName(String Raw) {
    final Cleaned = Raw
        .replaceAll(RegExp(r'[\x00-\x1F\x7F]'), ' ')
        .trim();
    if (Cleaned.isEmpty) return '';
    final Encoded = utf8.encode(Cleaned);
    if (Encoded.length <= 96) return Cleaned;
    var End = Cleaned.length;
    while (End > 0 && utf8.encode(Cleaned.substring(0, End)).length > 96) {
      End--;
    }
    return Cleaned.substring(0, End).trim();
  }

  /// 解析 Windows `Discovery.cpp` 发出的 `LRDISC2` 信标：
  /// 1) 标准换行格式：`LRDISC2\nPort\nFingerprint\nAccountTag\nSystem\nName\n`
  /// 2) 兼容旧制表符格式：`LRDISC2\tFingerprint\tPort\tName\tIp[\tAccountTag]`
  static DiscoveredLanHost? ParseBeacon(List<int> Bytes, String FallbackIp) {
    final Text = utf8.decode(Bytes, allowMalformed: true).trim();
    if (Text.isEmpty) return null;

    if (Text.startsWith('LRDISC2\n') || Text.startsWith('LRDISC2\r\n')) {
      final Lines = Text.split(RegExp(r'\r?\n'));
      if (Lines.length < 6) return null;
      final Port = int.tryParse(Lines[1].trim()) ?? 0;
      final RawFp = Lines[2].trim().toLowerCase();
      final RawTag = Lines[3].trim().toLowerCase();
      final System = Lines[4].trim();
      final Name = _SanitizeName(Lines[5]);
      final Fingerprint = RawFp == '-' ? '' : RawFp;
      final AccountTag = RawTag == '-' ? '' : RawTag;
      final Flags = Lines.length >= 7 ? Lines[6].trim().toLowerCase() : '';
      final TrustedLanDirect =
          Flags.contains('lan_open=1') || Flags == '1';
      if (Fingerprint.length != 64 ||
          Port <= 0 ||
          Port > 65535 ||
          Port == 45865 ||
          System.toLowerCase().contains('android') ||
          Name.isEmpty) {
        return null;
      }
      return DiscoveredLanHost(
        Name: Name,
        Address: FallbackIp,
        Port: Port,
        Fingerprint: Fingerprint,
        AccountTag: AccountTag,
        System: System.isNotEmpty ? System : 'Windows',
        TrustedLanDirect: TrustedLanDirect,
        SeenAtMs: DateTime.now().millisecondsSinceEpoch,
      );
    }

    if (Text.startsWith('LRDISC2\t')) {
      final Parts = Text.split('\t');
      if (Parts.length < 5) return null;
      final Fingerprint = Parts[1].trim().toLowerCase();
      final Port = int.tryParse(Parts[2].trim()) ?? 0;
      final Name = _SanitizeName(Parts[3]);
      final ReportedIp = Parts[4].trim();
      final AccountTag =
          Parts.length >= 6 ? Parts[5].trim().toLowerCase() : '';
      if (Fingerprint.length != 64 ||
          Port <= 0 ||
          Port > 65535 ||
          Port == 45865 ||
          Name.isEmpty) {
        return null;
      }
      return DiscoveredLanHost(
        Name: Name,
        Address: ReportedIp.isNotEmpty ? ReportedIp : FallbackIp,
        Port: Port,
        Fingerprint: Fingerprint,
        AccountTag: AccountTag,
        SeenAtMs: DateTime.now().millisecondsSinceEpoch,
      );
    }
    return null;
  }
}
