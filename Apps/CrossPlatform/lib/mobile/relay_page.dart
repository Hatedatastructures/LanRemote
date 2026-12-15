import 'dart:convert';
import 'package:material_ui/material_ui.dart';

import 'add_device.dart';
import 'coloros_icons.dart';
import 'coloros_style.dart';
import 'device_identity.dart';
import 'relay.dart';

class RelayPage extends StatefulWidget {
  const RelayPage(
    this.Identity,
    this.Profile,
    this.Store, {
    super.key,
    this.Embedded = false,
    this.OnSaved,
  });
  final DeviceIdentity Identity;
  final RelayProfile? Profile;
  final MobileStore Store;
  final bool Embedded;
  final VoidCallback? OnSaved;
  @override
  State<RelayPage> createState() => _RelayPageState();
}

class _RelayPageState extends State<RelayPage> {
  final _Code = TextEditingController();
  bool _Busy = false;
  String? _Issue;

  Future<void> _Register() async {
    setState(() {
      _Busy = true;
      _Issue = null;
    });
    try {
      final Profile = await RelayProfile.Enroll(_Code.text, widget.Identity);
      await widget.Store.Write('relay', jsonEncode(Profile.ToJson()));
      if (!mounted) return;
      if (widget.Embedded) {
        _Code.clear();
        widget.OnSaved?.call();
        ScaffoldMessenger.maybeOf(context)?.showSnackBar(
          const SnackBar(
            content: Text('中继服务已登记保存'),
            behavior: SnackBarBehavior.floating,
          ),
        );
      } else {
        Navigator.pop(context);
      }
    } catch (Error) {
      if (mounted) setState(() => _Issue = ConnectionMessage(Error));
    } finally {
      if (mounted) setState(() => _Busy = false);
    }
  }

  @override
  void dispose() {
    _Code.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Green = ColorOsPalette.AccentMint(Dark);
    final Hairline = ColorOsPalette.Hairline(Dark);

    final Content = ListView(
      padding: EdgeInsets.fromLTRB(
        widget.Embedded ? 0 : 16,
        widget.Embedded ? 18 : 12,
        widget.Embedded ? 0 : 16,
        32,
      ),
      children: [
        if (widget.Embedded) ...[
          Padding(
            padding: const EdgeInsets.fromLTRB(4, 0, 4, 18),
            child: Text(
              '自建中继服务',
              style: TextStyle(
                fontSize: 28,
                fontWeight: FontWeight.w700,
                color: ColorOsPalette.Ink(Dark),
                letterSpacing: -0.4,
              ),
            ),
          ),
        ],
        if (widget.Profile case final Profile?) ...[
          const ColorOsSectionTitle('当前已登记'),
          LuminousGlassCard(
            Padding: EdgeInsets.zero,
            Child: Column(
              children: [
                Padding(
                  padding: const EdgeInsets.symmetric(
                    horizontal: 16,
                    vertical: 13,
                  ),
                  child: Row(
                    children: [
                      LuminousIconBadge(
                        Glyph: ColorOsGlyph.Relay,
                        Tone: Green,
                        Size: 34,
                        Circle: true,
                      ),
                      const SizedBox(width: 12),
                      Expanded(
                        child: Text(
                          '${Profile.Address}:${Profile.Port}',
                          style: Theme.of(Context).textTheme.titleMedium,
                        ),
                      ),
                      Text(
                        '已连接',
                        style: TextStyle(
                          color: Green,
                          fontSize: 13,
                          fontWeight: FontWeight.w600,
                        ),
                      ),
                    ],
                  ),
                ),
                Divider(
                  height: 0.5,
                  thickness: 0.5,
                  indent: 16,
                  color: Hairline,
                ),
                Padding(
                  padding: const EdgeInsets.symmetric(
                    horizontal: 16,
                    vertical: 12,
                  ),
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      Text(
                        '中继证书固定值',
                        style: Theme.of(Context).textTheme.bodySmall,
                      ),
                      const SizedBox(height: 4),
                      SelectableText(
                        Profile.Pin,
                        style: TextStyle(
                          fontFamily: 'monospace',
                          fontSize: 12.5,
                          color: ColorOsPalette.Ink(Dark),
                        ),
                      ),
                    ],
                  ),
                ),
              ],
            ),
          ),
        ],
        const ColorOsSectionTitle('登记中继连接码'),
        LuminousGlassCard(
          Padding: const EdgeInsets.all(16),
          Child: Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              TextField(
                controller: _Code,
                enabled: !_Busy,
                autocorrect: false,
                enableSuggestions: false,
                maxLines: 3,
                maxLength: 180,
                decoration: const InputDecoration(
                  labelText: '服务连接码',
                  hintText: 'LRH2:…',
                  counterText: '',
                ),
              ),
              const SizedBox(height: 14),
              FilledButton(
                onPressed: _Busy ? null : _Register,
                child: Text(_Busy ? '正在核验中继…' : '核验并登记'),
              ),
            ],
          ),
        ),
        Padding(
          padding: const EdgeInsets.symmetric(horizontal: 12),
          child: Text(
            '局域网默认直连，无需中继。仅在跨公网访问时需要填入自建中继服务连接码。',
            style: Theme.of(Context).textTheme.bodySmall,
          ),
        ),
        if (_Issue != null) ...[
          const SizedBox(height: 14),
          LuminousGlassCard(
            Padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 12),
            Child: Row(
              children: [
                ColorOsIcon(ColorOsGlyph.Bell, ColorValue: Accent, Size: 18),
                const SizedBox(width: 10),
                Expanded(
                  child: Text(
                    _Issue!,
                    style: Theme.of(Context).textTheme.bodyMedium,
                  ),
                ),
              ],
            ),
          ),
        ],
      ],
    );

    if (widget.Embedded) {
      return Align(
        alignment: Alignment.topCenter,
        child: ConstrainedBox(
          constraints: const BoxConstraints(maxWidth: 540),
          child: Content,
        ),
      );
    }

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
          title: const Text('自建中继服务'),
        ),
        body: MobileContent(
          child: Center(
            child: ConstrainedBox(
              constraints: const BoxConstraints(maxWidth: 640),
              child: Content,
            ),
          ),
        ),
      ),
    );
  }
}
