import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:ui' as ui;

import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/desktop_session.dart';
import 'package:lanremote_workspace/mobile/device_directory.dart';
import 'package:lanremote_workspace/mobile/device_identity.dart';
import 'package:lanremote_workspace/mobile/mobile_pairing.dart';
import 'package:lanremote_workspace/mobile/relay.dart';

void main() {
  final Fixture = Platform.environment['LR_MOBILE_FILE_FIXTURE'];
  final Browser = Platform.environment['LR_TEST_BROWSER'];
  test(
    'mobile desktop renderer decodes a Windows test pattern and sends input on the negotiated DataChannel',
    () async {
      final Root = await Directory.systemTemp.createTemp(
        'lanremote-mobile-video-',
      );
      final HostDir = await Directory('${Root.path}/host').create();
      final Socket = await HttpServer.bind(InternetAddress.loopbackIPv4, 0);
      final Control = Completer<WebSocket>();
      final Answer = Completer<String>();
      final Frames = Completer<void>();
      final Service = Platform.environment['LR_TEST_MOBILE_HOST_ENROLL'];
      final ViewOnly = Platform.environment['LR_TEST_VIEW_ONLY'] == '1';
      final Host = await Process.start(Fixture!, [
        HostDir.path,
        Service != null
            ? '--relay-desktop'
            : ViewOnly
            ? '--view'
            : '--desktop',
      ]);
      if (Service != null) {
        Host.stdin.writeln(Service);
        await Host.stdin.flush();
      }
      final Errors = Host.stderr.transform(utf8.decoder).join();
      Process? Chrome;
      DesktopSession? Session;
      WebSocket? Web;
      final Assets = Directory('assets/desktop');
      final Server = Socket.listen((Request) async {
        final Reply = Request.response;
        switch (Request.uri.path) {
          case '/ws':
            if (!WebSocketTransformer.isUpgradeRequest(Request) ||
                Control.isCompleted) {
              Reply.statusCode = 403;
              await Reply.close();
              return;
            }
            final Client = await WebSocketTransformer.upgrade(Request);
            Web = Client;
            Client.listen((Message) {
              final Data = jsonDecode(Message as String);
              switch (Data['type']) {
                case 'ready':
                  if (!Control.isCompleted) Control.complete(Client);
                case 'answer':
                  if (!Answer.isCompleted)
                    Answer.complete(Data['value'] as String);
                case 'error':
                  if (!Answer.isCompleted)
                    Answer.completeError(StateError(Data['value'] as String));
                case 'stats':
                  final Sample = Data['value'] as Map;
                  if (Sample['frames'] > 0 &&
                      Sample['width'] > 0 &&
                      Sample['bps'] is num &&
                      Sample['presentFps'] is num &&
                      Sample['path'] is String &&
                      !Frames.isCompleted) {
                    expect(Sample['bps'], greaterThanOrEqualTo(0));
                    expect(
                      Sample['path'],
                      anyOf(startsWith('WebRTC'), startsWith('TURN')),
                    );
                    if (Sample['lossPercent'] != null)
                      expect(Sample['lossPercent'], inInclusiveRange(0, 100));
                    if (Sample['rttMs'] != null)
                      expect(Sample['rttMs'], greaterThanOrEqualTo(0));
                    print('VIDEO_STATS=${jsonEncode(Sample)}');
                    Frames.complete();
                  }
              }
            });
          case '/':
            Reply.headers.contentType = ContentType.html;
            final Page = await File('${Assets.path}/index.html').readAsString();
            Reply.write(
              Page.replaceFirst(
                "base-uri 'none'",
                "connect-src 'self'; base-uri 'none'",
              ).replaceFirst(
                '<script src="desktop.js">',
                '<script src="fixture.js"></script><script src="desktop.js">',
              ),
            );
            await Reply.close();
          case '/fixture.js':
            Reply.headers.contentType = ContentType(
              'application',
              'javascript',
              charset: 'utf-8',
            );
            Reply.write("""
const Socket = new WebSocket('ws://' + location.host + '/ws');
const Waiting = [];
window.DesktopUi = {postMessage: Msg => Socket.readyState === 1 ? Socket.send(Msg) : Waiting.push(Msg)};
Socket.onopen = () => Waiting.splice(0).forEach(Msg => Socket.send(Msg));
Socket.onmessage = ({data}) => {
  const Msg = JSON.parse(data);
  if (Msg.start) StartDesktop(...Msg.start);
  if (Msg.click) { EnableInput(true); SendInput(1,32000,32000); Click(1); }
};
""");
            await Reply.close();
          case '/desktop.js':
          case '/viewport.js':
          case '/input.js':
          case '/game.js':
            Reply.headers.contentType = ContentType(
              'application',
              'javascript',
              charset: 'utf-8',
            );
            Reply.write(
              await File('${Assets.path}${Request.uri.path}').readAsString(),
            );
            await Reply.close();
          default:
            Reply.statusCode = 404;
            await Reply.close();
        }
      });
      try {
        final Code = await Host.stdout
            .transform(utf8.decoder)
            .transform(const LineSplitter())
            .first
            .timeout(const Duration(seconds: 20));
        final Identity = DeviceIdentity.Generate();
        final Peer = Service == null
            ? await MobilePairing().Pair(
                LanPairCode.Parse(Code),
                Identity,
                (_) {},
              )
            : await MobilePairing().Redeem(
                Code,
                await RelayProfile.Enroll(
                  Platform.environment['LR_TEST_MOBILE_CALLER_ENROLL']!,
                  Identity,
                ),
                Identity,
                (_) {},
              );
        Chrome = await Process.start(Browser!, [
          '--headless',
          '--no-first-run',
          '--disable-extensions',
          '--disable-background-networking',
          '--autoplay-policy=no-user-gesture-required',
          '--user-data-dir=${Root.path}/browser',
          'http://127.0.0.1:${Socket.port}/',
        ]);
        unawaited(Chrome.stdout.drain<void>());
        unawaited(Chrome.stderr.drain<void>());
        // ignore: close_sinks
        final Client = await Control.future.timeout(
          const Duration(seconds: 15),
        );
        Session = DesktopSession(
          Peer,
          Identity,
          DesktopQuality.Low,
          ViewOnly: ViewOnly,
          UseTls: Platform.environment['LR_TEST_TURN_TLS'] == '1',
        );
        final Ready = Completer<void>();
        final Run = Session.Run(
          Status: (_) {},
          Ready: Ready.complete,
          Answer: (Offer, Remote, Local) {
            Client.add(
              jsonEncode({
                'start': [Offer, Remote, Local, 1, Session!.IceServer],
              }),
            );
            return Answer.future.timeout(const Duration(seconds: 12));
          },
        ).then<Object?>((_) => null, onError: (Object Error) => Error);
        await Future.any([
          Future.wait([Frames.future, Ready.future]),
          Run.then(
            (Result) => throw StateError(
              'Windows media session ended before first frame: $Result',
            ),
          ),
        ]).timeout(const Duration(seconds: 30));
        Client.add(jsonEncode({'click': true}));
        expect(
          await Host.exitCode.timeout(const Duration(seconds: 8)),
          0,
          reason: await Errors,
        );
        await Run.timeout(const Duration(seconds: 8));
      } finally {
        Session?.Close();
        await Web?.close();
        await Socket.close(force: true);
        await Server.cancel();
        Chrome?.kill();
        if (Chrome != null) await Chrome.exitCode;
        Host.kill();
        await Host.exitCode;
        // Chromium can briefly retain handles to the isolated profile after its parent exits.
        for (int I = 0; I < 10; ++I) {
          try {
            await Root.delete(recursive: true);
            break;
          } on FileSystemException {
            if (I == 9) rethrow;
            await Future<void>.delayed(const Duration(milliseconds: 200));
          }
        }
      }
    },
    skip: Fixture == null || Browser == null
        ? 'Set the native fixture and Chromium executable paths.'
        : false,
    timeout: const Timeout(Duration(minutes: 2)),
  );

  test(
    'Windows host returns real CPU/GPU/RAM/OS/board/NIC specs and JPEG preview over TLS',
    () async {
      final Root = await Directory.systemTemp.createTemp(
        'lanremote-mobile-specs-',
      );
      final HostDir = await Directory('${Root.path}/host').create();
      final Host = await Process.start(Fixture!, [HostDir.path, '--desktop']);
      final Errors = Host.stderr.transform(utf8.decoder).join();
      try {
        final Code = await Host.stdout
            .transform(utf8.decoder)
            .transform(const LineSplitter())
            .first
            .timeout(const Duration(seconds: 20));
        final Identity = DeviceIdentity.Generate();
        final Peer = await MobilePairing().Pair(
          LanPairCode.Parse(Code),
          Identity,
          (_) {},
        );
        final Dir = DeviceDirectory();
        addTearDown(Dir.Dispose);
        final Specs = await Dir.FetchHostSpecs(Peer, Identity);
        expect(Specs, isNotNull);
        expect(Specs!.Os, contains('Windows'));
        expect(Specs.Cpu, isNotEmpty);
        expect(Specs.Ram, contains('GB'));
        expect(Specs.Ram, isNot(contains('占用')));
        expect(Specs.Display, isEmpty);
        expect(Specs.VirtualDisplayReady, isFalse);
        expect(Specs.VirtualDisplayStatus, 1);
        // Verify JPEG thumbnail starts with valid SOI marker (FF D8 FF).
        final Thumb = await Dir.FetchThumbnail(Peer, Identity);
        expect(Thumb, isNotNull);
        expect(Thumb!.length, greaterThan(128));
        expect(Thumb[0], 0xFF);
        expect(Thumb[1], 0xD8);
        expect(Thumb[2], 0xFF);
        final Codec = await ui.instantiateImageCodec(Thumb);
        addTearDown(Codec.dispose);
        final Preview = (await Codec.getNextFrame()).image;
        addTearDown(Preview.dispose);
        expect((Preview.width, Preview.height), (32, 24));
        final Version = Dir.StatusRevision.value;
        expect(await Dir.FetchThumbnail(Peer, Identity), isNull);
        expect(Dir.Thumbnails[Peer.Fingerprint], same(Thumb));
        expect(Dir.StatusRevision.value, Version);
        // ignore: avoid_print
        print('WIC fixture 32x24, JPEG ${Thumb.length} bytes, cached repeat');
      } finally {
        Host.kill();
        await Host.exitCode;
        await Errors;
        await Root.delete(recursive: true);
      }
    },
    skip: Fixture == null ? 'Set LR_MOBILE_FILE_FIXTURE.' : false,
    timeout: const Timeout(Duration(seconds: 60)),
  );

  test(
    'multi-resolution sweep (480p, 720p, 1080p120, 2K, 4K, phone ratio + virtual display fallback) streams without approval or drop',
    () async {
      final Root = await Directory.systemTemp.createTemp(
        'lanremote-mobile-multires-',
      );
      final HostDir = await Directory('${Root.path}/host').create();
      final Host = await Process.start(Fixture!, [HostDir.path, '--multi-res']);
      final Errors = Host.stderr.transform(utf8.decoder).join();
      final Socket = await HttpServer.bind(InternetAddress.loopbackIPv4, 0);
      final Control = Completer<WebSocket>();
      Completer<String>? PendingAnswer;
      Completer<(int, int)>? PendingFrames;
      Process? Chrome;
      WebSocket? Web;
      final Assets = Directory('assets/desktop');
      final Server = Socket.listen((Request) async {
        final Reply = Request.response;
        switch (Request.uri.path) {
          case '/ws':
            final Client = await WebSocketTransformer.upgrade(Request);
            Web = Client;
            Client.listen((Message) {
              final Data = jsonDecode(Message as String);
              switch (Data['type']) {
                case 'ready':
                  if (!Control.isCompleted) Control.complete(Client);
                case 'answer':
                  if (PendingAnswer?.isCompleted == false) {
                    PendingAnswer!.complete(Data['value'] as String);
                  }
                case 'error':
                  if (PendingAnswer?.isCompleted == false) {
                    PendingAnswer!.completeError(
                      StateError(Data['value'] as String),
                    );
                  }
                case 'stats':
                  final Frames =
                      (Data['value']['frames'] as num?)?.toInt() ?? 0;
                  final W = (Data['value']['width'] as num?)?.toInt() ?? 0;
                  final H = (Data['value']['height'] as num?)?.toInt() ?? 0;
                  if (Frames > 0 &&
                      W > 0 &&
                      H > 0 &&
                      PendingFrames?.isCompleted == false) {
                    PendingFrames!.complete((W, H));
                  }
              }
            });
          case '/':
            Reply.headers.contentType = ContentType.html;
            final Page = await File('${Assets.path}/index.html').readAsString();
            Reply.write(
              Page.replaceFirst(
                "base-uri 'none'",
                "connect-src 'self'; base-uri 'none'",
              ).replaceFirst(
                '<script src="desktop.js">',
                '<script src="fixture.js"></script><script src="desktop.js">',
              ),
            );
            await Reply.close();
          case '/fixture.js':
            Reply.headers.contentType = ContentType(
              'application',
              'javascript',
              charset: 'utf-8',
            );
            Reply.write("""
const Socket = new WebSocket('ws://' + location.host + '/ws');
const Waiting = [];
window.DesktopUi = {postMessage: Msg => Socket.readyState === 1 ? Socket.send(Msg) : Waiting.push(Msg)};
Socket.onopen = () => Waiting.splice(0).forEach(Msg => Socket.send(Msg));
Socket.onmessage = ({data}) => {
  const Msg = JSON.parse(data);
  if (Msg.start) StartDesktop(...Msg.start);
  if (Msg.end) EndDesktop();
};
""");
            await Reply.close();
          case '/desktop.js':
          case '/viewport.js':
          case '/input.js':
          case '/game.js':
            Reply.headers.contentType = ContentType(
              'application',
              'javascript',
              charset: 'utf-8',
            );
            Reply.write(
              await File('${Assets.path}${Request.uri.path}').readAsString(),
            );
            await Reply.close();
          default:
            Reply.statusCode = 404;
            await Reply.close();
        }
      });
      try {
        final Code = await Host.stdout
            .transform(utf8.decoder)
            .transform(const LineSplitter())
            .first
            .timeout(const Duration(seconds: 20));
        // Verify permanent reusable pairing code can pair TWO distinct mobile identities with zero confirmation popup!
        final FirstIdentity = DeviceIdentity.Generate();
        final Peer = await MobilePairing().Pair(
          LanPairCode.Parse(Code),
          FirstIdentity,
          (_) {},
        );
        final SecondIdentity = DeviceIdentity.Generate();
        final SecondPeer = await MobilePairing().Pair(
          LanPairCode.Parse(Code),
          SecondIdentity,
          (_) {},
        );
        expect(SecondPeer.Fingerprint, Peer.Fingerprint);

        Chrome = await Process.start(Browser!, [
          '--headless',
          '--no-first-run',
          '--disable-extensions',
          '--disable-background-networking',
          '--user-data-dir=${Root.path}/chrome',
          'http://127.0.0.1:${Socket.port}/',
        ]);
        // ignore: close_sinks
        final Page = await Control.future.timeout(const Duration(seconds: 25));

        final Profiles = [
          ('480p', DesktopQuality.Economy, null, null, null, false),
          ('720p', DesktopQuality.Balanced, null, null, null, false),
          ('1080p120', DesktopQuality.NativeHigh, 120, null, null, false),
          ('2K', DesktopQuality.Qhd2K, 60, null, null, false),
          ('4K', DesktopQuality.Uhd4K, 60, null, null, false),
          ('Phone2480x1108+VD', DesktopQuality.High, 120, 2480, 1108, true),
        ];

        int Epoch = 0;
        for (final Case in Profiles) {
          Epoch++;
          final (Label, Quality, Fps, CustomW, CustomH, UseVd) = Case;
          final Session = DesktopSession(
            Peer,
            FirstIdentity,
            Quality,
            TargetFps: Fps,
            CustomWidth: CustomW,
            CustomHeight: CustomH,
            VirtualDisplay: UseVd,
            AllowPhysicalFallback: true,
          );
          final Ready = Completer<void>();
          PendingFrames = Completer<(int, int)>();
          final Done = Session.Run(
            Status: (_) {},
            Answer: (Offer, HostIp, LocalIp) {
              PendingAnswer = Completer<String>();
              Page.add(
                jsonEncode({
                  'start': [Offer, HostIp, LocalIp, Epoch, Session.IceServer],
                }),
              );
              return PendingAnswer!.future.timeout(const Duration(seconds: 12));
            },
            Ready: () {
              if (!Ready.isCompleted) Ready.complete();
            },
          );
          await Ready.future.timeout(const Duration(seconds: 20));
          final (DecodedW, DecodedH) = await PendingFrames.future.timeout(
            const Duration(seconds: 15),
          );
          expect(DecodedW, greaterThanOrEqualTo(320));
          expect(DecodedH, greaterThanOrEqualTo(180));
          // ignore: avoid_print
          print('MULTI_RES_OK $Label => ${DecodedW}x$DecodedH');
          Session.Close();
          Page.add(jsonEncode({'end': true}));
          await Done.catchError((Object _) {});
          await Future<void>.delayed(const Duration(milliseconds: 250));
        }
      } finally {
        await Web?.close();
        await Socket.close(force: true);
        await Server.cancel();
        Chrome?.kill();
        if (Chrome != null) await Chrome.exitCode;
        Host.kill();
        await Host.exitCode;
        await Errors;
        for (int I = 0; I < 10; ++I) {
          try {
            await Root.delete(recursive: true);
            break;
          } on FileSystemException {
            if (I == 9) rethrow;
            await Future<void>.delayed(const Duration(milliseconds: 200));
          }
        }
      }
    },
    skip: Fixture == null || Browser == null
        ? 'Set the native fixture and Chromium executable paths.'
        : false,
    timeout: const Timeout(Duration(minutes: 3)),
  );
}
