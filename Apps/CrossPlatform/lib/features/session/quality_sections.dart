import 'dart:math' as math;

import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:material_ui/material_ui.dart';

import '../../winui3_controls.dart';
import '../../workspace.dart';
import '../../workspace_widgets.dart';
import 'quality_helpers.dart';

class QualityNumberField extends StatelessWidget {
  const QualityNumberField({
    super.key,
    required this.KeyValue,
    required this.Controller,
    this.OnChanged,
    this.Helper,
  });

  final String KeyValue;
  final TextEditingController Controller;
  final ValueChanged<String>? OnChanged;
  final String? Helper;

  @override
  Widget build(BuildContext Context) => TextField(
    controller: Controller,
    keyboardType: TextInputType.numberWithOptions(
      decimal: QualityUsesMbps(KeyValue),
    ),
    textInputAction: TextInputAction.next,
    onChanged: OnChanged,
    decoration: InputDecoration(
      labelText: QualityNumberLabel(KeyValue),
      helperText: Helper,
      helperMaxLines: 2,
    ),
  );
}

class QualityDimensionsRow extends StatelessWidget {
  const QualityDimensionsRow({
    super.key,
    required this.WidthController,
    required this.HeightController,
    required this.OnChanged,
  });

  final TextEditingController WidthController;
  final TextEditingController HeightController;
  final ValueChanged<String> OnChanged;

  @override
  Widget build(BuildContext Context) => Row(
    children: [
      Expanded(
        child: QualityNumberField(
          KeyValue: 'width',
          Controller: WidthController,
          OnChanged: OnChanged,
        ),
      ),
      const SizedBox(width: 10),
      Expanded(
        child: QualityNumberField(
          KeyValue: 'height',
          Controller: HeightController,
          OnChanged: OnChanged,
        ),
      ),
    ],
  );
}

class QualityChoiceTile extends StatelessWidget {
  const QualityChoiceTile({
    super.key,
    required this.Label,
    this.Detail,
    required this.Selected,
    required this.Choose,
  });

  final String Label;
  final String? Detail;
  final bool Selected;
  final VoidCallback? Choose;

  @override
  Widget build(BuildContext Context) {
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
            return Windows ? BorderSide(color: T!.CardStroke) : BorderSide.none;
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
                Detail!,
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
}

class QualityChoiceGrid extends StatelessWidget {
  const QualityChoiceGrid({
    super.key,
    required this.Choices,
    required this.MaxColumns,
    this.MinWidth = 96,
  });

  final List<Widget> Choices;
  final int MaxColumns;
  final double MinWidth;

  @override
  Widget build(BuildContext Context) {
    // Leave room for the dialog's outer inset and content padding.
    final Available = (MediaQuery.sizeOf(Context).width - 80).clamp(
      0,
      QualityDialogWidth,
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
}

class QualitySizePicker extends StatelessWidget {
  const QualitySizePicker({
    super.key,
    required this.Initial,
    required this.View,
    required this.SessionGeneration,
    required this.SelectedSize,
    required this.Fps,
    required this.Virtual,
    required this.Software,
    required this.Codec,
    required this.Codecs,
    required this.OnSelectSize,
  });

  final WorkspaceQuality Initial;
  final WorkspaceSnapshot View;
  final int SessionGeneration;
  final String SelectedSize;
  final int Fps;
  final bool Virtual;
  final bool Software;
  final String Codec;
  final Set<String> Codecs;
  final ValueChanged<String> OnSelectSize;

  @override
  Widget build(BuildContext Context) {
    final Native = Initial.HasSizeMode;
    final ViewerKnown = View.ViewerWidth > 0 && View.ViewerHeight > 0;
    final SourceKnown =
        SessionGeneration == View.Generation &&
        View.SourceWidth > 0 &&
        View.SourceHeight > 0;
    final ViewerFit = FitQualityToCodec(
      View.ViewerWidth,
      View.ViewerHeight,
      Initial: Initial,
      Software: Software,
      Codec: Codec,
    );
    final SourceFit = FitQualityToCodec(
      View.SourceWidth,
      View.SourceHeight,
      Initial: Initial,
      Software: Software,
      Codec: Codec,
    );
    String Detail(int Width, int Height) => QualitySizeDetail(
      View: View,
      Width: Width,
      Height: Height,
      Fps: Fps,
      Virtual: Virtual,
      Software: Software,
      Codec: Codec,
      Codecs: Codecs,
    );
    Widget Pick(
      String Value,
      String Label,
      String? DetailValue,
      bool Enabled,
    ) => QualityChoiceTile(
      Label: Label,
      Detail: DetailValue,
      Selected: SelectedSize == Value,
      Choose: Enabled ? () => OnSelectSize(Value) : null,
    );
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        const SectionLabel('分辨率'),
        if (Native || ViewerKnown) ...[
          QualityChoiceGrid(
            Choices: [
              Pick(
                'viewport',
                '跟随本机屏幕',
                ViewerKnown ? Detail(ViewerFit.$1, ViewerFit.$2) : '连接时读取',
                Native ||
                    CanRequestQualitySize(
                      View: View,
                      Width: View.ViewerWidth,
                      Height: View.ViewerHeight,
                      Virtual: Virtual,
                      Software: Software,
                      Codec: Codec,
                      Codecs: Codecs,
                    ),
              ),
              if (Native)
                Pick(
                  'source',
                  '跟随远端屏幕',
                  SourceKnown ? Detail(SourceFit.$1, SourceFit.$2) : '连接后读取',
                  true,
                ),
            ],
            MaxColumns: 2,
            MinWidth: 127,
          ),
          const SizedBox(height: 8),
        ],
        QualityChoiceGrid(
          Choices: [
            for (final Entry in QualitySizePresets.entries)
              if (Entry.key != '8K' ||
                  SelectedSize == '8K' ||
                  (SourceKnown &&
                      View.SourceWidth >= 7680 &&
                      View.SourceHeight >= 4320 &&
                      CanUseQualityAv1(Codecs, View)))
                Pick(
                  Entry.key,
                  Entry.key == '1440p' ? '2K QHD' : Entry.key,
                  Detail(Entry.value.$1, Entry.value.$2),
                  true,
                ),
            Pick('custom', '自定义', '手动输入', true),
          ],
          MaxColumns: 4,
        ),
      ],
    );
  }
}

String? QualityRateLimit(
  WorkspaceSnapshot View,
  int Width,
  int Height,
  int Fps,
  bool Software,
  Set<String> Codecs,
) {
  final Pixels = InQualitySizeRange(Width, Height) ? Width * Height : 0;
  return Software && Fps > 30
      ? '软件兼容最高 30'
      : Fps > 60 && View.SourceRefresh > 0 && Fps > View.SourceRefresh
      ? '远端仅 ${View.SourceRefresh} Hz'
      : (Pixels == 7680 * 4320 && Fps > 120) || Pixels * Fps > 4278190080
      ? '超出当前尺寸能力'
      : Fps > 60 && !CanUseQualityAv1(Codecs, View)
      ? QualityAv1Requirement(Codecs, View)
      : null;
}

class QualityRatePicker extends StatelessWidget {
  const QualityRatePicker({
    super.key,
    required this.View,
    required this.Width,
    required this.Height,
    required this.SelectedRate,
    required this.Software,
    required this.Codec,
    required this.Codecs,
    required this.OnSelectRate,
  });

  final WorkspaceSnapshot View;
  final int Width;
  final int Height;
  final int SelectedRate;
  final bool Software;
  final String Codec;
  final Set<String> Codecs;
  final ValueChanged<int> OnSelectRate;

  @override
  Widget build(BuildContext Context) {
    DropdownMenuItem<int> Option(int Fps) {
      final Reason = QualityRateLimit(
        View,
        Width,
        Height,
        Fps,
        Software,
        Codecs,
      );
      final Detail = Reason ?? (Fps > 60 && Codec == 'h264' ? '需 AV1' : null);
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
      Value: SelectedRate,
      Items: [
        for (final Fps in QualityFrameRates) Option(Fps),
        const DropdownMenuItem(value: 0, child: Text('自定义帧率')),
      ],
      OnChanged: (Value) => OnSelectRate(Value!),
    );
  }
}

class QualityDraftSummary extends StatelessWidget {
  const QualityDraftSummary({
    super.key,
    required this.Initial,
    required this.View,
    required this.SelectedSize,
    required this.Width,
    required this.Height,
    required this.Fps,
    required this.Virtual,
    required this.Software,
    required this.Codec,
    required this.ColorValue,
    required this.Codecs,
    required this.OnSwitchToAv1,
    required this.OnExitSoftware,
  });

  final WorkspaceQuality Initial;
  final WorkspaceSnapshot View;
  final String SelectedSize;
  final int Width;
  final int Height;
  final int Fps;
  final bool Virtual;
  final bool Software;
  final String Codec;
  final String ColorValue;
  final Set<String> Codecs;
  final VoidCallback OnSwitchToAv1;
  final VoidCallback OnExitSoftware;

  @override
  Widget build(BuildContext Context) {
    final NeedsAv1 =
        Codec == 'h264' && (QualityNeedsAv1(Width, Height) || Fps > 60);
    final Follow = switch (SelectedSize) {
      'viewport' => (View.ViewerWidth, View.ViewerHeight),
      'source' => (View.SourceWidth, View.SourceHeight),
      _ => (0, 0),
    };
    final CanRaiseFollow =
        Codec == 'h264' && QualityNeedsAv1(Follow.$1, Follow.$2);
    final Limit = QualitySourceLimit(
      View,
      Width,
      Height,
      Fps,
      Virtual: Virtual,
    );
    final Size = ExpectedQualitySize(View, Width, Height, Virtual: Virtual);
    final Rate = View.SourceRefresh >= 15
        ? math.min(Fps, View.SourceRefresh)
        : Fps;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        if (Size != null && Width.isEven && Height.isEven)
          Text(
            '预计 ${Size.$1} × ${Size.$2} · ${NeedsAv1 || Codec == 'av1' ? 'AV1' : 'H.264'}'
            '${Rate >= 15 ? ' · $Rate 帧/秒上限' : ''}',
          ),
        if (Limit != null)
          InlineNotice(Limit, Error: true)
        else if (NeedsAv1 ||
            CanRaiseFollow ||
            (Codec == 'av1' && !CanUseQualityAv1(Codecs, View)))
          if (CanUseQualityAv1(Codecs, View))
            TextButton(
              onPressed: OnSwitchToAv1,
              child: Text(NeedsAv1 ? '切换到 AV1' : '使用 AV1 跟随更高尺寸'),
            )
          else
            Text(
              QualityAv1Requirement(Codecs, View),
              style: Theme.of(Context).textTheme.bodySmall,
            ),
        if (Software && (Width > 1280 || Height > 720 || Fps > 30))
          TextButton(onPressed: OnExitSoftware, child: const Text('退出软件兼容模式')),
        if (Codec != Initial.Codec || ColorValue != Initial.ColorValue)
          const Text('提交后先核对两端能力，再切换画面。'),
      ],
    );
  }
}

class QualityAdvancedSection extends StatelessWidget {
  const QualityAdvancedSection({
    super.key,
    required this.Initial,
    required this.View,
    required this.SizeMode,
    required this.Numbers,
    required this.AdaptSize,
    required this.AdaptFps,
    required this.AdaptBitrate,
    required this.LimitNetwork,
    required this.Codec,
    required this.ColorValue,
    required this.Software,
    required this.Virtual,
    required this.Codecs,
    required this.WindowsBitrate,
    required this.OnNonFixedDimensionsChanged,
    required this.OnAdaptSizeChanged,
    required this.OnAdaptFpsChanged,
    required this.OnAdaptBitrateChanged,
    required this.OnLimitNetworkChanged,
    required this.OnBitrateEdited,
    required this.OnCodecChanged,
    required this.OnColorChanged,
    required this.OnSoftwareChanged,
    required this.OnVirtualChanged,
    required this.OnUseViewportSize,
  });

  final WorkspaceQuality Initial;
  final WorkspaceSnapshot View;
  final String SizeMode;
  final Map<String, TextEditingController> Numbers;
  final bool AdaptSize;
  final bool AdaptFps;
  final bool AdaptBitrate;
  final bool LimitNetwork;
  final String Codec;
  final String ColorValue;
  final bool Software;
  final bool Virtual;
  final Set<String> Codecs;
  final bool WindowsBitrate;
  final ValueChanged<String> OnNonFixedDimensionsChanged;
  final ValueChanged<bool> OnAdaptSizeChanged;
  final ValueChanged<bool> OnAdaptFpsChanged;
  final ValueChanged<bool> OnAdaptBitrateChanged;
  final ValueChanged<bool> OnLimitNetworkChanged;
  final ValueChanged<String> OnBitrateEdited;
  final ValueChanged<String> OnCodecChanged;
  final ValueChanged<String> OnColorChanged;
  final ValueChanged<bool> OnSoftwareChanged;
  final ValueChanged<bool> OnVirtualChanged;
  final VoidCallback OnUseViewportSize;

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

  @override
  Widget build(BuildContext Context) {
    final Q = Initial;
    final HasViewer = View.ViewerWidth > 0 && View.ViewerHeight > 0;
    final HasVirtualRequest =
        !Q.HasSizeMode &&
        (defaultTargetPlatform == TargetPlatform.windows || Q.VirtualDisplay);
    return ExpansionTile(
      title: const Text('高级参数'),
      tilePadding: EdgeInsets.zero,
      childrenPadding: const EdgeInsets.only(top: 4, bottom: 8),
      children: [
        if (SizeMode != 'fixed') ...[
          const SectionLabel('协商尺寸上限'),
          QualityDimensionsRow(
            WidthController: Numbers['width']!,
            HeightController: Numbers['height']!,
            OnChanged: OnNonFixedDimensionsChanged,
          ),
        ],
        if (Q.HasAdaptSize) _Toggle('自动调整分辨率', AdaptSize, OnAdaptSizeChanged),
        if (Q.HasAdaptFps)
          _Toggle(
            '自动调整帧率',
            AdaptFps,
            OnAdaptFpsChanged,
            Detail: '根据网络和呈现负载在上限内调节',
          ),
        if (Q.HasAdaptBitrate)
          _Toggle('自动调整码率', AdaptBitrate, OnAdaptBitrateChanged),
        if (WindowsBitrate) ...[
          _Toggle(
            '限制网络速率',
            LimitNetwork,
            OnLimitNetworkChanged,
            Detail: LimitNetwork ? null : '不限速',
          ),
          if (LimitNetwork)
            QualityNumberField(
              KeyValue: 'maxKbps',
              Controller: Numbers['maxKbps']!,
              Helper: '1 至 1000 Mbps',
            ),
        ] else ...[
          QualityNumberField(
            KeyValue: 'maxKbps',
            Controller: Numbers['maxKbps']!,
            Helper: '1,000 至 1,000,000 Kbps',
          ),
          const SizedBox(height: 12),
          QualityNumberField(
            KeyValue: 'bitrateKbps',
            Controller: Numbers['bitrateKbps']!,
            Helper: '实际码率随画面复杂度和网络变化',
            OnChanged: OnBitrateEdited,
          ),
        ],
        const SizedBox(height: 12),
        QualityNumberField(
          KeyValue: 'jitterMs',
          Controller: Numbers['jitterMs']!,
        ),
        const SizedBox(height: 12),
        WorkspaceSelect<String>(
          Value: Codec,
          Label: '视频编码',
          Items: [
            for (final Item in {...Codecs, Codec})
              DropdownMenuItem(
                value: Item,
                enabled:
                    Codecs.contains(Item) &&
                    (Item != 'av1' || CanUseQualityAv1(Codecs, View)),
                child: Text(Item == 'h264' ? 'H.264' : Item.toUpperCase()),
              ),
          ],
          OnChanged: Codecs.length <= 1 && Codecs.contains(Codec)
              ? null
              : (Value) => OnCodecChanged(Value!),
        ),
        const SizedBox(height: 12),
        WorkspaceSelect<String>(
          Value: ColorValue,
          Label: '色彩',
          Items: [
            for (final Value in {
              'sdr',
              'hdr10',
              Q.ColorValue == 'automatic' ? 'automatic' : 'auto',
              ColorValue,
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
          OnChanged: Codec == 'h264' ? null : (Value) => OnColorChanged(Value!),
        ),
        _Toggle(
          '软件兼容模式',
          Software,
          Codec == 'h264' ? OnSoftwareChanged : null,
          Detail: 'H.264 SDR，最高 1280 × 720、30 帧/秒',
        ),
        if (HasVirtualRequest) ...[
          _Toggle(
            '请求远端虚拟显示器',
            Virtual,
            OnVirtualChanged,
            Detail: '需要被控端授权并提供虚拟屏档位',
          ),
          if (Virtual && !Q.HasSizeMode)
            OutlinedButton(
              onPressed:
                  HasViewer &&
                      CanRequestQualitySize(
                        View: View,
                        Width: View.ViewerWidth,
                        Height: View.ViewerHeight,
                        Virtual: Virtual,
                        Software: Software,
                        Codec: Codec,
                        Codecs: Codecs,
                      )
                  ? OnUseViewportSize
                  : null,
              child: const Text('使用本机屏幕尺寸'),
            ),
        ],
      ],
    );
  }
}
