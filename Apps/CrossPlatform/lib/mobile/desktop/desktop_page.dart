import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:math' as math;
import 'dart:typed_data';
import 'dart:ui' show ImageFilter, PointerDeviceKind;
import 'package:flutter/gestures.dart' show kSecondaryStylusButton;
import 'package:flutter/services.dart'
    show
        Clipboard,
        ClipboardData,
        DeviceOrientation,
        MethodChannel,
        PlatformException,
        SystemChrome,
        SystemUiMode,
        SystemUiOverlayStyle;
import 'package:material_ui/material_ui.dart';
import 'package:webview_flutter/webview_flutter.dart';
import 'package:webview_flutter_android/webview_flutter_android.dart';

import '../add_device.dart';
import '../clipboard_page.dart';
import '../desktop_session.dart';
import '../device_identity.dart';
import '../game_layout.dart';
import '../game_overlay.dart';
import '../lan_link.dart';
import '../live_island.dart';
import '../mobile_pairing.dart';
import '../native_bridges.dart';
import '../terminals_page.dart';

part 'desktop_display_sheet.dart';
part 'desktop_hud_controls.dart';
part 'desktop_input_layer.dart';
part 'desktop_native_session.dart';
part 'desktop_perf_hud.dart';
part 'desktop_quality_sheets.dart';
part 'desktop_web_session.dart';

const _CanvasBg = Color(0xFF000000);
const _DrawerBg = Color(0xEE10151E);
const _GroupBg = Color(0xFF18202D);
const _GlassBg = Color(0xCC111620);
const _Hairline = Color(0x26FFFFFF);
const _UuBlue = Color(0xFF2474FF);
const _Green = Color(0xFF22C55E);
const _Muted = Color(0xFF94A3B8);
const _ConditionsChannel = MethodChannel('lanremote/conditions');
const _ExtendedScancodes = <int>{
  0x5B, // Left Win
  0x5C, // Right Win
  0x48, // Up
  0x50, // Down
  0x4B, // Left
  0x4D, // Right
  0x52, // Insert
  0x53, // Delete
  0x47, // Home
  0x4F, // End
  0x49, // PageUp
  0x51, // PageDown
};

class _DesktopTelemetry {
  const _DesktopTelemetry({
    this.Width = 0,
    this.Height = 0,
    this.Fps = 0,
    this.Low1Fps = 0,
    this.RttMs = 0,
    this.DecodeMs = 0,
    this.Mbps = 0,
    this.Codec = '',
    this.Stats = '',
  });
  final int Width;
  final int Height;
  final int Fps;
  final int Low1Fps;
  final double RttMs;
  final double DecodeMs;
  final double Mbps;
  final String Codec;
  final String Stats;
}

class _ResolutionPreset {
  const _ResolutionPreset({
    required this.Width,
    required this.Height,
    required this.Note,
    required this.Quality,
    this.IsPhoneMatch = false,
  });

  final int Width;
  final int Height;
  final String Note;
  final DesktopQuality Quality;
  final bool IsPhoneMatch;

  String get Label => '$Width × $Height';
}

/// 移动端全屏沉浸式远控桌面页：
/// 默认横屏挖孔全屏、全屏毛玻璃壁纸无框连接过渡、零重建遥测状态、
/// 边缘磁吸自动隐匿悬浮球与横屏右侧滑出式 W×H 分辨率及虚拟屏控制抽屉。
class MobileDesktopPage extends StatefulWidget {
  const MobileDesktopPage(
    this.Peer,
    this.Identity, {
    super.key,
    this.ViewOnly = false,
    this.BackdropBytes,
    this.InitialVirtualDisplayReady = false,
    this.AutoLandscape = true,
    this.ExtendSecondScreen = false,
  });

  final bool ViewOnly;
  final PairedDevice Peer;
  final DeviceIdentity Identity;
  final Uint8List? BackdropBytes;
  final bool InitialVirtualDisplayReady;
  final bool AutoLandscape;
  final bool ExtendSecondScreen;

  @override
  State<MobileDesktopPage> createState() => _MobileDesktopPageState();
}

class _MobileDesktopPageState extends State<MobileDesktopPage>
    with WidgetsBindingObserver {
  static int _OrientationToken = 0;

  late final WebViewController _Web;
  DesktopSession? _Active;
  Uint8List? _Resume;
  Completer<String>? _Answer;
  DesktopQuality _Quality = DesktopQuality.High;
  DesktopQuality _Preferred = DesktopQuality.High;
  int _SelectedWidth = 1920;
  int _SelectedHeight = 1080;
  Timer? _Sampling;
  String _Network = 'unknown', _Power = '';
  bool _CellularApproved = false,
      _ThermalLimit = false,
      _ReadingConditions = false;
  int _CoolSamples = 0;
  String _DocumentMode = 'fit';
  double _Zoom = 1;
  bool _Follow = false;
  final _Store = MobileStore();
  GameLayout? _Game;
  bool _EditGame = false;
  int _Epoch = 0;
  bool _Ready = false,
      _VideoLive = false,
      _Loaded = false,
      _WebMounted = false,
      _WebInitializing = false,
      _Exiting = false,
      _Trackpad = false,
      _Background = false;
  final Completer<void> _WebReady = Completer<void>();
  Timer? _HudIdleTimer;
  bool _ToolbarExpanded = false;
  bool _HudDimmed = false;
  bool _DockRight = true;
  double _BallYRatio = 0.16;
  late bool _Landscape = widget.AutoLandscape;
  bool _UseTls = false;
  bool _InlineIme = false;
  bool _PrivacyBlank = false;
  bool _LockOnDisconnect = false;
  bool _MicMuted = true;
  bool _HostAudioEnabled = true;
  bool _ShowPerfHud = true;
  bool _PreferHevc = true;
  bool _PreferHdr10 = false;
  bool _ActiveHdr10 = false;
  bool _HostHdrSupported = false;
  bool _GyroAim = false;
  int _BitrateKbps = 0; // 0 = 自动根据分辨率与帧率动态分配；>0 = 手动码率（Kbps，支持实时热切）
  int _TargetFps = 240;
  bool _PerfFullFps = false; // 帧率实时打满（恒定满刷推帧）
  bool _PerfFullBitrate = false; // 码率实时打满（CBR 恒定满码率）
  late bool _ExtendSecondScreen = widget.ExtendSecondScreen;
  late bool _VirtualDisplayMode = widget.ExtendSecondScreen;
  late bool _MatchPhoneResolution = widget.ExtendSecondScreen;
  late bool _HostVirtualDisplayReady = widget.InitialVirtualDisplayReady;
  int _DisplayRefreshRate = 60;

  int get _MaxScreenFps => _DisplayRefreshRate.clamp(60, 144);

  List<int> _BuildFpsTiers() {
    final Max = _MaxScreenFps;
    return [30, 60, if (Max > 60) Max];
  }

  int _ResolvedTargetFps() {
    if (_TargetFps <= 30) return 30;
    if (_TargetFps <= 60) return 60;
    return _MaxScreenFps;
  }

  final ValueNotifier<_DesktopTelemetry> _Telemetry = ValueNotifier(
    const _DesktopTelemetry(),
  );
  Uint8List? _BackdropBytes;
  bool _ExtendedDisplayActive = false;
  String? _LastSyncedClipboard;
  bool _ClipboardSyncing = false;
  final _InlineController = TextEditingController();
  StreamSubscription<String>? _NetworkSub;
  StreamSubscription<Map<String, dynamic>>? _AudioSub;
  StreamSubscription<Map<String, dynamic>>? _GamepadSub;
  StreamSubscription<Map<String, dynamic>>? _NativeEventSub;
  bool _UsingNative = false;
  bool _NativeStartInFlight = false;
  bool _DirectFallbackToWeb = false;
  int? _NativeTextureId;
  int _NativeWidth = 1920;
  int _NativeHeight = 1080;
  List<Map<String, dynamic>> _HostDisplays = const [];
  int _ActiveDisplayId = 0;
  int _NativeBufW = 1920;
  int _NativeBufH = 1080;
  int _NativeCropLeft = 0;
  int _NativeCropTop = 0;
  bool _NativeHandlesCrop = true;
  int _NativeCursorX = 32767;
  int _NativeCursorY = 32767;
  final Map<
    int,
    ({Offset Pos, Offset Start, bool Moved, double Scroll, int LastMs})
  >
      _NativePointers = {};
  final Map<int, ({int Slot, int X12, int Y12, int LastMs})> _NativeTouchSlots =
      {};
  Timer? _NativeTouchKeepalive;
  bool _NativeMany = false;
  bool _NativeMultiMoved = false;
  bool _NativeDrag = false;
  bool _NativeLongPress = false;
  bool _NativePinching = false;
  double _NativeFirstSpan = 0;
  double _NativeLastSpan = 0;
  Offset _NativeLastCenter = Offset.zero;
  final ValueNotifier<({double Scale, Offset Pan})> _NativeTransform =
      ValueNotifier((Scale: 1.0, Pan: Offset.zero));
  final ValueNotifier<({int Current, int Recommended, List<int> Values})>
      _HostScale = ValueNotifier((Current: 0, Recommended: 0, Values: const []));
  Timer? _NativeHoldTimer;
  Timer? _Recovery;
  int _Retries = 0, _PressureSamples = 0;
  String _Status = '正在连接…';
  bool _Failed = false;
  int _SessionStartedAtMs = 0;

  String get _LiveId => 'session_${widget.Peer.Fingerprint}';

  void _SetState(VoidCallback Fn) {
    if (mounted) setState(Fn);
  }

  void _PublishLiveSession({
    required LiveIslandKind Kind,
    required String Title,
    required String Body,
    required String ShortText,
    bool Chronometer = false,
  }) {
    LiveIslandController.Instance.Upsert(
      LiveIslandItem(
        Id: _LiveId,
        Kind: Kind,
        Title: Title,
        Body: Body,
        ShortText: ShortText,
        StartedAtMs: _SessionStartedAtMs > 0
            ? _SessionStartedAtMs
            : DateTime.now().millisecondsSinceEpoch,
        ShowChronometer: Chronometer,
        PrimaryLabel: '回到画面',
        SecondaryLabel: '断开连接',
        DeepLink: 'lanremote://session/${widget.Peer.Fingerprint}',
        OnSecondary: () {
          if (!mounted) return;
          _Pause('已断开连接');
          if (!_Exiting && Navigator.of(context).canPop()) {
            _ExitPage();
          }
        },
      ),
    );
  }

  Future<void> _ApplySessionOrientation({required bool Landscape}) async {
    ++_OrientationToken;
    await DisplayModeBridge.SetSessionDisplay(
      KeepScreenOn: true,
      Immersive: true,
    );
    await SystemChrome.setEnabledSystemUIMode(SystemUiMode.immersiveSticky);
    await SystemChrome.setPreferredOrientations(
      Landscape
          ? const [
              DeviceOrientation.landscapeLeft,
              DeviceOrientation.landscapeRight,
            ]
          : const [DeviceOrientation.portraitUp],
    );
  }

  void _RestoreSystemDisplay() {
    final Token = ++_OrientationToken;
    unawaited(
      DisplayModeBridge.SetSessionDisplay(KeepScreenOn: false, Immersive: false),
    );
    unawaited(SystemChrome.setEnabledSystemUIMode(SystemUiMode.edgeToEdge));
    final View = WidgetsBinding.instance.platformDispatcher.views.firstOrNull;
    final ShortestSide = View == null || View.devicePixelRatio <= 0
        ? 0.0
        : (View.physicalSize / View.devicePixelRatio).shortestSide;
    // 平板（shortestSide >= 600dp）退出远控直接恢复自由旋转，避免强行扭转到竖屏造成抽动。
    if (ShortestSide >= 600) {
      unawaited(SystemChrome.setPreferredOrientations(const []));
      return;
    }
    unawaited(
      SystemChrome.setPreferredOrientations(const [
        DeviceOrientation.portraitUp,
      ]),
    );
    Timer(const Duration(milliseconds: 500), () {
      if (_OrientationToken == Token) {
        unawaited(SystemChrome.setPreferredOrientations(const []));
      }
    });
  }

  void _TouchHud({bool Expand = false}) {
    _HudIdleTimer?.cancel();
    if (mounted && (_HudDimmed || (Expand && !_ToolbarExpanded))) {
      setState(() {
        _HudDimmed = false;
        if (Expand) _ToolbarExpanded = true;
      });
    }
    _HudIdleTimer = Timer(const Duration(milliseconds: 3600), () {
      if (!mounted || !_VideoLive) return;
      setState(() {
        _ToolbarExpanded = false;
        _HudDimmed = true;
      });
    });
  }

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _BackdropBytes = widget.BackdropBytes;
    _Status = '正在连接 ${widget.Peer.Name}…';
    _Web = WebViewController();
    unawaited(_ApplySessionOrientation(Landscape: _Landscape));
    _NetworkSub = NetworkBridge.StreamChanges().listen(_OnNetworkChange);
    _AudioSub = AudioNativeBridge.Events().listen((Event) {
      if (!mounted) return;
      final Muted = Event['muted'] as bool? ?? true;
      final Reason = Event['reason'] as String? ?? '';
      setState(() => _MicMuted = Muted);
      if (Muted && _UsingNative) {
        NativeDesktopBridge.SetMicEnabled(false);
      }
      if (Reason == 'audio_focus_lost' || Reason == 'route_disconnected') {
        _Report('音频焦点变化，麦克风已安全静音。');
      }
    });
    _GamepadSub = GamepadNativeBridge.Events().listen((Event) {
      if (!mounted || !_Ready || widget.ViewOnly) return;
      final Type = Event['type'] as String?;
      if (Type == 'disconnected') {
        _Report('外接手柄已断开，已自动归零防粘键。');
        if (_UsingNative) {
          final Slot = ((Event['slot'] as num?)?.toInt() ?? 0).clamp(0, 3);
          for (int Ch = 0; Ch <= 6; Ch++) {
            _SendNativeInput(11, (Slot << 8) | Ch, 0);
          }
        }
        return;
      }
      if (Type == 'input' && _UsingNative) {
        final Slot = ((Event['slot'] as num?)?.toInt() ?? 0).clamp(0, 3);
        final Channel = ((Event['channel'] as num?)?.toInt() ?? 0).clamp(0, 6);
        final Val = ((Event['value'] as num?)?.toInt() ?? 0) & 0xFFFF;
        _SendNativeInput(11, (Slot << 8) | Channel, Val);
      }
    });
    _NativeEventSub = NativeDesktopBridge.Events().listen(_HandleStreamEvent);
    // 首帧渲染后立即并行建链，消除人为 180ms 冷启动等待
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (!mounted || _Exiting) return;
      unawaited(_Load());
    });
  }

  void _ExitPage() {
    if (_Exiting) return;
    _Exiting = true;
    _HudIdleTimer?.cancel();
    LiveIslandController.Instance.Remove(_LiveId);
    // 退场期间保留最后一帧画面并由 dispose() 统一收尾释放资源与系统栏，杜绝关闭瞬间的黑屏/闪跳抽搐。
    Navigator.of(context).pop();
  }

  void _OnNetworkChange(String Kind) {
    if (!mounted || Kind == _Network) return;
    final Previous = _Network;
    _Network = Kind;
    if (Kind == 'offline') {
      _Pause('网络已断开，等待网络恢复后自动续连…');
    } else if (Previous != 'unknown' && _Loaded) {
      _Pause('网络切换至 $Kind，正在自动续连…');
      unawaited(_Connect());
    }
  }

  Future<void> _LoadCachedBackdropIfMissing() async {
    if (_BackdropBytes != null) return;
    try {
      final Raw = await _Store.Read('wallpapers_v2');
      if (Raw == null || Raw.isEmpty) return;
      final MapData = jsonDecode(Raw);
      if (MapData is Map) {
        final Encoded = MapData[widget.Peer.Fingerprint];
        if (Encoded is String && Encoded.isNotEmpty && mounted) {
          setState(() => _BackdropBytes = base64Decode(Encoded));
        }
      }
    } catch (_) {}
  }

  Future<void> _SaveDesktopPrefs() => _SaveViewport();

  DesktopQuality _QualityForSize(int Width, int Height) {
    final Pixels = Width * Height;
    if (Pixels >= 3840 * 2160) return DesktopQuality.Uhd4K;
    if (Pixels >= 2560 * 1440) return DesktopQuality.Qhd2K;
    if (Pixels >= 1920 * 1080) {
      return _TargetFps > 60 ? DesktopQuality.NativeHigh : DesktopQuality.High;
    }
    if (Pixels >= 1280 * 720) return DesktopQuality.Balanced;
    if (Pixels >= 960 * 540) return DesktopQuality.Low;
    return DesktopQuality.Economy;
  }

  bool get _PreferNativeDirect =>
      Platform.isAndroid && !_UseTls && !_DirectFallbackToWeb;

  void _Report(String Value, {bool? Failed}) {
    if (!mounted) return;
    setState(() {
      _Status = Value;
      if (Failed != null) _Failed = Failed;
    });
  }

  Future<void> _SaveViewport() async {
    final Value = {
      'mode': _DocumentMode,
      'zoom': _Zoom,
      'follow': _Follow,
      'width': _SelectedWidth,
      'height': _SelectedHeight,
      'matchPhone': _MatchPhoneResolution,
      'virtualDisplay': _VirtualDisplayMode,
      'trackpad': _Trackpad,
      'targetFps': _TargetFps,
      'highRefresh': _TargetFps > 60,
      'bitrateKbps': _BitrateKbps,
      'perfFullFps': _PerfFullFps,
      'perfFullBitrate': _PerfFullBitrate,
      'preferHevc': _PreferHevc,
      'hostAudio': _HostAudioEnabled,
      'showPerfHud': _ShowPerfHud,
    };
    try {
      await _Store.UpdateMap(
        'viewports',
        (All) => All[widget.Peer.Fingerprint] = Value,
      );
    } catch (_) {}
  }

  Future<void> _ApplyViewport() async {
    if (_UsingNative) {
      _NativeTransform.value = (Scale: 1.0, Pan: Offset.zero);
      if (mounted) setState(() {});
      return;
    }
    if (_WebMounted) {
      await _Web.runJavaScript(
        'SetViewport(${jsonEncode(_DocumentMode)},$_Zoom,$_Follow)',
      );
    }
  }

  Future<void> _ToggleOrientation() async {
    HapticCue.ModifierLock();
    final Next = !_Landscape;
    setState(() => _Landscape = Next);
    await _ApplySessionOrientation(Landscape: Next);
    _TouchHud();
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState State) {
    if (State == AppLifecycleState.paused) {
      _Background = true;
      _Pause('已释放输入，桌面已暂停。');
    } else if (State == AppLifecycleState.resumed && _Background) {
      _Background = false;
      _Retries = 0;
      unawaited(_ApplySessionOrientation(Landscape: _Landscape));
      unawaited(_Connect());
    }
  }

  Future<void> _ToggleMic() async {
    final WantEnable = _MicMuted;
    if (WantEnable) {
      final Granted = await AudioNativeBridge.RequestMicPermission();
      if (!Granted) {
        if (mounted) _Report('未授予麦克风权限。');
        return;
      }
      final Next = await AudioNativeBridge.SetMicMuted(false);
      if (_UsingNative) {
        NativeDesktopBridge.SetMicEnabled(!Next.Muted);
      }
      if (mounted) setState(() => _MicMuted = Next.Muted);
    } else {
      if (_UsingNative) {
        NativeDesktopBridge.SetMicEnabled(false);
      }
      final Next = await AudioNativeBridge.SetMicMuted(true);
      if (mounted) setState(() => _MicMuted = Next.Muted);
    }
  }

  void _SwitchToPureTerminal() {
    _RestoreSystemDisplay();
    Navigator.pushReplacement(
      context,
      MaterialPageRoute(
        builder: (_) => TerminalsPage(widget.Peer, widget.Identity),
      ),
    );
  }

  void _ReconnectAfterPause(String Message) {
    _Pause(Message);
    final TargetEpoch = _Epoch;
    Future<void>.delayed(const Duration(milliseconds: 260), () {
      if (mounted && !_Exiting && !_Background && _Epoch == TargetEpoch) {
        unawaited(_Connect());
      }
    });
  }

  @override
  void dispose() {
    LiveIslandController.Instance.Remove(_LiveId);
    WidgetsBinding.instance.removeObserver(this);
    _RestoreSystemDisplay();
    unawaited(_NetworkSub?.cancel());
    unawaited(_AudioSub?.cancel());
    unawaited(_GamepadSub?.cancel());
    unawaited(_NativeEventSub?.cancel());
    unawaited(NativeDesktopBridge.Stop());
    if (_WebMounted && _Loaded) {
      unawaited(
        _Web
            .runJavaScript('ExitGame(); ReleaseInput(); EndDesktop()')
            .catchError((Object _) {}),
      );
      unawaited(
        _Web.removeJavaScriptChannel('DesktopUi').catchError((Object _) {}),
      );
    }
    _NativeHoldTimer?.cancel();
    _NativeTouchKeepalive?.cancel();
    _InlineController.dispose();
    _Telemetry.dispose();
    _NativeTransform.dispose();
    _HostScale.dispose();
    _HudIdleTimer?.cancel();
    _Sampling?.cancel();
    _Recovery?.cancel();
    ++_Epoch;
    _Active?.Close();
    if (_Answer?.isCompleted == false) {
      _Answer!.completeError(const MobileIssue('会话已关闭。'));
    }
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) {
    final Connected = _VideoLive && _Active != null;
    return AnnotatedRegion<SystemUiOverlayStyle>(
      value: SystemUiOverlayStyle.light,
      child: Theme(
        data: ThemeData(
          useMaterial3: true,
          brightness: Brightness.dark,
          colorScheme: ColorScheme.fromSeed(
            seedColor: _UuBlue,
            brightness: Brightness.dark,
          ),
        ),
        child: PopScope(
          canPop: _Exiting,
          onPopInvokedWithResult: (DidPop, _) {
            if (DidPop) return;
            if (_InlineIme) {
              setState(() => _InlineIme = false);
              return;
            }
            if (_ToolbarExpanded) {
              setState(() => _ToolbarExpanded = false);
              return;
            }
            _ExitPage();
          },
          child: Scaffold(
            backgroundColor: _CanvasBg,
            resizeToAvoidBottomInset: true,
            body: Stack(
              fit: StackFit.expand,
              children: [
                // 底层 100% 边到边全屏桌面画布：Android 局域网优先原生零拷贝 MediaCodec Texture，中继/非 Android 自动回退 WebView WebRTC
                if (!_Exiting && _UsingNative && _NativeTextureId != null)
                  Positioned.fill(
                    child: _BuildNativeVideoSurface(Context),
                  )
                else if (_WebMounted && !_Exiting)
                  Positioned.fill(
                    child: WebViewWidget(controller: _Web),
                  ),

                // 全屏毛玻璃壁纸过渡层（首帧抵达后 240ms 平滑淡出）
                _BuildConnectingBackdrop(Connected: Connected),

                // 画面就绪后显示顶部实时性能与连接延迟浮窗（零重建，点击可打开控制面板）
                if (Connected && _ShowPerfHud) _BuildPerfHud(Context),

                // 画面就绪后显示边缘可拖拽磁吸悬浮球
                if (Connected) _BuildFloatingHud(Context),

                // 底部快捷组合键 + 中文/英文文字输入条（按需弹出）
                if (_InlineIme) _BuildInlineImeBar(),
              ],
            ),
          ),
        ),
      ),
    );
  }
}
