import 'dart:convert';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:material_ui/material_ui.dart';
import 'package:local_auth_platform_interface/local_auth_platform_interface.dart';
import 'package:lanremote_workspace/mobile/mobile_home.dart';
import 'package:lanremote_workspace/mobile/security_gate.dart';
import 'package:lanremote_workspace/mobile/settings_page.dart';
import 'package:lanremote_workspace/mobile/phone_host/phone_host_page.dart';
import 'package:lanremote_workspace/mobile/coloros_style.dart';
import 'package:lanremote_workspace/mobile/mobile_pairing.dart';
import 'package:lanremote_workspace/mobile/relay.dart';
import 'package:lanremote_workspace/mobile/terminal_projects.dart';

class _Auth extends LocalAuthPlatform {
  bool Allowed = false;
  @override
  Future<bool> isDeviceSupported() async => true;
  @override
  Future<bool> authenticate({
    required String localizedReason,
    required Iterable<AuthMessages> authMessages,
    AuthenticationOptions options = const AuthenticationOptions(),
  }) async => Allowed;
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  final Store = <String, String>{};
  const Channel = MethodChannel('lanremote/mobile_store');
  setUp(() {
    Store.clear();
    final Peers = [
      for (int I = 0; I < 30; I++)
        PairedDevice(
          '构建机',
          '192.168.3.${I + 1}',
          45861,
          I.toRadixString(16).padLeft(64, '0'),
        ),
    ];
    Store['identity'] = jsonEncode({
      'certificate': 'fixture',
      'key': 'fixture',
    });
    Store['devices'] = jsonEncode(Peers.map((P) => P.ToJson()).toList());
    Store['directory'] = jsonEncode({
      for (int I = 0; I < Peers.length; I++)
        Peers[I].Fingerprint: {
          'project': '项目${I % 3}',
          'location': '机房',
          'owner': '负责人编号${I.toString().padLeft(2, '0')}',
          'seen': 0,
        },
    });
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(Channel, (Call) async {
          final Key = Call.arguments['key'] as String;
          if (Call.method == 'read') return Store[Key];
          if (Call.method == 'write') {
            Store[Key] = Call.arguments['value'];
            return null;
          }
          throw MissingPluginException();
        });
  });
  tearDown(
    () => TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(Channel, null),
  );

  testWidgets(
    'filter thirty devices by owner and retain a terminal list across width changes',
    (Tester) async {
      Tester.view.devicePixelRatio = 1;
      Tester.view.physicalSize = const Size(400, 800);
      addTearDown(Tester.view.resetPhysicalSize);
      addTearDown(Tester.view.resetDevicePixelRatio);
      await Tester.pumpWidget(
        MaterialApp(
          home: MobileHome(LockedOnLeave: false, ToggleLock: () async => null),
        ),
      );
      await Tester.pumpAndSettle();
      await Tester.enterText(find.byType(TextField).first, '负责人编号29');
      await Tester.pumpAndSettle();
      expect(find.text('构建机'), findsOneWidget);
      for (final Window in [const Size(1180, 800), const Size(844, 390)]) {
        Tester.view.physicalSize = Window;
        await Tester.pumpAndSettle();
        expect(Tester.takeException(), isNull);
        expect(find.text('负责人编号29'), findsOneWidget);
        expect(find.text('构建机'), findsOneWidget);
      }
      await Tester.tap(find.text('构建机'));
      await Tester.pumpAndSettle();
      expect(find.text('终端'), findsNothing);
      await Tester.tap(find.text('工具'));
      await Tester.pumpAndSettle();
      await Tester.tap(find.text('终端'));
      await Tester.pumpAndSettle();
      expect(find.text('新建交互终端'), findsOneWidget);
      Tester.view.physicalSize = const Size(1100, 700);
      await Tester.pumpAndSettle();
      expect(find.text('我的设备'), findsOneWidget);
      expect(find.text('新建交互终端'), findsOneWidget);
      Tester.view.physicalSize = const Size(390, 780);
      await Tester.pumpAndSettle();
      expect(find.text('新建交互终端'), findsOneWidget);
      expect(Store['recent'], isNull, reason: '打开会话列表不代表已成功连接终端');
    },
  );

  testWidgets(
    'no recent fallback, duplicate names require an explicit choice',
    (Tester) async {
      Tester.view.devicePixelRatio = 1;
      Tester.view.physicalSize = const Size(390, 844);
      addTearDown(Tester.view.resetPhysicalSize);
      addTearDown(Tester.view.resetDevicePixelRatio);
      await Tester.pumpWidget(
        MaterialApp(
          home: MobileHome(LockedOnLeave: false, ToggleLock: () async => null),
        ),
      );
      await Tester.pumpAndSettle();
      await Tester.tap(find.text('远程协助').last);
      await Tester.pumpAndSettle();
      expect(
        Tester.widget<TextButton>(
          find.widgetWithText(TextButton, '最近连接'),
        ).onPressed,
        isNull,
      );
      await Tester.enterText(find.byType(TextField).first, '构建机');
      await Tester.pumpAndSettle();
      await Tester.tap(find.text('开始远控'));
      await Tester.pumpAndSettle();
      expect(find.text('选择要连接的电脑'), findsOneWidget);
      expect(find.textContaining('192.168.3.1:'), findsOneWidget);
      expect(find.textContaining('192.168.3.2:'), findsOneWidget);
      expect(Store['recent'], isNull);
    },
  );

  testWidgets(
    'small, wide, split and tablet layouts tolerate large text and IME',
    (Tester) async {
      Tester.view.devicePixelRatio = 1;
      addTearDown(Tester.view.resetPhysicalSize);
      addTearDown(Tester.view.resetDevicePixelRatio);
      addTearDown(Tester.view.resetViewInsets);
      for (final SizeValue in const [
        Size(320, 680),
        Size(390, 844),
        Size(844, 390),
        Size(600, 960),
        Size(800, 1180),
        Size(1180, 800),
        Size(536, 620),
        Size(840, 460),
      ]) {
        Tester.view.physicalSize = SizeValue;
        await Tester.pumpWidget(
          MaterialApp(
            builder: (Context, Child) => MediaQuery(
              data: MediaQuery.of(Context).copyWith(
                textScaler: const TextScaler.linear(1.6),
                disableAnimations: true,
              ),
              child: Child!,
            ),
            home: MobileHome(
              LockedOnLeave: false,
              ToggleLock: () async => null,
            ),
          ),
        );
        await Tester.pumpAndSettle();
        expect(Tester.takeException(), isNull, reason: '$SizeValue');
        Tester.view.viewInsets = FakeViewPadding(
          bottom: SizeValue.height * .48,
        );
        await Tester.pumpAndSettle();
        expect(Tester.takeException(), isNull, reason: '$SizeValue IME');
        Tester.view.resetViewInsets();
      }
    },
  );

  testWidgets(
    'cold notification resolves exact transfer without opening a remote session',
    (Tester) async {
      Store['tasks'] = jsonEncode([
        for (final Id in ['one', 'two'])
          {
            'id': Id,
            'kind': 'Transfer',
            'name': '电脑',
            'title': '任务 $Id',
            'detail': '已接收',
          },
      ]);
      const Notifications = MethodChannel('lanremote/notifications');
      final Messenger =
          TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
      Messenger.setMockMethodCallHandler(
        Notifications,
        (Call) async => Call.method == 'consumePendingLink'
            ? 'lanremote://transfer/two'
            : null,
      );
      addTearDown(
        () => Messenger.setMockMethodCallHandler(Notifications, null),
      );
      await Tester.pumpWidget(
        MaterialApp(
          home: MobileHome(LockedOnLeave: false, ToggleLock: () async => null),
        ),
      );
      await Tester.pumpAndSettle();
      expect(find.text('任务详情'), findsOneWidget);
      expect(find.text('任务 two'), findsOneWidget);
      expect(find.text('任务 one'), findsNothing);
      expect(Store['recent'], isNull);
    },
  );

  for (final SizeValue in const [Size(1152, 720), Size(720, 1152)]) {
    testWidgets(
      'tablet switches directly from phone host settings at $SizeValue',
      (Tester) async {
        final Wide = SizeValue.width > SizeValue.height;
        Tester.view.devicePixelRatio = 1;
        Tester.view.physicalSize = SizeValue;
        addTearDown(Tester.view.reset);
        await Tester.pumpWidget(
          MaterialApp(
            theme: BuildColorOsTheme(Brightness.dark),
            home: MobileHome(
              LockedOnLeave: false,
              ToggleLock: () async => null,
            ),
          ),
        );
        await Tester.pumpAndSettle();
        Finder Tab(String Label) => find.descendant(
          of: Tester.view.physicalSize.width >= 840
              ? find.byType(ColorOsTabletRail)
              : find.byType(LiquidGlassTabBar),
          matching: find.text(Label),
        );
        Future<void> Select(String Label) async {
          await Tester.tap(Tab(Label));
          await Tester.pumpAndSettle();
          expect(Tester.takeException(), isNull);
        }

        Future<void> OpenHost() async {
          await Select('我的');
          if (!Wide) {
            await Tester.tap(find.text('设置'));
            await Tester.pumpAndSettle();
          }
          // The Android-only tile is hidden on desktop test runners.
          final Settings = Tester.widget<MobileSettingsPage>(
            find.byType(MobileSettingsPage),
          );
          Settings.OnOpenPhoneHost();
          await Tester.pumpAndSettle();
          expect(find.byType(PhoneHostPage), findsOneWidget);
        }

        final First = Tester.getCenter(Tab('我的设备'));
        final Last = Tester.getCenter(Tab('我的'));
        expect((Last - First).distance, greaterThan(Wide ? 190 : 250));
        await OpenHost();
        await Select('我的设备');
        expect(find.byType(PhoneHostPage, skipOffstage: false), findsNothing);
        expect(find.text('可控设备'), findsOneWidget);
        await OpenHost();
        await Select('远程协助');
        expect(find.text('开始远控'), findsOneWidget);
        expect(find.byType(PhoneHostPage, skipOffstage: false), findsNothing);
        await OpenHost();
        await Tester.binding.handlePopRoute();
        await Tester.pumpAndSettle();
        expect(find.byType(PhoneHostPage), findsNothing);
        expect(find.byType(MobileSettingsPage), findsOneWidget);
        await Select('我的设备');
        expect(find.text('可控设备'), findsOneWidget);
        await OpenHost();
        Tester.view.physicalSize = SizeValue.flipped;
        await Tester.pumpAndSettle();
        expect(find.byType(PhoneHostPage), findsOneWidget);
        await Select('我的设备');
        expect(find.byType(PhoneHostPage, skipOffstage: false), findsNothing);
        expect(find.text('可控设备'), findsOneWidget);
      },
    );
  }

  testWidgets(
    'locked device directory stays closed when system verification is cancelled',
    (Tester) async {
      Store['lock'] = 'on';
      final Original = LocalAuthPlatform.instance, Auth = _Auth();
      LocalAuthPlatform.instance = Auth;
      addTearDown(() => LocalAuthPlatform.instance = Original);
      await Tester.pumpWidget(const MaterialApp(home: MobileSecurityGate()));
      await Tester.pumpAndSettle();
      expect(find.byType(MobileHome), findsNothing);
      await Tester.tap(find.text('解锁设备与会话'));
      await Tester.pumpAndSettle();
      expect(find.byType(MobileHome), findsNothing);
      Auth.Allowed = true;
      await Tester.tap(find.text('解锁设备与会话'));
      await Tester.pumpAndSettle();
      expect(find.byType(MobileHome), findsOneWidget);
    },
  );

  test(
    'matching fingerprints merge routes and distinct identities keep separate records',
    () {
      final Id = 'ab' * 32;
      const Profile = RelayProfile('127.0.0.1', 9000, 'fixture');
      final Lan = PairedDevice('局域网', '192.168.3.9', 45861, Id);
      final Relay = PairedDevice('中继', '127.0.0.1', 45861, Id, Relay: Profile);
      final Both = Relay.Merge(Lan);
      expect(Both.HasLan, isTrue);
      expect(Both.Address, Lan.Address);
      expect(Both.Relay, Profile);
      expect(
        PairedDevice(
          '新身份',
          '127.0.0.1',
          45861,
          'cd' * 32,
          Relay: Profile,
        ).Merge(Lan).HasLan,
        isFalse,
      );
      expect(
        TerminalProject.FromJson({
          'name': '开发',
          'directory': '/tmp',
          'commands': {'检查': 'pwd'},
        }).Commands['检查'],
        'pwd',
      );
    },
  );
}
