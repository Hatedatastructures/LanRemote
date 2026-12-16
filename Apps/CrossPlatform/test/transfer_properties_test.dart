import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/device_identity.dart';
import 'package:lanremote_workspace/mobile/task_center.dart';
import 'package:lanremote_workspace/mobile/transfer_queue.dart';

class _Store extends MobileStore {
  final Values = <String, String>{};
  Completer<void>? Pause;

  @override
  Future<String?> Read(String Key) async => Values[Key];

  @override
  Future<void> Write(String Key, String Value) async {
    Values[Key] = Value;
    final Pending = Pause;
    Pause = null;
    if (Pending != null) await Pending.future;
  }
}

Future<TransferEntry> _Enqueue(
  TransferQueueController Queue, [
  String Path = '',
]) => Queue.Enqueue(
  DeviceFingerprint: 'fixture',
  DeviceName: '电脑',
  Direction: TransferDirection.Upload,
  FileName: 'sample.txt',
  LocalPath: Path,
  TotalBytes: 128,
);

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  for (final Cancel in [false, true]) {
    test(
      'final transfer state rejects late progress and actions cancel=$Cancel',
      () async {
        for (var Step = 0; Step < 6; ++Step) {
          final Store = _Store();
          final Tasks = TaskCenterController(Store);
          final Queue = TransferQueueController(Store: Store, Tasks: Tasks);
          final Id = (await _Enqueue(Queue)).Id;
          if (Cancel) {
            await Queue.Cancel(Id);
          } else {
            await Queue.Complete(Id);
          }
          final Final = Queue.All.single;
          final Snapshot = Map.of(Store.Values);
          switch (Step) {
            case 0:
              await Queue.Advance(Id, 17);
            case 1:
              await Queue.Pause(Id);
            case 2:
              await Queue.PrepareResume(Id);
            case 3:
              await Queue.Complete(Id);
            case 4:
              await Queue.Fail(Id, 'late failure');
            case 5:
              await Queue.Cancel(Id);
          }
          expect(Queue.All.single, same(Final), reason: 'action $Step');
          expect(Store.Values, Snapshot);
          expect(Tasks.AllTasks.single.Version, Final.Version);
          Queue.dispose();
          Tasks.dispose();
        }
      },
    );

    test(
      'file stat cannot restore a cancelled or removed transfer cancel=$Cancel',
      () async {
        final Store = _Store();
        final Queue = TransferQueueController(Store: Store);
        final Folder = await Directory.systemTemp.createTemp('lr-resume-');
        final Source = File('${Folder.path}/sample.txt');
        try {
          await Source.writeAsBytes(List.filled(128, 42));
          final Id = (await _Enqueue(Queue, Source.path)).Id;
          await Queue.Pause(Id);
          final Resume = Queue.PrepareResume(Id);
          if (Cancel) {
            await Queue.Cancel(Id);
          } else {
            await Queue.PurgeDevice('fixture');
          }
          expect(await Resume, TransferState.Cancelled);
          final Rows = jsonDecode(Store.Values['transfers']!) as List;
          expect(Rows, hasLength(Cancel ? 1 : 0));
          if (Cancel) {
            expect(Queue.All.single.State, TransferState.Cancelled);
          } else {
            expect(Queue.All, isEmpty);
          }
        } finally {
          Queue.dispose();
          if (await Source.exists()) await Source.delete();
          await Folder.delete();
        }
      },
    );
  }

  test(
    'retry is explicit and a delayed notification cannot replace the latest task',
    () async {
      final Store = _Store();
      final Notified = <int>[];
      const Channel = MethodChannel('lanremote/notifications');
      final Messenger =
          TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
      Messenger.setMockMethodCallHandler(Channel, (Call) async {
        if (Call.method == 'notify')
          Notified.add(Call.arguments['version'] as int);
        return true;
      });
      addTearDown(() => Messenger.setMockMethodCallHandler(Channel, null));
      final Tasks = TaskCenterController(Store);
      final Queue = TransferQueueController(Store: Store, Tasks: Tasks);
      await Tasks.Load();
      final Id = (await _Enqueue(Queue)).Id;
      await Queue.Fail(Id, 'interrupted');
      await Queue.Advance(Id, 33);
      expect(Queue.All.single.State, TransferState.Failed);
      expect(await Queue.PrepareResume(Id), TransferState.Queued);
      await Queue.Advance(Id, 34);
      expect(Queue.All.single.TransferredBytes, 34);
      Notified.clear();
      for (var I = 1; I <= 16; ++I) {
        TaskItem Update(int Version) => TaskItem(
          Id: 'record',
          Kind: TaskKind.Transfer,
          DeviceFingerprint: 'fixture',
          DeviceName: '电脑',
          Title: '完成',
          Detail: '',
          Status: TaskStatus.Completed,
          Version: Version,
          UpdatedAtMs: Version,
        );
        final Pause = Store.Pause = Completer<void>();
        final Old = Tasks.Upsert(Update(2 * I), SendNotification: true);
        await Tasks.Upsert(Update(2 * I + 1), SendNotification: true);
        Pause.complete();
        await Old;
        expect(Notified, [2 * I + 1]);
        Notified.clear();
      }
      Queue.dispose();
      Tasks.dispose();
    },
  );
}
