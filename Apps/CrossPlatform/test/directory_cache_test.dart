import 'dart:async';
import 'dart:convert';

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/device_directory.dart';

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  const Channel = MethodChannel('lanremote/mobile_store');
  final Driver =
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
  final Data = <String, String>{};
  final Writes = <String, int>{};
  Future<void> Function(String, String)? Before;
  setUp(() {
    Data.clear();
    Writes.clear();
    Before = null;
    Driver.setMockMethodCallHandler(Channel, (Call) async {
      final Key = Call.arguments['key'] as String;
      await Before?.call(Call.method, Key);
      if (Call.method == 'read') return Data[Key];
      if (Call.method != 'write') throw MissingPluginException();
      Writes[Key] = 1 + (Writes[Key] ?? 0);
      Data[Key] = Call.arguments['value'] as String;
      return null;
    });
  });
  tearDown(() => Driver.setMockMethodCallHandler(Channel, null));

  for (final Images in [true, false]) {
    final Key = Images ? 'wallpapers_v2' : 'host_specs';
    test(
      '$Key collapses waiting writes and preserves the final state',
      () async {
        for (final Count in [1, 3, 32, 257]) {
          for (final FailFirst in [false, true]) {
            final Directory = DeviceDirectory();
            final Next = DeviceDirectory();
            final Entered = Completer<void>();
            final Release = Completer<void>();
            var Attempts = 0;
            Before = (Method, Name) async {
              if (Method == 'write' && Key == Name && ++Attempts == 1) {
                Entered.complete();
                await Release.future;
                if (FailFirst) throw PlatformException(code: 'fixture');
              }
            };
            Future<void> Change(int I) {
              if (Images) {
                Directory.Thumbnails['row'] = Uint8List.fromList([
                  I >> 8,
                  I & 255,
                ]);
                return Directory.SaveThumbnails();
              }
              Directory.HostSpecs['row'] = HostHardwareInfo(
                Cpu: 'cpu-$I',
                UpdatedAt: I,
              );
              return Directory.SaveHostSpecs();
            }

            final First = Change(0);
            await Entered.future;
            final Pending = [for (var I = 1; I <= Count; I++) Change(I)];
            final Reload = Next.Load();
            expect(Attempts, 1);
            Release.complete();
            await Future.wait([First, ...Pending, Reload]);
            expect(Attempts, 2);
            if (Images) {
              expect(Next.Thumbnails['row'], [Count >> 8, Count & 255]);
            } else {
              expect(Next.HostSpecs['row']?.Cpu, 'cpu-$Count');
              expect(Next.HostSpecs['row']?.UpdatedAt, Count);
            }
            Directory.Dispose();
            Next.Dispose();
          }
        }
      },
    );
  }

  test('a removal racing a cache read cannot restore a deleted row', () async {
    final Image = base64Encode([9, 7, 5]);
    for (final Key in ['directory', 'wallpapers_v2', 'host_specs']) {
      Data['directory'] = jsonEncode({
        'a': {'owner': 'Ada'},
        'b': {'owner': 'Bob'},
      });
      Data['wallpapers_v2'] = jsonEncode({
        'a': Image,
        'broken': '%',
        'b': Image,
      });
      Data['host_specs'] = jsonEncode({
        'a': {'os': 'A'},
        'broken': {'cpu': 1},
        'b': {'os': 'B'},
      });
      final Gate = Completer<void>();
      final Seen = Completer<void>();
      Before = (Method, Name) async {
        if (Method == 'read' && Name == Key && !Seen.isCompleted) {
          Seen.complete();
          await Gate.future;
        }
      };
      final Directory = DeviceDirectory();
      final Load = Directory.Load();
      await Seen.future;
      final Repeat = Directory.Load();
      final Drop = Directory.RemoveDevice('a');
      Gate.complete();
      await Future.wait([Load, Repeat, Drop]);
      expect(Directory.Labels.keys, ['b']);
      expect(Directory.Thumbnails.keys, ['b']);
      expect(Directory.HostSpecs.keys, ['b']);
      Directory.Dispose();
      final Restored = DeviceDirectory();
      await Restored.Load();
      expect(Restored.Labels.keys, ['b']);
      expect(Restored.Labels['b']?.Owner, 'Bob');
      expect(Restored.HostSpecs.keys, ['b']);
      expect(Restored.HostSpecs['b']?.Os, 'B');
      expect(Restored.Thumbnails.keys, ['b']);
      expect(Restored.Thumbnails['b'], [9, 7, 5]);
      expect(Repeat, same(Load));
      Restored.Dispose();
    }
  });

  test(
    'a burst captures one complete snapshot per cache including removals',
    () async {
      final Directory = DeviceDirectory();
      final Pending = <Future<void>>[];
      for (var I = 0; I < 512; ++I) {
        final Id = 'peer-$I';
        Directory.Thumbnails[Id] = Uint8List.fromList([I & 255]);
        Directory.HostSpecs[Id] = HostHardwareInfo(Cpu: 'chip $I');
        Pending.add(Directory.SaveThumbnails());
        Pending.add(Directory.SaveHostSpecs());
        if (I.isOdd) {
          Directory.Thumbnails.remove(Id);
          Directory.HostSpecs.remove(Id);
        }
      }
      Pending.add(Directory.SaveThumbnails());
      Pending.add(Directory.SaveHostSpecs());
      Directory.Dispose();
      await Future.wait(Pending);
      for (final Key in ['wallpapers_v2', 'host_specs']) {
        expect(Writes[Key], 1);
        final Fields = jsonDecode(Data[Key]!) as Map;
        expect(Fields.keys, [for (var I = 0; I < 512; I += 2) 'peer-$I']);
      }
    },
  );
}
