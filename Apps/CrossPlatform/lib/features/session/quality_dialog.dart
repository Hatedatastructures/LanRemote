import 'dart:math' as math;

import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:material_ui/material_ui.dart';

import '../../workspace.dart';
import '../../workspace_controller.dart';
import '../../workspace_dialogs.dart';
import '../../workspace_widgets.dart';
import 'quality_helpers.dart';
import 'quality_sections.dart';

class QualityDialog extends StatefulWidget {
  const QualityDialog(
    this.Model,
    this.Initial, {
    super.key,
    required this.SessionGeneration,
    this.OnClose,
  });
  final WorkspaceController Model;
  final WorkspaceQuality Initial;
  final int SessionGeneration;
  final VoidCallback? OnClose;

  @override
  State<QualityDialog> createState() => _QualityDialogState();
}

class _QualityDialogState extends State<QualityDialog> {
  late final _Original = widget.Initial.FieldsValue;
  late final _Numbers = {
    for (final KeyValue in QualityFieldLabels.keys)
      KeyValue: TextEditingController(
        text: FormatQualityNumber(KeyValue, _Original[KeyValue] as int),
      ),
  };
  late String _Size = widget.Initial.SizeMode == 'fixed'
      ? FixedQualityChoice(widget.Initial.Width, widget.Initial.Height)
      : widget.Initial.SizeMode;
  late int _Rate = QualityFrameRates.contains(widget.Initial.Fps)
      ? widget.Initial.Fps
      : 0;
  late String _Codec = widget.Initial.Codec, _Color = widget.Initial.ColorValue;
  late bool _Software = widget.Initial.Software,
      _Virtual = widget.Initial.VirtualDisplay;
  late bool _AdaptFps = widget.Initial.AdaptFps,
      _AdaptSize = widget.Initial.AdaptSize,
      _AdaptBitrate = widget.Initial.AdaptBitrate;
  late bool _LimitNetwork = widget.Initial.MaxKbps != 0;
  late bool _BitrateFollowsFormat =
      widget.Initial.BitrateKbps ==
          BitrateForQualityFormat(
            widget.Initial.Width,
            widget.Initial.Height,
            widget.Initial.Fps,
            widget.Initial.Codec,
          ) ||
      (_LocalQualityPath &&
          widget.Initial.BitrateKbps == _RecommendedBitrate(Initial: true));

  bool get _WindowsBitrate => QualityWindowsBitrate();

  bool get _LocalQualityPath =>
      _WindowsBitrate && widget.Model.View?.LocalQualityPath == true;

  String get _SizeMode =>
      _Size == 'viewport' || _Size == 'source' ? _Size : 'fixed';

  // Older Windows and Linux bridges accept different codec requests.
  // An explicit list from native takes precedence, including an empty list.
  Set<String> get _Codecs =>
      widget.Model.View?.QualityCodecs?.toSet() ??
      {
        'h264',
        if (defaultTargetPlatform == TargetPlatform.windows) 'av1',
        widget.Initial.Codec,
      };

  @override
  void dispose() {
    for (final Field in _Numbers.values) {
      Field.dispose();
    }
    super.dispose();
  }

  String? get _Unavailable {
    final View = widget.Model.View;
    if (View == null ||
        !View.Ready ||
        View.Hosting ||
        View.Generation != widget.SessionGeneration) {
      return '本次会话已结束或正在重新连接，请关闭此面板。';
    }
    if (View.VideoTransition.isNotEmpty) return View.VideoTransition;
    if (_Codecs.isEmpty) return '本机尚无可用的视频编码配置。';
    return null;
  }

  int? _Read(String KeyValue) =>
      ParseQualityNumber(KeyValue, _Numbers[KeyValue]!.text);

  void _Write(String KeyValue, int Value) =>
      _Numbers[KeyValue]!.text = FormatQualityNumber(KeyValue, Value);

  int? _RecommendedBitrate({bool Initial = false}) {
    final Quality = widget.Initial;
    final Width = Initial ? Quality.Width : _Read('width') ?? 0;
    final Height = Initial ? Quality.Height : _Read('height') ?? 0;
    final Fps = Initial ? Quality.Fps : _Read('fps') ?? 0;
    if (!InQualitySizeRange(Width, Height) || Fps < 15 || Fps > 240) {
      return null;
    }
    final View = widget.Model.View;
    final Size = _WindowsBitrate && View != null
        ? ExpectedQualitySize(View, Width, Height, Virtual: _Virtual)
        : null;
    final Suggested = BitrateForQualityFormat(
      Size?.$1 ?? Width,
      Size?.$2 ?? Height,
      Fps,
      Initial ? Quality.Codec : _Codec,
      LocalPath: _LocalQualityPath,
    );
    final NetworkKbps = Initial
        ? Quality.MaxKbps
        : _LimitNetwork
        ? _Read('maxKbps') ?? 0
        : 0;
    return NetworkKbps >= 1000
        ? math.min(Suggested, NetworkKbps * 4 ~/ 5)
        : Suggested;
  }

  void _UpdateBitrateForFormat() {
    if (!widget.Initial.HasAdaptBitrate ||
        !_AdaptBitrate ||
        !_BitrateFollowsFormat) {
      return;
    }
    final Suggested = _RecommendedBitrate();
    if (Suggested != null) _Write('bitrateKbps', Suggested);
  }

  void _SetCodec(String Codec) {
    _Codec = Codec;
    if (Codec == 'av1') {
      _Software = false;
    } else {
      _Color = 'sdr';
      if (QualityNeedsAv1(_Read('width') ?? 1920, _Read('height') ?? 1080) &&
          _SizeMode == 'fixed') {
        _SetSize('1080p');
      }
      if ((_Read('fps') ?? 60) > 60) _SetRate(60);
      if (!_WindowsBitrate && (_Read('bitrateKbps') ?? 50000) > 50000) {
        _Write('bitrateKbps', 50000);
      }
    }
    if (_SizeMode != 'fixed') {
      _SetSize(_Size, AllowAutomaticCodec: false);
    } else {
      _UpdateBitrateForFormat();
    }
  }

  void _SetSize(String Choice, {bool AllowAutomaticCodec = true}) {
    final View = widget.Model.View!;
    var Pixels = QualitySizePresets[Choice];
    final Reported = switch (Choice) {
      'viewport' => (View.ViewerWidth, View.ViewerHeight),
      'source' when widget.SessionGeneration == View.Generation => (
        View.SourceWidth,
        View.SourceHeight,
      ),
      _ => null,
    };
    final Requested = Pixels ?? Reported;
    if (AllowAutomaticCodec &&
        Requested != null &&
        _Codec == 'h264' &&
        !_Software &&
        QualityNeedsAv1(Requested.$1, Requested.$2) &&
        View.HostAv1 == true &&
        CanUseQualityAv1(_Codecs, View)) {
      _Codec = 'av1';
    }
    if (Reported != null) {
      final Fitted = FitQualityToCodec(
        Reported.$1,
        Reported.$2,
        Initial: widget.Initial,
        Software: _Software,
        Codec: _Codec,
      );
      if (CanRequestQualitySize(
        View: View,
        Width: Fitted.$1,
        Height: Fitted.$2,
        Virtual: _Virtual,
        Software: _Software,
        Codec: _Codec,
        Codecs: _Codecs,
      )) {
        Pixels = Fitted;
      }
    }
    if (Pixels != null) {
      final (Width, Height) = Pixels;
      _Write('width', Width);
      _Write('height', Height);
      if (Width * Height == 7680 * 4320 && (_Read('fps') ?? 0) > 120) {
        _Write('fps', 120);
        _Rate = 120;
      }
      if (Choice == 'viewport' && !widget.Initial.HasSizeMode) {
        Choice = FixedQualityChoice(Width, Height);
      }
    }
    _Size = Choice;
    _UpdateBitrateForFormat();
  }

  void _SetRate(int Rate) {
    _Rate = Rate;
    if (Rate == 0) return;
    final View = widget.Model.View!;
    if (Rate > 60 &&
        _Codec == 'h264' &&
        !_Software &&
        View.HostAv1 == true &&
        CanUseQualityAv1(_Codecs, View)) {
      _Codec = 'av1';
    }
    _Write('fps', Rate);
    _UpdateBitrateForFormat();
  }

  Future<String?> _Save() async {
    if (_Unavailable case final Reason?) return Reason;
    final Q = widget.Initial;
    final Values = <String, Object>{
      'codec': _Codec,
      'color': _Color,
      'software': _Software,
      'virtualDisplay': _Virtual,
      if (Q.HasSizeMode) 'sizeMode': _SizeMode,
      if (Q.HasAdaptSize) 'adaptSize': _AdaptSize,
      if (Q.HasAdaptFps) 'adaptFps': _AdaptFps,
      if (Q.HasAdaptBitrate) 'adaptBitrate': _AdaptBitrate,
    };
    for (final KeyValue in _Numbers.keys) {
      if (KeyValue == 'maxKbps' && _WindowsBitrate && !_LimitNetwork) {
        Values[KeyValue] = 0;
        continue;
      }
      final N = _Read(KeyValue);
      if (N == null || N < 0 || (N == 0 && KeyValue != 'maxKbps')) {
        return QualityUsesMbps(KeyValue)
            ? '请检查${QualityNumberLabel(KeyValue)}，最多支持三位小数。'
            : '请检查${QualityNumberLabel(KeyValue)}，输入有效的整数。';
      }
      Values[KeyValue] = N;
    }
    if (!_Codecs.contains(_Codec)) return '当前设备无法请求此编码，请重新选择。';
    final Width = Values['width'] as int, Height = Values['height'] as int;
    if (Width.isOdd || Height.isOdd) return '宽度和高度都应为偶数。';
    if (!InQualitySizeRange(Width, Height)) {
      return '尺寸超出范围，请输入支持的偶数宽高，最高为 8K。';
    }
    final Pixels = Width * Height, Fps = Values['fps'] as int;
    if (Pixels == 7680 * 4320 && Fps > 120) return '8K 画质最高支持 120 帧/秒，请降低帧率。';
    final View = widget.Model.View!;
    if (QualitySourceLimit(View, Width, Height, Fps, Virtual: _Virtual)
        case final Reason?) {
      return Reason;
    }
    if (_Codec == 'h264' && (QualityNeedsAv1(Width, Height) || Fps > 60)) {
      return '此档位需要 AV1。请在分辨率下方切换编码，或降低规格。';
    }
    final MaxFps = (_Codec == 'av1' || _Codec == 'hevc') ? 240 : 60;
    if (Fps < 15 || Fps > MaxFps) return '当前编码的帧率范围为 15 至 $MaxFps。';
    if (Pixels == 7680 * 4320 &&
        !CanRequestQualitySize(
          View: View,
          Width: Width,
          Height: Height,
          Virtual: _Virtual,
          Software: _Software,
          Codec: _Codec,
          Codecs: _Codecs,
        )) {
      return '被控端需要原生 8K 显示器才能应用该档位。';
    }
    if (Pixels * Fps > 4278190080) return '该尺寸超过 AV1 的像素速率上限，请降低帧率。';
    if (_Software && (Width > 1280 || Height > 720 || Fps > 30)) {
      return '软件兼容模式最高支持 1280 × 720、30 帧/秒。';
    }
    if (_Codec == 'av1' && !CanUseQualityAv1(_Codecs, View)) {
      return QualityAv1Requirement(_Codecs, View);
    }
    if (_Color == 'hdr10' &&
        (View.SourceHdr == false || View.ViewerHdr == false)) {
      return '使用 HDR10 需要两端正在使用的屏幕均已启用 HDR。';
    }
    final Bitrate = Values['bitrateKbps'] as int,
        Ceiling = Values['maxKbps'] as int;
    final MaxTarget = _WindowsBitrate
        ? QualityMaxRequestedKbps
        : (_Codec == 'av1' || _Codec == 'hevc')
        ? 500000
        : 50000;
    if (Bitrate < 500 || Bitrate > MaxTarget) {
      return _WindowsBitrate
          ? '码率目标应在 0.5 至 1000 Mbps 之间。'
          : '当前编码的起始码率范围为 500 至 $MaxTarget Kbps。';
    }
    final AllowsZero = _WindowsBitrate
        ? !_LimitNetwork
        : _Original['maxKbps'] == 0;
    if (!(Ceiling == 0 && AllowsZero) &&
        (Ceiling < 1000 || Ceiling > QualityMaxRequestedKbps)) {
      return _WindowsBitrate
          ? '网络上限应在 1 至 1000 Mbps 之间。'
          : '网络上限应在 1,000 至 1,000,000 Kbps 之间。';
    }
    if (Ceiling != 0 && Bitrate > Ceiling && !_AdaptBitrate) {
      return _WindowsBitrate ? '码率目标不能高于网络上限。' : '起始码率不能高于网络上限。';
    }
    final Jitter = Values['jitterMs'] as int;
    if (Jitter < 10 || Jitter > 300) return '抖动缓冲应在 10 至 300 ms 之间。';
    // The bridge merges edits into the live session profile.
    Values.removeWhere((KeyValue, Value) => _Original[KeyValue] == Value);
    if (Values.isEmpty) return null;
    return widget.Model.Submit('quality', {
      ...Values,
      'session': true,
      if (Q.HasSizeMode || Q.HasAdaptFps || Q.HasAdaptSize || Q.HasAdaptBitrate)
        'generation': widget.SessionGeneration,
    });
  }

  @override
  Widget build(BuildContext Context) => ListenableBuilder(
    listenable: widget.Model,
    builder: (Context, _) {
      final View = widget.Model.View!;
      final Q = widget.Initial;
      final ColorsValue = Theme.of(Context).colorScheme;
      final SuggestedBitrate = _WindowsBitrate ? _RecommendedBitrate() : null;
      final Width = _Read('width') ?? 0;
      final Height = _Read('height') ?? 0;
      final Fps = _Read('fps') ?? 0;
      return CommandDialog(
        Title: '会话画质',
        IconValue: Icons.display_settings_outlined,
        Width: QualityDialogWidth,
        OnClose: widget.OnClose,
        Inline: widget.OnClose != null,
        Action: '应用到本次会话',
        Submit: _Save,
        Unavailable: _Unavailable,
        FieldsValue: (_) => Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            QualitySizePicker(
              Initial: Q,
              View: View,
              SessionGeneration: widget.SessionGeneration,
              SelectedSize: _Size,
              Fps: Fps,
              Virtual: _Virtual,
              Software: _Software,
              Codec: _Codec,
              Codecs: _Codecs,
              OnSelectSize: (Value) => setState(() => _SetSize(Value)),
            ),
            if (_Size == 'custom' || !Q.HasSizeMode) ...[
              const SizedBox(height: 10),
              QualityDimensionsRow(
                WidthController: _Numbers['width']!,
                HeightController: _Numbers['height']!,
                OnChanged: (_) => setState(() {
                  _Size = 'custom';
                  _UpdateBitrateForFormat();
                }),
              ),
            ] else if (_SizeMode != 'fixed') ...[
              const SizedBox(height: 6),
              Text(
                '画面尺寸上限 ${_Numbers['width']!.text} × ${_Numbers['height']!.text}',
                style: Theme.of(Context).textTheme.bodySmall?.copyWith(
                  color: ColorsValue.onSurfaceVariant,
                ),
              ),
            ],
            const SizedBox(height: 14),
            QualityRatePicker(
              View: View,
              Width: Width,
              Height: Height,
              SelectedRate: _Rate,
              Software: _Software,
              Codec: _Codec,
              Codecs: _Codecs,
              OnSelectRate: (Value) => setState(() => _SetRate(Value)),
            ),
            if (_Rate == 0) ...[
              const SizedBox(height: 10),
              QualityNumberField(
                KeyValue: 'fps',
                Controller: _Numbers['fps']!,
                OnChanged: (_) => setState(_UpdateBitrateForFormat),
              ),
            ],
            const SizedBox(height: 6),
            Text(
              '实际帧率随画面、设备和网络变化。',
              style: Theme.of(Context).textTheme.bodySmall?.copyWith(
                color: ColorsValue.onSurfaceVariant,
              ),
            ),
            const SizedBox(height: 10),
            QualityDraftSummary(
              Initial: Q,
              View: View,
              SelectedSize: _Size,
              Width: Width,
              Height: Height,
              Fps: Fps,
              Virtual: _Virtual,
              Software: _Software,
              Codec: _Codec,
              ColorValue: _Color,
              Codecs: _Codecs,
              OnSwitchToAv1: () => setState(() => _SetCodec('av1')),
              OnExitSoftware: () => setState(() => _Software = false),
            ),
            if (_WindowsBitrate) ...[
              const SizedBox(height: 12),
              QualityNumberField(
                KeyValue: 'bitrateKbps',
                Controller: _Numbers['bitrateKbps']!,
                Helper:
                    '可设 0.5 至 1000 Mbps · 当前编码上限 ${(_Codec == 'av1' || _Codec == 'hevc') ? 240 : 50} Mbps',
                OnChanged: (_) => setState(() => _BitrateFollowsFormat = false),
              ),
              if (SuggestedBitrate != null &&
                  SuggestedBitrate != _Read('bitrateKbps'))
                Align(
                  alignment: Alignment.centerLeft,
                  child: TextButton(
                    onPressed: () => setState(() {
                      _Write('bitrateKbps', SuggestedBitrate);
                      _BitrateFollowsFormat = true;
                    }),
                    child: Text(
                      '${_LocalQualityPath ? '局域网' : '公网'}建议 ${FormatQualityNumber('bitrateKbps', SuggestedBitrate)} Mbps',
                    ),
                  ),
                ),
            ],
            if (_Unavailable == null && View.QualityFallback.trim().isNotEmpty)
              InlineNotice(View.QualityFallback),
            if (_Unavailable == null &&
                View.AutomaticAdjustment.trim().isNotEmpty)
              InlineNotice(View.AutomaticAdjustment),
            QualityAdvancedSection(
              Initial: Q,
              View: View,
              SizeMode: _SizeMode,
              Numbers: _Numbers,
              AdaptSize: _AdaptSize,
              AdaptFps: _AdaptFps,
              AdaptBitrate: _AdaptBitrate,
              LimitNetwork: _LimitNetwork,
              Codec: _Codec,
              ColorValue: _Color,
              Software: _Software,
              Virtual: _Virtual,
              Codecs: _Codecs,
              WindowsBitrate: _WindowsBitrate,
              OnNonFixedDimensionsChanged: (_) =>
                  setState(_UpdateBitrateForFormat),
              OnAdaptSizeChanged: (V) => setState(() => _AdaptSize = V),
              OnAdaptFpsChanged: (V) => setState(() => _AdaptFps = V),
              OnAdaptBitrateChanged: (V) => setState(() => _AdaptBitrate = V),
              OnLimitNetworkChanged: (V) => setState(() {
                _LimitNetwork = V;
                if (V && _Read('maxKbps') == 0) _Write('maxKbps', 100000);
              }),
              OnBitrateEdited: (_) => _BitrateFollowsFormat = false,
              OnCodecChanged: (Value) => setState(() => _SetCodec(Value)),
              OnColorChanged: (Value) => setState(() => _Color = Value),
              OnSoftwareChanged: (Value) => setState(() => _Software = Value),
              OnVirtualChanged: (V) => setState(() => _Virtual = V),
              OnUseViewportSize: () => setState(() => _SetSize('viewport')),
            ),
          ],
        ),
      );
    },
  );
}
