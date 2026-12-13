import 'dart:async';

import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/main.dart' as Application;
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
  testWidgets('extension results apply to the reported size and refresh only', (
    Tester,
  ) async {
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
  });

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
      expect(find.text('管理本机接收').hitTestable(), findsOneWidget);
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
      expect(find.text('连接桌面').hitTestable(), findsOneWidget);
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
        'fileLimitKbps': 0,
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
}
