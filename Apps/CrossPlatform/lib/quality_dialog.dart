import 'dart:math' as math;

import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:material_ui/material_ui.dart';

import 'winui3_controls.dart';
import 'workspace.dart';
import 'workspace_controller.dart';
import 'workspace_dialogs.dart';
import 'workspace_widgets.dart';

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
  static const _DialogWidth = 550.0;
  static const _Sizes = {
    '720p': (1280, 720),
    '1080p': (1920, 1080),
    '1440p': (2560, 1440),
    '4K': (3840, 2160),
    '8K': (7680, 4320),
  };
  static const _Rates = [30, 60, 120, 144, 240];
  static const _MaximumRequestedKbps = 1000000;
  static final _MbpsPattern = RegExp(r'^([0-9]{1,4})(?:\.([0-9]{1,3}))?$');
  static const _Labels = {
    'width': '宽度（像素）',
    'height': '高度（像素）',
    'fps': '帧率（fps）',
    'bitrateKbps': '起始码率（Kbps）',
    'maxKbps': '网络上限（Kbps）',
    'jitterMs': '抖动缓冲（ms）',
  };
  late final _Original = widget.Initial.FieldsValue;
  late final _Numbers = {
    for (final KeyValue in _Labels.keys)
      KeyValue: TextEditingController(
        text: _NumberText(KeyValue, _Original[KeyValue] as int),
      ),
  };
  late String _Size = widget.Initial.SizeMode == 'fixed'
      ? _FixedChoice(widget.Initial.Width, widget.Initial.Height)
      : widget.Initial.SizeMode;
  late int _Rate = _Rates.contains(widget.Initial.Fps) ? widget.Initial.Fps : 0;
  late String _Codec = widget.Initial.Codec, _Color = widget.Initial.ColorValue;
  late bool _Software = widget.Initial.Software,
      _Virtual = widget.Initial.VirtualDisplay;
  late bool _AdaptFps = widget.Initial.AdaptFps,
      _AdaptSize = widget.Initial.AdaptSize,
      _AdaptBitrate = widget.Initial.AdaptBitrate;
  late bool _LimitNetwork = widget.Initial.MaxKbps != 0;
  late bool _BitrateFollowsFormat =
      widget.Initial.BitrateKbps ==
          _BitrateForFormat(
            widget.Initial.Width,
            widget.Initial.Height,
            widget.Initial.Fps,
            widget.Initial.Codec,
          ) ||
      (_LocalQualityPath &&
          widget.Initial.BitrateKbps == _RecommendedBitrate(Initial: true));

  bool get _LocalQualityPath =>
      _WindowsBitrate && widget.Model.View?.LocalQualityPath == true;

  String get _SizeMode =>
      _Size == 'viewport' || _Size == 'source' ? _Size : 'fixed';

  static int _BitrateForFormat(
    int Width,
    int Height,
    int Fps,
    String Codec, {
    bool LocalPath = false,
  }) {
    const ReferencePixelsPerSecond = 1920 * 1080 * 60;
    final ReferenceMbps = LocalPath ? 20 : 12;
    final Mbps =
        (ReferenceMbps * Width * Height * Fps / ReferencePixelsPerSecond)
            .round();
    return 1000 * Mbps.clamp(1, (Codec == 'av1' || Codec == 'hevc') ? 500 : 50).toInt();
  }

  int? _RecommendedBitrate({bool Initial = false}) {
    final Quality = widget.Initial;
    final Width = Initial ? Quality.Width : _Read('width') ?? 0;
    final Height = Initial ? Quality.Height : _Read('height') ?? 0;
    final Fps = Initial ? Quality.Fps : _Read('fps') ?? 0;
    if (!_InSizeRange(Width, Height) || Fps < 15 || Fps > 240) return null;
    final View = widget.Model.View;
    final Size = _WindowsBitrate && View != null
        ? _ExpectedSize(View, Width, Height)
        : null;
    final Suggested = _BitrateForFormat(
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

  static String _FixedChoice(int Width, int Height) {
    for (final Entry in _Sizes.entries) {
      if (Entry.value == (Width, Height)) return Entry.key;
    }
    return 'custom';
  }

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

  bool get _WindowsBitrate => defaultTargetPlatform == TargetPlatform.windows;

  bool _UsesMbps(String KeyValue) =>
      _WindowsBitrate && (KeyValue == 'bitrateKbps' || KeyValue == 'maxKbps');

  String _NumberText(String KeyValue, int Value) {
    if (!_UsesMbps(KeyValue)) return Value.toString();
    return (Value / 1000)
        .toStringAsFixed(3)
        .replaceFirst(RegExp(r'\.?0+$'), '');
  }

  String _NumberLabel(String KeyValue) => !_UsesMbps(KeyValue)
      ? _Labels[KeyValue]!
      : KeyValue == 'bitrateKbps'
      ? '码率目标（Mbps）'
      : '网络上限（Mbps）';

  int? _Read(String KeyValue) {
    final TextValue = _Numbers[KeyValue]!.text.trim();
    if (!_UsesMbps(KeyValue)) return int.tryParse(TextValue);
    final Match = _MbpsPattern.firstMatch(TextValue);
    if (Match == null) return null;
    final Whole = int.parse(Match.group(1)!);
    final Fraction = (Match.group(2) ?? '').padRight(3, '0');
    return Whole * 1000 + int.parse(Fraction);
  }

  void _Write(String KeyValue, int Value) =>
      _Numbers[KeyValue]!.text = _NumberText(KeyValue, Value);

  bool _NeedsAv1(int Width, int Height) =>
      Width > 1920 || Height > 1920 || Width * Height > 1920 * 1080;

  bool _CanUseAv1(WorkspaceSnapshot View) =>
      _Codecs.contains('av1') && View.HostAv1 != false;

  String _Av1Requirement(WorkspaceSnapshot View) {
    if (!_Codecs.contains('av1')) return '主控端无可用 AV1 解码';
    if (View.HostAv1 == false) return '被控端无可用 AV1 编码';
    return '需 AV1';
  }

  String? _SourceLimit(WorkspaceSnapshot View, int Width, int Height, int Fps) {
    if (_Virtual) return null;
    if (Width == 7680 &&
        Height == 4320 &&
        View.SourceWidth > 0 &&
        (View.SourceWidth != Width || View.SourceHeight != Height)) {
      return '需原生 8K 显示器';
    }
    if (Fps > 60 && View.SourceRefresh > 0 && Fps > View.SourceRefresh) {
      return '远端屏幕仅 ${View.SourceRefresh} Hz';
    }
    return null;
  }

  (int, int)? _ExpectedSize(WorkspaceSnapshot View, int Width, int Height) {
    if (_Virtual ||
        !_InSizeRange(Width, Height) ||
        View.SourceWidth < 64 ||
        View.SourceHeight < 64) {
      return null;
    }
    final FitWidth = math.min(Width, View.SourceWidth);
    final FitHeight = math.min(Height, View.SourceHeight);
    if (FitWidth * View.SourceHeight > FitHeight * View.SourceWidth) {
      return (
        (FitHeight * View.SourceWidth ~/ View.SourceHeight) & ~1,
        FitHeight & ~1,
      );
    }
    return (
      FitWidth & ~1,
      (FitWidth * View.SourceHeight ~/ View.SourceWidth) & ~1,
    );
  }

  String _SizeDetail(WorkspaceSnapshot View, int Width, int Height) {
    final Expected = _ExpectedSize(View, Width, Height);
    final Dimensions = Expected == null
        ? '$Width × $Height'
        : '${Expected.$1} × ${Expected.$2}';
    final Limit = _SourceLimit(View, Width, Height, _Read('fps') ?? 0);
    if (Limit != null) return '$Width × $Height\n$Limit';
    if (_Software && (Width > 1280 || Height > 720)) {
      return '$Dimensions\n需退出软件兼容';
    }
    if (_Codec == 'h264' && _NeedsAv1(Width, Height)) {
      return '$Dimensions\n${_Av1Requirement(View)}';
    }
    if (_Codec == 'av1' && !_CanUseAv1(View))
      return '$Dimensions\n${_Av1Requirement(View)}';
    return '$Dimensions\n${_Codec == 'av1' ? 'AV1' : (_Codec == 'hevc' ? 'H.265' : 'H.264')}';
  }

  void _SetCodec(String Codec) {
    _Codec = Codec;
    if (Codec == 'av1') {
      _Software = false;
    } else {
      _Color = 'sdr';
      if (_NeedsAv1(_Read('width') ?? 1920, _Read('height') ?? 1080) &&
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

  bool _InSizeRange(int Width, int Height) {
    final Linux = defaultTargetPlatform == TargetPlatform.linux;
    return Width >= (Linux ? 64 : 320) &&
        Height >= (Linux ? 64 : 180) &&
        Width <= 7680 &&
        Height <= 7680 &&
        Width * Height <= 7680 * 4320;
  }

  bool _CanRequestSize(int Width, int Height) {
    if (!_InSizeRange(Width, Height) || _Codecs.isEmpty) return false;
    if (_Software) return Width <= 1280 && Height <= 720;
    if (_Codec == 'h264') return !_NeedsAv1(Width, Height);
    if (Width == 7680 && Height == 4320 && !_Virtual) {
      final View = widget.Model.View!;
      return View.SourceWidth == 0 ||
          (View.SourceWidth == Width && View.SourceHeight == Height);
    }
    return true;
  }

  (int, int) _FitToCodec(int Width, int Height) {
    if (Width <= 0 || Height <= 0)
      return (widget.Initial.Width, widget.Initial.Height);
    final Portrait = Height > Width;
    final (MaxWidth, MaxHeight) = _Software
        ? (1280, 720)
        : _Codec == 'h264'
        ? (Portrait ? 1080 : 1920, Portrait ? 1920 : 1080)
        : (Portrait ? 4320 : 7680, Portrait ? 7680 : 4320);
    final Scale = math.min(1.0, math.min(MaxWidth / Width, MaxHeight / Height));
    return ((Width * Scale).floor() & ~1, (Height * Scale).floor() & ~1);
  }

  void _SetSize(String Choice, {bool AllowAutomaticCodec = true}) {
    final View = widget.Model.View!;
    var Pixels = _Sizes[Choice];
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
        _NeedsAv1(Requested.$1, Requested.$2) &&
        View.HostAv1 == true &&
        _CanUseAv1(View)) {
      _Codec = 'av1';
    }
    if (Reported != null) {
      final Fitted = _FitToCodec(Reported.$1, Reported.$2);
      if (_CanRequestSize(Fitted.$1, Fitted.$2)) Pixels = Fitted;
    }
    if (Pixels != null) {
      final (Width, Height) = Pixels;
      _Write('width', Width);
      _Write('height', Height);
      if (Width * Height == 7680 * 4320 && (_Read('fps') ?? 0) > 120) {
        _Write('fps', 120);
        _Rate = 120;
      }
      if (Choice == 'viewport' && !widget.Initial.HasSizeMode)
        Choice = _FixedChoice(Width, Height);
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
        _CanUseAv1(View)) {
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
        return _UsesMbps(KeyValue)
            ? '请检查${_NumberLabel(KeyValue)}，最多支持三位小数。'
            : '请检查${_NumberLabel(KeyValue)}，输入有效的整数。';
      }
      Values[KeyValue] = N;
    }
    if (!_Codecs.contains(_Codec)) return '当前设备无法请求此编码，请重新选择。';
    final Width = Values['width'] as int, Height = Values['height'] as int;
    if (Width.isOdd || Height.isOdd) return '宽度和高度都应为偶数。';
    if (!_InSizeRange(Width, Height)) {
      return '尺寸超出范围，请输入支持的偶数宽高，最高为 8K。';
    }
    final Pixels = Width * Height, Fps = Values['fps'] as int;
    if (Pixels == 7680 * 4320 && Fps > 120) return '8K 画质最高支持 120 帧/秒，请降低帧率。';
    final View = widget.Model.View!;
    if (_SourceLimit(View, Width, Height, Fps) case final Reason?)
      return Reason;
    if (_Codec == 'h264' && (_NeedsAv1(Width, Height) || Fps > 60)) {
      return '此档位需要 AV1。请在分辨率下方切换编码，或降低规格。';
    }
    final MaxFps = (_Codec == 'av1' || _Codec == 'hevc') ? 240 : 60;
    if (Fps < 15 || Fps > MaxFps) return '当前编码的帧率范围为 15 至 $MaxFps。';
    if (Pixels == 7680 * 4320 && !_CanRequestSize(Width, Height)) {
      return '被控端需要原生 8K 显示器才能应用该档位。';
    }
    if (Pixels * Fps > 4278190080) return '该尺寸超过 AV1 的像素速率上限，请降低帧率。';
    if (_Software && (Width > 1280 || Height > 720 || Fps > 30)) {
      return '软件兼容模式最高支持 1280 × 720、30 帧/秒。';
    }
    if (_Codec == 'av1' && !_CanUseAv1(View)) return _Av1Requirement(View);
    if (_Color == 'hdr10' &&
        (View.SourceHdr == false || View.ViewerHdr == false)) {
      return '使用 HDR10 需要两端正在使用的屏幕均已启用 HDR。';
    }
    final Bitrate = Values['bitrateKbps'] as int,
        Ceiling = Values['maxKbps'] as int;
    final MaxTarget = _WindowsBitrate
        ? _MaximumRequestedKbps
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
        (Ceiling < 1000 || Ceiling > _MaximumRequestedKbps)) {
      return _WindowsBitrate
          ? '网络上限应在 1 至 1000 Mbps 之间。'
          : '网络上限应在 1,000 至 1,000,000 Kbps 之间。';
    }
    if (Ceiling != 0 && Bitrate > Ceiling && !_AdaptBitrate)
      return _WindowsBitrate ? '码率目标不能高于网络上限。' : '起始码率不能高于网络上限。';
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

  Widget _Number(
    String KeyValue, {
    ValueChanged<String>? OnChanged,
    String? Helper,
  }) => TextField(
    controller: _Numbers[KeyValue],
    keyboardType: TextInputType.numberWithOptions(decimal: _UsesMbps(KeyValue)),
    textInputAction: TextInputAction.next,
    onChanged: OnChanged,
    decoration: InputDecoration(
      labelText: _NumberLabel(KeyValue),
      helperText: Helper,
      helperMaxLines: 2,
    ),
  );

  Widget _Dimensions({required bool Fixed}) {
    void Edited(String _) => setState(() {
      if (Fixed) _Size = 'custom';
      _UpdateBitrateForFormat();
    });
    return Row(
      children: [
        Expanded(child: _Number('width', OnChanged: Edited)),
        const SizedBox(width: 10),
        Expanded(child: _Number('height', OnChanged: Edited)),
      ],
    );
  }

  Widget _Choice(
    BuildContext Context,
    String Label, {
    String? Detail,
    required bool Selected,
    required VoidCallback? Choose,
  }) {
    final Windows = defaultTargetPlatform == TargetPlatform.windows;
    final ColorsValue = Theme.of(Context).colorScheme;
    final T = Windows ? FluentTokens.FromContext(Context) : null;
    final Style =
        OutlinedButton.styleFrom(
          alignment: AlignmentDirectional.centerStart,
          tapTargetSize: MaterialTapTargetSize.shrinkWrap,
          backgroundColor: Windows
              ? (Selected ? T!.AccentSubtle : T!.ControlBg)
              : (Selected
                    ? ColorsValue.primaryContainer
                    : ColorsValue.surfaceContainerHigh),
          disabledBackgroundColor: Windows
              ? T!.CardSecondary
              : ColorsValue.surface,
          foregroundColor: Windows
              ? (Selected ? T!.Accent : T!.Ink)
              : (Selected
                    ? ColorsValue.onPrimaryContainer
                    : ColorsValue.onSurface),
          padding: const EdgeInsets.symmetric(horizontal: 11, vertical: 8),
          minimumSize: Size(0, Detail == null ? 36 : 50),
          shape: RoundedRectangleBorder(
            borderRadius: BorderRadius.circular(Windows ? 6 : 8),
          ),
        ).copyWith(
          side: WidgetStateProperty.resolveWith((States) {
            if (Selected || States.contains(WidgetState.focused)) {
              return BorderSide(
                color: Windows ? T!.Accent : ColorsValue.primary,
                width: Selected ? 1.5 : 1,
              );
            }
            return Windows
                ? BorderSide(color: T!.CardStroke)
                : BorderSide.none;
          }),
        );
    return Semantics(
      selected: Selected,
      child: OutlinedButton(
        onPressed: Choose,
        style: Style,
        child: Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Text(
              Label,
              style: TextStyle(
                fontSize: 13,
                fontWeight: Selected ? FontWeight.w700 : FontWeight.w400,
                height: 1.34,
                letterSpacing: 0,
              ),
            ),
            if (Detail != null)
              Text(
                Detail,
                style: TextStyle(
                  fontSize: 11.5,
                  fontWeight: FontWeight.w400,
                  height: 1.4,
                  color: Windows
                      ? (Selected ? T!.Ink : T!.InkSecondary)
                      : (Selected
                            ? ColorsValue.onPrimaryContainer
                            : ColorsValue.onSurfaceVariant),
                  fontFeatures: const [FontFeature.tabularFigures()],
                ),
              ),
          ],
        ),
      ),
    );
  }

  Widget _ChoiceRows(
    BuildContext Context,
    List<Widget> Choices, {
    required int MaxColumns,
    double MinWidth = 96,
  }) {
    // Leave room for the dialog's outer inset and content padding.
    final Available = (MediaQuery.sizeOf(Context).width - 80).clamp(
      0,
      _DialogWidth,
    );
    const Gap = 8.0;
    final TileWidth = MediaQuery.textScalerOf(Context).scale(MinWidth);
    final Columns = ((Available + Gap) ~/ (TileWidth + Gap)).clamp(
      1,
      MaxColumns,
    );
    return Column(
      children: [
        for (var Start = 0; Start < Choices.length; Start += Columns) ...[
          if (Start > 0) const SizedBox(height: Gap),
          Row(
            children: [
              for (
                var ColumnValue = 0;
                ColumnValue < Columns;
                ++ColumnValue
              ) ...[
                if (ColumnValue > 0) const SizedBox(width: Gap),
                Expanded(
                  child: Start + ColumnValue < Choices.length
                      ? Choices[Start + ColumnValue]
                      : const SizedBox.shrink(),
                ),
              ],
            ],
          ),
        ],
      ],
    );
  }

  Widget _SizePicker(BuildContext Context, WorkspaceSnapshot View) {
    final Native = widget.Initial.HasSizeMode;
    final ViewerKnown = View.ViewerWidth > 0 && View.ViewerHeight > 0;
    final SourceKnown =
        widget.SessionGeneration == View.Generation &&
        View.SourceWidth > 0 &&
        View.SourceHeight > 0;
    final ViewerFit = _FitToCodec(View.ViewerWidth, View.ViewerHeight);
    final SourceFit = _FitToCodec(View.SourceWidth, View.SourceHeight);
    Widget Pick(String Value, String Label, String? Detail, bool Enabled) =>
        _Choice(
          Context,
          Label,
          Detail: Detail,
          Selected: _Size == Value,
          Choose: Enabled ? () => setState(() => _SetSize(Value)) : null,
        );
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        const SectionLabel('分辨率'),
        if (Native || ViewerKnown) ...[
          _ChoiceRows(
            Context,
            [
              Pick(
                'viewport',
                '跟随本机屏幕',
                ViewerKnown
                    ? _SizeDetail(View, ViewerFit.$1, ViewerFit.$2)
                    : '连接时读取',
                Native || _CanRequestSize(View.ViewerWidth, View.ViewerHeight),
              ),
              if (Native)
                Pick(
                  'source',
                  '跟随远端屏幕',
                  SourceKnown
                      ? _SizeDetail(View, SourceFit.$1, SourceFit.$2)
                      : '连接后读取',
                  true,
                ),
            ],
            MaxColumns: 2,
            MinWidth: 127,
          ),
          const SizedBox(height: 8),
        ],
        _ChoiceRows(Context, [
          for (final Entry in _Sizes.entries)
            if (Entry.key != '8K' ||
                _Size == '8K' ||
                (SourceKnown &&
                    View.SourceWidth >= 7680 &&
                    View.SourceHeight >= 4320 &&
                    _CanUseAv1(View)))
              Pick(
                Entry.key,
                Entry.key == '1440p' ? '2K QHD' : Entry.key,
                _SizeDetail(View, Entry.value.$1, Entry.value.$2),
                true,
              ),
          Pick('custom', '自定义', '手动输入', true),
        ], MaxColumns: 4),
      ],
    );
  }

  Widget _RatePicker(WorkspaceSnapshot View) {
    final Width = _Read('width') ?? 0, Height = _Read('height') ?? 0;
    final Pixels = _InSizeRange(Width, Height) ? Width * Height : 0;
    DropdownMenuItem<int> Option(int Fps) {
      final Reason = _Software && Fps > 30
          ? '软件兼容最高 30'
          : Fps > 60 && View.SourceRefresh > 0 && Fps > View.SourceRefresh
          ? '远端仅 ${View.SourceRefresh} Hz'
          : (Pixels == 7680 * 4320 && Fps > 120) || Pixels * Fps > 4278190080
          ? '超出当前尺寸能力'
          : Fps > 60 && !_CanUseAv1(View)
          ? _Av1Requirement(View)
          : null;
      final Detail = Reason ?? (Fps > 60 && _Codec == 'h264' ? '需 AV1' : null);
      return DropdownMenuItem(
        value: Fps,
        enabled: Reason == null,
        child: Text(
          '$Fps 帧/秒${Detail == null ? '' : ' · $Detail'}',
          overflow: TextOverflow.ellipsis,
        ),
      );
    }

    return WorkspaceSelect<int>(
      Label: '帧率上限',
      Value: _Rate,
      Items: [
        for (final Fps in _Rates) Option(Fps),
        const DropdownMenuItem(value: 0, child: Text('自定义帧率')),
      ],
      OnChanged: (Value) => setState(() => _SetRate(Value!)),
    );
  }

  Widget _DraftSummary(BuildContext Context, WorkspaceSnapshot View) {
    final Width = _Read('width') ?? 0, Height = _Read('height') ?? 0;
    final Fps = _Read('fps') ?? 0;
    final NeedsAv1 = _Codec == 'h264' && (_NeedsAv1(Width, Height) || Fps > 60);
    final Follow = switch (_Size) {
      'viewport' => (View.ViewerWidth, View.ViewerHeight),
      'source' => (View.SourceWidth, View.SourceHeight),
      _ => (0, 0),
    };
    final CanRaiseFollow = _Codec == 'h264' && _NeedsAv1(Follow.$1, Follow.$2);
    final Limit = _SourceLimit(View, Width, Height, Fps);
    final Size = _ExpectedSize(View, Width, Height);
    final Rate = View.SourceRefresh >= 15
        ? math.min(Fps, View.SourceRefresh)
        : Fps;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        if (Size != null && Width.isEven && Height.isEven)
          Text(
            '预计 ${Size.$1} × ${Size.$2} · ${NeedsAv1 || _Codec == 'av1' ? 'AV1' : 'H.264'}'
            '${Rate >= 15 ? ' · $Rate 帧/秒上限' : ''}',
          ),
        if (Limit != null)
          InlineNotice(Limit, Error: true)
        else if (NeedsAv1 ||
            CanRaiseFollow ||
            (_Codec == 'av1' && !_CanUseAv1(View)))
          if (_CanUseAv1(View))
            TextButton(
              onPressed: () => setState(() => _SetCodec('av1')),
              child: Text(NeedsAv1 ? '切换到 AV1' : '使用 AV1 跟随更高尺寸'),
            )
          else
            Text(
              _Av1Requirement(View),
              style: Theme.of(Context).textTheme.bodySmall,
            ),
        if (_Software && (Width > 1280 || Height > 720 || Fps > 30))
          TextButton(
            onPressed: () => setState(() => _Software = false),
            child: const Text('退出软件兼容模式'),
          ),
        if (_Codec != widget.Initial.Codec ||
            _Color != widget.Initial.ColorValue)
          const Text('提交后先核对两端能力，再切换画面。'),
      ],
    );
  }

  Widget _Toggle(
    String Title,
    bool Value,
    ValueChanged<bool>? Change, {
    String? Detail,
  }) => SwitchListTile(
    contentPadding: EdgeInsets.zero,
    title: Text(Title),
    subtitle: Detail == null ? null : Text(Detail),
    value: Value,
    onChanged: Change,
  );

  Widget _Advanced(WorkspaceSnapshot View) {
    final Q = widget.Initial;
    final HasViewer = View.ViewerWidth > 0 && View.ViewerHeight > 0;
    final HasVirtualRequest =
        !Q.HasSizeMode &&
        (defaultTargetPlatform == TargetPlatform.windows || Q.VirtualDisplay);
    return ExpansionTile(
      title: const Text('高级参数'),
      tilePadding: EdgeInsets.zero,
      childrenPadding: const EdgeInsets.only(top: 4, bottom: 8),
      children: [
        if (_SizeMode != 'fixed') ...[
          const SectionLabel('协商尺寸上限'),
          _Dimensions(Fixed: false),
        ],
        if (Q.HasAdaptSize)
          _Toggle('自动调整分辨率', _AdaptSize, (V) => setState(() => _AdaptSize = V)),
        if (Q.HasAdaptFps)
          _Toggle(
            '自动调整帧率',
            _AdaptFps,
            (V) => setState(() => _AdaptFps = V),
            Detail: '根据网络和呈现负载在上限内调节',
          ),
        if (Q.HasAdaptBitrate)
          _Toggle(
            '自动调整码率',
            _AdaptBitrate,
            (V) => setState(() => _AdaptBitrate = V),
          ),
        if (_WindowsBitrate) ...[
          _Toggle(
            '限制网络速率',
            _LimitNetwork,
            (V) => setState(() {
              _LimitNetwork = V;
              if (V && _Read('maxKbps') == 0) _Write('maxKbps', 100000);
            }),
            Detail: _LimitNetwork ? null : '不限速',
          ),
          if (_LimitNetwork) _Number('maxKbps', Helper: '1 至 1000 Mbps'),
        ] else ...[
          _Number('maxKbps', Helper: '1,000 至 1,000,000 Kbps'),
          const SizedBox(height: 12),
          _Number(
            'bitrateKbps',
            Helper: '实际码率随画面复杂度和网络变化',
            OnChanged: (_) => _BitrateFollowsFormat = false,
          ),
        ],
        const SizedBox(height: 12),
        _Number('jitterMs'),
        const SizedBox(height: 12),
        WorkspaceSelect<String>(
          Value: _Codec,
          Label: '视频编码',
          Items: [
            for (final Codec in {..._Codecs, _Codec})
              DropdownMenuItem(
                value: Codec,
                enabled:
                    _Codecs.contains(Codec) &&
                    (Codec != 'av1' || _CanUseAv1(View)),
                child: Text(Codec == 'h264' ? 'H.264' : Codec.toUpperCase()),
              ),
          ],
          OnChanged: _Codecs.length <= 1 && _Codecs.contains(_Codec)
              ? null
              : (Value) => setState(() => _SetCodec(Value!)),
        ),
        const SizedBox(height: 12),
        WorkspaceSelect<String>(
          Value: _Color,
          Label: '色彩',
          Items: [
            for (final Value in {
              'sdr',
              'hdr10',
              Q.ColorValue == 'automatic' ? 'automatic' : 'auto',
              _Color,
            })
              DropdownMenuItem(
                value: Value,
                enabled:
                    Value != 'hdr10' ||
                    (View.SourceHdr != false && View.ViewerHdr != false),
                child: Text(switch (Value) {
                  'sdr' => 'SDR',
                  'hdr10' =>
                    View.SourceHdr == false || View.ViewerHdr == false
                        ? 'HDR10 · 需要两端屏幕支持'
                        : 'HDR10',
                  'auto' || 'automatic' => '自动',
                  _ => Value,
                }),
              ),
          ],
          OnChanged: _Codec == 'h264'
              ? null
              : (Value) => setState(() => _Color = Value!),
        ),
        _Toggle(
          '软件兼容模式',
          _Software,
          _Codec == 'h264'
              ? (Value) => setState(() => _Software = Value)
              : null,
          Detail: 'H.264 SDR，最高 1280 × 720、30 帧/秒',
        ),
        if (HasVirtualRequest) ...[
          _Toggle(
            '请求远端虚拟显示器',
            _Virtual,
            (V) => setState(() => _Virtual = V),
            Detail: '需要被控端授权并提供虚拟屏档位',
          ),
          if (_Virtual && !Q.HasSizeMode)
            OutlinedButton(
              onPressed:
                  HasViewer &&
                      _CanRequestSize(View.ViewerWidth, View.ViewerHeight)
                  ? () => setState(() => _SetSize('viewport'))
                  : null,
              child: const Text('使用本机屏幕尺寸'),
            ),
        ],
      ],
    );
  }

  @override
  Widget build(BuildContext Context) => ListenableBuilder(
    listenable: widget.Model,
    builder: (Context, _) {
      final View = widget.Model.View!;
      final Q = widget.Initial;
      final ColorsValue = Theme.of(Context).colorScheme;
      final SuggestedBitrate = _WindowsBitrate ? _RecommendedBitrate() : null;
      return CommandDialog(
        Title: '会话画质',
        IconValue: Icons.display_settings_outlined,
        Width: _DialogWidth,
        OnClose: widget.OnClose,
        Inline: widget.OnClose != null,
        Action: '应用到本次会话',
        Submit: _Save,
        Unavailable: _Unavailable,
        FieldsValue: (_) => Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            _SizePicker(Context, View),
            if (_Size == 'custom' || !Q.HasSizeMode) ...[
              const SizedBox(height: 10),
              _Dimensions(Fixed: true),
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
            _RatePicker(View),
            if (_Rate == 0) ...[
              const SizedBox(height: 10),
              _Number(
                'fps',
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
            _DraftSummary(Context, View),
            if (_WindowsBitrate) ...[
              const SizedBox(height: 12),
              _Number(
                'bitrateKbps',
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
                      '${_LocalQualityPath ? '局域网' : '公网'}建议 ${_NumberText('bitrateKbps', SuggestedBitrate)} Mbps',
                    ),
                  ),
                ),
            ],
            if (_Unavailable == null && View.QualityFallback.trim().isNotEmpty)
              InlineNotice(View.QualityFallback),
            if (_Unavailable == null &&
                View.AutomaticAdjustment.trim().isNotEmpty)
              InlineNotice(View.AutomaticAdjustment),
            _Advanced(View),
          ],
        ),
      );
    },
  );
}
