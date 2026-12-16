import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:math';

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/device_directory.dart';
import 'package:lanremote_workspace/mobile/device_identity.dart';
import 'package:lanremote_workspace/mobile/lan_link.dart';
import 'package:lanremote_workspace/mobile/mobile_pairing.dart';

class _Wire extends Fake implements LanLink {
  final Sending = Completer<void>();
  Completer<void>? Hold;
  final Reading = Completer<void>();
  final Reply = Completer<LanFrame>();
  int Sent = 0, Closed = 0;

  @override
  Future<void> Send(int Kind, [List<int> Body = const []]) async {
    Sent++;
    Sending.complete();
    await Hold?.future;
  }

  @override
  Future<LanFrame> Read([Duration Deadline = Duration.zero]) {
    Reading.complete();
    return Reply.future;
  }

  @override
  void Close() => Closed++;
}

class _Peer extends PairedDevice {
  _Peer() : super('test', '192.0.2.1', 45861, 'a' * 64);

  int Begun = 0;
  final Opening = Completer<LanLink>();

  @override
  Future<LanLink> Open(DeviceIdentity Identity, {bool PreferRelay = false}) {
    Begun++;
    return Opening.future;
  }
}

class _Directory extends DeviceDirectory {
  final Pending = <PairedDevice, Completer<bool>>{};
  final Started = <PairedDevice>[];
  final Specs = <PairedDevice>[];
  final Images = <PairedDevice>[];

  @override
  Future<bool> Probe(PairedDevice Peer, DeviceIdentity Identity) async {
    Started.add(Peer);
    final Gate = Pending[Peer] = Completer<bool>();
    final Online = await Gate.future;
    Pending.remove(Peer);
    return Online;
  }

  @override
  Future<HostHardwareInfo?> FetchHostSpecs(
    PairedDevice Peer,
    DeviceIdentity Identity,
  ) async {
    Specs.add(Peer);
    return null;
  }

  @override
  Future<Uint8List?> FetchThumbnail(
    PairedDevice Peer,
    DeviceIdentity Identity,
  ) async {
    Images.add(Peer);
    return null;
  }
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  final Driver =
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
  const Channel = MethodChannel('lanremote/mobile_store');
  final Identity = DeviceIdentity('fixture', 'fixture');
  final Id = 'a' * 64;

  setUp(() {
    Driver.setMockMethodCallHandler(Channel, (_) async => null);
  });
  tearDown(() => Driver.setMockMethodCallHandler(Channel, null));

  test(
    'three refresh workers share a pass across slow peers, edits and reordering',
    () async {
      final Rng = Random(71221);
      for (final Count in [0, 1, 2, 3, 4, 11, 32, 66]) {
        final Directory = _Directory();
        var Devices = List.generate(
          Count,
          (I) => PairedDevice('p$I', '192.0.2.1', 45861, '$I'),
        );
        final Original = Devices;
        Future<void> Refresh() =>
            Directory.Refresh(() => Devices, Identity, (P) => P, () {});
        final First = Refresh();
        expect(Refresh(), same(First));
        expect(Directory.Pending.length, min(3, Count));
        final Success = <PairedDevice>[];
        if (Count >= 4) {
          final Removed = Devices.first;
          final Added = PairedDevice('new device', '192.0.2.2', 45861, 'added');
          Devices = [Added, ...(Devices.skip(1).toList()..shuffle(Rng))];
          Directory.Pending[Removed]!.complete(true);
          await Future<void>.delayed(Duration.zero);
          expect(Directory.Pending.keys, [Original[1], Original[2], Added]);
          expect(Directory.Specs, isEmpty);
          expect(Directory.Images, isEmpty);
          expect(Refresh(), same(First));
        }
        while (Directory.Pending.isNotEmpty) {
          final Remaining = Devices.where(
            (P) => !Directory.Started.contains(P),
          ).length;
          expect(
            Directory.Pending.length,
            Remaining == 0 ? lessThanOrEqualTo(3) : 3,
          );
          final Peer = Directory.Pending.keys.elementAt(
            Rng.nextInt(Directory.Pending.length),
          );
          final Online = Rng.nextBool();
          if (Online) Success.add(Peer);
          Directory.Pending[Peer]!.complete(Online);
          await Future<void>.delayed(Duration.zero);
        }
        await First;
        expect(Directory.Refreshing, isFalse);
        expect(
          Directory.Started,
          unorderedEquals(Count < 4 ? Devices : [Original.first, ...Devices]),
        );
        expect(Directory.Specs, Success);
        expect(Directory.Images, Success);
        expect(
          Directory.Labels.keys,
          unorderedEquals(Success.map((P) => P.Fingerprint)),
        );
        Directory.Dispose();
      }
    },
  );

  test(
    'closing a directory stops new work and ignores late refresh callbacks',
    () async {
      final Directory = _Directory();
      final Devices = List.generate(
        10,
        (I) => PairedDevice('p$I', '192.0.2.1', 45861, '$I'),
      );
      final Done = Directory.Refresh(
        () => Devices,
        Identity,
        (P) => P,
        () => fail('disposed'),
      );
      Directory.Dispose();
      for (final Gate in Directory.Pending.values) {
        Gate.complete(true);
      }
      await Done;
      expect(Directory.Started, Devices.take(3));
      expect(Directory.Images, isEmpty);
      expect(Directory.Specs, isEmpty);
      expect(Directory.Labels, isEmpty);
    },
  );

  for (final Kind in ['image', 'specs', 'probe']) {
    Future<Object?> Start(DeviceDirectory Directory, _Peer Peer) =>
        switch (Kind) {
          'image' => Directory.FetchThumbnail(Peer, Identity),
          'specs' => Directory.FetchHostSpecs(Peer, Identity),
          _ => Directory.Probe(Peer, Identity),
        };

    LanFrame Result(int Value) => switch (Kind) {
      'image' => (
        Kind: WireKind.PreviewSnapshotData,
        Body: Uint8List(13)..[12] = Value,
      ),
      'specs' => (
        Kind: WireKind.HostInfoReply,
        Body: utf8.encode(jsonEncode({'cpu': 'cpu-$Value'})),
      ),
      _ => (
        Kind: WireKind.ToolCapabilitiesReply,
        Body: Uint8List.fromList([Value]),
      ),
    };

    Object? Saved(DeviceDirectory Directory) => switch (Kind) {
      'image' => Directory.Thumbnails[Id]?.single,
      'specs' => Directory.HostSpecs[Id]?.Cpu,
      _ => Directory.Capabilities[Id],
    };

    test('$Kind only the latest pending request owns the result', () async {
      for (var Mask = 0; Mask < 8; ++Mask) {
        final Directory = DeviceDirectory();
        final Old = _Wire(), New = _Wire();
        final A = Start(Directory, _Peer()..Opening.complete(Old));
        await Old.Reading.future;
        final B = Start(Directory, _Peer()..Opening.complete(New));
        await New.Reading.future;
        expect([Old.Closed, New.Closed], [1, 0]);
        final Removed = Mask & 4 != 0;
        if (Removed) await Directory.RemoveDevice(Id);
        expect(New.Closed, Removed ? 1 : 0);
        Future<void> CompleteOld() async {
          if (Mask & 2 != 0) {
            Old.Reply.completeError(const LinkLost('obsolete'));
          } else {
            Old.Reply.complete(Result(1));
          }
          await A;
        }

        if (Mask & 1 == 0) {
          await CompleteOld();
          expect(Saved(Directory), isNull);
          if (Kind == 'image') expect(Directory.NeedsThumbnail(Id), Removed);
          if (Kind == 'specs') expect(Directory.NeedsSpecs(Id), Removed);
        }
        final Frame = Result(2);
        New.Reply.complete(Frame);
        await B;
        Frame.Body.fillRange(0, Frame.Body.length, 0);
        if (Mask & 1 != 0) await CompleteOld();
        expect(
          Saved(Directory),
          Removed
              ? null
              : Kind == 'specs'
              ? 'cpu-2'
              : 2,
        );
        expect([Old.Closed, New.Closed], [1, 1]);
        Directory.Dispose();
      }
    });

    test(
      '$Kind cancellation during send releases the handle before a reply',
      () async {
        for (final Dispose in [false, true]) {
          for (final Failed in [false, true]) {
            final Directory = DeviceDirectory();
            final Wire = _Wire()..Hold = Completer<void>();
            final Call = Start(Directory, _Peer()..Opening.complete(Wire));
            await Wire.Sending.future;
            if (Dispose) {
              Directory.Dispose();
            } else {
              await Directory.RemoveDevice(Id);
            }
            expect(Wire.Closed, 1);
            if (Failed) {
              Wire.Hold!.completeError(const LinkLost('cancelled'));
            } else {
              Wire.Hold!.complete();
            }
            await Call;
            expect(Wire.Reading.isCompleted, isFalse);
            expect(Wire.Closed, 1);
            expect(Saved(Directory), isNull);
            expect(Directory.Status[Id], isNull);
            if (!Dispose) Directory.Dispose();
          }
        }
      },
    );

    test(
      '$Kind stop before open closes the late handle without sending',
      () async {
        for (final Dispose in [false, true]) {
          final Directory = DeviceDirectory();
          final Peer = _Peer();
          final Wire = _Wire();
          final Call = Start(Directory, Peer);
          if (Dispose) {
            Directory.Dispose();
          } else {
            await Directory.RemoveDevice(Id);
          }
          Peer.Opening.complete(Wire);
          await Call;
          expect([Wire.Sent, Wire.Closed], [0, 1]);
          expect(Saved(Directory), isNull);
          if (!Dispose) Directory.Dispose();
          final Unused = _Peer();
          await Start(Directory, Unused);
          expect(Unused.Begun, 0);
        }
      },
    );
  }

  test(
    'capability probes replace old flags and report only actual status changes',
    () async {
      final RandomBits = Random(0x4c52494e);
      final Directory = DeviceDirectory();
      addTearDown(Directory.Dispose);
      final Errors = <Object, String>{
        const PeerRejected(1, 'test'): '未授权',
        const PeerRejected(2, 'test'): '主机拒绝请求',
        const HandshakeException('test'): '身份核验未通过',
        const LinkLost('test'): '未确认能力，请核对接收端版本',
        const SocketException('test'): '离线',
        TimeoutException('test'): '离线',
      };
      for (var I = 0; I < 128; ++I) {
        final Bytes = Uint8List.fromList(
          List.generate(9, (_) => RandomBits.nextInt(256)),
        );
        final Mask = Bytes.skip(1).fold<int>(0, (N, B) => (N << 8) | B);
        for (final Length in [9, I % 11]) {
          final Wire = _Wire();
          final Probe = Directory.Probe(
            _Peer()..Opening.complete(Wire),
            Identity,
          );
          await Wire.Reading.future;
          expect(Directory.IsProbing(Id), isTrue);
          expect(Directory.Capabilities[Id], isNull);
          expect(Directory.ExtendedCapabilities[Id], isNull);
          final Body = Uint8List(Length)..setAll(0, Bytes.take(Length));
          Wire.Reply.complete((
            Kind: WireKind.ToolCapabilitiesReply,
            Body: Body,
          ));
          final Valid = Length == 1 || Length == 9;
          expect(await Probe, Valid);
          expect(Directory.IsProbing(Id), isFalse);
          expect(Directory.Capabilities[Id], Valid ? Bytes.first : null);
          expect(Directory.ExtendedCapabilities[Id], Length == 9 ? Mask : null);
          expect(Wire.Closed, 1);
        }
        final Error = Errors.keys.elementAt(I % Errors.length);
        for (var J = 0; J < 2; ++J) {
          final Wire = _Wire();
          final Probe = Directory.Probe(
            _Peer()..Opening.complete(Wire),
            Identity,
          );
          await Wire.Reading.future;
          final Revision = Directory.StatusRevision.value;
          final Changed = Directory.Status[Id] != Errors[Error];
          Wire.Reply.completeError(Error);
          expect(await Probe, isFalse);
          expect(Directory.ExtendedCapabilities.containsKey(Id), isFalse);
          expect(Directory.Status[Id], Errors[Error]);
          expect(Directory.StatusRevision.value, Revision + (Changed ? 1 : 0));
        }
      }
    },
  );
}
