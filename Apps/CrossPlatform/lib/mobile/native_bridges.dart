import 'dart:async';
import 'dart:io';

import 'package:flutter/services.dart';

/// 语义化细腻触觉反馈引擎：
/// 在 Android 上直接驱动原生 X 轴线性马达硬件原语（PRIMITIVE_LOW_TICK / TICK / CLICK / QUICK_RISE / THUD），
/// 细分轻触、点按、档位、开关启闭、确认锁定与错误轻顿 6 种颗粒度；其他平台优雅降级。
final class HapticCue {
  static bool Enabled = true;
  static const _Channel = MethodChannel('lanremote/haptics');

  static Future<void> _Play(
    String Kind,
    Future<void> Function() Fallback,
  ) async {
    if (!Enabled) return;
    if (Platform.isAndroid) {
      try {
        await _Channel.invokeMethod<bool>('play', {'kind': Kind});
        return;
      } catch (_) {}
    }
    await Fallback();
  }

  /// 极轻水滴微触（按压起手、轻点）
  static Future<void> SoftTap() => _Play('soft', HapticFeedback.selectionClick);

  /// 清脆干爽按键点按（按钮、菜单、卡片）
  static Future<void> Tap() => _Play('tap', HapticFeedback.selectionClick);

  /// 磁吸档位感（底栏划过、分段器切换）
  static Future<void> Detent() =>
      _Play('detent', HapticFeedback.selectionClick);

  /// 开关拨动（开启与关闭具备不同上升/回落质感）
  static Future<void> Toggle(bool On) => _Play(
    On ? 'toggle_on' : 'toggle_off',
    On ? HapticFeedback.lightImpact : HapticFeedback.selectionClick,
  );

  /// 确认 / 锁定（进入远控、扫码锁定、复制成功）
  static Future<void> Confirm() => _Play('confirm', HapticFeedback.lightImpact);

  /// 兼容旧调用点：映射到 Confirm
  static Future<void> Grab() => Confirm();

  /// 兼容旧调用点：映射到 Detent
  static Future<void> ModifierLock() => Detent();

  /// 克制沉稳双轻顿（拒绝、输错、空输入）
  static Future<void> ErrorReject() =>
      _Play('reject', HapticFeedback.mediumImpact);
}

/// 远控会话屏幕常亮与挖孔全面屏沉浸控制桥接。
final class DisplayModeBridge {
  static const _Channel = MethodChannel('lanremote/display');

  static final _PipEvents = StreamController<bool>.broadcast();

  static Stream<bool> SessionPipChanges() {
    if (!Platform.isAndroid) return const Stream<bool>.empty();
    _Channel.setMethodCallHandler((Call) async {
      if (Call.method == 'sessionPipChanged' && Call.arguments is bool) {
        _PipEvents.add(Call.arguments as bool);
      }
    });
    return _PipEvents.stream;
  }

  static Future<bool> EnterSessionPip() async {
    if (!Platform.isAndroid) return false;
    try {
      return await _Channel.invokeMethod<bool>('enterSessionPip') ?? false;
    } on PlatformException {
      return false;
    } on MissingPluginException {
      return false;
    }
  }

  static Future<void> SetSessionDisplay({
    required bool KeepScreenOn,
    required bool Immersive,
  }) async {
    if (!Platform.isAndroid) return;
    try {
      await _Channel.invokeMethod<bool>('setSessionDisplay', {
        'keepScreenOn': KeepScreenOn,
        'immersive': Immersive,
      });
    } catch (_) {}
  }

  static Future<void> SetMulticastLock(bool Hold) async {
    if (!Platform.isAndroid) return;
    try {
      await _Channel.invokeMethod<bool>('setMulticastLock', {'hold': Hold});
    } catch (_) {}
  }

  static Future<String?> CaptureScreenshot() async {
    if (!Platform.isAndroid) return null;
    try {
      return await _Channel.invokeMethod<String>('captureScreenshot');
    } catch (_) {
      return null;
    }
  }
}

/// Android 原生零拷贝 MediaCodec + SurfaceProducer 远控渲染桥接。
final class NativeDesktopBridge {
  static const _Channel = MethodChannel('lanremote/native_desktop');
  static const _Events = EventChannel('lanremote/native_desktop_events');

  static Stream<Map<String, dynamic>> Events() {
    if (!Platform.isAndroid) return const Stream<Map<String, dynamic>>.empty();
    try {
      return _Events.receiveBroadcastStream()
          .map((Event) {
            if (Event is Map) return Map<String, dynamic>.from(Event);
            return const <String, dynamic>{};
          })
          .handleError((Object _) {});
    } catch (_) {
      return const Stream<Map<String, dynamic>>.empty();
    }
  }

  static Future<({int TextureId, String Decoder})> Start({
    required String Host,
    required int Port,
    int UdpPort = 0,
    required String Key,
    required int Width,
    required int Height,
    required int Fps,
    required int Generation,
    String Codec = 'h264',
    bool AudioEnabled = true,
    bool Hdr = false,
    bool FullFps = false,
    bool FullBitrate = false,
  }) async {
    final Reply = await _Channel.invokeMapMethod<String, dynamic>('start', {
      'host': Host,
      'port': Port,
      'udpPort': UdpPort,
      'key': Key,
      'width': Width,
      'height': Height,
      'fps': Fps,
      'codec': Codec,
      'audioEnabled': AudioEnabled,
      'hdr': Hdr,
      'fullFps': FullFps,
      'fullBitrate': FullBitrate,
      'generation': Generation,
    });
    final Id = (Reply?['textureId'] as num?)?.toInt();
    if (Id == null) {
      throw StateError('原生视频纹理创建失败');
    }
    return (TextureId: Id, Decoder: Reply?['decoder'] as String? ?? '');
  }

  static void SendInput(Uint8List Packet) {
    if (!Platform.isAndroid || Packet.length != 5) return;
    unawaited(
      _Channel.invokeMethod<bool>('sendInput', {
        'packet': Packet,
      }).catchError((Object _) => false),
    );
  }

  static void SetBitrate(int Kbps) {
    if (!Platform.isAndroid || Kbps <= 0) return;
    unawaited(
      _Channel.invokeMethod<bool>('setBitrate', {
        'kbps': Kbps,
      }).catchError((Object _) => false),
    );
  }

  static void SetStreamPerformance({
    required bool FullFps,
    required bool FullBitrate,
  }) {
    if (!Platform.isAndroid) return;
    unawaited(
      _Channel.invokeMethod<bool>('setStreamPerformance', {
        'fullFps': FullFps,
        'fullBitrate': FullBitrate,
      }).catchError((Object _) => false),
    );
  }

  static void SetAudioEnabled(bool Enabled) {
    if (!Platform.isAndroid) return;
    unawaited(
      _Channel.invokeMethod<bool>('setAudioEnabled', {
        'enabled': Enabled,
      }).catchError((Object _) => false),
    );
  }

  static void SetMicEnabled(bool Enabled) {
    if (!Platform.isAndroid) return;
    unawaited(
      _Channel.invokeMethod<bool>('setMicEnabled', {
        'enabled': Enabled,
      }).catchError((Object _) => false),
    );
  }

  static void SetGyroAim(bool Enabled, {double Sensitivity = 1.0}) {
    if (!Platform.isAndroid) return;
    unawaited(
      _Channel.invokeMethod<bool>('setGyroAim', {
        'enabled': Enabled,
        'sensitivity': Sensitivity,
      }).catchError((Object _) => false),
    );
  }

  static Future<void> Stop({int? Generation}) async {
    if (!Platform.isAndroid) return;
    try {
      await _Channel.invokeMethod<bool>(
        'stop',
        Generation != null ? {'generation': Generation} : null,
      );
    } catch (_) {}
  }
}

/// 监听 Android/iOS 网络状态切换事件（Wi-Fi / 蜂窝 / 离线）。
final class NetworkBridge {
  static const _Events = EventChannel('lanremote/network_events');

  static Stream<String> StreamChanges() {
    try {
      return _Events.receiveBroadcastStream()
          .map((Event) {
            if (Event is Map && Event['network'] is String) {
              return Event['network'] as String;
            }
            return 'unknown';
          })
          .handleError((Object _) {});
    } catch (_) {
      return const Stream<String>.empty();
    }
  }
}

/// 系统实况通知平台能力快照（纯走官方系统接口）。
class LiveActivityCapabilities {
  const LiveActivityCapabilities({
    this.SdkInt = 0,
    this.PromotedSupported = false,
    this.CanPostPromoted = false,
    this.HasNotificationPermission = false,
  });

  final int SdkInt;
  final bool PromotedSupported;
  final bool CanPostPromoted;
  final bool HasNotificationPermission;
}

/// 通知与实时活动（Android 13+ 通知权限、Android 16 实况灵动岛、跨应用悬浮胶囊、iOS 降级）封装。
final class TaskNotificationBridge {
  static const _Channel = MethodChannel('lanremote/notifications');
  static String? _PendingTask;
  static void Function(String Link)? _DeepLinkHandler;
  static void Function(String Action, String Id)? _LiveActionHandler;
  static bool _HandlerBound = false;

  static void _EnsureBound() {
    if (_HandlerBound) return;
    _HandlerBound = true;
    _Channel.setMethodCallHandler((Call) async {
      final Args = Call.arguments;
      if (Call.method == 'openTaskLink' &&
          Args is Map &&
          Args['link'] is String) {
        final Link = Args['link'] as String;
        final Handler = _DeepLinkHandler;
        if (Handler == null) {
          _PendingTask = Link;
        } else {
          Handler(Link);
        }
        return true;
      } else if (Call.method == 'liveAction' &&
          Args is Map &&
          Args['action'] is String) {
        _LiveActionHandler?.call(
          Args['action'] as String,
          Args['id'] as String? ?? '',
        );
      }
    });
  }

  static void RegisterDeepLinkHandler(void Function(String Link) OnLink) {
    _DeepLinkHandler = OnLink;
    final Pending = _PendingTask;
    _PendingTask = null;
    if (Pending != null) OnLink(Pending);
    _EnsureBound();
  }

  static void UnregisterDeepLinkHandler(void Function(String Link) OnLink) {
    if (_DeepLinkHandler == OnLink) {
      _DeepLinkHandler = null;
    }
  }

  static void RegisterLiveActionHandler(
    void Function(String Action, String Id) OnAction,
  ) {
    _LiveActionHandler = OnAction;
    _EnsureBound();
  }

  static Future<LiveActivityCapabilities> ReadLiveCapabilities() async {
    try {
      final Raw = await _Channel.invokeMapMethod<String, dynamic>(
        'liveCapabilities',
      );
      if (Raw == null) return const LiveActivityCapabilities();
      return LiveActivityCapabilities(
        SdkInt: (Raw['sdkInt'] as num?)?.toInt() ?? 0,
        PromotedSupported: Raw['promotedSupported'] as bool? ?? false,
        CanPostPromoted: Raw['canPostPromoted'] as bool? ?? false,
        HasNotificationPermission:
            Raw['hasNotificationPermission'] as bool? ?? false,
      );
    } catch (_) {
      return const LiveActivityCapabilities();
    }
  }

  static Future<bool> OpenNotificationSettings() async {
    try {
      return await _Channel.invokeMethod<bool>('openNotificationSettings') ??
          false;
    } catch (_) {
      return false;
    }
  }

  static Future<bool> UpdateLiveActivity({
    required String Id,
    required String Kind,
    required String Title,
    required String Body,
    required String ShortText,
    int Progress = -1,
    int Max = 100,
    int? StartedAtMs,
    bool ShowChronometer = false,
    String PrimaryLabel = '回到画面',
    String SecondaryLabel = '断开连接',
    String DeepLink = 'lanremote://live',
  }) async {
    try {
      return await _Channel.invokeMethod<bool>('updateLiveActivity', {
            'id': Id,
            'kind': Kind,
            'title': Title,
            'body': Body,
            'shortText': ShortText,
            'progress': Progress,
            'max': Max,
            'startedAtMs': StartedAtMs ?? DateTime.now().millisecondsSinceEpoch,
            'showChronometer': ShowChronometer,
            'primaryLabel': PrimaryLabel,
            'secondaryLabel': SecondaryLabel,
            'deepLink': DeepLink,
          }) ??
          false;
    } catch (_) {
      return false;
    }
  }

  static Future<void> StopLiveActivity() async {
    try {
      await _Channel.invokeMethod<void>('stopLiveActivity');
    } catch (_) {}
  }

  static Future<String?> ConsumePendingLink() async {
    try {
      return await _Channel.invokeMethod<String>('consumePendingLink');
    } catch (_) {
      return null;
    }
  }

  static Future<bool> HasPermission() async {
    try {
      return await _Channel.invokeMethod<bool>('hasPermission') ?? false;
    } catch (_) {
      return false;
    }
  }

  static Future<bool> RequestPermission() async {
    try {
      return await _Channel.invokeMethod<bool>('requestPermission') ?? false;
    } catch (_) {
      return false;
    }
  }

  static Future<bool> Notify({
    required String Id,
    required String Channel,
    required String Title,
    required String Body,
    int Progress = -1,
    int Max = 100,
    bool Ongoing = false,
    int Version = 0,
    String? DeepLink,
  }) async {
    try {
      return await _Channel.invokeMethod<bool>('notify', {
            'id': Id,
            'channel': Channel,
            'title': Title,
            'body': Body,
            'progress': Progress,
            'max': Max,
            'ongoing': Ongoing,
            'version': Version,
            if (DeepLink != null) 'deepLink': DeepLink,
          }) ??
          false;
    } catch (_) {
      return false;
    }
  }

  static Future<void> Cancel(String Id) async {
    try {
      await _Channel.invokeMethod<void>('cancel', {'id': Id});
    } catch (_) {}
  }

  static Future<void> CancelAll() async {
    try {
      await _Channel.invokeMethod<void>('cancelAll');
    } catch (_) {}
  }
}

/// 外接物理手柄（蓝牙 / USB）桥接，支持读取列表、事件流及震动降级。
final class GamepadNativeBridge {
  static const _Method = MethodChannel('lanremote/gamepad');
  static const _Events = EventChannel('lanremote/gamepad_events');

  static Future<List<Map<String, dynamic>>> ListDevices() async {
    try {
      final Raw = await _Method.invokeMethod<List<dynamic>>('listDevices');
      if (Raw == null) return const [];
      return Raw.whereType<Map>()
          .map((Item) => Map<String, dynamic>.from(Item))
          .toList();
    } catch (_) {
      return const [];
    }
  }

  static Stream<Map<String, dynamic>> Events() {
    try {
      return _Events.receiveBroadcastStream()
          .where((Item) => Item is Map)
          .map((Item) => Map<String, dynamic>.from(Item as Map))
          .handleError((Object _) {});
    } catch (_) {
      return const Stream<Map<String, dynamic>>.empty();
    }
  }

  static Future<bool> Rumble({int DurationMs = 80, int Strength = 128}) async {
    try {
      return await _Method.invokeMethod<bool>('rumble', {
            'durationMs': DurationMs,
            'strength': Strength,
          }) ??
          false;
    } catch (_) {
      return false;
    }
  }
}

/// 远控会议音频与麦克风状态治理桥接（默认静音、按需申请权限、来电/拔耳机自动静音）。
final class AudioNativeBridge {
  static const _Method = MethodChannel('lanremote/audio');
  static const _Events = EventChannel('lanremote/audio_events');

  static Future<({bool Muted, bool HasPermission, String Reason})>
  Status() async {
    try {
      final Raw = await _Method.invokeMethod<Map<dynamic, dynamic>>('status');
      return (
        Muted: Raw?['muted'] as bool? ?? true,
        HasPermission: Raw?['hasMicPermission'] as bool? ?? false,
        Reason: Raw?['reason'] as String? ?? 'query',
      );
    } catch (_) {
      return (Muted: true, HasPermission: false, Reason: 'unsupported');
    }
  }

  static Future<bool> RequestMicPermission() async {
    try {
      return await _Method.invokeMethod<bool>('requestMicPermission') ?? false;
    } catch (_) {
      return false;
    }
  }

  static Future<({bool Muted, bool HasPermission, String Reason})> SetMicMuted(
    bool Muted,
  ) async {
    try {
      final Raw = await _Method.invokeMethod<Map<dynamic, dynamic>>(
        'setMicMuted',
        {'muted': Muted},
      );
      return (
        Muted: Raw?['muted'] as bool? ?? true,
        HasPermission: Raw?['hasMicPermission'] as bool? ?? false,
        Reason: Raw?['reason'] as String? ?? 'updated',
      );
    } catch (_) {
      return (Muted: true, HasPermission: false, Reason: 'unsupported');
    }
  }

  static Stream<Map<String, dynamic>> Events() {
    try {
      return _Events.receiveBroadcastStream()
          .where((Item) => Item is Map)
          .map((Item) => Map<String, dynamic>.from(Item as Map))
          .handleError((Object _) {});
    } catch (_) {
      return const Stream<Map<String, dynamic>>.empty();
    }
  }
}

/// 局域网 Wake-on-LAN 102 字节魔术包构造与 UDP 广播发送（覆盖 O06）。
final class WakeOnLanSender {
  static Uint8List? ParseMac(String Text) {
    final Cleaned = Text.trim().replaceAll('-', ':');
    final Parts = Cleaned.split(':');
    if (Parts.length != 6) return null;
    final Out = Uint8List(6);
    for (var I = 0; I < 6; ++I) {
      if (Parts[I].length != 2) return null;
      final Value = int.tryParse(Parts[I], radix: 16);
      if (Value == null || Value < 0 || Value > 255) return null;
      Out[I] = Value;
    }
    return Out;
  }

  static Uint8List BuildMagicPacket(Uint8List Mac) {
    final Packet = Uint8List(102);
    for (var I = 0; I < 6; ++I) {
      Packet[I] = 0xFF;
    }
    for (var Rep = 0; Rep < 16; ++Rep) {
      Packet.setRange(6 + Rep * 6, 12 + Rep * 6, Mac);
    }
    return Packet;
  }

  static Future<bool> Send(
    String MacText, {
    String BroadcastIp = '255.255.255.255',
    int Port = 9,
  }) async {
    final Mac = ParseMac(MacText);
    if (Mac == null) return false;
    final Packet = BuildMagicPacket(Mac);
    RawDatagramSocket? Socket;
    try {
      Socket = await RawDatagramSocket.bind(InternetAddress.anyIPv4, 0);
      Socket.broadcastEnabled = true;
      final Target = InternetAddress(BroadcastIp);
      final Sent = Socket.send(Packet, Target, Port);
      return Sent == Packet.length;
    } catch (_) {
      return false;
    } finally {
      Socket?.close();
    }
  }
}
