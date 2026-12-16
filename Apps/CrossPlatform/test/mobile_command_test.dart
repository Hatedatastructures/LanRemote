import 'dart:async';
import 'dart:convert';
import 'dart:math';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/desktop_session.dart';
import 'package:lanremote_workspace/mobile/device_identity.dart';
import 'package:lanremote_workspace/mobile/lan_link.dart';
import 'package:lanremote_workspace/mobile/mobile_pairing.dart';
import 'package:lanremote_workspace/mobile/terminal_client.dart';

class _Peer extends PairedDevice {
  _Peer(this.Wire) : super('fixture', '127.0.0.1', 1, 'fixture');
  final _Wire Wire;
  @override
  Future<LanLink> Open(
    DeviceIdentity Identity, {
    bool PreferRelay = false,
  }) async => Wire;
}

class _Wire implements LanLink {
  @override
  final ViaRelay = false;
  @override
  final LocalAddress = '127.0.0.1';
  final Sent = <LanFrame>[];
  var _Reads = 0;
  Completer<void>? Pause;
  var Reading = false;
  var Closed = false;

  @override
  Future<void> Send(int Kind, [List<int> Body = const []]) async {
    if (Closed || Reading) throw StateError('write during read or after close');
    Sent.add((Kind: Kind, Body: Uint8List.fromList(Body)));
  }

  @override
  Future<LanFrame> Read([Duration Deadline = LanLink.SetupWait]) async {
    if (Closed || Reading) throw StateError('overlapping or late read');
    Reading = true;
    try {
      if (Pause case final Wait?) {
        Pause = null;
        await Wait.future;
      }
      return switch (_Reads++) {
        0 => (
          Kind: WireKind.Accepted,
          Body: Uint8List(40)..setAll(0, [5, 0, 2, 208, 60]),
        ),
        1 => (Kind: WireKind.Offer, Body: Uint8List(0)),
        _ => switch (Sent.last.Kind) {
          WireKind.Ping => (Kind: WireKind.Pong, Body: Uint8List(16)),
          WireKind.PrivacyControl => (
            Kind: WireKind.PrivacyReply,
            Body: Uint8List(2),
          ),
          WireKind.ScreenScaleGet || WireKind.ScreenScaleSet => (
            Kind: WireKind.ScreenScaleReply,
            Body: Uint8List.fromList([0, 125, 0, 150, 1, 0, 125]),
          ),
          _ => throw StateError('unexpected read'),
        },
      };
    } finally {
      Reading = false;
    }
  }

  @override
  void Close() => Closed = true;
}

class _TerminalWire extends _Wire {
  _TerminalWire(this.History, this.ExpectedInput);
  final List<int> History;
  final int ExpectedInput;
  final Received = <int>[];
  int Offset = 0;

  @override
  Future<LanFrame> Read([Duration Deadline = LanLink.SetupWait]) async {
    if (Sent.last.Kind == WireKind.OpenTerminal) {
      final Ready = ByteData(44)
        ..setUint32(32, 42)
        ..setUint64(36, History.length);
      return (Kind: WireKind.TerminalReady, Body: Ready.buffer.asUint8List());
    }
    final Poll = Sent.last.Body;
    if (Sent.last.Kind != WireKind.TerminalPoll ||
        Poll.length > 4108 ||
        ByteData.sublistView(Poll).getUint64(0) != Offset ||
        (Offset < History.length && Poll.length != 12)) {
      throw StateError('poll before replay or unexpected position');
    }
    Received.addAll(Poll.skip(12));
    final Count = min(1003, History.length - Offset);
    final Output = Uint8List(9 + Count);
    ByteData.sublistView(Output).setUint64(0, Offset);
    Output.setRange(9, Output.length, History, Offset);
    Offset += Count;
    if (Received.length >= ExpectedInput) Output[8] = 1;
    return (Kind: WireKind.TerminalOutput, Body: Output);
  }
}

Future<void> _Run(DesktopSession Session, void Function() Ready) => Session.Run(
  Status: (_) {},
  Answer: (_, _, _) async => 'fixture',
  Ready: Ready,
);

void main() {
  testWidgets('终端分段重放到水位后立即就绪，跨轮次粘贴逐字节有序且不超过上限', (Tester) async {
    final Rng = Random(0x4c525054);
    for (final Length in [0, 1, 1003, 1004, 3107, 32767, 32768, 32769]) {
      final History = List.generate(Length, (_) => Rng.nextInt(256));
      final Parts = ['x' * 4095, '中', '文', 'b' * (65536 - 4101)];
      final Expected = utf8.encode(Parts.join());
      final Wire = _TerminalWire(History, Expected.length);
      final Client = TerminalClient(_Peer(Wire), DeviceIdentity('', ''));
      final Replay = <int>[];
      var Started = 0;
      var Overflow = false;
      final Done = Client.Run(
        Opened: (_) async => Client.Input('ignore before ready'),
        Status: (_) {
          if (!Client.Ready || Replay.length != Length)
            throw StateError('premature readiness');
          Started++;
          Parts.forEach(Client.Input);
          try {
            Client.Input('x');
          } on MobileIssue {
            Overflow = true;
          }
        },
        Output: (Bytes, Gap) async {
          if (Gap) throw StateError('unexpected gap');
          Replay.addAll(Bytes);
          Client.Input('ignore during replay');
        },
      );
      await Tester.pump();
      expect(Started, 1);
      expect(Overflow, isTrue);
      expect(Replay, History);
      expect(Wire.Received, Expected);
      expect(await Done, isTrue);
    }
  });

  testWidgets('显示命令在同一轮调度发送，等待回复时保持单读者并合并最新值', (Tester) async {
    for (final Delay in [0, 1, 17, 275, 548, 549]) {
      final Wire = _Wire();
      final Session = DesktopSession(
        _Peer(Wire),
        DeviceIdentity('', ''),
        DesktopQuality.Low,
      );
      final Run = _Run(Session, Session.RequestScreenScaleQuery);
      await Tester.pump();
      expect(Wire.Sent.last.Kind, WireKind.ScreenScaleGet);
      await Tester.pump(Duration(milliseconds: Delay));
      final Pause = Wire.Pause = Completer<void>();
      Session.RequestPrivacy(BlankDisplay: false, LockOnDisconnect: false);
      await Tester.pump();
      expect(Wire.Reading, isTrue);
      for (var I = 1; I <= 257; ++I) {
        Session.RequestSelectDisplay(I);
        Session.RequestScreenScaleSet(I);
        Session.RequestScreenScaleQuery();
      }
      await Tester.pump();
      expect(Wire.Sent.last.Kind, WireKind.PrivacyControl);
      Pause.complete();
      await Tester.pump();
      expect(Wire.Sent.map((F) => F.Kind), [
        WireKind.MobileDesktop,
        WireKind.Answer,
        WireKind.Ping,
        WireKind.ScreenScaleGet,
        WireKind.PrivacyControl,
        WireKind.SelectDisplay,
        WireKind.ScreenScaleSet,
      ]);
      expect(Wire.Sent[5].Body, [1, 1]);
      expect(Wire.Sent[6].Body, [1, 1]);
      await Tester.pump(Duration(milliseconds: 550 - Delay));
      expect(Wire.Sent.last.Kind, WireKind.Ping);
      final Count = Wire.Sent.length;
      Session.Close();
      await Tester.pump();
      await Run;
      await Tester.pump(const Duration(seconds: 1));
      expect(Wire.Sent, hasLength(Count));
    }
  });

  testWidgets('短格式与扩展格式保持宽高、帧率、码率、标志和恢复字段的线序', (Tester) async {
    for (final View in [false, true]) {
      for (final Resume in [false, true]) {
        for (final Extended in [false, true]) {
          final Wire = _Wire();
          final Token = Uint8List.fromList(List.generate(32, (I) => 255 - I));
          final Session = DesktopSession(
            _Peer(Wire),
            DeviceIdentity('', ''),
            DesktopQuality.Balanced,
            ViewOnly: View,
            NativeDirect: Extended,
            CustomKbps: Extended ? 123456 : null,
          )..Resume = Resume ? Token : null;
          final Run = _Run(Session, Session.Close);
          await Tester.pump();
          expect(
            Wire.Sent.first.Kind,
            View ? WireKind.MobileView : WireKind.MobileDesktop,
          );
          expect(Wire.Sent.first.Body, [
            Extended ? 128 : 0,
            5,
            0,
            2,
            208,
            60,
            if (Extended) ...[0, 1, 226, 64] else ...[27, 88],
            0,
            20,
            Extended ? 28 : 0,
            Resume ? 1 : 0,
            if (Resume) ...Token,
          ]);
          await Tester.pump(const Duration(milliseconds: 550));
          await Run;
        }
      }
    }
  });
}
