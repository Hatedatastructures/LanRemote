import 'dart:async';
import 'dart:io';

import 'device_identity.dart';
import 'lan_link.dart';
import 'relay.dart';

enum DesktopRoute {
  Lan(0),
  TurnUdp(2),
  TurnTls(3);

  const DesktopRoute(this.Code);
  final int Code;
}

/// Holds the resources for one negotiated route. TURN credentials never enter persistent storage.
class TurnRoute {
  TurnRoute._(this.Kind, this.RelayAddress, this.Server);
  final DesktopRoute Kind;
  final String RelayAddress;
  final Map<String, String> Server;
  ServerSocket? _Listener;
  final _Sockets = <Socket>{};
  bool _Closed = false;

  static Future<TurnRoute> Open(
    RelayProfile Profile,
    DeviceIdentity Identity,
    DesktopRoute Kind,
  ) async {
    final Hub = await Profile.Connect(
      Identity,
      ReportTurnPort: Kind == DesktopRoute.TurnUdp,
    );
    try {
      final Fields = (await Hub.Command('CREDS')).split(' ');
      if (Fields.length != (Hub.HasTurnPort ? 4 : 3) ||
          Fields[0] != 'TURN' ||
          Fields[2].length != 28) {
        throw const MobileIssue('中继未签发媒体凭据。');
      }
      final Expiry = int.tryParse(Fields[1].split(':').first);
      if (Expiry == null ||
          Expiry <= DateTime.now().millisecondsSinceEpoch ~/ 1000) {
        throw const MobileIssue('媒体凭据已过期，请核对系统时间。');
      }
      final Server = {'username': Fields[1], 'credential': Fields[2]};
      final Route = TurnRoute._(Kind, Profile.Address, Server);
      if (Kind == DesktopRoute.TurnUdp) {
        final Port = Hub.HasTurnPort ? int.tryParse(Fields[3]) : 3478;
        if (Port == null || Port < 1 || Port > 65535)
          throw const MobileIssue('中继未提供 UDP 端口。');
        Server['urls'] = 'turn:${Profile.Address}:$Port?transport=udp';
      } else {
        final Listener = await ServerSocket.bind(
          InternetAddress.loopbackIPv4,
          0,
        );
        Route._Listener = Listener;
        Server['urls'] = 'turn:127.0.0.1:${Listener.port}?transport=tcp';
        Listener.listen(
          (Local) => unawaited(Route._Serve(Local, Profile, Identity)),
          onError: (Object _) => Route.Close(),
        );
      }
      return Route;
    } finally {
      Hub.Close();
    }
  }

  Future<void> _Serve(
    Socket Local,
    RelayProfile Profile,
    DeviceIdentity Identity,
  ) async {
    if (_Closed || _Sockets.length >= 8 || !Local.remoteAddress.isLoopback) {
      Local.destroy();
      return;
    }
    _Sockets.add(Local);
    Socket? Remote;
    try {
      Remote = await Socket.connect(
        Profile.Address,
        Profile.Port,
        timeout: LanLink.SetupWait,
      );
      if (_Closed) return;
      _Sockets.add(Remote);
      final Tls = await LanLink.Pinned(
        Remote,
        Profile.Address,
        Profile.Pin,
        Identity.Context(),
        Protocols: ['stun.turn'],
      );
      _Sockets.remove(Remote);
      Remote = Tls;
      _Sockets.add(Tls);
      if (_Closed || Tls.selectedProtocol != 'stun.turn') return;
      Future<void> Forward(Socket Source, Socket Destination) async {
        await Destination.addStream(Source);
        await Destination.close();
      }

      await Future.wait([
        Forward(Local, Tls),
        Forward(Tls, Local),
      ], eagerError: true);
    } catch (_) {
      // The WebRTC engine reports allocation failure and closes the session.
    } finally {
      _Sockets.remove(Local);
      Local.destroy();
      if (Remote != null) {
        _Sockets.remove(Remote);
        Remote.destroy();
      }
    }
  }

  void Close() {
    if (_Closed) return;
    _Closed = true;
    if (_Listener != null) unawaited(_Listener!.close());
    for (final SocketValue in _Sockets) {
      SocketValue.destroy();
    }
    _Sockets.clear();
  }
}
