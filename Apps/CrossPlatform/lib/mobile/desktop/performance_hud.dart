import 'dart:async';
import 'package:flutter/foundation.dart';
import 'package:material_ui/material_ui.dart';

/// A sample is a complete snapshot. Missing fields never inherit another path's measurements.
class DesktopTelemetry {
  const DesktopTelemetry([this.Sample = const {}, this.ReceivedAt]);
  final Map Sample;
  final DateTime? ReceivedAt;

  num? Read(String Key) {
    final Value = Sample[Key];
    return Value is num && Value.isFinite && Value >= 0 ? Value : null;
  }

  String get Path =>
      Sample['path'] is String && (Sample['path'] as String).isNotEmpty
      ? Sample['path'] as String
      : '--';
  String get Rate {
    final Bits = Read('bps');
    if (Bits == null) return '--';
    return Bits >= 1000000
        ? '${(Bits / 1000000).toStringAsFixed(1)} Mbps'
        : '${(Bits / 1000).toStringAsFixed(1)} Kbps';
  }

  String get Resolution {
    final W = Read('width'), H = Read('height');
    if (W == null || H == null || W <= 0 || H <= 0) return '--';
    return '${(W < H ? W : H).round()}P';
  }

  String _Measure(String Key, String Suffix, [int Precision = 0]) {
    final N = Read(Key);
    return N == null ? '--' : '${N.toStringAsFixed(Precision)}$Suffix';
  }

  // Keep the live strip stable. Only show fps when the renderer actually reports it.
  String get Compact => [
    _Measure('rttMs', ' ms'),
    if (Read('presentFps') != null) _Measure('presentFps', ' fps'),
    Rate,
    if (Resolution != '--') Resolution,
  ].join('   ·   ');

  String get Stats => Sample.isEmpty
      ? ''
      : "$Path · $Resolution · ${_Measure('presentFps', ' fps')} · ${_Measure('rttMs', ' ms')} · $Rate";

  String Lines(Duration? Age) {
    String Two(int N) => N.toString().padLeft(2, '0');
    return [
      if (Age == null || Age.isNegative)
        '--'
      else
        '${Two(Age.inHours)}:${Two(Age.inMinutes % 60)}:${Two(Age.inSeconds % 60)}',
      Path,
      _Measure('presentFps', ' fps'),
      Rate,
      _Measure('rttMs', ' ms'),
      _Measure('frameMs', ' ms frm.'),
      _Measure('lossPercent', '% loss', 1),
      Resolution,
    ].join('\n');
  }
}

class PerformanceHud extends StatefulWidget {
  const PerformanceHud({
    super.key,
    required this.Source,
    required this.StartedAtMs,
    this.Detailed = true,
  });
  final ValueListenable<DesktopTelemetry> Source;
  final int StartedAtMs;
  final bool Detailed;

  static bool EnabledFor(Map? Viewport) => Viewport?['showPerfHud'] == true;
  @override
  State<PerformanceHud> createState() => _PerformanceHudState();
}

class _PerformanceHudState extends State<PerformanceHud> {
  late final Timer _Timer;
  late String _Text;
  String _Read() {
    final Now = DateTime.now();
    final Current = widget.Source.value;
    final Sample =
        Current.ReceivedAt != null &&
            Now.difference(Current.ReceivedAt!) > const Duration(seconds: 2)
        ? const DesktopTelemetry()
        : Current;
    if (!widget.Detailed) return Sample.Compact;
    return Sample.Lines(
      widget.StartedAtMs <= 0
          ? null
          : Duration(
              milliseconds: Now.millisecondsSinceEpoch - widget.StartedAtMs,
            ),
    );
  }

  @override
  void initState() {
    super.initState();
    _Text = _Read();
    // Sample the latest value at most four times a second, including static frames.
    _Timer = Timer.periodic(const Duration(milliseconds: 250), (_) {
      final Next = _Read();
      if (Next != _Text) setState(() => _Text = Next);
    });
  }

  @override
  void didUpdateWidget(PerformanceHud Old) {
    super.didUpdateWidget(Old);
    if (Old.Detailed != widget.Detailed ||
        Old.Source != widget.Source ||
        Old.StartedAtMs != widget.StartedAtMs)
      _Text = _Read();
  }

  @override
  void dispose() {
    _Timer.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final Detailed = widget.Detailed;
    final Label = Text(
      _Text,
      softWrap: false,
      textAlign: TextAlign.left,
      textDirection: TextDirection.ltr,
      style: TextStyle(
        inherit: false,
        color: Detailed ? const Color(0xE6FFFFFF) : const Color(0xFFF8FAFF),
        fontFamily: Detailed ? 'monospace' : 'sans-serif',
        fontWeight: FontWeight.w500,
        fontSize: Detailed ? 12 : 12.5,
        height: Detailed ? 1.32 : 1.2,
        letterSpacing: Detailed ? 0 : .12,
        fontFeatures: const [FontFeature.tabularFigures()],
        shadows: Detailed
            ? const [
                Shadow(color: Color(0xEE000000), blurRadius: 3),
                Shadow(
                  color: Color(0xDD000000),
                  offset: Offset(0, 1),
                  blurRadius: 1,
                ),
              ]
            : null,
      ),
    );
    return IgnorePointer(
      child: RepaintBoundary(
        child: FittedBox(
          fit: BoxFit.scaleDown,
          alignment: Detailed ? Alignment.topLeft : Alignment.topCenter,
          child: Detailed
              ? Label
              : DecoratedBox(
                  decoration: BoxDecoration(
                    color: const Color(0xB21A2331),
                    borderRadius: BorderRadius.circular(16),
                  ),
                  child: Padding(
                    padding: const EdgeInsets.symmetric(
                      horizontal: 14,
                      vertical: 7,
                    ),
                    child: Label,
                  ),
                ),
        ),
      ),
    );
  }
}
