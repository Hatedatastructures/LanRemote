import 'dart:async';
import 'dart:math' show Random;

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/desktop/native_contacts.dart';
import 'package:lanremote_workspace/mobile/native_bridges.dart';
import 'package:lanremote_workspace/mobile/phone_host/phone_host_bridge.dart';

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  test('disabling phone sharing clears direct mode in the same update', () {
    for (final Share in [null, true, false]) {
      for (final Direct in [null, true, false]) {
        final Args = PhoneHostChannel.LanSettings(Share: Share, Direct: Direct);
        final Wire = const StandardMethodCodec().decodeMethodCall(
          const StandardMethodCodec().encodeMethodCall(
            MethodCall('updateSettings', Args),
          ),
        );
        expect(Wire.arguments, {
          if (Share != null) 'lanShareEnabled': Share,
          if (Share == false || Direct != null)
            'trustedLanDirect': Share != false && Direct == true,
        });
      }
    }
  });
  test('phone host snapshots keep the latest revision across channels', () {
    final RandomValue = Random(0x4c523532);
    for (var Mask = 0; Mask < 32; Mask++) {
      final Events = List.generate(
        5,
        (I) => PhoneHostState.FromMap({
          'revision': I + 1,
          'running': Mask & (1 << I) != 0,
          'lanShareEnabled': Mask & (1 << ((I + 1) % 5)) != 0,
          'daemonReady': I > 2,
        }),
      );
      for (var Trial = 0; Trial < 32; Trial++) {
        var Current = const PhoneHostState();
        final Order = [...Events, ...Events]..shuffle(RandomValue);
        var Latest = 0;
        for (final Next in Order) {
          if (Current.Accepts(Next)) Current = Next;
          if (Next.Revision > Latest) Latest = Next.Revision;
          expect(Current, same(Events[Latest - 1]));
        }
        expect(Current.Accepts(const PhoneHostState()), isFalse);
      }
    }
    final Legacy = PhoneHostState.FromMap({'running': true});
    expect(Legacy.Accepts(const PhoneHostState()), isTrue);
  });
  test(
    'contact slots survive moves, eviction and cancellation without late edges',
    () {
      final Randomizer = Random(0x4c523532);
      final Sent = <(int, int, int, int)>[];
      final Group = NativeContacts(
        (Phase, Slot, X, Y) => Sent.add((Phase, Slot, X, Y)),
      );
      const Pt = (X12: 123, Y12: 456);
      for (var Round = 0; Round < 256; ++Round) {
        final Ids = List.generate(11, (Index) => Index + Round * 16)
          ..shuffle(Randomizer);
        for (var I = 0; I < Ids.length; ++I) {
          final Entry = Group.Down(Ids[I], Offset.zero, 0);
          Group.Touch(Entry, Pt, Begin: true);
          expect(Entry.Slot, I == 10 ? null : I);
        }
        expect(Sent.length, 10);
        for (var I = 0; I < 10; ++I) {
          expect(Sent[I], (1, I, 123, 456));
        }
        Sent.clear();
        final Free = Randomizer.nextInt(10);
        expect(Group.Up(Ids[Free])?.Slot, Free);
        expect(Group.Up(Ids[Free]), isNull);
        final Next = Group.Down(Ids.last + 100000, Offset.zero, 1);
        Group.Touch(Next, Pt, Begin: true);
        Group.Move(Next, const Offset(12, 1), 2);
        Group.Touch(Next, (X12: 321, Y12: 654));
        expect(Sent, [(1, Free, 123, 456), (2, Free, 321, 654)]);
        expect(Group.MultiMoved, isTrue);
        Sent.clear();
        Group.CancelTouches();
        expect(Sent.map((Value) => Value.$1), everyElement(4));
        expect(
          Sent.map((Value) => Value.$2),
          unorderedEquals(List.generate(10, (I) => I)),
        );
        Sent.clear();
        Group.Touch(Next, Pt);
        Group.Clear();
        expect(Sent, isEmpty);
        expect(
          Group.Touching || Group.Many || Group.MultiMoved || Group.Pinching,
          isFalse,
        );
        Group.Down(1, Offset.zero, 3);
        Group.Down(2, const Offset(40, 10), 4);
        expect(Group.Many && !Group.MultiMoved, isTrue);
        Group.Clear();
      }
    },
  );

  test(
    'keepalive cannot extend a lost contact and pointer reuse cancels the old slot',
    () {
      final Sent = <(int, int)>[];
      final Group = NativeContacts(
        (Phase, Slot, X, Y) => Sent.add((Phase, Slot)),
      );
      const Pt = (X12: 0, Y12: 4095);
      Group.Touch(Group.Down(1, Offset.zero, 0), Pt, Begin: true);
      Group.Touch(Group.Down(1, Offset.zero, 1), Pt, Begin: true);
      Group.KeepAlive(15001);
      Group.KeepAlive(15002);
      Group.KeepAlive(30000);
      expect(Sent, [(1, 0), (4, 0), (1, 0), (2, 0), (4, 0)]);
      expect(Group.Up(1), isNull);
      expect(Group.IsEmpty && !Group.Touching, isTrue);
      Group.Touch(Group.Down(2, Offset.zero, 32000), Pt, Begin: true);
      Group.Down(3, Offset.zero, 40000);
      expect(Group[2], isNotNull);
      Group.Down(4, Offset.zero, 40001);
      expect(Group[2], isNull);
      expect(Sent.last, (4, 0));
    },
  );

  final Messenger =
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
  test(
    'native input retains the standard method envelope and owns each message',
    () {
      const Codec = StandardMethodCodec();
      final Data = Uint8List(12);
      final Packet = Uint8List.sublistView(Data, 2, 7);
      for (var I = 0; I < 4096; ++I) {
        for (var J = 0; J < 5; ++J) {
          Packet[J] = (I * (2 * J + 1) + (I >> (J + 1))) & 255;
        }
        final Encoded = NativeDesktopBridge.EncodeInput(Packet);
        final Expected = Codec.encodeMethodCall(
          MethodCall('sendInput', {'packet': Packet}),
        );
        final Copy = Uint8List.fromList(Packet);
        Data.fillRange(0, Data.length, 0);
        expect(Uint8List.sublistView(Encoded), Uint8List.sublistView(Expected));
        final Call = Codec.decodeMethodCall(Encoded);
        expect(Call.method, 'sendInput');
        expect((Call.arguments as Map)['packet'], Copy);
      }
      for (final Size in [0, 4, 6, 32]) {
        expect(
          () => NativeDesktopBridge.EncodeInput(Uint8List(Size)),
          throwsArgumentError,
        );
      }
    },
  );

  const Audio = {'muted': true, 'reason': 'audio_focus_lost'};
  const Pad = {'type': 'disconnected', 'slot': 2};
  for (final (Name, Open, Packet, Expected)
      in <(String, Stream<Object?> Function(), Map<String, Object>, Object)>[
        (
          'network',
          NetworkBridge.StreamChanges,
          {'network': 'offline'},
          'offline',
        ),
        ('audio', AudioNativeBridge.Events, Audio, Audio),
        ('gamepad', GamepadNativeBridge.Events, Pad, Pad),
      ]) {
    test(
      '$Name listeners share the native subscription in every cancellation order',
      () async {
        final Channel = MethodChannel('lanremote/${Name}_events');
        final Calls = <String>[];
        Messenger.setMockMethodCallHandler(Channel, (Call) async {
          Calls.add(Call.method);
          return null;
        });
        addTearDown(() => Messenger.setMockMethodCallHandler(Channel, null));

        for (var First = 0; First < 3; ++First) {
          for (final Step in [1, 2]) {
            Calls.clear();
            final Received = List.generate(3, (_) => <Object?>[]);
            final Active = <int>{0, 1, 2};
            final List<StreamSubscription<Object?>> Subs = [
              for (final I in Active) Open().listen(Received[I].add),
            ];
            try {
              for (var Round = 0; Round < 3; ++Round) {
                await Future<void>.delayed(Duration.zero);
                expect(Calls, ['listen']);
                await Messenger.handlePlatformMessage(
                  Channel.name,
                  Channel.codec.encodeSuccessEnvelope(Packet),
                  null,
                );
                await Future<void>.delayed(Duration.zero);
                for (var I = 0; I < 3; ++I) {
                  expect(
                    Received[I],
                    Active.contains(I) ? [Expected] : isEmpty,
                  );
                  Received[I].clear();
                }
                final Removed = (First + Step * Round) % 3;
                Active.remove(Removed);
                await Subs[Removed].cancel();
              }
              await Future<void>.delayed(Duration.zero);
              expect(Calls, ['listen', 'cancel']);
            } finally {
              for (final Sub in Subs) {
                await Sub.cancel();
              }
            }
          }
        }
      },
    );
  }
}
