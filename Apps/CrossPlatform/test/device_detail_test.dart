import 'dart:async';

import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/coloros_style.dart';
import 'package:lanremote_workspace/mobile/device_detail_page.dart';
import 'package:lanremote_workspace/mobile/device_directory.dart';
import 'package:lanremote_workspace/mobile/mobile_pairing.dart';
import 'package:material_ui/material_ui.dart';

void main() {
  Widget Page(
    String Id, {
    Future<HostHardwareInfo?> Function()? Read,
    ValueNotifier<int>? Revision,
    String Function()? Status,
    bool Online = true,
  }) => MaterialApp(
    theme: BuildColorOsTheme(Brightness.light),
    home: Material(
      child: DeviceDetailPage(
        Embedded: true,
        Peer: PairedDevice('device-$Id', '192.0.2.1', 45861, Id),
        Labels: const DeviceLabels(Owner: 'team'),
        Online: Online,
        ReadOnline: () => Online,
        ReadStatus: Status,
        StatusRevision: Revision,
        OnRefreshSpecs: Read,
        OnOpenMode: (_) {},
        OnWake: () async {},
        OnEditLabels: () async => null,
        OnRemove: () async => false,
      ),
    ),
  );

  testWidgets('only the active visit can publish delayed device specs', (
    Tester,
  ) async {
    Tester.view.devicePixelRatio = 1;
    Tester.view.physicalSize = const Size(430, 940);
    addTearDown(Tester.view.resetDevicePixelRatio);
    addTearDown(Tester.view.resetPhysicalSize);
    for (final First in [0, 1, 2]) {
      for (final Delta in [1, 2]) {
        final Calls = List.generate(3, (_) => Completer<HostHardwareInfo?>());
        for (var I = 0; I < 3; I++) {
          final Id = (I == 1 ? 'b' : 'a') * 64;
          final Call = Calls[I];
          await Tester.pumpWidget(Page(Id, Read: () => Call.future));
          await Tester.pump();
        }
        var Complete = false;
        for (var I = 0; I < 3; I++) {
          final Index = (First + I * Delta) % 3;
          if (Index == 1) {
            Calls[Index].completeError(StateError('retired'));
          } else {
            Calls[Index].complete(HostHardwareInfo(Os: 'result-$Index'));
          }
          Complete |= Index == 2;
          await Tester.pump();
          expect(find.text('result-0'), findsNothing);
          expect(
            find.text('result-2'),
            Complete ? findsOneWidget : findsNothing,
          );
          expect(
            find.byType(CircularProgressIndicator),
            Complete ? findsNothing : findsOneWidget,
          );
        }
        await Tester.pumpWidget(const SizedBox.shrink());
        expect(Tester.takeException(), isNull);
      }
    }
  });

  testWidgets('unrelated status changes preserve the current device header', (
    Tester,
  ) async {
    Tester.view.devicePixelRatio = 1;
    Tester.view.physicalSize = const Size(430, 940);
    addTearDown(Tester.view.resetDevicePixelRatio);
    addTearDown(Tester.view.resetPhysicalSize);
    final Revision = ValueNotifier<int>(0);
    var Status = 'unchanged';
    await Tester.pumpWidget(
      Page('short', Status: () => Status, Revision: Revision, Online: false),
    );
    await Tester.pumpAndSettle();
    final Label = find.text('device-short');
    final Header = Tester.widget<Text>(Label);
    for (var I = 0; I < 32; I++) {
      Revision.value++;
      await Tester.pump();
      expect(Tester.widget<Text>(Label), same(Header));
    }
    Status = 'new status';
    Revision.value++;
    await Tester.pump();
    expect(find.text('new status'), findsOneWidget);
    await Tester.tap(find.text('更多设备信息'));
    await Tester.pumpAndSettle();
    expect(find.text('short'), findsOneWidget);
    expect(find.text('设备在线后自动同步硬件规格'), findsOneWidget);
    expect(find.text('team'), findsOneWidget);
    await Tester.pumpWidget(const SizedBox.shrink());
    Revision.value++;
    Revision.dispose();
    expect(Tester.takeException(), isNull);
  });
}
