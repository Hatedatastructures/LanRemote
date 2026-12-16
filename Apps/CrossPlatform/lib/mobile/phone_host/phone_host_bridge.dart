import 'dart:async';
import 'dart:io';

import 'package:flutter/services.dart';

/// 手机被控端（局域网真息屏远控）实时状态快照。
class PhoneHostState {
  const PhoneHostState({
    this.Revision = 0,
    this.Running = false,
    this.DaemonReady = false,
    this.ScreenOffSupported = false,
    this.ScreenOffActive = false,
    this.LanShareEnabled = false,
    this.TrustedLanDirect = false,
    this.AutoScreenOff = true,
    this.HasWriteSecureSettings = false,
    this.WirelessDebuggingOn = false,
    this.BatteryExempt = false,
    this.ConnectedPcName = '',
    this.ConnectedPcIp = '',
    this.LocalIp = '',
    this.Port = 45865,
    this.FingerprintShort = '',
    this.LastError = '',
  });

  factory PhoneHostState.FromMap(Map<Object?, Object?> Data) => PhoneHostState(
    Revision: (Data['revision'] as int?) ?? 0,
    Running: Data['running'] == true,
    DaemonReady: Data['daemonReady'] == true,
    ScreenOffSupported: Data['screenOffSupported'] == true,
    ScreenOffActive: Data['screenOffActive'] == true,
    LanShareEnabled: Data['lanShareEnabled'] == true,
    TrustedLanDirect: Data['trustedLanDirect'] == true,
    AutoScreenOff: Data['autoScreenOff'] != false,
    HasWriteSecureSettings: Data['hasWriteSecureSettings'] == true,
    WirelessDebuggingOn: Data['wirelessDebuggingOn'] == true,
    BatteryExempt: Data['batteryExempt'] == true,
    ConnectedPcName: (Data['connectedPcName'] as String?) ?? '',
    ConnectedPcIp: (Data['connectedPcIp'] as String?) ?? '',
    LocalIp: (Data['localIp'] as String?) ?? '',
    Port: (Data['port'] as int?) ?? 45865,
    FingerprintShort: (Data['fingerprintShort'] as String?) ?? '',
    LastError: (Data['lastError'] as String?) ?? '',
  );

  /// 原生侧开始读取快照时分配。旧版通道没有序号，按收到的顺序处理。
  final int Revision;
  final bool Running;
  final bool DaemonReady;
  final bool ScreenOffSupported;
  final bool ScreenOffActive;
  final bool LanShareEnabled;
  final bool TrustedLanDirect;
  final bool AutoScreenOff;
  final bool HasWriteSecureSettings;
  final bool WirelessDebuggingOn;
  final bool BatteryExempt;
  final String ConnectedPcName;
  final String ConnectedPcIp;
  final String LocalIp;
  final int Port;
  final String FingerprintShort;
  final String LastError;

  bool get IsControlled => ConnectedPcIp.isNotEmpty;

  /// 方法返回与事件通知可能交叉到达，同一进程只使用最新状态。
  bool Accepts(PhoneHostState Next) =>
      Next.Revision > Revision || (Next.Revision == 0 && Revision == 0);
}

/// 独立解耦的 Android 手机被控模块通信桥。
class PhoneHostChannel {
  static const _Method = MethodChannel('org.lanremote.lanremote/phone_host');
  static const _Events = EventChannel(
    'org.lanremote.lanremote/phone_host_events',
  );

  static bool get Supported => Platform.isAndroid;

  static final _States = _Events.receiveBroadcastStream().map(
    (Raw) => Raw is Map ? PhoneHostState.FromMap(Raw) : const PhoneHostState(),
  );

  static Stream<PhoneHostState> WatchState() {
    if (!Supported) return const Stream.empty();
    return _States;
  }

  static Future<PhoneHostState> GetState() async {
    if (!Supported) return const PhoneHostState();
    try {
      final Raw = await _Method.invokeMethod<Map<Object?, Object?>>('getState');
      return Raw == null ? const PhoneHostState() : PhoneHostState.FromMap(Raw);
    } catch (_) {
      return const PhoneHostState();
    }
  }

  static Future<PhoneHostState> SetEnabled(bool Enabled) async {
    if (!Supported) return const PhoneHostState();
    final Raw = await _Method.invokeMethod<Map<Object?, Object?>>(
      'setEnabled',
      {'enabled': Enabled},
    );
    return Raw == null ? const PhoneHostState() : PhoneHostState.FromMap(Raw);
  }

  /// 关闭共享时一并取消免确认。开启共享不改变免确认偏好。
  static Map<String, bool> LanSettings({bool? Share, bool? Direct}) => {
    if (Share != null) 'lanShareEnabled': Share,
    if (Share == false)
      'trustedLanDirect': false
    else if (Direct != null)
      'trustedLanDirect': Direct,
  };

  static Future<PhoneHostState> UpdateSettings({
    bool? LanShareEnabled,
    bool? TrustedLanDirect,
    bool? AutoScreenOff,
    String? AccountTagHex,
    String? AccountSecretHex,
  }) async {
    if (!Supported) return const PhoneHostState();
    final Args = <String, Object>{
      ...LanSettings(Share: LanShareEnabled, Direct: TrustedLanDirect),
      if (AutoScreenOff != null) 'autoScreenOff': AutoScreenOff,
      if (AccountTagHex != null) 'accountTagHex': AccountTagHex,
      if (AccountSecretHex != null) 'accountSecretHex': AccountSecretHex,
    };
    try {
      final Raw = await _Method.invokeMethod<Map<Object?, Object?>>(
        'updateSettings',
        Args,
      );
      return Raw == null ? const PhoneHostState() : PhoneHostState.FromMap(Raw);
    } catch (_) {
      return const PhoneHostState();
    }
  }

  static Future<void> SyncAccountCredentials(
    String TagHex,
    String SecretHex,
  ) async {
    if (!Supported) return;
    await UpdateSettings(AccountTagHex: TagHex, AccountSecretHex: SecretHex);
  }

  static Future<void> DisconnectController() async {
    if (!Supported) return;
    await _Method.invokeMethod<void>('disconnectController');
  }

  static Future<bool> EnableWirelessDebugging() async {
    if (!Supported) return false;
    return (await _Method.invokeMethod<bool>('enableWirelessDebugging')) ==
        true;
  }

  static Future<void> OpenDeveloperOptions() async {
    if (!Supported) return;
    await _Method.invokeMethod<void>('openDeveloperOptions');
  }

  static Future<void> RequestBatteryExemption() async {
    if (!Supported) return;
    await _Method.invokeMethod<void>('requestBatteryExemption');
  }
}
