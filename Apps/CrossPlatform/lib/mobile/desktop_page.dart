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

import 'add_device.dart';
import 'clipboard_page.dart';
import 'desktop_session.dart';
import 'device_identity.dart';
import 'game_layout.dart';
import 'game_overlay.dart';
import 'lan_link.dart';
import 'live_island.dart';
import 'mobile_pairing.dart';
import 'native_bridges.dart';
import 'terminals_page.dart';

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
  static const _CanvasBg = Color(0xFF000000);
  static const _DrawerBg = Color(0xEE10151E);
  static const _GroupBg = Color(0xFF18202D);
  static const _GlassBg = Color(0xCC111620);
  static const _Hairline = Color(0x26FFFFFF);
  static const _UuBlue = Color(0xFF2474FF);
  static const _Green = Color(0xFF22C55E);
  static const _Muted = Color(0xFF94A3B8);

  static int _OrientationToken = 0;

  late final WebViewController _Web;
  DesktopSession? _Active;
  Uint8List? _Resume;
  Completer<String>? _Answer;
  DesktopQuality _Quality = DesktopQuality.High;
  DesktopQuality _Preferred = DesktopQuality.High;
  int _SelectedWidth = 1920;
  int _SelectedHeight = 1080;
  static const _Conditions = MethodChannel('lanremote/conditions');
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
  Timer? _MountDelay;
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
    _MountDelay?.cancel();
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

  Future<void> _EnsureWebViewLoaded() async {
    if (_WebReady.isCompleted) return;
    if (!_WebInitializing) {
      _WebInitializing = true;
      if (mounted && !_WebMounted) {
        setState(() => _WebMounted = true);
      }
      await _Web.setJavaScriptMode(JavaScriptMode.unrestricted);
      await _Web.setBackgroundColor(_CanvasBg);
      if (_Web.platform case final AndroidWebViewController AndroidWeb) {
        await AndroidWeb.setMediaPlaybackRequiresUserGesture(false);
      }
      await _Web.setNavigationDelegate(
        NavigationDelegate(
          onNavigationRequest: (Request) {
            final UriValue = Uri.tryParse(Request.url);
            return UriValue?.scheme == 'file' &&
                    UriValue!.path.endsWith('/assets/desktop/index.html')
                ? NavigationDecision.navigate
                : NavigationDecision.prevent;
          },
        ),
      );
      await _Web.addJavaScriptChannel('DesktopUi', onMessageReceived: _Event);
      await _Web.loadFlutterAsset('assets/desktop/index.html');
    }
    await _WebReady.future.timeout(const Duration(seconds: 6));
  }

  Future<void> _Load() async {
    try {
      unawaited(_LoadCachedBackdropIfMissing());
      try {
        final Raw = await _Store.Read('viewports');
        final Stored = Raw == null
            ? null
            : (jsonDecode(Raw) as Map)[widget.Peer.Fingerprint] as Map?;
        _DocumentMode = Stored?['mode'] as String? ?? 'fit';
        _Zoom = (Stored?['zoom'] as num?)?.toDouble().clamp(0.5, 4) ?? 1;
        _Follow = Stored?['follow'] == true;
        if (Stored != null) {
          final SavedW = (Stored['width'] as num?)?.toInt();
          final SavedH = (Stored['height'] as num?)?.toInt();
          if (SavedW != null &&
              SavedH != null &&
              SavedW >= 640 &&
              SavedH >= 360) {
            _SelectedWidth = SavedW;
            _SelectedHeight = SavedH;
          }
          _MatchPhoneResolution =
              widget.ExtendSecondScreen || Stored['matchPhone'] == true;
          _VirtualDisplayMode =
              widget.ExtendSecondScreen || Stored['virtualDisplay'] == true;
          if (Stored['trackpad'] is bool) {
            _Trackpad = Stored['trackpad'] as bool;
          }
          final SavedFps = (Stored['targetFps'] as num?)?.toInt();
          if (SavedFps != null && SavedFps >= 30 && SavedFps <= 240) {
            _TargetFps = SavedFps;
          } else if (Stored['highRefresh'] is bool) {
            _TargetFps = (Stored['highRefresh'] as bool) ? 240 : 60;
          }
          final SavedBitrate = (Stored['bitrateKbps'] as num?)?.toInt();
          if (SavedBitrate != null &&
              (SavedBitrate == 0 ||
                  (SavedBitrate >= 2000 && SavedBitrate <= 500000))) {
            _BitrateKbps = SavedBitrate;
          }
          if (Stored['preferHevc'] is bool) {
            _PreferHevc = Stored['preferHevc'] as bool;
          }
          if (Stored['hostAudio'] is bool) {
            _HostAudioEnabled = Stored['hostAudio'] as bool;
          }
          if (Stored['showPerfHud'] is bool) {
            _ShowPerfHud = Stored['showPerfHud'] as bool;
          }
          _Preferred = _QualityForSize(_SelectedWidth, _SelectedHeight);
          _Quality = _Preferred;
        } else if (mounted) {
          // 首次连接默认匹配本机真实物理分辨率并请求主机虚拟屏（主机未安装驱动时由 AllowPhysicalFallback 无缝回退实体屏）
          final Phone = _PhoneMatchedResolution();
          _SelectedWidth = Phone.$1;
          _SelectedHeight = Phone.$2;
          _MatchPhoneResolution = true;
          _VirtualDisplayMode = true;
          _Preferred = _QualityForSize(_SelectedWidth, _SelectedHeight);
          _Quality = _Preferred;
        }
      } catch (_) {}

      final InitialConditions = await _ReadConditions();
      final InitialRate = InitialConditions?['refreshRate'];
      if (InitialRate is int && InitialRate >= 60) {
        _DisplayRefreshRate = InitialRate.clamp(60, 240);
      }

      if (_PreferNativeDirect) {
        // Android 局域网直连直接启动原生 MediaCodec + SurfaceProducer，不冷启 WebView
        _Loaded = true;
        unawaited(_Connect());
        return;
      }
      await _EnsureWebViewLoaded();
    } catch (Error, Stack) {
      debugPrint('MobileDesktop _Load error: $Error\n$Stack');
      _Report(ConnectionMessage(Error), Failed: true);
    }
  }

  void _Event(JavaScriptMessage Event) {
    if (!mounted) return;
    final Data = jsonDecode(Event.message) as Map<String, dynamic>;
    if (Data['type'] == 'ready') {
      if (!_WebReady.isCompleted) _WebReady.complete();
      if (!_Loaded) {
        _Loaded = true;
        unawaited(_Connect());
      }
      return;
    }
    _HandleStreamEvent(Data);
  }

  void _HandleStreamEvent(Map<String, dynamic> Data) {
    if (!mounted) return;
    if (Data['generation'] != _Epoch || _Active == null) return;
    final Value = Data['value'];
    switch (Data['type']) {
      case 'answer':
        if (Value is String && _Answer?.isCompleted == false) {
          _Answer!.complete(Value);
        }
      case 'error':
        debugPrint('MobileDesktop JS error: $Value');
        if (_Answer?.isCompleted == false) {
          _Answer!.completeError(MobileIssue(Value is String ? Value : '$Value'));
        }
      case 'video':
        final VidW = Value is Map ? (Value['width'] as num?)?.toInt() ?? 0 : 0;
        final VidH = Value is Map ? (Value['height'] as num?)?.toInt() ?? 0 : 0;
        final BufW = Value is Map ? (Value['bufWidth'] as num?)?.toInt() ?? VidW : VidW;
        final BufH = Value is Map ? (Value['bufHeight'] as num?)?.toInt() ?? VidH : VidH;
        final CropL = Value is Map ? (Value['cropLeft'] as num?)?.toInt() ?? 0 : 0;
        final CropT = Value is Map ? (Value['cropTop'] as num?)?.toInt() ?? 0 : 0;
        final HandlesCrop = Value is Map ? (Value['handlesCrop'] as bool? ?? true) : true;
        final SizeChanged = VidW > 0 &&
            VidH > 0 &&
            (VidW != _NativeWidth ||
                VidH != _NativeHeight ||
                BufW != _NativeBufW ||
                BufH != _NativeBufH ||
                CropL != _NativeCropLeft ||
                CropT != _NativeCropTop ||
                HandlesCrop != _NativeHandlesCrop);
        if (!_VideoLive || SizeChanged) {
          setState(() {
            if (VidW > 0 && VidH > 0) {
              _NativeWidth = VidW;
              _NativeHeight = VidH;
              _NativeBufW = BufW >= VidW ? BufW : VidW;
              _NativeBufH = BufH >= VidH ? BufH : VidH;
              _NativeCropLeft = CropL;
              _NativeCropTop = CropT;
              _NativeHandlesCrop = HandlesCrop;
            }
            _VideoLive = true;
            _Failed = false;
            _ToolbarExpanded = false;
          });
          _TouchHud();
        }
      case 'displayChanged':
        if (Value is Map) {
          final NewW = (Value['width'] as num?)?.toInt() ?? 0;
          final NewH = (Value['height'] as num?)?.toInt() ?? 0;
          final DispId = (Value['displayId'] as num?)?.toInt() ?? 0;
          setState(() {
            if (NewW >= 64 && NewH >= 64) {
              _NativeWidth = NewW;
              _NativeHeight = NewH;
            }
            if (DispId > 0) _ActiveDisplayId = DispId;
          });
        }
      case 'stats':
        if (Value is! Map) break;
        final StatW = (Value['width'] as num?)?.toInt() ?? 0;
        final StatH = (Value['height'] as num?)?.toInt() ?? 0;
        if (StatW > 0 &&
            StatH > 0 &&
            (StatW != _NativeWidth || StatH != _NativeHeight)) {
          setState(() {
            _NativeWidth = StatW;
            _NativeHeight = StatH;
          });
        }
        final Fps = (Value['fps'] as num?)?.round() ?? 0;
        final PresentFps = (Value['presentFps'] as num?)?.round() ?? Fps;
        final Low1Fps = (Value['low1Fps'] as num?)?.round() ?? 0;
        final MaxGapMs = (Value['maxGapMs'] as num?)?.round() ?? 0;
        final P95Ms = (Value['p95Ms'] as num?)?.round() ?? 0;
        final DecodeMs = (Value['decodeMs'] as num?)?.toDouble() ?? 0;
        final RttMs = (Value['rttMs'] as num?)?.toDouble() ?? 0;
        final Mbps = (Value['mbps'] as num?)?.toDouble() ?? 0;
        final CodecTag = (Value['codec'] as String? ?? '').toUpperCase();
        final JbMs = (Value['jbMs'] as num?)?.toDouble() ?? 0;
        final Dropped = (Value['dropped'] as num?)?.toInt() ?? 0;
        final Decoder = Value['decoder'] as String? ?? '';
        final Frames = (Value['frames'] as num?)?.toInt() ?? 0;
        debugPrint(
          'MobilePerf ${Value['width']}x${Value['height']} codec=$CodecTag decFps=$Fps presentFps=$PresentFps low1=$Low1Fps rtt=${RttMs}ms dec=${DecodeMs}ms mbps=$Mbps maxGap=${MaxGapMs}ms p95=${P95Ms}ms jb=${JbMs}ms drop=$Dropped lost=${Value['lost']} impl=$Decoder',
        );
        if (Frames > 0 && !_VideoLive) {
          setState(() {
            _VideoLive = true;
            _Failed = false;
            _ToolbarExpanded = false;
          });
          _TouchHud();
        }
        final DisplayFps = PresentFps > 0 ? PresentFps : Fps;
        final LatencyPart = RttMs > 0
            ? '延迟 ${RttMs < 10 ? RttMs.toStringAsFixed(1) : RttMs.round()}ms'
            : '缓冲 ${JbMs.round()}ms';
        final RatePart = Mbps > 0 ? ' · ${Mbps.toStringAsFixed(1)} Mbps' : '';
        final CodecPart = CodecTag.isNotEmpty ? '$CodecTag · ' : '';
        // 使用 ValueNotifier 更新遥测，绝不触发整页 setState 导致渲染重建卡顿
        _Telemetry.value = _DesktopTelemetry(
          Width: (Value['width'] as num?)?.toInt() ?? 0,
          Height: (Value['height'] as num?)?.toInt() ?? 0,
          Fps: DisplayFps,
          Low1Fps: Low1Fps,
          RttMs: RttMs,
          DecodeMs: DecodeMs,
          Mbps: Mbps,
          Codec: CodecTag,
          Stats:
              '$CodecPart${Value['width']}×${Value['height']} · ${DisplayFps}fps${Low1Fps > 0 ? ' (1%Low $Low1Fps)' : ''} · $LatencyPart$RatePart',
        );
        _PressureSamples = (Value['lossPercent'] as num? ?? 0) >= 5
            ? _PressureSamples + 1
            : 0;
        if (_PressureSamples >= 4 &&
            !_ThermalLimit &&
            _SelectedWidth > 1280) {
          _PressureSamples = 0;
          _SelectedWidth = 1280;
          _SelectedHeight = 720;
          _MatchPhoneResolution = false;
          _Quality = DesktopQuality.Balanced;
          _Pause('网络抖动，正在切换 1280 × 720…');
          _ScheduleRecovery();
        }
      case 'lost':
        debugPrint('MobileDesktop WebRTC lost: $Value');
        _Pause('媒体连接已中断，正在重连…');
        _ScheduleRecovery();
      case 'grab':
        if (_Ready) unawaited(HapticCue.Grab());
      case 'zoom':
        if (Value is num) {
          _Zoom = Value.toDouble().clamp(0.5, 4);
          unawaited(_SaveViewport());
        }
      case 'layout':
        if (_Game != null && _EditGame && Value is Map) {
          _Game!.Positions = Map<String, dynamic>.from(Value);
          unawaited(
            _Game!
                .Save(widget.Peer.Fingerprint)
                .catchError((Object _) => _Report('键位位置未保存。')),
          );
        }
    }
  }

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

  Future<Map?> _ReadConditions() async {
    try {
      return await _Conditions.invokeMapMethod('read');
    } catch (_) {
      return null;
    }
  }

  Future<bool> _AllowNetwork(int Epoch) async {
    final State = await _ReadConditions();
    if (!mounted || Epoch != _Epoch || _Background) return false;
    final Rate = State?['refreshRate'];
    if (Rate is int && Rate >= 60) {
      _DisplayRefreshRate = Rate.clamp(60, 240);
    }
    _Network = State?['network'] as String? ?? 'unknown';
    if (_Network != 'cellular') {
      _CellularApproved = false;
      return true;
    }
    if (_CellularApproved) return true;
    final Allow = await showDialog<bool>(
      context: context,
      builder: (C) => AlertDialog(
        title: const Text('使用蜂窝网络串流？'),
        content: Text('本次将使用移动流量连接 ${widget.Peer.Name}。'),
        actions: [
          TextButton(
            onPressed: () => Navigator.pop(C, false),
            child: const Text('取消'),
          ),
          FilledButton(
            onPressed: () => Navigator.pop(C, true),
            child: const Text('使用流量'),
          ),
        ],
      ),
    );
    if (!mounted || Epoch != _Epoch || _Background) return false;
    return _CellularApproved = Allow == true;
  }

  Future<void> _SampleConditions() async {
    if (_ReadingConditions || _Active == null || _Background) return;
    _ReadingConditions = true;
    final Epoch = _Epoch;
    try {
      final State = await _ReadConditions();
      if (!mounted || State == null || Epoch != _Epoch) return;
      final Net = State['network'] as String? ?? 'unknown';
      final Hot = State['hot'] == true;
      _Power = [
        Net,
        if (State['battery'] != null) '电量 ${State['battery']}%',
        if (Hot) '温控降档',
        if (State['saving'] == true) '省电模式',
      ].join(' · ');
      if (_Ready) unawaited(_AutoSyncClipboard());
      if (Net == 'cellular' && _Network != 'cellular' && !_CellularApproved) {
        _Network = Net;
        _Pause('已切换到蜂窝网络。');
        unawaited(_Connect());
        return;
      }
      _Network = Net;
      if (Hot && !_ThermalLimit) {
        _ThermalLimit = true;
        _CoolSamples = 0;
        _Quality = DesktopQuality.Economy;
        _Pause('设备过热，正在自动降档…');
        _ScheduleRecovery();
      } else if (_ThermalLimit) {
        _CoolSamples = State['hot'] == false ? _CoolSamples + 1 : 0;
        if (_CoolSamples >= 6) {
          _ThermalLimit = false;
          _Quality = _Preferred;
          _Pause('温控已恢复，正在恢复画质…');
          _ScheduleRecovery();
        }
      }
    } finally {
      _ReadingConditions = false;
    }
  }

  Future<void> _GameMenu(String Action) async {
    if (!_Ready) return;
    try {
      if (Action == 'exit') {
        if (!_UsingNative && _WebMounted) {
          await _Web.runJavaScript('ExitGame()');
        }
        if (mounted) {
          setState(() {
            _Game = null;
            _EditGame = false;
          });
        }
        return;
      }
      if (Action == 'choose') {
        final Profile = await PickGameLayout(context, widget.Peer.Fingerprint);
        if (!mounted || !_Ready || Profile == null) return;
        await Profile.Save(widget.Peer.Fingerprint);
        if (!mounted) return;
        setState(() {
          _Game = Profile;
          _EditGame = false;
        });
      } else {
        setState(() => _EditGame = !_EditGame);
      }
      if (_Game != null && !_UsingNative && _WebMounted) {
        await _Web.runJavaScript(
          'StartGame(${jsonEncode(_Game!.ToJson())},$_EditGame)',
        );
      }
    } catch (_) {
      _Report('无法应用游戏键位。');
    }
  }

  void _ScheduleRecovery() {
    if (!mounted || _Background || _Retries >= 3) return;
    _Recovery?.cancel();
    _Recovery = Timer(Duration(milliseconds: 300 << _Retries++), () {
      if (mounted && !_Background) unawaited(_Connect());
    });
  }

  /// 剪贴板强制默认后台静默双向同步（无开关、无审批弹窗）。
  Future<void> _AutoSyncClipboard({bool PreferLocal = false}) async {
    if (_ClipboardSyncing || _Background || !mounted) return;
    _ClipboardSyncing = true;
    try {
      final Local = (await Clipboard.getData(Clipboard.kTextPlain))?.text;
      if (PreferLocal &&
          Local != null &&
          Local.isNotEmpty &&
          Local != _LastSyncedClipboard) {
        await ClipboardTransfer().Exchange(
          widget.Peer,
          widget.Identity,
          Local,
          (_) {},
        );
        _LastSyncedClipboard = Local;
        return;
      }
      final Remote = await ClipboardTransfer().Exchange(
        widget.Peer,
        widget.Identity,
        null,
        (_) {},
      );
      if (Remote != null &&
          Remote.isNotEmpty &&
          Remote != _LastSyncedClipboard &&
          Remote != Local) {
        _LastSyncedClipboard = Remote;
        await Clipboard.setData(ClipboardData(text: Remote));
      } else if (Local != null &&
          Local.isNotEmpty &&
          Local != _LastSyncedClipboard) {
        await ClipboardTransfer().Exchange(
          widget.Peer,
          widget.Identity,
          Local,
          (_) {},
        );
        _LastSyncedClipboard = Local;
      }
    } catch (_) {
    } finally {
      _ClipboardSyncing = false;
    }
  }

  (int, int) _PhoneMatchedResolution() {
    final ViewData = View.of(context);
    final HardwareSize = ViewData.display.size;
    final WindowSize = ViewData.physicalSize;
    // 检测是否处于平板小窗/分屏模式（窗口比例与整屏硬件比例差异明显时按实际视口比例匹配，避免底部/上下大片黑边）；
    // 全屏模式下严格按物理屏幕像素输出（小米平板 2880×1800、一加手机 2772×1240），并随横竖屏切换自动翻转。
    Size Target = (HardwareSize.width > 0 && HardwareSize.height > 0)
        ? HardwareSize
        : WindowSize;
    if (HardwareSize.width > 0 &&
        HardwareSize.height > 0 &&
        WindowSize.width > 0 &&
        WindowSize.height > 0) {
      final HwLong = HardwareSize.width >= HardwareSize.height
          ? HardwareSize.width
          : HardwareSize.height;
      final HwShort = HardwareSize.width >= HardwareSize.height
          ? HardwareSize.height
          : HardwareSize.width;
      final WinLong = WindowSize.width >= WindowSize.height
          ? WindowSize.width
          : WindowSize.height;
      final WinShort = WindowSize.width >= WindowSize.height
          ? WindowSize.height
          : WindowSize.width;
      final IsFreeformOrSplit = WinLong < HwLong * 0.90 || WinShort < HwShort * 0.90;
      if (IsFreeformOrSplit) {
        final HwAspect = HwLong / HwShort;
        final WinAspect = WinLong / WinShort;
        if ((WinAspect - HwAspect).abs() > 0.12) {
          Target = WindowSize;
        }
      }
    }
    final LongSide = Target.width >= Target.height ? Target.width : Target.height;
    final ShortSide = Target.width >= Target.height ? Target.height : Target.width;
    if (LongSide <= 0 || ShortSide <= 0) return (2400, 1080);
    final RawW = _Landscape ? LongSide : ShortSide;
    final RawH = _Landscape ? ShortSide : LongSide;
    final Width = (RawW.round().clamp(640, 4096)) & ~1;
    final Height = (RawH.round().clamp(480, _Landscape ? 2160 : 3840)) & ~1;
    return (Width, Height);
  }

  List<_ResolutionPreset> _BuildResolutionList() {
    final Phone = _PhoneMatchedResolution();
    final Base = <_ResolutionPreset>[
      _ResolutionPreset(
        Width: Phone.$1,
        Height: Phone.$2,
        Note: '匹配当前屏幕 · 原生无黑边',
        Quality: _QualityForSize(Phone.$1, Phone.$2),
        IsPhoneMatch: true,
      ),
      const _ResolutionPreset(
        Width: 3840,
        Height: 2160,
        Note: '4K 超清 · 16:9',
        Quality: DesktopQuality.Uhd4K,
      ),
      const _ResolutionPreset(
        Width: 2560,
        Height: 1440,
        Note: '2K 清晰 · 16:9',
        Quality: DesktopQuality.Qhd2K,
      ),
      const _ResolutionPreset(
        Width: 2560,
        Height: 1080,
        Note: '超宽屏 · 21:9',
        Quality: DesktopQuality.Qhd2K,
      ),
      const _ResolutionPreset(
        Width: 1920,
        Height: 1080,
        Note: '全高清 · 16:9',
        Quality: DesktopQuality.High,
      ),
      const _ResolutionPreset(
        Width: 1600,
        Height: 900,
        Note: '高清+ · 16:9',
        Quality: DesktopQuality.High,
      ),
      const _ResolutionPreset(
        Width: 1280,
        Height: 720,
        Note: '标清流畅 · 16:9',
        Quality: DesktopQuality.Balanced,
      ),
      const _ResolutionPreset(
        Width: 854,
        Height: 480,
        Note: '极速省流 · 16:9',
        Quality: DesktopQuality.Economy,
      ),
    ];
    final Seen = <String>{};
    final Result = <_ResolutionPreset>[];
    for (final Item in Base) {
      if (Seen.add(Item.Label)) Result.add(Item);
    }
    return Result;
  }

  Future<void> _ProbeHostVirtualDisplay() async {
    try {
      final Wire = await widget.Peer.Open(widget.Identity);
      try {
        await Wire.Send(WireKind.HostInfoReq);
        final Reply = await Wire.Read(const Duration(seconds: 4));
        if (Reply.Kind == WireKind.HostInfoReply && Reply.Body.isNotEmpty) {
          final Data = jsonDecode(utf8.decode(Reply.Body));
          if (Data is Map<String, dynamic> && mounted) {
            final Ready = Data['virtualDisplayReady'] == true;
            if (Ready != _HostVirtualDisplayReady) {
              setState(() => _HostVirtualDisplayReady = Ready);
            }
          }
        }
      } finally {
        Wire.Close();
      }
    } catch (_) {}
  }

  Future<void> _Connect() async {
    if (!_Loaded || _Background || _Active != null) return;
    final Epoch = ++_Epoch;
    _Recovery?.cancel();
    bool Retry = false;
    if (!await _AllowNetwork(Epoch)) {
      if (mounted && _Epoch == Epoch) _Report('桌面串流已暂停。', Failed: true);
      return;
    }
    final EffectiveFps = _ThermalLimit ? 30 : _ResolvedTargetFps();
    final PhoneSize = _MatchPhoneResolution ? _PhoneMatchedResolution() : null;
    final TargetWidth = _ThermalLimit
        ? 854
        : (PhoneSize?.$1 ?? _SelectedWidth);
    final TargetHeight = _ThermalLimit
        ? 480
        : (PhoneSize?.$2 ?? _SelectedHeight);
    final Active = DesktopSession(
      widget.Peer,
      widget.Identity,
      _Quality,
      ViewOnly: widget.ViewOnly,
      UseTls: _UseTls,
      TargetFps: EffectiveFps,
      CustomWidth: TargetWidth,
      CustomHeight: TargetHeight,
      CustomKbps: _BitrateKbps > 0 ? _BitrateKbps : null,
      VirtualDisplay: _VirtualDisplayMode || _ExtendSecondScreen,
      AllowPhysicalFallback: true,
      NativeDirect: _PreferNativeDirect,
      PreferHevc: _PreferHevc,
      ExtendSecondScreen: _ExtendSecondScreen,
      PreferHdr10: _PreferHdr10,
    )..Resume = _Resume;
    Active.OnPrivacyReply = (Blank, Lock) {
      if (mounted && Epoch == _Epoch) {
        setState(() {
          _PrivacyBlank = Blank;
          _LockOnDisconnect = Lock;
        });
      }
    };
    Active.OnScreenScaleReply = (Current, Recommended, Values) {
      if (mounted && Epoch == _Epoch) {
        _HostScale.value = (
          Current: Current,
          Recommended: Recommended,
          Values: Values,
        );
      }
    };
    _Telemetry.value = const _DesktopTelemetry();
    _HostScale.value = (Current: 0, Recommended: 0, Values: const []);
    setState(() {
      _Active = Active;
      _Failed = false;
      _Status = _VirtualDisplayMode
          ? '正在创建 $TargetWidth × $TargetHeight 虚拟屏…'
          : '正在连接 ${widget.Peer.Name}…';
    });
    try {
      await Active.Run(
        Status: (Message) {
          if (_Epoch == Epoch) _Report(Message);
        },
        Answer: (Offer, Peer, Local) async {
          if (!mounted || Epoch != _Epoch) throw const MobileIssue('会话已关闭。');
          if (Offer.startsWith('{')) {
            final Decoded = jsonDecode(Offer);
            if (Decoded is Map && Decoded['native'] == true) {
              final NativeHost = Decoded['host'] as String? ?? Peer;
              final NativePort = (Decoded['port'] as num?)?.toInt() ?? 0;
              final NativeUdpPort = (Decoded['udpPort'] as num?)?.toInt() ?? 0;
              final NativeKey = Decoded['key'] as String? ?? '';
              final NativeW = (Decoded['width'] as num?)?.toInt() ?? TargetWidth;
              final NativeH =
                  (Decoded['height'] as num?)?.toInt() ?? TargetHeight;
              final NativeFps =
                  (Decoded['fps'] as num?)?.toInt() ?? EffectiveFps;
              final NativeCodec = Decoded['codec'] as String? ?? 'h264';
              final NativeHdr = Decoded['hdr'] == true;
              final HostHdrSupported = Decoded['hdrSupported'] == true;
              _NativeStartInFlight = true;
              final ({int TextureId, String Decoder}) Started;
              try {
                Started = await NativeDesktopBridge.Start(
                  Host: NativeHost,
                  Port: NativePort,
                  UdpPort: NativeUdpPort,
                  Key: NativeKey,
                  Width: NativeW,
                  Height: NativeH,
                  Fps: NativeFps,
                  Codec: NativeCodec,
                  AudioEnabled: _HostAudioEnabled,
                  Hdr: NativeHdr,
                  Generation: Epoch,
                );
              } finally {
                _NativeStartInFlight = false;
              }
              if (!mounted || Epoch != _Epoch) {
                unawaited(NativeDesktopBridge.Stop(Generation: Epoch));
                throw const MobileIssue('会话已关闭。');
              }
              final RawDisplays = Decoded['displays'];
              final ParsedDisplays = <Map<String, dynamic>>[];
              if (RawDisplays is List) {
                for (final Entry in RawDisplays) {
                  if (Entry is Map) {
                    ParsedDisplays.add(Map<String, dynamic>.from(Entry));
                  }
                }
              }
              final ActiveDisp = (Decoded['activeDisplay'] as num?)?.toInt() ?? 0;
              setState(() {
                _UsingNative = true;
                _NativeTextureId = Started.TextureId;
                _NativeWidth = NativeW;
                _NativeHeight = NativeH;
                _HostDisplays = ParsedDisplays;
                _ActiveDisplayId = ActiveDisp;
                _HostHdrSupported = HostHdrSupported;
                _ActiveHdr10 = HostHdrSupported && NativeHdr;
                if (!HostHdrSupported) {
                  _PreferHdr10 = false;
                }
              });
              return '{"native":true}';
            }
          }
          if (!_WebReady.isCompleted) {
            await _EnsureWebViewLoaded();
          }
          debugPrint('MobileDesktop Answer start peer=$Peer local=$Local');
          final Result = _Answer = Completer<String>();
          final Response = Result.future.timeout(const Duration(seconds: 10));
          try {
            await _Web.runJavaScript(
              'void StartDesktop(${jsonEncode(Offer)},${jsonEncode(Peer)},${jsonEncode(Local)},$Epoch,${jsonEncode(Active.IceServer)})',
            );
          } catch (Error) {
            if (!Result.isCompleted) Result.completeError(Error);
          }
          final AnswerSdp = await Response;
          return AnswerSdp;
        },
        Ready: () {
          if (mounted && Epoch == _Epoch) {
            if (!_UsingNative && _WebMounted) {
              unawaited(
                _Web.runJavaScript(
                  'PointerMode($_Trackpad); EnableInput(${!widget.ViewOnly})',
                ),
              );
              unawaited(_ApplyViewport());
              if (_Game != null && !widget.ViewOnly) {
                unawaited(
                  _Web.runJavaScript(
                    'StartGame(${jsonEncode(_Game!.ToJson())},$_EditGame)',
                  ),
                );
              }
            }
            _Retries = 0;
            _Sampling?.cancel();
            _Sampling = Timer.periodic(
              const Duration(seconds: 5),
              (_) => unawaited(_SampleConditions()),
            );
            final ActualW = _NativeWidth > 0 ? _NativeWidth : TargetWidth;
            final ActualH = _NativeHeight > 0 ? _NativeHeight : TargetHeight;
            setState(() {
              _Ready = !widget.ViewOnly;
              _Failed = false;
              _ExtendedDisplayActive =
                  _VirtualDisplayMode && _HostVirtualDisplayReady;
              _Status =
                  '${Active.RouteName} · $ActualW × $ActualH · ${EffectiveFps}Hz';
            });
            _SessionStartedAtMs = DateTime.now().millisecondsSinceEpoch;
            _PublishLiveSession(
              Kind: LiveIslandKind.Session,
              Title: '正在远控 ${widget.Peer.Name}',
              Body: '${Active.RouteName} · $ActualW × $ActualH',
              ShortText: widget.Peer.Name,
              Chronometer: true,
            );
            unawaited(_ProbeHostVirtualDisplay());
            unawaited(_AutoSyncClipboard(PreferLocal: true));
            Active.RequestScreenScaleQuery();
          }
        },
      );
    } catch (Error, Stack) {
      debugPrint(
        'MobileDesktop _Connect error (${Error.runtimeType}): $Error\n$Stack',
      );
      if (_Epoch == Epoch) {
        final IsBusy = Error is PeerRejected && Error.Code == 4;
        final DirectFailedBeforeVideo =
            Active.NativeDirect &&
            !_VideoLive &&
            !_DirectFallbackToWeb &&
            !IsBusy &&
            (Error is PeerRejected && (Error.Code == 5 || Error.Code == 8) ||
                Error is PlatformException ||
                Error is TimeoutException ||
                Error is LinkLost ||
                Error is SocketException && Error is! HandshakeException);
        if (DirectFailedBeforeVideo) {
          // 局域网原生直连通道异常时，自动无感兜底切换到 WebRTC 链路，保证永不死等
          _DirectFallbackToWeb = true;
          Retry = true;
          _Report('直连通道受阻，正在自动切换兼容链路…', Failed: false);
        } else {
          final Transport =
              Error is TimeoutException ||
              Error is SocketException && Error is! HandshakeException ||
              Error is LinkLost ||
              (IsBusy && Active.Resume != null);
          Retry = Transport && _Retries < 3;
          if (Retry &&
              widget.Peer.Relay != null &&
              !_UseTls &&
              Error is! PeerRejected) {
            _UseTls = true;
          }
          _Report(ConnectionMessage(Error), Failed: true);
        }
      }
    } finally {
      if (mounted && _Epoch == Epoch) {
        _Resume = Active.Resume;
        _Pause(_Status, KeepFailed: true);
        if (Retry) {
          _PublishLiveSession(
            Kind: LiveIslandKind.Reconnecting,
            Title: '正在重连 ${widget.Peer.Name}',
            Body: '自动恢复链路中，请稍候…',
            ShortText: '重连中',
            Chronometer: false,
          );
          _ScheduleRecovery();
        } else {
          LiveIslandController.Instance.Remove(_LiveId);
        }
      }
    }
  }

  void _Pause(String Message, {bool KeepFailed = false}) {
    _Recovery?.cancel();
    _Sampling?.cancel();
    _HudIdleTimer?.cancel();
    final PrevEpoch = _Epoch;
    ++_Epoch;
    final Active = _Active;
    if (Active != null) _Resume = Active.Resume;
    _Active = null;
    Active?.Close();
    if (_Answer?.isCompleted == false) {
      _Answer!.completeError(const MobileIssue('会话已关闭。'));
    }
    _Answer = null;
    if (_UsingNative || _NativeStartInFlight) {
      _ReleaseNativeInput();
      _NativeTransform.value = (Scale: 1.0, Pan: Offset.zero);
      NativeDesktopBridge.SetMicEnabled(false);
      unawaited(NativeDesktopBridge.Stop(Generation: PrevEpoch));
    }
    if (!_MicMuted) {
      unawaited(AudioNativeBridge.SetMicMuted(true));
    }
    if (_WebMounted && _Loaded) {
      unawaited(
        _Web
            .runJavaScript('ExitGame(); ReleaseInput(); EndDesktop()')
            .catchError((Object _) {}),
      );
    }
    _Telemetry.value = const _DesktopTelemetry();
    _HostScale.value = (Current: 0, Recommended: 0, Values: const []);
    if (mounted) {
      setState(() {
        _Ready = false;
        _VideoLive = false;
        _UsingNative = false;
        _MicMuted = true;
        _NativeTextureId = null;
        _NativeBufW = _NativeWidth;
        _NativeBufH = _NativeHeight;
        _NativeCropLeft = 0;
        _NativeCropTop = 0;
        _NativeHandlesCrop = true;
        _Status = Message;
        if (!KeepFailed) _Failed = false;
      });
    }
  }

  Future<void> _ToggleOrientation() async {
    HapticCue.ModifierLock();
    final Next = !_Landscape;
    setState(() => _Landscape = Next);
    await _ApplySessionOrientation(Landscape: Next);
    _TouchHud();
  }

  void _SendNativeInput(int Kind, [int A = 0, int B = 0]) {
    if (!_Ready || widget.ViewOnly || !_UsingNative) return;
    final Packet = Uint8List(5);
    Packet[0] = Kind & 0xFF;
    Packet[1] = (A >> 8) & 0xFF;
    Packet[2] = A & 0xFF;
    Packet[3] = (B >> 8) & 0xFF;
    Packet[4] = B & 0xFF;
    NativeDesktopBridge.SendInput(Packet);
  }

  void _SendNativeTouch(int Phase, int Slot, int X12, int Y12) {
    final A = ((Phase & 0xF) << 12) | (X12 & 0xFFF);
    final B = ((Slot & 0xF) << 12) | (Y12 & 0xFFF);
    _SendNativeInput(12, A, B);
  }

  /// 发送手写笔原血压感与倾角事件（InputKind::PenPressure=14, InputKind::Pen=13 -> Windows POINTER_PEN_INFO）。
  void _SendNativePen(int Phase, PointerEvent E, int X12, int Y12) {
    if (Phase == 1 || Phase == 2) {
      final PMax = E.pressureMax > E.pressureMin ? (E.pressureMax - E.pressureMin) : 1.0;
      final NormP = ((E.pressure - E.pressureMin) / PMax).clamp(0.0, 1.0);
      final Pressure = (NormP * 1024.0).round().clamp(1, 1024);
      final TiltRad = E.tilt.clamp(0.0, 1.57);
      final TiltDeg = TiltRad * 180.0 / 3.14159265;
      final TiltX = (TiltDeg * math.cos(E.orientation)).round().clamp(-90, 90);
      final TiltY = (TiltDeg * math.sin(E.orientation)).round().clamp(-90, 90);
      final PackedTilt = ((TiltX + 90) << 8) | ((TiltY + 90) & 0xFF);
      _SendNativeInput(14, Pressure, PackedTilt);
    }
    int Flags = 0;
    if ((E.buttons & kSecondaryStylusButton) != 0) Flags |= 1;
    if (E.kind == PointerDeviceKind.invertedStylus) Flags |= 2;
    final A = ((Phase & 0xF) << 12) | (X12 & 0xFFF);
    final B = ((Flags & 0xF) << 12) | (Y12 & 0xFFF);
    _SendNativeInput(13, A, B);
  }

  void _SyncTouchKeepalive() {
    if (_NativeTouchSlots.isEmpty) {
      _NativeTouchKeepalive?.cancel();
      _NativeTouchKeepalive = null;
      return;
    }
    _NativeTouchKeepalive ??= Timer.periodic(
      const Duration(milliseconds: 200),
      (_) {
        if (!mounted || !_Ready || !_UsingNative || _NativeTouchSlots.isEmpty) {
          _NativeTouchKeepalive?.cancel();
          _NativeTouchKeepalive = null;
          return;
        }
        final NowMs = DateTime.now().millisecondsSinceEpoch;
        final Stale = <int>[];
        for (final Entry in _NativeTouchSlots.entries) {
          if (NowMs - Entry.value.LastMs > 15000) {
            Stale.add(Entry.key);
          } else {
            _SendNativeTouch(
              2,
              Entry.value.Slot,
              Entry.value.X12,
              Entry.value.Y12,
            );
          }
        }
        for (final Key in Stale) {
          final Removed = _NativeTouchSlots.remove(Key);
          _NativePointers.remove(Key);
          if (Removed != null) {
            _SendNativeTouch(4, Removed.Slot, Removed.X12, Removed.Y12);
          }
        }
        if (_NativeTouchSlots.isEmpty) {
          _NativeTouchKeepalive?.cancel();
          _NativeTouchKeepalive = null;
        }
      },
    );
  }

  void _CancelAllNativeTouches() {
    _NativeTouchKeepalive?.cancel();
    _NativeTouchKeepalive = null;
    if (_NativeTouchSlots.isEmpty) return;
    final Active = Map<int, ({int Slot, int X12, int Y12, int LastMs})>.from(
      _NativeTouchSlots,
    );
    _NativeTouchSlots.clear();
    for (final Entry in Active.values) {
      _SendNativeTouch(4, Entry.Slot, Entry.X12, Entry.Y12);
    }
  }

  void _ReleaseNativeInput() {
    _NativeHoldTimer?.cancel();
    _CancelAllNativeTouches();
    _NativePointers.clear();
    _NativeMany = false;
    _NativeDrag = false;
    _NativeLongPress = false;
    _NativePinching = false;
    if (_UsingNative && _Ready) _SendNativeInput(6);
  }

  Future<void> _CommitText(String Value) async {
    if (Value.isEmpty || !_Ready) return;
    if (_UsingNative) {
      for (final Unit in Value.codeUnits) {
        if (Unit == 10) {
          _SendNativeInput(4, 28, 1);
          _SendNativeInput(4, 28, 0);
        } else if (Unit >= 32 && Unit != 127) {
          _SendNativeInput(5, Unit, 0);
        }
      }
      return;
    }
    if (_WebMounted) {
      await _Web.runJavaScript('CommitText(${jsonEncode(Value)})');
    }
  }

  static const _ExtendedScancodes = <int>{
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

  Future<void> _SendCombo(List<int> Scancodes) async {
    if (!_Ready) return;
    HapticCue.ModifierLock();
    if (_UsingNative) {
      for (final Code in Scancodes) {
        final ExtBit = _ExtendedScancodes.contains(Code) ? 2 : 0;
        _SendNativeInput(4, Code, 1 | ExtBit);
      }
      for (final Code in Scancodes.reversed) {
        final ExtBit = _ExtendedScancodes.contains(Code) ? 2 : 0;
        _SendNativeInput(4, Code, ExtBit);
      }
      return;
    }
    if (_WebMounted) {
      await _Web.runJavaScript('SendKeyCombo(${jsonEncode(Scancodes)})');
    }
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

  void _SelectResolution(_ResolutionPreset Preset) {
    HapticCue.Detent();
    _MatchPhoneResolution = Preset.IsPhoneMatch;
    _SelectedWidth = Preset.Width;
    _SelectedHeight = Preset.Height;
    _Preferred = Preset.Quality;
    _Quality = _ThermalLimit ? DesktopQuality.Economy : Preset.Quality;
    if (Preset.IsPhoneMatch) {
      // 选择「匹配当前屏幕」时始终请求主机虚拟屏匹配真实物理像素，主机无驱动时由 AllowPhysicalFallback 无缝回退实体屏
      _VirtualDisplayMode = true;
    }
    unawaited(_SaveDesktopPrefs());
    _ReconnectAfterPause(
      _VirtualDisplayMode
          ? '正在创建 ${Preset.Label} 虚拟屏…'
          : '正在切换至 ${Preset.Label}…',
    );
  }

  /// 横屏采用右侧毛玻璃滑出抽屉，竖屏自适应底部圆角面板，内置清晰 W × H 分辨率列表与独立虚拟屏切换。
  Future<void> _ShowControlPanel() async {
    HapticCue.Tap();
    _HudIdleTimer?.cancel();
    final Size = MediaQuery.sizeOf(context);
    final IsWide = Size.width > Size.height;
    if (IsWide) {
      await showGeneralDialog<void>(
        context: context,
        barrierDismissible: true,
        barrierLabel: '关闭控制面板',
        barrierColor: Colors.black45,
        transitionDuration: const Duration(milliseconds: 220),
        pageBuilder: (DialogCtx, _, _) => Align(
          alignment: Alignment.centerRight,
          child: SizedBox(
            width: (Size.width * 0.44).clamp(320.0, 384.0),
            height: Size.height,
            child: Material(
              color: _DrawerBg,
              shape: const RoundedRectangleBorder(
                borderRadius: BorderRadius.horizontal(
                  left: Radius.circular(20),
                ),
                side: BorderSide(color: _Hairline),
              ),
              clipBehavior: Clip.antiAlias,
              child: _BuildControlPanelBody(DialogCtx, IsDrawer: true),
            ),
          ),
        ),
        transitionBuilder: (_, Anim, _, Child) => SlideTransition(
          position: Anim.drive(
            Tween<Offset>(
              begin: const Offset(1, 0),
              end: Offset.zero,
            ).chain(CurveTween(curve: Curves.easeOutCubic)),
          ),
          child: Child,
        ),
      );
    } else {
      await showModalBottomSheet<void>(
        context: context,
        backgroundColor: _DrawerBg,
        showDragHandle: true,
        isScrollControlled: true,
        shape: const RoundedRectangleBorder(
          borderRadius: BorderRadius.vertical(top: Radius.circular(22)),
        ),
        builder: (SheetCtx) => FractionallySizedBox(
          heightFactor: 0.84,
          child: _BuildControlPanelBody(SheetCtx, IsDrawer: false),
        ),
      );
    }
    if (mounted) _TouchHud();
  }

  Widget _BuildQuickActionButton({
    required IconData IconValue,
    required String Label,
    required VoidCallback? OnTap,
    bool Active = false,
  }) => Expanded(
    child: InkWell(
      onTap: OnTap,
      borderRadius: BorderRadius.circular(12),
      child: Container(
        padding: const EdgeInsets.symmetric(vertical: 10),
        decoration: BoxDecoration(
          color: Active ? _UuBlue.withValues(alpha: 0.22) : _GroupBg,
          borderRadius: BorderRadius.circular(12),
          border: Border.all(
            color: Active ? _UuBlue.withValues(alpha: 0.65) : _Hairline,
          ),
        ),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            Icon(
              IconValue,
              size: 19,
              color: OnTap == null
                  ? const Color(0xFF475569)
                  : Active
                  ? const Color(0xFF60A5FA)
                  : Colors.white,
            ),
            const SizedBox(height: 4),
            Text(
              Label,
              maxLines: 1,
              overflow: TextOverflow.ellipsis,
              style: TextStyle(
                color: OnTap == null ? const Color(0xFF475569) : Colors.white70,
                fontSize: 11,
                fontWeight: FontWeight.w500,
              ),
            ),
          ],
        ),
      ),
    ),
  );

  Widget _BuildSegmentRow<T>({
    required List<(T, String)> Items,
    required T Selected,
    required ValueChanged<T> OnSelect,
  }) => Container(
    padding: const EdgeInsets.all(3),
    decoration: BoxDecoration(
      color: _GroupBg,
      borderRadius: BorderRadius.circular(11),
      border: Border.all(color: _Hairline),
    ),
    child: Row(
      children: [
        for (final Item in Items)
          Expanded(
            child: GestureDetector(
              behavior: HitTestBehavior.opaque,
              onTap: () => OnSelect(Item.$1),
              child: AnimatedContainer(
                duration: const Duration(milliseconds: 160),
                padding: const EdgeInsets.symmetric(vertical: 8),
                decoration: BoxDecoration(
                  color: Selected == Item.$1 ? _UuBlue : Colors.transparent,
                  borderRadius: BorderRadius.circular(8),
                ),
                alignment: Alignment.center,
                child: Text(
                  Item.$2,
                  style: TextStyle(
                    color: Selected == Item.$1 ? Colors.white : Colors.white70,
                    fontSize: 12.5,
                    fontWeight: Selected == Item.$1
                        ? FontWeight.w600
                        : FontWeight.w500,
                  ),
                ),
              ),
            ),
          ),
      ],
    ),
  );

  Widget _BuildControlPanelBody(
    BuildContext PanelCtx, {
    required bool IsDrawer,
  }) {
    final Presets = _BuildResolutionList();
    return StatefulBuilder(
      builder: (PanelCtx, SetLocal) => SafeArea(
        left: false,
        top: IsDrawer,
        bottom: true,
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            // 顶部标题与断开操作
            Padding(
              padding: EdgeInsets.fromLTRB(18, IsDrawer ? 14 : 4, 14, 12),
              child: Row(
                children: [
                  Expanded(
                    child: Column(
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        Text(
                          widget.Peer.Name,
                          maxLines: 1,
                          overflow: TextOverflow.ellipsis,
                          style: const TextStyle(
                            color: Colors.white,
                            fontSize: 16.5,
                            fontWeight: FontWeight.w700,
                          ),
                        ),
                        const SizedBox(height: 2),
                        ValueListenableBuilder<_DesktopTelemetry>(
                          valueListenable: _Telemetry,
                          builder: (_, Info, _) => Text(
                            Info.Stats.isNotEmpty ? Info.Stats : _Status,
                            maxLines: 1,
                            overflow: TextOverflow.ellipsis,
                            style: const TextStyle(
                              color: _Muted,
                              fontSize: 11.5,
                              fontFeatures: [FontFeature.tabularFigures()],
                            ),
                          ),
                        ),
                      ],
                    ),
                  ),
                  const SizedBox(width: 8),
                  TextButton(
                    style: TextButton.styleFrom(
                      backgroundColor: const Color(0x33EF4444),
                      foregroundColor: const Color(0xFFFCA5A5),
                      padding: const EdgeInsets.symmetric(
                        horizontal: 13,
                        vertical: 7,
                      ),
                      minimumSize: Size.zero,
                      shape: RoundedRectangleBorder(
                        borderRadius: BorderRadius.circular(999),
                      ),
                    ),
                    onPressed: () {
                      Navigator.pop(PanelCtx);
                      _ExitPage();
                    },
                    child: const Text(
                      '断开',
                      style: TextStyle(
                        fontSize: 12.5,
                        fontWeight: FontWeight.w600,
                      ),
                    ),
                  ),
                ],
              ),
            ),
            const Divider(color: _Hairline, height: 1),
            Expanded(
              child: ListView(
                padding: const EdgeInsets.fromLTRB(16, 14, 16, 20),
                children: [
                  // 快捷操作行
                  Row(
                    children: [
                      if (!widget.ViewOnly) ...[
                        _BuildQuickActionButton(
                          IconValue: _Trackpad
                              ? Icons.mouse_outlined
                              : Icons.touch_app_outlined,
                          Label: _Trackpad ? '指针' : '触控',
                          Active: !_Trackpad,
                          OnTap: !_Ready
                              ? null
                              : () {
                                  HapticCue.Detent();
                                  _ReleaseNativeInput();
                                  setState(() => _Trackpad = !_Trackpad);
                                  SetLocal(() {});
                                  unawaited(_SaveViewport());
                                  if (!_UsingNative && _WebMounted) {
                                    unawaited(
                                      _Web.runJavaScript(
                                        'PointerMode($_Trackpad)',
                                      ),
                                    );
                                  }
                                },
                        ),
                        const SizedBox(width: 8),
                        _BuildQuickActionButton(
                          IconValue: Icons.keyboard_outlined,
                          Label: '键盘',
                          Active: _InlineIme,
                          OnTap: !_Ready
                              ? null
                              : () {
                                  Navigator.pop(PanelCtx);
                                  setState(() => _InlineIme = !_InlineIme);
                                },
                        ),
                        const SizedBox(width: 8),
                      ],
                      _BuildQuickActionButton(
                        IconValue: Icons.screen_rotation_rounded,
                        Label: _Landscape ? '切竖屏' : '切横屏',
                        Active: _Landscape,
                        OnTap: () {
                          Navigator.pop(PanelCtx);
                          unawaited(_ToggleOrientation());
                        },
                      ),
                      const SizedBox(width: 8),
                      _BuildQuickActionButton(
                        IconValue: Icons.add_to_queue_rounded,
                        Label: _ExtendSecondScreen ? '副屏中' : '无线副屏',
                        Active: _ExtendSecondScreen,
                        OnTap: () {
                          HapticCue.Detent();
                          Navigator.pop(PanelCtx);
                          setState(() {
                            _ExtendSecondScreen = !_ExtendSecondScreen;
                            if (_ExtendSecondScreen) {
                              _VirtualDisplayMode = true;
                              _MatchPhoneResolution = true;
                            }
                          });
                          _ReconnectAfterPause(
                            _ExtendSecondScreen
                                ? '正在开启无线扩展副屏…'
                                : '正在切回标准远控桌面…',
                          );
                        },
                      ),
                      if (_HostHdrSupported) ...[
                        const SizedBox(width: 8),
                        _BuildQuickActionButton(
                          IconValue: Icons.hdr_on_rounded,
                          Label: _ActiveHdr10 ? 'HDR10' : 'HDR',
                          Active: _PreferHdr10,
                          OnTap: () {
                            HapticCue.Detent();
                            Navigator.pop(PanelCtx);
                            setState(() {
                              _PreferHdr10 = !_PreferHdr10;
                              if (_PreferHdr10) _PreferHevc = true;
                            });
                            _ReconnectAfterPause(
                              _PreferHdr10
                                  ? '正在开启 H.265 10-bit HDR…'
                                  : '正在切换回 SDR 色彩…',
                            );
                          },
                        ),
                      ],
                      const SizedBox(width: 8),
                      _BuildQuickActionButton(
                        IconValue: Icons.screen_rotation_alt_rounded,
                        Label: '体感瞄准',
                        Active: _GyroAim,
                        OnTap: !_Ready || !_UsingNative
                            ? null
                            : () {
                                HapticCue.Detent();
                                final Next = !_GyroAim;
                                setState(() => _GyroAim = Next);
                                SetLocal(() {});
                                NativeDesktopBridge.SetGyroAim(
                                  Next,
                                  Sensitivity: _Game?.Sensitivity ?? 1.2,
                                );
                              },
                      ),
                      const SizedBox(width: 8),
                      _BuildQuickActionButton(
                        IconValue: Icons.camera_alt_outlined,
                        Label: '截屏',
                        OnTap: !_Ready
                            ? null
                            : () async {
                                HapticCue.Detent();
                                Navigator.pop(PanelCtx);
                                await Future<void>.delayed(
                                  const Duration(milliseconds: 180),
                                );
                                final FileName =
                                    await DisplayModeBridge.CaptureScreenshot();
                                if (!mounted) return;
                                ScaffoldMessenger.of(context).showSnackBar(
                                  SnackBar(
                                    content: Text(
                                      FileName != null
                                          ? '已保存截屏至 相册/LanRemote/$FileName'
                                          : '截屏失败，请稍后重试',
                                    ),
                                    duration: const Duration(seconds: 2),
                                  ),
                                );
                              },
                      ),
                      const SizedBox(width: 8),
                      _BuildQuickActionButton(
                        IconValue: Icons.terminal_rounded,
                        Label: '纯终端',
                        OnTap: () {
                          Navigator.pop(PanelCtx);
                          _SwitchToPureTerminal();
                        },
                      ),
                    ],
                  ),
                  if (_UsingNative && _HostDisplays.length > 1) ...[
                    const SizedBox(height: 14),
                    const Text(
                      '多显示器切换',
                      style: TextStyle(
                        color: Color(0xFFB8C4D8),
                        fontSize: 12,
                        fontWeight: FontWeight.w600,
                      ),
                    ),
                    const SizedBox(height: 8),
                    Wrap(
                      spacing: 8,
                      runSpacing: 8,
                      children: [
                        for (int Index = 0; Index < _HostDisplays.length; Index++)
                          Builder(
                            builder: (_) {
                              final D = _HostDisplays[Index];
                              final Id = (D['id'] as num?)?.toInt() ?? 0;
                              final W = (D['width'] as num?)?.toInt() ?? 0;
                              final H = (D['height'] as num?)?.toInt() ?? 0;
                              final IsPrimary = D['primary'] == true;
                              final IsVirtual = D['virtual'] == true;
                              final Selected = Id == _ActiveDisplayId;
                              final Tag = IsVirtual
                                  ? '虚拟屏 $Id'
                                  : IsPrimary
                                  ? '主屏'
                                  : '副屏 ${Index + 1}';
                              return ChoiceChip(
                                label: Text('$Tag · ${W}×$H'),
                                selected: Selected,
                                selectedColor: _UuBlue.withValues(alpha: 0.28),
                                backgroundColor: _GroupBg,
                                side: BorderSide(
                                  color: Selected ? _UuBlue : _Hairline,
                                ),
                                labelStyle: TextStyle(
                                  color: Selected ? Colors.white : const Color(0xFFD6DEEE),
                                  fontSize: 12,
                                  fontWeight: Selected ? FontWeight.w600 : FontWeight.w500,
                                ),
                                onSelected: Selected || Id <= 0
                                    ? null
                                    : (_) {
                                        HapticCue.Detent();
                                        setState(() => _ActiveDisplayId = Id);
                                        SetLocal(() {});
                                        _Active?.RequestSelectDisplay(Id);
                                      },
                              );
                            },
                          ),
                      ],
                    ),
                  ],
                  const SizedBox(height: 16),

                  // 独立虚拟屏幕开关卡片
                  Container(
                    padding: const EdgeInsets.fromLTRB(14, 10, 10, 10),
                    decoration: BoxDecoration(
                      color: _GroupBg,
                      borderRadius: BorderRadius.circular(14),
                      border: Border.all(
                        color: _VirtualDisplayMode
                            ? _UuBlue.withValues(alpha: 0.6)
                            : _Hairline,
                      ),
                    ),
                    child: Row(
                      children: [
                        Expanded(
                          child: Column(
                            crossAxisAlignment: CrossAxisAlignment.start,
                            children: [
                              Row(
                                children: [
                                  const Text(
                                    '虚拟屏匹配分辨率',
                                    style: TextStyle(
                                      color: Colors.white,
                                      fontSize: 14,
                                      fontWeight: FontWeight.w600,
                                    ),
                                  ),
                                  const SizedBox(width: 6),
                                  Container(
                                    padding: const EdgeInsets.symmetric(
                                      horizontal: 6,
                                      vertical: 2,
                                    ),
                                    decoration: BoxDecoration(
                                      color: _HostVirtualDisplayReady
                                          ? _Green.withValues(alpha: 0.16)
                                          : const Color(0x22FFFFFF),
                                      borderRadius: BorderRadius.circular(5),
                                    ),
                                    child: Text(
                                      _HostVirtualDisplayReady ? '已就绪' : '回退主屏',
                                      style: TextStyle(
                                        color: _HostVirtualDisplayReady
                                            ? _Green
                                            : _Muted,
                                        fontSize: 10.5,
                                        fontWeight: FontWeight.w600,
                                      ),
                                    ),
                                  ),
                                ],
                              ),
                              const SizedBox(height: 3),
                              Text(
                                _HostVirtualDisplayReady
                                    ? '接管主屏保留所有窗口与图标，按下方 宽 × 高 无黑边显示，断开自动恢复'
                                    : '电脑未安装 SudoVDA 驱动，开启时将回退实体屏',
                                style: const TextStyle(
                                  color: _Muted,
                                  fontSize: 11.5,
                                ),
                              ),
                            ],
                          ),
                        ),
                        Switch.adaptive(
                          value: _VirtualDisplayMode,
                          activeTrackColor: _UuBlue,
                          onChanged: (V) {
                            HapticCue.Toggle(V);
                            final Phone = _PhoneMatchedResolution();
                            SetLocal(() {
                              _VirtualDisplayMode = V;
                              if (V) {
                                _MatchPhoneResolution = true;
                                _SelectedWidth = Phone.$1;
                                _SelectedHeight = Phone.$2;
                              }
                            });
                            setState(() {
                              _VirtualDisplayMode = V;
                              if (V) {
                                _MatchPhoneResolution = true;
                                _SelectedWidth = Phone.$1;
                                _SelectedHeight = Phone.$2;
                              }
                            });
                            unawaited(_SaveDesktopPrefs());
                            Navigator.pop(PanelCtx);
                            _ReconnectAfterPause(
                              V
                                  ? '正在独占创建 ${Phone.$1} × ${Phone.$2} 虚拟屏（息屏主控接管）…'
                                  : '正在恢复电脑实体显示器…',
                            );
                          },
                        ),
                      ],
                    ),
                  ),
                  const SizedBox(height: 16),

                  // 清晰 W × H 分辨率列表
                  Row(
                    mainAxisAlignment: MainAxisAlignment.spaceBetween,
                    children: [
                      const Text(
                        '分辨率',
                        style: TextStyle(
                          color: _Muted,
                          fontSize: 12,
                          fontWeight: FontWeight.w600,
                        ),
                      ),
                      Text(
                        _VirtualDisplayMode ? '虚拟屏输出规格' : '串流渲染规格',
                        style: const TextStyle(color: _Muted, fontSize: 11.5),
                      ),
                    ],
                  ),
                  const SizedBox(height: 8),
                  Container(
                    decoration: BoxDecoration(
                      color: _GroupBg,
                      borderRadius: BorderRadius.circular(14),
                      border: Border.all(color: _Hairline),
                    ),
                    clipBehavior: Clip.antiAlias,
                    child: Column(
                      children: [
                        for (var Index = 0; Index < Presets.length; ++Index) ...[
                          if (Index > 0)
                            const Divider(
                              color: _Hairline,
                              height: 1,
                              indent: 14,
                              endIndent: 14,
                            ),
                          _BuildResolutionRow(
                            Preset: Presets[Index],
                            Selected:
                                _SelectedWidth == Presets[Index].Width &&
                                _SelectedHeight == Presets[Index].Height,
                            OnTap: () {
                              Navigator.pop(PanelCtx);
                              _SelectResolution(Presets[Index]);
                            },
                          ),
                        ],
                      ],
                    ),
                  ),
                  const SizedBox(height: 16),

                  // 帧率挡位：30 / 60 / 144（屏幕不支持 144Hz 时自动显示屏幕最高刷新率）
                  const Text(
                    '帧率挡位',
                    style: TextStyle(
                      color: _Muted,
                      fontSize: 12,
                      fontWeight: FontWeight.w600,
                    ),
                  ),
                  const SizedBox(height: 8),
                  _BuildSegmentRow<int>(
                    Items: [
                      for (final Rate in _BuildFpsTiers())
                        (Rate, '$Rate Hz'),
                    ],
                    Selected: _ResolvedTargetFps(),
                    OnSelect: (Rate) {
                      if (_ResolvedTargetFps() == Rate) return;
                      HapticCue.Detent();
                      final NextTarget = Rate > 60 ? 144 : Rate;
                      SetLocal(() => _TargetFps = NextTarget);
                      setState(() => _TargetFps = NextTarget);
                      unawaited(_SaveDesktopPrefs());
                      Navigator.pop(PanelCtx);
                      _ReconnectAfterPause('正在切换至 $Rate Hz…');
                    },
                  ),
                  const SizedBox(height: 14),

                  // 码率挡位与实时滑块（局域网原生直连实时热切，无需重连）
                  Row(
                    mainAxisAlignment: MainAxisAlignment.spaceBetween,
                    children: [
                      const Text(
                        '串流码率',
                        style: TextStyle(
                          color: _Muted,
                          fontSize: 12,
                          fontWeight: FontWeight.w600,
                        ),
                      ),
                      Text(
                        _BitrateKbps == 0
                            ? '自动自适应 · 高帧优先'
                            : '${(_BitrateKbps / 1000).round()} Mbps${_UsingNative ? ' · 实时生效' : ''}',
                        style: const TextStyle(
                          color: _Muted,
                          fontSize: 11.5,
                          fontFeatures: [FontFeature.tabularFigures()],
                        ),
                      ),
                    ],
                  ),
                  const SizedBox(height: 8),
                  Wrap(
                    spacing: 7,
                    runSpacing: 7,
                    children: [
                      for (final Preset in const [
                        (0, '自动'),
                        (16000, '16M'),
                        (30000, '30M'),
                        (60000, '60M'),
                        (120000, '120M'),
                        (180000, '180M'),
                        (500000, '500M'),
                      ])
                        GestureDetector(
                          onTap: () {
                            if (_BitrateKbps == Preset.$1) return;
                            HapticCue.Detent();
                            SetLocal(() => _BitrateKbps = Preset.$1);
                            setState(() => _BitrateKbps = Preset.$1);
                            unawaited(_SaveDesktopPrefs());
                            if (_UsingNative && _Ready) {
                              if (Preset.$1 > 0) {
                                NativeDesktopBridge.SetBitrate(Preset.$1);
                              } else {
                                final AutoKbps =
                                    _SelectedWidth * _SelectedHeight >=
                                        3840 * 2160
                                    ? 60000
                                    : _SelectedWidth * _SelectedHeight >=
                                          2560 * 1440
                                    ? 42000
                                    : 24000;
                                NativeDesktopBridge.SetBitrate(AutoKbps);
                              }
                            } else if (_Ready) {
                              Navigator.pop(PanelCtx);
                              _ReconnectAfterPause('正在应用新码率…');
                            }
                          },
                          child: AnimatedContainer(
                            duration: const Duration(milliseconds: 150),
                            padding: const EdgeInsets.symmetric(
                              horizontal: 11.5,
                              vertical: 6.5,
                            ),
                            decoration: BoxDecoration(
                              color: _BitrateKbps == Preset.$1
                                  ? _UuBlue
                                  : _GroupBg,
                              borderRadius: BorderRadius.circular(10),
                              border: Border.all(
                                color: _BitrateKbps == Preset.$1
                                    ? _UuBlue
                                    : _Hairline,
                              ),
                            ),
                            child: Text(
                              Preset.$2,
                              style: TextStyle(
                                color: _BitrateKbps == Preset.$1
                                    ? Colors.white
                                    : Colors.white70,
                                fontSize: 12,
                                fontWeight: _BitrateKbps == Preset.$1
                                    ? FontWeight.w600
                                    : FontWeight.w500,
                                fontFeatures: const [
                                  FontFeature.tabularFigures(),
                                ],
                              ),
                            ),
                          ),
                        ),
                    ],
                  ),
                  const SizedBox(height: 6),
                  SliderTheme(
                    data: SliderTheme.of(PanelCtx).copyWith(
                      activeTrackColor: _UuBlue,
                      inactiveTrackColor: Colors.white12,
                      thumbColor: Colors.white,
                      overlayColor: _UuBlue.withValues(alpha: 0.2),
                      trackHeight: 3,
                    ),
                    child: Slider(
                      min: 4,
                      max: 240,
                      divisions: 236,
                      value: (_BitrateKbps == 0 ? 30.0 : _BitrateKbps / 1000.0)
                          .clamp(4.0, 240.0),
                      onChanged: (Mbps) {
                        final NextKbps = (Mbps.round() * 1000).clamp(
                          4000,
                          500000,
                        );
                        SetLocal(() => _BitrateKbps = NextKbps);
                      },
                      onChangeEnd: (Mbps) {
                        final NextKbps = (Mbps.round() * 1000).clamp(
                          4000,
                          500000,
                        );
                        HapticCue.Detent();
                        setState(() => _BitrateKbps = NextKbps);
                        unawaited(_SaveDesktopPrefs());
                        if (_UsingNative && _Ready) {
                          NativeDesktopBridge.SetBitrate(NextKbps);
                        }
                      },
                    ),
                  ),
                  const SizedBox(height: 10),

                  // 硬件编码格式（H.265 同码率清晰度提升约 45% 且更省无线带宽）
                  const Text(
                    '编码格式',
                    style: TextStyle(
                      color: _Muted,
                      fontSize: 12,
                      fontWeight: FontWeight.w600,
                    ),
                  ),
                  const SizedBox(height: 8),
                  _BuildSegmentRow<bool>(
                    Items: const [
                      (true, 'H.265 (HEVC 推荐)'),
                      (false, 'H.264 (兼容)'),
                    ],
                    Selected: _PreferHevc,
                    OnSelect: (Hevc) {
                      if (_PreferHevc == Hevc) return;
                      HapticCue.Detent();
                      SetLocal(() => _PreferHevc = Hevc);
                      setState(() => _PreferHevc = Hevc);
                      unawaited(_SaveDesktopPrefs());
                      Navigator.pop(PanelCtx);
                      _ReconnectAfterPause(
                        Hevc ? '正在切换 H.265 硬件编码…' : '正在切换 H.264 编码…',
                      );
                    },
                  ),
                  const SizedBox(height: 14),

                  // 被控端 Windows 系统 DPI 缩放（实时生效，无需断线重连，断开后自动还原）
                  ValueListenableBuilder<
                    ({int Current, int Recommended, List<int> Values})
                  >(
                    valueListenable: _HostScale,
                    builder: (_, ScaleState, _) {
                      final Options = ScaleState.Values.isNotEmpty
                          ? ScaleState.Values
                          : const [100, 125, 150, 175, 200];
                      return Column(
                        crossAxisAlignment: CrossAxisAlignment.stretch,
                        children: [
                          Row(
                            mainAxisAlignment: MainAxisAlignment.spaceBetween,
                            children: [
                              const Text(
                                '被控端系统缩放',
                                style: TextStyle(
                                  color: _Muted,
                                  fontSize: 12,
                                  fontWeight: FontWeight.w600,
                                ),
                              ),
                              Text(
                                ScaleState.Current > 0
                                    ? '当前 ${ScaleState.Current}% · 断开自动恢复'
                                    : '实时生效 · 断开自动恢复',
                                style: const TextStyle(
                                  color: _Muted,
                                  fontSize: 11,
                                  fontFeatures: [FontFeature.tabularFigures()],
                                ),
                              ),
                            ],
                          ),
                          const SizedBox(height: 8),
                          Wrap(
                            spacing: 7,
                            runSpacing: 7,
                            children: [
                              for (final Percent in Options)
                                GestureDetector(
                                  onTap: _Ready
                                      ? () {
                                          if (ScaleState.Current == Percent) {
                                            return;
                                          }
                                          HapticCue.Detent();
                                          _HostScale.value = (
                                            Current: Percent,
                                            Recommended: ScaleState.Recommended,
                                            Values: ScaleState.Values,
                                          );
                                          _Active?.RequestScreenScaleSet(
                                            Percent,
                                          );
                                        }
                                      : null,
                                  child: AnimatedContainer(
                                    duration: const Duration(milliseconds: 150),
                                    padding: const EdgeInsets.symmetric(
                                      horizontal: 12,
                                      vertical: 7,
                                    ),
                                    decoration: BoxDecoration(
                                      color: ScaleState.Current == Percent
                                          ? _UuBlue
                                          : _GroupBg,
                                      borderRadius: BorderRadius.circular(10),
                                      border: Border.all(
                                        color: ScaleState.Current == Percent
                                            ? _UuBlue
                                            : _Hairline,
                                      ),
                                    ),
                                    child: Text(
                                      ScaleState.Recommended == Percent
                                          ? '$Percent% 推荐'
                                          : '$Percent%',
                                      style: TextStyle(
                                        color: !_Ready
                                            ? const Color(0xFF475569)
                                            : ScaleState.Current == Percent
                                            ? Colors.white
                                            : Colors.white70,
                                        fontSize: 12.5,
                                        fontWeight:
                                            ScaleState.Current == Percent
                                            ? FontWeight.w600
                                            : FontWeight.w500,
                                        fontFeatures: const [
                                          FontFeature.tabularFigures(),
                                        ],
                                      ),
                                    ),
                                  ),
                                ),
                            ],
                          ),
                        ],
                      );
                    },
                  ),
                  const SizedBox(height: 14),

                  // 画面填充模式
                  const Text(
                    '画面填充',
                    style: TextStyle(
                      color: _Muted,
                      fontSize: 12,
                      fontWeight: FontWeight.w600,
                    ),
                  ),
                  const SizedBox(height: 8),
                  _BuildSegmentRow<String>(
                    Items: const [
                      ('fit', '适应画面'),
                      ('cover', '铺满全屏'),
                      ('pixel', '原始 1:1'),
                    ],
                    Selected: _DocumentMode,
                    OnSelect: (Mode) async {
                      HapticCue.Detent();
                      SetLocal(() {
                        _DocumentMode = Mode;
                        _Zoom = 1;
                      });
                      setState(() {});
                      await _ApplyViewport();
                      await _SaveViewport();
                    },
                  ),
                  const SizedBox(height: 16),

                  // 其他会话开关
                  Container(
                    decoration: BoxDecoration(
                      color: _GroupBg,
                      borderRadius: BorderRadius.circular(14),
                      border: Border.all(color: _Hairline),
                    ),
                    child: Column(
                      children: [
                        _BuildCompactSwitch(
                          Title: '电脑声音（实时低延迟音频）',
                          Value: _HostAudioEnabled,
                          OnChanged: (V) {
                            HapticCue.Toggle(V);
                            SetLocal(() => _HostAudioEnabled = V);
                            setState(() => _HostAudioEnabled = V);
                            if (_UsingNative) {
                              NativeDesktopBridge.SetAudioEnabled(V);
                            }
                            unawaited(_SaveViewport());
                          },
                        ),
                        const Divider(color: _Hairline, height: 1, indent: 14),
                        _BuildCompactSwitch(
                          Title: '双向语音麦克风（上行至电脑）',
                          Value: !_MicMuted,
                          OnChanged: _Ready
                              ? (V) async {
                                  HapticCue.Toggle(V);
                                  await _ToggleMic();
                                  if (PanelCtx.mounted) SetLocal(() {});
                                }
                              : null,
                        ),
                        const Divider(color: _Hairline, height: 1, indent: 14),
                        _BuildCompactSwitch(
                          Title: '实时性能浮窗（帧率 / 延迟 / 码率）',
                          Value: _ShowPerfHud,
                          OnChanged: (V) {
                            HapticCue.Toggle(V);
                            SetLocal(() => _ShowPerfHud = V);
                            setState(() => _ShowPerfHud = V);
                            unawaited(_SaveViewport());
                          },
                        ),
                        const Divider(color: _Hairline, height: 1, indent: 14),
                        _BuildCompactSwitch(
                          Title: '指针自动跟随',
                          Value: _Follow,
                          OnChanged: (V) async {
                            SetLocal(() => _Follow = V);
                            setState(() {});
                            await _ApplyViewport();
                            await _SaveViewport();
                          },
                        ),
                        if (!widget.ViewOnly) ...[
                          const Divider(
                            color: _Hairline,
                            height: 1,
                            indent: 14,
                          ),
                          _BuildCompactSwitch(
                            Title: '被控端隐私屏（黑屏防偷窥）',
                            Value: _PrivacyBlank,
                            OnChanged: _Ready
                                ? (V) {
                                    SetLocal(() => _PrivacyBlank = V);
                                    setState(() => _PrivacyBlank = V);
                                    _Active?.RequestPrivacy(
                                      BlankDisplay: _PrivacyBlank,
                                      LockOnDisconnect: _LockOnDisconnect,
                                    );
                                  }
                                : null,
                          ),
                          const Divider(
                            color: _Hairline,
                            height: 1,
                            indent: 14,
                          ),
                          _BuildCompactSwitch(
                            Title: '断开后自动锁屏',
                            Value: _LockOnDisconnect,
                            OnChanged: _Ready
                                ? (V) {
                                    SetLocal(() => _LockOnDisconnect = V);
                                    setState(() => _LockOnDisconnect = V);
                                    _Active?.RequestPrivacy(
                                      BlankDisplay: _PrivacyBlank,
                                      LockOnDisconnect: _LockOnDisconnect,
                                    );
                                  }
                                : null,
                          ),
                        ],
                        if (widget.Peer.Relay != null) ...[
                          const Divider(
                            color: _Hairline,
                            height: 1,
                            indent: 14,
                          ),
                          _BuildCompactSwitch(
                            Title: '使用 TURN TLS 穿透',
                            Value: _UseTls,
                            OnChanged: (V) {
                              SetLocal(() => _UseTls = V);
                              setState(() => _UseTls = V);
                              Navigator.pop(PanelCtx);
                              _ReconnectAfterPause('正在切换中继路线…');
                            },
                          ),
                        ],
                      ],
                    ),
                  ),
                  if (!widget.ViewOnly) ...[
                    const SizedBox(height: 12),
                    OutlinedButton.icon(
                      style: OutlinedButton.styleFrom(
                        backgroundColor: _GroupBg,
                        foregroundColor: Colors.white,
                        side: const BorderSide(color: _Hairline),
                        minimumSize: const Size(0, 42),
                        shape: RoundedRectangleBorder(
                          borderRadius: BorderRadius.circular(12),
                        ),
                      ),
                      onPressed: _Ready
                          ? () {
                              Navigator.pop(PanelCtx);
                              unawaited(
                                ShowGameHubSheet(
                                  Context: context,
                                  Peer: widget.Peer,
                                  Identity: widget.Identity,
                                  HighRefresh120: _TargetFps > 60,
                                  OnHighRefreshChanged: (V) {
                                    final NextTarget = V ? 144 : 60;
                                    if (_TargetFps == NextTarget) return;
                                    setState(() => _TargetFps = NextTarget);
                                    unawaited(_SaveDesktopPrefs());
                                    _ReconnectAfterPause(
                                      V ? '正在开启高刷模式…' : '正在切换至 60 Hz…',
                                    );
                                  },
                                  OnOpenOverlayConfig: () =>
                                      unawaited(_GameMenu('choose')),
                                  OnRestoreDesktopInput: () =>
                                      unawaited(_GameMenu('exit')),
                                  StatsSummary: _Telemetry.value.Stats,
                                ),
                              );
                            }
                          : null,
                      icon: const Icon(Icons.sports_esports_outlined, size: 17),
                      label: const Text('游戏虚拟键位'),
                    ),
                  ],
                  if (_Power.isNotEmpty) ...[
                    const SizedBox(height: 12),
                    Text(
                      '$_Power${_ExtendedDisplayActive ? ' · 虚拟扩展屏' : ''}',
                      textAlign: TextAlign.center,
                      style: const TextStyle(color: _Muted, fontSize: 11),
                    ),
                  ],
                ],
              ),
            ),
          ],
        ),
      ),
    );
  }

  Widget _BuildResolutionRow({
    required _ResolutionPreset Preset,
    required bool Selected,
    required VoidCallback OnTap,
  }) => InkWell(
    onTap: OnTap,
    child: Container(
      padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 11),
      color: Selected ? _UuBlue.withValues(alpha: 0.14) : Colors.transparent,
      child: Row(
        children: [
          Expanded(
            child: Row(
              children: [
                Text(
                  Preset.Label,
                  style: TextStyle(
                    color: Selected ? Colors.white : const Color(0xFFE2E8F0),
                    fontSize: 14,
                    fontWeight: Selected ? FontWeight.w700 : FontWeight.w500,
                    fontFeatures: const [FontFeature.tabularFigures()],
                  ),
                ),
                const SizedBox(width: 8),
                Flexible(
                  child: Text(
                    Preset.Note,
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: TextStyle(
                      color: Preset.IsPhoneMatch
                          ? const Color(0xFF60A5FA)
                          : _Muted,
                      fontSize: 11.5,
                    ),
                  ),
                ),
              ],
            ),
          ),
          if (Selected)
            const Icon(Icons.check_circle_rounded, color: _UuBlue, size: 18)
          else
            const SizedBox(width: 18),
        ],
      ),
    ),
  );

  Widget _BuildCompactSwitch({
    required String Title,
    required bool Value,
    required ValueChanged<bool>? OnChanged,
  }) => Padding(
    padding: const EdgeInsets.fromLTRB(14, 4, 8, 4),
    child: Row(
      children: [
        Expanded(
          child: Text(
            Title,
            style: TextStyle(
              color: OnChanged == null ? _Muted : Colors.white,
              fontSize: 13.5,
            ),
          ),
        ),
        Switch.adaptive(
          value: Value,
          activeTrackColor: _UuBlue,
          onChanged: OnChanged,
        ),
      ],
    ),
  );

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
    _MountDelay?.cancel();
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

  Widget _PillIconButton({
    required IconData IconValue,
    required String TooltipText,
    required VoidCallback? OnTap,
    bool Active = false,
  }) => Tooltip(
    message: TooltipText,
    child: InkWell(
      onTap: OnTap,
      borderRadius: BorderRadius.circular(18),
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 9, vertical: 7),
        child: Icon(
          IconValue,
          size: 18,
          color: OnTap == null
              ? const Color(0xFF475569)
              : Active
              ? const Color(0xFF60A5FA)
              : Colors.white,
        ),
      ),
    ),
  );

  /// 全屏无框连接过渡层（参考 UU 远程：桌面壁纸毛玻璃虚化 + 极简无边框状态 + 平滑淡出）。
  Widget _BuildConnectingBackdrop({required bool Connected}) {
    final Bytes = _BackdropBytes;
    return IgnorePointer(
      ignoring: Connected,
      child: AnimatedOpacity(
        opacity: Connected ? 0.0 : 1.0,
        duration: const Duration(milliseconds: 240),
        curve: Curves.easeOut,
        child: Stack(
          fit: StackFit.expand,
          children: [
            if (Bytes != null)
              ImageFiltered(
                imageFilter: ImageFilter.blur(
                  sigmaX: 28,
                  sigmaY: 28,
                  tileMode: TileMode.clamp,
                ),
                child: Image.memory(
                  Bytes,
                  fit: BoxFit.cover,
                  gaplessPlayback: true,
                ),
              )
            else
              const DecoratedBox(
                decoration: BoxDecoration(
                  gradient: RadialGradient(
                    center: Alignment(0, -0.15),
                    radius: 1.15,
                    colors: [Color(0xFF162033), Color(0xFF06080D)],
                  ),
                ),
              ),
            const DecoratedBox(
              decoration: BoxDecoration(
                gradient: LinearGradient(
                  begin: Alignment.topCenter,
                  end: Alignment.bottomCenter,
                  colors: [Color(0x66000000), Color(0x9E000000)],
                ),
              ),
            ),
            // 左上角轻量化返回按钮
            Positioned(
              top: 0,
              left: 0,
              child: SafeArea(
                minimum: const EdgeInsets.only(left: 16, top: 12),
                child: Material(
                  color: const Color(0x55000000),
                  shape: const CircleBorder(
                    side: BorderSide(color: Color(0x28FFFFFF)),
                  ),
                  child: InkWell(
                    customBorder: const CircleBorder(),
                    onTap: _ExitPage,
                    child: const SizedBox(
                      width: 38,
                      height: 38,
                      child: Icon(
                        Icons.arrow_back_ios_new_rounded,
                        color: Colors.white,
                        size: 16,
                      ),
                    ),
                  ),
                ),
              ),
            ),
            // 居中极简无框状态指示（彻底移除居中黑色方块）
            Center(
              child: Padding(
                padding: const EdgeInsets.symmetric(horizontal: 32),
                child: Column(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    if (!_Failed)
                      const SizedBox(
                        width: 24,
                        height: 24,
                        child: CircularProgressIndicator(
                          strokeWidth: 2.2,
                          color: Colors.white,
                        ),
                      )
                    else
                      const Icon(
                        Icons.wifi_off_rounded,
                        color: Colors.white70,
                        size: 28,
                      ),
                    const SizedBox(height: 14),
                    Text(
                      widget.Peer.Name,
                      maxLines: 1,
                      overflow: TextOverflow.ellipsis,
                      style: const TextStyle(
                        color: Colors.white,
                        fontSize: 17,
                        fontWeight: FontWeight.w600,
                        letterSpacing: 0.2,
                      ),
                    ),
                    const SizedBox(height: 5),
                    Text(
                      _Status,
                      textAlign: TextAlign.center,
                      style: TextStyle(
                        color: _Failed
                            ? const Color(0xFFFCA5A5)
                            : Colors.white70,
                        fontSize: 12.5,
                        height: 1.4,
                      ),
                    ),
                    if (_Failed) ...[
                      const SizedBox(height: 18),
                      Row(
                        mainAxisSize: MainAxisSize.min,
                        children: [
                          OutlinedButton(
                            style: OutlinedButton.styleFrom(
                              backgroundColor: const Color(0x44000000),
                              foregroundColor: Colors.white,
                              side: const BorderSide(color: Color(0x44FFFFFF)),
                              shape: const StadiumBorder(),
                              minimumSize: const Size(92, 38),
                            ),
                            onPressed: _ExitPage,
                            child: const Text('返回'),
                          ),
                          if (_Loaded && _Active == null) ...[
                            const SizedBox(width: 12),
                            FilledButton(
                              style: FilledButton.styleFrom(
                                backgroundColor: _UuBlue,
                                foregroundColor: Colors.white,
                                shape: const StadiumBorder(),
                                minimumSize: const Size(104, 38),
                              ),
                              onPressed: () {
                                _Resume = null;
                                _Retries = 0;
                                unawaited(_Connect());
                              },
                              child: const Text('重新连接'),
                            ),
                          ],
                        ],
                      ),
                    ],
                  ],
                ),
              ),
            ),
          ],
        ),
      ),
    );
  }

  /// 顶部轻盈毛玻璃实时性能浮窗（帧率 / 连接延迟 RTT / 实时码率），纯 ValueListenable 局部刷新零卡顿。
  Widget _BuildPerfHud(BuildContext Context) {
    final Safe = MediaQuery.paddingOf(Context);
    return Positioned(
      top: (Safe.top > 0 ? Safe.top + 4 : 10.0),
      left: (Safe.left > 0 ? Safe.left + 8 : 12.0),
      child: ValueListenableBuilder<_DesktopTelemetry>(
        valueListenable: _Telemetry,
        builder: (_, Info, _) {
          final Rtt = Info.RttMs;
          final DotColor = Rtt <= 0
              ? _Green
              : Rtt < 15
              ? _Green
              : Rtt < 40
              ? const Color(0xFFF59E0B)
              : const Color(0xFFEF4444);
          final RttText = Rtt <= 0
              ? '-- ms'
              : '${Rtt < 10 ? Rtt.toStringAsFixed(1) : Rtt.round()} ms';
          final FpsText = Info.Fps > 0 ? '${Info.Fps} FPS' : '-- FPS';
          final RateText = Info.Mbps > 0
              ? '${Info.Mbps.toStringAsFixed(1)} Mbps'
              : (_BitrateKbps > 0
                    ? '${(_BitrateKbps / 1000).round()} Mbps'
                    : '自动码率');
          return IgnorePointer(
            ignoring: false,
            child: GestureDetector(
              onTap: () => unawaited(_ShowControlPanel()),
              child: Container(
                padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 5),
                decoration: BoxDecoration(
                  color: const Color(0xA8111620),
                  borderRadius: BorderRadius.circular(999),
                  border: Border.all(color: _Hairline, width: 0.7),
                ),
                child: Row(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    Container(
                      width: 6.5,
                      height: 6.5,
                      decoration: BoxDecoration(
                        shape: BoxShape.circle,
                        color: DotColor,
                        boxShadow: [
                          BoxShadow(
                            color: DotColor.withValues(alpha: 0.65),
                            blurRadius: 5,
                          ),
                        ],
                      ),
                    ),
                    const SizedBox(width: 6),
                    Text(
                      '${Info.Width > 0 && Info.Height > 0 ? '${Info.Width}×${Info.Height}  ·  ' : ''}$FpsText  ·  $RttText  ·  $RateText${Info.Codec.isNotEmpty ? '  ·  ${Info.Codec}' : ''}',
                      style: const TextStyle(
                        color: Colors.white,
                        fontSize: 11,
                        fontWeight: FontWeight.w600,
                        letterSpacing: 0.1,
                        fontFeatures: [FontFeature.tabularFigures()],
                      ),
                    ),
                  ],
                ),
              ),
            ),
          );
        },
      ),
    );
  }

  /// 边缘可拖拽磁吸半透明控制球（空闲自动淡隐，零侵入桌面画面）。
  Widget _BuildFloatingHud(BuildContext Context) {
    final Screen = MediaQuery.sizeOf(Context);
    final Safe = MediaQuery.paddingOf(Context);
    final MinY = (Safe.top + 10).clamp(10.0, Screen.height - 60);
    final MaxY = (Screen.height - Safe.bottom - 52).clamp(MinY, Screen.height);
    final Top = (MinY + (MaxY - MinY) * _BallYRatio).clamp(MinY, MaxY);
    final EdgePad = _DockRight
        ? (Safe.right > 0 ? Safe.right + 6 : 12.0)
        : (Safe.left > 0 ? Safe.left + 6 : 12.0);

    return Positioned(
      top: Top,
      right: _DockRight ? EdgePad : null,
      left: _DockRight ? null : EdgePad,
      child: AnimatedOpacity(
        opacity: _HudDimmed && !_ToolbarExpanded ? 0.36 : 0.96,
        duration: const Duration(milliseconds: 220),
        child: GestureDetector(
          onPanUpdate: (Details) {
            final Span = (MaxY - MinY).clamp(1.0, 4000.0);
            setState(() {
              _HudDimmed = false;
              _BallYRatio = ((Top + Details.delta.dy - MinY) / Span).clamp(
                0.0,
                1.0,
              );
            });
          },
          onPanEnd: (Details) {
            final GlobalX = Details.globalPosition.dx;
            setState(() => _DockRight = GlobalX >= Screen.width * 0.5);
            _TouchHud();
          },
          child: !_ToolbarExpanded
              ? Material(
                  color: _GlassBg,
                  shape: const CircleBorder(
                    side: BorderSide(color: _Hairline),
                  ),
                  child: InkWell(
                    customBorder: const CircleBorder(),
                    onTap: () => _TouchHud(Expand: true),
                    child: SizedBox(
                      width: 38,
                      height: 38,
                      child: Stack(
                        alignment: Alignment.center,
                        children: [
                          const Icon(
                            Icons.tune_rounded,
                            color: Colors.white,
                            size: 18,
                          ),
                          Positioned(
                            right: 7,
                            top: 7,
                            child: Container(
                              width: 6,
                              height: 6,
                              decoration: const BoxDecoration(
                                shape: BoxShape.circle,
                                color: _Green,
                              ),
                            ),
                          ),
                        ],
                      ),
                    ),
                  ),
                )
              : Material(
                  color: _GlassBg,
                  shape: RoundedRectangleBorder(
                    borderRadius: BorderRadius.circular(999),
                    side: const BorderSide(color: _Hairline),
                  ),
                  child: Row(
                    mainAxisSize: MainAxisSize.min,
                    children: [
                      _PillIconButton(
                        IconValue: Icons.arrow_back_rounded,
                        TooltipText: '退出远控',
                        OnTap: _ExitPage,
                      ),
                      ValueListenableBuilder<_DesktopTelemetry>(
                        valueListenable: _Telemetry,
                        builder: (_, Info, _) => Padding(
                          padding: const EdgeInsets.only(right: 4),
                          child: Row(
                            mainAxisSize: MainAxisSize.min,
                            children: [
                              Container(
                                width: 6,
                                height: 6,
                                decoration: const BoxDecoration(
                                  shape: BoxShape.circle,
                                  color: _Green,
                                ),
                              ),
                                if (Info.Fps > 0) ...[
                                  const SizedBox(width: 4),
                                  Text(
                                    Info.RttMs > 0
                                        ? '${Info.Fps}fps · ${Info.RttMs < 10 ? Info.RttMs.toStringAsFixed(1) : Info.RttMs.round()}ms'
                                        : '${Info.Fps}fps',
                                    style: const TextStyle(
                                      color: Colors.white70,
                                      fontSize: 11,
                                      fontFeatures: [
                                        FontFeature.tabularFigures(),
                                      ],
                                    ),
                                  ),
                                ],
                              ],
                            ),
                          ),
                        ),
                        _PillIconButton(
                          IconValue: _HostAudioEnabled
                              ? Icons.volume_up_rounded
                              : Icons.volume_off_rounded,
                          TooltipText: _HostAudioEnabled ? '静音电脑声音' : '开启电脑声音',
                          Active: _HostAudioEnabled,
                          OnTap: () {
                            HapticCue.Detent();
                            final Next = !_HostAudioEnabled;
                            setState(() => _HostAudioEnabled = Next);
                            if (_UsingNative) {
                              NativeDesktopBridge.SetAudioEnabled(Next);
                            }
                            unawaited(_SaveViewport());
                            _TouchHud();
                          },
                        ),
                        if (!widget.ViewOnly) ...[
                        _PillIconButton(
                          IconValue: _Trackpad
                              ? Icons.mouse_outlined
                              : Icons.touch_app_outlined,
                          TooltipText: _Trackpad ? '指针模式' : 'Windows 触控模式',
                          Active: !_Trackpad,
                          OnTap: !_Ready
                              ? null
                              : () {
                                  HapticCue.Detent();
                                  _ReleaseNativeInput();
                                  setState(() => _Trackpad = !_Trackpad);
                                  unawaited(_SaveViewport());
                                  if (!_UsingNative && _WebMounted) {
                                    unawaited(
                                      _Web.runJavaScript(
                                        'PointerMode($_Trackpad)',
                                      ),
                                    );
                                  }
                                  _TouchHud();
                                },
                        ),
                        _PillIconButton(
                          IconValue: Icons.keyboard_outlined,
                          TooltipText: '键盘与快捷键',
                          Active: _InlineIme,
                          OnTap: _Ready
                              ? () {
                                  setState(() => _InlineIme = !_InlineIme);
                                  _TouchHud();
                                }
                              : null,
                        ),
                      ],
                      _PillIconButton(
                        IconValue: Icons.tune_rounded,
                        TooltipText: '分辨率、虚拟屏与更多',
                        OnTap: _ShowControlPanel,
                      ),
                      _PillIconButton(
                        IconValue: Icons.close_rounded,
                        TooltipText: '收起',
                        OnTap: () => setState(() {
                          _ToolbarExpanded = false;
                          _HudDimmed = true;
                        }),
                      ),
                    ],
                  ),
                ),
        ),
      ),
    );
  }

  Widget _BuildNativeVideoSurface(BuildContext Context) {
    final TextureId = _NativeTextureId;
    if (TextureId == null) return const SizedBox.shrink();
    final VideoW = _NativeWidth.toDouble().clamp(64.0, 4096.0);
    final VideoH = _NativeHeight.toDouble().clamp(64.0, 4096.0);
    final Dpr = MediaQuery.devicePixelRatioOf(Context).clamp(1.0, 4.0);
    return LayoutBuilder(
      builder: (_, Constraints) {
        final ViewW = Constraints.maxWidth.clamp(1.0, 10000.0);
        final ViewH = Constraints.maxHeight.clamp(1.0, 10000.0);
        final FitCover = _DocumentMode == 'cover';
        final FitPixel = _DocumentMode == 'pixel';
        final BaseScale = FitPixel
            ? (1.0 / Dpr)
            : FitCover
            ? (ViewW / VideoW > ViewH / VideoH ? ViewW / VideoW : ViewH / VideoH)
            : (ViewW / VideoW < ViewH / VideoH ? ViewW / VideoW : ViewH / VideoH);
        final DrawW = VideoW * BaseScale;
        final DrawH = VideoH * BaseScale;
        final OffsetX = (ViewW - DrawW) * 0.5;
        final OffsetY = (ViewH - DrawH) * 0.5;

        Offset ClampPan(Offset Candidate, double ZoomScale) {
          final ScaledW = DrawW * ZoomScale;
          final ScaledH = DrawH * ZoomScale;
          final double PanX;
          if (ScaledW <= ViewW) {
            PanX = (ViewW - ViewW * ZoomScale) * 0.5;
          } else {
            final MinX = ViewW - (OffsetX + DrawW) * ZoomScale;
            final MaxX = -OffsetX * ZoomScale;
            PanX = Candidate.dx.clamp(MinX, MaxX);
          }
          final double PanY;
          if (ScaledH <= ViewH) {
            PanY = (ViewH - ViewH * ZoomScale) * 0.5;
          } else {
            final MinY = ViewH - (OffsetY + DrawH) * ZoomScale;
            final MaxY = -OffsetY * ZoomScale;
            PanY = Candidate.dy.clamp(MinY, MaxY);
          }
          return Offset(PanX, PanY);
        }

        ({int X12, int Y12}) MapTouch12(Offset LocalPos) {
          final Tf = _NativeTransform.value;
          final CurScale = Tf.Scale;
          final BasePos = (LocalPos - Tf.Pan) / CurScale;
          final U = ((BasePos.dx - OffsetX) / DrawW).clamp(0.0, 1.0);
          final V = ((BasePos.dy - OffsetY) / DrawH).clamp(0.0, 1.0);
          return (
            X12: (U * 4095.0).round().clamp(0, 4095),
            Y12: (V * 4095.0).round().clamp(0, 4095),
          );
        }

        int? AllocTouchSlot(int PointerId, ({int X12, int Y12}) Pt, int NowMs) {
          final Existing = _NativeTouchSlots[PointerId];
          if (Existing != null) {
            _NativeTouchSlots[PointerId] = (
              Slot: Existing.Slot,
              X12: Pt.X12,
              Y12: Pt.Y12,
              LastMs: NowMs,
            );
            _SyncTouchKeepalive();
            return Existing.Slot;
          }
          final Used = {for (final V in _NativeTouchSlots.values) V.Slot};
          for (var Slot = 0; Slot < 10; ++Slot) {
            if (!Used.contains(Slot)) {
              _NativeTouchSlots[PointerId] = (
                Slot: Slot,
                X12: Pt.X12,
                Y12: Pt.Y12,
                LastMs: NowMs,
              );
              _SyncTouchKeepalive();
              return Slot;
            }
          }
          return null;
        }

        void UpdateCursor(Offset LocalPos, Offset? PrevPos) {
          final Tf = _NativeTransform.value;
          final CurScale = Tf.Scale;
          if (_Trackpad) {
            if (PrevPos != null) {
              final Step = (LocalPos - PrevPos).distance;
              // 动态速度曲线：微移精准定位 (1.15x)，快速滑动顺畅跨屏 (最高 2.35x)
              final Accel = (1.15 + (Step * 0.055)).clamp(1.15, 2.35);
              final Gain = Accel / CurScale;
              final Dx = (LocalPos.dx - PrevPos.dx) * Gain * 65535.0 / DrawW;
              final Dy = (LocalPos.dy - PrevPos.dy) * Gain * 65535.0 / DrawH;
              _NativeCursorX = (_NativeCursorX + Dx).round().clamp(0, 65535);
              _NativeCursorY = (_NativeCursorY + Dy).round().clamp(0, 65535);
            }
          } else {
            final BasePos = (LocalPos - Tf.Pan) / CurScale;
            final U = ((BasePos.dx - OffsetX) / DrawW).clamp(0.0, 1.0);
            final V = ((BasePos.dy - OffsetY) / DrawH).clamp(0.0, 1.0);
            _NativeCursorX = (U * 65535.0).round().clamp(0, 65535);
            _NativeCursorY = (V * 65535.0).round().clamp(0, 65535);
          }
          _SendNativeInput(1, _NativeCursorX, _NativeCursorY);
        }

        return Stack(
          fit: StackFit.expand,
          children: [
            Listener(
              behavior: HitTestBehavior.opaque,
              onPointerHover: (E) {
                if (E.kind == PointerDeviceKind.stylus ||
                    E.kind == PointerDeviceKind.invertedStylus) {
                  final Pt = MapTouch12(E.localPosition);
                  _SendNativePen(4, E, Pt.X12, Pt.Y12);
                }
              },
              onPointerDown: (E) {
                if (E.kind == PointerDeviceKind.stylus ||
                    E.kind == PointerDeviceKind.invertedStylus) {
                  final Pt = MapTouch12(E.localPosition);
                  _SendNativePen(1, E, Pt.X12, Pt.Y12);
                  return;
                }
                final NowMs = DateTime.now().millisecondsSinceEpoch;
                // 清理被系统边缘手势/误触吞掉抬起事件的僵尸指针，防止双指状态永久锁死
                final StalePointers = _NativePointers.entries
                    .where((Item) => NowMs - Item.value.LastMs > 8000)
                    .map((Item) => Item.key)
                    .toList();
                for (final StaleId in StalePointers) {
                  _NativePointers.remove(StaleId);
                  final StaleTouch = _NativeTouchSlots.remove(StaleId);
                  if (StaleTouch != null) {
                    _SendNativeTouch(
                      4,
                      StaleTouch.Slot,
                      StaleTouch.X12,
                      StaleTouch.Y12,
                    );
                  }
                }
                if (_NativePointers.isEmpty) {
                  _NativeMany = false;
                  _NativePinching = false;
                  _NativeLongPress = false;
                  _SyncTouchKeepalive();
                }

                final TouchMode = !_Trackpad;
                _NativePointers[E.pointer] = (
                  Pos: E.localPosition,
                  Start: E.localPosition,
                  Moved: false,
                  Scroll: 0.0,
                  LastMs: NowMs,
                );
                if (_NativePointers.length > 1) {
                  _NativeMany = true;
                  _NativePinching = false;
                  _NativeHoldTimer?.cancel();
                  final List = _NativePointers.values.toList(growable: false);
                  final A = List[0].Pos;
                  final B = List[1].Pos;
                  final Span = (A - B).distance;
                  _NativeFirstSpan = Span < 1.0 ? 1.0 : Span;
                  _NativeLastSpan = _NativeFirstSpan;
                  _NativeLastCenter = (A + B) * 0.5;
                  if (TouchMode) {
                    if (_NativeTransform.value.Scale > 1.03 || FitPixel) {
                      _CancelAllNativeTouches();
                    } else {
                      final Pt = MapTouch12(E.localPosition);
                      final Slot = AllocTouchSlot(E.pointer, Pt, NowMs);
                      if (Slot != null) {
                        _SendNativeTouch(1, Slot, Pt.X12, Pt.Y12);
                      }
                    }
                  } else if (_NativeDrag) {
                    _SendNativeInput(2, 1, 0);
                    _NativeDrag = false;
                  }
                } else {
                  if (TouchMode) {
                    // Windows 原生多点触控：直接下发 Touch Down，滚动/点击/长按右键由 Windows 原生手势引擎无缝处理
                    final Pt = MapTouch12(E.localPosition);
                    final Slot = AllocTouchSlot(E.pointer, Pt, NowMs);
                    if (Slot != null) {
                      _SendNativeTouch(1, Slot, Pt.X12, Pt.Y12);
                    }
                  } else {
                    // 触控板模式落手不强制把 PC 光标拉回中心，仅启动长按计时器
                    _NativeHoldTimer?.cancel();
                    _NativeHoldTimer = Timer(
                      const Duration(milliseconds: 420),
                      () {
                        _NativeLongPress = true;
                        if (_Ready) unawaited(HapticCue.Grab());
                      },
                    );
                  }
                }
              },
              onPointerMove: (E) {
                if (E.kind == PointerDeviceKind.stylus ||
                    E.kind == PointerDeviceKind.invertedStylus) {
                  final Pt = MapTouch12(E.localPosition);
                  _SendNativePen(2, E, Pt.X12, Pt.Y12);
                  return;
                }
                final Entry = _NativePointers[E.pointer];
                if (Entry == null) return;
                final NowMs = DateTime.now().millisecondsSinceEpoch;
                final TouchMode = !_Trackpad;
                final Dist = (E.localPosition - Entry.Start).distance;
                final Moved = Entry.Moved || Dist > 2.5;
                if (_NativeMany && Moved) _NativeMultiMoved = true;
                var Scroll = Entry.Scroll;
                final PrevPos = Entry.Pos;
                _NativePointers[E.pointer] = (
                  Pos: E.localPosition,
                  Start: Entry.Start,
                  Moved: Moved,
                  Scroll: Scroll,
                  LastMs: NowMs,
                );
                if (_NativeMany && _NativePointers.length >= 2) {
                  final List = _NativePointers.values.toList(growable: false);
                  final A = List[0].Pos;
                  final B = List[1].Pos;
                  final Span = (A - B).distance.clamp(1.0, 10000.0);
                  final Center = (A + B) * 0.5;
                  final PinchThreshold = _NativeTransform.value.Scale > 1.02 ? 0.06 : 0.13;
                  if (!_NativePinching &&
                      ((Span / _NativeFirstSpan) - 1.0).abs() > PinchThreshold) {
                    _NativePinching = true;
                    if (TouchMode) _CancelAllNativeTouches();
                  }
                  final Tf = _NativeTransform.value;
                  if (_NativePinching) {
                    final Factor = Span / _NativeLastSpan;
                    final NextScale = (Tf.Scale * Factor).clamp(1.0, 4.0);
                    final BaseFocal = (_NativeLastCenter - Tf.Pan) / Tf.Scale;
                    final RawPan = Center - BaseFocal * NextScale;
                    _NativeTransform.value = NextScale <= 1.01
                        ? (Scale: 1.0, Pan: Offset.zero)
                        : (
                            Scale: NextScale,
                            Pan: ClampPan(RawPan, NextScale),
                          );
                  } else if (Tf.Scale > 1.02 || FitPixel) {
                    final Delta = Center - _NativeLastCenter;
                    _NativeTransform.value = (
                      Scale: Tf.Scale,
                      Pan: ClampPan(Tf.Pan + Delta, Tf.Scale),
                    );
                  } else if (TouchMode) {
                    // 未进入画面捏合缩放时，直接透传双指原生 Windows 触控
                    final TouchInfo = _NativeTouchSlots[E.pointer];
                    if (TouchInfo != null) {
                      final Pt = MapTouch12(E.localPosition);
                      _NativeTouchSlots[E.pointer] = (
                        Slot: TouchInfo.Slot,
                        X12: Pt.X12,
                        Y12: Pt.Y12,
                        LastMs: NowMs,
                      );
                      _SendNativeTouch(2, TouchInfo.Slot, Pt.X12, Pt.Y12);
                    }
                  } else {
                    final Dy = E.localPosition.dy - PrevPos.dy;
                    final Dx = E.localPosition.dx - PrevPos.dx;
                    if (Dy.abs() >= Dx.abs() * 0.5) {
                      Scroll += Dy;
                      final Steps = (Scroll / 6.0).truncate();
                      if (Steps != 0) {
                        _SendNativeInput(3, (Steps * 60) & 0xFFFF, 0);
                        Scroll -= Steps * 6.0;
                      }
                      _NativePointers[E.pointer] = (
                        Pos: E.localPosition,
                        Start: Entry.Start,
                        Moved: Moved,
                        Scroll: Scroll,
                        LastMs: NowMs,
                      );
                    }
                  }
                  _NativeLastSpan = Span;
                  _NativeLastCenter = Center;
                } else if (TouchMode) {
                  final TouchInfo = _NativeTouchSlots[E.pointer];
                  if (TouchInfo != null) {
                    final Pt = MapTouch12(E.localPosition);
                    _NativeTouchSlots[E.pointer] = (
                      Slot: TouchInfo.Slot,
                      X12: Pt.X12,
                      Y12: Pt.Y12,
                      LastMs: NowMs,
                    );
                    _SendNativeTouch(2, TouchInfo.Slot, Pt.X12, Pt.Y12);
                  }
                } else if (!_NativeMany && Moved) {
                  _NativeHoldTimer?.cancel();
                  if (!_NativeDrag && _NativeLongPress) {
                    _SendNativeInput(2, 1, 1);
                    _NativeDrag = true;
                    if (_Ready) unawaited(HapticCue.Grab());
                  }
                  UpdateCursor(E.localPosition, PrevPos);
                }
              },
              onPointerUp: (E) {
                if (E.kind == PointerDeviceKind.stylus ||
                    E.kind == PointerDeviceKind.invertedStylus) {
                  final Pt = MapTouch12(E.localPosition);
                  _SendNativePen(3, E, Pt.X12, Pt.Y12);
                  return;
                }
                final Entry = _NativePointers.remove(E.pointer);
                final TouchInfo = _NativeTouchSlots.remove(E.pointer);
                if (Entry == null && TouchInfo == null) return;
                _NativeHoldTimer?.cancel();
                if (TouchInfo != null) {
                  final Pt = MapTouch12(E.localPosition);
                  _SendNativeTouch(3, TouchInfo.Slot, Pt.X12, Pt.Y12);
                  _SyncTouchKeepalive();
                } else if (Entry != null && _Trackpad) {
                  if (_NativeDrag) {
                    _SendNativeInput(2, 1, 0);
                    _NativeDrag = false;
                  } else if (!_NativeMany && !Entry.Moved) {
                    final Btn = _NativeLongPress ? 2 : 1;
                    _SendNativeInput(2, Btn, 1);
                    _SendNativeInput(2, Btn, 0);
                  } else if (_NativeMany &&
                      !_NativePinching &&
                      !_NativeMultiMoved &&
                      _NativePointers.isEmpty &&
                      !Entry.Moved) {
                    // 双指轻点触发右键（任一手指移动过则视为滚动/缩放，绝不误触右键）
                    _SendNativeInput(2, 2, 1);
                    _SendNativeInput(2, 2, 0);
                  }
                }
                if (_NativePointers.isEmpty) {
                  if (_NativePinching && _NativeTransform.value.Scale <= 1.04) {
                    _NativeTransform.value = (Scale: 1.0, Pan: Offset.zero);
                    HapticCue.Detent();
                  }
                  _CancelAllNativeTouches();
                  _NativeMany = false;
                  _NativeMultiMoved = false;
                  _NativeLongPress = false;
                  _NativePinching = false;
                }
              },
              onPointerCancel: (_) => _ReleaseNativeInput(),
              child: ColoredBox(
                color: _CanvasBg,
                child: ClipRect(
                  child: ValueListenableBuilder<({double Scale, Offset Pan})>(
                    valueListenable: _NativeTransform,
                    builder: (_, Tf, Child) {
                      final Matrix = Matrix4.identity()
                        ..translateByDouble(Tf.Pan.dx, Tf.Pan.dy, 0.0, 1.0)
                        ..scaleByDouble(Tf.Scale, Tf.Scale, 1.0, 1.0);
                      return Transform(
                        alignment: Alignment.topLeft,
                        transform: Matrix,
                        child: Child,
                      );
                    },
                    child: OverflowBox(
                      minWidth: 0,
                      maxWidth: double.infinity,
                      minHeight: 0,
                      maxHeight: double.infinity,
                      child: SizedBox(
                        width: DrawW,
                        height: DrawH,
                        child: (!_NativeHandlesCrop &&
                                (_NativeBufW > _NativeWidth ||
                                    _NativeBufH > _NativeHeight ||
                                    _NativeCropLeft > 0 ||
                                    _NativeCropTop > 0))
                            ? ClipRect(
                                child: OverflowBox(
                                  alignment: Alignment.topLeft,
                                  minWidth: DrawW * (_NativeBufW / VideoW),
                                  maxWidth: DrawW * (_NativeBufW / VideoW),
                                  minHeight: DrawH * (_NativeBufH / VideoH),
                                  maxHeight: DrawH * (_NativeBufH / VideoH),
                                  child: Transform.translate(
                                    offset: Offset(
                                      -(_NativeCropLeft / VideoW) * DrawW,
                                      -(_NativeCropTop / VideoH) * DrawH,
                                    ),
                                    child: Texture(
                                      textureId: TextureId,
                                      filterQuality: FilterQuality.low,
                                    ),
                                  ),
                                ),
                              )
                            : Texture(
                                textureId: TextureId,
                                filterQuality: FilterQuality.low,
                              ),
                      ),
                    ),
                  ),
                ),
              ),
            ),
            // 放大时在顶部居中显示轻量化倍率还原胶囊，点击一键回 1.0×
            ValueListenableBuilder<({double Scale, Offset Pan})>(
              valueListenable: _NativeTransform,
              builder: (_, Tf, _) {
                if (Tf.Scale <= 1.03) return const SizedBox.shrink();
                return Positioned(
                  top: MediaQuery.paddingOf(Context).top + 10,
                  left: 0,
                  right: 0,
                  child: Center(
                    child: Material(
                      color: _GlassBg,
                      shape: RoundedRectangleBorder(
                        borderRadius: BorderRadius.circular(999),
                        side: const BorderSide(color: _Hairline),
                      ),
                      child: InkWell(
                        borderRadius: BorderRadius.circular(999),
                        onTap: () {
                          HapticCue.Detent();
                          _NativeTransform.value = (
                            Scale: 1.0,
                            Pan: Offset.zero,
                          );
                        },
                        child: Padding(
                          padding: const EdgeInsets.symmetric(
                            horizontal: 12,
                            vertical: 5,
                          ),
                          child: Row(
                            mainAxisSize: MainAxisSize.min,
                            children: [
                              Text(
                                '${Tf.Scale.toStringAsFixed(1)}×',
                                style: const TextStyle(
                                  color: Colors.white,
                                  fontSize: 12,
                                  fontWeight: FontWeight.w600,
                                  fontFeatures: [FontFeature.tabularFigures()],
                                ),
                              ),
                              const SizedBox(width: 6),
                              const Text(
                                '还原',
                                style: TextStyle(
                                  color: Color(0xFF60A5FA),
                                  fontSize: 11.5,
                                  fontWeight: FontWeight.w600,
                                ),
                              ),
                            ],
                          ),
                        ),
                      ),
                    ),
                  ),
                );
              },
            ),
          ],
        );
      },
    );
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
                if (_InlineIme)
                  Positioned(
                    left: 0,
                    right: 0,
                    bottom: 0,
                    child: SafeArea(
                      top: false,
                      child: Container(
                        padding: const EdgeInsets.fromLTRB(12, 8, 12, 10),
                        decoration: const BoxDecoration(
                          color: _DrawerBg,
                          border: Border(top: BorderSide(color: _Hairline)),
                        ),
                        child: Column(
                          mainAxisSize: MainAxisSize.min,
                          children: [
                            SingleChildScrollView(
                              scrollDirection: Axis.horizontal,
                              child: Row(
                                children: [
                                  for (final KeyItem in const [
                                    ('Esc', [1]),
                                    ('Tab', [15]),
                                    ('Win', [91]),
                                    ('Ctrl+C', [29, 46]),
                                    ('Ctrl+V', [29, 47]),
                                    ('Alt+Tab', [56, 15]),
                                    ('退格', [14]),
                                    ('回车', [28]),
                                  ])
                                    Padding(
                                      padding: const EdgeInsets.only(right: 6),
                                      child: InkWell(
                                        onTap: () =>
                                            unawaited(_SendCombo(KeyItem.$2)),
                                        borderRadius: BorderRadius.circular(7),
                                        child: Container(
                                          padding: const EdgeInsets.symmetric(
                                            horizontal: 11,
                                            vertical: 6,
                                          ),
                                          decoration: BoxDecoration(
                                            color: _GroupBg,
                                            borderRadius: BorderRadius.circular(
                                              7,
                                            ),
                                            border: Border.all(
                                              color: _Hairline,
                                            ),
                                          ),
                                          child: Text(
                                            KeyItem.$1,
                                            style: const TextStyle(
                                              color: Colors.white,
                                              fontSize: 12,
                                              fontWeight: FontWeight.w500,
                                            ),
                                          ),
                                        ),
                                      ),
                                    ),
                                ],
                              ),
                            ),
                            const SizedBox(height: 8),
                            Row(
                              children: [
                                Expanded(
                                  child: TextField(
                                    controller: _InlineController,
                                    autofocus: true,
                                    style: const TextStyle(
                                      color: Colors.white,
                                      fontSize: 13.5,
                                    ),
                                    decoration: InputDecoration(
                                      isDense: true,
                                      filled: true,
                                      fillColor: _GroupBg,
                                      hintText: '输入文字发送到电脑…',
                                      hintStyle: const TextStyle(color: _Muted),
                                      contentPadding:
                                          const EdgeInsets.symmetric(
                                            horizontal: 12,
                                            vertical: 9,
                                          ),
                                      border: OutlineInputBorder(
                                        borderRadius: BorderRadius.circular(10),
                                        borderSide: const BorderSide(
                                          color: _Hairline,
                                        ),
                                      ),
                                      enabledBorder: OutlineInputBorder(
                                        borderRadius: BorderRadius.circular(10),
                                        borderSide: const BorderSide(
                                          color: _Hairline,
                                        ),
                                      ),
                                    ),
                                    onSubmitted: (Value) async {
                                      if (Value.isNotEmpty && _Ready) {
                                        await _CommitText(Value);
                                        _InlineController.clear();
                                      }
                                    },
                                  ),
                                ),
                                const SizedBox(width: 8),
                                FilledButton(
                                  style: FilledButton.styleFrom(
                                    backgroundColor: _UuBlue,
                                    foregroundColor: Colors.white,
                                    minimumSize: const Size(54, 38),
                                    padding: const EdgeInsets.symmetric(
                                      horizontal: 14,
                                    ),
                                  ),
                                  onPressed: () async {
                                    final Value = _InlineController.text;
                                    if (Value.isNotEmpty && _Ready) {
                                      await _CommitText(Value);
                                      _InlineController.clear();
                                    }
                                  },
                                  child: const Text('发送'),
                                ),
                              ],
                            ),
                          ],
                        ),
                      ),
                    ),
                  ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}
