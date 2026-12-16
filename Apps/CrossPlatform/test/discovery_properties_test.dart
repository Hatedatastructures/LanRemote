import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:math';

import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/udp_lan_discovery.dart';

class _Port extends Fake implements RawDatagramSocket {
  _Port([this.FailAt = '']);
  final String FailAt;
  bool _Broadcast = false;

  @override
  bool get broadcastEnabled => _Broadcast;

  @override
  set broadcastEnabled(bool Enabled) {
    if (FailAt == 'broadcast') throw const SocketException('broadcast');
    _Broadcast = Enabled;
  }

  int Closed = 0, Sent = 0;
  Datagram? _Next;
  void Function(RawSocketEvent)? _OnData;

  @override
  StreamSubscription<RawSocketEvent> listen(
    void Function(RawSocketEvent)? OnData, {
    Function? onError,
    void Function()? onDone,
    bool? cancelOnError,
  }) {
    if (FailAt == 'listen') throw const SocketException('listen');
    _OnData = OnData;
    return const Stream<RawSocketEvent>.empty().listen(null);
  }

  void Announce(String Name, {String System = 'Windows'}) {
    _Next = Datagram(
      utf8.encode(['LRDISC2', '45861', 'a' * 64, '-', System, Name].join('\n')),
      InternetAddress.loopbackIPv4,
      45863,
    );
    _OnData?.call(RawSocketEvent.read);
  }

  @override
  Datagram? receive() {
    final Next = _Next;
    _Next = null;
    return Next;
  }

  @override
  int send(List<int> Data, InternetAddress Address, int Port) {
    ++Sent;
    return Data.length;
  }

  @override
  void joinMulticast(InternetAddress Group, [NetworkInterface? Interface]) {}

  @override
  void close() => Closed++;
}

void main() {
  final DefaultBind = UdpLanDiscovery.Bind;
  tearDown(() {
    UdpLanDiscovery.Bind = DefaultBind;
  });

  test(
    'discovery name is the longest complete UTF-8 prefix up to 96 bytes',
    () {
      final Rng = Random(0x4c524449);
      for (final End in ['x', 'é', '测', '🚀', 'e\u0301']) {
        for (var N = 0; N <= 103; ++N) {
          final Name = 'a' * N + End * (1 + Rng.nextInt(90));
          var Expected = '';
          for (final Rune in Name.runes) {
            final Try = Expected + String.fromCharCode(Rune);
            if (utf8.encode(Try).length > 96) break;
            Expected = Try;
          }
          for (final Sep in ['\n', '\r\n', '\t']) {
            final Fields = Sep == '\t'
                ? ['LRDISC2', 'b' * 64, '45861', Name, '192.0.2.1']
                : ['LRDISC2', '45861', 'b' * 64, '-', 'Windows', Name];
            final Host = UdpLanDiscovery.ParseBeacon(
              utf8.encode(Fields.join(Sep)),
              '192.0.2.1',
            );
            expect(Host?.Name, Expected);
          }
        }
      }
    },
  );

  testWidgets('a late bind cannot stop or overwrite a resumed discovery', (
    Tester,
  ) async {
    for (var Mask = 0; Mask < 8; ++Mask) {
      final Old = Completer<RawDatagramSocket>();
      final OldPort = _Port();
      final First = _Port();
      final Ports = <_Port>[];
      final Discovery = UdpLanDiscovery();
      final Probe = Mask & 1 != 0;
      var Retired = false;
      UdpLanDiscovery.Bind = (Port) async {
        if (!Retired) {
          if (Probe && Port != 0) return First;
          return Old.future;
        }
        final Current = _Port();
        Ports.add(Current);
        return Current;
      };
      final Started = Discovery.Start();
      await Tester.pump();
      Discovery.Stop();
      Retired = true;
      final Restarted = Discovery.Start();
      if (Mask & 2 != 0) await Tester.pump();
      if (Mask & 4 != 0) {
        Old.completeError(const SocketException('old bind'));
      } else {
        Old.complete(OldPort);
      }
      await Tester.pump();
      await Future.wait([Started, Restarted]);
      expect(Ports, hasLength(2));
      expect(Ports.last.Sent, greaterThan(0));
      expect(OldPort.Closed, Mask & 4 == 0 ? 1 : 0);
      expect(First.Closed, Probe ? 1 : 0);
      First.Announce('retired');
      expect(Discovery.CurrentHosts, isEmpty);
      Ports.last.Announce('resumed');
      expect(Discovery.CurrentHosts.single.Name, 'resumed');
      expect(Ports.every((Port) => Port.Closed == 0), isTrue);
      Discovery.Dispose();
      expect(Ports.every((Port) => Port.Closed == 1), isTrue);
    }
  });

  testWidgets('every bound discovery port is released exactly once', (
    Tester,
  ) async {
    const Cases = ['', 'bind', 'broadcast', 'listen'];
    for (final Passive in Cases) {
      for (final Active in Cases) {
        final Opened = <_Port>[];
        final Discovery = UdpLanDiscovery();
        UdpLanDiscovery.Bind = (Port) async {
          final Failure = Port == 0 ? Active : Passive;
          if (Failure == 'bind') throw const SocketException('bind');
          final Socket = _Port(Failure);
          Opened.add(Socket);
          return Socket;
        };
        await Discovery.Start();
        final Live = [for (final Port in Opened) Port.Closed == 0];
        final CanProbe = Active.isEmpty && Opened.last.Sent > 0;
        Discovery.Stop();
        Discovery.Dispose();
        await Tester.pump(const Duration(seconds: 3));
        final Case = 'passive=$Passive active=$Active';
        expect(CanProbe, Active.isEmpty, reason: Case);
        expect(Live, [
          if (Passive != 'bind') Passive.isEmpty && Active.isEmpty,
          if (Active != 'bind') Active.isEmpty,
        ], reason: Case);
        for (final Socket in Opened) {
          expect(Socket.Closed, 1, reason: Case);
        }
      }
    }
  });

  testWidgets('continuous changes cannot postpone the first UI update', (
    Tester,
  ) async {
    final Ports = <_Port>[];
    UdpLanDiscovery.Bind = (_) async {
      final Port = _Port();
      Ports.add(Port);
      return Port;
    };
    final Discovery = UdpLanDiscovery();
    final Seen = <DiscoveredLanHost>[];
    var Closed = false;
    Discovery.StreamHosts.listen(
      (Items) => Seen.add(Items.single),
      onDone: () => Closed = true,
    );
    await Discovery.Start();
    for (var I = 0; I < 64; ++I) {
      Ports[I % 2].Announce('peer-$I');
      await Tester.pump(const Duration(milliseconds: 4));
      expect(Seen.length, (I + 1) ~/ 4);
    }
    expect(Seen.last.Name, 'peer-63');
    Ports.first.Announce('peer-63', System: 'Linux');
    await Tester.pump(const Duration(milliseconds: 16));
    expect(Seen.last.System, 'Linux');
    Ports.first.Announce('not published');
    Discovery.Dispose();
    await Tester.pump(const Duration(seconds: 3));
    expect(Seen.last.Name, 'peer-63');
    expect(Closed, isTrue);
  }, timeout: const Timeout(Duration(seconds: 15)));
}
