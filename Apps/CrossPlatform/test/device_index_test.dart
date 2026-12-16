import 'dart:math';

import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/device_directory.dart';
import 'package:lanremote_workspace/mobile/device_index.dart';
import 'package:lanremote_workspace/mobile/mobile_pairing.dart';
import 'package:lanremote_workspace/workspace.dart';

void main() {
  test('设备按状态分组与逐项搜索相同，查询后更新状态和备注仍保序', () {
    final Rng = Random(0x4c524752);
    final Directory = DeviceDirectory();
    addTearDown(Directory.Dispose);
    final Peers = <PairedDevice>[];
    const States = ['在线', '离线', '未确认能力，请核对接收端版本', '未授权', '主机拒绝请求', '身份核验未通过'];
    const Queries = [
      '',
      '  ',
      'Node',
      '10.0.0.',
      '机房',
      ' aA ',
      '能力',
      '离线',
      '检测中',
      'mac',
      'XY',
      'none',
    ];
    for (var Step = 0; Step < 256; ++Step) {
      final Id = Rng.nextInt(51).toString();
      if (Step % 3 == 0)
        Peers.add(PairedDevice('Node $Step', '10.0.0.$Id', 1, Id));
      Directory.Status[Id] = States[Rng.nextInt(States.length)];
      Directory.Labels[Id] = DeviceLabels(
        Project: 'p${Step % 5}',
        Location: Step.isOdd ? '机房' : 'xy',
        Owner: Step.isEven ? 'Aa' : 'bb',
        MacAddress: 'mac-$Step',
      );
      final Query = Queries[Step % Queries.length];
      for (final Compact in [true, false]) {
        final Groups = Directory.Groups(Peers, Query, Grouped: Compact);
        final Expected = <String, List<PairedDevice>>{};
        for (final Peer in Peers) {
          final Labels = Directory.For(Peer);
          final State = Directory.DisplayStatus(Peer.Fingerprint);
          if ([
            Peer.Name,
            Peer.Address,
            Labels.Project,
            Labels.Location,
            Labels.Owner,
            Labels.MacAddress,
            State,
          ].any(
            (Field) => Field.toLowerCase().contains(Query.trim().toLowerCase()),
          )) {
            final Key = !Compact || State == '在线' ? State : '其他';
            (Expected[Key] ??= []).add(Peer);
          }
        }
        expect(Groups, Expected);
      }
    }
  });

  test('桌面设备首次和重复搜索保留字段间空格、大小写与型号', () {
    for (var I = 0; I < 128; ++I) {
      final Device = RemoteDevice({
        'id': '$I',
        'name': 'WorkStation $I',
        'system': I.isEven ? 'Linux' : 'Windows',
        'address': '10.1.0.$I',
        'phoneModel': 'XY-$I',
        'trusted': false,
        'nearby': true,
        'hub': false,
        'pinned': false,
        'direct': false,
        'lastConnected': 0,
      });
      final Index =
          '${Device.Name} ${Device.Address} ${Device.System} ${Device.PhoneModel}';
      for (final Query in [
        '',
        'xy',
        'Win',
        ' $I 10.',
        'XY-$I',
        '不存在',
        'WORKSTATION',
      ]) {
        expect(
          Device.MatchesSearch(Query),
          Index.toLowerCase().contains(Query.toLowerCase()),
        );
      }
    }
  });

  test('e0547b1 更新后仍命中首条设备，指纹和端点的比较规则保持独立', () {
    final Rng = Random(0x4c523532);
    PairedDevice Sample() => PairedDevice(
      'fixture',
      Rng.nextBool() ? ' NODE-${Rng.nextInt(4)} ' : 'node-${Rng.nextInt(4)}',
      Rng.nextInt(3),
      '${Rng.nextBool() ? "a" : "A"}${Rng.nextInt(8)}',
      HasLan: Rng.nextBool(),
    );

    for (final Size in [0, 1, 15, 16, 17, 63, 64, 65, 256]) {
      final Oracle = List.generate(Size, (_) => Sample());
      final Original = List.of(Oracle);
      final Lookup = DeviceIndex(Original);
      for (var I = 0; I < 500; ++I) {
        final Next = Sample();
        if (Size > 0) {
          final Row = Rng.nextInt(Size);
          Lookup[Row] = Oracle[Row] = Next;
          expect(Lookup[Row], same(Next));
        }
        final Query = I.isEven ? Sample() : Next;
        expect(
          Lookup.ByFingerprint(Query.Fingerprint),
          Oracle.indexWhere((D) => D.Fingerprint == Query.Fingerprint),
        );
        if (I > 50) {
          expect(
            Lookup.ByEndpoint(Query.LanEndpointKey),
            Oracle.indexWhere((D) => D.LanEndpointKey == Query.LanEndpointKey),
          );
        }
      }
      expect(Lookup.ToList(), orderedEquals(Oracle));
      if (Size > 0) expect(Original, isNot(orderedEquals(Oracle)));
    }
  });
}
