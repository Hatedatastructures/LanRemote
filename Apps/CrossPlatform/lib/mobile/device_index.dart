import 'dart:collection';

import 'mobile_pairing.dart';

/// 一批主机更新的工作副本。重复键始终匹配当前列表中最靠前的设备。
class DeviceIndex {
  DeviceIndex(List<PairedDevice> Devices) : _Items = List.of(Devices);

  final List<PairedDevice> _Items;
  // 小列表保留直接比较，避免建立两套索引的开销。
  static const _IndexThreshold = 64;
  late final _Fingerprints = _Positions(_Items, (D) => D.Fingerprint);
  late final _Endpoints = _Positions(_Items, (D) => D.LanEndpointKey);

  int ByFingerprint(String Value) => _Items.length < _IndexThreshold
      ? _Items.indexWhere((D) => D.Fingerprint == Value)
      : _Fingerprints.First(Value);
  int ByEndpoint(String Value) => _Items.length < _IndexThreshold
      ? _Items.indexWhere((D) => D.LanEndpointKey == Value)
      : _Endpoints.First(Value);

  PairedDevice operator [](int Index) => _Items[Index];

  void operator []=(int Index, PairedDevice Next) {
    final Old = _Items[Index];
    if (_Items.length >= _IndexThreshold) {
      _Fingerprints.Replace(Index, Old, Next);
      _Endpoints.Replace(Index, Old, Next);
    }
    _Items[Index] = Next;
  }

  List<PairedDevice> ToList() => List.of(_Items);
}

/// 首次查询才建索引，避免在仅匹配指纹时计算所有地址。
class _Positions {
  _Positions(this._Items, this._Key);

  final List<PairedDevice> _Items;
  final String Function(PairedDevice) _Key;
  final _Rows = <String, SplayTreeSet<int>>{};

  void _Add(String Key, int Row) =>
      (_Rows[Key] ??= SplayTreeSet<int>()).add(Row);

  int First(String Value) {
    if (_Rows.isEmpty) {
      for (var I = 0; I < _Items.length; ++I) {
        _Add(_Key(_Items[I]), I);
      }
    }
    return _Rows[Value]?.first ?? -1;
  }

  void Replace(int Index, PairedDevice Old, PairedDevice Next) {
    if (_Rows.isEmpty) return;
    final Before = _Key(Old);
    final After = _Key(Next);
    if (Before == After) return;
    final Rows = _Rows[Before]!..remove(Index);
    if (Rows.isEmpty) _Rows.remove(Before);
    _Add(After, Index);
  }
}
