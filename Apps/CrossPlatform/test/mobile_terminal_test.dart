import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/device_identity.dart';
import 'package:lanremote_workspace/mobile/mobile_pairing.dart';
import 'package:lanremote_workspace/mobile/terminal_client.dart';

void main() {
  final Fixture = Platform.environment['LR_MOBILE_FILE_FIXTURE'];
  test(
    'ConPTY retains the signed-in user shell across a sixty-second detachment',
    () async {
      final Root = await Directory.systemTemp.createTemp(
        'lanremote-pty-interop-',
      );
      final Host = await Process.start(Fixture!, [Root.path, '--terminal']);
      final ErrorText = Host.stderr.transform(utf8.decoder).join();
      try {
        final Code = LanPairCode.Parse(
          await Host.stdout
              .transform(utf8.decoder)
              .transform(const LineSplitter())
              .first
              .timeout(const Duration(seconds: 12)),
        );
        final Identity = DeviceIdentity.Generate();
        final Peer = await MobilePairing().Pair(Code, Identity, (_) {});
        final First = TerminalClient(Peer, Identity);
        TerminalBookmark? Bookmark;
        var Log = '';
        final FirstRun = First.Run(
          Directory: Root.path,
          Opened: (Value) async {
            Bookmark = Value;
          },
          Status: (_) {
            if (First.Ready)
              First.Input(
                r"$LanRemoteProof = 173; Write-Output ('READY-' + $LanRemoteProof + '-' + $PID)" +
                    '\r',
              );
          },
          Output: (Bytes, Gap) async {
            expect(Gap, isFalse);
            Log += latin1.decode(Bytes);
            if (Log.contains('\x1b[6n')) {
              First.Input('\x1b[1;1R');
              Log = Log.replaceAll('\x1b[6n', '');
            }
            if (Log.contains('READY-173-${Bookmark!.Pid}')) First.Detach();
          },
        );
        try {
          await FirstRun.timeout(
            const Duration(seconds: 16),
            onTimeout: () {
              final Controls = RegExp(
                r'\x1b\[[?0-9;]*[A-Za-z]',
              ).allMatches(Log).map((M) => M.group(0)!.substring(1)).toSet();
              throw StateError(
                'PTY output ${Log.length} bytes, pid=${Bookmark?.Pid}, '
                'sentinel=${Log.contains("READY")}, assignment=${Log.contains("173")}, controls=$Controls',
              );
            },
          );
        } finally {
          First.Detach();
        }
        expect(Log, contains('READY-173-${Bookmark!.Pid}'));
        final Delay =
            int.tryParse(
              Platform.environment['LR_TEST_DETACH_SECONDS'] ?? '',
            ) ??
            60;
        await Future<void>.delayed(Duration(seconds: Delay));
        final Next = TerminalClient(Peer, Identity)..Resize(100, 30);
        var Replay = '';
        final NextRun = Next.Run(
          Resume: Bookmark,
          Opened: (Value) async {
            expect(Value.Token, Bookmark!.Token);
            expect(Value.Pid, Bookmark!.Pid);
          },
          Status: (_) {
            if (Next.Ready)
              Next.Input(
                r"Write-Output ('AFTER-' + $LanRemoteProof + '-' + $PID)" +
                    '\r',
              );
          },
          Output: (Bytes, Gap) async {
            expect(Gap, isFalse);
            Replay += latin1.decode(Bytes);
            if (Replay.contains('\x1b[6n')) {
              Next.Input('\x1b[1;1R');
              Replay = Replay.replaceAll('\x1b[6n', '');
            }
            if (Replay.contains('AFTER-173-${Bookmark!.Pid}')) Next.End();
          },
        );
        try {
          expect(
            await NextRun.timeout(
              const Duration(seconds: 16),
              onTimeout: () {
                final Markers = RegExp(
                  r'(?:AFTER|READY)-[0-9-]*',
                ).allMatches(Replay).map((M) => M[0]).toSet();
                throw StateError(
                  '续接输出 ${Replay.length} 字节。PID ${Bookmark!.Pid}，marker=$Markers，'
                  'echo=${Replay.contains("AFTER")}，value=${Replay.contains("173")}，'
                  'error=${Replay.contains("not recognized") || Replay.contains("CommandNotFound")}',
                );
              },
            ),
            isTrue,
          );
          expect(Replay, contains('READY-173-${Bookmark!.Pid}'));
          expect(Replay, contains('AFTER-173-${Bookmark!.Pid}'));
        } finally {
          Next.Detach();
        }
        expect(
          await Host.exitCode.timeout(const Duration(seconds: 8)),
          0,
          reason: await ErrorText,
        );
      } finally {
        Host.kill();
        await Host.exitCode;
        await Root.delete(recursive: true);
      }
    },
    skip: Fixture == null
        ? 'Requires the isolated Windows fixture and a normal interactive login.'
        : false,
    timeout: const Timeout(Duration(minutes: 2)),
  );
}
