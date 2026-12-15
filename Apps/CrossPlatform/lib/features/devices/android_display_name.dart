/// 旧 Android 发现包只有品牌和型号，按完整型号匹配，避免把备注或近似型号改错。
/// 机型对照来源见 Docs/PhoneControl.md。
const _OnePlusModels = {
  'PHP110': 'Ace 2V',
  'PJA110': 'Ace 2 Pro',
  'PJD110': '12',
  'CPH2573': '12',
  'CPH2581': '12',
  'CPH2583': '12',
  'PJE110': 'Ace 3',
  'PJF110': 'Ace 3V',
  'PJX110': 'Ace 3 Pro',
  'PJZ110': '13',
  'CPH2649': '13',
  'CPH2653': '13',
  'CPH2655': '13',
  'PKG110': 'Ace 5',
  'PKR110': 'Ace 5 Pro',
  'PKX110': '13T',
  'PLK110': '15',
  'PLQ110': 'Ace 6',
};

const _XiaomiPads = {
  '23043RP34C': '6',
  '23043RP34G': '6',
  '23043RP34I': '6',
  '23046RP50C': '6 Pro',
  '2307BRPDCC': '6 Max 14',
  '24018RPACC': '6S Pro 12.4',
  '24018RPACG': '6S Pro 12.4',
  '2410CRP4CC': '7',
  '2410CRP4CG': '7',
  '24091RPADC': '7 Pro',
  '24091RPADG': '7 Pro',
  '25032RP42C': '7 Ultra',
  '25053RP5CC': '7S Pro 12.5',
  '25097RP43C': '8',
  '25097RP43G': '8',
  '25097RP43I': '8',
  '25091RP04C': '8 Pro',
  '25091RP04G': '8 Pro',
};

final _OnePlus = RegExp(r'^(?:oneplus|一加)\s+', caseSensitive: false);
final _Xiaomi = RegExp(r'^(?:xiaomi|小米)\s+', caseSensitive: false);
final _Pad = RegExp(r'^xiaomi\s*pad\s+(?=\d)', caseSensitive: false);

String AndroidDisplayName(String Name) {
  final Label = Name.trim();
  final Phone = _OnePlusModels[Label.replaceFirst(_OnePlus, '').toUpperCase()];
  if (Phone != null) return '一加 $Phone';
  final Tablet = _XiaomiPads[Label.replaceFirst(_Xiaomi, '').toUpperCase()];
  if (Tablet != null) return '小米平板 $Tablet';
  if (_Pad.hasMatch(Label)) return Label.replaceFirst(_Pad, '小米平板 ');
  if (_OnePlus.hasMatch(Label)) {
    final Model = Label.replaceFirst(_OnePlus, '');
    if (RegExp(
      r'^(?:\d{1,2}(?:[RTs])?|Ace \d\w*)(?: Pro)?$',
      caseSensitive: false,
    ).hasMatch(Model)) {
      return '一加 $Model';
    }
  }
  return Name;
}
