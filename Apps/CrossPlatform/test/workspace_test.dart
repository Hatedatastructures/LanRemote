import 'package:flutter/foundation.dart'
    show debugDefaultTargetPlatformOverride;
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/main.dart';
import 'package:lanremote_workspace/workspace.dart';
import 'package:material_ui/material_ui.dart';

import 'workspace_fixture.dart';

void main() {
  final Binding = TestWidgetsFlutterBinding.ensureInitialized();
  final Messenger = Binding.defaultBinaryMessenger;

  tearDown(() => Messenger.setMockMethodCallHandler(Workspace.Channel, null));

  testWidgets('search and connect send a stable device identity', (
    Tester,
  ) async {
    final Calls = <MethodCall>[];
    Messenger.setMockMethodCallHandler(Workspace.Channel, (Call) async {
      if (Call.method == 'snapshot') return SnapshotValue();
      Calls.add(Call);
      return null;
    });
    Tester.view.physicalSize = const Size(1120, 720);
    Tester.view.devicePixelRatio = 1;
    addTearDown(Tester.view.resetPhysicalSize);
    addTearDown(Tester.view.resetDevicePixelRatio);
    await Tester.pumpWidget(const LanRemoteApp());
    await Tester.pumpAndSettle();
    await Tester.enterText(find.byType(TextField), '198.51.100');
    await Tester.pumpAndSettle();
    expect(find.text('没有匹配的设备'), findsOneWidget);
    await Tester.enterText(find.byType(TextField), '192.0.2.11');
    await Tester.pumpAndSettle();
    expect(find.widgetWithText(ListTile, '书房工作站'), findsOneWidget);
    await Tester.tap(find.text('连接').hitTestable());
    await Tester.pumpAndSettle();
    expect(Calls.single.method, 'connect');
    expect(Calls.single.arguments, {'id': 'trusted-peer'});
    await Tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets('narrow navigation keeps listening and pairing together', (
    Tester,
  ) async {
    var Accepting = false;
    Messenger.setMockMethodCallHandler(Workspace.Channel, (Call) async {
      if (Call.method == 'snapshot') return SnapshotValue(Accepting: Accepting);
      expect(Call.method, 'accept');
      expect(Call.arguments, {'enabled': true, 'interface': '192.0.2.10'});
      Accepting = true;
      return null;
    });
    Tester.view.physicalSize = const Size(500, 640);
    Tester.view.devicePixelRatio = 1;
    addTearDown(Tester.view.resetPhysicalSize);
    addTearDown(Tester.view.resetDevicePixelRatio);
    await Tester.pumpWidget(const LanRemoteApp());
    await Tester.pumpAndSettle();
    await Tester.tap(
      find.descendant(
        of: find.byType(NavigationBar),
        matching: find.text('本机接收'),
      ),
    );
    await Tester.pumpAndSettle();
    final CodeButton = find.widgetWithText(FilledButton, '生成添加码');
    expect(Tester.widget<FilledButton>(CodeButton).onPressed, isNull);
    expect(find.text('允许远控').hitTestable(), findsOneWidget);
    expect(find.text('生成添加码').hitTestable(), findsOneWidget);
    final SemanticsValue = Tester.ensureSemantics();
    expect(find.bySemanticsLabel('生成添加码'), findsOneWidget);
    SemanticsValue.dispose();
    await Tester.tap(find.widgetWithText(SwitchListTile, '允许远控'));
    await Tester.pumpAndSettle();
    expect(Tester.widget<FilledButton>(CodeButton).onPressed, isNotNull);
    expect(find.text('接收已开启').hitTestable(), findsOneWidget);
    await Tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets('portable reception can open the installed receiver manager', (
    Tester,
  ) async {
    final Calls = <MethodCall>[];
    Messenger.setMockMethodCallHandler(Workspace.Channel, (Call) async {
      if (Call.method == 'snapshot') {
        return {...SnapshotValue(), 'installedReceiverAvailable': true};
      }
      Calls.add(Call);
      return null;
    });
    Tester.view.physicalSize = const Size(500, 720);
    Tester.view.devicePixelRatio = 1;
    addTearDown(Tester.view.resetPhysicalSize);
    addTearDown(Tester.view.resetDevicePixelRatio);
    await Tester.pumpWidget(const LanRemoteApp());
    await Tester.pumpAndSettle();
    await Tester.tap(
      find.descendant(
        of: find.byType(NavigationBar),
        matching: find.text('本机接收'),
      ),
    );
    await Tester.pumpAndSettle();
    expect(Calls, isEmpty);
    expect(find.text('允许远控').hitTestable(), findsOneWidget);
    await Tester.tap(find.text('打开安装版接收管理').hitTestable());
    await Tester.pumpAndSettle();
    expect(Calls.single.method, 'openInstalledReceiver');
    await Tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets('receiver management stays reachable when the profile fails', (
    Tester,
  ) async {
    var Opened = false;
    Messenger.setMockMethodCallHandler(Workspace.Channel, (Call) async {
      if (Call.method == 'snapshot') {
        throw PlatformException(
          code: 'invalidOperation',
          message: 'Windows 无法解密当前账户的 LanRemote 本地数据。',
          details: {'installedReceiverAvailable': true},
        );
      }
      expect(Call.method, 'openInstalledReceiver');
      Opened = true;
      return null;
    });
    Tester.view.physicalSize = const Size(500, 720);
    Tester.view.devicePixelRatio = 1;
    addTearDown(Tester.view.resetPhysicalSize);
    addTearDown(Tester.view.resetDevicePixelRatio);
    await Tester.pumpWidget(const LanRemoteApp());
    await Tester.pumpAndSettle();
    await Tester.tap(
      find.descendant(
        of: find.byType(NavigationBar),
        matching: find.text('本机接收'),
      ),
    );
    await Tester.pumpAndSettle();
    await Tester.tap(find.text('打开被控端管理').hitTestable());
    await Tester.pumpAndSettle();
    expect(Opened, isTrue);
    expect(find.text('Windows 无法解密当前账户的 LanRemote 本地数据。'), findsOneWidget);
    await Tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets('installed receiver offers only the available pairing route', (
    Tester,
  ) async {
    var Accepting = false;
    var RelayOnline = false;
    final Calls = <MethodCall>[];
    Messenger.setMockMethodCallHandler(Workspace.Channel, (Call) async {
      if (Call.method == 'snapshot') {
        final Snapshot = SnapshotValue(Accepting: Accepting);
        return {
          ...Snapshot,
          'lanPairingRestricted': true,
          'hub': {
            ...Snapshot['hub'] as Map<String, Object?>,
            'enabled': true,
            'online': RelayOnline,
          },
        };
      }
      if (Call.method == 'accept') {
        Accepting = true;
        return null;
      }
      Calls.add(Call);
      return null;
    });
    Tester.view.physicalSize = const Size(980, 620);
    Tester.view.devicePixelRatio = 1;
    addTearDown(Tester.view.resetPhysicalSize);
    addTearDown(Tester.view.resetDevicePixelRatio);
    await Tester.pumpWidget(const LanRemoteApp(ReceiverOnly: true));
    await Tester.pumpAndSettle();
    expect(find.text('开启接收后可生成添加码。'), findsOneWidget);
    expect(find.text('设置中继'), findsNothing);
    await Tester.tap(find.widgetWithText(SwitchListTile, '允许远控'));
    await Tester.pumpAndSettle();
    expect(find.text('生成添加码'), findsNothing);
    expect(find.text('生成局域网添加码'), findsNothing);
    expect(find.text('设置中继'), findsOneWidget);

    await Tester.pumpWidget(const SizedBox.shrink());
    RelayOnline = true;
    await Tester.pumpWidget(const LanRemoteApp(ReceiverOnly: true));
    await Tester.pumpAndSettle();
    final CodeButton = find.widgetWithText(FilledButton, '生成添加码');
    expect(CodeButton, findsOneWidget);
    expect(find.text('生成公网添加码'), findsNothing);
    expect(find.text('生成局域网添加码'), findsNothing);
    await Tester.tap(CodeButton);
    await Tester.pumpAndSettle();
    expect(Calls.single.method, 'makeCode');
    expect(Calls.single.arguments, {'public': true});
    await Tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets(
    'installed receiver keeps saved relay and exposes single receive toggle',
    (Tester) async {
      final Calls = <MethodCall>[];
      var Unattended = true;
      Messenger.setMockMethodCallHandler(Workspace.Channel, (Call) async {
        if (Call.method == 'snapshot') {
          return {
            ...SnapshotValue(),
            'supportsUnattendedAccess': true,
            'unattendedAccessEnabled': Unattended,
            'trustedLanDirectEnabled': Unattended,
            'hub': {
              'enabled': true,
              'online': true,
              'address': '192.0.2.12',
              'port': 443,
              'pin': List.filled(64, '1').join(),
            },
          };
        }
        if (Call.method == 'unattendedAccess') {
          Unattended = (Call.arguments as Map)['enabled'] == true;
        }
        Calls.add(Call);
        return null;
      });
      Tester.view.physicalSize = const Size(980, 900);
      Tester.view.devicePixelRatio = 1;
      addTearDown(Tester.view.resetPhysicalSize);
      addTearDown(Tester.view.resetDevicePixelRatio);
      await Tester.pumpWidget(const LanRemoteApp(ReceiverOnly: true));
      await Tester.pumpAndSettle();

      expect(find.text('免确认连接'), findsNothing);
      expect(find.text('允许局域网直连'), findsNothing);
      expect(find.text('允许控制 Windows 安全桌面'), findsNothing);
      expect(find.widgetWithText(ListTile, '书房工作站'), findsOneWidget);
      await Tester.tap(find.widgetWithText(SwitchListTile, '允许远控'));
      await Tester.pumpAndSettle();
      expect(Calls.last.method, 'accept');
      expect((Calls.last.arguments as Map)['enabled'], isTrue);

      await Tester.tap(find.text('中继设置'));
      await Tester.pumpAndSettle();
      expect(find.text('已保存的服务 · 192.0.2.12:443'), findsOneWidget);
      expect(find.text('服务连接码'), findsNothing);
      await Tester.tap(find.text('更换中继'));
      await Tester.pumpAndSettle();
      expect(find.text('服务连接码'), findsOneWidget);
      await Tester.tap(find.text('取消').last);
      await Tester.pumpAndSettle();
      await Tester.tap(find.text('返回主窗口'));
      await Tester.pumpAndSettle();
      expect(Calls.last.method, 'closeInstalledReceiver');
      await Tester.pumpWidget(const SizedBox.shrink());
    },
  );

  testWidgets('Linux submits LR1 and omits unsupported actions', (
    Tester,
  ) async {
    final Calls = <MethodCall>[];
    Messenger.setMockMethodCallHandler(Workspace.Channel, (Call) async {
      if (Call.method == 'snapshot') {
        return {
          ...SnapshotValue(),
          'devices': <Object>[],
          'supportsHosting': false,
          'supportsHub': false,
          'supportsDevicePreferences': false,
        };
      }
      Calls.add(Call);
      return null;
    });
    Tester.view.physicalSize = const Size(500, 640);
    Tester.view.devicePixelRatio = 1;
    addTearDown(Tester.view.resetPhysicalSize);
    addTearDown(Tester.view.resetDevicePixelRatio);
    await Tester.pumpWidget(const LanRemoteApp());
    await Tester.pumpAndSettle();
    expect(find.text('本机接收'), findsNothing);
    expect(find.text('让别人连接这台电脑'), findsNothing);
    await Tester.tap(find.text('设置'));
    await Tester.pumpAndSettle();
    expect(find.text('自建服务'), findsNothing);
    await Tester.tap(
      find.descendant(
        of: find.byType(NavigationBar),
        matching: find.text('我的设备'),
      ),
    );
    await Tester.pumpAndSettle();
    await Tester.tap(find.text('添加设备'));
    await Tester.pumpAndSettle();
    expect(find.text('异地'), findsNothing);
    await Tester.enterText(
      find.byKey(const ValueKey('pair-code')),
      'LR2:example',
    );
    await Tester.tap(find.text('核对设备'));
    await Tester.pumpAndSettle();
    expect(find.text('请在被控机的「本机接收」生成局域网添加码。'), findsOneWidget);
    expect(Calls.map((Call) => Call.method), ['localDialog']);
    final Digest = '19' * 32;
    final Code = 'LR1:192.0.2.10:45862:$Digest:$Digest';
    await Tester.enterText(find.byKey(const ValueKey('pair-code')), ' $Code ');
    await Tester.tap(find.text('核对设备'));
    await Tester.pumpAndSettle();
    expect(find.byType(AlertDialog), findsNothing);
    final Pair = Calls.singleWhere((Call) => Call.method == 'pair');
    expect(Pair.arguments, {'code': Code});
    await Tester.pumpWidget(const SizedBox.shrink());
  }, variant: const TargetPlatformVariant({TargetPlatform.linux}));

  testWidgets('Windows keeps navigation and window actions in one frame', (
    Tester,
  ) async {
    debugDefaultTargetPlatformOverride = TargetPlatform.windows;
    addTearDown(() => debugDefaultTargetPlatformOverride = null);
    const Chrome = MethodChannel('lanremote/window_chrome');
    final NativeCalls = <MethodCall>[];
    Messenger.setMockMethodCallHandler(Chrome, (Call) async {
      NativeCalls.add(Call);
      if (Call.method == 'layout') return <Object?>[true, false, 0, 0];
      return null;
    });
    addTearDown(() => Messenger.setMockMethodCallHandler(Chrome, null));
    Messenger.setMockMethodCallHandler(Workspace.Channel, (Call) async {
      if (Call.method == 'snapshot') return SnapshotValue();
      return null;
    });
    Tester.view.physicalSize = const Size(848, 584);
    Tester.view.devicePixelRatio = 1;
    addTearDown(Tester.view.resetPhysicalSize);
    addTearDown(Tester.view.resetDevicePixelRatio);
    await Tester.pumpWidget(const LanRemoteApp());
    await Tester.pumpAndSettle();
    expect(find.text('LanRemote'), findsOneWidget);
    expect(find.byType(NavigationBar), findsNothing);
    final Selected = find.byKey(const ValueKey('selected-device-trusted-peer'));
    expect(Selected.hitTestable(), findsOneWidget);
    expect(find.text('添加设备'), findsNothing);
    expect(find.byTooltip('收起侧栏'), findsNothing);
    expect(NativeCalls.first.arguments, [44, 46, 0, 96]);
    expect(find.byTooltip('最大化'), findsNothing);
    expect(find.byTooltip('还原'), findsNothing);
    expect(Tester.getCenter(find.byTooltip('最小化')), const Offset(779, 22));
    expect(Tester.getCenter(find.byTooltip('关闭窗口')), const Offset(825, 22));
    expect(Tester.getCenter(find.bySemanticsLabel('账号')).dx, 720);
    expect(Tester.getCenter(find.bySemanticsLabel('无线副屏')).dx, 680);
    expect(find.bySemanticsLabel('刷新设备'), findsNothing);
    await Tester.tap(find.byTooltip('最小化'));
    expect(NativeCalls.last.method, 'minimize');
    await Tester.tap(find.byTooltip('关闭窗口'));
    expect(NativeCalls.last.method, 'close');

    Tester.view.devicePixelRatio = 2;
    Tester.view.physicalSize = const Size(1000, 820);
    Tester.binding.platformDispatcher.platformBrightnessTestValue =
        Brightness.dark;
    addTearDown(
      Tester.binding.platformDispatcher.clearPlatformBrightnessTestValue,
    );
    await Tester.pumpAndSettle();
    expect(
      Theme.of(Tester.element(find.byType(Scaffold))).brightness,
      Brightness.dark,
    );
    expect(NativeCalls.where((C) => C.method == 'layout').last.arguments, [
      44,
      46,
      0,
      96,
    ]);
    expect(find.text('接收已关闭'), findsNothing);
    await Tester.tap(find.byKey(const ValueKey(1)).hitTestable());
    await Tester.pumpAndSettle();
    expect(find.text('允许远控').hitTestable(), findsOneWidget);
    expect(find.text('生成添加码').hitTestable(), findsOneWidget);
    expect(Tester.takeException(), isNull);
    await Tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets('Windows device detail connects to the selected peer', (
    Tester,
  ) async {
    debugDefaultTargetPlatformOverride = TargetPlatform.windows;
    addTearDown(() => debugDefaultTargetPlatformOverride = null);
    final Calls = <MethodCall>[];
    final Snapshot = SnapshotValue();
    final First = (Snapshot['devices'] as List<Map<String, Object?>>).single;
    Snapshot['devices'] = [
      First,
      {...First, 'id': 'studio-peer', 'name': '工作室电脑', 'address': '192.0.2.21'},
    ];
    Messenger.setMockMethodCallHandler(Workspace.Channel, (Call) async {
      if (Call.method == 'snapshot') return Snapshot;
      Calls.add(Call);
      return null;
    });
    Tester.view.physicalSize = const Size(1024, 660);
    Tester.view.devicePixelRatio = 1;
    addTearDown(Tester.view.resetPhysicalSize);
    addTearDown(Tester.view.resetDevicePixelRatio);
    await Tester.pumpWidget(const LanRemoteApp());
    await Tester.pumpAndSettle();

    await Tester.tap(find.byKey(const ValueKey('device-row-studio-peer')));
    await Tester.pumpAndSettle();
    expect(find.byType(TextField), findsNothing);
    expect(
      find.byKey(const ValueKey('selected-device-studio-peer')),
      findsOneWidget,
    );
    await Tester.tap(find.byKey(const ValueKey('all-devices')));
    await Tester.pumpAndSettle();
    expect(find.byKey(const ValueKey('directory-studio-peer')), findsOneWidget);
    await Tester.tap(find.byKey(const ValueKey('directory-studio-peer')));
    await Tester.pumpAndSettle();
    final Cover = find.byKey(const ValueKey('device-cover-action'));
    await Tester.tapAt(Tester.getTopLeft(Cover) + const Offset(18, 18));
    await Tester.pumpAndSettle();
    expect(Calls.single.method, 'connect');
    expect(Calls.single.arguments, {'id': 'studio-peer'});
    expect(Tester.takeException(), isNull);
    await Tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets('Windows first run can paste and copy a pairing code', (
    Tester,
  ) async {
    debugDefaultTargetPlatformOverride = TargetPlatform.windows;
    addTearDown(() => debugDefaultTargetPlatformOverride = null);
    const Code = 'LR1:192.0.2.10:test-code';
    String? Copied;
    Messenger.setMockMethodCallHandler(SystemChannels.platform, (Call) async {
      if (Call.method == 'Clipboard.getData') return {'text': Code};
      if (Call.method == 'Clipboard.setData') Copied = Call.arguments['text'];
      return null;
    });
    addTearDown(
      () => Messenger.setMockMethodCallHandler(SystemChannels.platform, null),
    );
    Messenger.setMockMethodCallHandler(Workspace.Channel, (Call) async {
      if (Call.method == 'snapshot') {
        return {
          ...SnapshotValue(Accepting: true),
          'devices': [],
          'pairingCode': Code,
          'pairingSeconds': 90,
        };
      }
      return null;
    });
    Tester.view.physicalSize = const Size(500, 465);
    Tester.view.devicePixelRatio = 1;
    addTearDown(Tester.view.resetPhysicalSize);
    addTearDown(Tester.view.resetDevicePixelRatio);
    await Tester.pumpWidget(const LanRemoteApp());
    await Tester.pumpAndSettle();
    await Tester.tap(find.text('添加设备'));
    await Tester.pumpAndSettle();
    await Tester.tap(find.byTooltip('粘贴添加码'));
    await Tester.pumpAndSettle();
    expect(
      Tester.widget<TextField>(
        find.byKey(const ValueKey('pair-code')),
      ).controller?.text,
      Code,
    );
    await Tester.tap(find.text('取消'));
    await Tester.pumpAndSettle();
    final Receive = find.byKey(const ValueKey(1)).hitTestable();
    expect(Receive, findsOneWidget);
    await Tester.tap(Receive);
    await Tester.pumpAndSettle();
    final Copy = find.text('复制添加码');
    await Tester.ensureVisible(Copy);
    await Tester.tap(Copy);
    await Tester.pumpAndSettle();
    expect(Copied, Code);
    expect(find.text('已复制'), findsOneWidget);
    expect(Tester.takeException(), isNull);
    await Tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets('Windows sends a numeric code through its saved relay', (
    Tester,
  ) async {
    debugDefaultTargetPlatformOverride = TargetPlatform.windows;
    addTearDown(() => debugDefaultTargetPlatformOverride = null);
    final Calls = <MethodCall>[];
    Messenger.setMockMethodCallHandler(Workspace.Channel, (Call) async {
      if (Call.method == 'snapshot') {
        return {
          ...SnapshotValue(),
          'devices': [],
          'hub': {'enabled': true, 'online': true},
        };
      }
      Calls.add(Call);
      return null;
    });
    Tester.view.physicalSize = const Size(900, 640);
    Tester.view.devicePixelRatio = 1;
    addTearDown(Tester.view.resetPhysicalSize);
    addTearDown(Tester.view.resetDevicePixelRatio);
    await Tester.pumpWidget(const LanRemoteApp());
    await Tester.pumpAndSettle();
    await Tester.tap(find.text('添加设备'));
    await Tester.pumpAndSettle();
    await Tester.enterText(find.byKey(const ValueKey('pair-code')), '04271836');
    await Tester.pumpAndSettle();
    expect(find.text('配置自建服务'), findsNothing);
    await Tester.tap(find.text('核对设备'));
    await Tester.pumpAndSettle();
    expect(Calls.singleWhere((Call) => Call.method == 'pair').arguments, {
      'code': '04271836',
    });
    await Tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets('Windows appearance persists and updates native surfaces', (
    Tester,
  ) async {
    debugDefaultTargetPlatformOverride = TargetPlatform.windows;
    addTearDown(() => debugDefaultTargetPlatformOverride = null);
    const Channel = MethodChannel('lanremote/appearance');
    var Stored = 'dark';
    final Applied = <bool>[];
    Messenger.setMockMethodCallHandler(Channel, (Call) async {
      switch (Call.method) {
        case 'read':
          return Stored;
        case 'write':
          Stored = Call.arguments as String;
        case 'apply':
          Applied.add(Call.arguments as bool);
      }
      return null;
    });
    addTearDown(() => Messenger.setMockMethodCallHandler(Channel, null));
    Messenger.setMockMethodCallHandler(Workspace.Channel, (Call) async {
      if (Call.method == 'snapshot') return SnapshotValue();
      return null;
    });
    Tester.view.physicalSize = const Size(980, 620);
    Tester.view.devicePixelRatio = 1;
    addTearDown(Tester.view.resetPhysicalSize);
    addTearDown(Tester.view.resetDevicePixelRatio);

    Brightness BrightnessValue() =>
        Theme.of(Tester.element(find.byType(Scaffold))).brightness;
    await Tester.pumpWidget(const LanRemoteApp());
    await Tester.pumpAndSettle();
    expect(BrightnessValue(), Brightness.dark);
    expect(Applied.last, isTrue);
    await Tester.tap(find.text('设置'));
    await Tester.pumpAndSettle();
    await Tester.tap(find.text('浅色'));
    await Tester.pumpAndSettle();
    expect(Stored, 'light');
    expect(BrightnessValue(), Brightness.light);
    expect(Applied.last, isFalse);
    await Tester.pumpWidget(const SizedBox.shrink());
    await Tester.pumpWidget(const LanRemoteApp());
    await Tester.pumpAndSettle();
    expect(BrightnessValue(), Brightness.light);
    await Tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets(
    'Windows Fluent 2 workbench filters devices in rail and directory',
    (Tester) async {
      debugDefaultTargetPlatformOverride = TargetPlatform.windows;
      addTearDown(() => debugDefaultTargetPlatformOverride = null);
      final Snapshot = SnapshotValue();
      final First = (Snapshot['devices'] as List<Map<String, Object?>>).single;
      Snapshot['devices'] = [
        {...First, 'pinned': true, 'nearby': true},
        {
          ...First,
          'id': 'offline-peer',
          'name': '卧室备用机',
          'address': '192.0.2.33',
          'nearby': false,
          'pinned': false,
        },
      ];
      Messenger.setMockMethodCallHandler(Workspace.Channel, (Call) async {
        if (Call.method == 'snapshot') return Snapshot;
        return null;
      });
      Tester.view.physicalSize = const Size(1120, 720);
      Tester.view.devicePixelRatio = 1;
      addTearDown(Tester.view.resetPhysicalSize);
      addTearDown(Tester.view.resetDevicePixelRatio);
      await Tester.pumpWidget(const LanRemoteApp());
      await Tester.pumpAndSettle();

      // Rail lists all devices directly without a redundant search box.
      expect(find.byType(TextField), findsNothing);
      expect(
        find.byKey(const ValueKey('device-row-offline-peer')),
        findsOneWidget,
      );
      expect(
        find.byKey(const ValueKey('device-row-trusted-peer')),
        findsOneWidget,
      );

      // Directory filter pills filter online / pinned devices.
      await Tester.tap(find.byKey(const ValueKey('all-devices')));
      await Tester.pumpAndSettle();
      expect(find.text('书房工作站'), findsWidgets);
      expect(find.text('卧室备用机'), findsWidgets);
      await Tester.tap(find.text('置顶'));
      await Tester.pumpAndSettle();
      expect(
        find.byKey(const ValueKey('directory-trusted-peer')),
        findsOneWidget,
      );
      expect(
        find.byKey(const ValueKey('directory-offline-peer')),
        findsNothing,
      );
      await Tester.tap(find.text('全部 2'));
      await Tester.pumpAndSettle();
      await Tester.enterText(
        find.byKey(const ValueKey('directory-search')),
        '192.0.2.33',
      );
      await Tester.pumpAndSettle();
      expect(
        find.byKey(const ValueKey('directory-trusted-peer')),
        findsNothing,
      );
      expect(
        find.byKey(const ValueKey('directory-offline-peer')),
        findsOneWidget,
      );
      await Tester.tap(find.bySemanticsLabel('清空搜索'));
      await Tester.pumpAndSettle();
      expect(
        find.byKey(const ValueKey('directory-trusted-peer')),
        findsOneWidget,
      );
      expect(Tester.takeException(), isNull);
      await Tester.pumpWidget(const SizedBox.shrink());
    },
  );

  testWidgets(
    'Windows hides mobile controllers from desktop list and shows OS icons',
    (Tester) async {
      debugDefaultTargetPlatformOverride = TargetPlatform.windows;
      addTearDown(() => debugDefaultTargetPlatformOverride = null);
      final Snapshot = SnapshotValue();
      final Base = (Snapshot['devices'] as List<Map<String, Object?>>).single;
      Snapshot['devices'] = [
        {
          ...Base,
          'id': 'mobile-peer',
          'name': 'LanRemote Mobile',
          'system': 'Windows',
          'nearby': false,
        },
        {
          ...Base,
          'id': 'win-peer',
          'name': 'WANG-PC',
          'system': 'Windows',
          'nearby': true,
        },
        {
          ...Base,
          'id': 'mac-peer',
          'name': 'MacBook Pro',
          'system': 'macOS',
          'nearby': true,
        },
        {
          ...Base,
          'id': 'linux-peer',
          'name': 'Ubuntu Server',
          'system': 'Linux',
          'nearby': false,
        },
      ];
      Messenger.setMockMethodCallHandler(Workspace.Channel, (Call) async {
        if (Call.method == 'snapshot') return Snapshot;
        return null;
      });
      Tester.view.physicalSize = const Size(1120, 720);
      Tester.view.devicePixelRatio = 1;
      addTearDown(Tester.view.resetPhysicalSize);
      addTearDown(Tester.view.resetDevicePixelRatio);
      await Tester.pumpWidget(const LanRemoteApp());
      await Tester.pumpAndSettle();

      // Mobile controller is hidden from My Devices rail & centerpiece.
      expect(
        find.byKey(const ValueKey('device-row-mobile-peer')),
        findsNothing,
      );
      expect(find.text('LanRemote Mobile'), findsNothing);
      expect(find.byKey(const ValueKey('device-row-win-peer')), findsOneWidget);
      expect(find.byKey(const ValueKey('device-row-mac-peer')), findsOneWidget);
      expect(
        find.byKey(const ValueKey('device-row-linux-peer')),
        findsOneWidget,
      );
      expect(
        find.byKey(const ValueKey('selected-device-win-peer')),
        findsOneWidget,
      );

      // Mobile controller remains manageable under Receive page.
      await Tester.tap(find.byKey(const ValueKey(1)).hitTestable());
      await Tester.pumpAndSettle();
      expect(find.text('已授权移动主控'), findsOneWidget);
      expect(find.text('LanRemote Mobile'), findsOneWidget);
      expect(Tester.takeException(), isNull);
      await Tester.pumpWidget(const SizedBox.shrink());
    },
  );
}
