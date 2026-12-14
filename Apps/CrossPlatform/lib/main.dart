import 'dart:async';
import 'dart:io' show Platform;

import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import 'features/workspace/session_tool_app.dart';
import 'features/workspace/workspace_shell.dart';
import 'mobile/coloros_style.dart';
import 'mobile/security_gate.dart';
import 'winui3_controls.dart';
import 'workspace.dart';
import 'workspace_controller.dart';

export 'features/workspace/workspace_shell.dart' show WorkspaceScreen;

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
        SessionToolApp(Generation: Generation, Displays: Displays, Mode: Mode),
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
    _CachedLightTheme = BuildWorkspaceTheme(
      Brightness.light,
      SystemAccent: _SystemAccent,
    );
    _CachedDarkTheme = BuildWorkspaceTheme(
      Brightness.dark,
      SystemAccent: _SystemAccent,
    );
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
            if (mounted && _NativeDark == Dark) {
              unawaited(_ApplyNativeTheme(Dark));
            }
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
