import 'dart:async';
import 'dart:io' show Platform;

import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import 'quality_dialog.dart';
import 'mobile/coloros_style.dart';
import 'mobile/security_gate.dart';
import 'session_displays.dart';
import 'windows_devices_workbench.dart';
import 'windows_workspace.dart';
import 'winui3_controls.dart';
import 'workspace.dart';
import 'workspace_controller.dart';
import 'workspace_dialogs.dart';
import 'workspace_icons.dart';
import 'workspace_online.dart';
import 'workspace_pages.dart';
import 'workspace_session.dart';
import 'workspace_widgets.dart';

void main(List<String> Arguments) {
  final Mode = Arguments.contains('--theme=light')
      ? ThemeMode.light
      : Arguments.contains('--theme=system')
      ? ThemeMode.system
      : Arguments.contains('--theme=dark')
      ? ThemeMode.dark
      : Platform.isWindows
      ? ThemeMode.light
      : ThemeMode.system;
  for (final Argument in Arguments) {
    final Displays = Argument.startsWith('--display-window=');
    final Prefix = Displays ? '--display-window=' : '--quality-window=';
    if (!Argument.startsWith(Prefix)) continue;
    final Generation = int.tryParse(Argument.substring(Prefix.length));
    if (Generation != null) {
      runApp(
        MaterialApp(
          title: Displays ? '显示器' : '会话画质',
          debugShowCheckedModeBanner: false,
          localizationsDelegates: const [
            fluent.FluentLocalizations.delegate,
            DefaultMaterialLocalizations.delegate,
            DefaultWidgetsLocalizations.delegate,
          ],
          theme: _Theme(Brightness.light),
          darkTheme: _Theme(Brightness.dark),
          themeMode: Mode,
          builder: (Context, Child) {
            final Body = Child ?? const SizedBox.shrink();
            if (defaultTargetPlatform != TargetPlatform.windows) return Body;
            return fluent.FluentTheme(
              data: BuildFluentTheme(Theme.of(Context).brightness),
              child: Body,
            );
          },
          home: _SessionQualitySurface(
            Generation: Generation,
            Displays: Displays,
          ),
        ),
      );
      return;
    }
  }
  if (Platform.isAndroid || Platform.isIOS) {
    WidgetsFlutterBinding.ensureInitialized();
    unawaited(SystemChrome.setEnabledSystemUIMode(SystemUiMode.edgeToEdge));
    MobileThemeMode.value = Mode;
    unawaited(LoadMobileThemeMode());
    runApp(
      ValueListenableBuilder<ThemeMode>(
        valueListenable: MobileThemeMode,
        builder: (_, ActiveMode, _) => MaterialApp(
          title: 'LanRemote',
          debugShowCheckedModeBanner: false,
          scrollBehavior: const ColorOsScrollBehavior(),
          theme: BuildColorOsTheme(Brightness.light),
          darkTheme: BuildColorOsTheme(Brightness.dark),
          themeMode: ActiveMode,
          home: const MobileSecurityGate(),
        ),
      ),
    );
    return;
  }
  runApp(
    LanRemoteApp(
      ThemeModeValue: Mode,
      ReceiverOnly: Arguments.contains('--installed-receiver'),
    ),
  );
}

class _SessionQualitySurface extends StatefulWidget {
  const _SessionQualitySurface({
    required this.Generation,
    required this.Displays,
  });
  final int Generation;
  final bool Displays;

  @override
  State<_SessionQualitySurface> createState() => _SessionQualitySurfaceState();
}

class _SessionQualitySurfaceState extends State<_SessionQualitySurface> {
  final _Model = WorkspaceController(const Workspace());
  bool _Closing = false;

  @override
  void initState() {
    super.initState();
    unawaited(_Model.Refresh());
  }

  @override
  void dispose() {
    _Model.dispose();
    super.dispose();
  }

  Future<void> _Close() async {
    if (_Closing) return;
    _Closing = true;
    try {
      await Workspace.Channel.invokeMethod<void>('close');
    } on Exception catch (Error) {
      if (mounted) {
        ScaffoldMessenger.of(
          context,
        ).showSnackBar(SnackBar(content: Text(CommandMessage(Error))));
      }
    } finally {
      _Closing = false;
    }
  }

  @override
  Widget build(BuildContext Context) => Scaffold(
    backgroundColor: Theme.of(Context).colorScheme.surfaceContainerLowest,
    body: ListenableBuilder(
      listenable: _Model,
      builder: (Context, _) {
        if (_Model.View case final View?) {
          return CallbackShortcuts(
            bindings: {
              const SingleActivator(LogicalKeyboardKey.f11): () {
                unawaited(Workspace.Channel.invokeMethod<void>('fullscreen'));
              },
              if (View.PanelCloseF9)
                const SingleActivator(LogicalKeyboardKey.f9): _Close,
            },
            child: widget.Displays
                ? SessionDisplays(_Model, View, _Close)
                : QualityDialog(
                    _Model,
                    View.SessionQuality,
                    SessionGeneration: widget.Generation,
                    OnClose: _Close,
                  ),
          );
        }
        return Center(
          child: _Model.ConnectionIssue == null
              ? CircularProgressIndicator(
                  semanticsLabel: widget.Displays ? '正在读取显示器' : '正在读取会话画质',
                )
              : InlineNotice(
                  _Model.ConnectionIssue!,
                  Error: true,
                  ActionLabel: '关闭',
                  Action: _Close,
                ),
        );
      },
    ),
  );
}

const _Pages = ['我的设备', '本机接收', '设置', '远程协助'];
const _Icons = [
  Icons.monitor_outlined,
  Icons.screen_share_outlined,
  Icons.settings_outlined,
  Icons.handshake_outlined,
];

class _InstantPageTransitionsBuilder extends PageTransitionsBuilder {
  const _InstantPageTransitionsBuilder();

  @override
  Widget buildTransitions<T>(
    PageRoute<T> RouteValue,
    BuildContext Context,
    Animation<double> AnimationValue,
    Animation<double> SecondaryAnimation,
    Widget Child,
  ) => Child;
}

ThemeData _Theme(Brightness BrightnessValue, {Color? SystemAccent}) {
  final Dark = BrightnessValue == Brightness.dark;
  final Windows = defaultTargetPlatform == TargetPlatform.windows;
  Color Tone(int Light, int Night) => Color(Dark ? Night : Light);
  final T = FluentTokens.Of(BrightnessValue, SystemAccent: SystemAccent);
  final Accent = Windows ? T.Accent : Tone(0xff3b5bdb, 0xff6b8aff);
  final OnPrimary = Windows ? T.OnAccent : const Color(0xffffffff);
  final Surface = Windows ? T.LayerCanvas : Tone(0xfff4f6f9, 0xff11141b);
  final Rail = Windows ? T.MicaBase : Tone(0xffe9ecf2, 0xff0b0d12);
  final Field = Windows ? T.CardBg : Tone(0xffffffff, 0xff171b24);
  final ControlBg = Windows ? T.ControlBg : Field;
  final Ink = Windows ? T.Ink : Tone(0xff171a21, 0xffedf0f6);
  final Muted = Windows ? T.InkSecondary : Tone(0xff5a6373, 0xff8d96a8);
  final Edge = Windows ? T.CardStroke : Tone(0xffdde2ec, 0xff262d3b);
  final ControlEdge = Windows ? T.ControlStroke : Edge;
  final ColorsValue =
      ColorScheme.fromSeed(
        seedColor: Accent,
        brightness: BrightnessValue,
      ).copyWith(
        primary: Accent,
        onPrimary: OnPrimary,
        primaryContainer: Windows
            ? T.AccentSubtle
            : Tone(0xffddf4ff, 0xff1f3652),
        onPrimaryContainer: Windows ? Ink : Tone(0xff0969da, 0xff79c0ff),
        secondary: Windows ? Accent : null,
        secondaryContainer: Windows
            ? T.CardSecondary
            : Tone(0xffeaeef2, 0xff21262d),
        onSecondaryContainer: Ink,
        tertiary: Tone(0xff656d76, 0xff8b949e),
        surface: Surface,
        onSurface: Ink,
        onSurfaceVariant: Muted,
        outlineVariant: Edge,
        outline: Windows ? Muted : Tone(0xff8c959f, 0xFF6E7681),
        error: Windows ? T.Danger : Tone(0xffcf222e, 0xfff85149),
        errorContainer: Windows ? T.DangerBg : Tone(0xffffebe9, 0xff2d1517),
        onErrorContainer: Windows ? Ink : null,
        surfaceTint: Colors.transparent,
        surfaceContainerLowest: Field,
        surfaceContainerLow: Rail,
        surfaceContainer: Rail,
        surfaceContainerHigh: Windows
            ? T.CardSecondary
            : Tone(0xffeaeef2, 0xff21262d),
        surfaceContainerHighest: Windows
            ? T.ControlStroke
            : Tone(0xffd0d7de, 0xff30363d),
      );
  final Shape = RoundedRectangleBorder(borderRadius: BorderRadius.circular(5));
  final InputBorder BorderValue = Windows
      ? WinUiInputBorder(
          borderSide: BorderSide(color: ControlEdge, width: 1),
          BottomColor: T.ControlBottomStroke,
          BottomWidth: 1.2,
        )
      : OutlineInputBorder(
          borderRadius: BorderRadius.circular(6),
          borderSide: BorderSide(color: Edge),
        );
  final InputBorder FocusedBorderValue = Windows
      ? WinUiInputBorder(
          borderSide: BorderSide(color: ControlEdge, width: 1),
          BottomColor: Accent,
          BottomWidth: 2.0,
        )
      : OutlineInputBorder(
          borderRadius: BorderRadius.circular(6),
          borderSide: BorderSide(color: Accent, width: 1.5),
        );
  return ThemeData(
    colorScheme: ColorsValue,
    fontFamily: Windows ? 'Microsoft YaHei UI' : null,
    scaffoldBackgroundColor: Windows ? Rail : Surface,
    dividerColor: Windows ? T.DividerStroke : Edge,
    splashFactory: Windows ? NoSplash.splashFactory : null,
    highlightColor: Windows ? T.SubtlePressed : null,
    hoverColor: Windows ? T.SubtleHover : null,
    pageTransitionsTheme: Windows
        ? const PageTransitionsTheme(
            builders: {
              TargetPlatform.windows: _InstantPageTransitionsBuilder(),
            },
          )
        : null,
    // Microsoft YaHei UI 仅自带 Regular(w400) 与 Bold(w700)，切勿混用 w500/w600
    fontFamilyFallback: Windows
        ? const ['Microsoft YaHei', 'Segoe UI']
        : const ['PingFang SC', 'Noto Sans CJK SC', 'Microsoft YaHei UI'],
    textTheme: Windows
        ? TextTheme(
            headlineSmall: TextStyle(
              fontSize: 28,
              height: 1.22,
              fontWeight: FontWeight.w700,
              color: Ink,
            ),
            titleLarge: TextStyle(
              fontSize: 20,
              height: 1.3,
              fontWeight: FontWeight.w700,
              color: Ink,
            ),
            titleMedium: TextStyle(
              fontSize: 14,
              height: 1.4,
              fontWeight: FontWeight.w700,
              color: Ink,
            ),
            bodyLarge: TextStyle(
              fontSize: 14,
              height: 1.42,
              fontWeight: FontWeight.w400,
              color: Ink,
            ),
            bodyMedium: TextStyle(
              fontSize: 14,
              height: 1.42,
              fontWeight: FontWeight.w400,
              color: Ink,
            ),
            bodySmall: TextStyle(
              fontSize: 12,
              height: 1.35,
              fontWeight: FontWeight.w400,
              color: Muted,
            ),
            labelLarge: TextStyle(
              fontSize: 14,
              height: 1.35,
              fontWeight: FontWeight.w400,
              color: Ink,
            ),
            labelMedium: TextStyle(
              fontSize: 12,
              height: 1.35,
              fontWeight: FontWeight.w400,
              color: Muted,
            ),
          )
        : null,
    inputDecorationTheme: InputDecorationTheme(
      isDense: true,
      filled: true,
      fillColor: ControlBg,
      hintStyle: Windows
          ? TextStyle(color: Muted, fontSize: 14, fontWeight: FontWeight.w400)
          : null,
      border: BorderValue,
      enabledBorder: BorderValue,
      focusedBorder: FocusedBorderValue,
      contentPadding: EdgeInsets.symmetric(
        horizontal: 11,
        vertical: Windows ? 8 : 12,
      ),
    ),
    filledButtonTheme: FilledButtonThemeData(
      style: ButtonStyle(
        animationDuration: Windows ? const Duration(milliseconds: 110) : null,
        elevation: const WidgetStatePropertyAll(0),
        backgroundColor: Windows
            ? WidgetStateProperty.resolveWith((States) {
                if (States.contains(WidgetState.disabled)) {
                  return T.CardSecondary;
                }
                if (States.contains(WidgetState.pressed)) {
                  return T.AccentPressed;
                }
                if (States.contains(WidgetState.hovered)) {
                  return T.AccentHover;
                }
                return Accent;
              })
            : null,
        foregroundColor: Windows
            ? WidgetStateProperty.resolveWith((States) {
                if (States.contains(WidgetState.disabled)) {
                  return T.InkTertiary;
                }
                return OnPrimary;
              })
            : null,
        minimumSize: WidgetStatePropertyAll(Size(64, Windows ? 32 : 40)),
        padding: WidgetStatePropertyAll(
          EdgeInsets.symmetric(
            horizontal: Windows ? 14 : 18,
            vertical: Windows ? 6 : 10,
          ),
        ),
        shape: WidgetStatePropertyAll(Shape),
        textStyle: Windows
            ? const WidgetStatePropertyAll(
                TextStyle(fontSize: 13.5, fontWeight: FontWeight.w400),
              )
            : null,
      ),
    ),
    outlinedButtonTheme: OutlinedButtonThemeData(
      style: ButtonStyle(
        animationDuration: Windows ? const Duration(milliseconds: 110) : null,
        elevation: const WidgetStatePropertyAll(0),
        backgroundColor: Windows
            ? WidgetStateProperty.resolveWith((States) {
                if (States.contains(WidgetState.disabled)) {
                  return T.CardSecondary;
                }
                if (States.contains(WidgetState.pressed)) {
                  return T.ControlPressed;
                }
                if (States.contains(WidgetState.hovered)) {
                  return T.ControlHover;
                }
                return ControlBg;
              })
            : null,
        foregroundColor: Windows ? WidgetStatePropertyAll(Ink) : null,
        minimumSize: WidgetStatePropertyAll(Size(64, Windows ? 32 : 40)),
        padding: WidgetStatePropertyAll(
          EdgeInsets.symmetric(
            horizontal: Windows ? 14 : 18,
            vertical: Windows ? 6 : 10,
          ),
        ),
        side: Windows
            ? WidgetStatePropertyAll(BorderSide(color: ControlEdge, width: 1))
            : null,
        shape: WidgetStatePropertyAll(Shape),
        textStyle: Windows
            ? const WidgetStatePropertyAll(
                TextStyle(fontSize: 13.5, fontWeight: FontWeight.w400),
              )
            : null,
      ),
    ),
    textButtonTheme: TextButtonThemeData(
      style: ButtonStyle(
        animationDuration: Windows ? const Duration(milliseconds: 110) : null,
        foregroundColor: Windows ? WidgetStatePropertyAll(Accent) : null,
        minimumSize: WidgetStatePropertyAll(Size(48, Windows ? 32 : 36)),
        padding: WidgetStatePropertyAll(
          EdgeInsets.symmetric(horizontal: Windows ? 11 : 12),
        ),
        shape: WidgetStatePropertyAll(Shape),
        textStyle: Windows
            ? const WidgetStatePropertyAll(
                TextStyle(fontSize: 13.5, fontWeight: FontWeight.w400),
              )
            : null,
      ),
    ),
    segmentedButtonTheme: SegmentedButtonThemeData(
      style: ButtonStyle(
        animationDuration: Windows ? Duration.zero : null,
        shape: WidgetStatePropertyAll(Shape),
        minimumSize: WidgetStatePropertyAll(Size(0, Windows ? 32 : 36)),
        side: WidgetStatePropertyAll(BorderSide(color: ControlEdge)),
        padding: const WidgetStatePropertyAll(
          EdgeInsets.symmetric(horizontal: 12),
        ),
        foregroundColor: WidgetStateProperty.resolveWith(
          (States) => States.contains(WidgetState.selected)
              ? (Windows ? OnPrimary : ColorsValue.onPrimaryContainer)
              : Ink,
        ),
        backgroundColor: WidgetStateProperty.resolveWith(
          (States) => States.contains(WidgetState.selected)
              ? (Windows ? Accent : ColorsValue.primaryContainer)
              : ControlBg,
        ),
        textStyle: Windows
            ? const WidgetStatePropertyAll(
                TextStyle(fontSize: 13.5, fontWeight: FontWeight.w400),
              )
            : null,
      ),
    ),
    dialogTheme: DialogThemeData(
      backgroundColor: Field,
      surfaceTintColor: Colors.transparent,
      shape: RoundedRectangleBorder(
        borderRadius: BorderRadius.circular(Windows ? 8 : 12),
      ),
    ),
    popupMenuTheme: Windows
        ? PopupMenuThemeData(
            color: Field,
            surfaceTintColor: Colors.transparent,
            elevation: 8,
            shadowColor: Colors.black.withValues(alpha: Dark ? 0.5 : 0.14),
            shape: RoundedRectangleBorder(
              side: BorderSide(color: Edge),
              borderRadius: BorderRadius.circular(8),
            ),
          )
        : null,
    navigationBarTheme: NavigationBarThemeData(
      backgroundColor: Rail,
      indicatorColor: ColorsValue.secondaryContainer,
    ),
  );
}

class LanRemoteApp extends StatefulWidget {
  const LanRemoteApp({
    super.key,
    this.WorkspaceValue = const Workspace(),
    this.ThemeModeValue = ThemeMode.system,
    this.ReceiverOnly = false,
  });
  final Workspace WorkspaceValue;
  final ThemeMode ThemeModeValue;
  final bool ReceiverOnly;

  @override
  State<LanRemoteApp> createState() => _LanRemoteAppState();
}

class _LanRemoteAppState extends State<LanRemoteApp> {
  static const _Channel = MethodChannel('lanremote/appearance');
  late ThemeMode _Mode = widget.ThemeModeValue;
  Color? _SystemAccent;
  Color? _CachedThemeAccent;
  bool _ThemesBuilt = false;
  late ThemeData _CachedLightTheme;
  late ThemeData _CachedDarkTheme;
  late FluentTokens _CachedLightTokens;
  late FluentTokens _CachedDarkTokens;
  bool? _NativeDark;
  bool _Saving = false;
  String? _Issue;
  int _Revision = 0;

  void _EnsureThemeCache() {
    if (_ThemesBuilt && _CachedThemeAccent == _SystemAccent) return;
    _CachedThemeAccent = _SystemAccent;
    _CachedLightTheme = _Theme(Brightness.light, SystemAccent: _SystemAccent);
    _CachedDarkTheme = _Theme(Brightness.dark, SystemAccent: _SystemAccent);
    _CachedLightTokens = FluentTokens.Of(
      Brightness.light,
      SystemAccent: _SystemAccent,
    );
    _CachedDarkTokens = FluentTokens.Of(
      Brightness.dark,
      SystemAccent: _SystemAccent,
    );
    _ThemesBuilt = true;
  }

  bool get _Windows => defaultTargetPlatform == TargetPlatform.windows;

  @override
  void initState() {
    super.initState();
    if (_Windows) {
      _Channel.setMethodCallHandler(_HandleAppearancePush);
      unawaited(_LoadAppearance());
      unawaited(_LoadAccent());
      unawaited(_LoadTransparency());
    }
  }

  @override
  void dispose() {
    if (_Windows) {
      _Channel.setMethodCallHandler(null);
    }
    super.dispose();
  }

  Future<void> _HandleAppearancePush(MethodCall Call) async {
    if (Call.method != 'systemChanged' || !mounted) return;
    final Args = Call.arguments;
    if (Args is Map) {
      final Transparent = Args['transparency'];
      if (Transparent is bool && WinUiSystemTransparency.value != Transparent) {
        WinUiSystemTransparency.value = Transparent;
      }
      final AccentVal = Args['accent'];
      if (AccentVal is int) {
        final NextColor = Color(AccentVal);
        if (_SystemAccent != NextColor) {
          setState(() => _SystemAccent = NextColor);
        }
      }
    }
  }

  Future<void> _LoadTransparency() async {
    try {
      final Value = await _Channel.invokeMethod<bool>('transparency');
      if (mounted && Value != null) {
        WinUiSystemTransparency.value = Value;
      }
    } on Exception {
      // Fallback to opaque surface when runner doesn't support transparency.
    }
  }

  Future<void> _LoadAccent() async {
    try {
      final Value = await _Channel.invokeMethod<int>('accent');
      if (mounted && Value != null) {
        setState(() => _SystemAccent = Color(Value));
      }
    } on Exception {
      // Fallback to default Windows 11 blue accent.
    }
  }

  Future<void> _LoadAppearance() async {
    final Revision = _Revision;
    try {
      final Stored = await _Channel.invokeMethod<String>('read');
      final Mode = switch (Stored) {
        'light' => ThemeMode.light,
        'dark' => ThemeMode.dark,
        'system' => ThemeMode.system,
        _ => widget.ThemeModeValue,
      };
      if (mounted && _Revision == Revision && _Mode != Mode) {
        setState(() => _Mode = Mode);
      }
    } on Exception {
      // The system theme remains usable if a profile or older runner cannot read preferences.
    }
  }

  Future<void> _SwitchAppearance(ThemeMode Mode) async {
    if (_Saving || Mode == _Mode) return;
    ++_Revision;
    setState(() {
      _Issue = null;
      _Saving = true;
    });
    try {
      await _Channel.invokeMethod<void>('write', Mode.name);
      if (mounted) setState(() => _Mode = Mode);
    } on Exception catch (Error) {
      if (mounted) setState(() => _Issue = CommandMessage(Error));
    } finally {
      if (mounted) setState(() => _Saving = false);
    }
  }

  Future<void> _ApplyNativeTheme(bool Dark) async {
    try {
      await _Channel.invokeMethod<void>('apply', Dark);
    } on Exception {
      // The Flutter surface can still honor its theme without a native session window.
    }
  }

  @override
  Widget build(BuildContext Context) {
    _EnsureThemeCache();
    return MaterialApp(
      debugShowCheckedModeBanner: false,
      title: 'LanRemote',
      localizationsDelegates: const [
        fluent.FluentLocalizations.delegate,
        DefaultMaterialLocalizations.delegate,
        DefaultWidgetsLocalizations.delegate,
      ],
      theme: _CachedLightTheme,
      darkTheme: _CachedDarkTheme,
      themeMode: _Mode,
      themeAnimationDuration: _Windows ? Duration.zero : kThemeAnimationDuration,
      builder: (Context, Child) {
        final BrightnessValue = Theme.of(Context).brightness;
        final Dark = BrightnessValue == Brightness.dark;
        final Tokens = Dark ? _CachedDarkTokens : _CachedLightTokens;
        if (_Windows && _NativeDark != Dark) {
          _NativeDark = Dark;
          WidgetsBinding.instance.addPostFrameCallback((_) {
            if (mounted && _NativeDark == Dark)
              unawaited(_ApplyNativeTheme(Dark));
          });
        }
        return ValueListenableBuilder<bool>(
          valueListenable: WinUiSystemTransparency,
          builder: (Context, Transparent, _) => FluentTokensScope(
            Tokens: Tokens,
            TransparentBackdrop: Transparent,
            child: fluent.FluentTheme(
              data: BuildFluentTheme(
                BrightnessValue,
                SystemAccent: _SystemAccent,
                TransparentBackdrop: Transparent,
              ),
              child: Child!,
            ),
          ),
        );
      },
      home: WorkspaceScreen(
        WorkspaceValue: widget.WorkspaceValue,
        Appearance: _Mode,
        ChangeAppearance: _Windows && !_Saving ? _SwitchAppearance : null,
        AppearanceIssue: _Issue,
        ReceiverOnly: widget.ReceiverOnly,
      ),
    );
  }
}

class WorkspaceScreen extends StatefulWidget {
  const WorkspaceScreen({
    super.key,
    this.WorkspaceValue = const Workspace(),
    this.Appearance = ThemeMode.system,
    this.ChangeAppearance,
    this.AppearanceIssue,
    this.ReceiverOnly = false,
  });
  final Workspace WorkspaceValue;
  final ThemeMode Appearance;
  final ValueChanged<ThemeMode>? ChangeAppearance;
  final String? AppearanceIssue;
  final bool ReceiverOnly;

  @override
  State<WorkspaceScreen> createState() => _WorkspaceScreenState();
}

class _WorkspaceScreenState extends State<WorkspaceScreen>
    with WidgetsBindingObserver {
  late final _Model = WorkspaceController(widget.WorkspaceValue);
  final _Search = TextEditingController();
  final _SearchFocus = FocusNode(debugLabel: '设备搜索');
  late int _Page = widget.ReceiverOnly ? 1 : 0;
  late final Set<int> _VisitedWindowsPages = <int>{widget.ReceiverOnly ? 1 : 0};
  String? _WindowsDeviceId;
  bool _BrowseWindowsDevices = false;
  bool _DialogOpen = false;
  int _PanelRevision = 0;
  String? _LastPanel;
  ({String Panel, int Generation})? _PendingPanel, _VisiblePanel;
  Object? _DismissedNotice;
  Object? _WindowsNotice;
  int _NoticePage = 0;
  Map<String, String>? _LastConnect;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _Model.addListener(_Changed);
    unawaited(_Model.Refresh());
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState StateValue) {
    if (StateValue == AppLifecycleState.resumed) {
      unawaited(_Model.Refresh());
      _SchedulePanel();
    }
  }

  void _Changed() {
    final View = _Model.View;
    if (View != null) {
      if (_Page == 1 && !View.SupportsHosting) _Page = 0;
      final Panel = View.OpenPanel;
      if ((Panel == 'quality' || Panel == 'files') &&
          View.OpenPanelRevision > 0 &&
          (View.OpenPanelRevision > _PanelRevision ||
              (View.OpenPanelRevision == _PanelRevision &&
                  Panel != _LastPanel))) {
        _PanelRevision = View.OpenPanelRevision;
        _LastPanel = Panel;
        final Request = (Panel: Panel!, Generation: View.Generation);
        _PendingPanel = Request == _VisiblePanel ? null : Request;
      }
      if (defaultTargetPlatform == TargetPlatform.windows) {
        if (View.DesktopDevices.isEmpty) {
          _WindowsDeviceId = null;
          _BrowseWindowsDevices = false;
          if (_Search.text.isNotEmpty) _Search.clear();
        }
        // 同一条快照可能随设备、会话和倒计时刷新。仅在收到新结果时记录来源页。
        final Identity = _NoticeIdentity(View);
        if (Identity != _WindowsNotice) {
          _WindowsNotice = Identity;
          _NoticePage = _Page;
          _DismissedNotice = null;
        }
      } else if (View.Status.isEmpty &&
          (View.ErrorCode == null || View.ErrorCode == 'ok')) {
        _DismissedNotice = null;
      }
    }
    setState(() {});
    _SchedulePanel();
  }

  void _SchedulePanel() {
    if (_PendingPanel == null || _DialogOpen) return;
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (!mounted || _DialogOpen || _PendingPanel == null) return;
      final Lifecycle = WidgetsBinding.instance.lifecycleState;
      if (Lifecycle == AppLifecycleState.paused ||
          Lifecycle == AppLifecycleState.hidden)
        return;
      final Request = _PendingPanel!;
      _PendingPanel = null;
      final View = _Model.View!;
      if (!View.Ready || View.Generation != Request.Generation) return;
      if (Request.Panel == 'files') {
        _OpenFiles();
      } else if (!View.Hosting) {
        _Dialog(
          (_) => QualityDialog(
            _Model,
            View.SessionQuality,
            SessionGeneration: View.Generation,
          ),
          Panel: 'quality',
        );
      }
    });
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _Model.removeListener(_Changed);
    _Model.dispose();
    _Search.dispose();
    _SearchFocus.dispose();
    super.dispose();
  }

  Future<void> _Dialog(
    WidgetBuilder Builder, {
    String Area = 'dialog',
    String? Panel,
    bool AllowHostControl = false,
  }) async {
    if (_DialogOpen || !mounted) return;
    _DialogOpen = true;
    if (Panel != null)
      _VisiblePanel = (Panel: Panel, Generation: _Model.View!.Generation);
    bool Engaged = false;
    try {
      if (!AllowHostControl || _Model.View?.Hosting != true) {
        await _Model.Bridge.Command('localDialog', {'engaged': true});
        Engaged = true;
      }
      if (mounted)
        await showDialog<bool>(
          context: context,
          barrierColor: MediaQuery.highContrastOf(context)
              ? null
              : Theme.of(context).brightness == Brightness.dark
              ? const Color(0x9c080a12)
              : const Color(0x661c2033),
          builder: (Context) => Builder(Context),
          barrierLabel: '关闭对话框',
        );
    } on Exception catch (Error) {
      _Model.Report(Area, CommandMessage(Error));
    } finally {
      if (Engaged) {
        try {
          await _Model.Bridge.Command('localDialog', {'engaged': false});
        } on Exception catch (Error) {
          _Model.Report(Area, CommandMessage(Error));
        }
      }
      _VisiblePanel = null;
      _DialogOpen = false;
      if (mounted && _PendingPanel != null) {
        setState(() {});
        _SchedulePanel();
      }
    }
  }

  void _OpenFiles() {
    final View = _Model.View!;
    _Dialog((_) => FileTransferDialog(_Model, View.Generation), Panel: 'files');
  }

  void _Add([RemoteDevice? Device]) {
    _LastConnect = null;
    _Dialog((_) => AddDeviceDialog(_Model, Device: Device), Area: 'devices');
  }

  Future<void> _SignInToDevices() async {
    await _Dialog((_) => AccountDialog(_Model), Area: 'account');
  }

  void _PageTo(int Next) {
    if (widget.ReceiverOnly) return;
    if (_Page != Next) setState(() => _Page = Next);
    if (Next == 1 && _Model.View?.InstalledReception == true) {
      unawaited(_Model.Run('accept', 'openInstalledReceiver'));
    }
  }

  void _ShowWindowsDevice(RemoteDevice Device) {
    _Search.clear();
    setState(() {
      _WindowsDeviceId = Device.Id;
      _BrowseWindowsDevices = false;
      _Page = 0;
    });
  }

  void _ShowWindowsDirectory() {
    setState(() {
      _BrowseWindowsDevices = true;
      _Page = 0;
    });
  }

  void _OpenWindowsPage(int Page) {
    if (Page == 0 && _BrowseWindowsDevices) {
      setState(() => _BrowseWindowsDevices = false);
    }
    _PageTo(Page);
  }

  void _FocusSearch() {
    if (_Model.View == null ||
        (defaultTargetPlatform == TargetPlatform.windows &&
            _Model.View!.DesktopDevices.isEmpty))
      return;
    _PageTo(0);
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted) _SearchFocus.requestFocus();
    });
    WidgetsBinding.instance.scheduleFrame();
  }

  void _Manage(RemoteDevice Device, String Action) {
    final Scope = 'device-${Device.Id}';
    final Data = {'id': Device.Id};
    switch (Action) {
      case 'connect':
        if (!_Model.View!.CanConnect) return;
        if (!Device.Trusted &&
            !Device.Account &&
            !(Device.TrustedLanDirect && Device.Nearby)) {
          _Add(Device);
          return;
        }
        _LastConnect = Data;
        _Model.Run(Scope, 'connect', Data);
      case 'pin':
        _Model.Run(Scope, 'pin', {...Data, 'enabled': !Device.Pinned});
      case 'details':
        final Time = Device.LastConnected > 0
            ? DateTime.fromMillisecondsSinceEpoch(Device.LastConnected * 1000)
            : null;
        _Dialog(
          (_) => InfoDialog(
            Device.Name,
            Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              mainAxisSize: MainAxisSize.min,
              children: [
                Fact('系统', Device.System),
                if (Device.Address.isNotEmpty) Fact('连接地址', Device.Address),
                if (Device.Account) Fact('账号状态', Device.Availability),
                if (Device.Trusted || Device.Account) ...[
                  if (Device.Trusted && _Model.View!.SupportsHosting)
                    Fact('访问本机', Device.Direct ? '允许直接连接' : '每次确认'),
                  Fact(
                    '上次连接',
                    Time == null
                        ? '尚未连接'
                        : '${Time.year}年${Time.month}月${Time.day}日',
                  ),
                  Fact('设备证书指纹', Device.Id),
                ],
              ],
            ),
          ),
          Area: Scope,
          AllowHostControl: true,
        );
      case 'rename' || 'address':
        final Rename = Action == 'rename';
        var Value = Rename ? Device.Name : Device.Address;
        _Dialog(
          (_) => CommandDialog(
            Title: Rename ? '设备备注' : '通过 IPv4 连接',
            Action: Rename ? '保存' : '连接',
            FieldsValue: (Submit) => TextFormField(
              initialValue: Value,
              autofocus: true,
              decoration: InputDecoration(labelText: Rename ? '名称' : '远端 IPv4'),
              onChanged: (TextValue) => Value = TextValue,
              onFieldSubmitted: (_) => Submit(),
            ),
            Submit: () async {
              if (!Rename && Value.trim().isEmpty) return '请输入对方的局域网 IPv4。';
              final Args = {
                ...Data,
                (Rename ? 'name' : 'address'): Value.trim(),
              };
              if (!Rename) _LastConnect = Args;
              return _Model.Submit(Rename ? 'rename' : 'connect', Args);
            },
          ),
          Area: Scope,
          AllowHostControl: Rename,
        );
      case 'direct' || 'revoke':
        final Revoke = Action == 'revoke';
        if (!Revoke && Device.Direct) {
          _Model.Run(Scope, 'direct', {...Data, 'enabled': false});
          return;
        }
        _Dialog(
          (_) => CommandDialog(
            Title: Revoke ? '撤销 ${Device.Name} 的信任？' : '允许直接访问本机？',
            Action: Revoke ? '撤销' : '允许',
            FieldsValue: (_) => Text(
              Revoke
                  ? '当前连接会结束，下次连接需要重新配对。'
                  : '开启接收时，${Device.Name} 可以直接远控本机。你可以随时撤销。',
            ),
            Submit: () =>
                _Model.Submit(Action, {...Data, if (!Revoke) 'enabled': true}),
          ),
          Area: Scope,
        );
      case 'accountRemove':
        _Dialog(
          (_) => CommandDialog(
            Title: '从账号移出设备？',
            Action: '移出',
            FieldsValue: (_) =>
                Text('将结束 ${Device.Name} 的账号会话。再次使用账号连接时，需在该设备重新登录。'),
            Submit: () => _Model.Submit('accountRemove', Data),
          ),
          Area: Scope,
        );
    }
  }

  void _ShowDiagnostics() => _Dialog(
    (_) => InfoDialog(
      '连接诊断',
      ListenableBuilder(
        listenable: _Model,
        builder: (_, _) {
          final Current = _Model.View!;
          return Column(
            mainAxisSize: MainAxisSize.min,
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              Fact('本机', Current.Machine),
              Fact('局域网接口', Current.Interface),
              Fact('会话阶段', Current.Phase),
              Fact('会话代次', Current.Generation.toString()),
              Fact('状态代码', Current.ErrorCode ?? ''),
              Fact('服务消息', Current.Status),
            ],
          );
        },
      ),
    ),
    Area: 'settings',
  );

  Object _NoticeIdentity(WorkspaceSnapshot View) =>
      (View.ErrorCode, View.Status, View.PairedDevice, View.Generation);

  Widget _Feedback(WorkspaceSnapshot View) {
    final Code = View.ErrorCode;
    final Name = View.PairedDevice;
    final Identity = _NoticeIdentity(View);
    final Windows = defaultTargetPlatform == TargetPlatform.windows;
    if (Identity == _DismissedNotice ||
        View.Approval != null ||
        (Windows && _NoticePage != _Page && !View.Active)) {
      return const SizedBox.shrink();
    }
    final Fallback = switch (Code) {
      'paired' => Name == null || Name.isEmpty ? '设备已配对。' : '$Name 已配对。',
      'pairing-confirmation' when !View.Adding =>
        Name == null || Name.isEmpty ? '请在对方设备上确认配对。' : '等待 $Name 确认配对。',
      'pairing-expired' => '添加码已过期，请对方生成新码。',
      'pairing-replayed' => '添加码已使用。已配对设备可直接连接，再次配对请使用新码。',
      'pairing-cancelled' => '已取消配对请求。',
      'peer-offline' => '对方已离线。请对方开启接收，待服务注册后重试。',
      'authorization' => '请求未获批准。请对方核对请求后重试。',
      'trust' => '设备身份未通过验证。请与对方核对设备并重新配对。',
      'desktop' => '对方桌面暂不可用。请对方解锁电脑并开启接收。',
      'peer-unavailable' => '被控端暂时无法准备画面。请确认对方已解锁并开启接收，然后重试。',
      'media' => '画面连接中断。请确认对端桌面仍可用，再重试。',
      'network' => '无法连接对方。请检查网络和接收开关后重试。',
      'operation' => Windows ? '操作未完成。' : '操作未完成，可在「设置」查看连接诊断。',
      null when !View.SupportsEvents && View.Status.isNotEmpty => View.Status,
      _ => null,
    };
    if (Fallback == null) return const SizedBox.shrink();
    final Failed =
        Code != null &&
        !const {
          'paired',
          'pairing-confirmation',
          'pairing-cancelled',
        }.contains(Code);
    final ProductStatus = View.Status.split('详情 ').first.trim();
    final Message =
        (Failed || Code == 'pairing-cancelled') &&
            RegExp(r'[\u3400-\u9fff]').hasMatch(ProductStatus)
        ? ProductStatus
        : Fallback;
    final Matches = View.Devices.where(
      (D) => D.Trusted && (D.Id == Name || D.Name == Name),
    );
    final Paired = Code == 'paired' && Matches.length == 1
        ? Matches.first
        : null;
    final LastConnect = _LastConnect;
    String? ActionLabel;
    VoidCallback? Action;
    if (View.CanConnect) {
      if (Paired != null) {
        ActionLabel = '连接';
        Action = () => _Manage(Paired, 'connect');
      } else if (Code == 'pairing-expired' || Code == 'pairing-replayed') {
        ActionLabel = '输入新码';
        Action = () => _Add();
      } else if (Code == 'trust') {
        ActionLabel = '重新配对';
        Action = () => _Add();
      } else if (Failed &&
          LastConnect != null &&
          View.Devices.any(
            (D) =>
                (D.Trusted || D.Account || (D.TrustedLanDirect && D.Nearby)) &&
                D.Id == LastConnect['id'],
          )) {
        ActionLabel = '重试';
        Action = () =>
            _Model.Run('device-${LastConnect['id']}', 'connect', LastConnect);
      } else if (Code == 'peer-offline' && View.SupportsHub) {
        ActionLabel = '查看服务设置';
        Action = Windows
            ? () => _Dialog((_) => HubDialog(_Model), Area: 'settings')
            : () => _PageTo(2);
      } else if (Code == 'network' || Code == 'authorization') {
        ActionLabel = '重新添加';
        Action = () => _Add();
      }
    }
    if (Windows && Code == 'operation' && Action == null) {
      ActionLabel = '查看诊断';
      Action = _ShowDiagnostics;
    }
    return InlineNotice(
      Message,
      Error: Failed,
      IconValue: Code == 'paired'
          ? Icons.check_circle_outline
          : Icons.info_outline,
      ActionLabel: ActionLabel,
      Action: Action,
      Dismiss: () => setState(() => _DismissedNotice = Identity),
    );
  }

  Widget _Status(WorkspaceSnapshot? View) {
    final Label = View == null
        ? '接收状态待获取'
        : View.Accepting
        ? '接收已开启'
        : '接收已关闭';
    final ColorsValue = Theme.of(context).colorScheme;
    return TextButton.icon(
      onPressed: () => _PageTo(1),
      icon: Icon(
        Icons.circle,
        size: 9,
        color: View?.Accepting == true
            ? ColorsValue.primary
            : ColorsValue.outline,
      ),
      label: Text(Label, style: TextStyle(color: ColorsValue.onSurface)),
    );
  }

  Widget _Brand(BuildContext Context) => Row(
    mainAxisSize: MainAxisSize.min,
    children: [
      Icon(
        Icons.desktop_windows_outlined,
        size: 20,
        color: Theme.of(Context).colorScheme.primary,
      ),
      const SizedBox(width: 8),
      const Flexible(
        child: Text(
          'LanRemote',
          maxLines: 1,
          overflow: TextOverflow.ellipsis,
          style: TextStyle(fontWeight: FontWeight.w600),
        ),
      ),
    ],
  );

  Widget _Sidebar(BuildContext Context, List<int> Pages) {
    final ColorsValue = Theme.of(Context).colorScheme;
    return Material(
      color: ColorsValue.surfaceContainerLow,
      child: SizedBox(
        width: 188,
        child: Padding(
          padding: const EdgeInsets.fromLTRB(10, 18, 10, 10),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              Padding(
                padding: const EdgeInsets.only(left: 10, bottom: 18),
                child: _Brand(Context),
              ),
              for (final I in Pages)
                ListTile(
                  dense: true,
                  contentPadding: const EdgeInsets.symmetric(horizontal: 10),
                  leading: Icon(_Icons[I], size: 20),
                  title: Text(_Pages[I]),
                  selected: _Page == I,
                  selectedColor: ColorsValue.primary,
                  selectedTileColor: ColorsValue.secondaryContainer,
                  shape: RoundedRectangleBorder(
                    borderRadius: BorderRadius.circular(6),
                  ),
                  onTap: () => _PageTo(I),
                ),
              const Spacer(),
              const Divider(),
              if (_Model.View?.SupportsHosting != false) _Status(_Model.View),
              if (_Model.View case final View?)
                Center(
                  child: Text(
                    View.Machine,
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: Theme.of(Context).textTheme.bodySmall?.copyWith(
                      color: ColorsValue.onSurfaceVariant,
                    ),
                  ),
                ),
            ],
          ),
        ),
      ),
    );
  }

  Widget _Body(
    BuildContext Context,
    bool Desktop, {
    bool Windowed = false,
    bool DeviceRail = false,
    int? OverridePage,
  }) {
    final ActivePage = OverridePage ?? _Page;
    final View = _Model.View;
    final Horizontal = Windowed
        ? WinUiPage.Gutter(Context)
        : Desktop
        ? 24.0
        : 16.0;
    final Session = View == null
        ? null
        : SessionArea(
            _Model,
            Windowed: Windowed,
            OpenFiles: _OpenFiles,
            Fingerprint: (Value) => _Dialog(
              (_) => InfoDialog('对方的证书指纹', SelectableText(Value)),
              Area: 'approval',
            ),
          );
    if (Windowed && ActivePage == 0 && View != null && !widget.ReceiverOnly) {
      return WindowsDevicesWorkbench(
        Model: _Model,
        Search: _Search,
        FocusValue: _SearchFocus,
        SelectedId: _WindowsDeviceId,
        Browse: _BrowseWindowsDevices,
        DeviceRail: DeviceRail,
        Select: _ShowWindowsDevice,
        ShowDirectory: _ShowWindowsDirectory,
        Add: () => _Add(),
        Receive: () => _PageTo(1),
        SignIn:
            View.Account != null &&
                (View.Account!['user'] as String? ?? '').isEmpty
            ? _SignInToDevices
            : null,
        Manage: _Manage,
        SessionBanner: Session,
        FeedbackBanner: _Feedback(View),
        ConnectionIssueBanner: _Model.ConnectionIssue != null
            ? InlineNotice(
                _Model.ConnectionIssue!,
                Error: true,
                ActionLabel: '重试',
                Action: _Model.Refresh,
              )
            : null,
      );
    }
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        if (!Desktop)
          Material(
            color: Theme.of(Context).colorScheme.surfaceContainerLow,
            child: Padding(
              padding: EdgeInsets.symmetric(
                horizontal: 16,
                vertical: View?.SupportsHosting == false ? 8 : 0,
              ),
              child: Row(
                children: [
                  Expanded(child: _Brand(Context)),
                  if (View?.SupportsHosting != false) _Status(View),
                ],
              ),
            ),
          ),
        if (Windowed)
          Padding(
            padding: EdgeInsets.fromLTRB(
              Horizontal,
              WinUiPage.Top,
              Horizontal,
              WinUiPage.HeaderGap,
            ),
            child: Center(
              child: ConstrainedBox(
                constraints: const BoxConstraints(
                  maxWidth: WinUiPage.MaxWidth,
                  minHeight: 32,
                ),
                child: Row(
                  children: [
                    Expanded(child: WinUiPage.Title(Context, _Pages[ActivePage])),
                    if (widget.ReceiverOnly)
                      WinUiButton(
                        Label: '返回主窗口',
                        OnPressed: () =>
                            _Model.Run('accept', 'closeInstalledReceiver'),
                      ),
                  ],
                ),
              ),
            ),
          )
        else
          Padding(
            padding: EdgeInsets.fromLTRB(Horizontal, 12, Horizontal, 10),
            child: PageHeading(
              _Pages[ActivePage],
              Prominent: false,
              Action: widget.ReceiverOnly
                  ? TextButton.icon(
                      onPressed: () =>
                          _Model.Run('accept', 'closeInstalledReceiver'),
                      icon: const Icon(Icons.arrow_back),
                      label: const Text('返回主窗口'),
                    )
                  : ActivePage == 0 && View != null && View.Devices.isNotEmpty
                  ? FilledButton.icon(
                      onPressed: View.CanConnect ? () => _Add() : null,
                      icon: const WorkspaceIcon(Icons.add, SizeValue: 18),
                      label: const Text('添加设备'),
                    )
                  : null,
            ),
          ),
        Expanded(
          child: CustomScrollView(
            key: PageStorageKey(ActivePage),
            slivers: [
              SliverPadding(
                padding: EdgeInsets.fromLTRB(Horizontal, 0, Horizontal, 28),
                sliver: SliverToBoxAdapter(
                  child: Center(
                    child: ConstrainedBox(
                      constraints: BoxConstraints(
                        maxWidth: Windowed
                            ? WinUiPage.MaxWidth
                            : double.infinity,
                      ),
                      child: Column(
                        crossAxisAlignment: CrossAxisAlignment.stretch,
                        children: [
                          if (_Model.ConnectionIssue case final Issue?)
                            InlineNotice(
                              Issue,
                              Error: true,
                              ActionLabel: '重试',
                              Action: _Model.Refresh,
                            ),
                          if (View == null &&
                              ActivePage == 1 &&
                              !widget.ReceiverOnly &&
                              _Model.InstalledReceiverAvailableOnError) ...[
                            Align(
                              alignment: Alignment.centerLeft,
                              child: FilledButton(
                                onPressed: _Model.Busy('accept')
                                    ? null
                                    : () => _Model.Run(
                                        'accept',
                                        'openInstalledReceiver',
                                      ),
                                child: const Text('打开被控端管理'),
                              ),
                            ),
                            CommandIssue(_Model, 'accept'),
                          ],
                          if (View == null && _Model.ConnectionIssue == null)
                            const LinearProgressIndicator(
                              semanticsLabel: '正在读取设备状态',
                            ),
                          CommandIssue(_Model, 'dialog'),
                          if (View != null) ...[
                            if (Windowed) Session!,
                            if (ActivePage == 1) ...[
                              ReceiveControls(
                                _Model,
                                Windowed: Windowed,
                                RevokeMobile: widget.ReceiverOnly
                                    ? null
                                    : _Manage,
                                ConfigureHub: () => _Dialog(
                                  (_) => HubDialog(_Model, Enable: true),
                                  Area: 'code',
                                ),
                              ),
                              if (widget.ReceiverOnly)
                                ReceiverPeers(
                                  _Model,
                                  Revoke: (Device) => _Manage(Device, 'revoke'),
                                ),
                            ],
                            if (ActivePage == 3 && View.Assistance != null)
                              AssistanceControls(
                                _Model,
                                Receive: () => _PageTo(1),
                                Configure: () => _Dialog(
                                  (_) => HubDialog(_Model, Enable: true),
                                  Area: 'assistance',
                                ),
                              ),
                            if (!Windowed) Session!,
                            _Feedback(View),
                          ],
                          if (View != null && ActivePage == 2) ...[
                            CommandIssue(_Model, 'settings'),
                            SettingsRows(
                              _Model,
                              Windowed: Windowed,
                              Appearance: widget.Appearance,
                              ChangeAppearance: widget.ChangeAppearance,
                              AppearanceIssue: widget.AppearanceIssue,
                              Account: View.Account == null
                                  ? null
                                  : AccountControls(
                                      _Model,
                                      SignIn: _SignInToDevices,
                                      Configure: _SignInToDevices,
                                    ),
                              Hub: () => _Dialog(
                                (_) => HubDialog(_Model),
                                Area: 'settings',
                              ),
                              Certificate: () => _Dialog(
                                (_) => InfoDialog(
                                  '本机证书指纹',
                                  SelectableText(
                                    View.Hub['localPin'] as String? ?? '',
                                  ),
                                ),
                                Area: 'settings',
                              ),
                              Technical: _ShowDiagnostics,
                            ),
                          ],
                        ],
                      ),
                    ),
                  ),
                ),
              ),
              if (View != null && ActivePage == 0)
                SliverPadding(
                  padding: EdgeInsets.fromLTRB(Horizontal, 0, Horizontal, 24),
                  sliver: DevicesSliver(
                    _Model,
                    Search: _Search,
                    FocusValue: _SearchFocus,
                    Add: () => _Add(),
                    Receive: () => _PageTo(1),
                    Manage: _Manage,
                    SignIn:
                        View.Account != null &&
                            (View.Account!['user'] as String? ?? '').isEmpty
                        ? _SignInToDevices
                        : null,
                    Windowed: Windowed,
                  ),
                ),
            ],
          ),
        ),
      ],
    );
  }

  @override
  Widget build(BuildContext Context) => CallbackShortcuts(
    bindings: {
      const SingleActivator(LogicalKeyboardKey.keyF, control: true):
          _FocusSearch,
      const SingleActivator(LogicalKeyboardKey.keyF, meta: true): _FocusSearch,
      if (!widget.ReceiverOnly)
        const SingleActivator(LogicalKeyboardKey.keyN, control: true): () {
          if (_Model.View?.CanConnect == true) _Add();
        },
      const SingleActivator(LogicalKeyboardKey.f5): () {
        if (_Model.View != null) _Model.Run('devices', 'discover');
      },
      const SingleActivator(LogicalKeyboardKey.escape): () {
        if (_SearchFocus.hasFocus) {
          _Search.clear();
          _SearchFocus.unfocus();
        }
      },
    },
    child: FocusScope(
      autofocus: true,
      child: LayoutBuilder(
        builder: (Context, Bounds) {
          final Desktop = Bounds.maxWidth >= 760;
          final Pages = widget.ReceiverOnly
              ? [1]
              : [
                  0,
                  if (_Model.View?.Assistance != null) 3,
                  if (_Model.View?.SupportsHosting != false) 1,
                  2,
                ];
          if (defaultTargetPlatform == TargetPlatform.windows) {
            final View = _Model.View;
            final Desktops = View?.DesktopDevices ?? const <RemoteDevice>[];
            final OnlineCount = Desktops.where(
              (D) => D.Nearby || D.AccountOnline,
            ).length;
            final ActiveSessionLabel = View != null && View.Ready
                ? (View.Hosting ? '正在被远控' : '远控会话中')
                : null;
            return ValueListenableBuilder<bool>(
              valueListenable: WinUiSystemTransparency,
              builder: (Context, Transparent, _) => Scaffold(
                backgroundColor: Transparent ? Colors.transparent : null,
                body: WindowsWorkspace(
                  Destinations: [
                    for (final I in Pages)
                      (Id: I, Icon: _Icons[I], Title: _Pages[I]),
                  ],
                  Selected: _Page,
                  OnSelect: _OpenWindowsPage,
                  Accepting: View?.Accepting == true,
                  OnlineCount: OnlineCount,
                  ActiveSessionLabel: ActiveSessionLabel,
                  HasSelectedDeviceEntry: _Page == 0 && Desktops.isNotEmpty,
                  DeviceEntries: widget.ReceiverOnly || Desktops.isEmpty
                      ? null
                      : WindowsDeviceEntries(
                          Devices: Desktops,
                          Search: _Search,
                          FocusValue: _SearchFocus,
                          SelectedId: _Page == 0 && !_BrowseWindowsDevices
                              ? _WindowsDeviceId ?? Desktops.firstOrNull?.Id
                              : null,
                          ShowAll: _Page == 0 && _BrowseWindowsDevices,
                          Select: _ShowWindowsDevice,
                          ShowDirectory: _ShowWindowsDirectory,
                        ),
                  Content: (DeviceRail) {
                    _VisitedWindowsPages.add(_Page);
                    final ActiveIndex = Pages.indexOf(_Page);
                    return _WinUiPageDeck(
                      ActiveIndex: ActiveIndex < 0 ? 0 : ActiveIndex,
                      Children: [
                        for (final PageId in Pages)
                          _VisitedWindowsPages.contains(PageId)
                              ? RepaintBoundary(
                                  key: ValueKey('win-page-$PageId'),
                                  child: _Body(
                                    Context,
                                    true,
                                    Windowed: true,
                                    DeviceRail: DeviceRail,
                                    OverridePage: PageId,
                                  ),
                                )
                              : const SizedBox.shrink(),
                      ],
                    );
                  },
                ),
              ),
            );
          }
          return Scaffold(
            body: SafeArea(
              child: Desktop
                  ? Row(
                      crossAxisAlignment: CrossAxisAlignment.stretch,
                      children: [
                        _Sidebar(Context, Pages),
                        const VerticalDivider(width: 1),
                        Expanded(child: _Body(Context, true)),
                      ],
                    )
                  : _Body(Context, false),
            ),
            bottomNavigationBar: Desktop
                ? null
                : NavigationBar(
                    height: 62,
                    selectedIndex: Pages.indexOf(_Page),
                    onDestinationSelected: (Index) => _PageTo(Pages[Index]),
                    destinations: [
                      for (final I in Pages)
                        NavigationDestination(
                          icon: Icon(_Icons[I], size: 21),
                          label: _Pages[I],
                        ),
                    ],
                  ),
          );
        },
      ),
    ),
  );
}

/// 懒加载保活页面栈 + 130ms WinUI 3 GPU 合成微入场动效：切页不销毁状态、不重解码壁纸，丝滑无卡顿。
class _WinUiPageDeck extends StatefulWidget {
  const _WinUiPageDeck({required this.ActiveIndex, required this.Children});

  final int ActiveIndex;
  final List<Widget> Children;

  @override
  State<_WinUiPageDeck> createState() => _WinUiPageDeckState();
}

class _WinUiPageDeckState extends State<_WinUiPageDeck>
    with SingleTickerProviderStateMixin {
  late final AnimationController _Anim = AnimationController(
    vsync: this,
    duration: const Duration(milliseconds: 130),
    value: 1.0,
  );
  late final Animation<double> _Opacity = CurvedAnimation(
    parent: _Anim,
    curve: Curves.easeOutCubic,
  );
  late final Animation<Offset> _Slide = Tween<Offset>(
    begin: const Offset(0, 0.012),
    end: Offset.zero,
  ).animate(CurvedAnimation(parent: _Anim, curve: Curves.easeOutCubic));

  @override
  void didUpdateWidget(covariant _WinUiPageDeck Old) {
    super.didUpdateWidget(Old);
    if (Old.ActiveIndex != widget.ActiveIndex) {
      _Anim.forward(from: 0.0);
    }
  }

  @override
  void dispose() {
    _Anim.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) => FadeTransition(
    opacity: _Opacity,
    child: SlideTransition(
      position: _Slide,
      child: IndexedStack(index: widget.ActiveIndex, children: widget.Children),
    ),
  );
}
