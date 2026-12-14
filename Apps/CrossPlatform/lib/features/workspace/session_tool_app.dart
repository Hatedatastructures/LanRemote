import 'dart:async';

import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import '../../quality_dialog.dart';
import '../../session_displays.dart';
import '../../winui3_controls.dart';
import '../../workspace.dart';
import '../../workspace_controller.dart';
import '../../workspace_widgets.dart';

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

ThemeData BuildWorkspaceTheme(
  Brightness BrightnessValue, {
  Color? SystemAccent,
}) {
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

class SessionToolApp extends StatelessWidget {
  const SessionToolApp({
    super.key,
    required this.Generation,
    required this.Displays,
    required this.Mode,
  });

  final int Generation;
  final bool Displays;
  final ThemeMode Mode;

  @override
  Widget build(BuildContext Context) => MaterialApp(
    title: Displays ? '显示器' : '会话画质',
    debugShowCheckedModeBanner: false,
    localizationsDelegates: const [
      fluent.FluentLocalizations.delegate,
      DefaultMaterialLocalizations.delegate,
      DefaultWidgetsLocalizations.delegate,
    ],
    theme: BuildWorkspaceTheme(Brightness.light),
    darkTheme: BuildWorkspaceTheme(Brightness.dark),
    themeMode: Mode,
    builder: (Context, Child) {
      final Body = Child ?? const SizedBox.shrink();
      if (defaultTargetPlatform != TargetPlatform.windows) return Body;
      return fluent.FluentTheme(
        data: BuildFluentTheme(Theme.of(Context).brightness),
        child: Body,
      );
    },
    home: _SessionQualitySurface(Generation: Generation, Displays: Displays),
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
