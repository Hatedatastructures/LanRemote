import 'dart:async';

import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/services.dart';
import 'package:flutter_svg/flutter_svg.dart' show SvgAssetLoader, SvgPicture;
import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/features/devices/device_detail_pane.dart';
import 'package:lanremote_workspace/main.dart' as Application;
import 'package:lanremote_workspace/winui3_controls.dart' show FluentTokens;
import 'package:lanremote_workspace/workspace.dart';
import 'package:lanremote_workspace/workspace_widgets.dart';
import 'package:material_ui/material_ui.dart';

import 'workspace_fixture.dart';

typedef Snapshot = Map<String, Object?>;

Snapshot Live([Snapshot Changes = const {}]) => {
  ...SnapshotValue(),
  'generation': 0,
  'phase': 'disconnected',
  'errorCode': 'ok',
  'virtualAvailable': true,
  ...Changes,
};

const Session = <String, Object?>{
  'active': true,
  'generation': 4294967301,
  'phase': 'streaming',
  'fileEnabled': true,
  'session': '正在远控 · 书房工作站',
};

Snapshot Transfer(String Stage, {int Id = 8589934599}) => {
  'stage': Stage,
  'id': Id,
  'name': '笔记.txt',
  'size': 8192,
  'completed': 4096,
  'incoming': Stage == 'incoming' || Stage == 'receiving',
  'message': '',
};

class Host {
  Host(this.StateValue);
  Snapshot StateValue;
  final Calls = <MethodCall>[];
  int Reads = 0, Listens = 0, Cancels = 0;
  late MockStreamHandlerEventSink Sink;
  Future<Snapshot> Function()? Read;
  void Function(MethodCall)? Command;

  Future<void> Start(
    WidgetTester Tester, {
    Size SizeValue = const Size(1120, 760),
    List<String>? LaunchArguments,
    bool ReceiverOnly = false,
  }) async {
    final Messenger = Tester.binding.defaultBinaryMessenger;
    Messenger.setMockMethodCallHandler(Workspace.Channel, (Call) async {
      if (Call.method == 'snapshot') {
        ++Reads;
        return Read == null ? StateValue : await Read!();
      }
      Calls.add(Call);
      Command?.call(Call);
      return null;
    });
    Messenger.setMockStreamHandler(
      Workspace.Events,
      MockStreamHandler.inline(
        onListen: (_, Events) {
          ++Listens;
          Sink = Events;
          Sink.success(StateValue);
        },
        onCancel: (_) {
          ++Cancels;
        },
      ),
    );
    Tester.view.devicePixelRatio = 1;
    Tester.view.physicalSize = SizeValue;
    addTearDown(Tester.view.resetPhysicalSize);
    addTearDown(Tester.view.resetDevicePixelRatio);
    if (LaunchArguments == null) {
      await Tester.pumpWidget(
        Application.LanRemoteApp(ReceiverOnly: ReceiverOnly),
      );
    } else {
      // 先进入当前测试的帧时钟，避免启动动画沿用上个变体的时间。
      await Tester.pump();
      Application.main(LaunchArguments);
      await Tester.pump();
    }
    await Tester.pumpAndSettle();
  }

  Future<void> Push(WidgetTester Tester, Snapshot Next) async {
    StateValue = Next;
    Sink.success(Next);
    await Tester.pumpAndSettle();
  }

  List<Object?> Args(String Action) => Calls.where(
    (Call) => Call.method == Action,
  ).map((Call) => Call.arguments).toList();

  Future<void> Stop(WidgetTester Tester) async {
    await Tester.pumpWidget(const SizedBox.shrink());
    await Tester.pump();
    expect(Cancels, 1);
  }
}

Future<void> Tap(WidgetTester Tester, Finder FinderValue) async {
  await Tester.ensureVisible(FinderValue);
  await Tester.pump();
  await Tester.tap(FinderValue);
  await Tester.pumpAndSettle();
}

Finder InDialog(String TextValue) => find.descendant(
  of: find.byType(AlertDialog),
  matching: find.text(TextValue),
);

Finder Field(String Label) => find.byWidgetPredicate(
  (W) => W is TextField && W.decoration?.labelText == Label,
);

Future<void> Fill(WidgetTester Tester, String Label, String Value) async {
  final Target = Field(Label);
  await Tester.ensureVisible(Target);
  await Tester.enterText(Target, Value);
  await Tester.pump();
}

void main() {
  test('brightness and accent select independent immutable palettes', () {
    for (var I = 0; I < 256; ++I) {
      final Accent = Color.fromARGB(255, I, 255 - I, (I * 37) % 256);
      final Day = FluentTokens.Of(Brightness.light, SystemAccent: Accent);
      final Night = FluentTokens.Of(Brightness.dark, SystemAccent: Accent);
      expect(
        FluentTokens.Of(Brightness.light, SystemAccent: Accent),
        same(Day),
      );
      expect(
        FluentTokens.Of(Brightness.dark, SystemAccent: Accent),
        same(Night),
      );
      expect(Day.MicaBase, FluentTokens.Light.MicaBase);
      expect(Night.MicaBase, FluentTokens.Dark.MicaBase);
      expect(Day.Ink, FluentTokens.Light.Ink);
      expect(Night.Ink, FluentTokens.Dark.Ink);
      expect(Day.Accent, isNot(Night.Accent));
      for (final T in [Day, Night]) {
        expect(
          T.OnAccent,
          T.Accent.computeLuminance() > 0.19
              ? const Color(0xFF061325)
              : const Color(0xFFFFFFFF),
        );
      }
    }
    expect(FluentTokens.Of(Brightness.light), same(FluentTokens.Light));
    expect(FluentTokens.Of(Brightness.dark), same(FluentTokens.Dark));
  });

  test('phone sharing does not change pairing rules for desktops', () {
    final Peer = (SnapshotValue()['devices'] as List<Snapshot>).single;
    for (var Mask = 0; Mask < 256; Mask++) {
      bool Flag(int Bit) => Mask & (1 << Bit) != 0;
      final Device = RemoteDevice({
        ...Peer,
        'phoneHost': Flag(0),
        'nearby': Flag(1),
        'lanShare': Flag(2),
        'trustedLanDirect': Flag(3),
        'account': Flag(4),
        'accountOnline': Flag(5),
        'trusted': Flag(6),
        'phoneReady': Flag(7),
      });
      final Shared = Flag(0) && Flag(1) && (Flag(2) || Flag(3) || Flag(4));
      final Known = Flag(6) || Flag(4) || (Flag(3) && Flag(1));
      expect(Device.NeedsPairing, !(Known || Shared), reason: 'mask $Mask');
      expect(
        Device.CanOpen,
        Flag(6) || Flag(5) || (Flag(1) && (Flag(3) || Flag(4))) || Shared,
        reason: 'mask $Mask',
      );
    }
  });

  testWidgets(
    'a nearby shared phone can retry until its sharing announcement changes',
    (Tester) async {
      final Peer = (SnapshotValue()['devices'] as List<Snapshot>).single;
      Snapshot Update(bool Shared, String Error) => Live({
        'errorCode': Error,
        'devices': [
          {
            ...Peer,
            'name': '测试手机',
            'system': 'Android',
            'phoneHost': true,
            'phoneReady': true,
            'trusted': false,
            'nearby': true,
            'lanShare': Shared,
          },
        ],
      });
      final HostValue = Host(Update(true, 'ok'));
      await HostValue.Start(Tester);
      await Tap(Tester, find.byTooltip('连接 测试手机'));
      await HostValue.Push(Tester, Update(true, 'network'));
      await Tap(Tester, find.text('重试'));
      expect(HostValue.Args('connect'), [
        for (var I = 0; I < 2; I++)
          {'id': Peer['id'], 'phoneDisplayName': '测试手机'},
      ]);
      await HostValue.Push(Tester, Update(false, 'network'));
      expect(find.text('重试'), findsNothing);
      expect(find.byTooltip('配对 测试手机'), findsOneWidget);
      expect(HostValue.Args('pair'), isEmpty);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.linux),
  );

  test('desktop search and online count belong to one snapshot', () {
    final Peer = (SnapshotValue()['devices'] as List<Snapshot>).single;
    for (var Round = 0; Round < 16; ++Round) {
      final View = WorkspaceSnapshot(
        Live({
          'devices': [
            for (var I = 0; I < 128; I++)
              {
                ...Peer,
                'id': 'peer-$I',
                'system': I.isOdd ? 'Windows' : 'Android',
                'phoneHost': (I + Round) % 4 == 0,
                'name': '测试 Desk-$Round-$I',
                'phoneModel': 'TestModel-$I',
                'nearby': (I + Round) % 3 == 0,
                'accountOnline': I % 5 == 0,
              },
          ],
        }),
      );
      expect(
        View.OnlineDesktops,
        View.Devices.where(
          (D) => !D.IsMobile && (D.Nearby || D.AccountOnline),
        ).length,
      );
      for (final Query in [
        'desk-1',
        'Android',
        'TestModel-2',
        '  ',
        '测试',
        '不存在',
      ]) {
        final Expected = View.Devices.where(
          (D) => !D.IsMobile && D.MatchesSearch(Query.trim()),
        );
        final Result = View.SearchDesktops(Query);
        expect(Result, orderedEquals(Expected));
        expect(View.SearchDesktops('  ${Query.toUpperCase()} '), same(Result));
      }
    }
  });

  testWidgets(
    'Windows directory builds visible rows and follows device identity on reorder',
    (Tester) async {
      const Count = 4096;
      final Peer = (SnapshotValue()['devices'] as List<Snapshot>).single;
      final Devices = List.generate(
        Count,
        (I) => {
          ...Peer,
          'id': 'node-$I',
          'name': '测试工作站 $I',
          'pinned': I == Count - 1,
        },
      );
      final HostValue = Host(Live({'devices': Devices}));
      await HostValue.Start(Tester);
      await Tap(Tester, find.byKey(const ValueKey('all-devices')));
      Finder Row(int I) => find.byKey(ValueKey('directory-node-$I'));
      final Body = find.byKey(const ValueKey('workbench-directory'));
      final Scroll = Tester.state<ScrollableState>(
        find.descendant(of: Body, matching: find.byType(Scrollable)).first,
      ).position;
      expect(Row(0), findsOneWidget);
      expect(Row(Count ~/ 2), findsNothing);
      for (var Trial = 0; Trial < 3; ++Trial) {
        Scroll.jumpTo(Scroll.maxScrollExtent);
        await Tester.pumpAndSettle();
      }
      expect(Row(Count - 1), findsOneWidget);
      expect(Row(0), findsNothing);
      await HostValue.Push(
        Tester,
        Live({'devices': Devices.reversed.toList()}),
      );
      expect(Row(0), findsOneWidget);
      Scroll.jumpTo(0);
      await Tester.pumpAndSettle();
      await Tap(Tester, find.text('置顶'));
      expect(Row(Count - 1), findsOneWidget);
      expect(Row(Count - 2), findsNothing);
      await Tap(
        Tester,
        find.descendant(of: Row(Count - 1), matching: find.text('连接')),
      );
      expect(HostValue.Args('connect').single, {'id': 'node-${Count - 1}'});
      expect(Tester.takeException(), isNull);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  test('directory row keys remain unique after filtering and reordering', () {
    final Peer = (SnapshotValue()['devices'] as List<Snapshot>).single;
    for (var N = 1; N <= 96; N++) {
      final Devices = [
        for (var I = 0; I < N; ++I)
          {...Peer, 'id': 'peer-${I % 5}', 'name': 'room-${I % 7}'},
      ];
      Set<Object> Keys(List<Snapshot> Rows) {
        final View = WorkspaceSnapshot(Live({'devices': Rows}));
        final All = View.DesktopDevices.map(View.DirectoryKey).toSet();
        expect(All, hasLength(Rows.length));
        if (Rows.length <= 5) expect(All, Rows.map((Row) => Row['id']).toSet());
        for (final Device in View.SearchDesktops('room-3')) {
          expect(All, contains(View.DirectoryKey(Device)));
        }
        return All;
      }

      expect(Keys(Devices), Keys(Devices.reversed.toList()));
    }
  });

  testWidgets(
    'Windows keeps different legacy entries at one address distinct',
    (Tester) async {
      final Peer = (SnapshotValue()['devices'] as List<Snapshot>).single;
      final Devices = [
        for (var I = 0; I < 3; ++I)
          {
            ...Peer,
            'id': '192.0.2.11',
            'name': '旧版工作站 $I',
            'trusted': false,
            'nearby': true,
          },
      ];
      final HostValue = Host(Live({'devices': Devices}));
      await HostValue.Start(Tester);
      final Pane = find.byType(DeviceCenterpiecePane);
      final Body = find.byKey(const ValueKey('workbench-directory'));
      for (final I in [2, 0, 1]) {
        await Tap(Tester, find.byKey(const ValueKey('all-devices')));
        final Name = '旧版工作站 $I';
        await Tap(Tester, find.descendant(of: Body, matching: find.text(Name)));
        expect(Tester.widget<DeviceCenterpiecePane>(Pane).Device.Name, Name);
        await HostValue.Push(
          Tester,
          Live({
            'devices': [...Devices.skip(I), ...Devices.take(I)],
          }),
        );
        expect(Tester.widget<DeviceCenterpiecePane>(Pane).Device.Name, Name);
        expect(Tester.takeException(), isNull);
      }
      expect(HostValue.Args('connect'), isEmpty);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  test('Android names keep aliases and model numbers for matching', () {
    final Peer = (SnapshotValue()['devices'] as List<Snapshot>).single;
    RemoteDevice Phone(String Name, {bool Alias = false, String? Model}) =>
        RemoteDevice({
          ...Peer,
          'system': 'Android',
          'phoneHost': true,
          'name': Name,
          'hasAlias': Alias,
          if (Model != null) 'phoneModel': Model,
        });
    expect(Phone('OnePlus PHP110').Name, '一加 Ace 2V');
    expect(Phone('oneplus pjd110').Name, '一加 12');
    expect(Phone('OnePlus CPH2581').Name, '一加 12');
    expect(Phone('Xiaomi 23046RP50C').Name, '小米平板 6 Pro');
    expect(Phone('Xiaomi Pad 6 Pro').Name, '小米平板 6 Pro');
    expect(Phone('OnePlus PJD110', Alias: true).Name, 'OnePlus PJD110');
    expect(Phone('OnePlus PJD110-1').Name, 'OnePlus PJD110-1');
    expect(Phone('Unknown Model').Name, 'Unknown Model');
    expect(RemoteDevice({...Peer, 'name': 'PJD110'}).Name, 'PJD110');
    final Tablet = Phone('客厅平板', Alias: true, Model: 'Xiaomi 23046RP50C');
    expect(Tablet.Name, '客厅平板');
    expect(Tablet.ActivationName, 'Xiaomi 23046RP50C');
    expect(Tablet.MatchesSearch('23046rp50c'), isTrue);
    expect(Phone('OnePlus PHP110').ActivationName, 'OnePlus PHP110');
  });

  testWidgets(
    'Windows shows Android market names and searches by the original model',
    (Tester) async {
      final Peer = (SnapshotValue()['devices'] as List<Snapshot>).single;
      final HostValue = Host(
        Live({
          'devices': [
            for (final (Id, Name) in [
              ('phone', 'OnePlus PHP110'),
              ('pad', 'Xiaomi 23046RP50C'),
            ])
              {
                ...Peer,
                'id': Id,
                'system': 'Android',
                'phoneHost': true,
                'nearby': true,
                'name': Name,
                'phoneModel': Name,
              },
          ],
        }),
      );
      await HostValue.Start(Tester, SizeValue: const Size(848, 584));
      expect(find.text('一加 Ace 2V'), findsWidgets);
      expect(find.text('OnePlus PHP110'), findsNothing);
      final PadName = find.descendant(
        of: find.byKey(const ValueKey('device-row-pad')),
        matching: find.text('小米平板 6 Pro'),
      );
      expect(Tester.getSize(PadName).width, greaterThanOrEqualTo(100));
      await Tap(Tester, PadName);
      expect(find.text('连接平板'), findsOneWidget);
      expect(find.textContaining('真息屏引擎'), findsNothing);
      expect(
        find.byKey(const ValueKey('android-device-cover')),
        findsOneWidget,
      );
      final Activation = find.byKey(const ValueKey('phone-activation-menu'));
      expect(
        Tester.getRect(Activation).bottom,
        lessThan(
          Tester.getRect(find.byKey(const ValueKey('device-cover-action'))).top,
        ),
      );
      await Tap(Tester, Activation);
      expect(find.text('息屏待激活'), findsOneWidget);
      expect(HostValue.Args('activatePhoneHost'), isEmpty);
      await Tap(Tester, find.text('通过 USB 激活'));
      expect(HostValue.Args('activatePhoneHost').single, {
        'id': 'pad',
        'address': Peer['address'],
        'name': 'Xiaomi 23046RP50C',
      });
      await Tap(Tester, find.bySemanticsLabel('全部设备'));
      await Tester.enterText(
        find.byKey(const ValueKey('directory-search')),
        '23046RP50C',
      );
      await Tester.pumpAndSettle();
      expect(find.byKey(const ValueKey('directory-pad')), findsOneWidget);
      expect(find.byKey(const ValueKey('directory-phone')), findsNothing);
      expect(find.text('小米平板 6 Pro'), findsWidgets);
      expect(Tester.takeException(), isNull);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Windows session quality menu supports single-row editing, apply and cancel',
    (Tester) async {
      final HostValue = Host(
        Live({
          ...Session,
          'qualityCodecs': ['h264', 'hevc', 'av1'],
          'hostAv1': true,
          'sessionQuality': {
            'sizeMode': 'fixed',
            'adaptSize': true,
            'adaptFps': true,
            'adaptBitrate': false,
            'maxKbps': 0,
            'codec': 'hevc',
          },
        }),
      );
      await HostValue.Start(
        Tester,
        SizeValue: const Size(300, 492),
        LaunchArguments: ['--quality-window=${Session["generation"]}'],
      );
      expect(find.text('高级参数'), findsNothing);
      expect(find.text('视频编码'), findsOneWidget);
      await Tap(Tester, find.text('分辨率'));
      await Tap(Tester, find.text('1280 × 720'));
      await Tap(Tester, find.text('帧率上限'));
      await Tap(Tester, find.text('30 帧/秒'));
      await Tap(Tester, find.text('自动调整帧率'));
      await Tap(Tester, find.text('限制网络速率'));
      expect(find.text('网络上限'), findsOneWidget);
      expect(HostValue.Args('quality'), isEmpty);
      await Tap(Tester, find.text('应用到本次会话'));
      final Changes = HostValue.Args('quality').single as Map;
      expect(Changes['generation'], Session['generation']);
      expect(Changes['width'], 1280);
      expect(Changes['fps'], 30);
      expect(Changes['adaptFps'], false);
      expect(Changes['maxKbps'], 100000);
      expect(HostValue.Args('close'), hasLength(1));
      await Tap(Tester, find.text('取消'));
      expect(HostValue.Args('quality'), hasLength(1));
      expect(HostValue.Args('close'), hasLength(2));
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'extension results apply to the reported size and refresh only',
    (Tester) async {
      final HostValue = Host(
        Live({
          ...Session,
          'managedDisplays': true,
          'displayStatus': WorkspaceDisplayStatus.Available.index,
          'activeDisplay': 1,
          'displayModes': [
            {
              'id': 1,
              'width': 1920,
              'height': 1080,
              'refresh': 60,
              'primary': true,
            },
          ],
          'extensionAttempts': [
            {'width': 2560, 'height': 1440, 'refresh': 60, 'confirmed': false},
            {'width': 3840, 'height': 2160, 'refresh': 60, 'confirmed': true},
          ],
        }),
      );
      await HostValue.Start(
        Tester,
        SizeValue: const Size(500, 660),
        LaunchArguments: ['--display-window=${Session['generation']}'],
      );
      expect(find.text('主显示器'), findsOneWidget);
      expect(find.text('当前 · 1920 × 1080 · 60 Hz'), findsOneWidget);
      expect(find.text('4K · 已确认'), findsOneWidget);
      await Tap(Tester, find.text('2K QHD · 上次未通过'));
      await Tap(Tester, find.text('竖屏'));
      expect(find.text('2K QHD · 上次未通过'), findsNothing);
      expect(find.text('1440 × 2560 · 60 Hz · 创建时确认'), findsOneWidget);
      await Tap(Tester, find.text('横屏'));
      await Tap(Tester, find.text('60 Hz'));
      await Tap(Tester, find.text('30 Hz').last);
      expect(find.text('2K QHD · 上次未通过'), findsNothing);
      expect(find.text('2560 × 1440 · 30 Hz · 创建时确认'), findsOneWidget);
      await Tap(Tester, find.text('创建虚拟屏'));
      expect(HostValue.Args('displayCreate'), [
        {
          'generation': Session['generation'],
          'width': 2560,
          'height': 1440,
          'refresh': 30,
        },
      ]);
      await HostValue.Push(
        Tester,
        Live({
          ...Session,
          'managedDisplays': true,
          'displayStatus': WorkspaceDisplayStatus.DriverMissing.index,
        }),
      );
      expect(find.textContaining('未检测到兼容的 SudoVDA 0.2'), findsOneWidget);
      expect(find.text('创建虚拟屏').hitTestable(), findsNothing);
      expect(HostValue.Args('displayCreate'), hasLength(1));
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant({
      TargetPlatform.android,
      TargetPlatform.windows,
    }),
  );

  testWidgets(
    'assistance submits the chosen consent workflow on a narrow window',
    (Tester) async {
      final HostValue = Host(
        Live({
          'accepting': true,
          'hub': {'enabled': true, 'localPin': 'test-device'},
          'network': {'routeMode': 'auto'},
          'assistance': {'enabled': false, 'busy': false},
        }),
      );
      await HostValue.Start(Tester, SizeValue: const Size(500, 720));
      await Tap(Tester, find.text('远程协助').first);
      expect(find.text('每次连接都需要本机确认。对方可查看和操作桌面。'), findsOneWidget);
      await Tap(Tester, find.text('开启协助'));
      expect(HostValue.Args('assistanceStart'), [
        {'fixed': false, 'rotate': false, 'invite': ''},
      ]);
      await Tap(Tester, find.text('协助别人'));
      await Tester.enterText(
        find.byKey(const Key('assistance-device-id')),
        'other-id',
      );
      await Tester.enterText(
        find.byKey(const Key('assistance-key')),
        'other-key',
      );
      await Tap(Tester, find.text('请求协助连接'));
      expect(HostValue.Args('assistanceConnect'), [
        {'id': 'other-id', 'key': 'other-key'},
      ]);
      await HostValue.Stop(Tester);
    },
  );

  testWidgets(
    'session file dialog stays focused on file transfer while clipboard syncs automatically',
    (Tester) async {
      final HostValue = Host(
        Live({
          ...Session,
          'clipboardItem': '',
          'openPanel': 'files',
          'openPanelRevision': 1,
        }),
      );
      await HostValue.Start(Tester);
      expect(find.text('检查剪贴板'), findsNothing);
      expect(find.text('允许本次会话使用剪贴板'), findsNothing);
      expect(InDialog('发送文件'), findsOneWidget);
      await HostValue.Stop(Tester);
    },
  );

  testWidgets(
    'full events replace state, idle never polls, a newer event wins over a resume read',
    (Tester) async {
      final HostValue = Host(Live());
      await HostValue.Start(Tester);
      expect(HostValue.Listens, 1);
      expect(HostValue.Reads, 1);
      await Tester.pump(const Duration(seconds: 12));
      expect(HostValue.Reads, 1);
      final Delayed = Completer<Snapshot>();
      HostValue.Read = () => Delayed.future;
      Tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
      Tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
      await Tester.pump();
      expect(HostValue.Reads, 2);
      await HostValue.Push(Tester, Live({'devices': [], 'accepting': true}));
      Delayed.complete(Live());
      await Tester.pumpAndSettle();
      expect(find.text('书房工作站'), findsNothing);
      expect(find.text('还没有设备'), findsOneWidget);
      expect(find.text('接收已开启'), findsOneWidget);
      expect(find.text('添加设备').hitTestable(), findsOneWidget);
      expect(find.text('让别人连接这台电脑').hitTestable(), findsOneWidget);
      await HostValue.Stop(Tester);
    },
  );

  testWidgets(
    'relay enrollment submits one code and keeps a rejected invitation editable',
    (Tester) async {
      final HostValue = Host(Live({'devices': []}));
      await HostValue.Start(Tester, SizeValue: const Size(700, 760));
      await Tap(Tester, find.text('添加设备'));
      final Digest = 'ab' * 32;
      await Fill(
        Tester,
        '添加码',
        'LR2:192.168.3.75:45175:$Digest:$Digest:$Digest',
      );
      await Tap(Tester, InDialog('配置自建服务'));
      expect(find.text('服务证书 SHA-256'), findsNothing);
      await Fill(Tester, '服务连接码', 'LRH2:192.168.3.75:45175:incomplete');
      expect(find.text('连接码不完整或格式有误，请重新复制。'), findsOneWidget);
      await Tap(Tester, InDialog('验证并连接'));
      expect(HostValue.Args('joinRelay'), isEmpty);
      final Expired = 'LRH2:192.168.3.75:45175:$Digest:$Digest';
      final Replacement = 'LRH2:192.168.3.75:45175:$Digest:${'cd' * 32}';
      HostValue.Command = (Call) {
        if (Call.method == 'joinRelay' &&
            (Call.arguments as Map)['connectionCode'] == Expired) {
          throw PlatformException(code: 'relayEnrollment', message: '连接码已过期。');
        }
      };
      await Fill(Tester, '服务连接码', Expired);
      await Tap(Tester, InDialog('验证并连接'));
      expect(InDialog('连接码已过期。'), findsOneWidget);
      await Fill(Tester, '服务连接码', Replacement);
      await Tap(Tester, InDialog('验证并连接'));
      expect(HostValue.Args('joinRelay'), [
        {'connectionCode': Expired},
        {'connectionCode': Replacement},
      ]);
      await HostValue.Stop(Tester);
    },
  );

  testWidgets(
    'pairing corrects a rejected code in place, both routes submit and pending pairing can cancel',
    (Tester) async {
      final HostValue = Host(Live({'devices': []}));
      HostValue.Command = (Call) {
        if (Call.method == 'pair' && (Call.arguments as Map)['code'] == '旧码') {
          throw PlatformException(code: 'workspace', message: '添加码已过期。');
        }
      };
      await HostValue.Start(Tester, SizeValue: const Size(500, 640));
      await Tap(Tester, find.text('添加设备'));
      await Fill(Tester, '添加码', '旧码');
      await Tap(Tester, InDialog('核对设备'));
      expect(InDialog('添加码已过期。'), findsOneWidget);
      expect(Tester.widget<TextField>(Field('添加码')).controller!.text, '旧码');
      await Fill(Tester, '添加码', 'LR1:lan');
      await Tap(Tester, InDialog('核对设备'));
      expect(find.byType(AlertDialog), findsNothing);
      await Tap(Tester, find.text('添加设备'));
      final Digest = 'ab' * 32;
      final Code = 'LR2:203.0.113.10:443:$Digest:$Digest:$Digest';
      await Fill(Tester, '添加码', ' $Code ');
      expect(InDialog('配置自建服务'), findsOneWidget);
      expect(
        Tester.widget<TextField>(Field('添加码')).controller!.text.trim(),
        Code,
      );
      await Tap(Tester, InDialog('核对设备'));
      expect(HostValue.Args('pair'), [
        {'code': '旧码'},
        {'code': 'LR1:lan'},
        {'code': Code},
      ]);
      await HostValue.Push(
        Tester,
        Live({
          'adding': true,
          'pairedDevice': '经验证的电脑',
          'errorCode': 'pairing-confirmation',
        }),
      );
      expect(find.text('等待 经验证的电脑 确认配对'), findsOneWidget);
      await Tap(Tester, find.text('取消配对'));
      await HostValue.Push(
        Tester,
        Live({'active': true, 'phase': 'authenticating'}),
      );
      await Tap(Tester, find.text('取消连接'));
      expect(HostValue.Args('cancelConnect'), [null, null]);
      expect(HostValue.Reads, 1);
      await HostValue.Stop(Tester);
    },
  );

  testWidgets(
    'Windows empty workspace keeps one device entry and scopes feedback to the current task',
    (Tester) async {
      final Empty = Live({'devices': [], 'account': {}, 'assistance': {}});
      final HostValue = Host(Empty);
      await HostValue.Start(Tester, SizeValue: const Size(848, 584));
      expect(find.byKey(const ValueKey('all-devices')), findsNothing);
      expect(find.text('添加设备').hitTestable(), findsOneWidget);
      expect(find.text('管理本机接收'), findsNothing);
      await Tap(Tester, find.byKey(const ValueKey(3)));
      expect(find.text('邀请对方协助'), findsOneWidget);
      await Tap(Tester, find.text('协助别人'));
      expect(find.text('连接对方的电脑'), findsOneWidget);
      expect(find.text('配置服务').hitTestable(), findsOneWidget);
      final Failed = {
        ...Empty,
        'errorCode': 'operation',
        'status': 'service unavailable',
      };
      await HostValue.Push(Tester, Failed);
      expect(find.text('操作未完成。'), findsOneWidget);
      await Tap(Tester, find.text('查看诊断'));
      expect(find.text('连接诊断'), findsOneWidget);
      await Tap(Tester, find.text('关闭'));
      await Tap(Tester, find.byKey(const ValueKey(2)));
      await HostValue.Push(Tester, {...Failed, 'hostAudio': true});
      expect(find.text('操作未完成。'), findsNothing);
      await Tap(Tester, find.byKey(const ValueKey(3)));
      expect(find.text('操作未完成。'), findsOneWidget);
      await Tap(Tester, find.bySemanticsLabel('关闭提示'));
      await HostValue.Push(Tester, Failed);
      expect(find.text('操作未完成。'), findsNothing);
      await HostValue.Push(Tester, Empty);
      await HostValue.Push(Tester, Failed);
      expect(find.text('操作未完成。'), findsOneWidget);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Windows long device lists leave navigation reachable and recover after removal',
    (Tester) async {
      final Peer = (SnapshotValue()['devices'] as List<Snapshot>).single;
      final Many = Live({
        'assistance': {},
        'devices': [
          for (var I = 0; I < 24; ++I)
            {...Peer, 'name': '书房电脑 $I', 'id': 'pc-$I', 'nearby': true},
        ],
      });
      final HostValue = Host(Many);
      await HostValue.Start(Tester, SizeValue: const Size(848, 584));
      for (final Item in ['全部设备', '远程协助', '本机接收', '设置']) {
        expect(find.text(Item).hitTestable(), findsOneWidget);
      }
      expect(find.byType(TextField), findsNothing);
      await Tap(Tester, find.byKey(const ValueKey('all-devices')));
      await HostValue.Push(Tester, {...Many, 'devices': []});
      expect(find.text('连接另一台电脑'), findsOneWidget);
      expect(find.byKey(const ValueKey('all-devices')), findsNothing);
      await HostValue.Push(Tester, Many);
      expect(
        find.byKey(const ValueKey('selected-device-pc-0')),
        findsOneWidget,
      );
      expect(
        find.byKey(const ValueKey('device-cover-action')).hitTestable(),
        findsOneWidget,
      );
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Windows timed pairing never submits an invalid custom duration as permanent',
    (Tester) async {
      final HostValue = Host(Live({'devices': [], 'accepting': true}));
      await HostValue.Start(Tester, SizeValue: const Size(848, 584));
      await Tap(Tester, find.byKey(const ValueKey(1)));
      final Generate = find.widgetWithText(fluent.FilledButton, '生成添加码');
      await Tap(Tester, find.text('10 分钟'));
      await Tap(Tester, Generate);
      await Tap(Tester, find.text('自定义'));
      final Input = find.descendant(
        of: find.byType(fluent.TextBox),
        matching: find.byType(EditableText),
      );
      for (final Invalid in ['', '0', '9999999999999999999']) {
        await Tester.enterText(Input, Invalid);
        await Tester.pumpAndSettle();
        expect(Tester.widget<fluent.FilledButton>(Generate).onPressed, isNull);
        expect(find.textContaining('请输入正整数'), findsOneWidget);
      }
      await Tester.enterText(Input, '2');
      await Tester.pumpAndSettle();
      await Tap(Tester, find.text('天'));
      await Tap(Tester, Generate);
      await Tap(Tester, find.text('永久有效'));
      await Tap(Tester, Generate);
      expect(HostValue.Args('makeCode'), [
        {'public': false, 'durationSeconds': 600, 'reusable': true},
        {'public': false, 'durationSeconds': 172800, 'reusable': true},
        {'public': false},
      ]);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Windows fixed workspace adapts to a small work area and enlarged text',
    (Tester) async {
      final Ready = Live({
        'accepting': true,
        'devices': [],
        'account': {},
        'assistance': {},
        'quality': {'mode': 'performance'},
        'fileLimitKbps': 512,
        'network': {'routeMode': 'auto'},
      });
      final HostValue = Host(Ready);
      await HostValue.Start(Tester, SizeValue: const Size(848, 584));
      addTearDown(
        Tester.binding.platformDispatcher.clearTextScaleFactorTestValue,
      );
      for (final (Width, Height, Scale) in [
        (848.0, 584.0, 1.0),
        (720.0, 445.0, 1.0),
        (500.0, 410.0, 1.5),
      ]) {
        Tester.view.physicalSize = Size(Width, Height);
        Tester.binding.platformDispatcher.textScaleFactorTestValue = Scale;
        await Tester.pumpAndSettle();
        for (final Page in [0, 3, 1, 2]) {
          await Tap(Tester, find.byKey(ValueKey(Page)));
          expect(
            Tester.takeException(),
            isNull,
            reason: 'page $Page at ${Width}x$Height / $Scale',
          );
        }
        expect(find.text('文件传输限速'), findsNothing);
        await Tap(Tester, find.text('网络与服务'));
        await Tap(Tester, find.text('网络偏好'));
        await Tap(Tester, find.text('仅中继'));
        await Tap(Tester, find.text('本机与诊断'));
        await Tester.ensureVisible(find.text('连接诊断'));
        await Tester.pumpAndSettle();
        expect(find.text('连接诊断').hitTestable(), findsOneWidget);
        await Tap(Tester, find.text('网络与服务'));
        await Tap(Tester, find.text('保存网络偏好'));
        expect(HostValue.Args('network').last, {'routeMode': 'relay'});
      }
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Windows receive defaults to relay and can explicitly generate LAN LR1',
    (Tester) async {
      final Ready = Live({
        'accepting': true,
        'network': {'routeMode': 'auto'},
        'hub': {
          ...SnapshotValue()['hub'] as Snapshot,
          'enabled': true,
          'online': true,
        },
      });
      final HostValue = Host(Ready);
      await HostValue.Start(
        Tester,
        SizeValue: const Size(500, 620),
        ReceiverOnly: true,
      );

      final DefaultButton = find.widgetWithText(fluent.FilledButton, '生成添加码');
      final LanButton = find.text('生成局域网添加码');
      expect(find.text('通过中继接收连接，2 分钟内有效'), findsOneWidget);
      expect(LanButton.hitTestable(), findsOneWidget);
      await Tap(Tester, DefaultButton);
      expect(HostValue.Args('makeCode'), [
        {'public': true, 'durationSeconds': 120, 'reusable': false},
      ]);

      await HostValue.Push(Tester, {...Ready, 'pairingCodePending': true});
      expect(find.text('正在申请数字添加码…'), findsOneWidget);
      expect(LanButton, findsNothing);
      await HostValue.Push(Tester, {
        ...Ready,
        'pairingCode': '12345678',
        'pairingSeconds': 90,
      });
      expect(find.text('中继添加码 · 剩余 90 秒'), findsOneWidget);
      expect(LanButton, findsNothing);
      await Tap(Tester, find.text('使添加码失效'));
      expect(HostValue.Args('cancelCode'), [null]);
      await HostValue.Push(Tester, Ready);

      await Tap(Tester, LanButton);
      expect(HostValue.Args('makeCode'), [
        {'public': true, 'durationSeconds': 120, 'reusable': false},
        {'public': false},
      ]);
      final Digest = '19' * 32;
      final Code = 'LR1:192.0.2.10:45862:$Digest:$Digest';
      await HostValue.Push(Tester, {
        ...Ready,
        'pairingCode': Code,
        'pairingSeconds': 90,
      });
      expect(find.text('局域网添加码 · 剩余 90 秒'), findsOneWidget);
      expect(find.text(Code, findRichText: true), findsOneWidget);

      await HostValue.Push(Tester, {
        ...Ready,
        'network': {'routeMode': 'relay'},
      });
      expect(find.text('永久有效'), findsNothing);
      expect(LanButton, findsNothing);
      await HostValue.Push(Tester, {
        ...Ready,
        'canChooseLanCodeDuration': false,
      });
      expect(find.text('永久有效'), findsNothing);
      expect(find.text('仅限同一局域网，2 分钟内有效'), findsOneWidget);
      await Tap(Tester, LanButton);
      expect(HostValue.Args('makeCode').last, {'public': false});
      await HostValue.Push(Tester, {...Ready, 'autoApprovesPairing': true});
      expect(find.text('2 分钟内有效，持码者可自动配对并远控'), findsOneWidget);
      expect(find.text('同一局域网内，持码者可自动配对并远控'), findsOneWidget);
      await HostValue.Push(Tester, {
        ...Ready,
        'autoApprovesPairing': true,
        'pairingCode': '12345678',
        'pairingSeconds': 119,
      });
      expect(find.textContaining('只将添加码发给可信的人'), findsOneWidget);
      await HostValue.Stop(Tester);
    },
    variant: const TargetPlatformVariant({TargetPlatform.windows}),
  );

  testWidgets('pairing keeps single-route behavior as availability changes', (
    Tester,
  ) async {
    Snapshot Route(
      String Mode, {
      bool Online = true,
      bool Restricted = false,
    }) => Live({
      'accepting': true,
      'network': {'routeMode': Mode},
      'lanPairingRestricted': Restricted,
      'hub': {
        ...SnapshotValue()['hub'] as Snapshot,
        'enabled': true,
        'online': Online,
      },
    });
    final HostValue = Host(Route('relay'));
    await HostValue.Start(Tester, ReceiverOnly: true);
    final DefaultButton = find.text('生成添加码');
    final LanButton = find.text('生成局域网添加码');

    for (final Mode in ['relay', 'proxy']) {
      await HostValue.Push(Tester, Route(Mode));
      expect(LanButton, findsNothing);
      await Tap(Tester, DefaultButton);
      await HostValue.Push(Tester, Route(Mode, Online: false));
      expect(find.text('中继尚未就绪。'), findsOneWidget);
      expect(DefaultButton, findsNothing);
      expect(LanButton, findsNothing);
    }

    for (final StateValue in [
      Route('auto', Online: false),
      Route('lan', Restricted: true),
    ]) {
      await HostValue.Push(Tester, StateValue);
      expect(LanButton, findsNothing);
      expect(find.text('接收同一局域网的连接'), findsOneWidget);
      await Tap(Tester, DefaultButton);
    }
    expect(HostValue.Args('makeCode'), [
      {'public': true},
      {'public': true},
      {'public': false},
      {'public': false},
    ]);
    await HostValue.Stop(Tester);
  });

  testWidgets(
    'nearby row binds LR1 to its address and paired feedback shows the verified name',
    (Tester) async {
      final Known = (SnapshotValue()['devices'] as List).single as Snapshot;
      final HostValue = Host(
        Live({
          'devices': [
            {...Known, 'trusted': false, 'nearby': true},
          ],
        }),
      );
      await HostValue.Start(Tester);
      final Pair = find.descendant(
        of: find.byKey(const ValueKey('device-trusted-peer')),
        matching: find.text('配对'),
      );
      expect(Pair, findsOneWidget);
      await Tap(Tester, Pair);
      expect(InDialog('配对 书房工作站'), findsOneWidget);
      expect(InDialog('异地'), findsNothing);
      final Digest = '19' * 32;
      for (final Bad in [
        'LR2:192.0.2.11:443:$Digest:$Digest:$Digest',
        'LR1:192.0.2.12:45862:$Digest:$Digest',
      ]) {
        await Fill(Tester, '添加码', Bad);
        await Tap(Tester, InDialog('核对设备'));
        expect(InDialog('请使用 书房工作站 生成的局域网添加码。'), findsOneWidget);
        expect(InDialog('已识别异地添加码。两端需配置同一自建服务。'), findsNothing);
      }
      expect(HostValue.Args('pair'), isEmpty);
      final Own = 'LR1:192.0.2.11:45862:$Digest:$Digest';
      await Fill(Tester, '添加码', Own);
      await Tap(Tester, InDialog('核对设备'));
      expect(HostValue.Args('pair'), [
        {'code': Own},
      ]);
      await HostValue.Push(
        Tester,
        Live({'errorCode': 'paired', 'pairedDevice': '书房工作站'}),
      );
      expect(find.text('书房工作站 已配对。'), findsOneWidget);
      await HostValue.Stop(Tester);
    },
  );

  testWidgets(
    'trusted row connects immediately, details are on demand, Ctrl+F and Escape work',
    (Tester) async {
      final HostValue = Host(Live());
      await HostValue.Start(Tester);
      expect(find.text('上次连接'), findsNothing);
      await Tap(Tester, find.text('书房工作站'));
      expect(HostValue.Args('connect'), [
        {'id': 'trusted-peer'},
      ]);
      await Tap(Tester, find.byTooltip('管理 书房工作站'));
      await Tap(Tester, find.text('设备详情'));
      expect(InDialog('上次连接'), findsOneWidget);
      await Tester.sendKeyEvent(LogicalKeyboardKey.escape);
      await Tester.pumpAndSettle();
      expect(find.byType(AlertDialog), findsNothing);
      await Tap(Tester, find.widgetWithText(ListTile, '设置'));
      await Tester.sendKeyDownEvent(LogicalKeyboardKey.controlLeft);
      await Tester.sendKeyEvent(LogicalKeyboardKey.keyF);
      await Tester.sendKeyUpEvent(LogicalKeyboardKey.controlLeft);
      await Tester.pumpAndSettle();
      expect(
        Tester.widget<TextField>(find.byType(TextField)).focusNode!.hasFocus,
        isTrue,
      );
      await Tester.enterText(find.byType(TextField), '别处');
      await Tester.sendKeyEvent(LogicalKeyboardKey.escape);
      await Tester.pumpAndSettle();
      expect(find.text('书房工作站'), findsOneWidget);
      await HostValue.Stop(Tester);
    },
  );

  testWidgets(
    'host permits ordinary device dialogs but protects trust confirmation',
    (Tester) async {
      final HostValue = Host(Live({...Session, 'hosting': true}));
      await HostValue.Start(Tester);
      await Tap(Tester, find.byTooltip('管理 书房工作站'));
      await Tap(Tester, find.text('设备详情'));
      expect(InDialog('上次连接'), findsOneWidget);
      expect(HostValue.Args('localDialog'), isEmpty);
      await Tester.sendKeyEvent(LogicalKeyboardKey.escape);
      await Tester.pumpAndSettle();
      await Tap(Tester, find.byTooltip('管理 书房工作站'));
      await Tap(Tester, find.text('编辑备注'));
      expect(find.text('设备备注'), findsOneWidget);
      expect(HostValue.Args('localDialog'), isEmpty);
      await Tester.sendKeyEvent(LogicalKeyboardKey.escape);
      await Tester.pumpAndSettle();
      await Tap(Tester, find.byTooltip('管理 书房工作站'));
      await Tap(Tester, find.text('撤销信任'));
      expect(HostValue.Args('localDialog'), [
        {'engaged': true},
      ]);
      await Tester.sendKeyEvent(LogicalKeyboardKey.escape);
      await Tester.pumpAndSettle();
      expect(HostValue.Args('localDialog'), [
        {'engaged': true},
        {'engaged': false},
      ]);
      await HostValue.Stop(Tester);
    },
  );

  testWidgets(
    'a nearby account device appears from the live update without refreshing or pairing',
    (Tester) async {
      final HostValue = Host(
        Live({
          'devices': [],
          'account': {'user': '', 'online': false},
          'hub': {'enabled': true},
        }),
      );
      await HostValue.Start(Tester);
      await Tap(Tester, find.text('登录查看同账号设备'));
      expect(InDialog('登录服务账号'), findsOneWidget);
      await Tester.sendKeyEvent(LogicalKeyboardKey.escape);
      await Tester.pumpAndSettle();
      final Peer = (SnapshotValue()['devices'] as List).first as Snapshot;
      await HostValue.Push(
        Tester,
        Live({
          'account': {'user': 'family', 'online': true},
          'devices': [
            {
              ...Peer,
              'name': '书房电脑',
              'account': true,
              'accountOnline': true,
              'nearby': true,
              'trusted': false,
            },
          ],
        }),
      );
      expect(find.text('登录查看同账号设备'), findsNothing);
      expect(find.text('同账号设备'), findsOneWidget);
      expect(find.text('书房电脑'), findsOneWidget);
      expect(find.textContaining('局域网直连'), findsOneWidget);
      await Tap(Tester, find.text('书房电脑'));
      expect(HostValue.Args('connect'), [
        {'id': Peer['id']},
      ]);
      expect(HostValue.Args('discover'), isEmpty);
      expect(HostValue.Args('pair'), isEmpty);
      await HostValue.Stop(Tester);
    },
  );

  testWidgets(
    'manual address survives a failed connection and retry; command errors stay on the device row',
    (Tester) async {
      final HostValue = Host(Live());
      await HostValue.Start(Tester);
      await Tap(Tester, find.byTooltip('管理 书房工作站'));
      await Tap(Tester, find.text('手动 IPv4'));
      await Fill(Tester, '远端 IPv4', '192.0.2.44');
      await Tap(Tester, InDialog('连接'));
      await HostValue.Push(Tester, Live({'errorCode': 'network'}));
      HostValue.Command = (Call) {
        if (Call.method == 'connect')
          throw PlatformException(code: 'workspace', message: '设备已离线。');
      };
      await Tap(Tester, find.text('重试'));
      expect(HostValue.Args('connect'), [
        {'id': 'trusted-peer', 'address': '192.0.2.44'},
        {'id': 'trusted-peer', 'address': '192.0.2.44'},
      ]);
      final RowValue = find.byKey(const ValueKey('device-trusted-peer'));
      expect(
        find.descendant(of: RowValue, matching: find.text('设备已离线。')),
        findsOneWidget,
      );
      await Tap(
        Tester,
        find.descendant(of: RowValue, matching: find.byTooltip('关闭提示')),
      );
      expect(find.text('设备已离线。'), findsNothing);
      await HostValue.Stop(Tester);
    },
  );

  testWidgets(
    'host grants use the current generation, files use the offered id and stop at a session change',
    (Tester) async {
      final StateValue = Live({
        ...Session,
        'hosting': true,
        'clipSupported': true,
      });
      final HostValue = Host(StateValue);
      await HostValue.Start(Tester);
      expect(find.text('允许本次会话使用剪贴板'), findsNothing);
      expect(find.text('共享本机系统声音'), findsNothing);
      await Tap(Tester, find.text('文件传输'));
      await Tap(Tester, InDialog('发送文件'));
      expect(HostValue.Args('sendFile'), [
        {'generation': Session['generation']},
      ]);
      await HostValue.Push(Tester, {
        ...StateValue,
        'file': Transfer('incoming'),
      });
      await Tap(Tester, InDialog('拒绝文件'));
      await HostValue.Push(Tester, {
        ...StateValue,
        'file': Transfer('incoming', Id: 8589934600),
      });
      await Tap(Tester, InDialog('接收文件'));
      expect(HostValue.Args('receiveFile'), [
        {'generation': Session['generation'], 'id': 8589934599, 'allow': false},
        {'generation': Session['generation'], 'id': 8589934600, 'allow': true},
      ]);
      await HostValue.Push(Tester, {
        ...StateValue,
        'file': Transfer('receiving', Id: 8589934600),
      });
      expect(InDialog('4.0 KiB / 8.0 KiB'), findsOneWidget);
      await Tap(Tester, InDialog('取消传输'));
      expect(HostValue.Args('cancelFile'), [
        {'generation': Session['generation'], 'id': 8589934600},
      ]);
      await HostValue.Push(Tester, {
        ...StateValue,
        'generation': 4294967302,
        'hosting': false,
      });
      expect(InDialog('发送文件'), findsNothing);
      expect(InDialog('本次会话已结束或正在重新连接。'), findsOneWidget);
      await Tap(Tester, InDialog('关闭'));
      expect(find.text('允许本次会话使用剪贴板'), findsNothing);
      await HostValue.Stop(Tester);
    },
  );

  testWidgets(
    'native quality and files panels share a revision and apply only changed session fields',
    (Tester) async {
      final StateValue = Live({
        ...Session,
        'quality': {'width': 1280, 'height': 720, 'fps': 30},
        'sessionQuality': {
          'width': 3840,
          'height': 2160,
          'fps': 60,
          'codec': 'av1',
          'virtualDisplay': true,
        },
        'viewerWidth': 2560,
        'viewerHeight': 1440,
      });
      final HostValue = Host(StateValue);
      await HostValue.Start(Tester);
      final Request = {
        ...StateValue,
        'openPanel': 'quality',
        'openPanelRevision': 11,
      };
      await HostValue.Push(Tester, Request);
      expect(InDialog('会话画质'), findsOneWidget);
      expect(
        Tester.widget<TextField>(Field('宽度（像素）')).controller!.text,
        '3840',
      );
      await Tap(Tester, InDialog('高级参数'));
      await Tap(Tester, InDialog('使用本机屏幕尺寸'));
      expect(
        Tester.widget<TextField>(Field('宽度（像素）')).controller!.text,
        '2560',
      );
      expect(
        Tester.widget<TextField>(Field('高度（像素）')).controller!.text,
        '1440',
      );
      await HostValue.Push(Tester, Request);
      expect(HostValue.Args('localDialog'), [
        {'engaged': true},
      ]);
      await HostValue.Push(Tester, {
        ...StateValue,
        'openPanel': 'files',
        'openPanelRevision': 12,
      });
      await Tap(Tester, InDialog('应用到本次会话'));
      expect(HostValue.Args('quality'), [
        {'session': true, 'width': 2560, 'height': 1440},
      ]);
      expect(InDialog('会话文件传输'), findsOneWidget);
      expect(InDialog('发送文件'), findsOneWidget);
      await Tap(Tester, InDialog('关闭'));
      await HostValue.Push(Tester, {
        ...StateValue,
        'openPanel': 'files',
        'openPanelRevision': 12,
      });
      expect(find.byType(AlertDialog), findsNothing);
      await Tap(Tester, find.widgetWithText(ListTile, '设置'));
      expect(find.text('画质预设'), findsNothing);
      expect(find.text('默认画质'), findsNothing);
      expect(HostValue.Args('quality'), hasLength(1));
      await HostValue.Stop(Tester);
    },
  );

  testWidgets(
    'quality limits keep the draft for 8K, network ceiling and both codecs',
    (Tester) async {
      final StateValue = Live({
        ...Session,
        'sessionQuality': {
          'codec': 'av1',
          'width': 7680,
          'height': 4320,
          'fps': 120,
          'bitrateKbps': 180000,
          'maxKbps': 1000000,
        },
      });
      final HostValue = Host(StateValue);
      await HostValue.Start(Tester);
      await HostValue.Push(Tester, {
        ...StateValue,
        'openPanel': 'quality',
        'openPanelRevision': 1,
      });
      await Tap(Tester, find.byType(DropdownButton<int>));
      await Tap(Tester, find.text('自定义帧率').last);
      await Fill(Tester, '帧率（fps）', '240');
      await Tap(Tester, InDialog('应用到本次会话'));
      expect(InDialog('8K 画质最高支持 120 帧/秒，请降低帧率。'), findsOneWidget);
      await Fill(Tester, '帧率（fps）', '120');
      await Tap(Tester, InDialog('高级参数'));
      await Fill(Tester, '起始码率（Kbps）', '500001');
      await Tap(Tester, InDialog('应用到本次会话'));
      expect(InDialog('当前编码的起始码率范围为 500 至 500000 Kbps。'), findsOneWidget);
      await Fill(Tester, '起始码率（Kbps）', '500000');
      for (final Value in ['999', '1000001']) {
        await Fill(Tester, '网络上限（Kbps）', Value);
        await Tap(Tester, InDialog('应用到本次会话'));
        expect(InDialog('网络上限应在 1,000 至 1,000,000 Kbps 之间。'), findsOneWidget);
      }
      expect(HostValue.Args('quality'), isEmpty);
      await Fill(Tester, '网络上限（Kbps）', '1000000');
      await Tap(Tester, InDialog('应用到本次会话'));
      expect(HostValue.Args('quality'), [
        {'session': true, 'bitrateKbps': 500000},
      ]);
      await HostValue.Push(
        Tester,
        Live({...Session, 'openPanel': 'quality', 'openPanelRevision': 2}),
      );
      await Tap(Tester, InDialog('高级参数'));
      await Fill(Tester, '起始码率（Kbps）', '50001');
      await Tap(Tester, InDialog('应用到本次会话'));
      expect(InDialog('当前编码的起始码率范围为 500 至 50000 Kbps。'), findsOneWidget);
      await Tap(Tester, InDialog('取消'));
      expect(HostValue.Args('quality'), hasLength(1));
      await HostValue.Stop(Tester);
    },
  );

  testWidgets(
    'Windows accepts a 1000 Mbps target and clears a prior network ceiling',
    (Tester) async {
      final StateValue = Live({
        ...Session,
        'sessionQuality': {'bitrateKbps': 12000, 'maxKbps': 1000000},
      });
      final HostValue = Host(StateValue);
      await HostValue.Start(Tester);
      await HostValue.Push(Tester, {
        ...StateValue,
        'openPanel': 'quality',
        'openPanelRevision': 1,
      });
      await Fill(Tester, '码率目标（Mbps）', '1000.001');
      await Tap(Tester, InDialog('应用到本次会话'));
      expect(InDialog('码率目标应在 0.5 至 1000 Mbps 之间。'), findsOneWidget);
      expect(HostValue.Args('quality'), isEmpty);
      await Fill(Tester, '码率目标（Mbps）', '1000');
      await Tap(Tester, InDialog('高级参数'));
      await Tap(Tester, InDialog('限制网络速率'));
      expect(InDialog('不限速'), findsOneWidget);
      await Tap(Tester, InDialog('应用到本次会话'));
      expect(HostValue.Args('quality'), [
        {'session': true, 'bitrateKbps': 1000000, 'maxKbps': 0},
      ]);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'following the remote display fits the active codec without a codec change',
    (Tester) async {
      final StateValue = Live({
        ...Session,
        'sourceWidth': 2880,
        'sourceHeight': 1800,
        'qualityCodecs': ['h264', 'av1'],
        'sessionQuality': {
          'codec': 'h264',
          'width': 1920,
          'height': 1080,
          'fps': 60,
          'sizeMode': 'fixed',
        },
        'openPanel': 'quality',
        'openPanelRevision': 1,
      });
      final HostValue = Host(StateValue);
      await HostValue.Start(Tester);
      await Tap(Tester, InDialog('跟随远端屏幕'));
      expect(InDialog('画面尺寸上限 1728 × 1080'), findsOneWidget);
      await Tap(Tester, InDialog('应用到本次会话'));
      expect(HostValue.Args('quality'), [
        {
          'session': true,
          'generation': Session['generation'],
          'sizeMode': 'source',
          'width': 1728,
        },
      ]);
      await HostValue.Stop(Tester);
    },
  );

  testWidgets(
    'following the remote display selects a confirmed supported codec',
    (Tester) async {
      final HostValue = Host(
        Live({
          ...Session,
          'sourceWidth': 2880,
          'sourceHeight': 1800,
          'hostAv1': true,
          'qualityCodecs': ['h264', 'av1'],
          'sessionQuality': {
            'codec': 'h264',
            'width': 1920,
            'height': 1080,
            'fps': 60,
            'sizeMode': 'fixed',
          },
          'openPanel': 'quality',
          'openPanelRevision': 1,
        }),
      );
      await HostValue.Start(Tester);
      await Tap(Tester, InDialog('跟随远端屏幕'));
      expect(InDialog('画面尺寸上限 2880 × 1800'), findsOneWidget);
      await Tap(Tester, InDialog('应用到本次会话'));
      expect(HostValue.Args('quality'), [
        allOf(
          containsPair('codec', 'av1'),
          containsPair('sizeMode', 'source'),
          containsPair('width', 2880),
          containsPair('height', 1800),
        ),
      ]);
      await HostValue.Stop(Tester);
    },
  );

  testWidgets(
    'Windows offers a higher LAN bitrate and applies it only when selected',
    (Tester) async {
      final StateValue = Live({
        ...Session,
        'localQualityPath': true,
        'sourceWidth': 1920,
        'sourceHeight': 1080,
        'sessionQuality': {
          'width': 1920,
          'height': 1080,
          'fps': 60,
          'bitrateKbps': 26000,
        },
        'openPanel': 'quality',
        'openPanelRevision': 1,
      });
      final Fixture = Host(StateValue);
      await Fixture.Start(Tester);
      expect(Fixture.Args('quality'), isEmpty);
      await Tap(Tester, InDialog('局域网建议 20 Mbps'));
      expect(Fixture.Args('quality'), isEmpty);
      await Tap(Tester, InDialog('应用到本次会话'));
      expect(Fixture.Args('quality'), [
        {'session': true, 'bitrateKbps': 20000},
      ]);
      await Fixture.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'QHD selects a supported codec and shows the fitted size before submission',
    (Tester) async {
      final State = Live({
        ...Session,
        'sourceWidth': 2880,
        'sourceHeight': 1800,
        'sourceRefresh': 60,
        'hostAv1': true,
        'qualityCodecs': ['h264', 'av1'],
        'sessionQuality': {
          'codec': 'h264',
          'width': 1920,
          'height': 1080,
          'fps': 60,
          'sizeMode': 'fixed',
          'bitrateKbps': 12000,
          'adaptBitrate': true,
        },
        'openPanel': 'quality',
        'openPanelRevision': 1,
      });
      final Fixture = Host(State);
      await Fixture.Start(Tester);
      await Tap(Tester, InDialog('2K QHD'));
      expect(InDialog('预计 2304 × 1440 · AV1 · 60 帧/秒上限'), findsOneWidget);
      expect(Fixture.Args('quality'), isEmpty);
      expect(InDialog('切换到 AV1'), findsNothing);
      await Tap(Tester, InDialog('应用到本次会话'));
      expect(Fixture.Args('quality'), [
        {
          'session': true,
          'generation': Session['generation'],
          'codec': 'av1',
          'width': 2560,
          'height': 1440,
          'bitrateKbps': 21000,
        },
      ]);
      await Fixture.Stop(Tester);
    },
  );

  testWidgets(
    'a 144 Hz source rejects 240 fps and keeps the session draft editable',
    (Tester) async {
      final Fixture = Host(
        Live({
          ...Session,
          'sourceWidth': 2880,
          'sourceHeight': 1800,
          'sourceRefresh': 144,
          'hostAv1': true,
          'qualityCodecs': ['h264', 'av1'],
          'sessionQuality': {
            'codec': 'h264',
            'width': 1920,
            'height': 1080,
            'fps': 60,
            'sizeMode': 'fixed',
            'bitrateKbps': 12000,
          },
          'openPanel': 'quality',
          'openPanelRevision': 1,
        }),
      );
      await Fixture.Start(Tester);
      final Rates = find.byType(fluent.ComboBox<int>);
      final Options = Tester.widget<fluent.ComboBox<int>>(Rates).items!;
      expect(
        Options.singleWhere((Option) => Option.value == 240).enabled,
        isFalse,
      );
      expect(
        Options.singleWhere((Option) => Option.value == 120).enabled,
        isTrue,
      );
      await Tap(Tester, Rates);
      expect(find.text('240 帧/秒 · 远端仅 144 Hz'), findsOneWidget);
      await Tap(Tester, find.text('自定义帧率').last);
      await Fill(Tester, '帧率（fps）', '240');
      expect(InDialog('远端屏幕仅 144 Hz'), findsOneWidget);
      await Tap(Tester, InDialog('应用到本次会话'));
      expect(InDialog('会话画质'), findsOneWidget);
      expect(Fixture.Args('quality'), isEmpty);

      await Fill(Tester, '帧率（fps）', '120');
      expect(InDialog('预计 1728 × 1080 · AV1 · 120 帧/秒上限'), findsOneWidget);
      await Tap(Tester, InDialog('切换到 AV1'));
      await Tap(Tester, InDialog('应用到本次会话'));
      expect(Fixture.Args('quality'), [
        allOf(
          containsPair('session', true),
          containsPair('generation', Session['generation']),
          containsPair('codec', 'av1'),
          containsPair('fps', 120),
        ),
      ]);
      await Fixture.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'pair expiry, replay, cancellation and offline feedback retain the native explanation',
    (Tester) async {
      final HostValue = Host(Live());
      await HostValue.Start(Tester);
      for (final (Code, Message, Action) in [
        ('pairing-expired', '此码已超过标明的有效时间。', '输入新码'),
        ('pairing-replayed', '此码已经使用过，请对方生成新码。', '输入新码'),
        ('peer-offline', '对方已从自建服务离线。', '查看服务设置'),
        ('pairing-cancelled', '已取消配对请求。', null),
      ]) {
        await HostValue.Push(
          Tester,
          Live({'errorCode': Code, 'status': Message}),
        );
        final Notice = find.widgetWithText(InlineNotice, Message);
        expect(
          Tester.widget<InlineNotice>(Notice).Error,
          Code != 'pairing-cancelled',
        );
        if (Action != null)
          expect(
            find.descendant(of: Notice, matching: find.text(Action)),
            findsOneWidget,
          );
        await Tap(
          Tester,
          find.descendant(of: Notice, matching: find.byTooltip('关闭提示')),
        );
        expect(find.text(Message), findsNothing);
      }
      await HostValue.Stop(Tester);
    },
  );

  testWidgets(
    'permission, generation and error states follow a complete snapshot',
    (Tester) async {
      final HostValue = Host(
        Live({
          'active': true,
          'hosting': true,
          'phase': 'confirmation',
          'generation': 1,
          'approval': {
            'id': 91,
            'pairing': false,
            'name': '书房',
            'fingerprint': 'verified-fingerprint',
          },
        }),
      );
      await HostValue.Start(Tester);
      await Tap(Tester, find.text('核对证书'));
      expect(InDialog('verified-fingerprint'), findsOneWidget);
      await Tap(Tester, InDialog('关闭'));
      await Tap(Tester, find.text('允许本次远控'));
      expect(HostValue.Args('confirm'), [
        {'id': 91, 'allow': true},
      ]);
      await HostValue.Push(
        Tester,
        Live({...Session, 'hosting': true, 'clipSupported': false}),
      );
      expect(find.text('允许本次会话使用剪贴板'), findsNothing);
      await HostValue.Push(
        Tester,
        Live({'errorCode': 'network', 'status': 'TLS diagnostic detail'}),
      );
      expect(find.text('TLS diagnostic detail'), findsNothing);
      await Tap(Tester, find.byTooltip('关闭提示'));
      await Tap(Tester, find.widgetWithText(ListTile, '设置'));
      expect(find.text('允许使用本机虚拟显示器'), findsNothing);
      expect(find.text('允许远程调整实体屏分辨率与缩放'), findsNothing);
      await Tap(Tester, find.text('连接诊断'));
      expect(InDialog('TLS diagnostic detail'), findsOneWidget);
      await Tap(Tester, InDialog('关闭'));
      await HostValue.Stop(Tester);
    },
  );

  testWidgets(
    'Windows account and add actions are confined to the title bar and directory',
    (Tester) async {
      final Peer = (SnapshotValue()['devices'] as List<Snapshot>).single;
      final HostValue = Host(
        Live({
          'account': {'user': '', 'online': false},
          'devices': [
            {...Peer, 'nearby': true, 'trustedLanDirect': true},
          ],
        }),
      );
      await HostValue.Start(Tester, SizeValue: const Size(848, 584));
      expect(find.text('在线'), findsNothing);
      expect(find.bySemanticsLabel('刷新设备'), findsNothing);
      expect(find.text('添加设备'), findsNothing);
      await Tap(Tester, find.bySemanticsLabel('账号'));
      expect(InDialog('登录局域网账号'), findsOneWidget);
      await Tap(Tester, InDialog('取消'));
      await Tap(Tester, find.byKey(const ValueKey('all-devices')));
      expect(find.text('添加设备'), findsOneWidget);
      expect(find.byKey(const ValueKey('directory-search')), findsOneWidget);
      await Tap(Tester, find.text('添加设备'));
      expect(find.byKey(const ValueKey('pair-code')), findsOneWidget);
      await Tap(Tester, InDialog('取消'));
      await HostValue.Push(
        Tester,
        Live({
          ...Session,
          'account': {'user': '林', 'online': true},
        }),
      );
      expect(find.text('添加设备'), findsNothing);
      await Tap(Tester, find.bySemanticsLabel('账号'));
      await Tap(Tester, InDialog('退出登录'));
      expect(HostValue.Args('accountLogout'), hasLength(1));
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Windows wireless display receives a mobile extension independently of a desktop session',
    (Tester) async {
      final Peer = (SnapshotValue()['devices'] as List<Snapshot>).single;
      final Devices = [
        Peer,
        {...Peer, 'id': 'mobile', 'system': 'Android', 'name': '测试平板'},
      ];
      final HostValue = Host(Live({'devices': Devices}));
      await HostValue.Start(Tester, SizeValue: const Size(848, 584));
      expect(find.text('测试平板'), findsNothing);
      await Tap(Tester, find.bySemanticsLabel('无线副屏'));
      final Panel = find.byKey(const ValueKey('wireless-display-flyout'));
      expect(find.text('前往本机接收'), findsOneWidget);
      expect(find.text('测试平板'), findsOneWidget);
      expect(find.byKey(const ValueKey('device-cover-action')), findsOneWidget);
      expect(
        find.descendant(of: Panel, matching: find.text('书房工作站')),
        findsNothing,
      );
      expect(Tester.getRect(Panel).top, greaterThanOrEqualTo(44));
      expect(Tester.getRect(Panel).right, lessThanOrEqualTo(710));
      await Tap(Tester, find.text('其他设备'));
      expect(find.text('测试平板'), findsNothing);
      await Tap(Tester, find.text('其他设备'));
      await Tap(Tester, find.bySemanticsLabel('刷新移动设备'));
      expect(HostValue.Args('discover'), hasLength(1));
      await HostValue.Push(
        Tester,
        Live({'devices': Devices, 'accepting': true}),
      );
      await Tap(Tester, find.text('测试平板'));
      expect(find.textContaining('在「测试平板」打开'), findsOneWidget);
      await Tap(Tester, find.text('配对手机或平板'));
      expect(HostValue.Args('makeCode'), [
        {'public': false, 'durationSeconds': 120, 'reusable': false},
      ]);
      await HostValue.Push(Tester, Live(Session));
      expect(find.text('无线副屏已连接'), findsNothing);
      expect(find.text('配对手机或平板'), findsNothing);
      await HostValue.Push(
        Tester,
        Live({
          ...Session,
          'hosting': true,
          'wirelessDisplay': true,
          'session': '接收 · 测试平板',
        }),
      );
      expect(find.text('已扩展到移动设备'), findsOneWidget);
      await Tap(Tester, find.text('布局方向'));
      expect(HostValue.Args('displayLayout'), hasLength(1));
      expect(Panel, findsNothing);
      expect(find.byKey(const ValueKey('device-cover-action')), findsNothing);
      expect(HostValue.Args('openSessionDisplays'), isEmpty);
      expect(HostValue.Args('displayCreate'), isEmpty);
      expect(HostValue.Args('connect'), isEmpty);
      expect(Tester.takeException(), isNull);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Windows wireless flyout fits a small window and dismisses without changing the workspace',
    (Tester) async {
      final Peer = (SnapshotValue()['devices'] as List<Snapshot>).single;
      final Mobile = Live({
        'accepting': true,
        'devices': [
          Peer,
          for (var I = 0; I < 12; I++)
            {
              ...Peer,
              'name': '平板电脑 $I',
              'id': 'tablet-$I',
              'system': 'Android',
              'nearby': true,
            },
        ],
      });
      final HostValue = Host(Mobile);
      await HostValue.Start(Tester, SizeValue: const Size(500, 410));
      Tester.binding.platformDispatcher.textScaleFactorTestValue = 1.5;
      addTearDown(
        Tester.binding.platformDispatcher.clearTextScaleFactorTestValue,
      );
      final Panel = find.byKey(const ValueKey('wireless-display-flyout'));
      final Button = find.bySemanticsLabel('无线副屏');
      await Tap(Tester, Button);
      expect(Tester.getRect(Panel).bottom, lessThanOrEqualTo(410));
      expect(
        find.descendant(of: Panel, matching: find.text('平板电脑 11')),
        findsOneWidget,
      );
      await Tester.sendKeyEvent(LogicalKeyboardKey.escape);
      await Tester.pumpAndSettle();
      expect(Panel, findsNothing);
      await Tap(Tester, Button);
      await Tester.tapAt(const Offset(450, 320));
      await Tester.pumpAndSettle();
      expect(Panel, findsNothing);
      await Tap(Tester, Button);
      await Tap(Tester, find.text('配对手机或平板'));
      await HostValue.Push(Tester, {
        ...Mobile,
        'pairingCode': '12345678',
        'pairingSeconds': 90,
      });
      expect(find.text('12345678'), findsOneWidget);
      await HostValue.Push(Tester, {
        ...Mobile,
        'approval': {
          'id': 12,
          'pairing': true,
          'name': '平板电脑',
          'fingerprint': 'fixture',
        },
      });
      expect(Panel, findsNothing);
      expect(HostValue.Args('localDialog').last, {'engaged': false});
      expect(Tester.takeException(), isNull);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Windows directory keeps filtering and device actions reachable with large text',
    (Tester) async {
      final Device = (SnapshotValue()['devices'] as List<Snapshot>).single;
      final HostValue = Host(
        Live({
          'devices': [
            Device,
            {
              ...Device,
              'name': '开发电脑',
              'id': 'ubuntu',
              'system': 'Ubuntu Linux',
            },
            {
              ...Device,
              'name': '移动设备',
              'id': 'tablet',
              'system': 'Android',
              'phoneHost': true,
              'nearby': true,
              'account': true,
            },
          ],
        }),
      );
      await HostValue.Start(Tester, SizeValue: const Size(500, 410));
      addTearDown(
        Tester.binding.platformDispatcher.clearTextScaleFactorTestValue,
      );
      Tester.binding.platformDispatcher.textScaleFactorTestValue = 1.5;
      await Tester.pumpAndSettle();
      await Tap(Tester, find.bySemanticsLabel('全部设备'));
      await Tester.enterText(
        find.byKey(const ValueKey('directory-search')),
        'ubuntu',
      );
      await Tester.pumpAndSettle();
      expect(find.byKey(const ValueKey('directory-ubuntu')), findsOneWidget);
      expect(
        find.byKey(const ValueKey('directory-trusted-peer')),
        findsNothing,
      );
      await Tester.enterText(
        find.byKey(const ValueKey('directory-search')),
        'not-found',
      );
      await Tester.pumpAndSettle();
      await Tap(Tester, find.text('显示全部'));
      final Tablet = find.byKey(const ValueKey('directory-tablet'));
      await Tester.scrollUntilVisible(
        Tablet,
        96,
        scrollable: find
            .descendant(
              of: find.byKey(const ValueKey('workbench-directory')),
              matching: find.byType(Scrollable),
            )
            .first,
      );
      await Tester.pumpAndSettle();
      expect(Tablet, findsOneWidget);
      await Tap(
        Tester,
        find.descendant(of: Tablet, matching: find.text('移动设备')),
      );
      expect(
        Tester.widget<DeviceCenterpiecePane>(
          find.byType(DeviceCenterpiecePane),
        ).Device.Id,
        'tablet',
      );
      expect(Tester.takeException(), isNull);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Android cover switches between light and dark vector assets in place',
    (Tester) async {
      final Peer = (SnapshotValue()['devices'] as List<Snapshot>).single;
      final HostValue = Host(
        Live({
          'devices': [
            {
              ...Peer,
              'id': 'phone',
              'system': 'Android',
              'phoneHost': true,
              'nearby': true,
            },
          ],
        }),
      );
      const Channel = MethodChannel('lanremote/appearance');
      final Messenger = Tester.binding.defaultBinaryMessenger;
      Messenger.setMockMethodCallHandler(Channel, (Call) async {
        return Call.method == 'read' ? 'system' : null;
      });
      final Platform = Tester.binding.platformDispatcher;
      addTearDown(Platform.clearPlatformBrightnessTestValue);
      await HostValue.Start(Tester, SizeValue: const Size(848, 584));
      final Cover = find.byKey(const ValueKey('android-device-cover'));
      Future<void> CheckTheme(String Mode) async {
        final Picture = Tester.widget<SvgPicture>(Cover);
        final Asset = (Picture.bytesLoader as SvgAssetLoader).assetName;
        expect(Asset, 'assets/desktop/android-cover-$Mode.svg');
        expect(Picture.fit, BoxFit.cover);
        final Source = await rootBundle.loadString(Asset);
        expect(Source, contains('<path '));
        expect(Source, isNot(contains('<image')));
      }

      await CheckTheme('light');
      Platform.platformBrightnessTestValue = Brightness.dark;
      await Tester.pumpAndSettle();
      await CheckTheme('dark');
      Platform.platformBrightnessTestValue = Brightness.light;
      await Tester.pumpAndSettle();
      await CheckTheme('light');
      for (final (ThemeName, Mode) in [('深色', 'dark'), ('浅色', 'light')]) {
        await Tap(Tester, find.text('设置').hitTestable());
        await Tap(Tester, find.text(ThemeName).hitTestable());
        await Tap(Tester, find.byKey(const ValueKey('device-row-phone')));
        await CheckTheme(Mode);
      }
      expect(HostValue.Args('connect'), isEmpty);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Windows phone connection sits at the bottom center with the whole cover tappable',
    (Tester) async {
      final Peer = (SnapshotValue()['devices'] as List<Snapshot>).single;
      final HostValue = Host(
        Live({
          'devices': [
            {
              ...Peer,
              'id': 'phone',
              'system': 'Android',
              'phoneHost': true,
              'phoneReady': true,
              'name': 'OnePlus PHP110',
              'nearby': true,
            },
          ],
        }),
      );
      await HostValue.Start(Tester, SizeValue: const Size(848, 584));
      final Cover = find.byKey(const ValueKey('device-cover-action'));
      final Label = find.byKey(const ValueKey('cover-connect-label'));
      for (final SizeValue in [const Size(848, 584), const Size(500, 410)]) {
        Tester.view.physicalSize = SizeValue;
        await Tester.pumpAndSettle();
        final Box = Tester.getRect(Cover);
        final Hint = Tester.getRect(Label);
        expect(Hint.center.dx, closeTo(Box.center.dx, 0.5));
        expect(Box.bottom - Hint.bottom, closeTo(20, 0.5));
        expect(find.text('连接手机'), findsOneWidget);
        expect(Tester.widget(Label), isA<Row>());
        expect(
          find.byKey(const ValueKey('android-device-cover')),
          findsOneWidget,
        );
        expect(find.textContaining('真息屏引擎'), findsNothing);
        expect(find.text('重新激活'), findsNothing);
        await Tap(Tester, find.byKey(const ValueKey('phone-activation-menu')));
        expect(find.text('息屏已就绪'), findsOneWidget);
        expect(find.text('重新激活'), findsOneWidget);
        await Tester.sendKeyEvent(LogicalKeyboardKey.escape);
        await Tester.pumpAndSettle();
        expect(HostValue.Args('activatePhoneHost'), isEmpty);
        expect(HostValue.Args('connect'), isEmpty);
      }
      await Tester.tapAt(Tester.getTopLeft(Cover) + const Offset(20, 20));
      await Tester.pumpAndSettle();
      expect(HostValue.Args('connect'), [
        {'id': 'phone', 'phoneDisplayName': '一加 Ace 2V'},
      ]);
      expect(Tester.takeException(), isNull);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Windows cover activates across the image and keeps pairing and disabled states',
    (Tester) async {
      final HostValue = Host(Live());
      await HostValue.Start(Tester, SizeValue: const Size(848, 584));
      final Cover = find.byKey(const ValueKey('device-cover-action'));
      expect(find.bySemanticsLabel('进入桌面，书房工作站'), findsOneWidget);
      expect(find.byKey(const ValueKey('android-device-cover')), findsNothing);
      expect(find.byKey(const ValueKey('phone-activation-menu')), findsNothing);
      final Bounds = Tester.getRect(Cover);
      expect(Bounds.width, greaterThan(550));
      expect(Bounds.height, greaterThan(300));
      final Label = find.byKey(const ValueKey('cover-connect-label'));
      expect(Tester.widget(Label), isA<Row>());
      expect(Tester.getCenter(Label).dx, closeTo(Bounds.center.dx, 0.5));
      expect(Bounds.bottom - Tester.getRect(Label).bottom, closeTo(20, 0.5));
      await Tester.tapAt(Bounds.bottomRight - const Offset(24, 24));
      await Tester.pumpAndSettle();
      expect(HostValue.Args('connect'), [
        {'id': 'trusted-peer'},
      ]);

      final Peer = (SnapshotValue()['devices'] as List<Snapshot>).single;
      await HostValue.Push(
        Tester,
        Live({
          'devices': [
            {...Peer, 'trusted': false, 'nearby': true},
          ],
        }),
      );
      await Tester.tapAt(Tester.getCenter(Cover));
      await Tester.pumpAndSettle();
      expect(InDialog('配对 书房工作站'), findsOneWidget);
      await Tap(Tester, InDialog('取消'));
      await HostValue.Push(
        Tester,
        Live({
          'devices': [
            {
              ...Peer,
              'trusted': false,
              'account': true,
              'accountOnline': false,
            },
          ],
        }),
      );
      await Tester.tapAt(Tester.getCenter(Cover));
      await Tester.pumpAndSettle();
      expect(HostValue.Args('connect'), hasLength(1));
      expect(HostValue.Args('pair'), isEmpty);
      expect(find.byType(AlertDialog), findsNothing);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Windows cover supports keyboard activation without reaching the small caption',
    (Tester) async {
      final HostValue = Host(Live());
      await HostValue.Start(Tester, SizeValue: const Size(848, 584));
      final Cover = find.byKey(const ValueKey('device-cover-action'));
      final FocusTarget = find.descendant(
        of: Cover,
        matching: find.byType(FocusableActionDetector),
      );
      Tester.widget<FocusableActionDetector>(
        FocusTarget,
      ).focusNode!.requestFocus();
      await Tester.pumpAndSettle();
      await Tester.sendKeyEvent(LogicalKeyboardKey.enter);
      await Tester.pumpAndSettle();
      expect(HostValue.Args('connect'), [
        {'id': 'trusted-peer'},
      ]);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Windows file offers use the matching generation and never reconnect from the cover',
    (Tester) async {
      final HostValue = Host(Live({...Session, 'file': Transfer('incoming')}));
      await HostValue.Start(Tester, SizeValue: const Size(848, 584));
      final Pane = find.byKey(const ValueKey('selected-device-trusted-peer'));
      expect(find.byKey(const ValueKey('device-cover-action')), findsNothing);
      await Tester.tapAt(Tester.getCenter(Pane));
      await Tester.pumpAndSettle();
      expect(HostValue.Args('connect'), isEmpty);
      expect(HostValue.Args('disconnect'), isEmpty);
      expect(HostValue.Args('receiveFile'), isEmpty);
      expect(find.text('断开').hitTestable(), findsOneWidget);
      expect(find.text('管理本机接收'), findsNothing);
      await Tap(Tester, find.text('拒绝文件'));
      await HostValue.Push(
        Tester,
        Live({...Session, 'file': Transfer('incoming', Id: 8589934600)}),
      );
      Tester.view.physicalSize = const Size(500, 465);
      Tester.binding.platformDispatcher.textScaleFactorTestValue = 1.5;
      addTearDown(
        Tester.binding.platformDispatcher.clearTextScaleFactorTestValue,
      );
      await Tester.pumpAndSettle();
      await Tap(Tester, find.text('接收文件'));
      expect(HostValue.Args('receiveFile'), [
        {'generation': Session['generation'], 'id': 8589934599, 'allow': false},
        {'generation': Session['generation'], 'id': 8589934600, 'allow': true},
      ]);
      expect(Tester.takeException(), isNull);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Windows receive switch follows the service on resume and fails closed to edits when unavailable',
    (Tester) async {
      final HostValue = Host(Live({'accepting': true}));
      await HostValue.Start(Tester, SizeValue: const Size(848, 584));
      await Tap(Tester, find.byKey(const ValueKey(1)).hitTestable());
      final Toggle = find
          .descendant(
            of: find.byKey(const ValueKey('win-page-1')),
            matching: find.byType(fluent.ToggleSwitch),
          )
          .first;
      expect(Tester.widget<fluent.ToggleSwitch>(Toggle).checked, isTrue);
      // 0903149 逐一覆盖三轮离开和恢复期间服务开关的全部状态序列。
      for (var Mask = 0; Mask < 8; ++Mask) {
        for (var Bit = 0; Bit < 3; ++Bit) {
          final Reads = HostValue.Reads;
          final Enabled = Mask & (1 << Bit) != 0;
          Tester.binding.handleAppLifecycleStateChanged(
            AppLifecycleState.inactive,
          );
          HostValue.StateValue = Live({'accepting': Enabled});
          Tester.binding.handleAppLifecycleStateChanged(
            AppLifecycleState.resumed,
          );
          await Tester.pumpAndSettle();
          expect(HostValue.Reads, greaterThan(Reads));
          expect(Tester.widget<fluent.ToggleSwitch>(Toggle).checked, Enabled);
        }
      }
      expect(HostValue.Args('accept'), isEmpty);
      await Tap(Tester, Toggle);
      expect(HostValue.Args('accept'), [
        {'enabled': false, 'interface': '192.0.2.10'},
      ]);
      await HostValue.Push(Tester, Live({'accepting': false}));
      expect(Tester.widget<fluent.ToggleSwitch>(Toggle).checked, isFalse);
      await Tap(Tester, Toggle);
      expect(HostValue.Args('accept').last, {
        'enabled': true,
        'interface': '192.0.2.10',
      });
      await HostValue.Push(Tester, Live({'receiverStateAvailable': false}));
      expect(find.textContaining('暂时无法确认接收状态'), findsOneWidget);
      expect(find.byType(fluent.ToggleSwitch).hitTestable(), findsNothing);
      await HostValue.Push(
        Tester,
        Live({'accepting': true, 'canManageReceiver': false}),
      );
      expect(find.textContaining('已开启 · 当前 Windows 账户'), findsOneWidget);
      expect(find.byType(fluent.ToggleSwitch).hitTestable(), findsNothing);
      await HostValue.Push(Tester, Live({'accepting': true}));
      expect(Tester.widget<fluent.ToggleSwitch>(Toggle).checked, isTrue);
      expect(HostValue.Args('accept'), hasLength(2));
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Windows keeps local receiver details off remote devices and retains sidebar navigation',
    (Tester) async {
      final HostValue = Host(Live());
      await HostValue.Start(Tester, SizeValue: const Size(848, 584));
      expect(find.text('本机 · 测试工作站'), findsNothing);
      expect(find.text('管理本机接收'), findsNothing);
      await Tap(Tester, find.byKey(const ValueKey(1)).hitTestable());
      expect(find.text('允许远控').hitTestable(), findsOneWidget);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Windows shows real byte progress for both directions on the device page',
    (Tester) async {
      final HostValue = Host(Live({...Session, 'file': Transfer('incoming')}));
      await HostValue.Start(Tester, SizeValue: const Size(848, 584));
      expect(find.textContaining('接收时选择保存位置'), findsNothing);
      expect(find.text('50%'), findsNothing);
      expect(
        Tester.widget<Text>(find.text('笔记.txt')).style?.fontWeight,
        FontWeight.w400,
      );
      expect(HostValue.Args('receiveFile'), isEmpty);
      await HostValue.Push(
        Tester,
        Live({...Session, 'file': Transfer('receiving')}),
      );
      expect(find.text('4.0 KiB / 8.0 KiB'), findsOneWidget);
      expect(find.text('50%').hitTestable(), findsOneWidget);
      expect(
        Tester.widget<LinearProgressIndicator>(
          find.byType(LinearProgressIndicator),
        ).value,
        0.5,
      );
      expect(find.text('接收文件'), findsNothing);
      expect(find.text('正在远控'), findsOneWidget);
      expect(find.text('管理本机接收'), findsNothing);
      await HostValue.Push(
        Tester,
        Live({
          ...Session,
          'file': {...Transfer('sending', Id: 8589934601), 'completed': 6144},
        }),
      );
      expect(find.text('75%'), findsOneWidget);
      expect(find.text('6.0 KiB / 8.0 KiB'), findsOneWidget);
      await Tap(Tester, find.text('取消传输'));
      expect(HostValue.Args('cancelFile'), [
        {'generation': Session['generation'], 'id': 8589934601},
      ]);
      await HostValue.Push(
        Tester,
        Live({...Session, 'file': Transfer('cancelled')}),
      );
      expect(find.text('75%'), findsNothing);
      expect(find.text('传输已取消'), findsOneWidget);
      await HostValue.Push(Tester, Live(Session));
      expect(find.byType(LinearProgressIndicator), findsNothing);
      expect(find.text('笔记.txt'), findsNothing);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Windows groups active session actions and restores connect on disconnect',
    (Tester) async {
      final HostValue = Host(Live(Session));
      await HostValue.Start(Tester, SizeValue: const Size(848, 584));
      expect(find.text('远控会话中'), findsNothing);
      expect(find.text('正在远控'), findsOneWidget);
      final Peer = (SnapshotValue()['devices'] as List<Snapshot>).single;
      await HostValue.Push(
        Tester,
        Live({
          ...Session,
          'devices': [
            Peer,
            {...Peer, 'id': 'another-peer'},
          ],
        }),
      );
      expect(find.text('正在远控 · 书房工作站'), findsOneWidget);
      expect(find.text('断开').hitTestable(), findsOneWidget);
      await HostValue.Push(Tester, Live(Session));
      expect(find.text('进入桌面'), findsNothing);
      final Files = find.text('文件传输').hitTestable();
      final Disconnect = find.text('断开').hitTestable();
      expect(
        Tester.getCenter(Files).dy,
        closeTo(Tester.getCenter(Disconnect).dy, 2),
      );
      await Tap(Tester, Files);
      expect(InDialog('会话文件传输'), findsOneWidget);
      await Tap(Tester, InDialog('关闭'));
      await HostValue.Push(
        Tester,
        Live({...Session, 'hosting': true, 'file': Transfer('incoming')}),
      );
      expect(find.text('正在被远控'), findsOneWidget);
      expect(find.text('接收文件').hitTestable(), findsOneWidget);
      expect(find.text('拒绝文件').hitTestable(), findsOneWidget);
      await Tap(Tester, Disconnect);
      expect(HostValue.Args('disconnect'), hasLength(1));
      await HostValue.Push(Tester, Live());
      expect(find.text('正在被远控'), findsNothing);
      expect(
        find.byKey(const ValueKey('device-cover-action')).hitTestable(),
        findsOneWidget,
      );
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Windows login separates local and service accounts and preserves registration fields',
    (Tester) async {
      final StateValue = Live({
        'account': {'user': '', 'online': false},
      });
      final HostValue = Host(StateValue);
      await HostValue.Start(Tester, SizeValue: const Size(848, 584));
      await Tap(Tester, find.text('设置').hitTestable());
      expect(find.text('局域网账号'), findsNothing);
      expect(find.text('登录'), findsNothing);
      expect(find.text('文件传输限速'), findsNothing);
      await Tap(Tester, find.bySemanticsLabel('账号'));
      expect(InDialog('登录局域网账号'), findsOneWidget);
      expect(find.text('使用邀请码注册'), findsNothing);
      final Password = find.byKey(const Key('account-password'));
      expect(Tester.widget<TextField>(Password).obscureText, isTrue);
      await Tap(Tester, find.byTooltip('显示密码'));
      expect(Tester.widget<TextField>(Password).obscureText, isFalse);
      await Tap(Tester, InDialog('取消'));
      await HostValue.Push(Tester, {
        ...StateValue,
        'hub': {'enabled': true},
      });
      await Tap(Tester, find.bySemanticsLabel('账号'));
      expect(InDialog('登录服务账号'), findsOneWidget);
      expect(Tester.widget<TextField>(Password).obscureText, isTrue);
      await Tester.enterText(find.byKey(const Key('account-user')), 'test');
      await Tester.enterText(Password, 'sample-input');
      await Tap(Tester, find.text('使用邀请码注册'));
      await Tap(Tester, InDialog('注册并登录'));
      expect(find.text('请填写注册邀请码。'), findsOneWidget);
      expect(HostValue.Args('accountLogin'), isEmpty);
      await Tester.enterText(
        find.byKey(const Key('account-invite')),
        'example',
      );
      await Tap(Tester, InDialog('注册并登录'));
      expect(HostValue.Args('accountLogin'), [
        {'user': 'test', 'password': 'sample-input', 'invite': 'example'},
      ]);
      await HostValue.Stop(Tester);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );
}
