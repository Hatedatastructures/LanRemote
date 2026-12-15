import 'dart:async';
import 'dart:io';
import 'package:flutter/services.dart';

import 'package:material_ui/material_ui.dart';

import 'coloros_icons.dart';
import 'coloros_style.dart';
import 'device_identity.dart';
import 'lan_link.dart';
import 'mobile_pairing.dart';
import 'qr_scanner_page.dart';
import 'relay.dart';

String ConnectionMessage(Object Error) => switch (Error) {
  MobileIssue() => Error.Message,
  TimeoutException() => '连接超时。请确认电脑正在接收，双方位于同一局域网。',
  HandshakeException() => '身份核验失败。请核对主机证书、系统时间，再生成添加码。',
  TlsException() => '安全连接已中断，请确认电脑已开启接收并重试。',
  SocketException() => '无法连接电脑。请检查地址、局域网权限和主机接收状态。',
  _ => '操作未完成，请检查权限后重试。',
};

class AddMobileDevice extends StatefulWidget {
  const AddMobileDevice(
    this.Identity, {
    super.key,
    this.ExpectedFingerprint,
    this.Relay,
    this.InitialCode,
  });
  final RelayProfile? Relay;
  final DeviceIdentity Identity;
  final String? ExpectedFingerprint;
  final String? InitialCode;

  @override
  State<AddMobileDevice> createState() => _AddMobileDeviceState();
}

class _AddMobileDeviceState extends State<AddMobileDevice>
    with WidgetsBindingObserver {
  final _Code = TextEditingController();
  MobilePairing? _Attempt;
  String? _Status;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    final Prefill = widget.InitialCode?.trim();
    if (Prefill != null && Prefill.isNotEmpty) {
      _Code.text = Prefill;
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (mounted) unawaited(_Pair());
      });
    }
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState State) {
    if (State == AppLifecycleState.paused ||
        State == AppLifecycleState.detached) {
      _Attempt?.Cancel();
    }
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _Attempt?.Cancel();
    _Code.dispose();
    super.dispose();
  }

  Future<void> _Pair() async {
    if (_Attempt != null) return;
    final Attempt = MobilePairing();
    setState(() {
      _Attempt = Attempt;
      _Status = '正在核验主机证书…';
    });
    try {
      void Status(String Message) {
        if (mounted) setState(() => _Status = Message);
      }

      final Value = _Code.text.trim();
      late final PairedDevice Peer;
      if (RegExp(r'^\d{8}$').hasMatch(Value)) {
        if (widget.ExpectedFingerprint != null)
          throw const MobileIssue('核对附近设备请使用该机的局域网添加码。');
        if (widget.Relay == null)
          throw const MobileIssue('使用八位码前，请先从设备页登记自建中继。');
        Peer = await Attempt.Redeem(
          Value,
          widget.Relay!,
          widget.Identity,
          Status,
        );
      } else {
        final Code = LanPairCode.Parse(Value);
        if (widget.ExpectedFingerprint != null &&
            widget.ExpectedFingerprint != Code.Fingerprint) {
          throw const MobileIssue('添加码与所选附近设备的指纹不符。');
        }
        Peer = await Attempt.Pair(
          Code,
          widget.Identity,
          Status,
          Relay: widget.Relay,
        );
      }
      if (mounted) Navigator.pop(context, Peer);
    } catch (Error) {
      if (mounted) unawaited(HapticFeedback.mediumImpact());
      if (mounted) setState(() => _Status = ConnectionMessage(Error));
    } finally {
      if (mounted) setState(() => _Attempt = null);
    }
  }

  Future<void> _Scan() async {
    final Result = await Navigator.push<QrScanResult>(
      context,
      ColorOsPageRoute((_) => const QrScannerPage()),
    );
    if (mounted && Result?.Code != null) {
      _Code.text = Result!.Code!;
      await _Pair();
    }
  }

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    return ColorOsBackdrop(
      Child: Scaffold(
        backgroundColor: Colors.transparent,
        appBar: AppBar(
          leading: Padding(
            padding: const EdgeInsets.all(8),
            child: GlassCircleAction(
              Glyph: ColorOsGlyph.Back,
              TooltipText: '返回',
              OnPressed: () => Navigator.maybePop(Context),
            ),
          ),
          centerTitle: true,
          title: const Text('添加电脑'),
        ),
        body: MobileContent(
          child: ListView(
            padding: const EdgeInsets.fromLTRB(16, 12, 16, 32),
            children: [
              // 主卡片：扫码配对入口（大促高频操作置顶）
              LuminousGlassCard(
                OnTap: _Attempt == null ? _Scan : null,
                Padding: const EdgeInsets.all(16),
                Child: Row(
                  children: [
                    LuminousIconBadge(
                      Glyph: ColorOsGlyph.Add,
                      Tone: Accent,
                      Size: 44,
                      Circle: true,
                    ),
                    const SizedBox(width: 14),
                    Expanded(
                      child: Column(
                        crossAxisAlignment: CrossAxisAlignment.start,
                        children: [
                          Text(
                            '扫描电脑上的二维码',
                            style: Theme.of(Context).textTheme.titleMedium,
                          ),
                          const SizedBox(height: 2),
                          Text(
                            '自动核验主机证书并完成配对',
                            style: Theme.of(Context).textTheme.bodySmall,
                          ),
                        ],
                      ),
                    ),
                    ColorOsIcon(
                      ColorOsGlyph.ChevronRight,
                      ColorValue: ColorOsPalette.Muted(Dark),
                      Size: 18,
                    ),
                  ],
                ),
              ),
              const ColorOsSectionTitle('手动输入添加码'),
              LuminousGlassCard(
                Padding: const EdgeInsets.all(16),
                Child: Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: [
                    TextField(
                      controller: _Code,
                      enabled: _Attempt == null,
                      autocorrect: false,
                      enableSuggestions: false,
                      maxLines: 3,
                      maxLength: 240,
                      decoration: const InputDecoration(
                        labelText: '添加码',
                        hintText: '粘贴局域网添加码或中继八位码',
                        counterText: '',
                      ),
                    ),
                    const SizedBox(height: 14),
                    FilledButton(
                      onPressed: _Attempt == null ? _Pair : null,
                      child: Text(_Attempt == null ? '请求配对' : '正在配对…'),
                    ),
                  ],
                ),
              ),
              Padding(
                padding: const EdgeInsets.symmetric(horizontal: 12),
                child: Text(
                  '在电脑端 LanRemote 打开「本机接收」即可展示二维码或添加码。',
                  style: Theme.of(Context).textTheme.bodySmall,
                ),
              ),
              if (_Status != null) ...[
                const SizedBox(height: 14),
                LuminousGlassCard(
                  Padding: const EdgeInsets.symmetric(
                    horizontal: 14,
                    vertical: 12,
                  ),
                  Child: Semantics(
                    liveRegion: true,
                    child: Text(
                      _Status!,
                      style: Theme.of(Context).textTheme.bodyMedium,
                    ),
                  ),
                ),
              ],
            ],
          ),
        ),
      ),
    );
  }
}
