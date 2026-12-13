import 'dart:convert';
import 'dart:io';

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/coloros_style.dart';
import 'package:lanremote_workspace/mobile/dev_preview_page.dart';
import 'package:lanremote_workspace/mobile/device_directory.dart';
import 'package:lanremote_workspace/mobile/device_identity.dart';
import 'package:lanremote_workspace/mobile/game_overlay.dart';
import 'package:lanremote_workspace/mobile/lan_link.dart';
import 'package:lanremote_workspace/mobile/live_island.dart';
import 'package:lanremote_workspace/mobile/mobile_home.dart';
import 'package:lanremote_workspace/mobile/mobile_pairing.dart';
import 'package:lanremote_workspace/mobile/native_bridges.dart';
import 'package:lanremote_workspace/mobile/qr_scanner_page.dart';
import 'package:lanremote_workspace/mobile/relay.dart';
import 'package:lanremote_workspace/mobile/screen_wall.dart';
import 'package:lanremote_workspace/mobile/session_pool.dart';
import 'package:lanremote_workspace/mobile/task_center.dart';
import 'package:lanremote_workspace/mobile/team_console.dart';
import 'package:lanremote_workspace/mobile/temp_assistance.dart';
import 'package:lanremote_workspace/mobile/terminal_client.dart';
import 'package:lanremote_workspace/mobile/transfer_queue.dart';
import 'package:lanremote_workspace/mobile/udp_lan_discovery.dart';
import 'package:material_ui/material_ui.dart';

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  final MemoryStore = <String, String>{};
  const StoreChannel = MethodChannel('lanremote/mobile_store');
  const NotifChannel = MethodChannel('lanremote/notifications');

  setUp(() {
    MemoryStore.clear();
    MemoryStore['identity'] = jsonEncode({'certificate': 'fixture', 'key': 'fixture'});
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(StoreChannel, (Call) async {
      final Key = (Call.arguments as Map?)?['key'] as String?;
      if (Call.method == 'read') return Key == null ? null : MemoryStore[Key];
      if (Call.method == 'write' && Key != null) {
        MemoryStore[Key] = (Call.arguments as Map)['value'] as String;
        return null;
      }
      return null;
    });
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(NotifChannel, (Call) async {
      if (Call.method == 'hasPermission') return true;
      if (Call.method == 'requestPermission') return true;
      if (Call.method == 'notify') return true;
      return null;
    });
  });

  tearDown(() {
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(StoreChannel, null);
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(NotifChannel, null);
  });

  test('UDP LAN discovery beacon parsing & same-account / trusted-LAN matching (C06)', () {
    final Fp = 'a' * 64;
    final Raw = utf8.encode('LRDISC2\t$Fp\t45861\tStudioPC\t192.168.3.10\tabcd1234abcd1234\n');
    final Host = UdpLanDiscovery.ParseBeacon(Raw, '192.168.3.99');
    expect(Host, isNotNull);
    expect(Host!.Name, 'StudioPC');
    expect(Host.Address, '192.168.3.10');
    expect(Host.Port, 45861);
    expect(Host.TrustedLanDirect, isFalse);
    expect(Host.MatchesAccount('abcd1234abcd1234'), isTrue);
    expect(Host.CanDirectConnect('abcd1234abcd1234'), isTrue);
    expect(Host.MatchesAccount('other'), isFalse);
    expect(Host.CanDirectConnect('other'), isFalse);

    final OpenRaw = utf8.encode(
      'LRDISC2\n45861\n$Fp\n-\nWindows 11\nHomePC\nlan_open=1\n',
    );
    final OpenHost = UdpLanDiscovery.ParseBeacon(OpenRaw, '192.168.3.75');
    expect(OpenHost, isNotNull);
    expect(OpenHost!.Name, 'HomePC');
    expect(OpenHost.Address, '192.168.3.75');
    expect(OpenHost.TrustedLanDirect, isTrue);
    expect(OpenHost.CanDirectConnect(''), isTrue);
  });

  test('Wake-on-LAN MAC parse & 102-byte Magic Packet (O06)', () {
    final Mac = WakeOnLanSender.ParseMac('AA-BB-CC-DD-EE-FF');
    expect(Mac, isNotNull);
    final Packet = WakeOnLanSender.BuildMagicPacket(Mac!);
    expect(Packet.length, 102);
    expect(Packet.sublist(0, 6), everyElement(0xFF));
    expect(Packet.sublist(6, 12), Mac);
    expect(Packet.sublist(96, 102), Mac);
    expect(WakeOnLanSender.ParseMac('not-a-mac'), isNull);
  });

  test('Capability hints & protocol parsers (C04/C08/T05/T08/T09/G05)', () {
    expect(CapabilityBits.HintForMissing(CapabilityBits.PrivacyScreen), isNotEmpty);

    // OSC 133 spoofing immunity
    expect(ParseOsc133ExitCode(Uint8List.fromList(utf8.encode('133;D;0 done'))), isNull);
    expect(
      ParseOsc133ExitCode(Uint8List.fromList(utf8.encode('err\x1b]133;D;2\x07prompt'))),
      2,
    );

    // Managed terminal directory TSV
    final Terms = HostTerminalEntry.ParseInventory(
      utf8.encode('1\t4001\tDesktop\t1\tzsh\t/home/dev/app\t1700000100\t2\t0\t${'f' * 64}\n'),
    );
    expect(Terms.length, 1);
    expect(Terms.first.ShellName, 'zsh');
    expect(Terms.first.LastExitCode, 0);

    // Host game library TSV
    final Games = HostGameEntry.ParseTsv(
      utf8.encode('g1\tRacer\tracer-layout\t1\ng2\tRemoved\tdefault\t0\n'),
    );
    expect(Games.length, 2);
    expect(Games[0].Installed, isTrue);
    expect(Games[1].Installed, isFalse);

    // Dev preview lease reply
    final Lease = DevPreviewLeaseInfo.ParseReply(
      Uint8List.fromList(utf8.encode('preview-1\t5173\t900\tweb-app')),
    );
    expect(Lease, isNotNull);
    expect(Lease!.Port, 5173);
  });

  test('Resumable transfer queue detects source modification & cleans partials (O02)', () async {
    final TempDir = await Directory.systemTemp.createTemp('lr-xfer-test-');
    addTearDown(() => TempDir.delete(recursive: true));
    final Source = File('${TempDir.path}/sample.bin');
    await Source.writeAsBytes(List<int>.filled(4096, 7));
    final Stat = await Source.stat();

    final Tasks = TaskCenterController();
    final Queue = TransferQueueController(Tasks: Tasks);
    final Entry = await Queue.Enqueue(
      DeviceFingerprint: 'b' * 64,
      DeviceName: 'DevPC',
      Direction: TransferDirection.Upload,
      FileName: 'sample.bin',
      LocalPath: Source.path,
      TotalBytes: Stat.size,
      SourceModifiedMs: Stat.modified.millisecondsSinceEpoch,
    );
    await Queue.Advance(Entry.Id, 2048);
    await Queue.Pause(Entry.Id);

    // Modify source file during pause -> must require re-confirmation
    await Source.writeAsBytes(List<int>.filled(8192, 9));
    final NextState = await Queue.PrepareResume(Entry.Id);
    expect(NextState, TransferState.NeedsConfirm);

    // Cancel must delete partial file
    final Partial = File('${TempDir.path}/sample.partial');
    await Partial.writeAsBytes([1, 2, 3]);
    await Queue.Cancel(Entry.Id, PartialPath: Partial.path);
    expect(await Partial.exists(), isFalse);

    // Resume offer binary layout
    final Offer = TransferQueueController.EncodeResumeOffer('a.bin', 1000, 500);
    expect(ByteData.sublistView(Offer).getUint64(0), 1000);
    expect(ByteData.sublistView(Offer).getUint64(8), 500);
  });

  test('TaskCenterController deduplicates versions & purges revoked devices (M01/M02)', () async {
    final Tasks = TaskCenterController();
    await Tasks.Upsert(
      const TaskItem(
        Id: 't-1',
        Kind: TaskKind.Terminal,
        DeviceFingerprint: 'peer-1',
        DeviceName: 'HostA',
        Title: 'Build',
        Detail: 'v2',
        Status: TaskStatus.Running,
        UpdatedAtMs: 200,
        Version: 2,
      ),
    );
    // Older version 1 must be ignored
    await Tasks.Upsert(
      const TaskItem(
        Id: 't-1',
        Kind: TaskKind.Terminal,
        DeviceFingerprint: 'peer-1',
        DeviceName: 'HostA',
        Title: 'Build',
        Detail: 'v1-stale',
        Status: TaskStatus.Running,
        UpdatedAtMs: 100,
        Version: 1,
      ),
    );
    expect(Tasks.AllTasks.first.Detail, 'v2');

    await Tasks.PurgeDevice('peer-1');
    expect(Tasks.AllTasks, isEmpty);
  });

  test('BatchJobRecord.RetryFailedOnly never re-runs succeeded hosts (W04)', () {
    final Job = BatchJobRecord(
      JobId: 'batch-1',
      Actor: 'Admin',
      TemplateName: '健康巡检',
      Concurrency: 3,
      Receipts: [
        for (var I = 1; I <= 6; ++I)
          BatchReceiptItem(
            DeviceFingerprint: 'ok-$I',
            DeviceName: 'OK-$I',
            State: BatchDeviceState.Succeeded,
          ),
        BatchReceiptItem(DeviceFingerprint: 'off-1', DeviceName: 'OFF-1', State: BatchDeviceState.Offline),
        BatchReceiptItem(DeviceFingerprint: 'off-2', DeviceName: 'OFF-2', State: BatchDeviceState.Offline),
        BatchReceiptItem(DeviceFingerprint: 'dec-1', DeviceName: 'DEC-1', State: BatchDeviceState.Declined),
        BatchReceiptItem(DeviceFingerprint: 'fail-1', DeviceName: 'FAIL-1', State: BatchDeviceState.Failed),
      ],
    );
    expect(Job.RetryFailedOnly(), 4);
    expect(Job.Receipts.where((R) => R.State == BatchDeviceState.Succeeded).length, 6);
    expect(Job.Receipts.where((R) => R.State == BatchDeviceState.Pending).length, 4);
  });

  testWidgets('MobileHome adapts between Phone 3-tab bar, Portrait Tablet compact bar & Landscape Tablet rail (C01/M04)', (Tester) async {
    // Phone viewport (412x915)
    Tester.view.physicalSize = const Size(412, 915);
    Tester.view.devicePixelRatio = 1.0;
    addTearDown(Tester.view.reset);

    await Tester.pumpWidget(
      MaterialApp(
        theme: BuildColorOsTheme(Brightness.light),
        home: MobileHome(LockedOnLeave: false, ToggleLock: () async => null),
      ),
    );
    await Tester.pump(const Duration(milliseconds: 100));
    expect(find.byType(LiquidGlassTabBar), findsOneWidget);
    expect(find.byType(ColorOsTabletRail), findsNothing);
    expect(find.text('我的设备'), findsWidgets);
    expect(find.text('远程协助'), findsWidgets);
    expect(find.text('我的'), findsWidgets);
    expect(find.text('工作台'), findsNothing);

    // Portrait Tablet viewport (720x1152): compact centered floating bottom bar
    Tester.view.physicalSize = const Size(720, 1152);
    await Tester.pumpAndSettle(const Duration(milliseconds: 100));
    expect(find.byType(LiquidGlassTabBar), findsOneWidget);
    expect(find.byType(ColorOsTabletRail), findsNothing);

    // Landscape Tablet viewport (1200x800): unified ColorOsTabletRail
    Tester.view.physicalSize = const Size(1200, 800);
    await Tester.pumpAndSettle(const Duration(milliseconds: 100));
    expect(find.byType(ColorOsTabletRail), findsOneWidget);
    expect(find.byType(LiquidGlassTabBar), findsNothing);
  });

  testWidgets('TeamConsole, TempAssistance, ScreenWall & SessionPool render cleanly (O07/W02-W06)', (Tester) async {
    final Tasks = TaskCenterController();
    final PeerA = PairedDevice('Studio-A', '192.168.3.10', 45861, 'a' * 64);
    final PeerB = PairedDevice('Studio-B', '192.168.3.11', 45861, 'b' * 64);

    await Tester.pumpWidget(
      MaterialApp(
        home: TeamConsolePage(
          Devices: [PeerA, PeerB],
          Tasks: Tasks,
          OnMemberRevoked: (_) {},
        ),
      ),
    );
    expect(find.text('团队权限与批量维护'), findsOneWidget);
    expect(find.text('成员与审计'), findsOneWidget);
    expect(find.text('批量维护作业'), findsOneWidget);

    await Tester.pumpWidget(
      MaterialApp(
        home: TempAssistancePage(OnJoin: (_, __, ___) {}),
      ),
    );
    expect(find.text('默认以“只看模式”进入'), findsOneWidget);

    final Identity = await DeviceIdentity.Load(MobileStore());
    await Tester.pumpWidget(
      MaterialApp(
        home: ScreenWallPage(
          Devices: [PeerA, PeerB],
          Directory: DeviceDirectory(),
          Identity: Identity,
          OnTakeover: (_) {},
          AutoStartPolling: false,
        ),
      ),
    );
    expect(find.textContaining('多机只读屏幕墙'), findsOneWidget);

    await Tester.pumpWidget(
      MaterialApp(
        home: SessionPoolPage(
          AvailableDevices: [PeerA, PeerB],
          Identity: Identity,
          InitialDevices: const [],
        ),
      ),
    );
    expect(find.textContaining('多机会话池'), findsOneWidget);
  });

  test('QrScannerPage corner mapping fits small/large QR codes accurately within viewport', () {
    expect(IsLanRemotePairCode('LR1:192.168.3.75:45862:aa:bb'), isTrue);
    expect(IsLanRemotePairCode('LR2:192.168.3.75:443:aa:bb:cc'), isTrue);
    expect(IsLanRemotePairCode('12345678'), isTrue);
    expect(IsLanRemotePairCode('https://example.com'), isFalse);

    // Small QR code located in top-left quadrant of 720x1280 portrait camera frame
    final SmallRect = MapBarcodeCornersToViewport(
      Corners: const [
        Offset(180, 300),
        Offset(280, 300),
        Offset(280, 400),
        Offset(180, 400),
      ],
      CameraPreviewSize: const Size(720, 1280),
      ViewportSize: const Size(400, 860),
      Orientation: DeviceOrientation.portraitUp,
    );
    expect(SmallRect, isNotNull);
    expect(SmallRect!.width, greaterThanOrEqualTo(80));
    expect(SmallRect.width, lessThan(160));
    expect(SmallRect.left, greaterThanOrEqualTo(16));
    expect(SmallRect.top, greaterThanOrEqualTo(96));

    // Large close-up QR code expands smoothly without exceeding safe bounds
    final LargeRect = MapBarcodeCornersToViewport(
      Corners: const [
        Offset(80, 260),
        Offset(640, 260),
        Offset(640, 820),
        Offset(80, 820),
      ],
      CameraPreviewSize: const Size(720, 1280),
      ViewportSize: const Size(400, 860),
      Orientation: DeviceOrientation.portraitUp,
    );
    expect(LargeRect, isNotNull);
    expect(LargeRect!.width, greaterThan(SmallRect.width * 2));
    expect(LargeRect.right, lessThanOrEqualTo(400 - 16 + 0.1));
  });

  test('LiveIslandController resolves priority Reconnecting > Session > Transfer > Terminal', () {
    final Ctrl = LiveIslandController.Instance;
    Ctrl.ClearAll(SyncNative: false);
    final Now = DateTime.now().millisecondsSinceEpoch;

    Ctrl.Upsert(
      LiveIslandItem(
        Id: 't1',
        Kind: LiveIslandKind.Terminal,
        Title: 'Build',
        Body: 'Running',
        ShortText: '>_ 构建',
        StartedAtMs: Now,
      ),
      SyncNative: false,
    );
    expect(Ctrl.Active?.Id, 't1');

    Ctrl.Upsert(
      LiveIslandItem(
        Id: 'x1',
        Kind: LiveIslandKind.Transfer,
        Title: 'Upload',
        Body: '50%',
        ShortText: '↑ 50%',
        Progress: 50,
        StartedAtMs: Now,
      ),
      SyncNative: false,
    );
    expect(Ctrl.Active?.Id, 'x1');

    Ctrl.Upsert(
      LiveIslandItem(
        Id: 's1',
        Kind: LiveIslandKind.Session,
        Title: 'WANG',
        Body: 'LAN',
        ShortText: 'WANG',
        StartedAtMs: Now,
        ShowChronometer: true,
      ),
      SyncNative: false,
    );
    expect(Ctrl.Active?.Id, 's1');

    Ctrl.Upsert(
      LiveIslandItem(
        Id: 'r1',
        Kind: LiveIslandKind.Reconnecting,
        Title: 'Reconnecting',
        Body: 'Retrying',
        ShortText: '重连中',
        StartedAtMs: Now,
      ),
      SyncNative: false,
    );
    expect(Ctrl.Active?.Id, 'r1');

    Ctrl.ClearAll(SyncNative: false);
    expect(Ctrl.Active, isNull);
  });

  test('PairedDevice.Deduplicate collapses duplicate LAN IP:Port entries while keeping distinct ports', () {
    const Relay = RelayProfile('127.0.0.1', 9000, 'fixture');
    final Newer = PairedDevice('WANG', '192.168.3.91', 45863, 'b' * 64);
    final StaleSameIp = PairedDevice(
      'WANG',
      '192.168.3.91',
      45863,
      'a' * 64,
      Relay: Relay,
      HasLan: true,
    );
    final OtherPort = PairedDevice('Loopback2', '192.168.3.91', 45864, 'c' * 64);
    final OtherIp = PairedDevice('Studio', '192.168.3.75', 45863, 'd' * 64);

    final Deduped = PairedDevice.Deduplicate([
      Newer,
      StaleSameIp,
      OtherPort,
      OtherIp,
    ]);
    expect(Deduped.length, 3);
    expect(Deduped.first.Fingerprint, 'b' * 64);
    expect(Deduped.first.Relay, Relay);
    expect(Deduped[1].Port, 45864);
    expect(Deduped[2].Address, '192.168.3.75');
  });
}
