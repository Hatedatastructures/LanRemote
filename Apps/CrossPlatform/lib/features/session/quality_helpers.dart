import 'dart:math' as math;

import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;

import '../../workspace.dart';

const QualityDialogWidth = 550.0;

const QualitySizePresets = {
  '720p': (1280, 720),
  '1080p': (1920, 1080),
  '1440p': (2560, 1440),
  '4K': (3840, 2160),
  '8K': (7680, 4320),
};

const QualityFrameRates = [30, 60, 120, 144, 240];
const QualityMaxRequestedKbps = 1000000;
final QualityMbpsPattern = RegExp(r'^([0-9]{1,4})(?:\.([0-9]{1,3}))?$');

const QualityFieldLabels = {
  'width': '宽度（像素）',
  'height': '高度（像素）',
  'fps': '帧率（fps）',
  'bitrateKbps': '起始码率（Kbps）',
  'maxKbps': '网络上限（Kbps）',
  'jitterMs': '抖动缓冲（ms）',
};

bool QualityWindowsBitrate() => defaultTargetPlatform == TargetPlatform.windows;

bool QualityUsesMbps(String KeyValue) =>
    QualityWindowsBitrate() &&
    (KeyValue == 'bitrateKbps' || KeyValue == 'maxKbps');

String FormatQualityNumber(String KeyValue, int Value) {
  if (!QualityUsesMbps(KeyValue)) return Value.toString();
  return (Value / 1000)
      .toStringAsFixed(3)
      .replaceFirst(RegExp(r'\.?0+$'), '');
}

String QualityNumberLabel(String KeyValue) => !QualityUsesMbps(KeyValue)
    ? QualityFieldLabels[KeyValue]!
    : KeyValue == 'bitrateKbps'
    ? '码率目标（Mbps）'
    : '网络上限（Mbps）';

int? ParseQualityNumber(String KeyValue, String RawText) {
  final TextValue = RawText.trim();
  if (!QualityUsesMbps(KeyValue)) return int.tryParse(TextValue);
  final Match = QualityMbpsPattern.firstMatch(TextValue);
  if (Match == null) return null;
  final Whole = int.parse(Match.group(1)!);
  final Fraction = (Match.group(2) ?? '').padRight(3, '0');
  return Whole * 1000 + int.parse(Fraction);
}

int BitrateForQualityFormat(
  int Width,
  int Height,
  int Fps,
  String Codec, {
  bool LocalPath = false,
}) {
  const ReferencePixelsPerSecond = 1920 * 1080 * 60;
  final ReferenceMbps = LocalPath ? 20 : 12;
  final Mbps = (ReferenceMbps * Width * Height * Fps / ReferencePixelsPerSecond)
      .round();
  return 1000 *
      Mbps.clamp(1, (Codec == 'av1' || Codec == 'hevc') ? 500 : 50).toInt();
}

String FixedQualityChoice(int Width, int Height) {
  for (final Entry in QualitySizePresets.entries) {
    if (Entry.value == (Width, Height)) return Entry.key;
  }
  return 'custom';
}

bool InQualitySizeRange(int Width, int Height) {
  final Linux = defaultTargetPlatform == TargetPlatform.linux;
  return Width >= (Linux ? 64 : 320) &&
      Height >= (Linux ? 64 : 180) &&
      Width <= 7680 &&
      Height <= 7680 &&
      Width * Height <= 7680 * 4320;
}

bool QualityNeedsAv1(int Width, int Height) =>
    Width > 1920 || Height > 1920 || Width * Height > 1920 * 1080;

bool CanUseQualityAv1(Set<String> Codecs, WorkspaceSnapshot View) =>
    Codecs.contains('av1') && View.HostAv1 != false;

String QualityAv1Requirement(Set<String> Codecs, WorkspaceSnapshot View) {
  if (!Codecs.contains('av1')) return '主控端无可用 AV1 解码';
  if (View.HostAv1 == false) return '被控端无可用 AV1 编码';
  return '需 AV1';
}

String? QualitySourceLimit(
  WorkspaceSnapshot View,
  int Width,
  int Height,
  int Fps, {
  required bool Virtual,
}) {
  if (Virtual) return null;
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

(int, int)? ExpectedQualitySize(
  WorkspaceSnapshot View,
  int Width,
  int Height, {
  required bool Virtual,
}) {
  if (Virtual ||
      !InQualitySizeRange(Width, Height) ||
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

String QualitySizeDetail({
  required WorkspaceSnapshot View,
  required int Width,
  required int Height,
  required int Fps,
  required bool Virtual,
  required bool Software,
  required String Codec,
  required Set<String> Codecs,
}) {
  final Expected = ExpectedQualitySize(View, Width, Height, Virtual: Virtual);
  final Dimensions = Expected == null
      ? '$Width × $Height'
      : '${Expected.$1} × ${Expected.$2}';
  final Limit = QualitySourceLimit(View, Width, Height, Fps, Virtual: Virtual);
  if (Limit != null) return '$Width × $Height\n$Limit';
  if (Software && (Width > 1280 || Height > 720)) {
    return '$Dimensions\n需退出软件兼容';
  }
  if (Codec == 'h264' && QualityNeedsAv1(Width, Height)) {
    return '$Dimensions\n${QualityAv1Requirement(Codecs, View)}';
  }
  if (Codec == 'av1' && !CanUseQualityAv1(Codecs, View)) {
    return '$Dimensions\n${QualityAv1Requirement(Codecs, View)}';
  }
  return '$Dimensions\n${Codec == 'av1' ? 'AV1' : (Codec == 'hevc' ? 'H.265' : 'H.264')}';
}

bool CanRequestQualitySize({
  required WorkspaceSnapshot View,
  required int Width,
  required int Height,
  required bool Virtual,
  required bool Software,
  required String Codec,
  required Set<String> Codecs,
}) {
  if (!InQualitySizeRange(Width, Height) || Codecs.isEmpty) return false;
  if (Software) return Width <= 1280 && Height <= 720;
  if (Codec == 'h264') return !QualityNeedsAv1(Width, Height);
  if (Width == 7680 && Height == 4320 && !Virtual) {
    return View.SourceWidth == 0 ||
        (View.SourceWidth == Width && View.SourceHeight == Height);
  }
  return true;
}

(int, int) FitQualityToCodec(
  int Width,
  int Height, {
  required WorkspaceQuality Initial,
  required bool Software,
  required String Codec,
}) {
  if (Width <= 0 || Height <= 0) return (Initial.Width, Initial.Height);
  final Portrait = Height > Width;
  final (MaxWidth, MaxHeight) = Software
      ? (1280, 720)
      : Codec == 'h264'
      ? (Portrait ? 1080 : 1920, Portrait ? 1920 : 1080)
      : (Portrait ? 4320 : 7680, Portrait ? 7680 : 4320);
  final Scale = math.min(1.0, math.min(MaxWidth / Width, MaxHeight / Height));
  return ((Width * Scale).floor() & ~1, (Height * Scale).floor() & ~1);
}
