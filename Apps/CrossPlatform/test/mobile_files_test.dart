import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:file_selector_platform_interface/file_selector_platform_interface.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/device_identity.dart';
import 'package:lanremote_workspace/mobile/clipboard_page.dart';
import 'package:lanremote_workspace/mobile/lan_link.dart';
import 'package:lanremote_workspace/mobile/mobile_files.dart';
import 'package:lanremote_workspace/mobile/mobile_pairing.dart';
import 'package:lanremote_workspace/mobile/relay.dart';

void main() {
  test(
    'LR1 rejects malformed network fields and preserves all 32 token bytes',
    () {
      final Pin = 'AA' * 32;
      final Token = '4C525001${'01' * 28}';
      final Code = LanPairCode.Parse('LR1:192.168.0.1:45862:$Pin:$Token');
      expect(Code.Fingerprint, Pin.toLowerCase());
      expect(Code.Named, isTrue);
      expect(Code.Token.length, 32);
      for (final Address in [
        'invalid',
        '300.0.0.1',
        '192.168.1.01',
        '0.0.0.0',
      ]) {
        expect(
          () => LanPairCode.Parse('LR1:$Address:45862:$Pin:$Token'),
          throwsA(isA<MobileIssue>()),
        );
      }
      expect(
        () => LanPairCode.Parse('LR1:127.0.0.1:0:$Pin:$Token'),
        throwsA(isA<MobileIssue>()),
      );
    },
  );

  final Fixture = Platform.environment['LR_MOBILE_FILE_FIXTURE'];
  test(
    'Windows and mobile exchange a file, require separate approval, and revoke the channel',
    () async {
      final Root = await Directory.systemTemp.createTemp(
        'lanremote-mobile-interop-',
      );
      final HostDir = await Directory('${Root.path}/host').create();
      final Received = await Directory('${Root.path}/received').create();
      final HostService = Platform.environment['LR_TEST_MOBILE_HOST_ENROLL'];
      final ProcessValue = await Process.start(Fixture!, [
        HostDir.path,
        if (HostService != null) '--relay',
      ]);
      if (HostService != null) {
        ProcessValue.stdin.writeln(HostService);
        await ProcessValue.stdin.flush();
      }
      final Stderr = ProcessValue.stderr.transform(utf8.decoder).join();
      final Lines = ProcessValue.stdout
          .transform(utf8.decoder)
          .transform(const LineSplitter());
      try {
        final Value = await Lines.first.timeout(const Duration(seconds: 20));
        final Identity = DeviceIdentity.Generate();
        final Peer = HostService == null
            ? await MobilePairing().Pair(
                LanPairCode.Parse(Value),
                Identity,
                (_) {},
              )
            : await MobilePairing().Redeem(
                Value,
                await RelayProfile.Enroll(
                  Platform.environment['LR_TEST_MOBILE_CALLER_ENROLL']!,
                  Identity,
                ),
                Identity,
                (_) {},
              );
        expect(Peer.Name, 'Mobile interop');
        if (HostService == null)
          expect(Peer.Fingerprint, LanPairCode.Parse(Value).Fingerprint);

        // A certificate pinned to another device is rejected before any application data is sent.
        if (HostService == null) {
          await expectLater(
            LanLink.Open(
              Peer.Address,
              Peer.Port,
              '00' * 32,
              Identity.Context(),
            ),
            throwsA(anyOf(isA<HandshakeException>(), isA<MobileIssue>())),
          );
        }
        final Probe = await Peer.Open(Identity);
        try {
          await Probe.Send(51);
          final Reply = await Probe.Read();
          expect(Reply.Kind, 52);
          expect(Reply.Body.length, 1);
          expect(Reply.Body[0] & 1, 1);
        } finally {
          Probe.Close();
        }
        const Sample = '第一次\n第二行';
        await ClipboardTransfer().Exchange(Peer, Identity, Sample, (_) {});
        expect(
          await ClipboardTransfer().Exchange(Peer, Identity, null, (_) {}),
          Sample,
        );
        await expectLater(
          ClipboardTransfer().Exchange(Peer, Identity, 'a' * 16385, (_) {}),
          throwsA(isA<MobileIssue>()),
        );
        final Denied = MobileFiles(
          Peer,
          Identity,
          Received,
          (_, _) async => false,
          (_) {},
          (_) {},
        );
        await expectLater(
          Denied.Run(),
          throwsA(
            isA<MobileIssue>().having(
              (E) => E.Message,
              'reason',
              contains('拒绝'),
            ),
          ),
        );
        final Bytes = Uint8List.fromList(List.generate(100123, (I) => I % 239));
        final Source = File.fromUri(Root.uri.resolve('手机 报告.pdf'));
        await Source.writeAsBytes(Bytes);
        final Done = Completer<File>();
        late MobileFiles Files;
        Files = MobileFiles(
          Peer,
          Identity,
          Received,
          (Name, Size) async => Name == 'transfer.bin' && Size == Bytes.length,
          (Status) {
            if (Status == '文件会话已连接') Files.Queue(XFile(Source.path));
          },
          Done.complete,
        );
        var Paused = false;
        var Accepted = false;
        var Updates = 0;
        Files.OnProgress = (Count) async {
          Updates++;
          if (!Paused && Count < Bytes.length) {
            Paused = true;
            Files.SetPaused(true);
            Timer(
              const Duration(milliseconds: 125),
              () => Files.SetPaused(false),
            );
          }
        };
        Files.OnFinished = (Success) async {
          Accepted = Success;
        };
        final End = Files.Run().then<Object?>(
          (_) => null,
          onError: (Object E) => E,
        );
        try {
          final Saved = await Future.any<File>([
            Done.future,
            End.then<File>((Reason) => throw StateError('文件回传前会话已结束：$Reason')),
          ]).timeout(const Duration(seconds: 25));
          expect(Accepted, isTrue);
          expect(Updates, greaterThan(1));
          expect(Paused, isTrue);
          expect(await Saved.readAsBytes(), Bytes);
          expect(
            await File('${HostDir.path}/transfer.bin').readAsBytes(),
            Bytes,
          );
          expect(
            await ProcessValue.exitCode.timeout(const Duration(seconds: 10)),
            0,
            reason: await Stderr,
          );
          await End.timeout(const Duration(seconds: 8));
          expect(Files.Ready, isFalse);
        } finally {
          Files.Close();
        }
      } finally {
        ProcessValue.kill();
        await ProcessValue.exitCode;
        await Root.delete(recursive: true);
      }
    },
    skip: Fixture == null
        ? 'Set LR_MOBILE_FILE_FIXTURE to the native loopback executable.'
        : false,
    timeout: const Timeout(Duration(minutes: 2)),
  );
}
