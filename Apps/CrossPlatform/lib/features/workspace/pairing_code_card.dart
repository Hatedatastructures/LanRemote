import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import '../../pairing_qr.dart';
import '../../winui3_controls.dart';
import '../../workspace_widgets.dart';

class PairingCodeCard extends StatefulWidget {
  const PairingCodeCard({
    super.key,
    required this.Value,
    required this.Seconds,
    required this.Cancel,
    this.Permanent = false,
    this.Reusable = false,
    this.AutoApprovesPairing = false,
    this.Windowed = false,
  });

  final String Value;
  final int Seconds;
  final VoidCallback? Cancel;
  final bool Permanent;
  final bool Reusable;
  final bool AutoApprovesPairing;
  final bool Windowed;

  @override
  State<PairingCodeCard> createState() => _PairingCodeCardState();
}

class _PairingCodeCardState extends State<PairingCodeCard> {
  bool _Copied = false;
  bool _ShowQr = false;
  late final Widget _Qr = PairingQr(widget.Value);
  late final int _InitialSeconds = widget.Seconds;
  String? _CopyError;

  Future<void> _Copy() async {
    try {
      await Clipboard.setData(ClipboardData(text: widget.Value));
      if (mounted) {
        setState(() {
          _Copied = true;
          _CopyError = null;
        });
      }
    } on PlatformException {
      if (mounted) {
        setState(() {
          _CopyError = '无法复制，可选中添加码后手动复制。';
        });
      }
    }
  }

  String _DurationCaption(String Route) {
    if (widget.Permanent || widget.Seconds < 0) {
      return '${Route}添加码 · 永久有效';
    }
    if (widget.Seconds <= 120) {
      return '${Route}添加码 · 剩余 ${widget.Seconds} 秒';
    }
    if (widget.Seconds < 3600) {
      return '${Route}添加码 · 剩余 ${widget.Seconds ~/ 60} 分 ${widget.Seconds % 60} 秒';
    }
    final Days = widget.Seconds ~/ 86400;
    final Hours = (widget.Seconds % 86400) ~/ 3600;
    final Minutes = (widget.Seconds % 3600) ~/ 60;
    if (Days > 0) {
      return '${Route}添加码 · 剩余 $Days 天 $Hours 小时';
    }
    return '${Route}添加码 · 剩余 $Hours 小时 $Minutes 分钟';
  }

  @override
  Widget build(BuildContext Context) {
    final Route = widget.Value.startsWith('LR1:') ? '局域网' : '中继';
    final Numeric = RegExp(r'^[0-9]{8}$').hasMatch(widget.Value);
    final Caption = _DurationCaption(Route);
    final IsPermanent = widget.Permanent || widget.Seconds < 0;
    if (widget.Windowed) {
      final T = FluentTokens.FromContext(Context);
      final Progress = _InitialSeconds > 0
          ? (widget.Seconds / _InitialSeconds).clamp(0.0, 1.0)
          : 0.0;
      return Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Row(
            children: [
              Icon(fluent.FluentIcons.q_r_code, size: 16, color: T.Ink),
              const SizedBox(width: 10),
              Expanded(
                child: Text(
                  Caption,
                  style: TextStyle(
                    fontSize: 13.5,
                    fontWeight: FontWeight.w400,
                    color: T.Ink,
                    fontFeatures: const [FontFeature.tabularFigures()],
                  ),
                ),
              ),
              Text(
                widget.Reusable || IsPermanent ? '可重复使用' : '一次性',
                style: TextStyle(fontSize: 12, color: T.InkSecondary),
              ),
            ],
          ),
          if (widget.AutoApprovesPairing) ...[
            const SizedBox(height: 6),
            Text(
              '配对后可直接远控本机，请只将添加码发给可信的人。',
              style: TextStyle(fontSize: 12, color: T.InkSecondary),
            ),
          ],
          if (!IsPermanent) ...[
            const SizedBox(height: 10),
            ClipRRect(
              borderRadius: BorderRadius.circular(1.5),
              child: LinearProgressIndicator(
                value: Progress,
                minHeight: 2.5,
                backgroundColor: T.DividerStroke,
                valueColor: AlwaysStoppedAnimation(T.Accent),
              ),
            ),
          ],
          const SizedBox(height: 14),
          Container(
            padding: EdgeInsets.symmetric(
              horizontal: 14,
              vertical: Numeric ? 16 : 12,
            ),
            decoration: BoxDecoration(
              color: T.CardSecondary,
              borderRadius: BorderRadius.circular(4),
              border: Border.all(color: T.CardStroke),
            ),
            child: Center(
              child: SelectableText(
                widget.Value,
                textAlign: Numeric ? TextAlign.center : TextAlign.start,
                style: TextStyle(
                  fontFamily: 'Consolas',
                  fontSize: Numeric ? 24 : 12.5,
                  letterSpacing: Numeric ? 4 : 0.2,
                  fontWeight: Numeric ? FontWeight.w700 : FontWeight.w400,
                  color: T.Ink,
                ),
              ),
            ),
          ),
          const SizedBox(height: 12),
          Wrap(
            spacing: 8,
            runSpacing: 6,
            children: [
              WinUiButton(
                Label: _Copied ? '已复制' : '复制添加码',
                Accent: true,
                Compact: true,
                OnPressed: _Copy,
                Child: Row(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    Icon(
                      _Copied
                          ? fluent.FluentIcons.check_mark
                          : fluent.FluentIcons.copy,
                      size: 12,
                    ),
                    const SizedBox(width: 6),
                    Text(_Copied ? '已复制' : '复制添加码'),
                  ],
                ),
              ),
              WinUiButton(
                Label: _ShowQr ? '收起二维码' : '手机扫码',
                Compact: true,
                OnPressed: () => setState(() => _ShowQr = !_ShowQr),
              ),
              WinUiButton(
                Label: '使添加码失效',
                Subtle: true,
                Compact: true,
                OnPressed: widget.Cancel,
              ),
            ],
          ),
          if (_ShowQr) ...[
            const SizedBox(height: 12),
            Center(
              child: Container(
                padding: const EdgeInsets.all(10),
                decoration: BoxDecoration(
                  color: Colors.white,
                  borderRadius: BorderRadius.circular(8),
                  border: Border.all(color: T.CardStroke),
                ),
                child: _Qr,
              ),
            ),
          ],
          if (_CopyError case final Error?) ...[
            const SizedBox(height: 8),
            InlineNotice(Error, Error: true),
          ],
        ],
      );
    }
    final ColorsValue = Theme.of(Context).colorScheme;
    return Padding(
      padding: const EdgeInsets.only(top: 12),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Text(Caption, style: TextStyle(color: ColorsValue.onSurfaceVariant)),
          const SizedBox(height: 8),
          DecoratedBox(
            decoration: BoxDecoration(
              color: ColorsValue.surfaceContainerHigh,
              borderRadius: BorderRadius.circular(8),
            ),
            child: Padding(
              padding: const EdgeInsets.all(10),
              child: SelectableText(
                widget.Value,
                style: const TextStyle(fontFamily: 'Consolas', fontSize: 12),
              ),
            ),
          ),
          const SizedBox(height: 4),
          Wrap(
            spacing: 6,
            children: [
              TextButton.icon(
                onPressed: _Copy,
                icon: Icon(
                  _Copied ? Icons.check : Icons.copy_outlined,
                  size: 15,
                ),
                label: Text(_Copied ? '已复制' : '复制添加码'),
              ),
              TextButton(onPressed: widget.Cancel, child: const Text('使添加码失效')),
              TextButton(
                onPressed: () => setState(() => _ShowQr = !_ShowQr),
                child: Text(_ShowQr ? '收起二维码' : '手机扫码'),
              ),
            ],
          ),
          if (_ShowQr) Center(child: _Qr),
          if (_CopyError case final Error?) InlineNotice(Error, Error: true),
        ],
      ),
    );
  }
}
